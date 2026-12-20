/**
 * @file app_telemetry.cpp
 * @brief Сборка кадра телеметрии v5
 */
#include <stddef.h>          /* offsetof */
#include "app_telemetry.h"
#include "app_control.h"
#include "svc_pedals.h"
#include "svc_ramp.h"
#include "svc_motor.h"
#include "svc_speed.h"
#include "svc_safety.h"
#include "svc_power.h"
#include "svc_link.h"
#include "svc_mode.h"
#include "svc_current.h"
#include "svc_steer.h"
#include "cfg_settings.h"
#include "drv_pca9535.h"
#include "hal_system.h"

/* Значения перечислений уходят в кадр как есть, и мост разбирает их по
   таблице PROTOCOL.md. Сменилась нумерация или не влезает в своё поле —
   сборка падает здесь, а не веб показывает чужое состояние. */
static_assert(sizeof(telemetry_packet_t) == 60, "телеметрия 5.3: 60 байт (PROTOCOL.md)");
static_assert(offsetof(telemetry_packet_t, steer_force) == TLM_V5_MIN_SIZE,
              "поля руля дописаны за кадром 5.0–5.2 (ADR-0053)");
static_assert(sizeof(telemetry_packet_t) <= PROTO_MAX_PAYLOAD, "кадр не влезает в протокол");
static_assert(SAFETY_LOCKED == 0 && SAFETY_DRIVE == 1 && SAFETY_ESTOP == 2 &&
              SAFETY_START_LOCK == 3,
              "state: номера состояний супервизора закреплены протоколом");
static_assert(LEVER_P == 0 && LEVER_R == 1 && LEVER_F1 == 2 && LEVER_F2 == 3 &&
              LEVER_NONE == 4 && LEVER_MULTI == 5 && LEVER_UNKNOWN == 6 &&
              LEVER_CONFIG == 7,
              "lever_link: номера положений рычага закреплены протоколом");
static_assert(LINK_PEER_NEVER == 0 && LINK_PEER_ALIVE == 1 && LINK_PEER_LOST == 2,
              "lever_link: номера состояний пульта закреплены протоколом");
static_assert(SPEED_NO_DATA == 0 && SPEED_STOPPED == 1 && SPEED_MOVING == 2,
              "sensors: номера состояний колеса закреплены протоколом");
static_assert(PCA9535_LINK_UNKNOWN == 0 && PCA9535_LINK_OK == 1 && PCA9535_LINK_FAULT == 2,
              "sensors: номера состояний связи с PCA9535 закреплены протоколом");
static_assert(SETTINGS_SRC_RESET <= TLM_SETTINGS_SRC_MASK,
              "settings_source: источник не влезает в тетраду");

/** Байт состояния: супервизор, стоянка, выходы, реле, направление, запись */
static uint8_t pack_state(void)
{
    uint8_t s = (uint8_t)((uint8_t)svc_safety_get_state() & TLM_STATE_SAFETY_MASK);
    if (svc_safety_is_standstill())    s |= TLM_STATE_STANDSTILL;
    if (app_control_outputs_on())      s |= TLM_STATE_OUTPUTS_ON;
    if (svc_power_motors_on())         s |= TLM_STATE_MOTOR_POWER;
    if (svc_motor_reverse())           s |= TLM_STATE_REVERSE;
    if (app_control_direction_hold())  s |= TLM_STATE_DIR_HOLD;
    if (cfg_settings_save_busy())      s |= TLM_STATE_SAVING;
    return s;
}

/** Байт рычага и связи: положение, пульт, телефон */
static uint8_t pack_lever_link(void)
{
    uint8_t v = (uint8_t)((uint8_t)svc_mode_lever() & TLM_LEVER_MASK);
    v |= (uint8_t)(((uint8_t)svc_link_peer() << TLM_LINK_SHIFT) & TLM_LINK_MASK);
    if (svc_link_remote()) v |= TLM_LINK_REMOTE;
    return v;
}

/** Байт датчиков: что известно о колёсах, связь с PCA9535, край канала тока */
static uint8_t pack_sensors(const current_reading_t *l, const current_reading_t *r)
{
    uint8_t v = (uint8_t)((uint8_t)svc_speed_get_state(SPEED_WHEEL_LEFT) & TLM_SENSORS_WHEEL_L_MASK);
    v |= (uint8_t)(((uint8_t)svc_speed_get_state(SPEED_WHEEL_RIGHT) << TLM_SENSORS_WHEEL_R_SHIFT)
                   & TLM_SENSORS_WHEEL_R_MASK);
    v |= (uint8_t)(((uint8_t)drv_pca9535_link() << TLM_SENSORS_PCA_SHIFT) & TLM_SENSORS_PCA_MASK);
    if (l->state == CURRENT_AT_LEAST) v |= TLM_SENSORS_CURRENT_L_AT_LEAST;
    if (r->state == CURRENT_AT_LEAST) v |= TLM_SENSORS_CURRENT_R_AT_LEAST;
    return v;
}

/** Ток в кадр: «нет данных» — метка, а не ноль */
static int16_t pack_current(const current_reading_t *c)
{
    return (c->state == CURRENT_NO_DATA) ? TLM_CURRENT_NO_DATA : c->ma;
}

/** Байт источника настроек: источник и сколько полей заменено (до 15) */
static uint8_t pack_settings_source(void)
{
    uint8_t fixed = cfg_settings_repaired_count();
    if (fixed > 15) fixed = 15;
    return (uint8_t)(((uint8_t)cfg_settings_source() & TLM_SETTINGS_SRC_MASK) |
                     (uint8_t)(fixed << TLM_SETTINGS_FIXED_SHIFT));
}

/** Усилие на руле в кадр (ADR-0053): отсчёт HX711 / 256 с округлением
    вниз — у каждого значения ровно 256 отсчётов, у нуля тоже; при
    округлении к нулю нулю досталось бы 511. 16 бит покрывают всю шкалу
    HX711, а шаг 256 отсчётов — около 0,1 г на датчике 1 кг и 1,2 г на
    10 кг: для усилия на руле (сотни граммов и килограммы) это ничто.
    «Нет данных» — метка.
    −32768 совпало бы с меткой и прижимается к −32767: это и так край. */
static int16_t pack_steer_force(void)
{
    int32_t raw;
    if (svc_steer_force(&raw) != STEER_OK) return TLM_STEER_NO_DATA;
    /* Деление вниз без сдвига отрицательного числа: сдвиг вправо
       отрицательного по стандарту C++11 зависит от компилятора */
    int32_t v = (raw >= 0) ? (raw / 256) : -((-raw + 255) / 256);
    if (v < -32767) v = -32767;
    if (v > 32767)  v = 32767;
    return (int16_t)v;
}

/** Положение руля в кадр: АЦП / 4. Полный отсчёт в кадр уже не входит. */
static uint8_t pack_steer_pos(void)
{
    uint16_t a = svc_steer_pos_adc();
    if (a > 1023) a = 1023;
    return (uint8_t)(a >> 2);
}

void app_telemetry_fill(telemetry_packet_t *t)
{
    t->proto_major = PROTO_VERSION_MAJOR;
    t->drive_mode  = svc_mode_reported();   /* режим от рычага (ADR-0040) */

    /* Педали — раздельно по источникам */
    t->gas_physical    = svc_pedals_get_gas_physical();
    t->gas_uart        = svc_pedals_get_gas_uart();
    t->gas_effective   = svc_pedals_get_gas();
    t->brake_physical  = svc_pedals_get_brake_physical();
    t->brake_uart      = svc_pedals_get_brake_uart();
    t->brake_effective = svc_pedals_get_brake();

    /* ШИМ: цель — та, что решил супервизор, а не педаль */
    t->target_pwm  = app_control_get_target();
    t->current_pwm = svc_ramp_get_current();
    t->pwm_freq_hz = svc_motor_get_frequency();

    /* Скорость */
    t->speed_rpm_l   = svc_speed_get_rpm(SPEED_WHEEL_LEFT);
    t->speed_rpm_r   = svc_speed_get_rpm(SPEED_WHEEL_RIGHT);
    t->speed_kmh_x10 = svc_speed_get_kmh_x10();

    /* Токи (ADR-0043): среднее за период кадра. Снимаются один раз:
       снятие начинает новый период. */
    current_reading_t cl = svc_current_take(CURRENT_MOTOR_LEFT);
    current_reading_t cr = svc_current_take(CURRENT_MOTOR_RIGHT);
    t->current_ma_l = pack_current(&cl);
    t->current_ma_r = pack_current(&cr);

    t->faults    = app_control_get_faults();
    t->uptime_ms = hal_system_millis();

    /* Состояние целиком */
    t->state             = pack_state();
    t->lever_link        = pack_lever_link();
    t->sensors           = pack_sensors(&cl, &cr);
    t->panel_inputs      = drv_pca9535_last_inputs();
    t->reset_cause       = hal_system_reset_cause();
    t->settings_source   = pack_settings_source();
    t->settings_repaired = cfg_settings_repaired_first();

    /* Счётчики с включения */
    t->rx_bad_frames   = app_protocol_bad_frames();
    t->tx_dropped      = app_protocol_tx_dropped();
    t->late_steps      = app_control_late_steps();
    t->pca9535_faults  = drv_pca9535_fault_count();
    t->pulses_l        = svc_speed_get_pulses(SPEED_WHEEL_LEFT);
    t->pulses_r        = svc_speed_get_pulses(SPEED_WHEEL_RIGHT);
    t->longest_step_ms = app_control_longest_step_ms();

    /* Датчики руля (ADR-0053) */
    t->steer_force = pack_steer_force();
    t->steer_pos   = pack_steer_pos();
}
