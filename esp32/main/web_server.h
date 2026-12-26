/**
 * @file web_server.h
 * @brief Веб на порту 80 и WebSocket на порту 8765 — как у моста
 *
 * Веб (tools/gui/static) открывается с ESP32 так же, как с моста на
 * компьютере: страница по HTTP, а данные — WebSocket на порту 8765 того же
 * адреса (js/app.js). Поэтому веб работает с ESP32 без правок.
 *
 * Страница /wifi и /api/wifi — настройки WiFi машины (ADR-0058).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

/** @brief Запустить оба сервера */
void web_server_start(void);

/**
 * @brief Отправить JSON вкладке client
 *
 * Вызывает задача моста; отправляет задача сервера WebSocket, поэтому данные
 * копируются. Никто никого не ждёт (AUDIT W-22): телеметрию отставшая вкладка
 * пропускает, а если до неё не дошёл ответ — соединение закрывается, и она
 * подключается заново.
 */
void web_ws_send(uint8_t client, const char *json, size_t len);
