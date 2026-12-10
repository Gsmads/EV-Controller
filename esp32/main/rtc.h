/**
 * @file rtc.h
 * @brief Часы DS1307 на I2C: время простоя машины (ADR-0048 п. 5)
 *
 * Преобразования и запись о включении — esp32/core/ds1307 (проверены на
 * компьютере); здесь только обмен по I2C. Часы ходят от батарейки на
 * разъёме P1 платы KC868-A6.
 */
#pragma once
#include <stdint.h>

typedef enum {
    RTC_NO_ANSWER = 0,   /**< часы не отвечают на I2C */
    RTC_RUNNING,         /**< время верное, часы шли всё время */
    RTC_RESTARTED        /**< часы стояли (батарейка села, первое включение):
                              запущены с нуля, время простоя неизвестно */
} rtc_state_t;

/**
 * @brief Прочитать время. Часы стояли — запустить с нуля.
 * @param now_s Секунды от 2000-01-01 по этим часам; RTC_RESTARTED — 0
 * @return rtc_state_t
 */
uint8_t rtc_now(uint32_t *now_s);

/** @return 1 — запись о прошлом включении прочитана и цела */
uint8_t rtc_record_read(uint8_t *unlocked, uint32_t *alive_s);

/** @brief Отметиться: разрешён ли запуск и сейчас по часам. @return 1 — записано */
uint8_t rtc_record_write(uint8_t unlocked, uint32_t alive_s);
