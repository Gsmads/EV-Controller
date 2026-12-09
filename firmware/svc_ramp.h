/**
 * @file svc_ramp.h
 * @brief Генератор рампы разгона/торможения
 *
 * Плавно изменяет PWM от текущего к целевому значению.
 * Скорости разгона/торможения берёт из drive_profile_t.
 * Использует целочисленный аккумулятор (util_math) для точных дробных шагов.
 */
#pragma once
#include <stdint.h>
#include "cfg_settings.h"

/**
 * Наибольший шаг времени для роста ШИМ, мс: два номинальных такта.
 * Снижение идёт за всё прошедшее время — догнать после задержки цикла
 * безопасно, это спад тяги. Рост после задержки ограничен: иначе цикл,
 * замерший на полсекунды, отдал бы весь разгон за полсекунды одним
 * скачком (ADR-0037).
 */
#define SVC_RAMP_DT_UP_MAX_MS  20u

/**
 * @brief Инициализация рампы: ШИМ ноль, остаток пуст
 */
void svc_ramp_init(void);

/**
 * @brief Обновление: вычислить новый PWM
 *
 * Темпы профиля — единицы ШИМ в секунду реального времени: шаг считается
 * по dt_ms, а не по числу вызовов (AUDIT T-1).
 *
 * Частота вызова: каждый такт управления (номинально 10 мс).
 *
 * @param target_pwm  Целевой PWM (от педали или команды UART)
 * @param brake_value Значение педали тормоза (0–1023)
 * @param profile     Профиль режима вождения (содержит rates)
 * @param dt_ms       Сколько миллисекунд прошло с прошлого вызова
 * @return Новое значение PWM
 */
uint16_t svc_ramp_update(uint16_t target_pwm, uint16_t brake_value,
                         const drive_profile_t *profile, uint16_t dt_ms);

uint16_t svc_ramp_get_current(void);
void     svc_ramp_reset(void);
uint8_t  svc_ramp_is_stopped(void);
uint8_t  svc_ramp_is_at_target(void);
