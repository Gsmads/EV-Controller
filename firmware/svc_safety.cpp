/**
 * @file svc_safety.cpp
 * @brief Супервизор движения (ADR-0029, ADR-0030)
 */
#include "svc_safety.h"

static safety_state_t state;
static uint8_t        standstill;

void svc_safety_init(void)
{
    state = SAFETY_LOCKED;      /* газ в полу при включении — не едем */
    standstill = 1;
}

safety_state_t svc_safety_update(uint16_t gas_effective, uint16_t pwm_current,
                                 uint8_t wheels_moving)
{
    standstill = (pwm_current == 0 && !wheels_moving) ? 1 : 0;

    /* Блокировка снимается, когда газ хоть раз стал нулём. E-STOP так
       не снимается: только svc_safety_estop_release(). */
    if (state == SAFETY_LOCKED && gas_effective == 0) {
        state = SAFETY_DRIVE;
    }
    return state;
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
    return standstill;
}

uint16_t svc_safety_faults(void)
{
    switch (state) {
        case SAFETY_ESTOP:  return SAFETY_FAULT_ESTOP;
        case SAFETY_LOCKED: return SAFETY_FAULT_INTERLOCK;
        default:            return 0;
    }
}
