/**
 * @file svc_link.cpp
 * @brief Решение по потере связи с пультом и уходу телефона (ADR-0006)
 */
#include "svc_link.h"
#include "cfg_settings.h"
#include "hal_system.h"

static link_peer_t peer;
static uint32_t    last_frame_ms;
static uint8_t     remote;          /* по последнему LINK_STATUS */
static uint8_t     remote_was;      /* телефон был подключён — уход возможен */
static uint8_t     remote_gone;     /* событие «телефон ушёл» длится */
static uint8_t     remote_edge;     /* переход «ушёл» ещё не обработан */
static uint8_t     lost_edge;       /* переход «пульт замолчал» ещё не обработан */

void svc_link_init(void)
{
    peer          = LINK_PEER_NEVER;
    last_frame_ms = hal_system_millis();
    remote = remote_was = remote_gone = remote_edge = lost_edge = 0;
}

void svc_link_frame(void)
{
    last_frame_ms = hal_system_millis();
    if (peer == LINK_PEER_LOST) peer = LINK_PEER_ALIVE;
}

void svc_link_status(uint8_t flags)
{
    if (peer == LINK_PEER_NEVER) peer = LINK_PEER_ALIVE;   /* пульт объявился */
    uint8_t now = (flags & LINK_STATUS_REMOTE) ? 1 : 0;
    if (now) {
        remote_was  = 1;
        remote_gone = 0;                 /* вернулся — событие кончилось */
    } else if (remote && remote_was) {
        remote_gone = 1;
        remote_edge = 1;
    }
    remote = now;
}

/** Действия политики: однократное — на переходе, длительные — пока событие длится. */
static uint8_t policy_acts(uint8_t policy, uint8_t edge)
{
    switch (policy) {
        case LINK_POLICY_RELEASE_VIRTUAL: return edge ? LINK_ACT_RELEASE_VIRTUAL : 0;
        case LINK_POLICY_LIMIT_ECO:       return LINK_ACT_LIMIT_ECO;
        case LINK_POLICY_STOP:            return LINK_ACT_HOLD_STOP;
        default:                          return 0;   /* IGNORE */
    }
}

uint8_t svc_link_update(void)
{
    const settings_t *s = cfg_settings_get();

    if (peer == LINK_PEER_ALIVE &&
        (uint32_t)(hal_system_millis() - last_frame_ms) > s->uart_timeout_ms) {
        peer = LINK_PEER_LOST;
        lost_edge = 1;
    }

    uint8_t acts = 0;
    if (peer == LINK_PEER_LOST) {
        acts |= policy_acts(s->link_lost_policy, lost_edge);
        lost_edge = 0;
    }
    if (remote_gone) {
        acts |= policy_acts(s->remote_lost_policy, remote_edge);
        remote_edge = 0;
    }
    return acts;
}

link_peer_t svc_link_peer(void)
{
    return peer;
}

uint8_t svc_link_remote(void)
{
    return remote;
}
