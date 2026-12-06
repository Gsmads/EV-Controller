/**
 * @file svc_motor.cpp
 * @brief Выходы драйверов колёс (ADR-0028)
 */
#include "svc_motor.h"
#include "hal_pwm.h"
#include "hal_gpio.h"
#include "hal_system.h"
#include "drv_hc595.h"
#include "cfg_board.h"
#include "cfg_settings.h"

/* ====================================================================
 *  Внутренние данные
 * ==================================================================== */

static uint16_t current_norm[MOTOR_COUNT] = {0, 0};
static uint8_t  bench_on;
static uint8_t  bench_bits;
static uint32_t bench_ms;       /* последний повтор команды стенда */
/* Полярность DIR, зафиксированная на безопасных выходах. На ходу
   шаблон «ехать» берёт её отсюда, а не из настроек: смена 0x0702 под
   газом — это реверс, а ZS-X11H реверсирует без задержки. */
static uint8_t  fwd_dir;
static uint8_t  rev_wanted;     /* направление, которое просит автомат режимов */
static uint8_t  rev_latched;    /* защёлкнуто на безопасных выходах */

#define BIT(n) ((uint8_t)(1u << (n)))

/* ====================================================================
 *  Вспомогательные функции
 * ==================================================================== */

/**
 * @brief Масштабировать нормализованный PWM (0–1023) к текущему TOP
 */
static uint16_t scale_to_top(uint16_t norm)
{
    uint16_t top = hal_pwm_get_top(PWM_TIMER_MOTORS);
    if (top == 1023) return norm;
    if (top == 0) return 0;
    return (uint16_t)(((uint32_t)norm * top) / 1023UL);
}

static void set_pwm(uint16_t pwm_normalized)
{
    if (pwm_normalized > 1023) pwm_normalized = 1023;

    /* Оба мотора получают одинаковый ШИМ; электронный дифференциал —
       отдельный этап (ТЗ §9.1). */
    uint16_t hw_pwm = scale_to_top(pwm_normalized);
    hal_pwm_set_both(PWM_TIMER_MOTORS, hw_pwm, hw_pwm);

    current_norm[MOTOR_LEFT]  = pwm_normalized;
    current_norm[MOTOR_RIGHT] = pwm_normalized;
}

static void safe_pin(uint8_t pin, uint8_t safe_high)
{
    /* Сначала уровень, потом направление: вывод становится выходом сразу
       в нужном уровне. */
    hal_gpio_write(pin, safe_high ? GPIO_HIGH : GPIO_LOW);
    hal_gpio_mode(pin, GPIO_OUTPUT);
}

/* ====================================================================
 *  Публичный API
 * ==================================================================== */

void svc_motor_safe_init(void)
{
    safe_pin(PIN_MOTOR_LEFT_PWM,  BOARD_PWM_SAFE_HIGH);
    safe_pin(PIN_MOTOR_RIGHT_PWM, BOARD_PWM_SAFE_HIGH);
    /* D6 — ШИМ руля. Таймер под него ещё не настроен (ТЗ §6.3), но вывод
       в Hi-Z через оптрон — полный ШИМ на обоих входах BTS7960 (ADR-0027).
       Полярность у руля своя: канал переделывается отдельно от колёс. */
    safe_pin(PIN_EPS_PWM, BOARD_EPS_PWM_SAFE_HIGH);

    drv_hc595_init();             /* 0x00: STOP, BRAKE снят, EN выключены */

    bench_on = 0;
    bench_bits = 0;
    current_norm[MOTOR_LEFT]  = 0;
    current_norm[MOTOR_RIGHT] = 0;
}

void svc_motor_init(void)
{
    /* Получить профиль текущего режима для частоты ШИМ */
    const drive_profile_t *profile = cfg_settings_get_profile(DRIVE_MODE_ECO);

    /* Вычислить TOP для целевой частоты */
    pwm_config_t cfg;
    cfg.mode = PWM_MODE_PHASE_CORRECT;
    cfg.prescaler = 1;  /* Без деления */
    cfg.top = hal_pwm_calc_top(profile->pwm_freq_hz, cfg.mode, cfg.prescaler);

    /* Если профиль указывает 9-бит разрешение, ограничить TOP */
    if (profile->pwm_resolution == 9 && cfg.top > 511) {
        cfg.top = 511;
    }

    hal_pwm_init(PWM_TIMER_MOTORS, &cfg);

    current_norm[MOTOR_LEFT]  = 0;
    current_norm[MOTOR_RIGHT] = 0;
    fwd_dir = cfg_settings_get()->motor_fwd_dir_high;
    rev_wanted = 0;
    rev_latched = 0;
}

void svc_motor_set_reverse(uint8_t reverse)
{
    rev_wanted = reverse ? 1 : 0;
}

uint8_t svc_motor_reverse(void)
{
    return rev_latched;
}

uint8_t svc_motor_drive_pattern(void)
{
    /* Шаблон выбран так, что при раскладке битов из блок-схемы (AUDIT H-6)
       он не разрешает ни один драйвер: биты 2 и 5 там — DIR, а STOP,
       BRAKE и EN остаются нулями. Поэтому DIR по умолчанию низкий. */
    uint8_t p = (uint8_t)(BIT(HC595_BIT_STOP_LEFT) | BIT(HC595_BIT_STOP_RIGHT));
    uint8_t dir = fwd_dir;
    if (rev_latched) dir ^= (uint8_t)(MOTOR_FWD_DIR_HIGH_LEFT | MOTOR_FWD_DIR_HIGH_RIGHT);
    if (dir & MOTOR_FWD_DIR_HIGH_LEFT)  p |= BIT(HC595_BIT_DIR_LEFT);
    if (dir & MOTOR_FWD_DIR_HIGH_RIGHT) p |= BIT(HC595_BIT_DIR_RIGHT);
    return p;
}

void svc_motor_apply(motor_out_t out, uint16_t pwm_normalized)
{
    if (out == MOTOR_OUT_DRIVE) {
        bench_on = 0;                       /* езда снимает режим стенда */
        drv_hc595_write(svc_motor_drive_pattern());   /* разрешение — первым */
        set_pwm(pwm_normalized);
    } else {
        set_pwm(0);                         /* ноль ШИМ — первым */
        fwd_dir = cfg_settings_get()->motor_fwd_dir_high;   /* только здесь */
        rev_latched = rev_wanted;           /* и направление — тоже (ADR-0040) */
        if (bench_on &&
            (uint32_t)(hal_system_millis() - bench_ms) >= SVC_MOTOR_BENCH_TIMEOUT_MS) {
            bench_on = 0;                   /* клиент пропал — стенд гаснет */
            bench_bits = 0;
        }
        drv_hc595_write(bench_on ? bench_bits : (uint8_t)0x00);
    }
}

void svc_motor_bench(uint8_t enable, uint8_t bits)
{
    bench_on = enable ? 1 : 0;
    bench_bits = enable ? bits : 0;
    bench_ms = hal_system_millis();
}

uint8_t svc_motor_bench_active(void)
{
    return bench_on;
}

uint8_t svc_motor_bench_bits(void)
{
    return bench_on ? bench_bits : (uint8_t)0;
}

uint16_t svc_motor_get_pwm(motor_id_t id)
{
    if (id >= MOTOR_COUNT) return 0;
    return current_norm[id];
}

uint16_t svc_motor_get_frequency(void)
{
    return hal_pwm_get_frequency(PWM_TIMER_MOTORS);
}
