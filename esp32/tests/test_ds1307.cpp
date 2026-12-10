/**
 * @file test_ds1307.cpp
 * @brief Часы DS1307: регистры → секунды, запись о включении (ADR-0048)
 *
 * Эталоны секунд посчитаны независимо: Python, datetime(...) − datetime(2000, 1, 1).
 */
#include <stdio.h>
#include <string.h>
#include "ds1307.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%lu got=%lu)\n", msg, (unsigned long)(a), (unsigned long)(b)); fail++; } } while (0)

static uint32_t secs(uint8_t s, uint8_t m, uint8_t h, uint8_t d, uint8_t mo, uint8_t y, uint8_t *ok) {
    const uint8_t r[7] = { s, m, h, 1, d, mo, y };
    uint32_t out = 0xDEADBEEF;
    *ok = ds1307_to_seconds(r, &out);
    return out;
}

void test_seconds(void) {
    printf("--- test_seconds ---\n");
    uint8_t ok;
    ASSERT_EQ(0u, secs(0x00, 0x00, 0x00, 0x01, 0x01, 0x00, &ok), "2000-01-01 00:00:00 — ноль");
    ASSERT_EQ(1, ok, "время верное");
    ASSERT_EQ(5184000u, secs(0x00, 0x00, 0x00, 0x01, 0x03, 0x00, &ok), "2000-03-01: 2000 високосный");
    ASSERT_EQ(31622400u, secs(0x00, 0x00, 0x00, 0x01, 0x01, 0x01, &ok), "2001-01-01: 366 дней");
    ASSERT_EQ(787180110u, secs(0x30, 0x08, 0x21, 0x10, 0x12, 0x24, &ok), "2024-12-10 21:08:30");
    ASSERT_EQ(3155759999u, secs(0x59, 0x59, 0x23, 0x31, 0x12, 0x99, &ok), "2099-12-31 23:59:59 — влезает в 32 бита");
    ASSERT_EQ(1, ok, "верное");
}

void test_12_hour_mode(void) {
    printf("--- test_12_hour_mode ---\n");
    uint8_t ok;
    uint32_t base = secs(0x00, 0x00, 0x00, 0x01, 0x01, 0x00, &ok);
    ASSERT_EQ(base + 21u * 3600u, secs(0x00, 0x00, 0x40 | 0x20 | 0x09, 0x01, 0x01, 0x00, &ok), "9 PM — 21 ч");
    ASSERT_EQ(base, secs(0x00, 0x00, 0x40 | 0x12, 0x01, 0x01, 0x00, &ok), "12 AM — полночь");
    ASSERT_EQ(base + 12u * 3600u, secs(0x00, 0x00, 0x40 | 0x20 | 0x12, 0x01, 0x01, 0x00, &ok), "12 PM — полдень");
}

void test_bad_time(void) {
    printf("--- test_bad_time ---\n");
    uint8_t ok;
    secs(0x80, 0x00, 0x00, 0x01, 0x01, 0x00, &ok);
    ASSERT_EQ(0, ok, "бит CH: генератор стоял — время простоя неизвестно");
    secs(0x5A, 0x00, 0x00, 0x01, 0x01, 0x00, &ok);
    ASSERT_EQ(0, ok, "не BCD");
    secs(0x00, 0x60, 0x00, 0x01, 0x01, 0x00, &ok);
    ASSERT_EQ(0, ok, "60 минут");
    secs(0x00, 0x00, 0x24, 0x01, 0x01, 0x00, &ok);
    ASSERT_EQ(0, ok, "24 часа");
    secs(0x00, 0x00, 0x00, 0x00, 0x01, 0x00, &ok);
    ASSERT_EQ(0, ok, "нулевое число");
    secs(0x00, 0x00, 0x00, 0x01, 0x13, 0x00, &ok);
    ASSERT_EQ(0, ok, "13-й месяц");
    secs(0x00, 0x00, 0x40 | 0x13, 0x01, 0x01, 0x00, &ok);
    ASSERT_EQ(0, ok, "13 часов в 12-часовом режиме");

    uint8_t r[7];
    uint32_t s = 1;
    ds1307_start_regs(r);
    ASSERT_EQ(1, ds1307_to_seconds(r, &s), "запущенные часы читаются");
    ASSERT_EQ(0u, s, "с нуля");
}

void test_record(void) {
    printf("--- test_record ---\n");
    uint8_t b[DS1307_RECORD_LEN];
    uint8_t unlocked = 9;
    uint32_t alive = 0;
    ds1307_record_pack(b, 1, 787180110u);
    ASSERT_EQ(1, ds1307_record_unpack(b, &unlocked, &alive), "запись цела");
    ASSERT_EQ(1, unlocked, "разрешён");
    ASSERT_EQ(787180110u, alive, "отметка");
    for (unsigned i = 0; i < DS1307_RECORD_LEN; i++) {
        uint8_t c[DS1307_RECORD_LEN];
        memcpy(c, b, sizeof(c));
        c[i] ^= 0x10;
        ASSERT_EQ(0, ds1307_record_unpack(c, &unlocked, &alive), "испорченный байт — запись не верна");
    }
    uint8_t empty[DS1307_RECORD_LEN];
    memset(empty, 0, sizeof(empty));
    ASSERT_EQ(0, ds1307_record_unpack(empty, &unlocked, &alive), "пустое ОЗУ — записи нет");
    memset(empty, 0xFF, sizeof(empty));
    ASSERT_EQ(0, ds1307_record_unpack(empty, &unlocked, &alive), "и 0xFF — тоже");
}

int main(void) {
    test_seconds();
    test_12_hour_mode();
    test_bad_time();
    test_record();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
