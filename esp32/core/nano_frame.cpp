/**
 * @file nano_frame.cpp
 * @brief Кадры линии с Nano: сборка и разбор (ADR-0024, ADR-0032, ADR-0046)
 */
#include "nano_frame.h"
#include "util_cobs.h"
#include "util_crc.h"

#include <string.h>

/* Единица не длиннее закодированного пакета пробуется как кадр, длиннее —
   только как текст. Так же решают мост и Nano. Кадр предельной длины —
   ровно PROTO_MAX_ENCODED байт, и это кадр (AUDIT W-12). */
#define UNIT_FRAME_MAX  PROTO_MAX_ENCODED

uint16_t nano_frame_build(uint8_t cmd, const uint8_t *payload, uint8_t len,
                          uint8_t *out, uint16_t cap)
{
    if (len > PROTO_MAX_PAYLOAD || out == 0 || (len > 0 && payload == 0)) return 0;

    uint8_t pkt[PROTO_MAX_PACKET];
    pkt[0] = cmd;
    if (len > 0) memcpy(&pkt[1], payload, len);
    uint16_t crc = util_crc16(pkt, (uint16_t)(1 + len));
    pkt[1 + len] = (uint8_t)(crc & 0xFF);
    pkt[2 + len] = (uint8_t)(crc >> 8);

    if (cap < 2) return 0;
    out[0] = PROTO_DELIMITER;
    int16_t n = util_cobs_encode(pkt, (uint8_t)(3 + len), &out[1], (uint16_t)(cap - 2));
    if (n < 0) return 0;
    out[1 + n] = PROTO_DELIMITER;
    return (uint16_t)(n + 2);
}

void nano_rx_init(nano_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));
}

/** Печатный байт строки отладки: как у моста — ASCII 32…126, табуляция, перевод строки */
static uint8_t printable(uint8_t c)
{
    return (c >= 32 && c < 127) || c == 9 || c == 10 || c == 13;
}

nano_rx_kind_t nano_rx_feed(nano_rx_t *rx, uint8_t byte)
{
    if (byte != PROTO_DELIMITER) {
        if (rx->len < NANO_TEXT_MAX) rx->unit[rx->len] = byte;
        if (rx->len < 0xFFFFu) rx->len++;
        return NANO_RX_NOTHING;
    }

    /* Разделитель: единица закончена */
    uint16_t n = rx->len;
    rx->len = 0;
    if (n == 0) return NANO_RX_NOTHING;           /* два разделителя подряд */

    if (n <= UNIT_FRAME_MAX) {
        uint8_t dec[UNIT_FRAME_MAX];
        int16_t d = util_cobs_decode(rx->unit, (uint8_t)n, dec, sizeof(dec));
        if (d >= 3) {
            uint16_t crc_rx = (uint16_t)dec[d - 2] | ((uint16_t)dec[d - 1] << 8);
            if (util_crc16(dec, (uint16_t)(d - 2)) == crc_rx) {
                rx->packet_len = (uint8_t)(d - 2);
                memcpy(rx->packet, dec, rx->packet_len);
                rx->packets++;
                return NANO_RX_PACKET;
            }
            /* Кадр разобрался, но испорчен: не текст, а потерянный кадр */
            rx->crc_errors++;
            return NANO_RX_NOTHING;
        }
    }

    /* Не кадр. Печатное — строка отладки Nano, её надо показать, а не
       проглотить; остальное — мусор, его считает счётчик. */
    uint16_t kept = (n < NANO_TEXT_MAX) ? n : NANO_TEXT_MAX;
    for (uint16_t i = 0; i < kept; i++) {
        if (!printable(rx->unit[i])) {
            rx->junk++;
            return NANO_RX_NOTHING;
        }
    }
    rx->text_len = (uint8_t)kept;
    rx->text_cut = (n > NANO_TEXT_MAX) ? 1 : 0;
    return NANO_RX_TEXT;
}
