/**
 * @file test_nano_link.cpp
 * @brief Связь ESP32 с Nano по контракту: LINK_STATUS, потеря связи,
 *        E-STOP до подтверждения, телеметрия только своей версии
 *
 * Отправленные модулем кадры разбираются обратно тем же разборщиком,
 * что и входящий поток (nano_rx): проверяется то, что ушло бы в линию.
 * Числа — из контракта (docs/ESP32_CONTRACT.md §3–4): LINK_STATUS раз в
 * 200 мс, связь потеряна после 500 мс тишины, E-STOP повторяется раз
 * в 100 мс первые 2 с, дальше раз в 500 мс.
 */
#include <stdio.h>
#include <string.h>
#include "nano_link.h"
#include "nano_frame.h"
#include "svc_safety.h"     /* SAFETY_FAULT_ESTOP — бит защёлки в faults */

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)

/* ==== Линия: что ушло ==== */

#define SENT_MAX 64
static struct { uint8_t cmd; uint8_t pl[PROTO_MAX_PAYLOAD]; uint8_t len; } sent[SENT_MAX];
static int sent_n;
static nano_rx_t wire;

static void capture(const uint8_t *frame, uint16_t len, void *ctx) {
    (void)ctx;
    for (uint16_t i = 0; i < len; i++) {
        if (nano_rx_feed(&wire, frame[i]) == NANO_RX_PACKET && sent_n < SENT_MAX) {
            sent[sent_n].cmd = wire.packet[0];
            sent[sent_n].len = (uint8_t)(wire.packet_len - 1);
            memcpy(sent[sent_n].pl, &wire.packet[1], sent[sent_n].len);
            sent_n++;
        }
    }
}

static void reset_wire(void) { sent_n = 0; nano_rx_init(&wire); }

static int count(uint8_t cmd) {
    int n = 0;
    for (int i = 0; i < sent_n; i++) if (sent[i].cmd == cmd) n++;
    return n;
}

static nano_link_t L;

static void fresh(void) {
    reset_wire();
    nano_link_init(&L, capture, 0);
}

/** Пакет от Nano: CMD | PAYLOAD */
static void from_nano(uint8_t cmd, const uint8_t *pl, uint8_t len, uint32_t now) {
    uint8_t pkt[PROTO_MAX_PACKET];
    pkt[0] = cmd;
    if (len) memcpy(&pkt[1], pl, len);
    nano_link_on_packet(&L, pkt, (uint8_t)(1 + len), now);
}

static void telemetry(uint8_t major, uint16_t faults, uint8_t len, uint32_t now) {
    uint8_t buf[PROTO_MAX_PAYLOAD];
    memset(buf, 0, sizeof(buf));
    telemetry_packet_t t;
    memset(&t, 0, sizeof(t));
    t.proto_major = major;
    t.faults = faults;
    t.uptime_ms = 4242;
    memcpy(buf, &t, sizeof(t));
    from_nano(RSP_TELEMETRY, buf, len, now);
}

/* ==== Тесты ==== */

void test_link_status_period(void) {
    printf("--- test_link_status_period ---\n");
    fresh();
    nano_link_tick(&L, 0);
    ASSERT_EQ(1, count(CMD_LINK_STATUS), "первая LINK_STATUS — на первом такте");
    ASSERT_EQ(0x00, sent[0].pl[0], "телефона нет — бит 0 снят");
    nano_link_tick(&L, 199);
    ASSERT_EQ(1, count(CMD_LINK_STATUS), "199 мс — рано");
    nano_link_tick(&L, 200);
    ASSERT_EQ(2, count(CMD_LINK_STATUS), "200 мс — следующая");
    nano_link_tick(&L, 399);
    nano_link_tick(&L, 400);
    ASSERT_EQ(3, count(CMD_LINK_STATUS), "и так раз в 200 мс");
}

void test_link_status_on_remote_change(void) {
    printf("--- test_link_status_on_remote_change ---\n");
    fresh();
    nano_link_tick(&L, 0);
    reset_wire();
    nano_link_set_remote(&L, 1, 250);
    ASSERT_EQ(1, count(CMD_LINK_STATUS), "телефон подключился — сразу, не дожидаясь периода");
    ASSERT_EQ(0x01, sent[0].pl[0], "бит 0 — телефон подключён");
    nano_link_tick(&L, 300);
    ASSERT_EQ(1, count(CMD_LINK_STATUS), "период отсчитывается от внеочередной");
    nano_link_tick(&L, 450);
    ASSERT_EQ(2, count(CMD_LINK_STATUS), "через 200 мс после неё — плановая");
    ASSERT_EQ(0x01, sent[1].pl[0], "и в ней тоже телефон");
    nano_link_set_remote(&L, 1, 460);
    ASSERT_EQ(2, count(CMD_LINK_STATUS), "без смены признака — ничего");
    nano_link_set_remote(&L, 0, 470);
    ASSERT_EQ(3, count(CMD_LINK_STATUS), "телефон ушёл — сразу");
    ASSERT_EQ(0x00, sent[2].pl[0], "бит 0 снят");
}

void test_link_lost_and_back(void) {
    printf("--- test_link_lost_and_back ---\n");
    fresh();
    nano_link_tick(&L, 1000);
    ASSERT_EQ(NANO_LINK_NEVER, nano_link_state(&L), "Nano ещё не говорила — «не было», а не «потеряна»");
    from_nano(RSP_PONG, 0, 0, 1000);
    ASSERT_EQ(NANO_LINK_ALIVE, nano_link_state(&L), "пакет — связь есть");
    nano_link_tick(&L, 1499);
    ASSERT_EQ(NANO_LINK_ALIVE, nano_link_state(&L), "499 мс тишины — ещё на связи");
    nano_link_tick(&L, 1500);
    ASSERT_EQ(NANO_LINK_LOST, nano_link_state(&L), "500 мс тишины — связь потеряна");
    ASSERT_EQ(1, count(CMD_LINK_STATUS) >= 1, "LINK_STATUS при этом продолжает уходить");
    from_nano(RSP_PONG, 0, 0, 1600);
    ASSERT_EQ(NANO_LINK_ALIVE, nano_link_state(&L), "Nano заговорила — снова на связи");
}

void test_telemetry_only_own_version(void) {
    printf("--- test_telemetry_only_own_version ---\n");
    fresh();
    ASSERT_EQ(NANO_TLM_NONE, nano_link_telemetry_state(&L), "до первого кадра — «нет»");
    ASSERT_EQ(1, nano_link_telemetry(&L) == 0, "и кадра нет");
    telemetry(PROTO_VERSION_MAJOR, 0, sizeof(telemetry_packet_t), 10);
    ASSERT_EQ(NANO_TLM_OK, nano_link_telemetry_state(&L), "кадр нашей версии разобран");
    ASSERT_EQ(4242, (long)nano_link_telemetry(&L)->uptime_ms, "поля на своих местах");

    telemetry(4, 0, sizeof(telemetry_packet_t), 20);
    ASSERT_EQ(NANO_TLM_OTHER_VERSION, nano_link_telemetry_state(&L), "кадр версии 4 — не разбирается");
    ASSERT_EQ(1, nano_link_telemetry(&L) == 0, "прежний кадр не выдаётся за нынешний");
    ASSERT_EQ(4, nano_link_telemetry_major(&L), "версия Nano видна — для подсказки, что обновлять");

    telemetry(3, 0, 36, 30);
    ASSERT_EQ(NANO_TLM_OTHER_VERSION, nano_link_telemetry_state(&L), "кадр 3.x на 36 байт — тоже");

    telemetry(PROTO_VERSION_MAJOR, 0, PROTO_MAX_PAYLOAD, 40);
    ASSERT_EQ(NANO_TLM_OK, nano_link_telemetry_state(&L), "кадр во весь протокол нашей версии — разбирается");
    telemetry(PROTO_VERSION_MAJOR, 0, TLM_V5_MIN_SIZE - 1, 50);
    ASSERT_EQ(NANO_TLM_OTHER_VERSION, nano_link_telemetry_state(&L), "короче кадра 5.0 — не разбирается");
}

/** Кадр 5.3 с полями руля, обрезанный до len */
static void telemetry_steer(int16_t force, uint8_t pos, uint8_t len, uint32_t now) {
    uint8_t buf[PROTO_MAX_PAYLOAD];
    memset(buf, 0, sizeof(buf));
    telemetry_packet_t t;
    memset(&t, 0, sizeof(t));
    t.proto_major = PROTO_VERSION_MAJOR;
    t.uptime_ms = now;
    t.steer_force = force;
    t.steer_pos = pos;
    memcpy(buf, &t, sizeof(t));
    from_nano(RSP_TELEMETRY, buf, len, now);
}

/* Прошивка Nano 5.0–5.2 шлёт 57 байт без полей руля (ADR-0053). Кадр
   разбирается: прежние поля на своих местах. Место полей руля — метки
   «нет в кадре», а не остаток прежнего кадра 5.3. */
void test_telemetry_without_steer_fields(void) {
    printf("--- test_telemetry_without_steer_fields ---\n");
    fresh();
    telemetry_steer(1234, 77, sizeof(telemetry_packet_t), 10);
    ASSERT_EQ(NANO_TLM_OK, nano_link_telemetry_state(&L), "кадр 5.3 разобран");
    ASSERT_EQ(sizeof(telemetry_packet_t), nano_link_telemetry_len(&L), "длина — 60");
    ASSERT_EQ(1234, nano_link_telemetry(&L)->steer_force, "усилие на руле");
    ASSERT_EQ(77, nano_link_telemetry(&L)->steer_pos, "положение руля");

    telemetry_steer(1234, 77, TLM_V5_MIN_SIZE, 20);
    ASSERT_EQ(NANO_TLM_OK, nano_link_telemetry_state(&L), "кадр 5.0–5.2 на 57 байт — тоже разобран");
    ASSERT_EQ(TLM_V5_MIN_SIZE, nano_link_telemetry_len(&L), "длина — 57");
    ASSERT_EQ(20, (long)nano_link_telemetry(&L)->uptime_ms, "прежние поля на своих местах");
    ASSERT_EQ(TLM_STEER_NO_DATA, nano_link_telemetry(&L)->steer_force,
              "усилия в кадре нет — метка, а не прежние 1234");
    ASSERT_EQ(0, nano_link_telemetry(&L)->steer_pos, "положения нет — ноль, длина говорит, что поля нет");

    telemetry_steer(1234, 77, TLM_V5_MIN_SIZE + 1, 30);
    ASSERT_EQ(TLM_STEER_NO_DATA, nano_link_telemetry(&L)->steer_force,
              "обрывок полей руля — не показание");
    ASSERT_EQ(TLM_V5_MIN_SIZE + 1, nano_link_telemetry_len(&L), "длина как пришла");
}

/* Пока телеметрия не читается, команды, которые двигают машину, снимают
   E-STOP или пишут настройки, не пересылаются — как у моста */
void test_blind_commands_refused(void) {
    printf("--- test_blind_commands_refused ---\n");
    fresh();
    uint8_t v[2] = { 0xFF, 0x03 };
    ASSERT_EQ(NANO_SEND_OK, nano_link_send(&L, CMD_SET_GAS_VIRTUAL, v, 2),
              "телеметрии ещё не было — команда идёт (Nano ответит сама)");
    telemetry(4, 0, sizeof(telemetry_packet_t), 10);
    reset_wire();
    ASSERT_EQ(NANO_SEND_BLIND, nano_link_send(&L, CMD_SET_GAS_VIRTUAL, v, 2), "газ вслепую — нет");
    ASSERT_EQ(NANO_SEND_BLIND, nano_link_send(&L, CMD_BENCH_OUTPUTS, v, 1), "стенд — нет");
    ASSERT_EQ(NANO_SEND_BLIND, nano_link_send(&L, CMD_ESTOP_RELEASE, 0, 0), "снятие E-STOP — нет");
    ASSERT_EQ(NANO_SEND_BLIND, nano_link_send(&L, CMD_SET_PARAM, v, 2), "запись настроек — нет");
    ASSERT_EQ(NANO_SEND_BLIND, nano_link_send(&L, CMD_UNLOCK, 0, 0),
              "разрешение запуска — нет: состояние машины не видно (ADR-0048)");
    ASSERT_EQ(0, sent_n, "в линию ничего не ушло");
    ASSERT_EQ(NANO_SEND_OK, nano_link_send(&L, CMD_EMERGENCY_STOP, 0, 0), "E-STOP — всегда");
    ASSERT_EQ(NANO_SEND_OK, nano_link_send(&L, CMD_SET_BRAKE_VIRTUAL, v, 2), "тормоз — всегда");
    ASSERT_EQ(2, sent_n, "и они ушли");
    ASSERT_EQ(NANO_SEND_OK, nano_link_send(&L, CMD_LOCK, 0, 0), "запрет запуска — можно");
    ASSERT_EQ(3, sent_n, "и он ушёл");
    telemetry(PROTO_VERSION_MAJOR, 0, sizeof(telemetry_packet_t), 20);
    ASSERT_EQ(NANO_SEND_OK, nano_link_send(&L, CMD_SET_GAS_VIRTUAL, v, 2), "телеметрия читается — газ снова идёт");
    uint8_t big[PROTO_MAX_PAYLOAD + 1] = { 0 };
    ASSERT_EQ(NANO_SEND_BAD, nano_link_send(&L, CMD_SET_PARAM, big, sizeof(big)), "данных больше кадра — отказ");
}

void test_estop_until_ack(void) {
    printf("--- test_estop_until_ack ---\n");
    fresh();
    nano_link_estop(&L, 0);
    ASSERT_EQ(1, count(CMD_EMERGENCY_STOP), "E-STOP ушёл сразу");
    ASSERT_EQ(1, nano_link_estop_pending(&L), "ждём подтверждения");
    nano_link_tick(&L, 99);
    ASSERT_EQ(1, count(CMD_EMERGENCY_STOP), "99 мс — рано");
    for (uint32_t t = 100; t <= 1900; t += 100) nano_link_tick(&L, t);
    ASSERT_EQ(20, count(CMD_EMERGENCY_STOP), "первые 2 с — раз в 100 мс, 20 раз");
    nano_link_tick(&L, 2000);
    ASSERT_EQ(20, count(CMD_EMERGENCY_STOP), "дальше реже: через 100 мс — нет");
    nano_link_tick(&L, 2400);
    ASSERT_EQ(21, count(CMD_EMERGENCY_STOP), "через 500 мс — да");
    uint8_t other = CMD_PING;
    from_nano(RSP_ACK, &other, 1, 2450);
    ASSERT_EQ(1, nano_link_estop_pending(&L), "ACK на другую команду — не подтверждение");
    uint8_t es = CMD_EMERGENCY_STOP;
    from_nano(RSP_ACK, &es, 1, 2500);
    ASSERT_EQ(0, nano_link_estop_pending(&L), "ACK на E-STOP — подтверждено");
    nano_link_tick(&L, 5000);
    ASSERT_EQ(21, count(CMD_EMERGENCY_STOP), "после подтверждения повторов нет");
}

void test_estop_confirmed_by_telemetry(void) {
    printf("--- test_estop_confirmed_by_telemetry ---\n");
    ASSERT_EQ(NANO_FAULT_ESTOP, SAFETY_FAULT_ESTOP, "бит защёлки в faults — тот, что читает ESP32 (связь и стоп-сигнал)");
    fresh();
    nano_link_estop(&L, 0);
    telemetry(PROTO_VERSION_MAJOR, 0, sizeof(telemetry_packet_t), 50);
    ASSERT_EQ(1, nano_link_estop_pending(&L), "кадр без защёлки — ещё ждём");
    telemetry(PROTO_VERSION_MAJOR, SAFETY_FAULT_ESTOP, sizeof(telemetry_packet_t), 60);
    ASSERT_EQ(0, nano_link_estop_pending(&L), "защёлка видна в телеметрии — подтверждено");
    telemetry(4, SAFETY_FAULT_ESTOP, sizeof(telemetry_packet_t), 70);
    nano_link_estop(&L, 100);
    telemetry(4, SAFETY_FAULT_ESTOP, sizeof(telemetry_packet_t), 110);
    ASSERT_EQ(1, nano_link_estop_pending(&L), "кадр другой версии подтверждением не считается");
}

int main(void) {
    printf("=== test_nano_link ===\n");
    test_link_status_period();
    test_link_status_on_remote_change();
    test_link_lost_and_back();
    test_telemetry_only_own_version();
    test_telemetry_without_steer_fields();
    test_blind_commands_refused();
    test_estop_until_ack();
    test_estop_confirmed_by_telemetry();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
