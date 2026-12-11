/**
 * @file test_web_bridge.cpp
 * @brief Мост на ESP32: веб ↔ Nano так же, как tools/gui/server.py
 *
 * Отправленные в линию кадры разбираются обратно тем же разборщиком, что
 * и входящий поток (nano_rx). JSON для веба сравнивается строкой целиком:
 * его ключи и значения сверены с мостом отдельно (check_json_vs_bridge.py),
 * здесь проверяется, что, кому и в каком порядке уходит.
 */
#include <stdio.h>
#include <string.h>
#include "web_bridge.h"
#include "web_json.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)
#define ASSERT_STR(exp, got, msg) do { if (strcmp((exp), (got)) == 0) pass++; else { \
    printf("  FAIL: %s\n    exp=%s\n    got=%s\n", msg, (exp), (got)); fail++; } } while (0)

/* ==== Линия к Nano: что ушло ==== */

#define SENT_MAX 64
static struct { uint8_t cmd; uint8_t pl[PROTO_MAX_PAYLOAD]; uint8_t len; } sent[SENT_MAX];
static int sent_n;
static nano_rx_t wire;

static void capture_nano(const uint8_t *frame, uint16_t len, void *ctx) {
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

static int count_sent(uint8_t cmd) {
    int n = 0;
    for (int i = 0; i < sent_n; i++) if (sent[i].cmd == cmd) n++;
    return n;
}

/** Последняя LINK_STATUS: бит «телефон подключён»; −1 — не уходила */
static int last_remote(void) {
    for (int i = sent_n - 1; i >= 0; i--)
        if (sent[i].cmd == CMD_LINK_STATUS) return sent[i].pl[0];
    return -1;
}

/* ==== Веб: что ушло каждому клиенту ==== */

#define MSG_MAX 32
static struct { uint8_t client; char json[WEB_BRIDGE_JSON_MAX]; } msgs[MSG_MAX];
static int msg_n;

static void capture_web(uint8_t client, const char *json, size_t len, void *ctx) {
    (void)ctx;
    if (msg_n < MSG_MAX) {
        msgs[msg_n].client = client;
        memcpy(msgs[msg_n].json, json, len);
        msgs[msg_n].json[len] = 0;
        msg_n++;
    }
}

static void expect_msg(int i, uint8_t client, const char *json, const char *what) {
    if (i >= msg_n) {
        printf("  FAIL: %s — сообщения %d нет (всего %d)\n", what, i, msg_n);
        fail++;
        return;
    }
    ASSERT_EQ(client, msgs[i].client, what);
    ASSERT_STR(json, msgs[i].json, what);
}

/* ==== Мост и Nano ==== */

static web_bridge_t B;

static void reset(uint8_t rule) {
    sent_n = 0;
    msg_n = 0;
    nano_rx_init(&wire);
    web_bridge_init(&B, capture_nano, 0, capture_web, 0, "RS485", 250000, rule);
}

static void clear(void) { sent_n = 0; msg_n = 0; }

static void nano_says(uint8_t rsp, const uint8_t *pl, uint8_t len, uint32_t now) {
    uint8_t frame[PROTO_MAX_FRAME];
    uint16_t n = nano_frame_build(rsp, pl, len, frame, sizeof(frame));
    web_bridge_nano_rx(&B, frame, n, now);
}

static telemetry_packet_t T;

static void tlm_good(uint32_t now) {
    memset(&T, 0, sizeof(T));
    T.proto_major = PROTO_VERSION_MAJOR;
    T.current_ma_l = TLM_CURRENT_NO_DATA;
    T.current_ma_r = TLM_CURRENT_NO_DATA;
    T.uptime_ms = now;
    nano_says(RSP_TELEMETRY, (const uint8_t *)&T, sizeof(T), now);
}

static const char *tlm_json(void) {
    static char j[WEB_BRIDGE_JSON_MAX];
    web_json_telemetry(&T, sizeof(T), j, sizeof(j));
    return j;
}

/** Кадр телеметрии длиной len с первым байтом major — как от прошивки другой версии */
static void tlm_other(uint8_t len, uint8_t major, uint32_t now) {
    uint8_t pl[PROTO_MAX_PAYLOAD];
    memset(pl, 0, sizeof(pl));
    if (len > 0) pl[0] = major;
    nano_says(RSP_TELEMETRY, pl, len, now);
}

static void says(uint8_t client, const char *json, uint32_t now) {
    web_bridge_client_message(&B, client, json, strlen(json), now);
}

#define ST_NEVER "{\"type\":\"status\",\"state\":\"disconnected\",\"port\":\"RS485\",\"baud\":250000," \
                 "\"error\":\"от Nano не было ни одного пакета\"}"
#define ST_OK    "{\"type\":\"status\",\"state\":\"connected\",\"port\":\"RS485\",\"baud\":250000,\"error\":null}"
#define ST_LOST  "{\"type\":\"status\",\"state\":\"disconnected\",\"port\":\"RS485\",\"baud\":250000," \
                 "\"error\":\"нет пакетов от Nano дольше 0,5 с\"}"
#define ERR_V4   "телеметрия 57 байт, ESP32 ждёт протокол 5.x (от 57 байт): " \
                 "прошивка говорит протоколом 4.x: обновите прошивку"
#define ST_V4    "{\"type\":\"status\",\"state\":\"connected\",\"port\":\"RS485\",\"baud\":250000," \
                 "\"error\":\"" ERR_V4 "\"}"
#define CTRL_FREE "{\"type\":\"control\",\"you\":false,\"held\":false}"
#define CTRL_MINE "{\"type\":\"control\",\"you\":true,\"held\":true}"
#define CTRL_THEIRS "{\"type\":\"control\",\"you\":false,\"held\":true}"

/* ==== Тесты ==== */

void test_open_gets_status_and_control(void) {
    printf("--- test_open_gets_status_and_control ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    ASSERT_EQ(2, msg_n, "новой вкладке — два сообщения: Nano ещё молчит, телеметрии нет");
    expect_msg(0, 0, ST_NEVER, "состояние связи: пакетов от Nano не было");
    expect_msg(1, 0, CTRL_FREE, "управление свободно");
    ASSERT_EQ(1, web_bridge_pages_open(&B), "одна страница");
}

void test_telemetry_to_all_and_replay(void) {
    printf("--- test_telemetry_to_all_and_replay ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    clear();
    tlm_good(10);
    ASSERT_EQ(2, msg_n, "первый кадр: связь появилась и сам кадр");
    expect_msg(0, 0, ST_OK, "сначала — на связи");
    expect_msg(1, 0, tlm_json(), "потом — телеметрия");

    clear();
    web_bridge_client_open(&B, 1, 20);
    ASSERT_EQ(3, msg_n, "второй вкладке — связь, последний кадр, управление");
    expect_msg(0, 1, ST_OK, "на связи");
    expect_msg(1, 1, tlm_json(), "последний кадр — как у моста");
    expect_msg(2, 1, CTRL_FREE, "управление свободно");

    clear();
    tlm_good(110);
    ASSERT_EQ(2, msg_n, "кадр — обеим вкладкам, связь не менялась");
    expect_msg(0, 0, tlm_json(), "первой");
    expect_msg(1, 1, tlm_json(), "второй");
}

/* Прошивка Nano 5.0–5.2: кадр 57 байт без полей руля (ADR-0053). Это не
   «другая версия»: кадр разбирается, у полей руля — null, и у новой
   вкладки тоже. */
void test_telemetry_from_nano_before_5_3(void) {
    printf("--- test_telemetry_from_nano_before_5_3 ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    clear();
    memset(&T, 0, sizeof(T));
    T.proto_major = PROTO_VERSION_MAJOR;
    T.current_ma_l = TLM_CURRENT_NO_DATA;
    T.current_ma_r = TLM_CURRENT_NO_DATA;
    T.uptime_ms = 10;
    T.steer_force = 5;              /* за краем 57 байт: в линию не уйдёт */
    T.steer_pos = 9;
    nano_says(RSP_TELEMETRY, (const uint8_t *)&T, TLM_V5_MIN_SIZE, 10);
    ASSERT_EQ(2, msg_n, "связь и кадр — как с прошивкой 5.3");
    expect_msg(0, 0, ST_OK, "на связи, а не «другая версия»");
    static char j[WEB_BRIDGE_JSON_MAX];
    T.steer_force = TLM_STEER_NO_DATA;
    T.steer_pos = 0;
    web_json_telemetry(&T, TLM_V5_MIN_SIZE, j, sizeof(j));
    expect_msg(1, 0, j, "кадр — с null у полей руля");
    ASSERT_EQ(1, strstr(j, "\"steerPosAdc\":null") != 0, "положения в кадре нет — null");
    ASSERT_EQ(1, strstr(j, "\"steerForceRaw\":null") != 0, "усилия в кадре нет — null");

    clear();
    web_bridge_client_open(&B, 1, 20);
    expect_msg(1, 1, j, "новой вкладке — тот же кадр, тоже с null");
}

void test_link_lost_and_back(void) {
    printf("--- test_link_lost_and_back ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    tlm_good(0);
    clear();
    web_bridge_tick(&B, NANO_LINK_LOST_MS - 1);
    ASSERT_EQ(0, msg_n, "499 мс тишины — ещё на связи");
    web_bridge_tick(&B, NANO_LINK_LOST_MS);
    ASSERT_EQ(1, msg_n, "500 мс — связь потеряна");
    expect_msg(0, 0, ST_LOST, "вкладка видит потерю, а не старые числа");
    clear();
    web_bridge_tick(&B, NANO_LINK_LOST_MS + 100);
    ASSERT_EQ(0, msg_n, "о потере — один раз");

    web_bridge_client_open(&B, 1, 700);
    ASSERT_EQ(2, msg_n, "новой вкладке при потере — без последнего кадра");
    expect_msg(0, 1, ST_LOST, "связь потеряна");
    expect_msg(1, 1, CTRL_FREE, "и управление");

    clear();
    tlm_good(800);
    ASSERT_EQ(4, msg_n, "связь вернулась: обеим — на связи, потом кадр");
    expect_msg(0, 0, ST_OK, "первой — на связи");
    expect_msg(1, 1, ST_OK, "второй — на связи");
    expect_msg(2, 0, tlm_json(), "первой — кадр");
    expect_msg(3, 1, tlm_json(), "второй — кадр");
}

void test_other_version(void) {
    printf("--- test_other_version ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    clear();
    tlm_other(57, 4, 10);
    ASSERT_EQ(2, msg_n, "кадр другой версии: запись в журнал и состояние");
    expect_msg(0, 0, "{\"type\":\"log\",\"message\":\"[ТЕЛЕМЕТРИЯ] " ERR_V4 "\"}",
               "в журнал — что обновить");
    expect_msg(1, 0, ST_V4, "на связи, но с объяснением");
    clear();
    tlm_other(57, 4, 110);
    ASSERT_EQ(0, msg_n, "тот же отказ — не 10 раз в секунду");

    /* Газ вслепую не уходит, а об отказе — один раз */
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":300}", 120);
    ASSERT_EQ(0, count_sent(CMD_SET_GAS_VIRTUAL), "газ не переслан");
    ASSERT_EQ(2, msg_n, "управление взято, отказ в журнал");
    expect_msg(0, 0, CTRL_MINE, "первая команда берёт свободное управление");
    expect_msg(1, 0, "{\"type\":\"log\",\"message\":\"[ESP32] газ, стенд, снятие E-STOP и запись "
                     "настроек не пересылаются, пока телеметрия не читается: " ERR_V4 "\"}",
               "почему не переслан");
    clear();
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":300}", 130);
    says(0, "{\"cmd\":\"setParam\",\"offset\":10,\"size\":1,\"value\":1}", 140);
    says(0, "{\"cmd\":\"releaseEstop\"}", 150);
    says(0, "{\"cmd\":\"benchOutputs\",\"bits\":1}", 160);
    ASSERT_EQ(0, msg_n, "об отказе — один раз");
    ASSERT_EQ(0, sent_n, "газ, настройки, снятие E-STOP, стенд — не пересланы");
    says(0, "{\"cmd\":\"setBrakeVirtual\",\"value\":1023}", 170);
    ASSERT_EQ(1, count_sent(CMD_SET_BRAKE_VIRTUAL), "тормоз пересылается всегда");

    clear();
    tlm_good(200);
    ASSERT_EQ(2, msg_n, "телеметрия читается: состояние без ошибки и кадр");
    expect_msg(0, 0, ST_OK, "ошибка снята");
    expect_msg(1, 0, tlm_json(), "кадр");
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":300}", 210);
    ASSERT_EQ(1, count_sent(CMD_SET_GAS_VIRTUAL), "газ снова пересылается");

    clear();
    tlm_other(57, 4, 300);
    ASSERT_EQ(2, msg_n, "отказ после годного кадра — снова в журнал");
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":300}", 310);
    ASSERT_EQ(3, msg_n, "и об отказе пересылки — снова");

    /* Подсказки — как у моста */
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    clear();
    tlm_other(57, 6, 10);
    expect_msg(1, 0, "{\"type\":\"status\",\"state\":\"connected\",\"port\":\"RS485\",\"baud\":250000,"
                     "\"error\":\"телеметрия 57 байт, ESP32 ждёт протокол 5.x (от 57 байт): "
                     "прошивка говорит протоколом 6.x: обновите ESP32\"}", "новее — обновить ESP32");
    clear();
    tlm_other(36, 3, 20);
    expect_msg(1, 0, "{\"type\":\"status\",\"state\":\"connected\",\"port\":\"RS485\",\"baud\":250000,"
                     "\"error\":\"телеметрия 36 байт, ESP32 ждёт протокол 5.x (от 57 байт): "
                     "похоже на протокол 3.x: обновите прошивку\"}", "36 байт — протокол 3.x");
    clear();
    tlm_other(40, PROTO_VERSION_MAJOR, 30);
    expect_msg(1, 0, "{\"type\":\"status\",\"state\":\"connected\",\"port\":\"RS485\",\"baud\":250000,"
                     "\"error\":\"телеметрия 40 байт, ESP32 ждёт протокол 5.x (от 57 байт): "
                     "кадр не той длины или версии\"}", "своя версия, но короче");
    clear();
    tlm_other(0, 0, 40);
    expect_msg(1, 0, "{\"type\":\"status\",\"state\":\"connected\",\"port\":\"RS485\",\"baud\":250000,"
                     "\"error\":\"телеметрия 0 байт, ESP32 ждёт протокол 5.x (от 57 байт): "
                     "кадр не той длины или версии\"}", "пустой кадр");
}

void test_one_controller(void) {
    printf("--- test_one_controller ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    web_bridge_client_open(&B, 1, 0);
    tlm_good(0);
    clear();

    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":100}", 10);
    ASSERT_EQ(2, msg_n, "управление взято — каждой вкладке своё");
    expect_msg(0, 0, CTRL_MINE, "первой — управляет она");
    expect_msg(1, 1, CTRL_THEIRS, "второй — управляет другая");
    ASSERT_EQ(1, count_sent(CMD_SET_GAS_VIRTUAL), "газ переслан");
    ASSERT_EQ(100, sent[sent_n - 1].pl[0] | (sent[sent_n - 1].pl[1] << 8), "значение газа");

    clear();
    says(1, "{\"cmd\":\"setGasVirtual\",\"value\":900}", 20);
    ASSERT_EQ(0, count_sent(CMD_SET_GAS_VIRTUAL), "газ не управляющей — не переслан");
    ASSERT_EQ(1, msg_n, "ей одной — отказ");
    expect_msg(0, 1, "{\"type\":\"nack\",\"cmd\":1,\"err\":241}", "NACK 0xF1, как у моста");
    clear();
    says(1, "{\"cmd\":\"setGasVirtual\",\"value\":900}", 500);
    ASSERT_EQ(0, msg_n, "повтор отказа — не чаще раза в секунду");
    says(1, "{\"cmd\":\"setGasVirtual\",\"value\":900}", 20 + CTL_REFUSAL_REPEAT_MS);
    ASSERT_EQ(1, msg_n, "через секунду — снова");

    clear();
    says(1, "{\"cmd\":\"emergencyStop\"}", 1030);
    ASSERT_EQ(1, count_sent(CMD_EMERGENCY_STOP), "E-STOP — от любой вкладки");
    ASSERT_EQ(0, msg_n, "E-STOP управление не берёт");

    clear();
    says(1, "{\"cmd\":\"takeControl\"}", 1040);
    ASSERT_EQ(2, msg_n, "передача управления — обеим");
    expect_msg(0, 0, CTRL_THEIRS, "первая больше не управляет");
    expect_msg(1, 1, CTRL_MINE, "вторая управляет");
    ASSERT_EQ(0, sent_n - count_sent(CMD_EMERGENCY_STOP) - count_sent(CMD_LINK_STATUS),
              "takeControl в Nano не уходит");
    clear();
    says(1, "{\"cmd\":\"takeControl\"}", 1045);
    ASSERT_EQ(0, msg_n, "уже управляет — рассылки нет");

    clear();
    web_bridge_client_close(&B, 1, 1050);
    ASSERT_EQ(1, msg_n, "управляющая ушла — оставшейся");
    expect_msg(0, 0, CTRL_FREE, "управление свободно");
    ASSERT_EQ(1, web_bridge_pages_open(&B), "одна страница");
}

void test_estop_until_confirmed(void) {
    printf("--- test_estop_until_confirmed ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    tlm_good(1000);                     /* Nano на связи всё время проверки */
    clear();
    says(0, "{\"cmd\":\"emergencyStop\"}", 1000);
    ASSERT_EQ(1, count_sent(CMD_EMERGENCY_STOP), "E-STOP ушёл сразу");
    web_bridge_tick(&B, 1000 + NANO_ESTOP_FAST_MS - 1);
    ASSERT_EQ(1, count_sent(CMD_EMERGENCY_STOP), "до 100 мс — не повторяется");
    web_bridge_tick(&B, 1000 + NANO_ESTOP_FAST_MS);
    ASSERT_EQ(2, count_sent(CMD_EMERGENCY_STOP), "нет ACK — ESP32 повторяет сама (§3.2)");

    clear();
    uint8_t ack = CMD_EMERGENCY_STOP;
    nano_says(RSP_ACK, &ack, 1, 1150);
    ASSERT_EQ(1, msg_n, "ACK — вебу");
    expect_msg(0, 0, "{\"type\":\"ack\",\"cmd\":4}", "кнопка веба видит подтверждение");
    web_bridge_tick(&B, 1500);
    ASSERT_EQ(0, count_sent(CMD_EMERGENCY_STOP), "подтверждён — повторов нет");
}

void test_remote_rules(void) {
    printf("--- test_remote_rules ---\n");
    /* (а) открыта хоть одна страница */
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    ASSERT_EQ(1, last_remote(), "страница открылась — LINK_STATUS сразу, телефон есть");
    clear();
    web_bridge_client_open(&B, 1, 5);
    ASSERT_EQ(-1, last_remote(), "вторая страница — ничего не меняет");
    web_bridge_client_close(&B, 0, 10);
    ASSERT_EQ(-1, last_remote(), "закрылась одна из двух — телефон есть");
    web_bridge_client_close(&B, 1, 20);
    ASSERT_EQ(0, last_remote(), "закрылась последняя — LINK_STATUS сразу, телефона нет");

    /* (в) открыта страница, которая держит управление */
    reset(WEB_REMOTE_CONTROLLER);
    web_bridge_client_open(&B, 0, 0);
    ASSERT_EQ(0, last_remote(), "страница только смотрит — телефона нет");
    clear();
    says(0, "{\"cmd\":\"getTelemetry\"}", 10);
    ASSERT_EQ(-1, last_remote(), "запрос телеметрии управление не берёт");
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":0}", 20);
    ASSERT_EQ(1, last_remote(), "взяла управление — LINK_STATUS сразу, телефон есть");
    clear();
    web_bridge_client_open(&B, 1, 30);
    says(1, "{\"cmd\":\"takeControl\"}", 40);
    ASSERT_EQ(-1, last_remote(), "управление перешло — телефон всё равно есть");
    web_bridge_client_close(&B, 1, 50);
    ASSERT_EQ(0, last_remote(), "управляющая закрылась — телефона нет, хотя первая открыта");

    /* Раз в 200 мс — в любом случае (§3.8) */
    clear();
    web_bridge_tick(&B, 50 + NANO_LINK_STATUS_MS);
    ASSERT_EQ(1, count_sent(CMD_LINK_STATUS), "период LINK_STATUS");
}

void test_responses_to_all(void) {
    printf("--- test_responses_to_all ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    web_bridge_client_open(&B, 1, 0);
    tlm_good(0);
    clear();
    uint8_t ack = CMD_SAVE_SETTINGS;
    nano_says(RSP_ACK, &ack, 1, 10);
    uint8_t nack[2] = { CMD_SET_PARAM, 0x06 };
    nano_says(RSP_NACK, nack, 2, 20);
    nano_says(RSP_PONG, 0, 0, 30);
    ASSERT_EQ(6, msg_n, "три ответа — обеим вкладкам");
    expect_msg(0, 0, "{\"type\":\"ack\",\"cmd\":17}", "ACK первой");
    expect_msg(1, 1, "{\"type\":\"ack\",\"cmd\":17}", "ACK второй");
    expect_msg(2, 0, "{\"type\":\"nack\",\"cmd\":16,\"err\":6}", "NACK «только на стоянке»");
    expect_msg(4, 0, "{\"type\":\"pong\"}", "PONG");

    /* Описание поля реестра: номер 3 из 136, id 0x0A06, смещение 200,
       тип 2, флаги 0x10, пределы 4500…5500, значение 5000, имя adc_ref_mv */
    uint8_t p[RSP_PARAM_HEAD + 10];
    memset(p, 0, sizeof(p));
    p[0] = 3;   p[2] = 136;  p[4] = 0x06; p[5] = 0x0A; p[6] = 200;
    p[8] = 2;   p[9] = 0x10;
    p[10] = 0x94; p[11] = 0x11;            /* 4500 */
    p[14] = 0x7C; p[15] = 0x15;            /* 5500 */
    p[18] = 0x88; p[19] = 0x13;            /* 5000 */
    p[22] = 10;
    memcpy(&p[RSP_PARAM_HEAD], "adc_ref_mv", 10);
    clear();
    nano_says(RSP_PARAM, p, sizeof(p), 40);
    ASSERT_EQ(2, msg_n, "параметр — обеим");
    expect_msg(0, 0, "{\"type\":\"param\",\"index\":3,\"count\":136,\"id\":2566,\"offset\":200,"
                     "\"ptype\":2,\"flags\":16,\"min\":4500,\"max\":5500,\"value\":5000,"
                     "\"name\":\"adc_ref_mv\"}", "описание поля");
    clear();
    nano_says(RSP_PARAM, p, RSP_PARAM_HEAD - 1, 50);
    nano_says(RSP_NACK, nack, 1, 60);
    nano_says(RSP_ACK, 0, 0, 70);
    ASSERT_EQ(0, msg_n, "короткие ответы не пересылаются, как у моста");
}

void test_debug_text(void) {
    printf("--- test_debug_text ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    tlm_good(0);
    clear();
    const char *line = "\r\nDBG gas=12 pwm=0\r\n";
    web_bridge_nano_rx(&B, (const uint8_t *)line, strlen(line), 10);
    uint8_t z = PROTO_DELIMITER;
    web_bridge_nano_rx(&B, &z, 1, 10);
    ASSERT_EQ(1, msg_n, "строка отладки — в журнал");
    expect_msg(0, 0, "{\"type\":\"log\",\"message\":\"DBG gas=12 pwm=0\"}",
               "пробелы и переводы строк по краям убраны, как у моста");
    clear();
    web_bridge_nano_rx(&B, (const uint8_t *)"\r\n", 2, 20);
    web_bridge_nano_rx(&B, &z, 1, 20);
    ASSERT_EQ(0, msg_n, "пустая строка — не сообщение");
}

/* ====================================================================
 *  Разрешение запуска (ADR-0048): PIN, доверенные устройства, «40 минут»
 * ==================================================================== */

static uint8_t rnd_counter;
static void fake_random(uint8_t *buf, size_t n, void *ctx) {
    (void)ctx;
    for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)(0xA0 + rnd_counter++);
}

static void auth_setup(uint8_t grace) {
    auth_store_t s;
    memset(&s, 0, sizeof(s));
    strcpy(s.pin, "4821");
    rnd_counter = 0;
    web_bridge_auth_setup(&B, &s, grace, fake_random, 0);
}

/** Кадр телеметрии с состоянием супервизора и временем работы Nano */
static void tlm_state(uint8_t st, uint32_t up, uint32_t now) {
    memset(&T, 0, sizeof(T));
    T.proto_major = PROTO_VERSION_MAJOR;
    T.current_ma_l = TLM_CURRENT_NO_DATA;
    T.current_ma_r = TLM_CURRENT_NO_DATA;
    T.uptime_ms = up;
    T.state = st;
    nano_says(RSP_TELEMETRY, (const uint8_t *)&T, sizeof(T), now);
}

#define TOKEN_A "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"

void test_unlock_needs_pin(void) {
    printf("--- test_unlock_needs_pin ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    auth_setup(0);
    web_bridge_client_open(&B, 0, 0);
    tlm_state(3, 100, 0);
    clear();
    says(0, "{\"cmd\":\"unlock\"}", 10);
    web_bridge_tick(&B, 20);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "без PIN UNLOCK не уходит");
    expect_msg(1, 0, "{\"type\":\"nack\",\"cmd\":8,\"err\":242}", "вкладке — «нужен PIN» (0xF2)");
    clear();
    says(0, "{\"cmd\":\"unlock\",\"pin\":\"1111\"}", 30);
    web_bridge_tick(&B, 40);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "неверный PIN — нет");
    expect_msg(0, 0, "{\"type\":\"nack\",\"cmd\":8,\"err\":243}", "«неверный PIN» (0xF3)");
    clear();
    says(0, "{\"cmd\":\"unlock\",\"pin\":\"4821\"}", 50);
    web_bridge_tick(&B, 60);
    ASSERT_EQ(1, count_sent(CMD_UNLOCK), "верный PIN — UNLOCK ушёл");
    ASSERT_EQ(0, msg_n, "метку не просили — ответ даст Nano своим ACK");
    tlm_state(0, 200, 70);
    clear();
    for (uint32_t t = 80; t < 400; t += 10) web_bridge_tick(&B, t);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "Nano вышла из START_LOCK — повторов нет");

    /* Пять неверных подряд — пауза */
    reset(WEB_REMOTE_ANY_PAGE);
    auth_setup(0);
    web_bridge_client_open(&B, 0, 0);
    tlm_state(3, 100, 0);
    for (int i = 0; i < AUTH_TRIES_MAX; i++) says(0, "{\"cmd\":\"unlock\",\"pin\":\"0000\"}", 10);
    clear();
    says(0, "{\"cmd\":\"unlock\",\"pin\":\"4821\"}", 20);
    expect_msg(0, 0, "{\"type\":\"nack\",\"cmd\":8,\"err\":244}", "«много попыток, подождите» (0xF4)");
    web_bridge_tick(&B, 30);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "даже верный — не сейчас");
}

void test_trusted_device(void) {
    printf("--- test_trusted_device ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    auth_setup(0);
    web_bridge_client_open(&B, 0, 0);
    tlm_state(3, 100, 0);
    clear();
    says(0, "{\"cmd\":\"unlock\",\"pin\":\"4821\",\"remember\":true,\"label\":\"Android Chrome\"}", 10);
    expect_msg(1, 0, "{\"type\":\"token\",\"token\":\"" TOKEN_A "\"}", "метка устройства — этой вкладке");
    ASSERT_EQ(1, B.auth.dirty, "оболочке — записать метку во флеш");
    ASSERT_STR("Android Chrome", B.auth.store.labels[0], "с подписью от браузера");

    /* ESP32 перезапустилась; страница подключается и предъявляет метку */
    auth_store_t saved = B.auth.store;
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_auth_setup(&B, &saved, 0, fake_random, 0);
    web_bridge_client_open(&B, 0, 0);
    tlm_state(3, 100, 0);
    clear();
    says(0, "{\"cmd\":\"hello\",\"token\":\"" TOKEN_A "\"}", 10);
    web_bridge_tick(&B, 20);
    ASSERT_EQ(1, count_sent(CMD_UNLOCK), "доверенное устройство подключилось — UNLOCK сам");
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&B.arb), "приветствие управление не берёт");

    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_auth_setup(&B, &saved, 0, fake_random, 0);
    web_bridge_client_open(&B, 0, 0);
    tlm_state(3, 100, 0);
    clear();
    says(0, "{\"cmd\":\"hello\",\"token\":\"00112233445566778899aabbccddeeff\"}", 10);
    web_bridge_tick(&B, 20);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "чужая метка — нет");
    says(0, "{\"cmd\":\"unlock\",\"token\":\"" TOKEN_A "\"}", 30);
    web_bridge_tick(&B, 40);
    ASSERT_EQ(1, count_sent(CMD_UNLOCK), "кнопка с меткой — разрешено без PIN");

    /* Запретили с пульта; телефон переподключился — запрет держится */
    tlm_state(0, 200, 50);
    says(0, "{\"cmd\":\"lock\"}", 60);
    uint8_t ack = CMD_LOCK;
    nano_says(RSP_ACK, &ack, 1, 70);
    tlm_state(3, 300, 80);
    web_bridge_client_close(&B, 0, 90);
    web_bridge_client_open(&B, 0, 100);
    clear();
    says(0, "{\"cmd\":\"hello\",\"token\":\"" TOKEN_A "\"}", 110);
    for (uint32_t t = 120; t < 1200; t += 10) web_bridge_tick(&B, t);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "после «Запретить» переподключение запуск не разрешает");
    says(0, "{\"cmd\":\"unlock\",\"token\":\"" TOKEN_A "\"}", 1200);
    web_bridge_tick(&B, 1210);
    ASSERT_EQ(1, count_sent(CMD_UNLOCK), "нажали «Разрешить» — разрешено");
}

void test_unlock_follows_the_car(void) {
    printf("--- test_unlock_follows_the_car ---\n");
    /* «40 минут»: оболочка решила по часам, что простой короткий */
    reset(WEB_REMOTE_ANY_PAGE);
    auth_setup(1);
    tlm_state(3, 100, 0);
    clear();
    web_bridge_tick(&B, 10);
    ASSERT_EQ(1, count_sent(CMD_UNLOCK), "простой короткий — UNLOCK без PIN");
    tlm_state(1, 200, 20);

    /* LOCK из веба, Nano подтвердила: разрешение кончилось */
    web_bridge_client_open(&B, 0, 30);
    says(0, "{\"cmd\":\"lock\"}", 40);
    ASSERT_EQ(1, count_sent(CMD_LOCK), "LOCK переслан");
    uint8_t ack = CMD_LOCK;
    nano_says(RSP_ACK, &ack, 1, 50);
    tlm_state(3, 300, 60);
    clear();
    for (uint32_t t = 70; t < 300; t += 10) web_bridge_tick(&B, t);
    ASSERT_EQ(0, count_sent(CMD_UNLOCK), "после LOCK UNLOCK сам не уходит");

    /* Сброс Nano при действующем разрешении — UNLOCK сам */
    reset(WEB_REMOTE_ANY_PAGE);
    auth_setup(1);
    tlm_state(1, 5000, 0);                      /* едем, разрешение продолжается */
    tlm_state(3, 40, 10);                       /* Nano сбросилась */
    clear();
    web_bridge_tick(&B, 20);
    ASSERT_EQ(1, count_sent(CMD_UNLOCK), "Nano сбросилась — UNLOCK сам");
}

void test_bad_and_unknown(void) {
    printf("--- test_bad_and_unknown ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_client_open(&B, 0, 0);
    clear();
    says(0, "not json", 10);
    ASSERT_EQ(1, (long)B.bad_msgs, "не JSON — счётчик");
    says(0, "{\"cmd\":\"fly\"}", 20);
    ASSERT_EQ(1, (long)B.unknown_msgs, "неизвестная команда — счётчик");
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":\"x\"}", 30);
    ASSERT_EQ(2, (long)B.bad_msgs, "неверные данные — счётчик");
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&B.arb), "и управление не взято");
    ASSERT_EQ(0, msg_n, "вебу — ничего");
    ASSERT_EQ(0, sent_n, "в Nano — ничего");

    says(3, "{\"cmd\":\"setGasVirtual\",\"value\":5}", 40);
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&B.arb), "неоткрытое место управление не берёт");
    says(CTL_MAX_CLIENTS, "{\"cmd\":\"emergencyStop\"}", 50);
    web_bridge_client_open(&B, CTL_MAX_CLIENTS, 60);
    web_bridge_client_close(&B, CTL_MAX_CLIENTS, 70);
    ASSERT_EQ(0, sent_n, "место вне таблицы — ничего в Nano");
    ASSERT_EQ(0, msg_n, "и вебу");

    /* Место открыто повторно без закрытия: прежнее соединение ушло */
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":5}", 80);
    ASSERT_EQ(0, ctl_controller(&B.arb), "первая страница управляет");
    clear();
    web_bridge_client_open(&B, 0, 90);
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&B.arb), "новое соединение на её месте — не управляет");
    ASSERT_EQ(1, web_bridge_pages_open(&B), "страница одна");
}

void test_worst_telemetry_fits(void) {
    printf("--- test_worst_telemetry_fits ---\n");
    /* Самая длинная запись числа: у знаковых полей — отрицательные из 0x80…,
       у беззнаковых — 0xFF… и 0x99… */
    static const uint8_t fill[] = { 0x80, 0xFF, 0x99 };
    size_t worst = 0;
    for (size_t i = 0; i < sizeof(fill); i++) {
        telemetry_packet_t t;
        memset(&t, fill[i], sizeof(t));
        t.proto_major = PROTO_VERSION_MAJOR;
        char j[WEB_BRIDGE_JSON_MAX];
        size_t n = web_json_telemetry(&t, sizeof(t), j, sizeof(j));
        ASSERT_EQ(1, n > 0, "кадр влез в буфер моста");
        if (n > worst) worst = n;
    }
    printf("  самая длинная телеметрия: %u байт из %u\n", (unsigned)worst, (unsigned)WEB_BRIDGE_JSON_MAX);
    ASSERT_EQ(1, worst + 256 < WEB_BRIDGE_JSON_MAX, "запас буфера — больше 256 байт на новые поля");
}

/* ==== Свет (ADR-0049): команды телефона — оболочке, рассылка — всем ==== */

static int lights_calls;
static uint8_t lights_client;
static web_lights_cmd_t lights_got;

static void on_lights(uint8_t client, const web_lights_cmd_t *cmd, void *ctx) {
    (void)ctx;
    lights_calls++;
    lights_client = client;
    lights_got = *cmd;
}

void test_lights_from_any_tab(void) {
    printf("--- test_lights_from_any_tab ---\n");
    reset(WEB_REMOTE_ANY_PAGE);
    web_bridge_lights_setup(&B, on_lights, 0);
    web_bridge_client_open(&B, 0, 0);
    web_bridge_client_open(&B, 1, 0);
    says(0, "{\"cmd\":\"setGasVirtual\",\"value\":10}", 10);      /* вкладка 0 берёт управление */
    clear();
    lights_calls = 0;
    says(1, "{\"cmd\":\"lights\",\"turn\":\"hazard\"}", 20);
    ASSERT_EQ(1, lights_calls, "свет — от любой вкладки, не только управляющей");
    ASSERT_EQ(1, lights_client, "от вкладки 1");
    ASSERT_EQ(TURN_HAZARD, lights_got.turn, "аварийка");
    ASSERT_EQ(0, sent_n, "в Nano ничего не ушло");
    ASSERT_EQ(0, msg_n, "отказа «не управляющий» нет");
    ASSERT_EQ(0, ctl_controller(&B.arb), "управление у вкладки 0 осталось");
    says(1, "{\"cmd\":\"lights\",\"mode\":\"high\"}", 30);
    ASSERT_EQ(1, lights_calls, "неверные данные — оболочке не передаются");

    clear();
    web_bridge_broadcast(&B, "{\"type\":\"lights\"}", 17);
    ASSERT_EQ(2, msg_n, "состояние света — обеим вкладкам");
    expect_msg(0, 0, "{\"type\":\"lights\"}", "вкладке 0");
    expect_msg(1, 1, "{\"type\":\"lights\"}", "вкладке 1");
    web_bridge_client_close(&B, 1, 40);
    clear();
    web_bridge_broadcast(&B, "{\"type\":\"lights\"}", 17);
    ASSERT_EQ(1, msg_n, "закрытой — нет");
}

int main(void) {
    test_open_gets_status_and_control();
    test_telemetry_to_all_and_replay();
    test_telemetry_from_nano_before_5_3();
    test_link_lost_and_back();
    test_other_version();
    test_one_controller();
    test_estop_until_confirmed();
    test_remote_rules();
    test_responses_to_all();
    test_debug_text();
    test_bad_and_unknown();
    test_unlock_needs_pin();
    test_trusted_device();
    test_unlock_follows_the_car();
    test_worst_telemetry_fits();
    test_lights_from_any_tab();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
