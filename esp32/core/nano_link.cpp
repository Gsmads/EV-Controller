/**
 * @file nano_link.cpp
 * @brief Связь ESP32 с Nano по контракту (ESP32_CONTRACT §3–4, ADR-0046)
 */
#include "nano_link.h"
#include "nano_frame.h"

#include <string.h>

static void send_frame(nano_link_t *l, uint8_t cmd, const uint8_t *payload, uint8_t len)
{
    uint8_t frame[PROTO_MAX_FRAME];
    uint16_t n = nano_frame_build(cmd, payload, len, frame, sizeof(frame));
    if (n > 0 && l->send) l->send(frame, n, l->ctx);
}

static void send_status(nano_link_t *l, uint32_t now_ms)
{
    uint8_t flags = l->remote ? 0x01u : 0x00u;
    send_frame(l, CMD_LINK_STATUS, &flags, 1);
    l->last_status_ms = now_ms;
    l->status_sent = 1;
}

static void send_estop(nano_link_t *l, uint32_t now_ms)
{
    send_frame(l, CMD_EMERGENCY_STOP, 0, 0);
    if (l->estop_tries < 0xFFFFu) l->estop_tries++;
    l->estop_last_ms = now_ms;
}

/** Команды, которые нельзя слать вслепую, пока телеметрия не читается: они
    двигают колёса, снимают E-STOP или пишут настройки по смещениям, которые
    в прошивке другой версии могут быть другими. Тот же список у моста
    (server.py BLIND_REFUSED_COMMANDS). E-STOP и тормоз — пересылаются. */
static uint8_t blind_refused(uint8_t cmd)
{
    return cmd == CMD_SET_GAS_VIRTUAL || cmd == CMD_BENCH_OUTPUTS ||
           cmd == CMD_ESTOP_RELEASE   || cmd == CMD_SET_PARAM ||
           cmd == CMD_UNLOCK;                       /* ADR-0048: разрешает ехать */
}

void nano_link_init(nano_link_t *l, nano_send_fn send, void *ctx)
{
    memset(l, 0, sizeof(*l));
    l->send = send;
    l->ctx = ctx;
    l->state = NANO_LINK_NEVER;
    l->tlm_state = NANO_TLM_NONE;
}

void nano_link_set_remote(nano_link_t *l, uint8_t connected, uint32_t now_ms)
{
    connected = connected ? 1u : 0u;
    if (connected == l->remote && l->status_sent) return;
    l->remote = connected;
    send_status(l, now_ms);           /* сразу, не дожидаясь периода (§3.8) */
}

void nano_link_tick(nano_link_t *l, uint32_t now_ms)
{
    if (!l->status_sent || (uint32_t)(now_ms - l->last_status_ms) >= NANO_LINK_STATUS_MS) {
        send_status(l, now_ms);
    }

    if (l->state == NANO_LINK_ALIVE &&
        (uint32_t)(now_ms - l->last_rx_ms) >= NANO_LINK_LOST_MS) {
        l->state = NANO_LINK_LOST;
    }

    if (l->estop_pending) {
        uint32_t every = (l->estop_tries < NANO_ESTOP_FAST_TRIES) ? NANO_ESTOP_FAST_MS
                                                                   : NANO_ESTOP_SLOW_MS;
        if ((uint32_t)(now_ms - l->estop_last_ms) >= every) send_estop(l, now_ms);
    }
}

void nano_link_on_packet(nano_link_t *l, const uint8_t *pkt, uint8_t len, uint32_t now_ms)
{
    if (len == 0) return;
    l->last_rx_ms = now_ms;
    l->state = NANO_LINK_ALIVE;

    const uint8_t *payload = pkt + 1;
    uint8_t plen = (uint8_t)(len - 1);

    switch (pkt[0]) {
    case RSP_TELEMETRY:
        /* Другая версия или кадр короче 5.0 — не разбирать: поля стоят на
           других местах, и чужие числа выглядели бы правдой (§3.9). Кадр
           5.0–5.2 без полей руля — разбирать: новые поля дописаны в конец
           (ADR-0053). Место полей, которых в кадре нет, — метки, а не
           остаток прежнего кадра; что их нет, видно по длине. */
        l->tlm_major = (plen > 0) ? payload[0] : 0;
        if (plen >= TLM_V5_MIN_SIZE && payload[0] == PROTO_VERSION_MAJOR) {
            uint8_t n = (plen < sizeof(telemetry_packet_t)) ? plen
                                                              : (uint8_t)sizeof(telemetry_packet_t);
            memcpy(&l->tlm, payload, n);
            if (n < sizeof(telemetry_packet_t)) {
                l->tlm.steer_force = TLM_STEER_NO_DATA;
                l->tlm.steer_pos = 0;
            }
            l->tlm_len = n;
            l->tlm_state = NANO_TLM_OK;
            if (l->estop_pending && (l->tlm.faults & NANO_FAULT_ESTOP)) l->estop_pending = 0;
        } else {
            l->tlm_state = NANO_TLM_OTHER_VERSION;
        }
        break;
    case RSP_ACK:
        if (plen >= 1 && payload[0] == CMD_EMERGENCY_STOP) l->estop_pending = 0;
        break;
    default:
        break;
    }
}

void nano_link_estop(nano_link_t *l, uint32_t now_ms)
{
    if (!l->estop_pending) {
        l->estop_pending = 1;
        l->estop_tries = 0;
    }
    send_estop(l, now_ms);
}

uint8_t nano_link_send(nano_link_t *l, uint8_t cmd, const uint8_t *payload, uint8_t len)
{
    if (len > PROTO_MAX_PAYLOAD) return NANO_SEND_BAD;
    if (l->tlm_state == NANO_TLM_OTHER_VERSION && blind_refused(cmd)) return NANO_SEND_BLIND;
    send_frame(l, cmd, payload, len);
    return NANO_SEND_OK;
}

uint8_t nano_link_state(const nano_link_t *l)            { return l->state; }
uint8_t nano_link_telemetry_state(const nano_link_t *l)  { return l->tlm_state; }
uint8_t nano_link_telemetry_major(const nano_link_t *l)  { return l->tlm_major; }
uint8_t nano_link_telemetry_len(const nano_link_t *l)
{
    return (l->tlm_state == NANO_TLM_OK) ? l->tlm_len : 0;
}
uint8_t nano_link_estop_pending(const nano_link_t *l)    { return l->estop_pending; }

const telemetry_packet_t *nano_link_telemetry(const nano_link_t *l)
{
    return (l->tlm_state == NANO_TLM_OK) ? &l->tlm : 0;
}
