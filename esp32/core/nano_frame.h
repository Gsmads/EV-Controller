/**
 * @file nano_frame.h
 * @brief Кадры линии с Nano: сборка команды и разбор входящего потока
 *
 * Сторона ESP32 (ADR-0046). Формат — docs/PROTOCOL.md, ADR-0024, ADR-0032:
 *   0x00 | COBS( CMD | PAYLOAD | CRC16_L | CRC16_H ) | 0x00
 * Ведущий разделитель обязателен: он закрывает обрывок, оставшийся от
 * потерянных байт, и следующий кадр не пропадает.
 *
 * Разбор — тот же, что у моста (tools/gui/server.py, PacketParser): копить
 * до разделителя; единица не длиннее закодированного кадра — пробовать как
 * кадр; не вышло, а байты печатные — это строка отладки Nano; иначе мусор.
 * Кодирование и CRC — общий код с прошивкой Nano (firmware/util_cobs,
 * firmware/util_crc): правило кадра одно на обе стороны линии.
 *
 * Платформонезависимо: ни часов, ни UART здесь нет.
 */
#pragma once
#include <stdint.h>
#include "app_protocol.h"   /* PROTO_MAX_PAYLOAD, PROTO_MAX_PACKET, PROTO_MAX_FRAME */

/** Самая длинная строка отладки, которая сохраняется целиком; длиннее —
    обрезается с пометкой overflow. Заставка Nano при старте — около 180
    байт (AUDIT T-13), строка отладки — 42. */
#define NANO_TEXT_MAX  128

/**
 * @brief Собрать кадр команды
 *
 * @param cmd     Код команды (CMD_*)
 * @param payload Данные, может быть NULL при len = 0
 * @param len     Длина данных, не больше PROTO_MAX_PAYLOAD
 * @param out     Куда писать кадр
 * @param cap     Ёмкость out; хватает PROTO_MAX_FRAME
 * @return Длина кадра; 0 — данные длиннее PROTO_MAX_PAYLOAD или out мал
 */
uint16_t nano_frame_build(uint8_t cmd, const uint8_t *payload, uint8_t len,
                          uint8_t *out, uint16_t cap);

/** Что дал очередной байт потока */
typedef enum {
    NANO_RX_NOTHING = 0,  /**< единица не закончена, пустая или мусор */
    NANO_RX_PACKET,       /**< годный пакет: nano_rx_t.packet, packet_len */
    NANO_RX_TEXT          /**< строка отладки Nano: nano_rx_t.unit, text_len */
} nano_rx_kind_t;

/** Разборщик входящего потока. Счётчики не обнуляются сами. */
typedef struct {
    uint8_t  unit[NANO_TEXT_MAX];       /**< копится до разделителя */
    uint16_t len;                       /**< сколько байт единицы пришло, и сверх буфера */
    uint8_t  packet[PROTO_MAX_PACKET];  /**< пакет без CRC: CMD | PAYLOAD */
    uint8_t  packet_len;                /**< длина пакета, CMD входит */
    uint8_t  text_len;                  /**< длина строки в unit */
    uint8_t  text_cut;                  /**< строка длиннее NANO_TEXT_MAX и обрезана */
    uint32_t packets;                   /**< годных пакетов */
    uint32_t crc_errors;                /**< разобранных кадров с неверной CRC */
    uint32_t junk;                      /**< единиц, которые не кадр и не текст */
} nano_rx_t;

/** @brief Начальное состояние: буфер пуст, счётчики ноль */
void nano_rx_init(nano_rx_t *rx);

/**
 * @brief Скормить байт из линии
 *
 * Частота вызова: на каждый принятый байт.
 *
 * @param rx   Разборщик
 * @param byte Байт
 * @return Что закончилось на этом байте. Пакет и текст лежат в rx до
 *         следующего вызова.
 */
nano_rx_kind_t nano_rx_feed(nano_rx_t *rx, uint8_t byte);
