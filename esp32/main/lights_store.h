/**
 * @file lights_store.h
 * @brief Настройки света во флеше (NVS, пространство "lights"; ADR-0049)
 */
#pragma once
#include "lights.h"

/** @brief Прочитать; нет, другой версии или не проходят проверку — умолчания */
void lights_store_load(lights_cfg_t *c);

/** @brief Записать (уже проверенные). @return 1 — записано */
uint8_t lights_store_save(const lights_cfg_t *c);
