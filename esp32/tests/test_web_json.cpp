/**
 * @file test_web_json.cpp
 * @brief JSON веба на ESP32 — как у моста
 *
 * Два режима:
 *   ./test_web_json         — проверки с эталонами, посчитанными вручную;
 *   ./test_web_json --dump  — читает со stdin строки «T hex», «P hex»,
 *                             «C json», «N» и печатает ответы. Им пользуется
 *                             check_json_vs_bridge.py: сверяет телеметрию,
 *                             параметры и команды с кодом самого моста.
 */
#include <stdio.h>
#include <string.h>
#include "web_json.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)
#define ASSERT_STR(exp, got, msg) do { if (strcmp((exp), (got)) == 0) pass++; else { \
    printf("  FAIL: %s\n    exp=%s\n    got=%s\n", msg, (exp), (got)); fail++; } } while (0)

static web_cmd_t C;
static uint8_t parse(const char *json) { return web_json_parse(json, strlen(json), &C); }

void test_commands_like_bridge(void) {
    printf("--- test_commands_like_bridge ---\n");
    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"setGasVirtual\",\"value\":512}"), "газ");
    ASSERT_EQ(CMD_SET_GAS_VIRTUAL, C.cmd, "код газа");
    ASSERT_EQ(2, C.len, "два байта");
    ASSERT_EQ(0x00, C.payload[0], "512 младший байт");
    ASSERT_EQ(0x02, C.payload[1], "512 старший байт");
    parse("{\"cmd\":\"setBrakeVirtual\",\"value\":5000}");
    ASSERT_EQ(1023, C.payload[0] | (C.payload[1] << 8), "тормоз больше 1023 — 1023, как у моста");
    parse("{\"cmd\":\"setGasVirtual\",\"value\":-7}");
    ASSERT_EQ(0, C.payload[0] | (C.payload[1] << 8), "отрицательный газ — 0");
    parse("{\"cmd\":\"setGasVirtual\"}");
    ASSERT_EQ(0, C.payload[0] | (C.payload[1] << 8), "без значения — 0");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"setGasVirtual\",\"value\":null}"), "газ null — отказ, как int(None)");

    ASSERT_EQ(WEB_IN_COMMAND, parse(" { \"value\" : 300.9 , \"cmd\" : \"setGasVirtual\" } "),
              "пробелы и порядок ключей не важны");
    ASSERT_EQ(300, C.payload[0] | (C.payload[1] << 8), "дробь отбрасывается, как int()");

    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"setParam\",\"offset\":266,\"size\":2,\"value\":-2}"), "запись настройки");
    ASSERT_EQ(5, C.len, "смещение, размер, два байта");
    ASSERT_EQ(266, C.payload[0] | (C.payload[1] << 8), "смещение");
    ASSERT_EQ(2, C.payload[2], "размер");
    ASSERT_EQ(0xFFFE, C.payload[3] | (C.payload[4] << 8), "−2 в два байта — 0xFFFE");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"setParam\",\"offset\":266,\"value\":1}"), "без размера — отказ");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"setParam\",\"offset\":70000,\"size\":2,\"value\":1}"),
              "смещение не влезает в uint16 — отказ");

    parse("{\"cmd\":\"getParam\",\"index\":\"12\"}");
    ASSERT_EQ(12, C.payload[0] | (C.payload[1] << 8), "номер строкой — как int(\"12\")");
    parse("{\"cmd\":\"setTelemRate\"}");
    ASSERT_EQ(10, C.payload[0], "частота по умолчанию — 10");
    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"benchOutputs\"}"), "стенд без битов");
    ASSERT_EQ(0, C.len, "без битов — выключить стенд");
    parse("{\"cmd\":\"benchOutputs\",\"bits\":null}");
    ASSERT_EQ(0, C.len, "bits null — тоже выключить");
    parse("{\"cmd\":\"benchOutputs\",\"bits\":260}");
    ASSERT_EQ(1, C.len, "биты есть");
    ASSERT_EQ(4, C.payload[0], "260 & 0xFF = 4");
    parse("{\"cmd\":\"emergencyStop\"}");
    ASSERT_EQ(CMD_EMERGENCY_STOP, C.cmd, "E-STOP");
    ASSERT_EQ(0, C.len, "без данных");
}

void test_unlock_and_lock_names(void) {
    printf("--- test_unlock_and_lock_names ---\n");
    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"unlock\"}"), "разрешить запуск (ADR-0048)");
    ASSERT_EQ(CMD_UNLOCK, C.cmd, "код 0x08");
    ASSERT_EQ(0, C.len, "без данных: пароль проверяет ESP32, в Nano он не уходит");
    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"lock\"}"), "запретить запуск");
    ASSERT_EQ(CMD_LOCK, C.cmd, "код 0x09");

    /* Поля только для ESP32: мост их не читает, в Nano они не уходят */
    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"unlock\",\"pin\":\"4821\",\"remember\":true}"), "с PIN");
    ASSERT_STR("4821", C.pin, "PIN");
    ASSERT_EQ(1, C.remember, "запомнить устройство");
    ASSERT_EQ(0, C.len, "данных для Nano нет");
    parse("{\"cmd\":\"unlock\",\"pin\":\"12345678901\"}");
    ASSERT_STR("?", C.pin, "PIN длиннее шести — не совпадёт ни с каким, но попытку посчитают");
    parse("{\"cmd\":\"unlock\",\"token\":\"a0a1a2a3a4a5a6a7a8a9aaabacadaeaf\"}");
    ASSERT_STR("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf", C.token, "метка");
    ASSERT_STR("", C.pin, "PIN нет");
    ASSERT_EQ(0, C.remember, "запоминать нечего");
    parse("{\"cmd\":\"unlock\",\"token\":\"a0a1\"}");
    ASSERT_STR("", C.token, "метка не той длины — нет метки");
    ASSERT_EQ(WEB_IN_HELLO, parse("{\"cmd\":\"hello\",\"token\":\"00112233445566778899aabbccddeeff\"}"),
              "приветствие вкладки с меткой");
    ASSERT_STR("00112233445566778899aabbccddeeff", C.token, "метка");
    ASSERT_EQ(WEB_IN_HELLO, parse("{\"cmd\":\"hello\"}"), "без метки — тоже приветствие");
    ASSERT_STR("", C.token, "метки нет");

    /* Подпись нового доверенного устройства: чистит её start_auth, здесь —
       только не длиннее буфера */
    parse("{\"cmd\":\"unlock\",\"pin\":\"4821\",\"remember\":true,\"label\":\"Android Chrome\"}");
    ASSERT_STR("Android Chrome", C.label, "подпись");
    parse("{\"cmd\":\"unlock\",\"label\":\"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefgh\"}");
    ASSERT_STR("ABCDEFGHIJKLMNOPQRSTUVW", C.label, "длинная — начало");
    parse("{\"cmd\":\"unlock\",\"label\":5}");
    ASSERT_STR("", C.label, "не строкой — нет подписи");
    parse("{\"cmd\":\"unlock\"}");
    ASSERT_STR("", C.label, "нет — пусто");
}

void test_special_and_bad(void) {
    printf("--- test_special_and_bad ---\n");
    ASSERT_EQ(WEB_IN_TAKE_CONTROL, parse("{\"cmd\":\"takeControl\"}"), "передача управления");
    ASSERT_EQ(WEB_IN_UNKNOWN, parse("{\"cmd\":\"fly\"}"), "неизвестная команда — пропустить");
    ASSERT_EQ(WEB_IN_UNKNOWN, parse("{\"value\":1}"), "без имени — пропустить");
    ASSERT_EQ(WEB_IN_UNKNOWN, parse("{\"cmd\":5}"), "имя не строкой — пропустить");
    ASSERT_EQ(WEB_IN_BAD, parse("not json"), "не JSON — отказ");
    ASSERT_EQ(WEB_IN_BAD, parse("[\"cmd\"]"), "массив — отказ");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"ping\""), "оборванный объект — отказ");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"ping\",\"x\":{\"a\":1}}"), "вложенный объект — не наш формат");
    ASSERT_EQ(WEB_IN_COMMAND, parse("{\"cmd\":\"ping\",\"cmd\":\"getTelemetry\"}"), "повтор ключа");
    ASSERT_EQ(CMD_GET_TELEMETRY, C.cmd, "действует последний, как в dict");
    /* \u0000 — обычный символ строки, а не её конец: для моста "ping\x00" —
       другое имя, а ключ "cmd\x00x" — другой ключ */
    ASSERT_EQ(WEB_IN_UNKNOWN, parse("{\"cmd\":\"ping\\u0000\"}"), "имя с \\u0000 — не ping");
    ASSERT_EQ(WEB_IN_UNKNOWN, parse("{\"cmd\\u0000x\":\"ping\"}"), "ключ с \\u0000 — не cmd");
}

void test_outgoing(void) {
    printf("--- test_outgoing ---\n");
    char b[512];
    web_json_ack(CMD_SET_PARAM, b, sizeof(b));
    ASSERT_STR("{\"type\":\"ack\",\"cmd\":16}", b, "ack");
    web_json_nack(CMD_SET_GAS_VIRTUAL, 0xF1, b, sizeof(b));
    ASSERT_STR("{\"type\":\"nack\",\"cmd\":1,\"err\":241}", b, "отказ «не управляющий»");
    web_json_control(1, 1, b, sizeof(b));
    ASSERT_STR("{\"type\":\"control\",\"you\":true,\"held\":true}", b, "control");
    web_json_status(1, "nano", 250000, 0, b, sizeof(b));
    ASSERT_STR("{\"type\":\"status\",\"state\":\"connected\",\"port\":\"nano\",\"baud\":250000,\"error\":null}",
               b, "status без ошибки");
    const char *line = "Газ \"0\"\\1\n";
    web_json_log(line, strlen(line), b, sizeof(b));
    ASSERT_STR("{\"type\":\"log\",\"message\":\"Газ \\\"0\\\"\\\\1\\n\"}", b, "log: кавычки, обратная черта, перевод строки");
    char small[10];
    ASSERT_EQ(0, web_json_ack(1, small, sizeof(small)), "не влезло — 0");
    ASSERT_EQ(0, small[0], "и пустая строка, а не обрезанный JSON");
}

void test_telemetry_null_markers(void) {
    printf("--- test_telemetry_null_markers ---\n");
    telemetry_packet_t t;
    memset(&t, 0, sizeof(t));
    t.proto_major = PROTO_VERSION_MAJOR;
    t.current_ma_l = TLM_CURRENT_NO_DATA;
    t.current_ma_r = -977;
    t.sensors = TLM_SENSORS_CURRENT_L_AT_LEAST | TLM_SENSORS_CURRENT_R_AT_LEAST;
    t.settings_repaired = 0xFFFF;
    char b[1500];
    t.steer_force = TLM_STEER_NO_DATA;
    size_t n = web_json_telemetry(&t, sizeof(t), b, sizeof(b));
    ASSERT_EQ(1, n > 0, "телеметрия влезла");
    ASSERT_EQ(1, strstr(b, "\"currentMaL\":null") != 0, "ток «нет данных» — null");
    ASSERT_EQ(1, strstr(b, "\"currentAtLeastL\":false") != 0, "у «нет данных» нет и «не меньше»");
    ASSERT_EQ(1, strstr(b, "\"currentMaR\":-977") != 0, "ток со знаком");
    ASSERT_EQ(1, strstr(b, "\"currentAtLeastR\":true") != 0, "«не меньше» справа");
    ASSERT_EQ(1, strstr(b, "\"settingsRepairedOffset\":null") != 0, "замен не было — null");
    ASSERT_EQ(1, strstr(b, "\"steerForceRaw\":null") != 0, "HX711 молчит — null");
    ASSERT_EQ(1, strstr(b, "\"steerPosAdc\":0") != 0, "положение есть всегда");
}

/* Датчики руля (ADR-0053): в JSON — единицы датчиков, как у моста */
void test_telemetry_steer(void) {
    printf("--- test_telemetry_steer ---\n");
    telemetry_packet_t t;
    memset(&t, 0, sizeof(t));
    t.proto_major = PROTO_VERSION_MAJOR;
    t.steer_force = -1;
    t.steer_pos = 150;
    char b[1500];
    ASSERT_EQ(1, web_json_telemetry(&t, sizeof(t), b, sizeof(b)) > 0, "телеметрия влезла");
    ASSERT_EQ(1, strstr(b, "\"steerForceRaw\":-256") != 0, "−1 в кадре — −256 отсчётов HX711");
    ASSERT_EQ(1, strstr(b, "\"steerPosAdc\":600") != 0, "150 в кадре — АЦП 600");
    t.steer_force = -32767;
    t.steer_pos = 255;
    (void)web_json_telemetry(&t, sizeof(t), b, sizeof(b));
    ASSERT_EQ(1, strstr(b, "\"steerForceRaw\":-8388352") != 0, "край шкалы");
    ASSERT_EQ(1, strstr(b, "\"steerPosAdc\":1020") != 0, "край АЦП");

    /* Кадр прошивки 5.0–5.2 — полей нет: null у обоих */
    ASSERT_EQ(1, web_json_telemetry(&t, TLM_V5_MIN_SIZE, b, sizeof(b)) > 0, "кадр 57 байт");
    ASSERT_EQ(1, strstr(b, "\"steerForceRaw\":null") != 0, "усилия в кадре нет — null");
    ASSERT_EQ(1, strstr(b, "\"steerPosAdc\":null") != 0, "положения в кадре нет — null");
}

/* ==== Режим сверки с мостом ==== */

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(const char *s, uint8_t *out, int cap) {
    int n = 0;
    while (s[0] && s[1] && n < cap) {
        int h = hexval(s[0]), l = hexval(s[1]);
        if (h < 0 || l < 0) break;
        out[n++] = (uint8_t)(h * 16 + l);
        s += 2;
    }
    return n;
}

static int dump(void) {
    static char line[4096];
    static char out[4096];
    while (fgets(line, sizeof(line), stdin)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if (line[0] == 'T' || line[0] == 'P') {
            uint8_t buf[256];
            int n = unhex(line + 2, buf, sizeof(buf));
            size_t m = 0;
            if (line[0] == 'T') {
                telemetry_packet_t t;
                memset(&t, 0, sizeof(t));
                memcpy(&t, buf, (size_t)n < sizeof(t) ? (size_t)n : sizeof(t));
                m = web_json_telemetry(&t, (uint8_t)n, out, sizeof(out));
            } else {
                m = web_json_param(buf, (uint8_t)n, out, sizeof(out));
            }
            printf("%s\n", m ? out : "");
        } else if (line[0] == 'C') {
            web_cmd_t c;
            uint8_t k = web_json_parse(line + 2, strlen(line + 2), &c);
            if (k == WEB_IN_COMMAND) {
                printf("COMMAND %u ", c.cmd);
                for (uint8_t i = 0; i < c.len; i++) printf("%02x", c.payload[i]);
                printf("\n");
            } else {
                printf("%s\n", k == WEB_IN_TAKE_CONTROL ? "TAKE" : k == WEB_IN_UNKNOWN ? "UNKNOWN" : "BAD");
            }
        } else if (line[0] == 'N') {
            for (unsigned cmd = 0; cmd < 256; cmd++) {
                const char *nm = web_json_command_name((uint8_t)cmd);
                if (nm) printf("%s %u\n", nm, cmd);
            }
            printf("END\n");
        }
        fflush(stdout);
    }
    return 0;
}

/* Свет с телефона (ADR-0049): только ESP32, в Nano не уходит */
void test_lights_messages(void) {
    printf("--- test_lights_messages ---\n");
    ASSERT_EQ(WEB_IN_LIGHTS, parse("{\"cmd\":\"lights\",\"head\":true}"), "фара с телефона");
    ASSERT_EQ(1, C.lights.head, "включить");
    ASSERT_EQ(-1, C.lights.mode, "режим не задан");
    ASSERT_EQ(-1, C.lights.turn, "поворотник не задан");
    ASSERT_EQ(-1, C.lights.park, "габариты не заданы");
    ASSERT_EQ(WEB_IN_LIGHTS, parse("{\"cmd\":\"lights\",\"mode\":\"blink\",\"turn\":\"hazard\",\"park\":false}"),
              "несколько полей сразу");
    ASSERT_EQ(HEAD_BLINK, C.lights.mode, "мигание");
    ASSERT_EQ(TURN_HAZARD, C.lights.turn, "аварийка");
    ASSERT_EQ(0, C.lights.park, "габариты выключить");
    ASSERT_EQ(-1, C.lights.head, "фара не задана");
    parse("{\"cmd\":\"lights\",\"mode\":\"max\",\"turn\":\"left\"}");
    ASSERT_EQ(HEAD_MAX, C.lights.mode, "максимум");
    ASSERT_EQ(TURN_LEFT, C.lights.turn, "левый");
    parse("{\"cmd\":\"lights\",\"mode\":\"low\",\"turn\":\"right\",\"head\":false}");
    ASSERT_EQ(HEAD_LOW, C.lights.mode, "меньше");
    ASSERT_EQ(TURN_RIGHT, C.lights.turn, "правый");
    ASSERT_EQ(0, C.lights.head, "выключить");
    parse("{\"cmd\":\"lights\",\"turn\":\"off\"}");
    ASSERT_EQ(TURN_OFF, C.lights.turn, "поворотники выключить");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"lights\",\"mode\":\"high\"}"), "неизвестный режим — отказ, а не догадка");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"lights\",\"turn\":2}"), "поворотник числом — отказ");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"lights\",\"head\":\"on\"}"), "фара строкой — отказ");
    ASSERT_EQ(WEB_IN_BAD, parse("{\"cmd\":\"lights\",\"park\":1}"), "габариты числом — отказ");
    ASSERT_EQ(WEB_IN_LIGHTS, parse("{\"cmd\":\"lights\"}"), "без полей — просто прислать состояние");
    ASSERT_EQ(-1, C.lights.turn, "ничего не задано");
}

void test_lights_state(void) {
    printf("--- test_lights_state ---\n");
    lights_t l;
    lights_cfg_t c;
    lights_cfg_default(&c);
    lights_init(&l, &c, 0);
    lights_nano(&l, 1, 5, 0);
    lights_turn(&l, TURN_LEFT, 0);
    lights_park(&l, 1);
    lights_inputs(&l, 1, 0x05, 0);
    lights_tick(&l, 0);
    char buf[512];
    size_t n = web_json_lights(&l, buf, sizeof(buf));
    /* Реле: левый — 2 (бит 1), стоп — 4 (бит 3), габариты — 5 (бит 4): 2 + 8 + 16 = 26 */
    ASSERT_STR("{\"type\":\"lights\",\"head\":false,\"mode\":\"low\",\"lit\":0,\"busy\":false,"
               "\"turn\":\"left\",\"park\":true,\"parkLit\":true,\"stop\":true,\"stopWhy\":\"brake\","
               "\"stalk\":0,\"stalkKnown\":false,\"stalkError\":false,\"inputs\":5,\"inputsOk\":true,"
               "\"relays\":26,\"test\":false}", buf, "состояние света");
    ASSERT_EQ(strlen(buf), n, "длина");
    ASSERT_EQ(0, web_json_lights(&l, buf, 40), "не влезло — 0, а не обрезанный JSON");
}

void test_wifi_state(void) {
    printf("--- test_wifi_state ---\n");
    web_wifi_t s;
    memset(&s, 0, sizeof(s));
    s.state = WIFI_PLAN_ONLINE;
    strcpy(s.saved[0], "Дача");
    strcpy(s.saved[1], "Дом \"5\"");
    s.saved_n = 2;
    s.cur = 1;
    s.fail[0] = WIFI_FAIL_PASSWORD; s.reason[0] = 15;
    strcpy(s.ip, "192.168.31.247");
    s.rssi = -40; s.channel = 1; s.tkip = 1; s.lost = 2;
    strcpy(s.ap_ssid, "EV-Car-1A2B");
    strcpy(s.ap_ip, "192.168.4.1");
    s.phones = 1; s.ap_on = 1;
    char buf[WEB_WIFI_JSON_MAX];
    size_t n = web_json_wifi(&s, buf, sizeof(buf));
    ASSERT_STR("{\"type\":\"wifi\",\"home\":\"online\",\"ssid\":\"Дом \\\"5\\\"\",\"ip\":\"192.168.31.247\","
               "\"rssi\":-40,\"channel\":1,\"tkip\":true,\"lost\":2,"
               "\"apSsid\":\"EV-Car-1A2B\",\"apIp\":\"192.168.4.1\",\"apOn\":true,\"apKeep\":\"\",\"phones\":1,\"fromAp\":false,"
               "\"saved\":[{\"ssid\":\"Дача\",\"why\":\"роутер не принял пароль\",\"reason\":15},"
               "{\"ssid\":\"Дом \\\"5\\\"\",\"why\":\"\",\"reason\":0}]}", buf, "в сети, вторая сохранённая — с причиной");
    ASSERT_EQ(strlen(buf), n, "длина");
    ASSERT_EQ(0, web_json_wifi(&s, buf, 60), "не влезло — 0, а не обрезанный JSON");
    s.from_ap = 1;
    web_json_wifi(&s, buf, sizeof(buf));
    ASSERT_EQ(1, strstr(buf, "\"fromAp\":true") != 0, "страница открыта с точки доступа машины");
    char keep[400];
    snprintf(keep, sizeof(keep), "\"apKeep\":\"%s\"", wifi_ap_keep_text(WIFI_PLAN_ONLINE, 1, 0));
    ASSERT_EQ(1, strstr(buf, keep) != 0, "и почему её не выключить");
    s.from_ap = 0; s.ap_on = 0; s.pults = 2;
    web_json_wifi(&s, buf, sizeof(buf));
    ASSERT_EQ(1, strstr(buf, "\"apOn\":false,\"apKeep\":\"\"") != 0, "выключена — причин не выключать нет");

    memset(&s, 0, sizeof(s));
    web_json_wifi(&s, buf, sizeof(buf));
    ASSERT_EQ(1, strstr(buf, "\"home\":\"none\",\"ssid\":\"\"") != 0, "сетей нет");
    ASSERT_EQ(1, strstr(buf, "\"saved\":[]}") != 0, "и список пуст");
    s.cur = 200; s.saved_n = 1; strcpy(s.saved[0], "Дом");
    web_json_wifi(&s, buf, sizeof(buf));
    ASSERT_EQ(1, strstr(buf, "\"ssid\":\"Дом\"") != 0, "чужой номер не читает мимо списка");

    /* Самое длинное, что бывает: имена по 32 знака, каждый экранируется, у каждой сети — причина */
    memset(&s, 0, sizeof(s));
    s.state = WIFI_PLAN_CONNECTING;
    memset(s.ap_ssid, '"', 32);
    s.saved_n = WIFI_PLAN_NETS_MAX;
    size_t longest = 0;
    for (int f = 0; f < WIFI_FAIL_COUNT; f++) {
        for (int i = 0; i < WIFI_PLAN_NETS_MAX; i++) { memset(s.saved[i], '"', 32); s.fail[i] = (uint8_t)f; s.reason[i] = 255; }
        strcpy(s.ip, "192.168.100.100"); strcpy(s.ap_ip, "192.168.100.100");
        s.rssi = -127; s.channel = 13; s.tkip = 1; s.lost = 65535; s.phones = 10; s.ap_on = 1; s.from_ap = (uint8_t)(f & 1); s.pults = 6;
        s.state = f & 2 ? WIFI_PLAN_CONNECTING : WIFI_PLAN_ONLINE;     /* причин не выключать точку доступа — три */
        n = web_json_wifi(&s, buf, sizeof(buf));
        ASSERT_EQ(1, n > 0, "самый длинный ответ помещается");
        if (n > longest) longest = n;
    }
    printf("  самый длинный ответ — %u байт из %u\n", (unsigned)longest, (unsigned)WEB_WIFI_JSON_MAX);
}

/* Отставшей вкладке сервер пропускает телеметрию: через 0,1 с будет новая. Остальное
   пропустить нельзя (AUDIT W-22) */
void test_telemetry_may_be_skipped(void) {
    printf("--- test_telemetry_may_be_skipped ---\n");
    char buf[1536];
    telemetry_packet_t t;
    memset(&t, 0, sizeof(t));
    size_t n = web_json_telemetry(&t, sizeof(t), buf, sizeof(buf));
    ASSERT_EQ(1, n > 0, "телеметрия собрана");
    ASSERT_EQ(1, web_json_is_telemetry(buf, n), "телеметрию пропустить можно");

    n = web_json_ack(CMD_EMERGENCY_STOP, buf, sizeof(buf));
    ASSERT_EQ(0, web_json_is_telemetry(buf, n), "ответ на E-STOP — нет");
    n = web_json_nack(CMD_EMERGENCY_STOP, 1, buf, sizeof(buf));
    ASSERT_EQ(0, web_json_is_telemetry(buf, n), "отказ — нет");
    n = web_json_control(1, 1, buf, sizeof(buf));
    ASSERT_EQ(0, web_json_is_telemetry(buf, n), "кто управляет — нет");
    n = web_json_status(1, "UART", 100000, 0, buf, sizeof(buf));
    ASSERT_EQ(0, web_json_is_telemetry(buf, n), "связь с Nano — нет");
    n = web_json_log("telemetry", 9, buf, sizeof(buf));
    ASSERT_EQ(0, web_json_is_telemetry(buf, n), "слово в тексте журнала — ещё не телеметрия");

    n = web_json_telemetry(&t, sizeof(t), buf, sizeof(buf));
    ASSERT_EQ(0, web_json_is_telemetry(buf, 5), "обрывок — нет, и за его конец не читаем");
    ASSERT_EQ(0, web_json_is_telemetry(buf, 0), "пусто — нет");
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--dump") == 0) return dump();
    printf("=== test_web_json ===\n");
    test_commands_like_bridge();
    test_special_and_bad();
    test_unlock_and_lock_names();
    test_outgoing();
    test_telemetry_null_markers();
    test_telemetry_steer();
    test_lights_messages();
    test_lights_state();
    test_wifi_state();
    test_telemetry_may_be_skipped();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
