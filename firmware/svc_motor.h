/**
 * @file svc_motor.h
 * @brief Выходы двух драйверов колёс: ШИМ и биты DIR/STOP/BRAKE в 74HC595
 *
 * Модуль — единственный, кто пишет в 595 и в ШИМ колёс. Что именно
 * выставить, решает супервизор движения (app_control): «безопасно» или
 * «ехать». Правила (ADR-0028):
 *   - при старте ШИМ-выводы в уровне нулевого газа, в 595 шаблон 0x00:
 *     оба драйвера в STOP, BRAKE снят, DIR низкий, EN руля выключены;
 *   - пока машина стоит, драйверы в STOP. 595 сохраняет выходы через
 *     сброс MCU, поэтому сброс на стоянке газа не даёт (AUDIT H-1);
 *   - при включении сначала разрешение драйвера, потом ШИМ;
 *     при выключении — наоборот;
 *   - 595 переписывается каждый такт: помеха на линии защёлки не держится.
 *
 * Смена направления на ходу и BRAKE — заход 2 (ТЗ §6.1, AUDIT S-6).
 * Все значения ШИМ — нормализованные 0–1023, к TOP таймера масштабируются
 * при записи в HAL.
 */
#pragma once
#include <stdint.h>

typedef enum {
    MOTOR_LEFT  = 0,
    MOTOR_RIGHT = 1,
    MOTOR_COUNT = 2
} motor_id_t;

/** Что выставлено на драйверах колёс */
typedef enum {
    MOTOR_OUT_SAFE  = 0,   /**< оба STOP, BRAKE снят, ШИМ 0; либо биты стенда */
    MOTOR_OUT_DRIVE = 1    /**< драйверы разрешены, направление «вперёд» */
} motor_out_t;

/**
 * @brief Безопасные выходы до чтения настроек
 *
 * D9, D10 и D6 — выходы в уровне нулевого газа (BOARD_PWM_SAFE_HIGH),
 * в 595 записан шаблон 0x00. Вызывается первым делом в setup():
 * каждая миллисекунда в Hi-Z — это полный газ на нынешней плате.
 */
void svc_motor_safe_init(void);

/** Настройка Timer1 PWM по частоте профиля Eco. После svc_motor_safe_init(). */
void svc_motor_init(void);

/**
 * @brief Выставить выходы за такт управления (100 Гц)
 * @param out             SAFE или DRIVE
 * @param pwm_normalized  0–1023; при SAFE игнорируется, ШИМ всегда 0
 */
void svc_motor_apply(motor_out_t out, uint16_t pwm_normalized);

/**
 * @brief Шаблон 595 «ехать вперёд»
 * STOP обоих колёс снят, DIR — по настройке motor_fwd_dir_high,
 * BRAKE и EN руля выключены.
 */
uint8_t svc_motor_drive_pattern(void);

/**
 * @brief Режим стенда: произвольные биты 595 в безопасном состоянии
 *
 * Только для замеров (HARDWARE_BRINGUP A-2, M1). Разрешает супервизор:
 * при защёлкнутом E-STOP и на стоянке. Действует, пока выходы SAFE;
 * первый же такт DRIVE режим снимает.
 * @param enable 1 — включить с битами bits, 0 — выключить
 */
void svc_motor_bench(uint8_t enable, uint8_t bits);

/** @return 1, если режим стенда включён */
uint8_t svc_motor_bench_active(void);

/** Получить фактический PWM (нормализованный 0–1023) */
uint16_t svc_motor_get_pwm(motor_id_t id);

/** Текущая частота ШИМ (Гц) */
uint16_t svc_motor_get_frequency(void);
