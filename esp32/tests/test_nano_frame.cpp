/**
 * @file test_nano_frame.cpp
 * @brief Кадры линии с Nano на стороне ESP32: сборка и разбор потока
 *
 * Эталон сборки — кадры, которые для тех же команд собирает мост
 * (tools/gui/server.py, build_packet): байт в байт. Проверка CRC — по
 * известному эталону CRC16-CCITT: «123456789» → 0x29B1.
 */
#include <stdio.h>
#include <string.h>
#include "nano_frame.h"
#include "util_crc.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)

/* Кадры моста server.py build_packet() для тех же команд (09.12.2026) */
static const struct {
    uint8_t cmd;
    uint8_t pl[8];
    uint8_t pl_len;
    uint8_t frame[16];
    uint8_t frame_len;
    const char *what;
} REF[] = {
    { CMD_PING,            { 0 },                            0, { 0x00, 0x04, 0xFE, 0x21, 0xEF, 0x00 }, 6, "PING" },
    { CMD_EMERGENCY_STOP,  { 0 },                            0, { 0x00, 0x04, 0x04, 0x74, 0xA1, 0x00 }, 6, "E-STOP" },
    { CMD_LINK_STATUS,     { 0x01 },                         1, { 0x00, 0x05, 0x07, 0x01, 0xB9, 0x94, 0x00 }, 7,
      "LINK_STATUS, телефон подключён" },
    { CMD_SET_GAS_VIRTUAL, { 0xFF, 0x03 },                   2, { 0x00, 0x06, 0x01, 0xFF, 0x03, 0x30, 0xC8, 0x00 }, 8,
      "газ 1023" },
    { CMD_SET_PARAM,       { 0x00, 0x00, 0x02, 0x00, 0x00 }, 5,
      { 0x00, 0x02, 0x10, 0x01, 0x02, 0x02, 0x01, 0x03, 0xF4, 0x7A, 0x00 }, 11,
      "SET_PARAM с нулями в данных" },
};
#define REF_COUNT ((int)(sizeof(REF) / sizeof(REF[0])))

static void feed_all(nano_rx_t *rx, const uint8_t *data, int n, int *packets, int *texts) {
    for (int i = 0; i < n; i++) {
        uint8_t k = nano_rx_feed(rx, data[i]);
        if (k == NANO_RX_PACKET && packets) (*packets)++;
        if (k == NANO_RX_TEXT && texts) (*texts)++;
    }
}

void test_crc_reference(void) {
    printf("--- test_crc_reference ---\n");
    ASSERT_EQ(0x29B1, util_crc16((const uint8_t *)"123456789", 9), "CRC16-CCITT «123456789» = 0x29B1");
}

void test_build_matches_bridge(void) {
    printf("--- test_build_matches_bridge ---\n");
    for (int i = 0; i < REF_COUNT; i++) {
        uint8_t out[PROTO_MAX_FRAME];
        uint16_t n = nano_frame_build(REF[i].cmd, REF[i].pl, REF[i].pl_len, out, sizeof(out));
        char msg[96];
        snprintf(msg, sizeof(msg), "%s: длина как у моста", REF[i].what);
        ASSERT_EQ(REF[i].frame_len, n, msg);
        snprintf(msg, sizeof(msg), "%s: байт в байт как у моста", REF[i].what);
        ASSERT_EQ(0, memcmp(out, REF[i].frame, REF[i].frame_len), msg);
    }
}

void test_build_refuses(void) {
    printf("--- test_build_refuses ---\n");
    uint8_t big[PROTO_MAX_PAYLOAD + 1] = { 0 };
    uint8_t out[PROTO_MAX_FRAME];
    ASSERT_EQ(0, nano_frame_build(CMD_PING, big, PROTO_MAX_PAYLOAD + 1, out, sizeof(out)),
              "данных больше PROTO_MAX_PAYLOAD — отказ");
    ASSERT_EQ(PROTO_MAX_FRAME, nano_frame_build(CMD_PING, big, PROTO_MAX_PAYLOAD, out, sizeof(out)),
              "самый длинный кадр — ровно PROTO_MAX_FRAME");
    ASSERT_EQ(0, nano_frame_build(CMD_PING, 0, 0, out, 5), "приёмник мал — отказ, а не обрезанный кадр");
}

void test_parse_reference_frames(void) {
    printf("--- test_parse_reference_frames ---\n");
    nano_rx_t rx;
    nano_rx_init(&rx);
    for (int i = 0; i < REF_COUNT; i++) {
        int got = 0;
        for (int b = 0; b < REF[i].frame_len; b++) {
            if (nano_rx_feed(&rx, REF[i].frame[b]) == NANO_RX_PACKET) {
                got++;
                char msg[96];
                snprintf(msg, sizeof(msg), "%s: код команды", REF[i].what);
                ASSERT_EQ(REF[i].cmd, rx.packet[0], msg);
                snprintf(msg, sizeof(msg), "%s: длина данных", REF[i].what);
                ASSERT_EQ(REF[i].pl_len, rx.packet_len - 1, msg);
                snprintf(msg, sizeof(msg), "%s: данные", REF[i].what);
                ASSERT_EQ(0, memcmp(&rx.packet[1], REF[i].pl, REF[i].pl_len), msg);
            }
        }
        ASSERT_EQ(1, got, "ровно один пакет на кадр");
    }
    ASSERT_EQ(REF_COUNT, (int)rx.packets, "счётчик пакетов");
    ASSERT_EQ(0, (int)(rx.crc_errors + rx.junk), "ни ошибок, ни мусора");
}

/* Обрывок кадра перед целым: ведущий 0x00 закрывает обрывок, и целый кадр
   не пропадает (ADR-0032) */
void test_resync_after_fragment(void) {
    printf("--- test_resync_after_fragment ---\n");
    nano_rx_t rx;
    nano_rx_init(&rx);
    const uint8_t fragment[] = { 0x06, 0x01, 0xFF };          /* начало кадра газа без конца */
    int packets = 0;
    feed_all(&rx, fragment, sizeof(fragment), &packets, 0);
    feed_all(&rx, REF[1].frame, REF[1].frame_len, &packets, 0);
    ASSERT_EQ(1, packets, "E-STOP после обрывка разобран");
    ASSERT_EQ(CMD_EMERGENCY_STOP, rx.packet[0], "и это E-STOP");
    ASSERT_EQ(1, (int)rx.junk, "обрывок посчитан мусором");
}

void test_crc_error_counted(void) {
    printf("--- test_crc_error_counted ---\n");
    nano_rx_t rx;
    nano_rx_init(&rx);
    uint8_t bad[16];
    memcpy(bad, REF[3].frame, REF[3].frame_len);
    bad[4] ^= 0x01;                                            /* газ 1023 → 1022: CRC не сойдётся */
    int packets = 0, texts = 0;
    feed_all(&rx, bad, REF[3].frame_len, &packets, &texts);
    ASSERT_EQ(0, packets, "испорченный кадр не принят");
    ASSERT_EQ(0, texts, "и не показан как текст");
    ASSERT_EQ(1, (int)rx.crc_errors, "посчитан как ошибка CRC");
    feed_all(&rx, REF[0].frame, REF[0].frame_len, &packets, 0);
    ASSERT_EQ(1, packets, "следующий кадр разобран");
}

void test_debug_text(void) {
    printf("--- test_debug_text ---\n");
    nano_rx_t rx;
    nano_rx_init(&rx);
    const char *line = "G:120 B:0 T:96 P:96 F:7812";
    int texts = 0;
    feed_all(&rx, (const uint8_t *)"\0", 1, 0, &texts);
    feed_all(&rx, (const uint8_t *)line, (int)strlen(line), 0, &texts);
    feed_all(&rx, (const uint8_t *)"\0", 1, 0, &texts);
    ASSERT_EQ(1, texts, "строка отладки Nano показана, а не проглочена");
    ASSERT_EQ((int)strlen(line), rx.text_len, "длина строки");
    ASSERT_EQ(0, memcmp(rx.unit, line, strlen(line)), "текст как есть");
    ASSERT_EQ(0, rx.text_cut, "не обрезана");

    uint8_t longline[200];
    memset(longline, 'x', sizeof(longline));
    texts = 0;
    feed_all(&rx, longline, sizeof(longline), 0, &texts);
    feed_all(&rx, (const uint8_t *)"\0", 1, 0, &texts);
    ASSERT_EQ(1, texts, "заставка длиннее буфера — тоже текст");
    ASSERT_EQ(NANO_TEXT_MAX, rx.text_len, "сохранено NANO_TEXT_MAX байт");
    ASSERT_EQ(1, rx.text_cut, "с пометкой «обрезано»");
}

void test_junk_and_empty_units(void) {
    printf("--- test_junk_and_empty_units ---\n");
    nano_rx_t rx;
    nano_rx_init(&rx);
    const uint8_t zeros[] = { 0x00, 0x00, 0x00 };
    int packets = 0, texts = 0;
    feed_all(&rx, zeros, sizeof(zeros), &packets, &texts);
    ASSERT_EQ(0, packets + texts, "пустые единицы — ничего");
    ASSERT_EQ(0, (int)(rx.junk + rx.crc_errors), "и не ошибка");
    const uint8_t junk[] = { 0x05, 0x80, 0x81, 0x00 };        /* оборванный COBS, непечатное */
    feed_all(&rx, junk, sizeof(junk), &packets, &texts);
    ASSERT_EQ(0, packets + texts, "мусор не пакет и не текст");
    ASSERT_EQ(1, (int)rx.junk, "мусор посчитан");
}

/* Кадр телеметрии v5: 57 байт данных, в них нули — COBS их прячет */
void test_telemetry_frame_roundtrip(void) {
    printf("--- test_telemetry_frame_roundtrip ---\n");
    telemetry_packet_t t;
    memset(&t, 0, sizeof(t));
    t.proto_major = PROTO_VERSION_MAJOR;
    t.current_ma_l = -977;
    t.uptime_ms = 0x00010203u;
    uint8_t frame[PROTO_MAX_FRAME];
    uint16_t n = nano_frame_build(RSP_TELEMETRY, (const uint8_t *)&t, sizeof(t), frame, sizeof(frame));
    ASSERT_EQ(sizeof(t) + 6, n, "кадр: данные + код + CRC + COBS + два разделителя");
    nano_rx_t rx;
    nano_rx_init(&rx);
    int packets = 0;
    feed_all(&rx, frame, n, &packets, 0);
    ASSERT_EQ(1, packets, "телеметрия разобрана");
    ASSERT_EQ(RSP_TELEMETRY, rx.packet[0], "код RSP_TELEMETRY");
    ASSERT_EQ(0, memcmp(&rx.packet[1], &t, sizeof(t)), "данные байт в байт");
}

/* Кадр предельной длины: PROTO_MAX_PAYLOAD байт данных — 63 байта
   пакета и ровно PROTO_MAX_ENCODED (64) байта COBS. Единица такой длины —
   кадр, а не текст: так решают мост (server.py) и сама Nano
   (app_protocol.cpp). Данные без нулей — худший случай COBS, с нулями —
   обычный. */
void test_max_payload_frame(void) {
    printf("--- test_max_payload_frame ---\n");
    static const uint8_t fills[] = { 0xFF, 0x00, 0x5A };
    for (size_t f = 0; f < sizeof(fills); f++) {
        uint8_t pl[PROTO_MAX_PAYLOAD];
        memset(pl, fills[f], sizeof(pl));
        pl[0] = PROTO_VERSION_MAJOR;
        uint8_t frame[PROTO_MAX_FRAME];
        uint16_t n = nano_frame_build(RSP_TELEMETRY, pl, sizeof(pl), frame, sizeof(frame));
        ASSERT_EQ(PROTO_MAX_FRAME, n, "кадр предельной длины собран: 66 байт в линии");
        nano_rx_t rx;
        nano_rx_init(&rx);
        int packets = 0, texts = 0;
        feed_all(&rx, frame, n, &packets, &texts);
        ASSERT_EQ(1, packets, "кадр предельной длины разобран");
        ASSERT_EQ(0, texts, "и не принят за строку отладки");
        ASSERT_EQ(0, (int)(rx.junk + rx.crc_errors), "и не посчитан мусором");
        ASSERT_EQ(1 + PROTO_MAX_PAYLOAD, rx.packet_len, "пакет: код и все данные");
        ASSERT_EQ(0, memcmp(&rx.packet[1], pl, sizeof(pl)), "данные байт в байт");
    }
}

int main(void) {
    printf("=== test_nano_frame ===\n");
    test_crc_reference();
    test_build_matches_bridge();
    test_build_refuses();
    test_parse_reference_frames();
    test_resync_after_fragment();
    test_crc_error_counted();
    test_debug_text();
    test_junk_and_empty_units();
    test_telemetry_frame_roundtrip();
    test_max_payload_frame();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
