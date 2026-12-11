/**
 * @file ota.h
 * @brief Обновление прошивки ESP32 по WiFi (ТЗ §3.2, ADR-0050)
 *
 * Страница /update: файл ev_block1.bin и PIN разрешения запуска. Только на
 * стоянке. Новая прошивка пишется во второй слот (ota_0 / ota_1) и
 * запускается после перезапуска; пока она не проработала 30 с, загрузчик
 * считает её непроверенной и при сбое вернёт прежнюю
 * (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).
 */
#pragma once
#include "esp_http_server.h"

/** @brief GET /api/ota: какая прошивка работает, из какого слота, проверена ли */
esp_err_t ota_http_get(httpd_req_t *req);

/** @brief POST /api/ota: тело — файл прошивки, заголовок X-PIN — PIN разрешения запуска */
esp_err_t ota_http_post(httpd_req_t *req);

/** @brief После запуска: прошивка новая — через 30 с без сбоя отметить годной */
void ota_confirm_later(void);
