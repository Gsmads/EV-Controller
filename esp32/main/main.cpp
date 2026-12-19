/**
 * @file main.cpp
 * @brief Прошивка Блока 1 (ESP32, KC868-A6): запуск (ADR-0046, ADR-0047)
 *
 * Порядок важен:
 *   1. NVS — в ней сети WiFi и пароль точки доступа;
 *   2. мост и линия к Nano — LINK_STATUS уходит, даже если WiFi не поднялся;
 *      дисплей — сразу за мостом: снимок состояния берёт у него (ADR-0054);
 *   3. WiFi — стек TCP/IP включается здесь, сам перебор сетей идёт в своей задаче;
 *   4. серверы — после стека TCP/IP;
 *   5. прошивка только что обновлена по WiFi — через 30 с без сбоя она
 *      годная, иначе загрузчик вернёт прежнюю (ADR-0050).
 */
#include "ev_bridge.h"
#include "wifi_mgr.h"
#include "web_server.h"
#include "ota.h"
#include "display.h"

#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_idf_version.h"

extern "C" void app_main(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);
    ESP_LOGI("ev", "Блок 1 EV Controller, ESP-IDF %s", esp_get_idf_version());

    ev_bridge_start();
    display_start();
    wifi_mgr_start();
    web_server_start();
    ota_confirm_later();
}
