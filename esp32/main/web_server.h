/**
 * @file web_server.h
 * @brief Веб на порту 80 и WebSocket на порту 8765 — как у моста
 *
 * Веб (tools/gui/static) открывается с ESP32 так же, как с моста на
 * компьютере: страница по HTTP, а данные — WebSocket на порту 8765 того же
 * адреса (js/app.js). Поэтому веб работает с ESP32 без правок.
 *
 * Страница /wifi и /api/wifi — настройки WiFi машины (ADR-0047 E6).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

/** @brief Запустить оба сервера */
void web_server_start(void);

/**
 * @brief Отправить JSON вкладке client
 *
 * Вызывает задача моста. Отправку выполняет задача сервера WebSocket
 * (httpd_queue_work), поэтому данные копируются в свободный буфер;
 * свободного нет — сообщение теряется и считается.
 */
void web_ws_send(uint8_t client, const char *json, size_t len);
