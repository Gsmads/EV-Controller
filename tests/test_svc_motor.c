/**
 * @file test_svc_motor.c
 * @brief Выходы драйверов колёс: что видят ZS-X11H (ADR-0028)
 *
 * Проверяется не код, а обещания: при старте ШИМ-выводы в нулевом газе
 * и 595 в безопасном шаблоне; ШИМ не бывает больше нуля без разрешения
 * драйвера; разрешение снимается только после нуля ШИМ; а шаблон «ехать»
 * при перепутанной раскладке битов (блок-схема вместо листа, AUDIT H-6)
 * не разрешает ни один драйвер.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/svc_motor.h"
#include "../firmware/hal_pwm.h"
#include "../firmware/hal_gpio.h"
#include "../firmware/hal_nvm.h"
#include "../firmware/drv_hc595.h"
#include "../firmware/cfg_board.h"
#include "../firmware/cfg_settings.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ====================================================================
 *  Журнал событий на выходах: ШИМ и 595 в одном порядке
 * ==================================================================== */

typedef struct { char what; uint16_t value; } ev_t;   /* 'P' — ШИМ, 'R' — 595 */
static ev_t ev[64];
static int  ev_n;
static void log_ev(char w, uint16_t v) { if (ev_n < 64) { ev[ev_n].what = w; ev[ev_n].value = v; ev_n++; } }

static uint16_t pwm_a, pwm_b;
static uint8_t  hc595, hc595_inits;
static uint8_t  pin_mode[32], pin_level[32];

/* hal_pwm */
void hal_pwm_init(pwm_timer_id_t t, const pwm_config_t *c) { (void)t; (void)c; pwm_a = pwm_b = 0; }
void hal_pwm_set(pwm_timer_id_t t, pwm_channel_t ch, uint16_t v) { (void)t; (void)ch; (void)v; }
uint16_t hal_pwm_get(pwm_timer_id_t t, pwm_channel_t ch) { (void)t; return ch ? pwm_b : pwm_a; }
void hal_pwm_set_both(pwm_timer_id_t t, uint16_t a, uint16_t b) { (void)t; pwm_a = a; pwm_b = b; log_ev('P', a); }
void hal_pwm_reconfigure(pwm_timer_id_t t, const pwm_config_t *c) { (void)t; (void)c; }
uint16_t hal_pwm_calc_top(uint32_t f, pwm_mode_t m, uint8_t p) { (void)f; (void)m; (void)p; return 1024; }
uint16_t hal_pwm_get_frequency(pwm_timer_id_t t) { (void)t; return 7812; }
uint16_t hal_pwm_get_top(pwm_timer_id_t t) { (void)t; return 1024; }

/* hal_gpio */
void hal_gpio_mode(uint8_t pin, gpio_mode_t m) { pin_mode[pin] = (uint8_t)m; }
void hal_gpio_write(uint8_t pin, gpio_state_t s) { pin_level[pin] = (uint8_t)s; }
gpio_state_t hal_gpio_read(uint8_t pin) { return pin_level[pin] ? GPIO_HIGH : GPIO_LOW; }

/* drv_hc595 — модель: только последнее записанное */
void drv_hc595_init(void) { hc595 = 0; hc595_inits++; log_ev('R', 0); }
void drv_hc595_write(uint8_t q) { hc595 = q; log_ev('R', q); }
uint8_t drv_hc595_get(void) { return hc595; }

/* hal_nvm — пустая EEPROM, настройки по умолчанию */
static uint8_t nvm[1024];
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(b, nvm + a, l); }
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(nvm + a, b, l); }
uint8_t hal_nvm_read_byte(uint16_t a) { return a < sizeof(nvm) ? nvm[a] : 0xFF; }
void hal_nvm_write_byte(uint16_t a, uint8_t d) { if (a < sizeof(nvm)) nvm[a] = d; }

uint8_t hal_nvm_ready(void) { return 1; }
static uint32_t now_ms = 1000;
uint32_t hal_system_millis(void) { return now_ms; }

static void reset_all(void) {
    memset(nvm, 0xFF, sizeof(nvm));
    memset(pin_mode, 0, sizeof(pin_mode));
    memset(pin_level, 0xAA, sizeof(pin_level));
    ev_n = 0; hc595 = 0xFF; hc595_inits = 0; pwm_a = pwm_b = 0;
    cfg_settings_init();
    svc_motor_init();       /* полярность DIR — из только что прочитанных настроек */
    ev_n = 0;
}

#define BIT(n) (1u << (n))
static const uint8_t STOP_BOTH = BIT(HC595_BIT_STOP_LEFT) | BIT(HC595_BIT_STOP_RIGHT);

/* ====================================================================
 *  Тесты
 * ==================================================================== */

void test_safe_init(void) {
    printf("--- test_safe_init ---\n");
    reset_all();
    svc_motor_safe_init();
    ASSERT_EQ(GPIO_OUTPUT, pin_mode[PIN_MOTOR_LEFT_PWM],  "D9 — выход");
    ASSERT_EQ(GPIO_OUTPUT, pin_mode[PIN_MOTOR_RIGHT_PWM], "D10 — выход");
    ASSERT_EQ(GPIO_OUTPUT, pin_mode[PIN_EPS_PWM],         "D6 — выход, а не Hi-Z");
    ASSERT_EQ(BOARD_PWM_SAFE_HIGH, pin_level[PIN_MOTOR_LEFT_PWM],  "D9 в уровне нулевого газа");
    ASSERT_EQ(BOARD_PWM_SAFE_HIGH, pin_level[PIN_MOTOR_RIGHT_PWM], "D10 в уровне нулевого газа");
    /* Руль может быть переделан отдельно от колёс (вариант Б правки H-1),
       поэтому у D6 свой флаг полярности. */
    ASSERT_EQ(BOARD_EPS_PWM_SAFE_HIGH, pin_level[PIN_EPS_PWM],     "D6 в уровне нулевого ШИМ руля");
    ASSERT_EQ(1, hc595_inits, "595 инициализирован");
    ASSERT_EQ(0x00, hc595, "в 595 безопасный шаблон");
}

void test_drive_pattern_default(void) {
    printf("--- test_drive_pattern_default ---\n");
    reset_all();
    ASSERT_EQ(STOP_BOTH, svc_motor_drive_pattern(),
              "«ехать»: оба STOP сняты, DIR низкий, BRAKE и EN выключены");
}

void test_drive_pattern_polarity(void) {
    printf("--- test_drive_pattern_polarity ---\n");
    reset_all();
    svc_motor_safe_init();
    svc_motor_init();
    cfg_settings_get_mutable()->motor_fwd_dir_high = MOTOR_FWD_DIR_HIGH_LEFT | MOTOR_FWD_DIR_HIGH_RIGHT;
    svc_motor_apply(MOTOR_OUT_SAFE, 0);         /* полярность берётся на стоянке */
    ASSERT_EQ(STOP_BOTH | BIT(HC595_BIT_DIR_LEFT) | BIT(HC595_BIT_DIR_RIGHT),
              svc_motor_drive_pattern(), "«вперёд» = DIR высокий на обоих колёсах");
    cfg_settings_get_mutable()->motor_fwd_dir_high = MOTOR_FWD_DIR_HIGH_RIGHT;
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    ASSERT_EQ(STOP_BOTH | BIT(HC595_BIT_DIR_RIGHT), svc_motor_drive_pattern(),
              "полярность задаётся для каждого колеса отдельно");
}

void test_polarity_latched_only_while_safe(void) {
    printf("--- test_polarity_latched_only_while_safe ---\n");
    /* Полярность DIR из настроек берётся только на безопасных выходах.
       Раньше запись 0x0702 на ходу на следующем же такте переворачивала
       колесо под газом, а ZS-X11H реверсирует без задержки (паспорт,
       «TAKE CARE»; ревью PR #38). */
    reset_all();
    svc_motor_safe_init();
    svc_motor_init();
    svc_motor_apply(MOTOR_OUT_DRIVE, 357);
    ASSERT_EQ(STOP_BOTH, hc595, "едем вперёд, DIR низкий");
    cfg_settings_get_mutable()->motor_fwd_dir_high = MOTOR_FWD_DIR_HIGH_LEFT | MOTOR_FWD_DIR_HIGH_RIGHT;
    svc_motor_apply(MOTOR_OUT_DRIVE, 353);
    ASSERT_EQ(STOP_BOTH, hc595, "на ходу полярность не меняется");
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    ASSERT_EQ(0x00, hc595, "встали — STOP");
    svc_motor_apply(MOTOR_OUT_DRIVE, 10);
    ASSERT_EQ(STOP_BOTH | BIT(HC595_BIT_DIR_LEFT) | BIT(HC595_BIT_DIR_RIGHT), hc595,
              "новая полярность — со следующего старта");
}

void test_reverse_latched_only_while_safe(void) {
    printf("--- test_reverse_latched_only_while_safe ---\n");
    /* Назад — тот же уровень DIR, что «вперёд», только наоборот на обоих
       колёсах. Как и полярность, защёлкивается только на безопасных
       выходах: ZS-X11H реверсирует без задержки (ADR-0040, ТЗ §6.1). */
    reset_all();
    svc_motor_safe_init();
    svc_motor_init();
    svc_motor_apply(MOTOR_OUT_DRIVE, 357);
    svc_motor_set_reverse(1);
    svc_motor_apply(MOTOR_OUT_DRIVE, 353);
    ASSERT_EQ(STOP_BOTH, hc595, "на ходу «назад» не защёлкивается");
    ASSERT_EQ(0, svc_motor_reverse(), "направление прежнее");
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    ASSERT_EQ(1, svc_motor_reverse(), "встали — «назад» защёлкнуто");
    svc_motor_apply(MOTOR_OUT_DRIVE, 10);
    ASSERT_EQ(STOP_BOTH | BIT(HC595_BIT_DIR_LEFT) | BIT(HC595_BIT_DIR_RIGHT), hc595,
              "назад: DIR обоих колёс наоборот");
    /* С полярностью «левое — высокий» назад: левое низкий, правое высокий */
    cfg_settings_get_mutable()->motor_fwd_dir_high = MOTOR_FWD_DIR_HIGH_LEFT;
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    svc_motor_apply(MOTOR_OUT_DRIVE, 10);
    ASSERT_EQ(STOP_BOTH | BIT(HC595_BIT_DIR_RIGHT), hc595, "полярность и «назад» складываются");
    svc_motor_set_reverse(0);
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    svc_motor_apply(MOTOR_OUT_DRIVE, 10);
    ASSERT_EQ(STOP_BOTH | BIT(HC595_BIT_DIR_LEFT), hc595, "снова вперёд");
    cfg_settings_get_mutable()->motor_fwd_dir_high = 0;
}

void test_drive_pattern_safe_under_block_diagram_mapping(void) {
    printf("--- test_drive_pattern_safe_under_block_diagram_mapping ---\n");
#if BOARD_595_LAYOUT_CONFIRMED
    /* Раскладка подтверждена (по листу), блок-схема ошибочна: проверять
       шаблон по её раскладке незачем. Проверка остаётся на случай, если
       флаг снова станет 0. */
    printf("  раскладка 595 подтверждена — проверка по блок-схеме не нужна\n");
    return;
#endif
    /* Блок-схема раскладывает биты иначе, чем лист (AUDIT H-6):
       Q0 R_EN, Q1 L_EN, Q2..Q4 ~DIR/BRAKE/~STOP верхнего, Q5..Q7 — нижнего.
       Если права блок-схема, шаблон «ехать» не должен разрешить ни один
       драйвер и не включить ни один тормоз или EN — при любой полярности,
       которую примет реестр. Значения 1 и 3 сняли бы ~STOP верхнего (Q4),
       2 и 3 включили бы L_EN руля (Q1): одно колесо поехало бы, машина
       развернулась на месте (ревью PR #38). Пока раскладка не подтверждена
       прозвонкой A-2, реестр принимает только 0. */
    for (uint8_t v = 0; v <= 3; v++) {
        reset_all();
        uint8_t accepted = (cfg_settings_set_field(
            (uint16_t)offsetof(settings_t, motor_fwd_dir_high), &v, 1) == 0);
        svc_motor_apply(MOTOR_OUT_SAFE, 0);         /* полярность берётся на стоянке */
        uint8_t p = svc_motor_drive_pattern();
        char msg[96];
        snprintf(msg, sizeof msg, "0x0702=%u: ~STOP верхнего (Q4) активен", v);
        ASSERT_EQ(0, (p >> 4) & 1, msg);
        snprintf(msg, sizeof msg, "0x0702=%u: ~STOP нижнего (Q7) активен", v);
        ASSERT_EQ(0, (p >> 7) & 1, msg);
        snprintf(msg, sizeof msg, "0x0702=%u: BRAKE (Q3, Q6) выключены", v);
        ASSERT_EQ(0, p & 0x48, msg);
        snprintf(msg, sizeof msg, "0x0702=%u: R_EN и L_EN (Q0, Q1) выключены", v);
        ASSERT_EQ(0, p & 0x03, msg);
#if !BOARD_595_LAYOUT_CONFIRMED
        snprintf(msg, sizeof msg, "0x0702=%u: до прозвонки A-2 реестр принимает только 0", v);
        ASSERT_EQ(v == 0, accepted, msg);
#else
        (void)accepted;
#endif
    }
}

void test_drive_pattern_by_sheet_layout_for_every_polarity(void) {
    printf("--- test_drive_pattern_by_sheet_layout_for_every_polarity ---\n");
    /* Раскладка битов 595 подтверждена владельцем 06.12.2026: она совпадает
       с листом Isol_IN_OUT и его описанием (BOARD_595_LAYOUT_CONFIRMED).
       Значит, полярность DIR можно выставлять любой из четырёх, и шаблон
       «ехать» обязан для каждой: снять оба ~STOP, выставить DIR колёс по
       полярности и не трогать BRAKE и EN руля. */
    for (uint8_t v = 0; v <= 3; v++) {
        reset_all();
        uint8_t accepted = (cfg_settings_set_field(
            (uint16_t)offsetof(settings_t, motor_fwd_dir_high), &v, 1) == 0);
        svc_motor_apply(MOTOR_OUT_SAFE, 0);         /* полярность берётся на стоянке */
        uint8_t p = svc_motor_drive_pattern();
        uint8_t expect = (uint8_t)(STOP_BOTH
            | ((v & MOTOR_FWD_DIR_HIGH_LEFT)  ? BIT(HC595_BIT_DIR_LEFT)  : 0)
            | ((v & MOTOR_FWD_DIR_HIGH_RIGHT) ? BIT(HC595_BIT_DIR_RIGHT) : 0));
        char msg[96];
        snprintf(msg, sizeof msg, "0x0702=%u принимается реестром", v);
        ASSERT_EQ(1, accepted, msg);
        snprintf(msg, sizeof msg, "0x0702=%u: оба ~STOP сняты, DIR по полярности", v);
        ASSERT_EQ(expect, p, msg);
        snprintf(msg, sizeof msg, "0x0702=%u: BRAKE и EN руля выключены", v);
        ASSERT_EQ(0, p & (BIT(HC595_BIT_BRAKE_LEFT) | BIT(HC595_BIT_BRAKE_RIGHT)
                          | BIT(HC595_BIT_EPS_LEFT) | BIT(HC595_BIT_EPS_RIGHT)), msg);
    }
}

void test_apply_drive_orders_595_before_pwm(void) {
    printf("--- test_apply_drive_orders_595_before_pwm ---\n");
    reset_all();
    svc_motor_safe_init();
    ev_n = 0;
    svc_motor_apply(MOTOR_OUT_DRIVE, 300);
    ASSERT_EQ(STOP_BOTH, hc595, "драйверы разрешены");
    ASSERT_EQ(300, pwm_a, "ШИМ выставлен");
    int r = -1, p = -1;
    for (int i = 0; i < ev_n; i++) {
        if (ev[i].what == 'R' && r < 0) r = i;
        if (ev[i].what == 'P' && ev[i].value > 0 && p < 0) p = i;
    }
    ASSERT_EQ(1, r >= 0 && p >= 0 && r < p, "сначала разрешение драйвера, потом ШИМ");
}

void test_apply_safe_forces_zero_pwm_first(void) {
    printf("--- test_apply_safe_forces_zero_pwm_first ---\n");
    reset_all();
    svc_motor_safe_init();
    svc_motor_apply(MOTOR_OUT_DRIVE, 300);
    ev_n = 0;
    svc_motor_apply(MOTOR_OUT_SAFE, 300);   /* вызывающий ошибся и передал ШИМ */
    ASSERT_EQ(0, pwm_a, "в безопасном состоянии ШИМ ноль, что бы ни передали");
    ASSERT_EQ(0x00, hc595, "оба драйвера в STOP");
    int r = -1, p = -1;
    for (int i = 0; i < ev_n; i++) {
        if (ev[i].what == 'P' && ev[i].value == 0 && p < 0) p = i;
        if (ev[i].what == 'R' && ev[i].value == 0 && r < 0) r = i;
    }
    ASSERT_EQ(1, p >= 0 && r >= 0 && p < r, "сначала ноль ШИМ, потом STOP");
}

void test_595_refreshed_every_call(void) {
    printf("--- test_595_refreshed_every_call ---\n");
    /* Помеха на линии защёлки рядом с моторами могла бы выставить мусор,
       и он держался бы до следующего изменения. Регистр переписывается
       каждый такт. */
    reset_all();
    svc_motor_safe_init();
    svc_motor_apply(MOTOR_OUT_DRIVE, 100);
    hc595 = 0xFF;                               /* «помеха» */
    svc_motor_apply(MOTOR_OUT_DRIVE, 100);
    ASSERT_EQ(STOP_BOTH, hc595, "следующий такт восстановил шаблон");
}

void test_bench_only_in_safe(void) {
    printf("--- test_bench_only_in_safe ---\n");
    reset_all();
    svc_motor_safe_init();
    svc_motor_bench(1, BIT(HC595_BIT_STOP_RIGHT));
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    ASSERT_EQ(BIT(HC595_BIT_STOP_RIGHT), hc595, "в безопасном состоянии стенд выставляет свои биты");
    ASSERT_EQ(0, pwm_a, "ШИМ при этом ноль");
    svc_motor_apply(MOTOR_OUT_DRIVE, 50);
    ASSERT_EQ(STOP_BOTH, hc595, "при езде шаблон «ехать», а не стендовый");
    ASSERT_EQ(0, svc_motor_bench_active(), "езда снимает режим стенда");
    svc_motor_apply(MOTOR_OUT_SAFE, 0);
    ASSERT_EQ(0x00, hc595, "после езды стенд не возвращается сам");
}

void test_bench_expires_without_repeat(void) {
    printf("--- test_bench_expires_without_repeat ---\n");
    /* 595 держит выходы через сброс MCU, а на нынешней плате сброс —
       это полный газ на входе P (AUDIT H-1). Снятый на стенде ~STOP без
       срока жизни переживал уход оператора, закрытие моста и следующий
       DTR-сброс (ревью PR #38). Теперь стенд — удерживаемая команда:
       без повтора он гаснет через SVC_MOTOR_BENCH_TIMEOUT_MS. */
    reset_all();
    svc_motor_safe_init();
    uint8_t bits = (uint8_t)(BIT(HC595_BIT_STOP_LEFT) | BIT(HC595_BIT_STOP_RIGHT));
    svc_motor_bench(1, bits);
    for (int t = 0; t < 3000; t += 10) {
        if (t % 100 == 0) svc_motor_bench(1, bits);     /* клиент повторяет */
        now_ms += 10;
        svc_motor_apply(MOTOR_OUT_SAFE, 0);
    }
    ASSERT_EQ(bits, hc595, "пока повторяют — биты стенда держатся");
    ASSERT_EQ(bits, svc_motor_bench_bits(), "и читаются для сравнения");
    int t_off = -1;
    for (int t = 0; t < 1000; t += 10) {                /* повторы кончились */
        now_ms += 10;
        svc_motor_apply(MOTOR_OUT_SAFE, 0);
        if (t_off < 0 && hc595 == 0x00) t_off = t + 10;
    }
    ASSERT_EQ(0x00, hc595, "без повтора — безопасный шаблон");
    ASSERT_EQ(0, svc_motor_bench_active(), "режим стенда снят");
    ASSERT_EQ(1, t_off > 0 && t_off <= (int)SVC_MOTOR_BENCH_TIMEOUT_MS + 10,
              "и не позже срока жизни после последнего повтора");
}

int main(void) {
    printf("=========================================\n");
    printf("  svc_motor Unit Tests\n");
    printf("=========================================\n\n");

    test_safe_init();
    test_drive_pattern_default();
    test_drive_pattern_polarity();
    test_polarity_latched_only_while_safe();
    test_reverse_latched_only_while_safe();
    test_drive_pattern_safe_under_block_diagram_mapping();
    test_drive_pattern_by_sheet_layout_for_every_polarity();
    test_apply_drive_orders_595_before_pwm();
    test_apply_safe_forces_zero_pwm_first();
    test_595_refreshed_every_call();
    test_bench_only_in_safe();
    test_bench_expires_without_repeat();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
