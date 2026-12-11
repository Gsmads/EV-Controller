/**
 * @file nano_link.h
 * @brief Связь ESP32 с Nano по контракту (docs/ESP32_CONTRACT.md §3–4, ADR-0046)
 *
 * Что делает модуль — и только это:
 *   - LINK_STATUS раз в NANO_LINK_STATUS_MS и сразу, как сменился признак
 *     «телефон подключён» (контракт §3.8, ADR-0006). Без неё Nano не
 *     отличает «телефон ушёл» от «пульт молчит»;
 *   - нет ни одного пакета NANO_LINK_LOST_MS — связь потеряна (§4):
 *     показать в вебе, продолжать слать и ждать;
 *   - E-STOP, начатый самой ESP32 (кнопка на плате, будущая помощь при
 *     движении), — до подтверждения: ACK на 0x04 или бит защёлки в
 *     телеметрии (§3.2). Повтор — как у кнопки веба: 100 мс первые 2 с,
 *     дальше раз в 500 мс;
 *   - последняя телеметрия — только версии PROTO_VERSION_MAJOR (§3.9):
 *     кадр другой версии не разбирается, состояние — «другая версия»;
 *   - пересылка команд веба. Пока телеметрия не читается, газ, стенд,
 *     снятие E-STOP и запись настроек не пересылаются — как у моста:
 *     состояние машины не видно, а смещения настроек могут быть другими.
 *
 * Удерживаемые педали повторяет веб, а не этот модуль: повторять можно
 * только удержание, которое клиент видит (§3.1). Кто вправе слать
 * команды — ctl_arbiter.h.
 *
 * Время — параметром now_ms, отправка — функцией прошивки: модуль не знает
 * ни часов, ни UART и проверяется на компьютере.
 */
#pragma once
#include <stdint.h>
#include "app_protocol.h"

#define NANO_LINK_STATUS_MS      200u   /**< период LINK_STATUS (контракт §3.8) */
#define NANO_LINK_LOST_MS        500u   /**< тишина Nano — связь потеряна (§4) */
#define NANO_ESTOP_FAST_MS       100u   /**< повтор E-STOP первые NANO_ESTOP_FAST_TRIES раз */
#define NANO_ESTOP_FAST_TRIES    20u    /**< 2 с частых повторов, как у кнопки веба */
#define NANO_ESTOP_SLOW_MS       500u   /**< дальше — пока не подтвердят */

/** Отправить готовый кадр в линию. Вызывается изнутри модуля. */
typedef void (*nano_send_fn)(const uint8_t *frame, uint16_t len, void *ctx);

/** Бит защёлки E-STOP в поле faults телеметрии (svc_safety.h
    SAFETY_FAULT_ESTOP, PROTOCOL.md). Совпадение проверяет test_nano_link. */
#define NANO_FAULT_ESTOP  0x0001u

/** Связь с Nano по факту приёма */
typedef enum {
    NANO_LINK_NEVER = 0,   /**< с включения не пришло ни одного пакета */
    NANO_LINK_ALIVE,       /**< пакеты идут */
    NANO_LINK_LOST         /**< были и пропали дольше NANO_LINK_LOST_MS */
} nano_link_state_t;

/** Что известно о телеметрии */
typedef enum {
    NANO_TLM_NONE = 0,     /**< кадров ещё не было */
    NANO_TLM_OK,           /**< последний кадр — нашей версии */
    NANO_TLM_OTHER_VERSION /**< последний кадр другой версии или длины: не разобран */
} nano_tlm_state_t;

/** Итог пересылки команды */
typedef enum {
    NANO_SEND_OK = 0,
    NANO_SEND_BLIND,       /**< телеметрия не читается: команда, двигающая машину или пишущая настройки, не послана */
    NANO_SEND_BAD          /**< данные длиннее PROTO_MAX_PAYLOAD */
} nano_send_result_t;

typedef struct {
    nano_send_fn send;
    void        *ctx;
    uint32_t     last_status_ms;   /**< когда ушла последняя LINK_STATUS */
    uint8_t      status_sent;      /**< хоть одна LINK_STATUS ушла */
    uint8_t      remote;           /**< телефон подключён — бит 0 LINK_STATUS */
    uint32_t     last_rx_ms;       /**< когда пришёл последний пакет */
    uint8_t      state;            /**< nano_link_state_t */
    uint8_t      tlm_state;        /**< nano_tlm_state_t */
    uint8_t      tlm_major;        /**< первый байт последнего кадра телеметрии */
    telemetry_packet_t tlm;        /**< последний кадр нашей версии */
    uint8_t      tlm_len;          /**< его длина: от TLM_V5_MIN_SIZE до sizeof(telemetry_packet_t) */
    uint8_t      estop_pending;    /**< E-STOP ESP32 ждёт подтверждения */
    uint16_t     estop_tries;      /**< сколько раз послан */
    uint32_t     estop_last_ms;    /**< когда послан последний раз */
} nano_link_t;

/**
 * @brief Начальное состояние
 * @param l    Связь
 * @param send Отправка кадра в линию
 * @param ctx  Передаётся в send как есть
 */
void nano_link_init(nano_link_t *l, nano_send_fn send, void *ctx);

/**
 * @brief Признак «телефон подключён» для LINK_STATUS
 *
 * Сменился — LINK_STATUS уходит сразу, не дожидаясь периода (§3.8). Что
 * считать подключённым телефоном, решает прошивка: например, есть ли
 * вкладка, держащая управление.
 */
void nano_link_set_remote(nano_link_t *l, uint8_t connected, uint32_t now_ms);

/**
 * @brief Сторожа по времени: LINK_STATUS, потеря связи, повтор E-STOP
 *
 * Частота вызова: не реже раза в 10 мс — точность периодов не грубее.
 */
void nano_link_tick(nano_link_t *l, uint32_t now_ms);

/**
 * @brief Пакет от Nano (CMD | PAYLOAD, без CRC — nano_rx_t.packet)
 *
 * Любой годный пакет — признак связи. Телеметрия разбирается, ACK на
 * E-STOP снимает его повтор.
 */
void nano_link_on_packet(nano_link_t *l, const uint8_t *pkt, uint8_t len, uint32_t now_ms);

/**
 * @brief E-STOP от самой ESP32: послать сейчас и повторять до подтверждения
 *
 * Повторное нажатие, пока ждём подтверждения, счёт не сбрасывает.
 */
void nano_link_estop(nano_link_t *l, uint32_t now_ms);

/**
 * @brief Переслать команду веба
 *
 * Проверка «кто вправе» — до этого, в ctl_arbiter.
 *
 * @return nano_send_result_t
 */
uint8_t nano_link_send(nano_link_t *l, uint8_t cmd, const uint8_t *payload, uint8_t len);

/** @return nano_link_state_t */
uint8_t nano_link_state(const nano_link_t *l);

/** @return nano_tlm_state_t */
uint8_t nano_link_telemetry_state(const nano_link_t *l);

/** @return Последний кадр нашей версии; NULL — его нет или последний был другой версии */
const telemetry_packet_t *nano_link_telemetry(const nano_link_t *l);

/**
 * @return Длина последнего кадра нашей версии. Короче sizeof(telemetry_packet_t) —
 *         прошивка Nano 5.0–5.2 (57 байт): полей руля в кадре нет, на их
 *         месте метки (ADR-0053). Без кадра — 0.
 */
uint8_t nano_link_telemetry_len(const nano_link_t *l);

/** @return Старшая версия последнего кадра телеметрии — для подсказки «обновите прошивку или ESP32» */
uint8_t nano_link_telemetry_major(const nano_link_t *l);

/** @return 1 — E-STOP ESP32 ещё не подтверждён */
uint8_t nano_link_estop_pending(const nano_link_t *l);
