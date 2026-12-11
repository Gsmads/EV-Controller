/**
 * @file ds1307.cpp
 * @brief Часы DS1307: время в секундах и запись о включении (ADR-0048)
 */
#include "ds1307.h"

#include <string.h>

/** BCD → число; 0xFF — не BCD */
static uint8_t bcd(uint8_t v)
{
    uint8_t hi = (uint8_t)(v >> 4), lo = (uint8_t)(v & 0x0F);
    if (hi > 9 || lo > 9) return 0xFF;
    return (uint8_t)(hi * 10 + lo);
}

/* Дней от начала года до начала месяца, без 29 февраля */
static const uint16_t DAYS_BEFORE[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };

uint8_t ds1307_to_seconds(const uint8_t r[7], uint32_t *out)
{
    if (r[0] & 0x80) return 0;                          /* CH: генератор стоял */
    uint8_t sec = bcd((uint8_t)(r[0] & 0x7F));
    uint8_t min = bcd(r[1]);
    uint8_t hour;
    if (r[2] & 0x40) {                                  /* 12-часовой режим */
        uint8_t h12 = bcd((uint8_t)(r[2] & 0x1F));
        if (h12 < 1 || h12 > 12) return 0;
        hour = (uint8_t)(h12 % 12 + ((r[2] & 0x20) ? 12 : 0));
    } else {
        hour = bcd((uint8_t)(r[2] & 0x3F));
    }
    uint8_t day = bcd(r[4]);
    uint8_t mon = bcd(r[5]);
    uint8_t year = bcd(r[6]);
    if (sec > 59 || min > 59 || hour > 23 || day < 1 || day > 31 ||
        mon < 1 || mon > 12 || year > 99) return 0;

    /* 2000 — високосный; високосных лет до года y: (y + 3) / 4 */
    uint32_t days = (uint32_t)year * 365u + (uint32_t)(year + 3u) / 4u +
                    DAYS_BEFORE[mon - 1] + ((mon > 2 && year % 4 == 0) ? 1u : 0u) + (day - 1u);
    *out = days * 86400u + (uint32_t)hour * 3600u + (uint32_t)min * 60u + sec;
    return 1;
}

void ds1307_start_regs(uint8_t r[7])
{
    r[0] = 0x00;                    /* 00 с, CH = 0 — генератор идёт */
    r[1] = 0x00;
    r[2] = 0x00;                    /* 24-часовой режим, 0 ч */
    r[3] = 0x07;                    /* 2000-01-01 — суббота */
    r[4] = 0x01;
    r[5] = 0x01;
    r[6] = 0x00;
}

static uint8_t checksum(const uint8_t *b)
{
    uint8_t s = 0;
    for (uint8_t i = 0; i < DS1307_RECORD_LEN - 1; i++) s = (uint8_t)(s + b[i]);
    return (uint8_t)(s ^ 0xA5u);
}

void ds1307_record_pack(uint8_t out[DS1307_RECORD_LEN], uint8_t unlocked, uint32_t alive_s)
{
    out[0] = 'E';
    out[1] = 'V';
    out[2] = unlocked ? 1u : 0u;
    out[3] = (uint8_t)alive_s;
    out[4] = (uint8_t)(alive_s >> 8);
    out[5] = (uint8_t)(alive_s >> 16);
    out[6] = (uint8_t)(alive_s >> 24);
    out[7] = checksum(out);
}

uint8_t ds1307_record_unpack(const uint8_t in[DS1307_RECORD_LEN], uint8_t *unlocked, uint32_t *alive_s)
{
    if (in[0] != 'E' || in[1] != 'V' || in[2] > 1 || in[7] != checksum(in)) return 0;
    *unlocked = in[2];
    *alive_s = (uint32_t)in[3] | ((uint32_t)in[4] << 8) | ((uint32_t)in[5] << 16) | ((uint32_t)in[6] << 24);
    return 1;
}
