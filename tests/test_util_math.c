/**
 * @file test_util_math.c
 * @brief Юнит-тест утилит util_math
 *
 * Компиляция: gcc -std=c11 -o test_util_math test_util_math.c ../util/util_math.c
 * Запуск:     ./test_util_math
 */
#include <stdio.h>
#include <stdlib.h>
#include "../firmware/util_math.h"

static int pass = 0, fail = 0;
#define ASSERT(cond, msg) do { if (cond) pass++; else { printf("  FAIL: %s\n", msg); fail++; } } while(0)
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)
#define ASSERT_RANGE(v, lo, hi, msg) do { if ((v)>=(lo)&&(v)<=(hi)) pass++; else { printf("  FAIL: %s (%d not in [%d..%d])\n", msg,(int)(v),(int)(lo),(int)(hi)); fail++; } } while(0)

/* ==== map / clamp ==== */
void test_map(void) {
    printf("--- test_map ---\n");
    ASSERT_EQ(511, util_map_u16(500, 0, 1000, 0, 1023), "midpoint map (integer: 500/1000*1023=511)");
    ASSERT_EQ(0,   util_map_u16(0, 10, 1000, 0, 1023), "below min clamps to out_min");
    ASSERT_EQ(1023,util_map_u16(1023, 10, 1000, 0, 1023), "above max clamps to out_max");
    ASSERT_EQ(0,   util_map_u16(500, 500, 500, 0, 1023), "zero range → out_min");
}

/* T-8: разность out_max − out_min считалась в int — на AVR 16-битном,
   на компьютере 32-битном. При убывающем выходе (out_min > out_max)
   результаты расходились. Эталон вручную: map(500, 0..1000 → 1023..0) =
   1023 − 500·1023/1000 = 1023 − 511 = 512. */
void test_map_descending(void) {
    printf("--- test_map_descending (T-8) ---\n");
    ASSERT_EQ(512,  util_map_u16(500, 0, 1000, 1023, 0), "убывающий выход: середина 512");
    ASSERT_EQ(1023, util_map_u16(0,   0, 1000, 1023, 0), "начало — out_min");
    ASSERT_EQ(0,    util_map_u16(1000, 0, 1000, 1023, 0), "конец — out_max");
    ASSERT_EQ(1022, util_map_u16(1,   0, 1000, 1023, 0), "1023 − 1·1023/1000 = 1022");
}

void test_clamp(void) {
    printf("--- test_clamp ---\n");
    ASSERT_EQ(50,  util_clamp_u16(50, 0, 100), "in range");
    ASSERT_EQ(0,   util_clamp_u16(0, 0, 100), "at min");
    ASSERT_EQ(100, util_clamp_u16(200, 0, 100), "above max");
    ASSERT_EQ(-50, util_clamp_i16(-50, -100, 100), "signed in range");
    ASSERT_EQ(-100,util_clamp_i16(-200, -100, 100), "signed below min");
}

/* ==== EMA filter ==== */
void test_ema(void) {
    printf("--- test_ema ---\n");
    int32_t f = util_ema_init(0);
    /* Подаём постоянный 1000 */
    for (int i = 0; i < 300; i++) f = util_ema_update(f, 1000, 40);
    ASSERT_RANGE(util_ema_extract(f), 998, 1002, "EMA converges to constant");

    /* Шаг от 0 к 500: после 1 итерации ~78 (alpha=40 → ~15.6%) */
    f = util_ema_init(0);
    f = util_ema_update(f, 500, 40);
    uint16_t v = util_ema_extract(f);
    ASSERT_RANGE(v, 70, 90, "EMA first step ~15% of input");
}

/* ==== Response curves ==== */
void test_curves(void) {
    printf("--- test_curves ---\n");
    /* Linear */
    ASSERT_EQ(512, util_curve_apply(512, CURVE_LINEAR), "linear passthrough");
    ASSERT_EQ(0,   util_curve_apply(0, CURVE_LINEAR), "linear zero");
    ASSERT_EQ(1023,util_curve_apply(1023, CURVE_LINEAR), "linear max");

    /* Quadratic: at half input, output ≈ 25% */
    uint16_t q = util_curve_apply(512, CURVE_QUADRATIC);
    ASSERT_RANGE(q, 245, 265, "quadratic half → ~25%");
    ASSERT_EQ(1023, util_curve_apply(1023, CURVE_QUADRATIC), "quadratic max=max");
    ASSERT_EQ(0,    util_curve_apply(0, CURVE_QUADRATIC), "quadratic zero=zero");

    /* S-curve: at midpoint, output ≈ 50% (inflection point) */
    uint16_t s = util_curve_apply(512, CURVE_S_CURVE);
    ASSERT_RANGE(s, 490, 530, "s-curve midpoint ≈ 50%");
    ASSERT_EQ(1023, util_curve_apply(1023, CURVE_S_CURVE), "s-curve max=max");
    ASSERT_EQ(0,    util_curve_apply(0, CURVE_S_CURVE), "s-curve zero=zero");

    /* S-curve quarter: should be < 50% (slow start) */
    uint16_t sq = util_curve_apply(256, CURVE_S_CURVE);
    ASSERT(sq < 256, "s-curve quarter < linear (slow start)");
}

/* ==== PID controller ==== */
/* T-8: скачок ошибки больше 32767. Эталон вручную: Kd = 0,10, ошибка
   −30000 → +30000, D = 10 · 60000 / 100 = 6000. На AVR прежняя формула
   считала разность в 16-битном int: 60000 переполнялось в −5536,
   и D выходил −553 — руль толкало в обратную сторону. Компьютер это
   переполнение не воспроизводит (int там 32-битный): тест фиксирует смысл
   формулы, а переносимость обеспечивают приведения до вычитания. */
void test_pid_derivative_wide_swing(void) {
    printf("--- test_pid_derivative_wide_swing (T-8) ---\n");
    pid_state_t pid;
    util_pid_init(&pid, 0, 0, 10, -32767, 32767);
    util_pid_reset(&pid);
    (void)util_pid_update(&pid, -30000);
    ASSERT_EQ(6000, util_pid_update(&pid, 30000), "D при скачке на 60000: 6000, не −553");
}

void test_pid(void) {
    printf("--- test_pid ---\n");
    pid_state_t pid;
    util_pid_init(&pid, 100, 0, 0, -1023, 1023);  /* Kp=1.00, no I/D */

    /* Pure P: output = kp * error / 100 = 100 * 500 / 100 = 500 */
    int16_t out = util_pid_update(&pid, 500);
    ASSERT_EQ(500, out, "pure P: error=500 → out=500");

    /* Clamping */
    out = util_pid_update(&pid, 2000);
    ASSERT_EQ(1023, out, "P clamped to max");

    /* Negative */
    util_pid_reset(&pid);
    out = util_pid_update(&pid, -300);
    ASSERT_EQ(-300, out, "P negative");

    /* PID with I */
    util_pid_init(&pid, 100, 50, 0, -1023, 1023);  /* Kp=1.0, Ki=0.5 */
    util_pid_reset(&pid);
    out = util_pid_update(&pid, 100);  /* P=100, I=50*100/100=50 → 150 */
    ASSERT_EQ(150, out, "P+I first step");

    out = util_pid_update(&pid, 100);  /* P=100, I=50*200/100=100 → 200 */
    ASSERT_EQ(200, out, "P+I second step (integral accumulates)");

    /* Reset clears integral */
    util_pid_reset(&pid);
    out = util_pid_update(&pid, 100);
    ASSERT_EQ(150, out, "P+I after reset = first step again");

    /* PID with D */
    util_pid_init(&pid, 0, 0, 100, -1023, 1023);  /* Only Kd=1.0 */
    util_pid_reset(&pid);
    out = util_pid_update(&pid, 100);  /* D = 100*(100-0)/100 = 100 */
    ASSERT_EQ(100, out, "pure D: first step");
    out = util_pid_update(&pid, 100);  /* D = 100*(100-100)/100 = 0 */
    ASSERT_EQ(0, out, "pure D: no change → 0");
    out = util_pid_update(&pid, 50);   /* D = 100*(50-100)/100 = -50 */
    ASSERT_EQ(-50, out, "pure D: decrease → negative");
}

/* ==== Ramp accumulator ==== */
void test_ramp_accum(void) {
    printf("--- test_ramp_accum ---\n");
    ramp_accum_t ra;
    util_ramp_accum_init(&ra);

    /* rate=300, freq=100 → 3 steps per tick */
    uint16_t s = util_ramp_accum_step(&ra, 300, 10);
    ASSERT_EQ(3, s, "rate 300 @ 100Hz = 3/tick");

    /* rate=150 → alternates 1 and 2 */
    util_ramp_accum_reset(&ra);
    uint32_t total = 0;
    for (int i = 0; i < 200; i++) {
        total += util_ramp_accum_step(&ra, 150, 10);
    }
    ASSERT_EQ(300, total, "rate 150 for 2s = exactly 300");

    /* rate=1 → 1 step every 100 ticks */
    util_ramp_accum_reset(&ra);
    total = 0;
    for (int i = 0; i < 100; i++) {
        total += util_ramp_accum_step(&ra, 1, 10);
    }
    ASSERT_EQ(1, total, "rate 1 for 1s = 1 step");
}

/* ADR-0035: нижняя граница pedal_ema_alpha = 23 выведена из обещания
   «скачок педали виден на 90 % не позже 250 мс». Закрытая формула
   n = ln 0,1 / ln(1 − α/256): α = 23 → 24,46 → 25 тактов; α = 22 → 25,5 →
   26 тактов. Проверяем её на настоящей целочисленной формуле фильтра:
   порог 90 % от 1023 — это 920,7, то есть 921. */
static int ema_ticks_to_90(uint8_t alpha) {
    int32_t fp = util_ema_init(0);
    for (int n = 1; n < 1000; n++) {
        fp = util_ema_update(fp, 1023, alpha);
        if (util_ema_extract(fp) >= 921) return n;
    }
    return -1;
}

void test_ema_promise(void) {
    printf("--- test_ema_promise (ADR-0035) ---\n");
    ASSERT_EQ(25, ema_ticks_to_90(23), "alpha 23: 90 % скачка за 25 тактов = 250 мс");
    ASSERT_EQ(26, ema_ticks_to_90(22), "alpha 22: 26 тактов — обещание нарушено");
    ASSERT_EQ(14, ema_ticks_to_90(40), "умолчание 40: 14 тактов = 140 мс");
}

/* T-1: шаг по фактическому времени. Темп 150/с: при 10 мс — 1,5 ед/шаг,
   при 11 мс — 1,65. 100 шагов по 10 мс и 100 по 11 мс = 2,1 с →
   150 · 2,1 = 315 единиц ровно, без дрейфа. */
void test_ramp_accum_by_time(void) {
    printf("--- test_ramp_accum_by_time (T-1) ---\n");
    ramp_accum_t ra;
    util_ramp_accum_init(&ra);
    uint32_t total = 0;
    for (int i = 0; i < 100; i++) total += util_ramp_accum_step(&ra, 150, 10);
    for (int i = 0; i < 100; i++) total += util_ramp_accum_step(&ra, 150, 11);
    ASSERT(total == 315u, "2,1 с по 150/с — ровно 315 при любом такте");
    /* Предел: 65535/с за 65535 мс — 4 294 836 единиц, обрезается до 65535 */
    util_ramp_accum_reset(&ra);
    ASSERT_EQ(65535, util_ramp_accum_step(&ra, 65535, 65535), "огромный шаг обрезан, не переполнен");
}

/* T-9: аккумулятор шестнадцатибитный, и остаток (до freq-1 = 99) плюс темп
   выше 65436 не помещается. Эталон посчитан вручную: темп 65535 при 100 Гц
   — это 655,35 единицы за такт. Такт 1: 0 + 65535 = 65535 → 655, остаток 35.
   Такт 2: 35 + 65535 = 65570 → 655, остаток 70 (с переполнением выходило
   65570 − 65536 = 34 → 0 шагов: рампа вставала). За 100 тактов ровно
   6553500 / 100 = 65535 единиц. */
void test_ramp_accum_max_rate(void) {
    printf("--- test_ramp_accum_max_rate (T-9) ---\n");
    ramp_accum_t ra;
    util_ramp_accum_init(&ra);

    uint32_t total = 0;
    uint16_t lo = 0xFFFF, hi = 0;
    for (int i = 0; i < 100; i++) {
        uint16_t s = util_ramp_accum_step(&ra, 65535, 10);
        if (s < lo) lo = s;
        if (s > hi) hi = s;
        total += s;
    }
    ASSERT_EQ(655, lo, "rate 65535: no tick drops below 655 (overflow gave 0)");
    ASSERT_EQ(656, hi, "rate 65535: no tick exceeds 656");
    ASSERT(total == 65535u, "rate 65535 for 1 s = exactly 65535 units");
}

int main(void) {
    printf("=========================================\n");
    printf("  util_math Unit Tests\n");
    printf("=========================================\n\n");
    test_map();
    test_map_descending();
    test_clamp();
    test_ema();
    test_curves();
    test_pid();
    test_pid_derivative_wide_swing();
    test_ramp_accum();
    test_ramp_accum_max_rate();
    test_ramp_accum_by_time();
    test_ema_promise();
    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
