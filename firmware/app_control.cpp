/**
 * @file app_control.cpp
 * @brief Такт управления 100 Гц
 */
#include "app_control.h"
#include "app_protocol.h"
#include "svc_pedals.h"
#include "svc_ramp.h"
#include "svc_motor.h"
#include "svc_speed.h"
#include "svc_safety.h"
#include "cfg_settings.h"

#include <stddef.h>   /* NULL */

static const drive_profile_t *profile = NULL;
static uint16_t last_target;

void app_control_init(void)
{
    /* Автомата режимов ещё нет (заход 2): машина едет по профилю Eco,
       и телеметрия честно сообщает именно его. */
    profile = cfg_settings_get_profile(DRIVE_MODE_ECO);
    svc_safety_init();
    last_target = 0;
}

void app_control_step(void)
{
    /* 1. Команды. E-STOP и снятие защёлки идут через svc_safety. */
    app_protocol_update();

    /* 2. Педали: АЦП, фильтр, калибровка, комбинатор с вебом. */
    svc_pedals_update();
    uint16_t gas = svc_pedals_get_gas();

    /* 3. Супервизор: можно ли ехать. */
    safety_state_t st = svc_safety_update(gas);

    /* 4. Цель. Решает супервизор, а не педаль: в LOCKED и ESTOP цель 0,
       в ESTOP ещё и максимальный темп тормоза мимо комбинатора. */
    uint16_t target = 0;
    uint16_t brake  = svc_pedals_get_brake();
    if (st == SAFETY_DRIVE) {
        target = svc_pedals_get_target_pwm(profile->max_pwm,
                                           cfg_settings_get()->motor_deadzone);
    } else if (st == SAFETY_ESTOP) {
        brake = 1023;
    }

    /* 5. Рампа. */
    uint16_t pwm = svc_ramp_update(target, brake, profile);

    /* 6. Выходы. Пока ШИМ не ноль, драйверы разрешены — в том числе
       во время спада после E-STOP; стоим и газа нет — STOP. */
    motor_out_t out = (pwm > 0 || target > 0) ? MOTOR_OUT_DRIVE : MOTOR_OUT_SAFE;
    svc_motor_apply(out, pwm);

    /* 7. Фоновая запись настроек: не больше байта EEPROM за такт
       (ADR-0034); ACK на SAVE протокол отправит, когда она кончится. */
    cfg_settings_save_step();

    /* 8. Признак стоянки — по выходам, которые только что выставлены,
       и по датчикам скорости: накат без ШИМ — тоже не стоянка, а молчащие
       датчики — не повод считать колёса стоящими. */
    svc_safety_outputs(pwm, target, svc_speed_get_motion());

    last_target = target;
}

uint16_t app_control_get_target(void)
{
    return last_target;
}

uint16_t app_control_get_faults(void)
{
    uint16_t f = svc_safety_faults();
    if (svc_motor_bench_active()) f |= CONTROL_FAULT_BENCH;
    return f;
}
