/**
 * @file i2c_bus.h
 * @brief Шина I2C платы KC868-A6: SDA — GPIO4, SCL — GPIO15
 *
 * На шине часы DS1307 (0x68, через преобразователи на 5 В) и два PCF8574:
 * входы (0x22) и реле (0x24). Одна шина на всех — и одна задача на ней:
 * пока это задача моста.
 */
#pragma once
#include "driver/i2c_master.h"

/** @brief Шина: создаётся при первом вызове; NULL — не поднялась */
i2c_master_bus_handle_t i2c_bus_get(void);
