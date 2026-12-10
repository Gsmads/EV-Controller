/**
 * @file rtc.cpp
 * @brief Часы DS1307 на I2C платы KC868-A6
 */
#include "rtc.h"
#include "i2c_bus.h"
#include "ds1307.h"

#include "esp_log.h"
#include <string.h>

#define RTC_TIMEOUT_MS  20
#define RTC_SPEED_HZ    100000    /* DS1307 — только 100 кГц */

static const char *TAG = "rtc";
static i2c_master_dev_handle_t s_dev;
static uint8_t s_said = 0xFF;     /* о каком исходе уже сказано в журнал */

static i2c_master_dev_handle_t dev(void)
{
    if (s_dev) return s_dev;
    i2c_master_bus_handle_t bus = i2c_bus_get();
    if (!bus) return NULL;
    i2c_device_config_t c;
    memset(&c, 0, sizeof(c));
    c.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    c.device_address = DS1307_ADDR;
    c.scl_speed_hz = RTC_SPEED_HZ;
    if (i2c_master_bus_add_device(bus, &c, &s_dev) != ESP_OK) s_dev = NULL;
    return s_dev;
}

static uint8_t read_regs(uint8_t reg, uint8_t *buf, size_t n)
{
    i2c_master_dev_handle_t d = dev();
    return (d && i2c_master_transmit_receive(d, &reg, 1, buf, n, RTC_TIMEOUT_MS) == ESP_OK) ? 1u : 0u;
}

static uint8_t write_regs(uint8_t reg, const uint8_t *buf, size_t n)
{
    uint8_t b[1 + 16];
    if (n > 16) return 0;
    b[0] = reg;
    memcpy(&b[1], buf, n);
    i2c_master_dev_handle_t d = dev();
    return (d && i2c_master_transmit(d, b, n + 1, RTC_TIMEOUT_MS) == ESP_OK) ? 1u : 0u;
}

/** В журнал — только смена исхода: без часов предупреждение шло бы каждые 30 с */
static uint8_t say(uint8_t st)
{
    if (st != s_said) {
        s_said = st;
        if (st == RTC_NO_ANSWER) ESP_LOGW(TAG, "Часы DS1307 не отвечают: простой машины не отсчитать");
        if (st == RTC_RESTARTED) ESP_LOGW(TAG, "Часы стояли (батарейка на P1?): запущены с нуля, "
                                               "время простоя в этот раз неизвестно");
    }
    return st;
}

uint8_t rtc_now(uint32_t *now_s)
{
    uint8_t r[7];
    *now_s = 0;
    if (!read_regs(DS1307_REG_TIME, r, sizeof(r))) return say(RTC_NO_ANSWER);
    if (ds1307_to_seconds(r, now_s)) return say(RTC_RUNNING);
    /* Стояли: запустить — следующее включение уже узнает время простоя */
    ds1307_start_regs(r);
    if (!write_regs(DS1307_REG_TIME, r, sizeof(r))) return say(RTC_NO_ANSWER);
    *now_s = 0;
    return say(RTC_RESTARTED);
}

uint8_t rtc_record_read(uint8_t *unlocked, uint32_t *alive_s)
{
    uint8_t b[DS1307_RECORD_LEN];
    return (read_regs(DS1307_REG_RAM, b, sizeof(b)) && ds1307_record_unpack(b, unlocked, alive_s)) ? 1u : 0u;
}

uint8_t rtc_record_write(uint8_t unlocked, uint32_t alive_s)
{
    uint8_t b[DS1307_RECORD_LEN];
    ds1307_record_pack(b, unlocked, alive_s);
    return write_regs(DS1307_REG_RAM, b, sizeof(b));
}
