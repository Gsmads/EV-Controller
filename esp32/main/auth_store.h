/**
 * @file auth_store.h
 * @brief PIN, метки доверенных устройств и «минуты прощения» во флеше (NVS)
 *
 * PIN свой у каждой машины: при первом включении — случайные 6 цифр,
 * печатаются в консоль USB при каждом запуске, меняются на странице /wifi
 * (ADR-0048).
 */
#pragma once
#include <stdint.h>
#include "start_auth.h"

/** @brief Прочитать хранилище; PIN не задан — создать случайный и записать */
void auth_store_load(auth_store_t *s);

/** @brief Записать хранилище (после start_auth_t.dirty). @return 1 — записано */
uint8_t auth_store_save(const auth_store_t *s);

/** @return Минут простоя без нового разрешения; не задано или испорчено — AUTH_GRACE_MIN_DEFAULT */
uint16_t auth_grace_minutes(void);

/**
 * @brief Задать минуты прощения: 0 — разрешение при каждом включении
 * @return 1 — записано; 0 — больше AUTH_GRACE_MIN_MAX или флеш не принял
 */
uint8_t auth_set_grace_minutes(uint16_t m);
