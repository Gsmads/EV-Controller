/**
 * @file ev_bridge.h
 * @brief Задача моста: одна задача владеет web_bridge_t, остальные шлют ей события
 *
 * Ядро моста (esp32/core/web_bridge) не потокобезопасно и не должно им
 * быть: приём UART, сервер WebSocket и такт времени живут в разных
 * задачах, поэтому всё сходится в одну очередь. Порядок событий
 * сохраняется: подключение вкладки всегда раньше её сообщений и закрытия.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

/** @brief Создать очередь и задачу моста, включить UART к Nano */
void ev_bridge_start(void);

/** @brief Байты из линии Nano. Вызывает задача приёма UART. */
void ev_bridge_nano_bytes(const uint8_t *data, size_t len);

/** @brief Вкладка подключилась на месте client (0…CTL_MAX_CLIENTS−1) */
void ev_bridge_client_open(uint8_t client);

/** @brief Вкладка отключилась */
void ev_bridge_client_close(uint8_t client);

/**
 * @brief Текстовое сообщение вкладки
 * @return 0 — длиннее, чем помещается в событие, не принято
 */
int ev_bridge_client_text(uint8_t client, const char *text, size_t len);

/** @brief Машина едет: свежая телеметрия, и в ней нет признака стоянки */
int ev_bridge_moving(void);
