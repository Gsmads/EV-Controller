/**
 * @file lights.h
 * @brief Свет машины на ESP32 (ADR-0047 E3/E7, ADR-0049)
 *
 * Что горит и почему:
 *   - поворотники и аварийка — 90 вспышек в минуту (настройка), начинают
 *     со вспышки. Включают рычаг (вверх — правый, вниз — левый) и телефон
 *     (левый, правый, аварийка);
 *   - фара — фонарь на реле, режим разрывами питания (flashlight.h).
 *     Рычаг на себя — включить или выключить; от себя — дальний
 *     (максимум), вернули — ближний («меньше»). С телефона — включить,
 *     выключить и любой режим, в том числе мигание;
 *   - габариты — пока горит фара, и отдельно с телефона;
 *   - стоп-сигнал — тормоз нажат (brake_effective > 0) или защёлкнут
 *     E-STOP. Нет телеметрии Nano — по настройке, по умолчанию горит.
 *
 * Телефон и рычаг: главнее последнее действие. Рычаг действует, когда
 * его двигают: устоявшееся положение, которое не менялось, телефон не
 * перебивает. После включения ESP32 положение рычага применяется сразу
 * (вверх — горит правый), кроме «на себя»: оно действует только нажатием.
 *
 * Подбор фонаря (вопрос 1 в docs/ESP32_FIRMWARE.md §6): реле фары
 * вручную — замкнуть, разомкнуть, разрыв N мс. Пока идёт подбор, фара
 * не слушает ни рычаг, ни телефон; после него — заново через сброс
 * фонаря: что он показывает, ESP32 уже не знает. Две минуты без команд
 * подбора — конец сам.
 *
 * Какой вход и какое реле у какой функции — настройки (провода могут лечь
 * иначе, рычаг ещё не прозвонён). Модуль без часов и без I2C: входы и
 * телеметрию даёт оболочка, реле она же и переключает.
 * Тесты: esp32/tests/test_lights.cpp.
 */
#pragma once
#include <stdint.h>
#include "flashlight.h"

#define LIGHTS_IO           6       /**< реле и входов у KC868-A6 */
#define LIGHTS_DEBOUNCE_MS  50u     /**< положение рычага держится столько — принято */
#define LIGHTS_TURN_MIN     60      /**< вспышек в минуту: правила ЕЭК ООН — 60…120 */
#define LIGHTS_TURN_MAX     120
#define LIGHTS_TEST_IDLE_MS 120000u /**< подбор фонаря без команд — кончается сам */

typedef enum { LIGHT_HEAD = 0, LIGHT_LEFT, LIGHT_RIGHT, LIGHT_STOP, LIGHT_PARK, LIGHT_FN_COUNT } light_fn_t;
typedef enum { STALK_UP = 0, STALK_DOWN, STALK_PUSH, STALK_PULL, STALK_COUNT } stalk_pos_t;
typedef enum { TURN_OFF = 0, TURN_LEFT, TURN_RIGHT, TURN_HAZARD } turn_t;
typedef enum { HEAD_MAX = 0, HEAD_LOW, HEAD_BLINK, HEAD_MODE_COUNT } head_mode_t;
typedef enum { STOP_NONE = 0, STOP_BRAKE, STOP_ESTOP, STOP_UNKNOWN } stop_why_t;

/** Что не так в настройках (lights_cfg_check) */
typedef enum {
    LIGHTS_CFG_OK = 0,
    LIGHTS_BAD_RELAY,      /**< номер реле не 0…6 или одно реле у двух функций */
    LIGHTS_BAD_INPUT,      /**< номер входа не 0…6 или один вход у двух положений */
    LIGHTS_BAD_RATE,       /**< вспышек в минуту не 60…120 */
    LIGHTS_BAD_FLASH,      /**< времена фонаря: разрыв 50…2000 мс, горение 50…5000, сброс длиннее разрыва на 100…20000 */
    LIGHTS_BAD_MODES,      /**< режимов у фонаря не 1…8 или замыканий режима больше, чем режимов */
    LIGHTS_BAD_FLAG        /**< флаг не 0 и не 1 */
} lights_cfg_err_t;

typedef struct {
    uint8_t     relay[LIGHT_FN_COUNT];         /**< реле 1…6: фара, левый, правый, стоп, габариты; 0 — нет */
    uint8_t     input[STALK_COUNT];            /**< вход 1…6: вверх, вниз, от себя, на себя; 0 — нет */
    uint8_t     turn_per_min;                  /**< вспышек поворотника в минуту */
    uint8_t     stop_unknown;                  /**< 1 — без телеметрии Nano стоп-сигнал горит */
    uint8_t     head_closures[HEAD_MODE_COUNT];/**< замыканий подряд: максимум, меньше, мигание */
    flash_cfg_t flash;                         /**< времена разрывов фонаря */
} lights_cfg_t;

typedef struct {
    lights_cfg_t cfg;
    flashlight_t head;
    uint8_t  head_on;          /**< фара включена */
    uint8_t  head_mode;        /**< head_mode_t */
    uint8_t  turn;             /**< turn_t */
    uint32_t turn_since;       /**< начало мигания: первая вспышка сразу */
    uint8_t  park;             /**< габариты с телефона */
    uint8_t  raw;              /**< входы: биты 0…5, 1 — замкнут */
    uint8_t  raw_ok;           /**< последний опрос входов удался */
    uint8_t  pending;          /**< положения рычага из входов, ещё не устоялись: биты STALK_* */
    uint32_t pending_since;
    uint8_t  stalk;            /**< принятые положения: биты STALK_* */
    uint8_t  stalk_known;      /**< рычаг прочитан хоть раз */
    uint8_t  stalk_error;      /**< вверх и вниз сразу: провода перепутаны */
    uint8_t  nano_known;       /**< телеметрия Nano свежая */
    uint8_t  braking;
    uint8_t  estop;
    uint8_t  out;              /**< что горит: биты LIGHT_* */
    uint8_t  stop_why;         /**< stop_why_t */
    uint8_t  test;             /**< подбор фонаря: реле фары вручную */
    uint8_t  test_on;          /**< подбор: замкнуто */
    uint8_t  test_gap;         /**< подбор: идёт разрыв */
    uint32_t test_gap_since;
    uint16_t test_gap_ms;
    uint32_t test_last;        /**< последняя команда подбора */
} lights_t;

/** @brief Умолчания: реле 1–5 — фара, левый, правый, стоп, габариты; входы 1–4 — вверх, вниз, от себя, на себя */
void lights_cfg_default(lights_cfg_t *c);

/** @return lights_cfg_err_t: LIGHTS_CFG_OK — настройки годятся */
uint8_t lights_cfg_check(const lights_cfg_t *c);

/** @brief Начальное состояние: всё выключено, фара — после сброса фонаря */
void lights_init(lights_t *l, const lights_cfg_t *c, uint32_t now_ms);

/** @brief Новые настройки (уже проверенные). Фонарь — заново, через сброс; что включено — остаётся */
void lights_apply_cfg(lights_t *l, const lights_cfg_t *c, uint32_t now_ms);

/**
 * @brief Входы KC868. Частота вызова: каждый опрос, раз в 20 мс.
 * @param ok     0 — опрос не удался: положение рычага прежнее
 * @param closed Биты 0…5 — входы 1…6, 1 — замкнут
 */
void lights_inputs(lights_t *l, uint8_t ok, uint8_t closed, uint32_t now_ms);

/**
 * @brief Телеметрия Nano для стоп-сигнала
 * @param known 1 — кадр свежий (Nano на связи и телеметрия читается)
 */
void lights_nano(lights_t *l, uint8_t known, uint16_t brake_effective, uint8_t estop);

/** @brief Телефон: фара вкл/выкл */
void lights_head(lights_t *l, uint8_t on);

/** @brief Телефон: режим фары (head_mode_t) */
void lights_head_mode(lights_t *l, uint8_t mode);

/** @brief Телефон: поворотники (turn_t) */
void lights_turn(lights_t *l, uint8_t turn, uint32_t now_ms);

/** @brief Телефон: габариты вкл/выкл */
void lights_park(lights_t *l, uint8_t on);

/** @brief Подбор фонаря: замкнуть (1) или разомкнуть (0) реле фары */
void lights_test_relay(lights_t *l, uint8_t on, uint32_t now_ms);

/** @brief Подбор фонаря: разомкнуть на ms (10…10000) и замкнуть */
void lights_test_gap(lights_t *l, uint16_t ms, uint32_t now_ms);

/** @brief Конец подбора: фара — как выбрано, через сброс фонаря */
void lights_test_end(lights_t *l, uint32_t now_ms);

/** @brief Время идёт: мигание, фонарь, реле. Частота вызова: не реже раза в 10 мс. */
void lights_tick(lights_t *l, uint32_t now_ms);

/** @return Реле: биты 0…5 — реле 1…6, 1 — замкнуть. Считается в lights_tick. */
uint8_t lights_relays(const lights_t *l);
