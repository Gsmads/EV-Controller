/**
 * @file ctl_arbiter.h
 * @brief Один управляющий клиент (ADR-0041, ESP32_CONTRACT §3.4) — сторона ESP32
 *
 * Те же правила, что у моста (tools/gui/server.py):
 *   - педали, тормоз, стенд, снятие E-STOP, запись настроек и остальные
 *     «управляющие» команды принимаются только от клиента, держащего
 *     управление;
 *   - свободное управление берёт первая же управляющая команда;
 *   - ctl_take() передаёт управление явно (кнопка «Взять управление»);
 *   - ушедший клиент управление освобождает;
 *   - E-STOP, ping, запрос телеметрии и чтение настроек — от любого:
 *     остановить машину может каждый, кто её видит;
 *   - отказ — NACK с кодом моста 0xF1, не чаще раза в секунду на клиента
 *     и команду: удерживаемые команды повторяются 10 раз в секунду.
 *
 * Список «кто какую команду может слать» сверяется с мостом сторожем
 * esp32/tests/check_arbiter_vs_bridge.py: разойтись они не могут.
 */
#pragma once
#include <stdint.h>

#define CTL_MAX_CLIENTS        8u      /**< клиентов WebSocket одновременно */
#define CTL_NOBODY             0xFFu   /**< управление свободно */
#define CTL_REFUSAL_REPEAT_MS  1000u   /**< отказ одной команде одного клиента — не чаще */
#define CTL_ERR_NOT_CONTROLLER 0xF1u   /**< код отказа моста, прошивка коды 0xF0+ не выдаёт */

/** Кто вправе слать команду */
typedef enum {
    CTL_ANYONE = 0,   /**< любой клиент */
    CTL_CONTROL,      /**< только управляющий */
    CTL_INTERNAL,     /**< только сама ESP32 (LINK_STATUS): от клиента — не пересылать */
    CTL_UNKNOWN       /**< команды нет в протоколе: не пересылать */
} ctl_class_t;

/** Решение по команде клиента */
typedef enum {
    CTL_FORWARD = 0,  /**< переслать Nano */
    CTL_REFUSE,       /**< не пересылать, послать клиенту NACK 0xF1 */
    CTL_REFUSE_QUIET, /**< не пересылать, NACK этому клиенту на эту команду уже был меньше секунды назад */
    CTL_DROP          /**< не пересылать: команда внутренняя или неизвестная */
} ctl_verdict_t;

typedef struct {
    uint8_t  controller;                           /**< номер клиента или CTL_NOBODY */
    uint32_t refused_at[CTL_MAX_CLIENTS][32];      /**< время отказа по номеру управляющей команды */
    uint32_t refused_seen[CTL_MAX_CLIENTS];        /**< биты: отказ по команде уже был */
} ctl_arbiter_t;

/** @return ctl_class_t команды */
uint8_t ctl_class_of(uint8_t cmd);

/** @brief Управление свободно, отказов не было */
void ctl_init(ctl_arbiter_t *a);

/**
 * @brief Решить, пересылать ли команду клиента
 *
 * @param a       Арбитр
 * @param client  Номер клиента, 0…CTL_MAX_CLIENTS-1
 * @param cmd     Код команды (CMD_*)
 * @param now_ms  Время
 * @param changed Сюда 1, если управление перешло (разослать всем «кто управляет»)
 * @return ctl_verdict_t
 */
uint8_t ctl_check(ctl_arbiter_t *a, uint8_t client, uint8_t cmd, uint32_t now_ms, uint8_t *changed);

/** @brief Клиент берёт управление явно. @return 1 — управление перешло */
uint8_t ctl_take(ctl_arbiter_t *a, uint8_t client);

/**
 * @brief Клиент ушёл: его отказы забываются, управление освобождается
 *
 * Удерживаемый им газ снимет сторож виртуальной педали Nano через 200 мс.
 * @return 1 — ушёл управляющий, управление свободно
 */
uint8_t ctl_client_gone(ctl_arbiter_t *a, uint8_t client);

/** @return Номер управляющего клиента или CTL_NOBODY */
uint8_t ctl_controller(const ctl_arbiter_t *a);
