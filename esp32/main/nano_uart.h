/**
 * @file nano_uart.h
 * @brief Линия к Nano: UART1 на колодке P6 платы KC868-A6 (ADR-0047)
 *
 * Пока нет полнодуплексного модуля RS485 — UART TTL через преобразователь
 * уровней 3,3 ↔ 5 В (docs/ESP32_FIRMWARE.md §2.1, HARDWARE_BRINGUP П-10).
 * Модуль RS485 потом встанет на те же выводы, этот файл не изменится.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define NANO_UART_BAUD  250000u   /**< ADR-0015, как у прошивки Nano */

/**
 * @brief Включить UART и задачу приёма
 *
 * Принятые байты уходят в ev_bridge_nano_bytes(). Вызывать после
 * ev_bridge_start: очередь моста должна существовать.
 */
void nano_uart_start(void);

/** @brief Записать кадр в линию. Можно из любой задачи. */
void nano_uart_write(const uint8_t *data, size_t len);
