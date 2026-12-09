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
#include "svc_power.h"
#include "svc_link.h"
#include "svc_mode.h"
#include "svc_current.h"
#include "cfg_settings.h"
#include "hal_system.h"

#include <stddef.h>   /* NULL */

/* Опоздание и обрезка роста в рампе — одна граница: такт, в котором
   рампа режет рост, и есть опоздавший. Разойдись они — счётчик
   показывал бы не то, что чувствует машина. */
#if APP_CONTROL_LATE_MS != SVC_RAMP_DT_UP_MAX_MS
#error "APP_CONTROL_LATE_MS должен совпадать с SVC_RAMP_DT_UP_MAX_MS"
#endif

static const drive_profile_t *profile = NULL;
static uint16_t last_target;
static uint32_t last_step_ms;   /* время прошлого такта, для dt рампы */
static uint16_t late_steps;     /* такты длиннее APP_CONTROL_LATE_MS */
static uint8_t  outputs_on;     /* последний такт: драйверы разрешены */
static uint8_t  dir_hold;       /* последний такт: пауза смены направления */
static uint8_t  longest_ms;     /* самый длинный такт, мс */

void app_control_init(void)
{
    /* Режим задаёт рычаг (ADR-0040); до первого прочитанного положения —
       P, профиль Neutral: цель ноль. */
    svc_mode_init();
    profile = cfg_settings_get_profile(DRIVE_MODE_NEUTRAL);
    svc_safety_init();
    svc_power_init();
    svc_link_init();
    svc_current_init();
    last_target = 0;
    last_step_ms = hal_system_millis();
    late_steps = 0;
    longest_ms = 0;
    outputs_on = 0;
    dir_hold   = 0;
}

void app_control_step(void)
{
    /* 1. Команды. E-STOP и снятие защёлки идут через svc_safety. */
    app_protocol_update();

    /* 1а. Связь с пультом (ADR-0006): телефон ушёл или пульт замолчал.
       Снятие виртуальных педалей — до их опроса, чтобы этот же такт уже
       ехал без них. */
    uint8_t link = svc_link_update();
    if (link & LINK_ACT_RELEASE_VIRTUAL) {
        svc_pedals_set_uart_gas(0);
        svc_pedals_set_uart_brake(0);
    }

    /* 2. Педали: АЦП, фильтр, калибровка, комбинатор с вебом. */
    svc_pedals_update();
    uint16_t gas = svc_pedals_get_gas();

    /* 3. Супервизор: можно ли ехать. Политика «стоять» взводит блокировку
       ПОСЛЕ его решения: иначе давно отпущенный газ снял бы её в том же
       такте. Так цель — ноль каждый такт, пока связи нет, а когда она
       вернётся, ехать можно только после отпускания газа (ADR-0030).
       «Только Eco» соблюдается само: других режимов пока нет. */
    safety_state_t st = svc_safety_update(gas);

    /* 3а. Режим от рычага (ADR-0040): профиль, направление, P, пауза
       смены направления. Выход из P и смена направления взводят
       блокировку старта — так же, после решения супервизора. */
    mode_decision_t md = svc_mode_update(svc_safety_is_standstill(),
                                         (link & LINK_ACT_LIMIT_ECO) ? 1 : 0);
    profile = cfg_settings_get_profile((drive_mode_id_t)md.profile);
    svc_motor_set_reverse(md.reverse);
    if ((link & LINK_ACT_HOLD_STOP) || md.rearm) {
        svc_safety_rearm();
        st = svc_safety_get_state();
    }

    /* 4. Цель. Решает супервизор, а не педаль: в LOCKED и ESTOP цель 0,
       в ESTOP ещё и максимальный темп тормоза мимо комбинатора. */
    uint16_t target = 0;
    uint16_t brake  = svc_pedals_get_brake();
    if (st == SAFETY_DRIVE && !md.park && !md.hold) {
        target = svc_pedals_get_target_pwm(profile->max_pwm,
                                           cfg_settings_get()->motor_deadzone);
    } else if (st == SAFETY_ESTOP) {
        brake = 1023;
    }

    /* 5. Рампа — по фактическому времени с прошлого такта (AUDIT T-1,
       ADR-0037): планировщик обещает «не чаще 10 мс», а при загрузке
       такт длиннее. Больше 65535 мс не бывает, но и тогда спад ШИМ
       только догоняет время, а рост рампа сама ограничивает. */
    uint32_t now = hal_system_millis();
    uint32_t elapsed = now - last_step_ms;
    last_step_ms = now;
    uint16_t dt_ms = (elapsed > 0xFFFFUL) ? 0xFFFFu : (uint16_t)elapsed;
    if (elapsed > APP_CONTROL_LATE_MS && late_steps < 0xFFFFu) late_steps++;
    if (elapsed > longest_ms) longest_ms = (elapsed > 0xFFUL) ? 0xFFu : (uint8_t)elapsed;
    uint16_t pwm = svc_ramp_update(target, brake, profile, dt_ms);

    /* 6. Выходы. Пока ШИМ не ноль, драйверы разрешены — в том числе
       во время спада после E-STOP; стоим и газа нет — STOP. */
    motor_out_t out = (pwm > 0 || target > 0) ? MOTOR_OUT_DRIVE : MOTOR_OUT_SAFE;
    svc_motor_apply(out, pwm);
    outputs_on = (out == MOTOR_OUT_DRIVE) ? 1 : 0;
    dir_hold   = md.hold;

    /* 7. Фоновая запись настроек: не больше байта EEPROM за такт
       (ADR-0034); ACK на SAVE протокол отправит, когда она кончится. */
    cfg_settings_save_step();

    /* 8. Признак стоянки — по выходам, которые только что выставлены,
       и по датчикам скорости: накат без ШИМ — тоже не стоянка, а молчащие
       датчики — не повод считать колёса стоящими. */
    svc_safety_outputs(pwm, target, svc_speed_get_motion());

    /* 8а. Ток моторов — только замер, решений по нему нет (ADR-0043).
       Ноль датчика меряется, пока ток заведомо не течёт: стоим — значит,
       ШИМ и цель ноль и драйверы в STOP, — и стенд выключен: на стенде
       снятый ~STOP может крутить мотор (AUDIT H-1). */
    svc_current_update((svc_safety_is_standstill() && !svc_motor_bench_active()) ? 1 : 0);

    /* 9. Реле питания моторов (ADR-0039): включены, пока можно ехать;
       после E-STOP — выключаются, когда машина встала. */
    svc_power_update(st, svc_safety_is_standstill(), md.park);

    last_target = target;
}

uint16_t app_control_get_target(void)
{
    return last_target;
}

uint8_t app_control_outputs_on(void)
{
    return outputs_on;
}

uint8_t app_control_direction_hold(void)
{
    return dir_hold;
}

uint16_t app_control_late_steps(void)
{
    return late_steps;
}

uint8_t app_control_longest_step_ms(void)
{
    return longest_ms;
}

uint16_t app_control_get_faults(void)
{
    uint16_t f = svc_safety_faults();
    if (svc_motor_bench_active()) f |= CONTROL_FAULT_BENCH;
    if (svc_link_peer() == LINK_PEER_LOST) f |= CONTROL_FAULT_LINK_LOST;
    return f;
}
