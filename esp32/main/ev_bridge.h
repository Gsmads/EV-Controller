/**
 * @file ev_bridge.h
 * @brief Задача моста: одна задача владеет web_bridge_t, остальные шлют ей события
 *
 * Ядро моста (esp32/core/web_bridge) не потокобезопасно и не должно им
 * быть: приём UART, сервер WebSocket и такт времени живут в разных
 * задачах, поэтому всё сходится в одну очередь. Порядок событий
 * сохраняется: подключение вкладки всегда раньше её сообщений и закрытия.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "start_auth.h"
#include "lights.h"
#include "dash.h"

/** @brief Создать очередь и задачу моста, включить UART к Nano */
void ev_bridge_start(void);

/** @brief Байты из линии Nano. Вызывает задача приёма UART. */
void ev_bridge_nano_bytes(const uint8_t *data, size_t len);

/**
 * @brief Вкладка подключилась на месте client (0…CTL_MAX_CLIENTS−1)
 * @param via_ap 1 — через точку доступа машины, 0 — из домашней сети
 */
void ev_bridge_client_open(uint8_t client, uint8_t via_ap);

/** @brief Вкладка отключилась */
void ev_bridge_client_close(uint8_t client);

/**
 * @brief Текстовое сообщение вкладки
 * @return 0 — длиннее, чем помещается в событие, не принято
 */
int ev_bridge_client_text(uint8_t client, const char *text, size_t len);

/** @brief Машина едет: свежая телеметрия, и в ней нет признака стоянки */
int ev_bridge_moving(void);

/** @brief Сколько пультов открыто через точку доступа машины (ADR-0058): пока
 *         машина едет, а такой есть, домашняя сеть не ищется */
int ev_bridge_pults_on_ap(void);

/**
 * @brief Снимок для дисплея (ADR-0054): связь, телеметрия, свет, телефон
 *
 * Задача моста обновляет снимок каждый оборот (не реже раза в 10 мс), задача
 * дисплея забирает копию. Поля WiFi (wifi, ip) мост не заполняет.
 */
void ev_bridge_dash(dash_input_t *out);

/* ---- Разрешение запуска со страницы /wifi (ADR-0048) ----
   Хранилище PIN и меток живёт в задаче моста, как и всё ядро: страница
   просит задачу и ждёт ответа. Менять — только по текущему PIN. */

typedef enum {
    EV_AUTH_INFO = 0,     /**< только прочитать */
    EV_AUTH_SET_PIN,      /**< сменить PIN на new_pin */
    EV_AUTH_FORGET,       /**< забыть все доверенные устройства */
    EV_AUTH_REVOKE,       /**< отозвать одно: slot */
    EV_AUTH_GRACE,        /**< минуты после выключения без нового разрешения */
    EV_AUTH_CHECK         /**< только проверить PIN: обновление прошивки (ADR-0050) */
} ev_auth_op_t;

typedef enum {
    EV_AUTH_DONE = 0,
    EV_AUTH_WRONG_PIN,    /**< текущий PIN неверный */
    EV_AUTH_PAUSE,        /**< много неверных подряд — подождать минуту */
    EV_AUTH_NO_PIN,       /**< PIN не задан */
    EV_AUTH_BAD_VALUE,    /**< новый PIN не 4–6 цифр, минуты вне 0…AUTH_GRACE_MIN_MAX или места нет */
    EV_AUTH_NOT_SAVED     /**< флеш не принял запись */
} ev_auth_result_t;

/** Как ходят часы DS1307 — для страницы */
typedef enum {
    EV_CLOCK_NONE = 0,    /**< не отвечают */
    EV_CLOCK_RUNNING,     /**< шли всё время */
    EV_CLOCK_RESTARTED    /**< стояли, запущены при этом включении */
} ev_clock_t;

typedef struct {
    uint8_t  op;              /**< ev_auth_op_t */
    char     pin[8];          /**< текущий PIN */
    char     new_pin[8];
    uint8_t  slot;            /**< EV_AUTH_REVOKE: какое место */
    uint16_t grace_min;
} ev_auth_req_t;

/** Доверенное устройство для страницы: подпись и начало метки — узнать своё */
typedef struct {
    uint8_t slot;
    char    label[AUTH_LABEL_LEN];
    char    head[5];          /**< первые 4 шестнадцатеричных знака метки */
} ev_auth_device_t;

typedef struct {
    uint8_t  result;          /**< ev_auth_result_t */
    uint8_t  devices;         /**< доверенных устройств: сколько в dev */
    uint8_t  session;         /**< запуск разрешён в этом включении ESP32 */
    uint8_t  clock;           /**< ev_clock_t */
    uint16_t grace_min;
    ev_auth_device_t dev[AUTH_TOKENS_MAX];
} ev_auth_resp_t;

/**
 * @brief Запрос страницы к разрешению запуска. Ждёт задачу моста.
 *
 * Вызывает задача веб-сервера. Запросы идут по одному.
 */
void ev_bridge_auth(const ev_auth_req_t *req, ev_auth_resp_t *resp);

/* ---- Свет со страницы /lights (ADR-0049) ---- */

typedef enum {
    EV_LIGHTS_GET = 0,    /**< только прочитать */
    EV_LIGHTS_SET,        /**< сохранить настройки cfg */
    EV_LIGHTS_DEFAULTS,   /**< вернуть умолчания */
    EV_LIGHTS_TEST_ON,    /**< подбор фонаря: замкнуть реле фары */
    EV_LIGHTS_TEST_OFF,   /**< подбор: разомкнуть */
    EV_LIGHTS_TEST_GAP,   /**< подбор: разрыв gap_ms */
    EV_LIGHTS_TEST_END    /**< конец подбора */
} ev_lights_op_t;

#define EV_LIGHTS_NOT_SAVED  100u   /**< result: флеш не принял запись */

typedef struct {
    uint8_t      op;          /**< ev_lights_op_t */
    lights_cfg_t cfg;         /**< EV_LIGHTS_SET */
    uint16_t     gap_ms;      /**< EV_LIGHTS_TEST_GAP */
} ev_lights_req_t;

typedef struct {
    uint8_t      result;      /**< lights_cfg_err_t или EV_LIGHTS_NOT_SAVED */
    lights_cfg_t cfg;         /**< действующие настройки */
    char         state[400];  /**< {"type":"lights",…} */
    uint16_t     state_len;
} ev_lights_resp_t;

/** @brief Запрос страницы /lights. Ждёт задачу моста; вызывает задача веб-сервера. */
void ev_bridge_lights(const ev_lights_req_t *req, ev_lights_resp_t *resp);
