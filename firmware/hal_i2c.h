/**
 * @file hal_i2c.h
 * @brief HAL: ведущий I2C (TWI) — для расширителя портов PCA9535
 *
 * Реализация: hal_atmega328p.cpp. Шина 100 кГц на A4 (SDA) и A5 (SCL);
 * подтяжки на плате, поэтому каналы АЦП 4 и 5 запрещены (ADR-0031).
 *
 * КАЖДОЕ ОЖИДАНИЕ ОГРАНИЧЕНО (REVIEW_2026_12 §5, строка 10). Ведомый,
 * зажавший SDA, или оборванная линия не должны вешать такт управления:
 * ожидание флага TWINT длится не дольше HAL_I2C_TIMEOUT_US, после чего
 * модуль TWI выключается и включается заново, а вызов возвращает
 * HAL_I2C_TIMEOUT. Худший случай одного вызова — около миллисекунды.
 *
 * Вызываются из основного цикла, не из прерываний.
 */
#pragma once

#include <stdint.h>

/** Предел одного ожидания на шине, мкс. Байт при 100 кГц — 90 мкс. */
#define HAL_I2C_TIMEOUT_US  1000u

/** Исход обмена. */
typedef enum {
    HAL_I2C_OK        = 0,
    HAL_I2C_NACK_ADDR = 1,  /**< Адрес не отозвался: микросхемы нет или линия оборвана */
    HAL_I2C_NACK_DATA = 2,  /**< Ведомый отказался принять байт */
    HAL_I2C_TIMEOUT   = 3,  /**< Шина не ответила вовремя: модуль перезапущен */
    HAL_I2C_BUS_ERROR = 4   /**< Потерян арбитраж или незаконное состояние шины */
} hal_i2c_status_t;

/**
 * @brief Включить TWI на 100 кГц
 */
void hal_i2c_init(void);

/**
 * @brief Записать байты в регистры ведомого, начиная с reg
 * @param addr 7-битный адрес
 * @param reg  Номер первого регистра
 * @param buf  Данные
 * @param len  Сколько байт (может быть 0 — тогда только номер регистра)
 * @return hal_i2c_status_t
 */
uint8_t hal_i2c_write_buf(uint8_t addr, uint8_t reg, const uint8_t *buf, uint8_t len);

/**
 * @brief Прочитать байты из регистров ведомого, начиная с reg
 *
 * При ошибке содержимое buf не определено: вызывающий не должен его
 * использовать.
 *
 * @param addr 7-битный адрес
 * @param reg  Номер первого регистра
 * @param buf  Куда читать
 * @param len  Сколько байт, не меньше 1
 * @return hal_i2c_status_t
 */
uint8_t hal_i2c_read_buf(uint8_t addr, uint8_t reg, uint8_t *buf, uint8_t len);

/** @brief Записать один регистр — обёртка над hal_i2c_write_buf */
uint8_t hal_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t data);

/** @brief Прочитать один регистр — обёртка над hal_i2c_read_buf */
uint8_t hal_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *data);
