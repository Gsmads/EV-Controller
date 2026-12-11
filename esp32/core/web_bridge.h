/**
 * @file web_bridge.h
 * @brief Мост на ESP32: то, что делает tools/gui/server.py, без фреймворка
 *
 * Связывает веб (JSON по WebSocket) и Nano (кадры по линии) так же, как
 * мост на компьютере (ADR-0012, ADR-0041, ADR-0046):
 *   - новой вкладке — состояние связи, последний кадр телеметрии (если он
 *     описывает машину сейчас) и «кто управляет»;
 *   - команды веба — через одного управляющего: педали, стенд, снятие
 *     E-STOP и запись настроек только от него, E-STOP — от любого; чужому —
 *     NACK 0xF1 не чаще раза в секунду на команду;
 *   - пока телеметрия не читается (Nano другой версии), газ, стенд, снятие
 *     E-STOP и запись настроек не пересылаются, и вебу говорится об этом
 *     один раз;
 *   - пакеты Nano — всем вкладкам: телеметрия, ACK, NACK, параметры, PONG;
 *     строки отладки — в журнал.
 *
 * Чем отличается от моста на компьютере:
 *   - E-STOP веба ESP32 сама повторяет до подтверждения (ESP32_CONTRACT
 *     §3.2): ACK 0x04 или защёлка в телеметрии. Мост шлёт один раз и
 *     полагается на повторы вкладки; у ESP32 вкладка может пропасть вместе
 *     с WiFi сразу после нажатия;
 *   - «подключено» в status — Nano на связи (пакеты не реже 0,5 с), а не
 *     «порт открыт»: линия у ESP32 открыта всегда;
 *   - LINK_STATUS уходит раз в 200 мс (§3.8), бит «телефон подключён» —
 *     по правилу web_remote_rule_t, его выбирает владелец (развилка E8,
 *     docs/ESP32_FIRMWARE.md);
 *   - сообщение веба с неверными данными не берёт управление: мост берёт
 *     его раньше, чем разбирает данные;
 *   - разрешение запуска (unlock, ADR-0048) в Nano без проверки не уходит:
 *     метка доверенного устройства или PIN (start_auth). Нет — NACK
 *     WEB_ERR_*: нужен PIN, неверный PIN, пауза после неверных, PIN не
 *     задан. UNLOCK уходит по такту, пока Nano не выйдет из START_LOCK;
 *     после сброса Nano — сам, пока разрешение действует;
 *   - свет ({"cmd":"lights"}, ADR-0049) — от любой вкладки, не только
 *     управляющей: на движение он не влияет. Мост передаёт команду
 *     оболочке (web_lights_fn), состояние света оболочка рассылает
 *     сама — web_bridge_broadcast.
 *
 * Оболочка (WiFi, WebSocket, UART — этап 2) только передаёт байты и
 * сообщения. Номер клиента — место 0…CTL_MAX_CLIENTS−1, которое оболочка
 * выдаёт соединению; девятое соединение оболочка закрывает сама.
 *
 * Слой: ядро ESP32, без фреймворка. Тесты: esp32/tests/test_web_bridge.cpp.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "nano_link.h"
#include "nano_frame.h"
#include "ctl_arbiter.h"
#include "start_auth.h"
#include "web_json.h"

/** Буфер одного исходящего JSON. Самый длинный — телеметрия: её худший
    случай проверяет тест (test_worst_telemetry_fits). */
#define WEB_BRIDGE_JSON_MAX  1536u

/* Отказы ESP32 на разрешение запуска (ADR-0048). Коды 0xF0 и выше прошивка
   Nano не выдаёт; 0xF1 — «не управляющий» (ADR-0041). */
#define WEB_ERR_NEED_PIN   0xF2u   /**< разрешение: нужен PIN */
#define WEB_ERR_WRONG_PIN  0xF3u   /**< PIN неверный */
#define WEB_ERR_PIN_PAUSE  0xF4u   /**< много неверных подряд — подождать */
#define WEB_ERR_NO_PIN     0xF5u   /**< PIN не задан: разрешить нечем */

/** Случайные байты для меток доверенных устройств — даёт оболочка */
typedef void (*web_random_fn)(uint8_t *buf, size_t n, void *ctx);

/** Команда света с телефона — оболочке (ADR-0049) */
typedef void (*web_lights_fn)(uint8_t client, const web_lights_cmd_t *cmd, void *ctx);

/** Отправить JSON клиенту. Как — решает оболочка (кадр WebSocket). */
typedef void (*web_send_fn)(uint8_t client, const char *json, size_t len, void *ctx);

/** Что значит «телефон подключён» в LINK_STATUS — развилка E8, решает владелец */
typedef enum {
    WEB_REMOTE_ANY_PAGE = 0,  /**< открыта хоть одна страница веба */
    WEB_REMOTE_CONTROLLER     /**< открыта страница, которая держит управление */
} web_remote_rule_t;

/** Что последним сказано вебу о связи (status) */
typedef enum {
    WEB_LINK_NEVER = 0,       /**< от Nano не было ни одного пакета */
    WEB_LINK_LOST,            /**< пакеты были и пропали дольше 0,5 с */
    WEB_LINK_OK,              /**< на связи, телеметрия читается или её ещё не было */
    WEB_LINK_OTHER_VERSION    /**< на связи, но телеметрия другой версии */
} web_link_view_t;

typedef struct {
    nano_link_t   link;          /**< связь с Nano: телеметрия читается отсюда */
    nano_rx_t     rx;            /**< разбор потока от Nano */
    ctl_arbiter_t arb;           /**< кто управляет */
    web_send_fn   web_send;
    void         *web_ctx;
    const char   *port;          /**< имя линии для status, например "RS485" */
    uint32_t      baud;
    uint8_t       remote_rule;   /**< web_remote_rule_t */
    uint8_t       open[CTL_MAX_CLIENTS];
    uint8_t       shown;         /**< web_link_view_t, последнее разосланное */
    uint8_t       shown_len;     /**< длина кадра для WEB_LINK_OTHER_VERSION */
    uint8_t       shown_major;   /**< версия кадра для WEB_LINK_OTHER_VERSION */
    uint8_t       bad_len;       /**< последний неразобранный кадр телеметрии: длина */
    uint8_t       bad_major;     /**< … и первый байт */
    uint8_t       bad_logged;    /**< о нём уже сказано в журнал */
    uint8_t       refusal_logged;/**< об отказе пересылки уже сказано */
    uint32_t      bad_msgs;      /**< сообщений веба не JSON или с неверными данными */
    uint32_t      unknown_msgs;  /**< сообщений веба без имени или с неизвестным */
    uint32_t      json_overflow; /**< исходящих, не влезших в буфер: не посланы */
    start_auth_t  auth;          /**< разрешение запуска (ADR-0048); хранилище пишет оболочка, когда auth.dirty */
    web_random_fn rnd;
    void         *rnd_ctx;
    web_lights_fn lights_fn;     /**< свет: NULL — света нет, команды пропускаются */
    void         *lights_ctx;
    char          buf[WEB_BRIDGE_JSON_MAX];
} web_bridge_t;

/**
 * @brief Начальное состояние
 * @param nano_send   Запись кадра в линию к Nano
 * @param web_send    Отправка JSON клиенту
 * @param port, baud  Для status: как называется линия и её скорость.
 *                    Строка port должна жить, пока жив мост
 * @param remote_rule web_remote_rule_t — развилка E8
 */
void web_bridge_init(web_bridge_t *b, nano_send_fn nano_send, void *nano_ctx,
                     web_send_fn web_send, void *web_ctx,
                     const char *port, uint32_t baud, uint8_t remote_rule);

/**
 * @brief Время идёт: LINK_STATUS, потеря связи, повтор E-STOP
 *
 * Частота вызова: каждый проход главного цикла, не реже раза в 10 мс.
 */
void web_bridge_tick(web_bridge_t *b, uint32_t now_ms);

/** @brief Байты из линии от Nano. Частота вызова: по мере прихода. */
void web_bridge_nano_rx(web_bridge_t *b, const uint8_t *data, size_t n, uint32_t now_ms);

/** @brief Клиент подключился: ему уходят status, телеметрия и «кто управляет» */
void web_bridge_client_open(web_bridge_t *b, uint8_t client, uint32_t now_ms);

/** @brief Сообщение клиента (текстовый кадр WebSocket) */
void web_bridge_client_message(web_bridge_t *b, uint8_t client,
                               const char *text, size_t len, uint32_t now_ms);

/** @brief Клиент отключился: управление, если было у него, освобождается */
void web_bridge_client_close(web_bridge_t *b, uint8_t client, uint32_t now_ms);

/**
 * @brief Разрешение запуска: PIN и метки из флеша, решение по часам
 *
 * Без вызова PIN не задан: разрешение с веба — отказ WEB_ERR_NO_PIN.
 * @param store Хранилище из флеша
 * @param grace 1 — машину выключали ненадолго (start_auth_grace)
 * @param rnd   Случайные байты для новых меток
 */
void web_bridge_auth_setup(web_bridge_t *b, const auth_store_t *store, uint8_t grace,
                           web_random_fn rnd, void *rnd_ctx);

/** @brief Куда отдавать команды света с телефона (ADR-0049) */
void web_bridge_lights_setup(web_bridge_t *b, web_lights_fn fn, void *ctx);

/** @brief Разослать готовый JSON всем открытым вкладкам (состояние света) */
void web_bridge_broadcast(web_bridge_t *b, const char *json, size_t len);

/** @return Сколько страниц открыто */
uint8_t web_bridge_pages_open(const web_bridge_t *b);
