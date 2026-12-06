/**
 * @file svc_power.cpp
 * @brief Политика реле питания (ADR-0039)
 */
#include "svc_power.h"
#include "drv_pca9535.h"

static uint8_t motors_on;

static void apply(uint8_t on)
{
    motors_on = on;
    (void)drv_pca9535_set_outputs(on ? (uint8_t)(PCA9535_OUT_RELAY_LEFT | PCA9535_OUT_RELAY_RIGHT)
                                     : (uint8_t)0);
}

void svc_power_init(void)
{
    motors_on = 0;
}

void svc_power_update(safety_state_t st, uint8_t standstill)
{
    if (st == SAFETY_DRIVE) {
        if (!motors_on) apply(1);
    } else if (st == SAFETY_ESTOP && standstill) {
        if (motors_on) apply(0);
    }
    /* LOCKED после записи параметра или E-STOP на ходу — без изменений */
}

uint8_t svc_power_motors_on(void)
{
    return motors_on;
}
