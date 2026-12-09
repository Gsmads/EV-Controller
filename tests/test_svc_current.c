/**
 * @file test_svc_current.c
 * @brief Юнит-тест измерения тока моторов (ADR-0043)
 *
 * Эталонные точки посчитаны вручную от физики канала:
 *   отсчёт АЦП = Vin · 1024 / 5000 мВ (опора AVCC, даташит §24.7);
 *   ACS712-20A: 100 мВ/А, ноль 2,5 В — 512 отсчётов;
 *   один отсчёт = 5000 / 1024 = 4,8828 мВ = 48,828 мА;
 *   ток = (отсчёт − ноль) · 48,828125 мА, к ближайшему целому.
 *   532 → 20 · 48,828 = 976,56  → 977 мА
 *   492 → −976,56               → −977 мА
 *   513 → 48,83                 → 49 мА
 *   613 → 101 · 48,828 = 4931,6 → 4932 мА
 *   614 → 2998 мВ, край LM224 (3000 мВ, AUDIT H-2) → «не меньше 4980 мА»
 *   104 → −408 · 48,828 = −19921,9 → −19922 мА
 *   103 → 503 мВ, край датчика (500 мВ, −20 А) → «не меньше −19971 мА»
 * Окно нуля 2500 ± 300 мВ: 450,6…573,4 отсчёта, то есть 451…573.
 *
 * Это умолчания. Опора, чувствительность, ноль, окно и края канала —
 * настройки (ADR-0045): их точки — в test_settings_drive_conversion.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/svc_current.h"
#include "../firmware/hal_adc.h"
#include "../firmware/cfg_board.h"
#include "../firmware/cfg_settings.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ==== Мок АЦП ==== */

static uint16_t adc[ANALOG_SIGNAL_COUNT];
static int reads[ANALOG_SIGNAL_COUNT];
uint16_t hal_adc_read_signal(analog_signal_t s) {
    if (s >= ANALOG_SIGNAL_COUNT) return 0;
    reads[s]++;
    return adc[s];
}

/* ==== Мок EEPROM: настройки канала живут в cfg_settings ==== */

static uint8_t nvm[1024];
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(b, nvm + a, l); }
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(nvm + a, b, l); }
uint8_t hal_nvm_read_byte(uint16_t a) { return a < sizeof(nvm) ? nvm[a] : 0xFF; }
void hal_nvm_write_byte(uint16_t a, uint8_t d) { if (a < sizeof(nvm)) nvm[a] = d; }
uint8_t hal_nvm_ready(void) { return 1; }

/** Записать настройку канала так же, как её запишет веб */
static int set16(uint16_t offset, uint16_t v) {
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    return cfg_settings_set_field(offset, b, 2);
}
#define SET(field, v) ASSERT_EQ(0, set16((uint16_t)offsetof(settings_t, field), (v)), "настройка " #field " записана")

static void set_both(uint16_t v) {
    adc[ANALOG_CURRENT_LEFT] = v;
    adc[ANALOG_CURRENT_RIGHT] = v;
}

static void ticks(int n, uint8_t quiet) {
    for (int i = 0; i < n; i++) svc_current_update(quiet);
}

/** Тишина на нуле 512 ровно столько, чтобы ноль был замерен */
static void zero_at(uint16_t v) {
    set_both(v);
    ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH), 1);
}

/** Один замер в движении и показание за период из него */
static current_reading_t one(current_motor_t m, uint16_t v) {
    (void)svc_current_take(m);                 /* начать новый период */
    adc[m == CURRENT_MOTOR_LEFT ? ANALOG_CURRENT_LEFT : ANALOG_CURRENT_RIGHT] = v;
    svc_current_update(0);
    return svc_current_take(m);
}

static void reset(void) {
    memset(adc, 0, sizeof(adc));
    memset(reads, 0, sizeof(reads));
    memset(nvm, 0xFF, sizeof(nvm));
    cfg_settings_init();                   /* чистая EEPROM — умолчания */
    svc_current_init();
}

/* ==== Тесты ==== */

/* До первого нуля — «нет данных», а не ноль ампер: машина ещё не стояла
   спокойно, и отсчёт не с чем сравнить (CLAUDE.md §7). */
void test_no_data_before_zero(void) {
    printf("--- test_no_data_before_zero ---\n");
    reset();
    set_both(532);
    ticks(50, 0);
    current_reading_t r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_NO_DATA, r.state, "едем с включения — нуля нет");
    ASSERT_EQ(0, r.ma, "при «нет данных» число ноль, а не догадка");
}

/* Ноль замеряется после паузы и полной партии, не раньше */
void test_zero_after_settle_and_batch(void) {
    printf("--- test_zero_after_settle_and_batch ---\n");
    reset();
    set_both(512);
    ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH) - 1, 1);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "партия не добрана — нуля ещё нет");
    ticks(1, 1);
    current_reading_t r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "партия добрана — ноль есть");
    ASSERT_EQ(0, r.ma, "на нуле — 0 мА");
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_RIGHT).state, "и справа");
}

/* Пауза прервалась — партия начинается заново, с паузы */
void test_interrupted_quiet_restarts(void) {
    printf("--- test_interrupted_quiet_restarts ---\n");
    reset();
    set_both(512);
    ticks((int)SVC_CURRENT_SETTLE_TICKS + 10, 1);   /* пауза и полпартии */
    ticks(1, 0);                                    /* тронулись */
    ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH) - 1, 1);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "половина прежней партии не засчитана");
    ticks(1, 1);
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "новая партия целиком — ноль есть");
}

/* Эталонные точки при нуле 512 */
void test_reference_points(void) {
    printf("--- test_reference_points ---\n");
    reset();
    zero_at(512);
    current_reading_t r;
    r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "532 — линейный участок");
    ASSERT_EQ(977, r.ma, "532 → 977 мА");
    r = one(CURRENT_MOTOR_LEFT, 492);
    ASSERT_EQ(-977, r.ma, "492 → −977 мА: рекуперация со знаком");
    r = one(CURRENT_MOTOR_LEFT, 513);
    ASSERT_EQ(49, r.ma, "513 → 49 мА");
    r = one(CURRENT_MOTOR_LEFT, 511);
    ASSERT_EQ(-49, r.ma, "511 → −49 мА: округление симметрично");
    r = one(CURRENT_MOTOR_RIGHT, 613);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "613 — ещё линейный участок");
    ASSERT_EQ(4932, r.ma, "613 → 4932 мА");
    r = one(CURRENT_MOTOR_RIGHT, 614);
    ASSERT_EQ(CURRENT_AT_LEAST, r.state, "614 — край LM224: не значение, а нижняя оценка");
    ASSERT_EQ(4980, r.ma, "614 → не меньше 4980 мА");
    r = one(CURRENT_MOTOR_RIGHT, 104);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "104 — ещё линейный участок");
    ASSERT_EQ(-19922, r.ma, "104 → −19922 мА");
    r = one(CURRENT_MOTOR_RIGHT, 103);
    ASSERT_EQ(CURRENT_AT_LEAST, r.state, "103 — край датчика, −20 А");
    ASSERT_EQ(-19971, r.ma, "103 → не меньше −19971 мА по модулю");
}

/* Показание — среднее за период; край в периоде делает оценкой всё среднее */
void test_average_over_period(void) {
    printf("--- test_average_over_period ---\n");
    reset();
    zero_at(512);
    (void)svc_current_take(CURRENT_MOTOR_LEFT);
    static const uint16_t v[3] = { 532, 552, 572 };   /* 977, 1953, 2930 */
    for (int i = 0; i < 3; i++) { adc[ANALOG_CURRENT_LEFT] = v[i]; svc_current_update(0); }
    current_reading_t r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "все три на линейном участке");
    ASSERT_EQ(1953, r.ma, "(977 + 1953 + 2930) / 3 = 1953,3 → 1953");

    static const uint16_t w[3] = { 600, 614, 600 };   /* 4297, 4980, 4297 */
    for (int i = 0; i < 3; i++) { adc[ANALOG_CURRENT_LEFT] = w[i]; svc_current_update(0); }
    r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_AT_LEAST, r.state, "один замер у края — оценка за весь период");
    ASSERT_EQ(4525, r.ma, "(4297 + 4980 + 4297) / 3 = 4524,7 → 4525");

    adc[ANALOG_CURRENT_LEFT] = 600; svc_current_update(0);
    r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "новый период без края — снова значение");
    ASSERT_EQ(4297, r.ma, "600 → 4297 мА");
}

/* Ноль — среднее партии без крайних: дробная часть не теряется,
   одиночный бросок не сдвигает ноль */
void test_zero_is_trimmed_mean(void) {
    printf("--- test_zero_is_trimmed_mean ---\n");
    reset();
    /* 9 по 512 и 9 по 513: ноль 512,5 */
    ticks((int)SVC_CURRENT_SETTLE_TICKS, 1);
    for (unsigned i = 0; i < SVC_CURRENT_ZERO_BATCH; i++) {
        set_both((uint16_t)(i & 1 ? 513 : 512));
        svc_current_update(1);
    }
    current_reading_t r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(952, r.ma, "ноль 512,5: 532 → 19,5 · 48,828 = 952,1 → 952 мА");
    r = one(CURRENT_MOTOR_LEFT, 512);
    ASSERT_EQ(-24, r.ma, "512 при нуле 512,5 → −24 мА");

    /* Партия с броском: 17 по 512 и один 700 — реле включилось */
    reset();
    ticks((int)SVC_CURRENT_SETTLE_TICKS, 1);
    for (unsigned i = 0; i < SVC_CURRENT_ZERO_BATCH; i++) {
        set_both((uint16_t)(i == 5 ? 700 : 512));
        svc_current_update(1);
    }
    r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "бросок не испортил ноль");
    ASSERT_EQ(977, r.ma, "ноль остался 512: 532 → 977 мА");
}

/* Ноль вне окна — датчика нет или он неисправен */
void test_zero_window(void) {
    printf("--- test_zero_window ---\n");
    reset();
    zero_at(0);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "0 на стоянке — датчика нет или канал не привязан");
    reset();
    zero_at(716);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "716 на стоянке — висящий вход, ОУ в насыщении");
    reset();
    zero_at(450);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "450 — за нижней границей окна");
    reset();
    zero_at(451);
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "451 — нижняя граница окна");
    reset();
    zero_at(573);
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "573 — верхняя граница окна");
    reset();
    zero_at(574);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "574 — за верхней границей окна");
}

/* Ноль перемеряется на каждой стоянке: дрейф учитывается, а отказ
   датчика гасит показание вместе с накопленным от прежнего нуля */
void test_zero_follows_and_fails(void) {
    printf("--- test_zero_follows_and_fails ---\n");
    reset();
    zero_at(512);
    zero_at(520);
    current_reading_t r = one(CURRENT_MOTOR_LEFT, 540);
    ASSERT_EQ(977, r.ma, "ноль сполз к 520: 540 → 977 мА");

    (void)svc_current_take(CURRENT_MOTOR_LEFT);
    adc[ANALOG_CURRENT_LEFT] = 600; svc_current_update(0);   /* замер от прежнего нуля */
    zero_at(0);                                              /* разъём выпал */
    r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_NO_DATA, r.state, "ноль вне окна — нет данных за весь период");
    ASSERT_EQ(0, r.ma, "и накопленное от прежнего нуля не показывается");
    adc[ANALOG_CURRENT_LEFT] = 600; svc_current_update(0);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state,
              "и в движении, пока ноль не замерен снова");
}

/* Два снятия подряд без замера: повторяется прошлое показание */
void test_take_without_samples(void) {
    printf("--- test_take_without_samples ---\n");
    reset();
    zero_at(512);
    current_reading_t r = one(CURRENT_MOTOR_LEFT, 614);
    r = svc_current_take(CURRENT_MOTOR_LEFT);
    ASSERT_EQ(CURRENT_AT_LEAST, r.state, "запрос телеметрии сразу за кадром — то же состояние");
    ASSERT_EQ(4980, r.ma, "и то же число");
}

/* Моторы независимы: отказ одного датчика не гасит другой */
void test_motors_independent(void) {
    printf("--- test_motors_independent ---\n");
    reset();
    adc[ANALOG_CURRENT_LEFT] = 512;
    adc[ANALOG_CURRENT_RIGHT] = 0;
    ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH), 1);
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_LEFT).state, "левый на месте");
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_RIGHT).state, "правого нет");
    current_reading_t r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(977, r.ma, "левый меряет");
}

/* Такт управления платит ровно два преобразования АЦП, ~208 мкс */
void test_two_conversions_per_tick(void) {
    printf("--- test_two_conversions_per_tick ---\n");
    reset();
    set_both(512);
    ticks(100, 1);
    ticks(100, 0);
    ASSERT_EQ(200, reads[ANALOG_CURRENT_LEFT], "левый — раз за такт");
    ASSERT_EQ(200, reads[ANALOG_CURRENT_RIGHT], "правый — раз за такт");
    ASSERT_EQ(0, reads[ANALOG_PEDAL_GAS] + reads[ANALOG_PEDAL_BRAKE] + reads[ANALOG_STEERING_POS],
              "чужие сигналы не читаются");
}

/* Параметры канала — настройки (ADR-0045): меняются из веба без
   перепрошивки и действуют сразу. Эталоны посчитаны вручную. */
void test_settings_drive_conversion(void) {
    printf("--- test_settings_drive_conversion ---\n");
    current_reading_t r;

    /* Питание от USB: опора 4,6 В. 532 при нуле 512: 20 · 4600 / 1024 =
       89,84 мВ → 898,4 мА */
    reset(); SET(adc_ref_mv, 4600); zero_at(512);
    r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(898, r.ma, "опора 4,6 В: 532 → 898 мА");

    /* ACS712-30A, 66 мВ/А: 97,66 мВ / 66 = 1,4796 А */
    reset(); SET(current_mv_per_a_x10, 660); zero_at(512);
    r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(1480, r.ma, "66 мВ/А: 532 → 1480 мА");

    /* ОУ заменён на rail-to-rail: край 4,5 В — 921,6 отсчёта, то есть
       921 и выше уже за краем, а 614 — обычное значение */
    reset(); SET(current_max_mv, 4500); zero_at(512);
    r = one(CURRENT_MOTOR_LEFT, 614);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "край 4,5 В: 614 — значение");
    ASSERT_EQ(4980, r.ma, "614 → 4980 мА");
    r = one(CURRENT_MOTOR_LEFT, 920);
    ASSERT_EQ(CURRENT_MEASURED, r.state, "920 — ещё значение");
    ASSERT_EQ(19922, r.ma, "920 → 19922 мА");
    r = one(CURRENT_MOTOR_LEFT, 921);
    ASSERT_EQ(CURRENT_AT_LEAST, r.state, "921 — за краем 4,5 В");

    /* Рельсы АЦП — край при любых настройках: края канала разведены на
       всю шкалу, а 0 и 1023 всё равно не значения */
    reset(); SET(current_min_mv, 0); SET(current_max_mv, 5500); zero_at(512);
    ASSERT_EQ(CURRENT_AT_LEAST, one(CURRENT_MOTOR_LEFT, 1023).state, "1023 — рельс АЦП");
    ASSERT_EQ(CURRENT_MEASURED, one(CURRENT_MOTOR_LEFT, 1022).state, "1022 — значение");
    ASSERT_EQ(CURRENT_AT_LEAST, one(CURRENT_MOTOR_LEFT, 0).state, "0 — рельс АЦП");
    ASSERT_EQ(CURRENT_MEASURED, one(CURRENT_MOTOR_LEFT, 1).state, "1 — значение");

    /* Окно нуля 50 мВ: 2450…2550 мВ — 501,8…522,2 отсчёта, то есть 502…522 */
    reset(); SET(current_zero_window_mv, 50); zero_at(523);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state, "окно 50 мВ: 523 — нет данных");
    reset(); SET(current_zero_window_mv, 50); zero_at(522);
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_LEFT).state, "окно 50 мВ: 522 — ноль есть");

    /* Датчик от 3,3 В: ноль 1650 мВ — 337,9 отсчёта, окно 277…399 */
    reset(); SET(current_zero_mv, 1650); zero_at(338);
    ASSERT_EQ(CURRENT_MEASURED, svc_current_take(CURRENT_MOTOR_LEFT).state, "ноль 1,65 В: 338 — ноль есть");
    reset(); SET(current_zero_mv, 1650); zero_at(512);
    ASSERT_EQ(CURRENT_NO_DATA, svc_current_take(CURRENT_MOTOR_LEFT).state, "ноль 1,65 В: 512 — вне окна");

    /* Датчик 10 мВ/А: 1000 при нуле 512 — 2382,8 мВ, 238 А. В int16 не
       влезает: «не меньше 32767», а не обрезанное правдоподобное число */
    reset(); SET(current_mv_per_a_x10, 100); zero_at(512);
    r = one(CURRENT_MOTOR_LEFT, 1000);
    ASSERT_EQ(CURRENT_AT_LEAST, r.state, "238 А — оценка");
    ASSERT_EQ(32767, r.ma, "не меньше 32767 мА");
    r = one(CURRENT_MOTOR_LEFT, 0);
    ASSERT_EQ(-32767, r.ma, "в минус — −32767, метка «нет данных» не задета");

    /* Настройка, записанная на ходу, действует со следующего замера */
    reset(); zero_at(512);
    r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(977, r.ma, "до записи — 977 мА");
    SET(adc_ref_mv, 4600);
    r = one(CURRENT_MOTOR_LEFT, 532);
    ASSERT_EQ(898, r.ma, "после записи опоры — 898 мА, без перезапуска");
}

int main(void) {
    printf("=== test_svc_current ===\n");
    test_no_data_before_zero();
    test_zero_after_settle_and_batch();
    test_interrupted_quiet_restarts();
    test_reference_points();
    test_average_over_period();
    test_zero_is_trimmed_mean();
    test_zero_window();
    test_zero_follows_and_fails();
    test_take_without_samples();
    test_motors_independent();
    test_two_conversions_per_tick();
    test_settings_drive_conversion();
    printf("\n=== Results: %d passed, %d failed ===\n", pass, fail);
    return fail ? 1 : 0;
}
