/**
 * @file web_json.h
 * @brief JSON веба на ESP32 — те же сообщения, что у моста (tools/gui/server.py)
 *
 * Веб (tools/gui/static) говорит с мостом JSON по WebSocket. ESP32 обязана
 * говорить так же, чтобы веб работал одинаково с обоими (ADR-0012,
 * ADR-0046):
 *   - исходящие: telemetry, ack, nack, pong, param, control, status, log —
 *     ключи и значения как у моста;
 *   - входящие: {"cmd": имя, ...} → код команды и данные, как build_payload
 *     моста; {"cmd": "takeControl"} — передача управления (ADR-0041).
 *
 * Только у ESP32, у моста их нет: hello и поля разрешения запуска
 * (ADR-0048), свет — {"cmd":"lights",…} и {"type":"lights",…} (ADR-0049),
 * {"type":"wifi",…} — ответ /api/wifi (ADR-0058).
 *
 * Совпадение с мостом проверяет check_json_vs_bridge.py: телеметрия —
 * на случайных кадрах против parse_telemetry моста, имена команд — против
 * его COMMAND_MAP, данные команд — против build_payload.
 *
 * Без библиотеки JSON: входящие сообщения — плоские объекты нашего же
 * веба, а исходящие собираются по одному шаблону. Вложенный объект или
 * массив во входящем — отказ, а не догадка.
 *
 * Строки результата — с завершающим нулём; возвращается длина без него.
 * Не влезло — 0, а не обрезанный JSON.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "app_protocol.h"
#include "wifi_plan.h"
#include "lights.h"

/** Что пришло от веба */
typedef enum {
    WEB_IN_BAD = 0,        /**< не JSON-объект, нет "cmd" или неверные данные команды */
    WEB_IN_TAKE_CONTROL,   /**< {"cmd":"takeControl"} — передать управление этой вкладке */
    WEB_IN_COMMAND,        /**< команда Nano: web_cmd_t */
    WEB_IN_UNKNOWN,        /**< имя команды неизвестно: мост такие пропускает с записью в журнал */
    WEB_IN_HELLO,          /**< {"cmd":"hello","token":…} — вкладка предъявляет метку доверенного устройства (ADR-0048) */
    WEB_IN_LIGHTS          /**< {"cmd":"lights",…} — свет с телефона (ADR-0049): web_cmd_t.lights */
} web_in_kind_t;

/** Свет с телефона: −1 — поле не задано */
typedef struct {
    int8_t head;     /**< "head": true/false — фара */
    int8_t mode;     /**< "mode": "max", "low", "blink" — head_mode_t */
    int8_t turn;     /**< "turn": "off", "left", "right", "hazard" — turn_t */
    int8_t park;     /**< "park": true/false — габариты */
} web_lights_cmd_t;

/** Команда Nano из сообщения веба */
typedef struct {
    uint8_t cmd;                         /**< CMD_* */
    uint8_t payload[PROTO_MAX_PAYLOAD];
    uint8_t len;
    /* Только для ESP32 (ADR-0048): мост эти поля не читает, в Nano они не уходят */
    char    pin[8];                      /**< "pin" у unlock: до 6 цифр; длиннее или не строкой — "?"; нет — пусто */
    char    token[33];                   /**< "token" у unlock и hello: 32 шестнадцатеричных знака; иначе пусто */
    uint8_t remember;                    /**< "remember": true — запомнить устройство */
    char    label[24];                   /**< "label": подпись устройства, начало строки; чистит start_auth */
    web_lights_cmd_t lights;             /**< при WEB_IN_LIGHTS */
} web_cmd_t;

/**
 * @brief Разобрать сообщение веба
 * @param json Текст сообщения, без завершающего нуля
 * @param len  Длина текста
 * @param out  Команда — при WEB_IN_COMMAND
 * @return web_in_kind_t
 */
uint8_t web_json_parse(const char *json, size_t len, web_cmd_t *out);

/** Имя команды веба по коду; NULL — у веба такой команды нет */
const char *web_json_command_name(uint8_t cmd);

/**
 * {"type":"telemetry",…} — поля как у parse_telemetry моста. Версию проверяет вызывающий.
 * @param len Длина кадра, как пришёл: короче sizeof(telemetry_packet_t) — прошивка
 *            Nano 5.0–5.2, полей руля в кадре нет, в JSON у них null (ADR-0053)
 */
size_t web_json_telemetry(const telemetry_packet_t *t, uint8_t len, char *out, size_t cap);

/**
 * @brief Это телеметрия?
 *
 * Только её сервер вправе пропустить вкладке, которая не успевает принимать:
 * через 0,1 с будет новая (AUDIT W-22). Ответы, кто управляет, связь — нет.
 */
int web_json_is_telemetry(const char *json, size_t len);

/** {"type":"ack","cmd":N} */
size_t web_json_ack(uint8_t cmd, char *out, size_t cap);

/** {"type":"nack","cmd":N,"err":E} — и отказы Nano, и отказ «не управляющий» (0xF1) */
size_t web_json_nack(uint8_t cmd, uint8_t err, char *out, size_t cap);

/** {"type":"pong"} */
size_t web_json_pong(char *out, size_t cap);

/** {"type":"param",…} из данных RSP_PARAM; 0 — данные короче заголовка */
size_t web_json_param(const uint8_t *payload, uint8_t len, char *out, size_t cap);

/** {"type":"control","you":…,"held":…} — кто управляет, с точки зрения вкладки */
size_t web_json_control(uint8_t you, uint8_t held, char *out, size_t cap);

/** {"type":"status","state":…,"port":…,"baud":…,"error":…}; error NULL — null */
size_t web_json_status(uint8_t connected, const char *port, uint32_t baud,
                       const char *error, char *out, size_t cap);

/**
 * @brief {"type":"lights",…} — что со светом (ADR-0049)
 *
 * head, mode — что выбрано; lit — режим фонаря, который горит (0 — не
 * горит), busy — фонарь переключается; turn; park — габариты с телефона,
 * parkLit — горят; stop и stopWhy ("none", "brake", "estop", "unknown");
 * stalk — положения рычага битами (вверх, вниз, от себя, на себя),
 * stalkKnown, stalkError; inputs — входы KC868 битами, inputsOk; relays —
 * реле битами в этот миг; test — идёт подбор фонаря.
 */
size_t web_json_lights(const lights_t *l, char *out, size_t cap);

/** Снимок WiFi для страницы /wifi: собирает оболочка (esp32/main/wifi_mgr) */
typedef struct {
    uint8_t  state;                        /**< wifi_plan_state_t */
    uint8_t  cur;                          /**< номер сети в saved: подключены или подключаемся */
    uint8_t  tkip;                         /**< рассылки роутер шифрует TKIP (режим WPA/WPA2) */
    uint8_t  channel;                      /**< канал роутера; 0 — не подключены */
    int8_t   rssi;                         /**< сигнал роутера, дБм; 0 — не подключены */
    uint16_t lost;                         /**< обрывов с включения */
    uint8_t  ap_on;                        /**< точка доступа машины включена */
    uint8_t  phones;                       /**< устройств на ней */
    uint8_t  pults;                        /**< пультов, открытых с этих устройств */
    uint8_t  from_ap;                      /**< спрашивает устройство на ней: wifi_on_ap() */
    uint8_t  saved_n;
    char     ip[16];                       /**< адрес в домашней сети; пусто — нет */
    char     ap_ssid[33];
    char     ap_ip[16];
    char     saved[WIFI_PLAN_NETS_MAX][33];
    uint8_t  fail[WIFI_PLAN_NETS_MAX];     /**< wifi_fail_t: почему с сетью не вышло в последний раз */
    uint8_t  reason[WIFI_PLAN_NETS_MAX];   /**< код драйвера у неудачи; 0 — нет */
} web_wifi_t;

/**
 * @brief {"type":"wifi",…} — WiFi машины (ADR-0058)
 *
 * home — "none", "connecting", "online", "pause", "held", "leaving",
 * "stopped" (wifi_plan_state_t); ssid — о какой сети речь; saved — все
 * сохранённые. why — причина последней неудачи словами, пусто — нет её,
 * reason — код драйвера. apKeep — почему точку доступа сейчас не выключить,
 * пусто — можно. WEB_WIFI_JSON_MAX хватает на самый длинный ответ:
 * управляющих знаков (в JSON каждый — 6 байт) в имени сети нет, страница
 * такие имена не принимает.
 */
#define WEB_WIFI_JSON_MAX 1600
size_t web_json_wifi(const web_wifi_t *s, char *out, size_t cap);

/** {"type":"token","token":…} — метка доверенного устройства для этой вкладки (ADR-0048) */
size_t web_json_token(const uint8_t *token, size_t token_len, char *out, size_t cap);

/** {"type":"log","message":…} — строка отладки Nano или сообщение ESP32, с экранированием */
size_t web_json_log(const char *text, size_t len, char *out, size_t cap);
