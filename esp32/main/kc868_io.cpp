/**
 * @file kc868_io.cpp
 * @brief Входы и реле KC868-A6 по I2C
 */
#include "kc868_io.h"
#include "i2c_bus.h"

#include "esp_log.h"
#include <string.h>

#define IO_IN_ADDR      0x22
#define IO_RELAY_ADDR   0x24
#define IO_SPEED_HZ     100000     /* PCF8574 — до 100 кГц */
#define IO_TIMEOUT_MS   10

static const char *TAG = "kc868_io";
static i2c_master_dev_handle_t s_in, s_relay;
static uint8_t s_in_said, s_relay_said;   /* об отказе уже сказано в журнал */

static i2c_master_dev_handle_t add(uint8_t addr)
{
    i2c_master_bus_handle_t bus = i2c_bus_get();
    if (!bus) return NULL;
    i2c_device_config_t c;
    memset(&c, 0, sizeof(c));
    c.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    c.device_address = addr;
    c.scl_speed_hz = IO_SPEED_HZ;
    i2c_master_dev_handle_t d = NULL;
    if (i2c_master_bus_add_device(bus, &c, &d) != ESP_OK) return NULL;
    return d;
}

void kc868_io_init(void)
{
    if (!s_in) s_in = add(IO_IN_ADDR);
    if (!s_relay) s_relay = add(IO_RELAY_ADDR);
    uint8_t ff = 0xFF;
    /* Квазидвунаправленные выводы: единица — приём; у реле единица — выключено */
    if (s_in) i2c_master_transmit(s_in, &ff, 1, IO_TIMEOUT_MS);
    if (s_relay) i2c_master_transmit(s_relay, &ff, 1, IO_TIMEOUT_MS);
}

uint8_t kc868_inputs(uint8_t *closed)
{
    uint8_t b = 0xFF;
    if (!s_in || i2c_master_receive(s_in, &b, 1, IO_TIMEOUT_MS) != ESP_OK) {
        if (!s_in_said) { s_in_said = 1; ESP_LOGW(TAG, "Входы (PCF8574 0x22) не отвечают"); }
        return 0;
    }
    if (s_in_said) { s_in_said = 0; ESP_LOGI(TAG, "Входы снова отвечают"); }
    *closed = (uint8_t)(~b & 0x3Fu);      /* замкнутый вход читается нулём */
    return 1;
}

uint8_t kc868_relays(uint8_t on)
{
    uint8_t b = (uint8_t)(0xFFu & ~(on & 0x3Fu));   /* реле включается нулём; P6, P7 — в единице */
    if (!s_relay || i2c_master_transmit(s_relay, &b, 1, IO_TIMEOUT_MS) != ESP_OK) {
        if (!s_relay_said) { s_relay_said = 1; ESP_LOGW(TAG, "Реле (PCF8574 0x24) не отвечают"); }
        return 0;
    }
    if (s_relay_said) { s_relay_said = 0; ESP_LOGI(TAG, "Реле снова отвечают"); }
    return 1;
}
