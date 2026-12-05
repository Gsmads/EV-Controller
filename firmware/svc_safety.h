/**
 * @file svc_safety.h
 * @brief Супервизор движения: можно ли сейчас ехать
 *
 * Единственный владелец решения «ехать или нет». Педали, протокол
 * и настройки на мотор напрямую больше не действуют: цикл управления
 * (app_control) спрашивает состояние у супервизора.
 *
 *   LOCKED — блокировка старта (ADR-0030): после включения, снятия E-STOP
 *            и смены настроек ехать можно, только когда газ хоть раз стал
 *            нулём;
 *   DRIVE  — можно ехать;
 *   ESTOP  — E-STOP защёлкнут (ADR-0029): ШИМ сводится к нулю максимальным
 *            темпом тормоза, мимо комбинатора педалей; снимается только
 *            явной командой и только при отпущенном газе.
 *
 * Слой: Services. Платформенного кода нет.
 */
#pragma once
#include <stdint.h>

typedef enum {
    SAFETY_LOCKED = 0,
    SAFETY_DRIVE  = 1,
    SAFETY_ESTOP  = 2
} safety_state_t;

/* Биты поля faults телеметрии, которые выставляет супервизор */
#define SAFETY_FAULT_ESTOP      0x0001  /**< E-STOP защёлкнут */
#define SAFETY_FAULT_INTERLOCK  0x0002  /**< ждём отпускания газа */

/** Состояние после включения: LOCKED, стоянка. */
void svc_safety_init(void);

/**
 * @brief Начало такта: переходы состояний по газу (100 Гц)
 * @param gas_effective  газ после комбинатора, 0–1023
 * @return состояние на этот такт
 */
safety_state_t svc_safety_update(uint16_t gas_effective);

/**
 * @brief Конец такта: что выставлено на выходах (100 Гц)
 *
 * Вызывается после svc_motor_apply. Поэтому признак стоянки описывает
 * выходы, которые действуют прямо сейчас, и команды следующего такта
 * (SAVE, сброс настроек, стенд) проверяют именно их. Раньше признак
 * считался в начале такта по ШИМ позапрошлого такта и отставал на такт.
 * @param pwm            ШИМ этого такта после рампы
 * @param target         цель ШИМ этого такта
 * @param wheels_moving  1, если хоть одно колесо даёт импульсы скорости
 */
void svc_safety_outputs(uint16_t pwm, uint16_t target, uint8_t wheels_moving);

/** Защёлкнуть E-STOP. Из любого состояния. */
void svc_safety_estop(void);

/**
 * @brief Снять E-STOP
 * @param gas_effective газ после комбинатора
 * @return 1 — снят или не был защёлкнут; 0 — газ нажат, E-STOP остаётся
 * После снятия — LOCKED: ехать можно после отпускания газа.
 */
uint8_t svc_safety_estop_release(uint16_t gas_effective);

/** Взвести блокировку старта (смена настроек). E-STOP не снимает. */
void svc_safety_rearm(void);

/** Текущее состояние */
safety_state_t svc_safety_get_state(void);

/** @return 1, если ШИМ и цель ноль и колёса не крутятся (конец прошлого такта) */
uint8_t svc_safety_is_standstill(void);

/** Биты SAFETY_FAULT_* для телеметрии */
uint16_t svc_safety_faults(void);
