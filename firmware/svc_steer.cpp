/**
 * @file svc_steer.cpp
 * @brief Датчики руля: усилие (HX711) и положение (потенциометр) — только измерение
 */
#include "svc_steer.h"
#include "hal_hx711.h"
#include "hal_adc.h"
#include "hal_system.h"

static int32_t  force_raw;      /* последний годный отсчёт HX711 */
static uint32_t force_at_ms;    /* когда он прочитан */
static uint8_t  force_valid;    /* 0 — отсчёта нет или линия залипла */
static uint16_t pos_adc;        /* последнее чтение АЦП положения */

/** Отсчёт ещё свежий. Разность по модулю 2^32 верна и через переход
    счётчика миллисекунд через ноль. */
static uint8_t force_fresh(uint32_t now_ms)
{
    return (uint8_t)(force_valid && (uint32_t)(now_ms - force_at_ms) <= SVC_STEER_STALE_MS);
}

void svc_steer_init(void)
{
    force_raw   = 0;
    force_at_ms = 0;
    force_valid = 0;
    /* Положение читается сразу: ноль до первого такта выглядел бы
       показанием руля в крайнем положении */
    pos_adc = hal_adc_read_signal(ANALOG_STEERING_POS);
}

void svc_steer_update(void)
{
    int32_t raw = 0;
    uint8_t r = hal_hx711_take(&raw);
    uint32_t now = hal_system_millis();

    if (r == HX711_SAMPLE) {
        force_raw   = raw;
        force_at_ms = now;
        force_valid = 1;
    } else if (r == HX711_STUCK) {
        /* Линия DOUT неисправна: прежний отсчёт уже не правда о руле */
        force_valid = 0;
    } else if (!force_fresh(now)) {
        /* Устарел — забываем, а не сравниваем возраст через 49 суток,
           когда счётчик миллисекунд обернётся и старый отсчёт покажется
           свежим */
        force_valid = 0;
    }

    pos_adc = hal_adc_read_signal(ANALOG_STEERING_POS);
}

uint8_t svc_steer_force(int32_t *raw)
{
    if (force_fresh(hal_system_millis())) {
        *raw = force_raw;
        return STEER_OK;
    }
    *raw = 0;
    return STEER_NO_DATA;
}

uint16_t svc_steer_pos_adc(void)
{
    return pos_adc;
}
