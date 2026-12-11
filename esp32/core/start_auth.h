/**
 * @file start_auth.h
 * @brief Разрешение запуска на стороне ESP32 (ADR-0048)
 *
 * Nano держит блокировку (START_LOCK, протокол 5.2.0) и исполняет UNLOCK.
 * Решает, когда его послать, ESP32:
 *   - верный PIN-код (4–6 цифр); после AUTH_TRIES_MAX неверных подряд —
 *     пауза AUTH_LOCKOUT_MS;
 *   - метка доверенного устройства — её браузер получил после верного PIN
 *     и предъявляет при подключении. Если в этом включении ESP32 запуск
 *     запретили («Запретить запуск», LOCK по USB), метка при подключении
 *     запрет не снимает — только нажатие «Разрешить»: переподключение
 *     телефона не должно молча отменять решение человека;
 *   - машину выключали ненадолго (40 минут по умолчанию): это решает
 *     start_auth_grace() по записи в часах DS1307, и разрешение
 *     продолжается с включения ESP32.
 *
 * Разрешение живёт, пока ESP32 включена (ADR-0048 п. 7). Сбросилась
 * Nano — время её работы в телеметрии пошло заново, и она снова в
 * START_LOCK: UNLOCK уходит сам. Если же Nano в START_LOCK без сброса,
 * её заблокировали (LOCK из веба или по USB): разрешение кончается —
 * состояние машины берётся из телеметрии, а не из того, что ESP32
 * помнит.
 *
 * Модуль не знает ни о флеше, ни о часах, ни о WiFi: хранилище и время
 * даёт оболочка. Тесты: esp32/tests/test_start_auth.cpp.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define AUTH_PIN_MIN            4
#define AUTH_PIN_MAX            6
#define AUTH_TOKEN_LEN          16      /**< байт; в браузере — 32 шестнадцатеричных знака */
#define AUTH_TOKENS_MAX         8
#define AUTH_LABEL_LEN          24      /**< подпись устройства с NUL: «Android Chrome» */
#define AUTH_TRIES_MAX          5       /**< неверных PIN подряд — пауза */
#define AUTH_LOCKOUT_MS         60000u
#define AUTH_UNLOCK_REPEAT_MS   500u    /**< повтор UNLOCK, пока Nano не вышла из START_LOCK */
#define AUTH_GRACE_MIN_DEFAULT  40u     /**< минут после выключения без нового разрешения */
#define AUTH_GRACE_MIN_MAX      1440u   /**< сутки: «утром катались — вечером снова» */
#define AUTH_SAFETY_START_LOCK  3u      /**< состояние супервизора Nano (PROTOCOL.md 5.2.0) */

/** Что хранится во флеше — пишет оболочка, когда start_auth_t.dirty */
typedef struct {
    char    pin[AUTH_PIN_MAX + 1];                     /**< цифры и NUL; пусто — PIN не задан */
    uint8_t tokens[AUTH_TOKENS_MAX][AUTH_TOKEN_LEN];   /**< метки доверенных устройств */
    char    labels[AUTH_TOKENS_MAX][AUTH_LABEL_LEN];   /**< подписи: печатные ASCII без " и \ */
    uint8_t used;                                      /**< биты: метка занята */
    uint8_t next;                                      /**< какую метку заменить, когда все заняты */
} auth_store_t;

typedef enum {
    AUTH_OK = 0,
    AUTH_WRONG,          /**< PIN неверный */
    AUTH_LOCKED_OUT,     /**< слишком много неверных: подождать */
    AUTH_NO_PIN          /**< PIN не задан — разрешить нечем */
} auth_result_t;

typedef struct {
    auth_store_t store;
    uint8_t  dirty;            /**< хранилище изменилось: оболочке записать */
    uint8_t  session;          /**< запуск разрешён в этом включении ESP32 */
    uint8_t  locked;           /**< запуск запретили после разрешения: приветствие не разрешает */
    uint8_t  want_unlock;      /**< слать UNLOCK, пока Nano в START_LOCK */
    uint8_t  unlock_sent;      /**< в этом цикле UNLOCK уже уходил */
    uint32_t last_unlock_ms;
    uint8_t  fails;            /**< неверных PIN подряд */
    uint32_t lockout_since;    /**< когда началась пауза */
    uint8_t  have_uptime;      /**< хоть один кадр телеметрии был */
    uint32_t last_uptime;      /**< время работы Nano из прошлого кадра */
} start_auth_t;

/**
 * @brief Начальное состояние после включения ESP32
 * @param store Что было во флеше; NULL — пусто
 * @param grace 1 — машину выключали ненадолго (start_auth_grace): разрешение продолжается
 */
void start_auth_init(start_auth_t *a, const auth_store_t *store, uint8_t grace);

/** @brief Проверить PIN. AUTH_OK — разрешение есть, UNLOCK уйдёт по такту. @return auth_result_t */
uint8_t start_auth_pin(start_auth_t *a, const char *pin, uint32_t now_ms);

/**
 * @brief Проверить PIN для настроек (смена PIN, забыть устройства, минуты
 *        прощения). Запуск не разрешает; неверные считаются вместе с
 *        неверными при разрешении — перебор через настройки не обходит паузу.
 * @return auth_result_t
 */
uint8_t start_auth_check_pin(start_auth_t *a, const char *pin, uint32_t now_ms);

/** @brief Метка с кнопкой «Разрешить». @return 1 — доверенное: разрешение есть */
uint8_t start_auth_token(start_auth_t *a, const uint8_t *token);

/**
 * @brief Метка при подключении вкладки (hello)
 * @return 1 — доверенное, разрешение есть; 0 — чужая метка или в этом
 *         включении запуск запретили: нужна кнопка
 */
uint8_t start_auth_hello(start_auth_t *a, const uint8_t *token);

/**
 * @brief Запомнить новую метку (после верного PIN). Все места заняты — заменяется самая старая.
 * @param label Подпись от браузера или NULL. Остаются печатные ASCII без
 *              кавычек и обратной косой, не длиннее AUTH_LABEL_LEN − 1:
 *              подпись выводится в JSON страницы /wifi как есть
 */
void start_auth_add_token(start_auth_t *a, const uint8_t *token, const char *label);

/** @brief Отозвать одну метку (ADR-0048 п. 4). @return 1 — была и отозвана */
uint8_t start_auth_revoke(start_auth_t *a, uint8_t slot);

/** @brief Забыть все доверенные устройства */
void start_auth_forget_tokens(start_auth_t *a);

/** @brief Задать PIN: 4–6 цифр. @return 1 — принят */
uint8_t start_auth_set_pin(start_auth_t *a, const char *pin);

/**
 * @brief Кадр телеметрии Nano нашей версии
 * @param safety_state Поле супервизора (0–3)
 * @param uptime_ms    Время работы Nano: меньше прошлого — Nano сбросилась
 */
void start_auth_on_telemetry(start_auth_t *a, uint8_t safety_state, uint32_t uptime_ms);

/** @brief Nano подтвердила LOCK: разрешение кончилось */
void start_auth_on_lock_ack(start_auth_t *a);

/**
 * @brief Время идёт
 * @return 1 — сейчас послать UNLOCK
 */
uint8_t start_auth_tick(start_auth_t *a, uint32_t now_ms);

/** @return 1 — запуск разрешён в этом включении ESP32 */
uint8_t start_auth_session(const start_auth_t *a);

/**
 * @brief Продолжить ли разрешение после включения ESP32 (ADR-0048 п. 5)
 *
 * @param clock_ok      Часы шли всё время: не было остановки генератора
 * @param record_ok     Запись о прошлом включении цела
 * @param was_unlocked  В прошлом включении запуск был разрешён
 * @param alive_s       Когда прошлое включение последний раз отметилось, с
 * @param now_s         Сейчас по тем же часам, с
 * @param grace_min     Сколько минут простоя прощается
 * @return 1 — разрешение продолжается
 */
uint8_t start_auth_grace(uint8_t clock_ok, uint8_t record_ok, uint8_t was_unlocked,
                         uint32_t alive_s, uint32_t now_s, uint16_t grace_min);
