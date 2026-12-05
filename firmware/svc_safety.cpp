/**
 * @file svc_safety.cpp
 * @brief Супервизор движения (ADR-0029, ADR-0030)
 */
#include "svc_safety.h"
#include "hal_system.h"

static safety_state_t state;
static uint8_t        idle;           /* ШИМ и цель — ноль */
static uint32_t       idle_since_ms;  /* с какого момента */
static speed_motion_t motion;

void svc_safety_init(void)
{
    state = SAFETY_LOCKED;      /* газ в полу при включении — не едем */
    /* После сброса машина может катиться (сброс по питанию на ходу),
       поэтому отсчёт наката начинается с включения, а движение —
       неизвестно, пока не скажут датчики. */
    idle = 1;
    idle_since_ms = hal_system_millis();
    motion = SPEED_MOTION_UNKNOWN;
}

safety_state_t svc_safety_update(uint16_t gas_effective)
{
    /* Блокировка снимается, когда газ хоть раз стал нулём. E-STOP так
       не снимается: только svc_safety_estop_release(). */
    if (state == SAFETY_LOCKED && gas_effective == 0) {
        state = SAFETY_DRIVE;
    }
    return state;
}

void svc_safety_outputs(uint16_t pwm, uint16_t target, speed_motion_t m)
{
    /* Цель тоже учитывается: в такте, где газ уже нажат, а рампа ещё
       не сдвинула ШИМ с нуля, драйверы уже разрешены (svc_motor). */
    uint8_t now_idle = (pwm == 0 && target == 0) ? 1 : 0;
    if (now_idle && !idle) idle_since_ms = hal_system_millis();
    idle = now_idle;
    motion = m;
}

void svc_safety_estop(void)
{
    state = SAFETY_ESTOP;
}

uint8_t svc_safety_estop_release(uint16_t gas_effective)
{
    if (state != SAFETY_ESTOP) return 1;    /* снимать нечего */
    if (gas_effective != 0)    return 0;    /* газ нажат: снятие сдвинуло бы машину */
    state = SAFETY_LOCKED;                  /* ехать — после отпускания газа */
    return 1;
}

void svc_safety_rearm(void)
{
    if (state == SAFETY_DRIVE) state = SAFETY_LOCKED;
}

safety_state_t svc_safety_get_state(void)
{
    return state;
}

uint8_t svc_safety_is_standstill(void)
{
    if (!idle) return 0;
    switch (motion) {
        case SPEED_MOTION_STOPPED: return 1;
        case SPEED_MOTION_MOVING:  return 0;
        default:
            /* Датчики молчат: стоянка — только когда с остановки ШИМ
               прошло время наката. */
            return ((uint32_t)(hal_system_millis() - idle_since_ms) >= SAFETY_COAST_MS) ? 1 : 0;
    }
}

uint16_t svc_safety_faults(void)
{
    switch (state) {
        case SAFETY_ESTOP:  return SAFETY_FAULT_ESTOP;
        case SAFETY_LOCKED: return SAFETY_FAULT_INTERLOCK;
        default:            return 0;
    }
}
