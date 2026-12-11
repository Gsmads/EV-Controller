/**
 * @file test_flashlight.cpp
 * @brief Фара-фонарь: выбор режима разрывами питания (ADR-0049)
 *
 * Эталонные времена посчитаны вручную для gap 300 мс, on 300 мс, сброс
 * 3000 мс, три режима. Свойство проверяется на модели фонаря: разрыв не
 * дольше «памяти» фонаря — следующий режим, дольше — с первого. Память
 * настоящего фонаря неизвестна, поэтому модель прогоняется с разными:
 * от gap до чуть меньше сброса. При любой из них ESP32 должна знать,
 * что горит.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "flashlight.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)

static flashlight_t F;
static uint32_t now;

static flash_cfg_t cfg(uint8_t wraps) {
    flash_cfg_t c;
    c.gap_ms = 300;
    c.on_ms = 300;
    c.reset_ms = 3000;
    c.modes = 3;
    c.wraps = wraps;
    return c;
}

/** Такт 10 мс до момента t включительно */
static void run_to(uint32_t t) {
    while (now < t) { now += 10; flashlight_tick(&F, now); }
}

/** Когда реле в следующий раз станет равным v (такт 10 мс); не дождались — 0 */
static uint32_t when_relay(uint8_t v, uint32_t limit) {
    while (now < limit) {
        if (flashlight_relay(&F) == v) return now;
        now += 10;
        flashlight_tick(&F, now);
    }
    return flashlight_relay(&F) == v ? now : 0;
}

void test_first_on_waits_for_reset(void) {
    printf("--- test_first_on_waits_for_reset ---\n");
    flash_cfg_t c = cfg(0);
    now = 0;
    flashlight_init(&F, &c, now);
    ASSERT_EQ(0, flashlight_relay(&F), "после включения ESP32 реле разомкнуто");
    flashlight_set(&F, 1);
    flashlight_tick(&F, now);
    /* Что было с фонарём до включения ESP32, неизвестно: сначала сброс */
    ASSERT_EQ(3000u, when_relay(1, 10000), "включение — через сброс, в 3000 мс");
    ASSERT_EQ(1, flashlight_mode(&F), "горит первый режим");
    ASSERT_EQ(0, flashlight_busy(&F), "что просили, то и горит");
}

void test_step_forward(void) {
    printf("--- test_step_forward ---\n");
    flash_cfg_t c = cfg(0);
    now = 0;
    flashlight_init(&F, &c, now);
    flashlight_set(&F, 1);
    run_to(4000);                               /* горит первый с 3000 */
    flashlight_set(&F, 2);
    flashlight_tick(&F, now);
    ASSERT_EQ(0, flashlight_relay(&F), "короткий разрыв — сразу, в 4000");
    ASSERT_EQ(1, flashlight_busy(&F), "переключается");
    ASSERT_EQ(4300u, when_relay(1, 10000), "через 300 мс — снова замкнуто");
    ASSERT_EQ(2, flashlight_mode(&F), "второй режим");
    ASSERT_EQ(0, flashlight_busy(&F), "горит второй");

    /* Через два режима: не раньше чем через on_ms после включения */
    flashlight_set(&F, 3);
    flashlight_tick(&F, now);
    ASSERT_EQ(1, flashlight_relay(&F), "только что включили — горим 300 мс");
    ASSERT_EQ(4600u, when_relay(0, 10000), "разрыв — в 4600");
    ASSERT_EQ(4900u, when_relay(1, 10000), "замкнуто — в 4900");
    ASSERT_EQ(3, flashlight_mode(&F), "третий режим");
}

void test_back_without_wrap_resets(void) {
    printf("--- test_back_without_wrap_resets ---\n");
    flash_cfg_t c = cfg(0);
    now = 0;
    flashlight_init(&F, &c, now);
    flashlight_set(&F, 2);
    run_to(5000);                               /* 3000 — первый, 3600 — второй */
    ASSERT_EQ(2, flashlight_mode(&F), "горит второй");
    flashlight_set(&F, 1);
    flashlight_tick(&F, now);
    ASSERT_EQ(0, flashlight_relay(&F), "назад без круга — сброс, разомкнуто в 5000");
    ASSERT_EQ(8000u, when_relay(1, 20000), "через 3000 мс — первый режим");
    ASSERT_EQ(1, flashlight_mode(&F), "первый режим");
}

void test_back_with_wrap_goes_round(void) {
    printf("--- test_back_with_wrap_goes_round ---\n");
    flash_cfg_t c = cfg(1);
    now = 0;
    flashlight_init(&F, &c, now);
    flashlight_set(&F, 2);
    run_to(5000);
    flashlight_set(&F, 1);
    flashlight_tick(&F, now);
    ASSERT_EQ(0, flashlight_relay(&F), "разрыв в 5000");
    ASSERT_EQ(5300u, when_relay(1, 10000), "в 5300 — третий");
    ASSERT_EQ(3, flashlight_mode(&F), "по пути — третий");
    ASSERT_EQ(5600u, when_relay(0, 10000), "разрыв в 5600");
    ASSERT_EQ(5900u, when_relay(1, 10000), "в 5900 — первый, без темноты на сброс");
    ASSERT_EQ(1, flashlight_mode(&F), "первый режим");
}

void test_off_then_on_waits(void) {
    printf("--- test_off_then_on_waits ---\n");
    flash_cfg_t c = cfg(0);
    now = 0;
    flashlight_init(&F, &c, now);
    flashlight_set(&F, 1);
    run_to(4000);
    flashlight_set(&F, 0);
    flashlight_tick(&F, now);
    ASSERT_EQ(0, flashlight_relay(&F), "выключили в 4000");
    ASSERT_EQ(0, flashlight_busy(&F), "не горит — как и просили");
    run_to(4100);
    flashlight_set(&F, 2);
    /* Включили через 100 мс: замкни сейчас — фонарь перешёл бы ко второму,
       а то и к третьему. Ждём сброс. */
    ASSERT_EQ(7000u, when_relay(1, 20000), "включение — когда кончится сброс, в 7000");
    ASSERT_EQ(1, flashlight_mode(&F), "сначала первый");
    ASSERT_EQ(7300u, when_relay(0, 20000), "горит 300 мс — разрыв в 7300");
    ASSERT_EQ(7600u, when_relay(1, 20000), "в 7600 — второй");
    ASSERT_EQ(2, flashlight_mode(&F), "второй режим");
}

void test_off_during_gap_counts_from_open(void) {
    printf("--- test_off_during_gap_counts_from_open ---\n");
    flash_cfg_t c = cfg(0);
    now = 0;
    flashlight_init(&F, &c, now);
    flashlight_set(&F, 1);
    run_to(4000);
    flashlight_set(&F, 2);
    flashlight_tick(&F, now);                   /* разрыв с 4000 */
    run_to(4100);
    flashlight_set(&F, 0);
    flashlight_tick(&F, now);
    flashlight_set(&F, 1);
    /* Реле разомкнуто с 4000 — сброс кончается в 7000, а не в 7100 */
    ASSERT_EQ(7000u, when_relay(1, 20000), "сброс считается с размыкания");
    ASSERT_EQ(1, flashlight_mode(&F), "первый режим");
}

void test_bad_target_ignored(void) {
    printf("--- test_bad_target_ignored ---\n");
    flash_cfg_t c = cfg(0);
    now = 0;
    flashlight_init(&F, &c, now);
    flashlight_set(&F, 1);
    run_to(4000);
    flashlight_set(&F, 4);
    run_to(6000);
    ASSERT_EQ(1, flashlight_mode(&F), "четвёртого режима у фонаря нет — не принято");
    ASSERT_EQ(1, flashlight_relay(&F), "горит, как горело");
}

/* ---- Модель фонаря ---- */

typedef struct {
    uint8_t  on, mode, modes, wraps, ever;
    uint32_t off_at;
    uint32_t memory_ms;      /* разрыв не дольше — следующий режим */
} lamp_t;

static void lamp_feed(lamp_t *L, uint8_t relay, uint32_t t) {
    if (relay && !L->on) {
        if (L->ever && (uint32_t)(t - L->off_at) <= L->memory_ms) {
            if (L->mode < L->modes) L->mode++;
            else L->mode = L->wraps ? 1 : 99;    /* 99 — фонарь ушёл в неизвестное */
        } else {
            L->mode = 1;
        }
        L->on = 1;
        L->ever = 1;
    } else if (!relay && L->on) {
        L->on = 0;
        L->off_at = t;
    }
}

static void property(uint8_t wraps, uint32_t memory_ms, unsigned seed) {
    flash_cfg_t c = cfg(wraps);
    lamp_t L;
    memset(&L, 0, sizeof(L));
    L.modes = c.modes;
    L.wraps = wraps;
    L.memory_ms = memory_ms;
    srand(seed);
    now = 0;
    flashlight_init(&F, &c, now);
    uint8_t prev = 0;
    uint32_t opened = 0;
    int bad_gap = 0, bad_mode = 0, bad_off = 0, opens = 0;
    uint32_t next_change = 0;
    for (int step = 0; step < 400000; step++) {
        now += 10;
        if (now >= next_change) {
            flashlight_set(&F, (uint8_t)(rand() % (c.modes + 1)));
            next_change = now + (uint32_t)(rand() % 6000);
        }
        flashlight_tick(&F, now);
        uint8_t r = flashlight_relay(&F);
        if (r && !prev && opens > 0) {
            uint32_t d = now - opened;
            if (d != c.gap_ms && d < c.reset_ms) bad_gap++;
        }
        if (!r && prev) { opened = now; opens++; }
        prev = r;
        lamp_feed(&L, r, now);
        if (!flashlight_busy(&F)) {
            if (F.target > 0 && !(L.on && L.mode == F.target)) bad_mode++;
            if (F.target == 0 && L.on) bad_off++;
        }
        if (L.on && (F.phase == FLASH_ON || F.phase == FLASH_SETTLING) && L.mode != flashlight_mode(&F)) bad_mode++;
    }
    char m[160];
    snprintf(m, sizeof(m), "по кругу %u, память фонаря %u мс: разрывы только %u мс или не короче %u мс",
             wraps, (unsigned)memory_ms, c.gap_ms, c.reset_ms);
    ASSERT_EQ(0, bad_gap, m);
    snprintf(m, sizeof(m), "по кругу %u, память %u мс: горит то, что ESP32 думает", wraps, (unsigned)memory_ms);
    ASSERT_EQ(0, bad_mode, m);
    snprintf(m, sizeof(m), "по кругу %u, память %u мс: выключено — значит не горит", wraps, (unsigned)memory_ms);
    ASSERT_EQ(0, bad_off, m);
}

void test_model_flashlight(void) {
    printf("--- test_model_flashlight ---\n");
    const uint32_t memories[] = { 300, 1000, 2990 };
    for (int w = 0; w < 2; w++) {
        for (int i = 0; i < 3; i++) property((uint8_t)w, memories[i], 7u + (unsigned)(w * 3 + i));
    }
}

int main(void) {
    test_first_on_waits_for_reset();
    test_step_forward();
    test_back_without_wrap_resets();
    test_back_with_wrap_goes_round();
    test_off_then_on_waits();
    test_off_during_gap_counts_from_open();
    test_bad_target_ignored();
    test_model_flashlight();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
