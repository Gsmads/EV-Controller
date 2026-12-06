/**
 * @file test_drv_hc595.c
 * @brief Драйвер 74HC595: что реально оказывается на выходах регистра
 *
 * Тест не проверяет «какие функции вызваны», а моделирует сам регистр:
 * по фронту такта сдвигает бит данных, по фронту защёлки переносит
 * сдвиговый регистр на выходы. Так проверяется то, что увидит драйвер
 * мотора, — и то, чего он не должен увидеть: лишнего фронта защёлки
 * при старте и выходов, отличных от записанного.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include "../firmware/drv_hc595.h"
#include "../firmware/hal_gpio.h"
#include "../firmware/cfg_board.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ====================================================================
 *  Модель 74HC595 на изолированной стороне
 * ==================================================================== */

static uint8_t level[32];     /* уровень на выводе MCU (после записи PORT) */
static uint8_t is_output[32];
static uint8_t shift_reg, outputs;
static int     clk_edges, latch_edges;
static int     latch_while_input;  /* фронт защёлки до перевода в выход */
static int     clk_low_seen_before_output;

/* Уровень на изолированной стороне: вывод в Hi-Z даёт HIGH (светодиод
   оптрона погашен, выход подтянут), выход — свой уровень. */
static uint8_t iso(uint8_t pin) { return is_output[pin] ? level[pin] : 1; }

static void edge_check(uint8_t pin, uint8_t before, uint8_t after) {
    if (before == 0 && after == 1) {
        if (pin == PIN_SPI_SCK) {
            shift_reg = (uint8_t)((shift_reg << 1) | iso(PIN_SPI_MOSI));
            clk_edges++;
        }
        if (pin == PIN_HC595_LATCH) {
            outputs = shift_reg;
            latch_edges++;
        }
    }
}

void hal_gpio_mode(uint8_t pin, gpio_mode_t mode) {
    uint8_t before = iso(pin);
    is_output[pin] = (mode == GPIO_OUTPUT);
    if (is_output[pin] && level[pin] == 0 &&
        (pin == PIN_SPI_SCK || pin == PIN_HC595_LATCH)) {
        clk_low_seen_before_output++;
    }
    edge_check(pin, before, iso(pin));
}
void hal_gpio_write(uint8_t pin, gpio_state_t state) {
    uint8_t before = iso(pin);
    level[pin] = (uint8_t)(state == GPIO_HIGH);
    if (!is_output[pin] && pin == PIN_HC595_LATCH && before == 0 && level[pin]) {
        latch_while_input++;
    }
    edge_check(pin, before, iso(pin));
}
gpio_state_t hal_gpio_read(uint8_t pin) { return level[pin] ? GPIO_HIGH : GPIO_LOW; }

static void power_on(uint8_t garbage) {
    memset(level, 0, sizeof(level));
    memset(is_output, 0, sizeof(is_output));
    shift_reg = garbage;      /* содержимое после подачи питания случайно */
    outputs = garbage;
    clk_edges = latch_edges = 0;
    latch_while_input = 0;
    clk_low_seen_before_output = 0;
}

/* ====================================================================
 *  Тесты
 * ==================================================================== */

void test_init_writes_safe_pattern(void) {
    printf("--- test_init_writes_safe_pattern ---\n");
    power_on(0xFF);                      /* худший случай: все биты в единице */
    drv_hc595_init();
    ASSERT_EQ(0x00, outputs, "после init на выходах безопасный шаблон 0x00");
    ASSERT_EQ(8, clk_edges, "ровно восемь тактов");
    ASSERT_EQ(1, latch_edges, "ровно одна защёлка — после всех восьми бит");
    ASSERT_EQ(0x00, drv_hc595_get(), "теневая копия совпадает");
}

void test_init_has_no_early_latch(void) {
    printf("--- test_init_has_no_early_latch ---\n");
    /* Защёлка, сработавшая до того, как вдвинуты наши восемь бит,
       выставила бы на выходы мусор из сдвигового регистра — например,
       снятый STOP. Такт и защёлка переводятся в выход уже в HIGH. */
    power_on(0xA5);
    drv_hc595_init();
    ASSERT_EQ(0, clk_low_seen_before_output,
              "такт и защёлка не проходят через LOW при переводе в выход");
    ASSERT_EQ(0, latch_while_input, "защёлка не дёргается, пока вывод ещё вход");
}

void test_write_reaches_outputs(void) {
    printf("--- test_write_reaches_outputs ---\n");
    power_on(0);
    drv_hc595_init();
    drv_hc595_write(0xA5);
    ASSERT_EQ(0xA5, outputs, "0xA5 оказался на Q7..Q0");
    drv_hc595_write(0x24);
    ASSERT_EQ(0x24, outputs, "0x24 оказался на Q7..Q0");
    ASSERT_EQ(0x24, drv_hc595_get(), "теневая копия — последнее записанное");
}

void test_idle_levels_high(void) {
    printf("--- test_idle_levels_high ---\n");
    /* В покое такт и защёлка HIGH. При сбросе MCU вывод уходит в Hi-Z,
       и на изолированной стороне тоже HIGH: перехода нет, регистр не
       сдвигается и не защёлкивается — 595 держит состояние через сброс. */
    power_on(0);
    drv_hc595_init();
    drv_hc595_write(0x5A);
    ASSERT_EQ(1, level[PIN_SPI_SCK], "такт в покое HIGH");
    ASSERT_EQ(1, level[PIN_HC595_LATCH], "защёлка в покое HIGH");
    int clk_before = clk_edges, latch_before = latch_edges;
    /* сброс MCU: выводы уходят в Hi-Z */
    is_output[PIN_SPI_SCK] = 0; is_output[PIN_HC595_LATCH] = 0; is_output[PIN_SPI_MOSI] = 0;
    edge_check(PIN_SPI_SCK, 1, iso(PIN_SPI_SCK));
    edge_check(PIN_HC595_LATCH, 1, iso(PIN_HC595_LATCH));
    ASSERT_EQ(clk_before, clk_edges, "сброс MCU не даёт фронта такта");
    ASSERT_EQ(latch_before, latch_edges, "сброс MCU не даёт фронта защёлки");
    ASSERT_EQ(0x5A, outputs, "выходы 595 пережили сброс MCU");
}

int main(void) {
    printf("=========================================\n");
    printf("  drv_hc595 Unit Tests\n");
    printf("=========================================\n\n");

    test_init_writes_safe_pattern();
    test_init_has_no_early_latch();
    test_write_reaches_outputs();
    test_idle_levels_high();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
