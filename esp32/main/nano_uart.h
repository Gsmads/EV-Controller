/**
 * @file nano_uart.h
 * @brief Линия к Nano: RS232 платы KC868-A6 — SP3232 и разъём DB9 (ADR-0056)
 *
 * У Nano — адаптер на MAX213 (HARDWARE_BRINGUP П-14). Оба трансивера по
 * паспорту гарантируют 120 кбит/с, отсюда 100000 бод. Прежняя временная
 * линия UART TTL на колодке P6 (ADR-0047) больше не используется.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define NANO_UART_BAUD  100000u   /**< ADR-0056, как у прошивки Nano */

/**
 * @brief Включить UART и задачу приёма
 *
 * Принятые байты уходят в ev_bridge_nano_bytes(). Вызывать после
 * ev_bridge_start: очередь моста должна существовать.
 */
void nano_uart_start(void);

/** @brief Записать кадр в линию. Можно из любой задачи. */
void nano_uart_write(const uint8_t *data, size_t len);
