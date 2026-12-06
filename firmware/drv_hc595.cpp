/**
 * @file drv_hc595.cpp
 * @brief Программный сдвиг в 74HC595 через hal_gpio
 */
#include "drv_hc595.h"
#include "hal_gpio.h"
#include "cfg_board.h"

static uint8_t shadow;      /* последнее записанное: регистр не читается */

void drv_hc595_write(uint8_t q)
{
    shadow = q;

    /* Старший бит первым: после восьми тактов он оказывается на Q7.
       Данные меняются, пока такт в LOW, сдвиг — по фронту LOW→HIGH. */
    for (uint8_t i = 0; i < 8; i++) {
        hal_gpio_write(PIN_SPI_SCK, GPIO_LOW);
        hal_gpio_write(PIN_SPI_MOSI, (q & 0x80) ? GPIO_HIGH : GPIO_LOW);
        q = (uint8_t)(q << 1);
        hal_gpio_write(PIN_SPI_SCK, GPIO_HIGH);
    }
    /* Перенос сдвигового регистра на выходы — по фронту защёлки.
       В покое защёлка и такт остаются HIGH. */
    hal_gpio_write(PIN_HC595_LATCH, GPIO_LOW);
    hal_gpio_write(PIN_HC595_LATCH, GPIO_HIGH);
}

uint8_t drv_hc595_get(void)
{
    return shadow;
}

void drv_hc595_init(void)
{
    /* Сначала уровень, потом направление: запись в PORT при входе включает
       подтяжку, и вывод становится выходом уже в HIGH, без провала в LOW. */
    hal_gpio_write(PIN_SPI_SCK, GPIO_HIGH);
    hal_gpio_write(PIN_HC595_LATCH, GPIO_HIGH);
    hal_gpio_mode(PIN_SPI_SCK, GPIO_OUTPUT);
    hal_gpio_mode(PIN_HC595_LATCH, GPIO_OUTPUT);
    hal_gpio_mode(PIN_SPI_MOSI, GPIO_OUTPUT);

    shadow = 0x00;
    drv_hc595_write(0x00);
}
