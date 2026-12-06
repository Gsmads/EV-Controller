/**
 * @file test_drv_pca9535.c
 * @brief Драйвер PCA9535: что оказывается на выводах реле
 *
 * Как и для 595, тест моделирует саму микросхему, а не считает вызовы:
 * регистры с умолчаниями после подачи питания (выходы 0xFF, все выводы —
 * входы) и уровни на выводах порта 0. Вывод-вход — реле выключено
 * (затвор притянут к земле), вывод-выход — свой уровень. После каждой
 * записи модель проверяет, не включилось ли реле, которое не просили.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include "../firmware/drv_pca9535.h"
#include "../firmware/hal_i2c.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ====================================================================
 *  Модель PCA9535
 * ==================================================================== */

static uint8_t reg[8];          /* регистры 0…7 */
static uint8_t panel;           /* что на входах порта 1 */
static uint8_t allowed;         /* какие выводы порта 0 могут быть HIGH */
static uint8_t unwanted_high;   /* выводы, побывавшие HIGH без спроса */
static uint8_t fail_next;       /* сколько ближайших обменов провалить */
static uint8_t fail_code = HAL_I2C_NACK_ADDR;
static int     transactions;

static void chip_power_on(void) {
    reg[PCA9535_REG_INPUT0] = 0; reg[PCA9535_REG_INPUT1] = 0;
    reg[PCA9535_REG_OUTPUT0] = 0xFF; reg[PCA9535_REG_OUTPUT1] = 0xFF;   /* паспорт: 1 */
    reg[4] = 0; reg[5] = 0;                                             /* полярность */
    reg[PCA9535_REG_CONFIG0] = 0xFF; reg[PCA9535_REG_CONFIG1] = 0xFF;   /* все входы */
}

/** Уровень на выводах порта 0: вход — реле выключено */
static uint8_t pins0(void) {
    return (uint8_t)(reg[PCA9535_REG_OUTPUT0] & (uint8_t)~reg[PCA9535_REG_CONFIG0]);
}

static void watch(void) { unwanted_high |= (uint8_t)(pins0() & (uint8_t)~allowed); }

static uint8_t injected(void) {
    transactions++;
    if (fail_next) { fail_next--; return fail_code; }
    return HAL_I2C_OK;
}

uint8_t hal_i2c_write_buf(uint8_t addr, uint8_t r, const uint8_t *buf, uint8_t len) {
    uint8_t st = injected();
    if (st != HAL_I2C_OK) return st;
    if (addr != PCA9535_ADDR) return HAL_I2C_NACK_ADDR;
    for (uint8_t i = 0; i < len; i++) {
        uint8_t k = (uint8_t)(r + i);
        if (k >= 2 && k < 8) reg[k] = buf[i];   /* входы только читаются */
        watch();
    }
    return HAL_I2C_OK;
}
uint8_t hal_i2c_read_buf(uint8_t addr, uint8_t r, uint8_t *buf, uint8_t len) {
    uint8_t st = injected();
    if (st != HAL_I2C_OK) return st;
    if (addr != PCA9535_ADDR) return HAL_I2C_NACK_ADDR;
    reg[PCA9535_REG_INPUT1] = panel;
    for (uint8_t i = 0; i < len; i++) buf[i] = reg[(r + i) & 7];
    return HAL_I2C_OK;
}
uint8_t hal_i2c_write_reg(uint8_t a, uint8_t r, uint8_t d) { return hal_i2c_write_buf(a, r, &d, 1); }
uint8_t hal_i2c_read_reg(uint8_t a, uint8_t r, uint8_t *d)  { return hal_i2c_read_buf(a, r, d, 1); }
void    hal_i2c_init(void) {}

static void reset_model(void) {
    chip_power_on();
    panel = 0; allowed = 0; unwanted_high = 0; fail_next = 0;
    fail_code = HAL_I2C_NACK_ADDR; transactions = 0;
}

/* ====================================================================
 *  Сценарии
 * ==================================================================== */

void test_init_never_pulses_relays(void) {
    printf("--- test_init_never_pulses_relays ---\n");
    /* После подачи питания регистр выходов — 0xFF. Переведи порт 0 на выход
       раньше, чем записан ноль, — и все три реле щёлкнут разом. */
    reset_model();
    ASSERT_EQ(PCA9535_LINK_UNKNOWN, drv_pca9535_link(), "до настройки связь неизвестна");
    ASSERT_EQ(HAL_I2C_OK, drv_pca9535_init(), "настройка прошла");
    ASSERT_EQ(0x00, unwanted_high, "ни одно реле не включилось ни на миг");
    ASSERT_EQ(0x00, reg[PCA9535_REG_CONFIG0], "порт 0 — выходы");
    ASSERT_EQ(0xFF, reg[PCA9535_REG_CONFIG1], "порт 1 — входы");
    ASSERT_EQ(0x00, pins0(), "все реле выключены");
    ASSERT_EQ(PCA9535_LINK_OK, drv_pca9535_link(), "связь есть");
}

void test_outputs_land_on_relay_pins(void) {
    printf("--- test_outputs_land_on_relay_pins ---\n");
    reset_model();
    drv_pca9535_init();
    allowed = PCA9535_OUT_RELAY_LEFT | PCA9535_OUT_RELAY_RIGHT;
    ASSERT_EQ(HAL_I2C_OK, drv_pca9535_set_outputs(allowed), "команда принята");
    ASSERT_EQ(0xC0, pins0(), "SW0_7 и SW0_8 (IO0_6, IO0_7) включены");
    ASSERT_EQ(0x00, unwanted_high, "SW0_6 (руль) не включался");
}

void test_inputs_unknown_on_failure(void) {
    printf("--- test_inputs_unknown_on_failure ---\n");
    reset_model();
    drv_pca9535_init();
    panel = 0x18;                       /* Forward 1 и Forward 2 */
    uint8_t in = 0;
    ASSERT_EQ(HAL_I2C_OK, drv_pca9535_read_inputs(&in), "чтение удалось");
    ASSERT_EQ(0x18, in, "входы прочитаны как есть");

    fail_next = 1;
    in = 0xA5;                          /* метка: ноль за данные не выдаётся */
    ASSERT_EQ(HAL_I2C_NACK_ADDR, drv_pca9535_read_inputs(&in), "обмен не удался");
    ASSERT_EQ(0xA5, in, "входы не тронуты: вызывающий держит «неизвестно»");
    ASSERT_EQ(PCA9535_LINK_FAULT, drv_pca9535_link(), "связь — отказ");
    ASSERT_EQ(1, drv_pca9535_fault_count(), "отказ посчитан");
}

/* Телеметрия v4 показывает входы разъёмов панели как прочитаны: при
   подключении рычага (HARDWARE_BRINGUP П-7) видно, какой вход замкнут,
   и не нужно второго обмена по I2C ради телеметрии. */
void test_last_inputs_kept_for_telemetry(void) {
    printf("--- test_last_inputs_kept_for_telemetry ---\n");
    reset_model();
    drv_pca9535_init();
    ASSERT_EQ(0xFF, drv_pca9535_last_inputs(), "до первого чтения: все входы разомкнуты");
    panel = 0xF7;                       /* замкнут IO1_3 */
    uint8_t in;
    (void)drv_pca9535_read_inputs(&in);
    ASSERT_EQ(0xF7, drv_pca9535_last_inputs(), "последнее удачное чтение");
    panel = 0x00;
    fail_next = 1;
    (void)drv_pca9535_read_inputs(&in);
    ASSERT_EQ(0xF7, drv_pca9535_last_inputs(),
              "неудачное чтение не подменяет данные: свежесть показывает связь");
    drv_pca9535_init();
    ASSERT_EQ(0xFF, drv_pca9535_last_inputs(), "настройка заново забывает прочитанное");
}

void test_check_restores_after_chip_reset(void) {
    printf("--- test_check_restores_after_chip_reset ---\n");
    /* Реле на +5 В просадили питание, и PCA9535 сбросилась (AUDIT H-9):
       выводы стали входами, реле обесточились, регистр выходов — 0xFF.
       Сверка возвращает заданное, и по пути не включает лишнего. */
    reset_model();
    drv_pca9535_init();
    allowed = PCA9535_OUT_RELAY_LEFT | PCA9535_OUT_RELAY_RIGHT;
    drv_pca9535_set_outputs(allowed);

    chip_power_on();
    ASSERT_EQ(0x00, pins0(), "после сброса микросхемы реле обесточены");
    ASSERT_EQ(HAL_I2C_OK, drv_pca9535_check(), "сверка прошла");
    ASSERT_EQ(0xC0, pins0(), "заданные реле снова включены");
    ASSERT_EQ(0x00, unwanted_high, "реле руля и резервные выходы не мигнули");

    int before = transactions;
    drv_pca9535_check();
    ASSERT_EQ(2, transactions - before, "всё на месте — сверка только читает");
}

void test_lost_write_retried_by_check(void) {
    printf("--- test_lost_write_retried_by_check ---\n");
    /* Запись выходов не дошла (помеха на шине). Желаемое запомнено,
       и ближайшая сверка его дописывает. */
    reset_model();
    drv_pca9535_init();
    allowed = PCA9535_OUT_RELAY_LEFT;
    fail_next = 1; fail_code = HAL_I2C_TIMEOUT;
    ASSERT_EQ(HAL_I2C_TIMEOUT, drv_pca9535_set_outputs(PCA9535_OUT_RELAY_LEFT), "запись сорвалась");
    ASSERT_EQ(0x00, pins0(), "на выводах прежнее");
    ASSERT_EQ(PCA9535_OUT_RELAY_LEFT, drv_pca9535_get_outputs(), "желаемое запомнено");
    ASSERT_EQ(HAL_I2C_OK, drv_pca9535_check(), "сверка прошла");
    ASSERT_EQ(PCA9535_OUT_RELAY_LEFT, pins0(), "и дописала выходы");

    /* Выключение реле тоже доходит через сверку */
    allowed = 0;
    unwanted_high = 0;
    fail_next = 1;
    drv_pca9535_set_outputs(0);
    ASSERT_EQ(PCA9535_OUT_RELAY_LEFT, pins0(), "выключение не дошло — реле ещё включено");
    drv_pca9535_check();
    ASSERT_EQ(0x00, pins0(), "сверка выключила");
}

void test_missing_chip_is_a_fault_not_a_hang(void) {
    printf("--- test_missing_chip_is_a_fault_not_a_hang ---\n");
    /* Микросхемы нет или шина оборвана: каждый вызов возвращает исход,
       ни один не висит (ожидания ограничены в HAL), отказы считаются. */
    reset_model();
    fail_next = 200;
    ASSERT_EQ(HAL_I2C_NACK_ADDR, drv_pca9535_init(), "настройка: отказ");
    ASSERT_EQ(HAL_I2C_NACK_ADDR, drv_pca9535_check(), "сверка: отказ");
    uint8_t in = 0x5A;
    ASSERT_EQ(HAL_I2C_NACK_ADDR, drv_pca9535_read_inputs(&in), "входы: отказ");
    ASSERT_EQ(0x5A, in, "и не выдуманы");
    ASSERT_EQ(PCA9535_LINK_FAULT, drv_pca9535_link(), "связь — отказ");
}

int main(void) {
    printf("=========================================\n");
    printf("  drv_pca9535 Unit Tests\n");
    printf("=========================================\n\n");

    test_init_never_pulses_relays();
    test_outputs_land_on_relay_pins();
    test_inputs_unknown_on_failure();
    test_last_inputs_kept_for_telemetry();
    test_check_restores_after_chip_reset();
    test_lost_write_retried_by_check();
    test_missing_chip_is_a_fault_not_a_hang();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
