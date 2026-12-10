/**
 * @file i2c_bus.cpp
 * @brief Шина I2C платы KC868-A6
 */
#include "i2c_bus.h"

#include "esp_log.h"
#include <string.h>

#define I2C_SDA  4
#define I2C_SCL  15

static const char *TAG = "i2c";
static i2c_master_bus_handle_t s_bus;

i2c_master_bus_handle_t i2c_bus_get(void)
{
    if (s_bus) return s_bus;
    i2c_master_bus_config_t c;
    memset(&c, 0, sizeof(c));
    c.i2c_port = I2C_NUM_0;
    c.sda_io_num = (gpio_num_t)I2C_SDA;
    c.scl_io_num = (gpio_num_t)I2C_SCL;
    c.clk_source = I2C_CLK_SRC_DEFAULT;
    c.glitch_ignore_cnt = 7;
    c.flags.enable_internal_pullup = false;     /* на плате свои 2,2 кОм */
    if (i2c_new_master_bus(&c, &s_bus) != ESP_OK) {
        ESP_LOGE(TAG, "Шина I2C не поднялась");
        s_bus = NULL;
    }
    return s_bus;
}
