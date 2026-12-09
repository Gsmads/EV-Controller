/**
 * @file drv_pca9535.cpp
 * @brief Драйвер PCA9535: безопасная настройка, сверка, исход каждого обмена
 */
#include "drv_pca9535.h"
#include "hal_i2c.h"

static uint8_t        wanted_out;     /* заданные выходы порта 0 */
static pca9535_link_t link_state = PCA9535_LINK_UNKNOWN;
static uint16_t       faults;
static uint8_t        last_in = 0xFF; /* входы порта 1, последнее удачное чтение */

/** Учесть исход обмена. */
static uint8_t note(uint8_t st)
{
    if (st == HAL_I2C_OK) {
        link_state = PCA9535_LINK_OK;
    } else {
        link_state = PCA9535_LINK_FAULT;
        if (faults < 0xFFFFu) faults++;
    }
    return st;
}

/** Настройка в безопасном порядке: сначала уровни выходов, потом
    направление. Пока вывод — вход, реле выключено. */
static uint8_t configure(void)
{
    uint8_t st = hal_i2c_write_reg(PCA9535_ADDR, PCA9535_REG_OUTPUT0, wanted_out);
    if (st != HAL_I2C_OK) return st;
    st = hal_i2c_write_reg(PCA9535_ADDR, PCA9535_REG_CONFIG1, 0xFF);   /* панель — входы */
    if (st != HAL_I2C_OK) return st;
    return hal_i2c_write_reg(PCA9535_ADDR, PCA9535_REG_CONFIG0, 0x00); /* реле — выходы */
}

uint8_t drv_pca9535_init(void)
{
    wanted_out = 0;            /* все реле выключены */
    last_in    = 0xFF;         /* ничего не прочитано */
    return note(configure());
}

uint8_t drv_pca9535_set_outputs(uint8_t bits)
{
    wanted_out = bits;
    return note(hal_i2c_write_reg(PCA9535_ADDR, PCA9535_REG_OUTPUT0, bits));
}

uint8_t drv_pca9535_get_outputs(void)
{
    return wanted_out;
}

uint8_t drv_pca9535_read_inputs(uint8_t *bits)
{
    uint8_t v;
    uint8_t st = note(hal_i2c_read_reg(PCA9535_ADDR, PCA9535_REG_INPUT1, &v));
    if (st == HAL_I2C_OK) {
        *bits   = v;
        last_in = v;
    }
    return st;
}

uint8_t drv_pca9535_last_inputs(void)
{
    return last_in;
}

uint8_t drv_pca9535_check(void)
{
    uint8_t cfg0, out0;
    uint8_t st = hal_i2c_read_reg(PCA9535_ADDR, PCA9535_REG_CONFIG0, &cfg0);
    if (st == HAL_I2C_OK) {
        st = hal_i2c_read_reg(PCA9535_ADDR, PCA9535_REG_OUTPUT0, &out0);
    }
    if (st != HAL_I2C_OK) return note(st);

    /* Сброс по питанию возвращает выводы во входы, а регистр выходов —
       в 0xFF; запись, не дошедшая из-за помехи, оставляет старые выходы.
       В обоих случаях настраиваем заново в безопасном порядке. */
    if (cfg0 != 0x00 || out0 != wanted_out) {
        return note(configure());
    }
    return note(HAL_I2C_OK);
}

pca9535_link_t drv_pca9535_link(void)
{
    return link_state;
}

uint16_t drv_pca9535_fault_count(void)
{
    return faults;
}
