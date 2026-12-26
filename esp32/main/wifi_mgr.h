/**
 * @file wifi_mgr.h
 * @brief WiFi машины: своя точка доступа всегда, домашняя сеть — в дополнение
 *        (ADR-0058; прежде — ADR-0047 E6)
 *
 * Точка доступа включена, пока включена машина: телефон подключается к ней
 * напрямую, что бы ни было с домашней сетью (меняет E6: прежде — только без
 * неё). Имя EV-Car-XXXX (по MAC),
 * пароль свой у каждой машины (ТЗ §8): при первом включении — случайный,
 * хранится в NVS, печатается в консоль USB при каждом запуске, меняется на
 * странице /wifi.
 *
 * Домашняя сеть — из сохранённых (до WIFI_SAVED_MAX) по очереди. Когда её
 * искать и когда подождать, решает esp32/core/wifi_plan. Новая сеть
 * действует сразу, без перезапуска.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define WIFI_SAVED_MAX       4

/** @brief Включить стек TCP/IP и WiFi. Возвращается сразу: подключается своя задача. */
void wifi_mgr_start(void);

/**
 * @brief Состояние для страницы /wifi: JSON web_json_wifi()
 * @param from_ap 1 — спрашивает устройство на точке доступа машины
 * @param cap     WEB_WIFI_JSON_MAX хватает на самый длинный ответ
 * @return Длина; 0 — не поместилось
 */
size_t wifi_mgr_status_json(uint8_t from_ap, char *out, size_t cap);

/**
 * @brief Адрес машины — для дисплея (ADR-0054)
 * @param ip  Адрес в домашней сети; её нет — адрес точки доступа «192.168.4.1»;
 *            WiFi ещё не включился — пустая строка
 * @param cap Размер ip: хватает 16
 * @return 0 — WiFi ещё не включился, 1 — домашняя сеть, 2 — только своя точка доступа
 */
int wifi_mgr_addr(char *ip, size_t cap);

/** @brief Свой ли это адрес у точки доступа машины: порядок байт — как в lwIP */
bool wifi_mgr_is_ap_addr(uint32_t ip);

/** @brief На точке доступа ли машины устройство с этим адресом: порядок байт — как в lwIP */
bool wifi_mgr_on_ap(uint32_t ip);

/** @brief Запомнить сеть первой в списке и подключиться к ней */
esp_err_t wifi_mgr_save_network(const char *ssid, const char *pass);

/** @brief Забыть все сети: остаётся своя точка доступа */
esp_err_t wifi_mgr_forget_all(void);

/** @brief Искать домашнюю сеть сейчас, не ждать конца паузы */
void wifi_mgr_retry(void);

/** @brief Новый пароль точки доступа (8–63 знака); применится после перезапуска */
esp_err_t wifi_mgr_set_ap_password(const char *pass);
