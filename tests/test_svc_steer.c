/**
 * @file test_svc_steer.c
 * @brief Юнит-тест датчиков руля (ADR-0053): отсчёт HX711, свежесть,
 *        залипшая линия DOUT, АЦП положения
 *
 * HX711 и АЦП подменены: тест задаёт, что вернёт очередной опрос, и время.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include "../firmware/svc_steer.h"
#include "../firmware/hal_hx711.h"
#include "../firmware/hal_adc.h"
#include "../firmware/hal_system.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((long)(a) == (long)(b)) pass++; else { printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while(0)

/* ==== Мок HX711: что вернёт следующий опрос ==== */

static uint8_t hx_next = HX711_NOT_READY;
static int32_t hx_raw = 0;
static int hx_polls = 0;
void hal_hx711_init(void) {}
uint8_t hal_hx711_take(int32_t *raw) {
    hx_polls++;
    uint8_t r = hx_next;
    if (r == HX711_SAMPLE) *raw = hx_raw;
    hx_next = HX711_NOT_READY;      /* отсчёт забран — следующий не готов */
    return r;
}

/* ==== Мок АЦП ==== */

static uint16_t adc[ANALOG_SIGNAL_COUNT];
static int reads[ANALOG_SIGNAL_COUNT];
uint16_t hal_adc_read_signal(analog_signal_t s) {
    if (s >= ANALOG_SIGNAL_COUNT) return 0;
    reads[s]++;
    return adc[s];
}

/* ==== Мок времени ==== */

static uint32_t now_ms = 0;
uint32_t hal_system_millis(void) { return now_ms; }

static void reset(void) {
    hx_next = HX711_NOT_READY;
    hx_raw = 0;
    hx_polls = 0;
    memset(adc, 0, sizeof(adc));
    memset(reads, 0, sizeof(reads));
    now_ms = 1000;
    svc_steer_init();
}

/** Отсчёт готов к следующему опросу */
static void sample(int32_t raw) { hx_next = HX711_SAMPLE; hx_raw = raw; }

/** Такты по 10 мс */
static void ticks(int n) {
    for (int i = 0; i < n; i++) { now_ms += 10; svc_steer_update(); }
}

static int32_t force(uint8_t *state) {
    int32_t raw = 12345;
    *state = svc_steer_force(&raw);
    return raw;
}

/* Включили — отсчётов не было: «нет данных», а не ноль */
void test_no_data_before_first_sample(void) {
    printf("--- test_no_data_before_first_sample ---\n");
    reset();
    uint8_t st;
    int32_t raw = force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "после включения — нет данных");
    ASSERT_EQ(0, raw, "и ноль на выходе, а не мусор");
    ticks(100);
    raw = force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "секунда без отсчётов — нет данных (модуля нет)");
    ASSERT_EQ(100, hx_polls, "HX711 опрашивается каждый такт");
}

/* Отсчёт отдаётся как есть: со знаком, без нуля и масштаба */
void test_sample_passed_as_is(void) {
    printf("--- test_sample_passed_as_is ---\n");
    reset();
    uint8_t st;
    sample(123456); ticks(1);
    ASSERT_EQ(123456, force(&st), "отсчёт как прочитан");
    ASSERT_EQ(STEER_OK, st, "свежий");
    sample(-700000); ticks(1);
    ASSERT_EQ(-700000, force(&st), "отрицательный — со знаком");
    sample(-8388608); ticks(1);
    ASSERT_EQ(-8388608, force(&st), "нижний край шкалы");
    sample(8388607); ticks(1);
    ASSERT_EQ(8388607, force(&st), "верхний край шкалы");
    ASSERT_EQ(STEER_OK, st, "края — тоже показание (насыщение видно числом)");
}

/* Между отсчётами показание держится, но не дольше 500 мс */
void test_stale_after_window(void) {
    printf("--- test_stale_after_window ---\n");
    reset();
    uint8_t st;
    sample(5000); ticks(1);                 /* отсчёт в 1010 мс */
    ticks(49);                              /* 1500 мс: возраст 490 */
    ASSERT_EQ(5000, force(&st), "между отсчётами — последний");
    ASSERT_EQ(STEER_OK, st, "возраст 490 мс — свежий");
    now_ms = 1010 + SVC_STEER_STALE_MS;     /* ровно 500 мс */
    (void)force(&st);
    ASSERT_EQ(STEER_OK, st, "ровно 500 мс — ещё свежий");
    now_ms++;
    int32_t raw = force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "501 мс без отсчёта — нет данных");
    ASSERT_EQ(0, raw, "устаревший отсчёт не выдаётся");
    sample(6000); ticks(1);
    ASSERT_EQ(6000, force(&st), "новый отсчёт — показание вернулось");
    ASSERT_EQ(STEER_OK, st, "свежий");
}

/* Замолчал модуль: отсчёт стареет, даже если опросов не было (опрос не
   идёт — например, задача встала). Свежесть считается по часам, а не по
   числу опросов. */
void test_stale_without_polls(void) {
    printf("--- test_stale_without_polls ---\n");
    reset();
    uint8_t st;
    sample(42); ticks(1);
    now_ms += 2000;                         /* ни одного опроса */
    (void)force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "две секунды без опроса — нет данных");
}

/* DOUT не поднялся после чтения: прежний отсчёт — уже не правда */
void test_stuck_drops_at_once(void) {
    printf("--- test_stuck_drops_at_once ---\n");
    reset();
    uint8_t st;
    sample(777); ticks(1);
    hx_next = HX711_STUCK; ticks(1);
    int32_t raw = force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "залипшая линия — нет данных сразу, не через 500 мс");
    ASSERT_EQ(0, raw, "и ноль на выходе");
    ticks(1);
    (void)force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "без нового отсчёта так и остаётся");
    sample(778); ticks(1);
    ASSERT_EQ(778, force(&st), "линия ожила — показание вернулось");
    ASSERT_EQ(STEER_OK, st, "свежий");
}

/* Переход счётчика миллисекунд через ноль (49,7 суток) не гасит
   свежий отсчёт и не оживляет старый */
void test_millis_wrap(void) {
    printf("--- test_millis_wrap ---\n");
    reset();
    uint8_t st;
    now_ms = 0xFFFFFF00u;
    sample(99); svc_steer_update();
    now_ms = 0x00000010u;                   /* прошло 272 мс */
    ASSERT_EQ(99, force(&st), "через ноль: возраст 272 мс");
    ASSERT_EQ(STEER_OK, st, "свежий");
    now_ms = 0x00000200u;                   /* 768 мс */
    (void)force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "через ноль: 768 мс — нет данных");

    /* Модуль отвалился, опросы идут. Через 2^32 мс разность по модулю
       снова мала, и без забывания старый отсчёт показался бы свежим. */
    reset();
    sample(55); ticks(1);                   /* отсчёт в 1010 мс */
    ticks(60);                              /* опросы идут, отсчётов нет */
    now_ms = 1010 + 100;                    /* 1010 + 2^32 + 100 по модулю */
    (void)force(&st);
    ASSERT_EQ(STEER_NO_DATA, st, "старый отсчёт не оживает через 49,7 суток");
}

/* Положение — АЦП своего сигнала, как прочитан; другие каналы не трогаются */
void test_pos_adc(void) {
    printf("--- test_pos_adc ---\n");
    reset();
    adc[ANALOG_STEERING_POS] = 321;
    memset(reads, 0, sizeof(reads));
    svc_steer_init();
    ASSERT_EQ(321, svc_steer_pos_adc(), "положение прочитано уже при запуске, а не ноль");
    adc[ANALOG_STEERING_POS] = 1023;
    ticks(1);
    ASSERT_EQ(1023, svc_steer_pos_adc(), "край шкалы");
    adc[ANALOG_STEERING_POS] = 0;
    ticks(1);
    ASSERT_EQ(0, svc_steer_pos_adc(), "другой край");
    ASSERT_EQ(3, reads[ANALOG_STEERING_POS], "одно преобразование на такт и одно при запуске");
    ASSERT_EQ(0, reads[ANALOG_PEDAL_GAS] + reads[ANALOG_PEDAL_BRAKE] +
                 reads[ANALOG_CURRENT_LEFT] + reads[ANALOG_CURRENT_RIGHT],
              "чужие каналы не читаются");
}

int main(void) {
    printf("=== test_svc_steer ===\n");
    test_no_data_before_first_sample();
    test_sample_passed_as_is();
    test_stale_after_window();
    test_stale_without_polls();
    test_stuck_drops_at_once();
    test_millis_wrap();
    test_pos_adc();
    printf("\n=== Results: %d passed, %d failed ===\n", pass, fail);
    return fail ? 1 : 0;
}
