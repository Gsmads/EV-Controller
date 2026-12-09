/**
 * @file app_control.h
 * @brief Такт управления 100 Гц: команды → педали → супервизор → рампа → выходы
 *
 * Раньше это была функция task_control внутри EV_Controller.ino, и сквозную
 * цепочку «педаль → ШИМ» нельзя было проверить ни одним тестом. Теперь
 * цепочка живёт здесь и покрыта tests/test_app_control.c.
 *
 * Порядок внутри такта:
 *   1. app_protocol_update  — команды (E-STOP, педали веба, настройки);
 *   2. svc_pedals_update    — физические педали и комбинатор;
 *   3. svc_safety_update    — можно ли ехать (ADR-0029, ADR-0030);
 *   4. цель ШИМ: в DRIVE — от педалей, иначе 0; в ESTOP тормоз — 1023,
 *      то есть максимальный темп, мимо комбинатора;
 *   5. svc_ramp_update      — плавное изменение ШИМ;
 *   6. svc_motor_apply      — стоим и газа нет: драйверы в STOP (ADR-0028);
 *   7. cfg_settings_save_step — фоновая запись настроек, байт за такт;
 *   8. svc_safety_outputs   — признак стоянки по только что выставленным
 *      выходам: его проверяют команды следующего такта.
 *   9. svc_power_update     — реле питания моторов: включены, пока можно
 *      ехать; после E-STOP выключаются на стоянке (ADR-0039).
 *
 * Слой: Application. Платформенного кода нет.
 */
#pragma once
#include <stdint.h>

/** Период такта управления: планировщик вызывает такт не чаще (ADR-0037) */
#define APP_CONTROL_PERIOD_MS   10u

/**
 * Такт длиннее — опоздание: пропущен хотя бы один такт, и рампа режет
 * рост (SVC_RAMP_DT_UP_MAX_MS — два номинальных такта)
 */
#define APP_CONTROL_LATE_MS     (2u * APP_CONTROL_PERIOD_MS)

/** Бит поля faults: выходы 595 в ручном режиме стенда (ADR-0028) */
#define CONTROL_FAULT_BENCH     0x0004
/** Бит поля faults: пульт был на связи и замолчал (ADR-0006) */
#define CONTROL_FAULT_LINK_LOST 0x0008

/** Инициализация после настроек и сервисов. Профиль — Eco (режимов нет). */
void app_control_init(void);

/** Один такт управления. Планировщик, 100 Гц. */
void app_control_step(void);

/** Цель ШИМ последнего такта: 0 в LOCKED и ESTOP */
uint16_t app_control_get_target(void);

/** Биты faults для телеметрии: SAFETY_FAULT_* и CONTROL_FAULT_* */
uint16_t app_control_get_faults(void);

/** Драйверы колёс разрешены в последнем такте (MOTOR_OUT_DRIVE) */
uint8_t app_control_outputs_on(void);

/** Последний такт держал цель ноль ради смены направления (ADR-0040) */
uint8_t app_control_direction_hold(void);

/**
 * @brief Сколько тактов опоздало с включения (телеметрия v4)
 *
 * Опоздание — такт длиннее APP_CONTROL_LATE_MS: цикл перегружен или
 * какая-то задача держит его дольше такта. Счётчик сам не обнуляется.
 * @return число тактов, 65535 — и больше
 */
uint16_t app_control_late_steps(void);

/**
 * @brief Самый длинный такт с включения (телеметрия v4)
 * @return миллисекунды, 255 — и длиннее
 */
uint8_t app_control_longest_step_ms(void);
