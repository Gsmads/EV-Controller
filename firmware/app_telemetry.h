/**
 * @file app_telemetry.h
 * @brief Сборка кадра телеметрии v4 из состояния сервисов
 *
 * Раньше кадр собирался в EV_Controller.ino, и ни одно поле не было
 * покрыто тестом. Теперь сборка здесь, а tests/test_app_control.c
 * проверяет поля на сквозных сценариях: E-STOP, рычаг, связь, счётчики.
 *
 * Раскладка кадра и биты полей — в app_protocol.h (telemetry_packet_t,
 * TLM_*); здесь только откуда что берётся.
 *
 * Слой: Application. Платформенного кода нет.
 */
#pragma once
#include "app_protocol.h"

/**
 * @brief Заполнить кадр телеметрии целиком
 *
 * Одна функция на два пути: периодическая отправка (10 Гц) и ответ
 * на GET_TELEMETRY (app_protocol_set_telemetry_source).
 *
 * @param t Кадр; заполняется каждое поле
 */
void app_telemetry_fill(telemetry_packet_t *t);
