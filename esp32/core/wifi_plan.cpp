/**
 * @file wifi_plan.cpp
 * @brief Когда подключаться к домашней сети (ADR-0058)
 */
#include "wifi_plan.h"

#include <string.h>

/* Коды драйвера: esp_wifi_types_generic.h, wifi_err_reason_t (ESP-IDF 5.5) */
#define REASON_ASSOC_LEAVE            8u    /* отключились сами или роутер попросил уйти */
#define REASON_4WAY_TIMEOUT           15u
#define REASON_BEACON_TIMEOUT         200u
#define REASON_NO_AP                  201u
#define REASON_AUTH_FAIL              202u
#define REASON_HANDSHAKE_TIMEOUT      204u
#define REASON_NO_AP_SECURITY         210u
#define REASON_NO_AP_AUTHMODE         211u
#define REASON_NO_AP_RSSI             212u

/** Событие о своём же отключении может прийти, когда новая попытка уже началась */
#define ECHO_MS                       1000u

/** Ждать ms, потом пробовать; пробовать нечего — остановиться */
static void wait(wifi_plan_t *p, uint32_t now_ms, uint32_t ms)
{
    p->state = p->stop ? WIFI_PLAN_STOPPED : p->nets ? WIFI_PLAN_PAUSE : WIFI_PLAN_NONE;
    p->since = now_ms;
    p->pause_ms = ms;
    p->joined = 0;
}

/** Причина — у той сети, с которой не вышло: у соседней она другая */
static void note(wifi_plan_t *p, uint8_t fail, uint8_t reason)
{
    p->fail[p->idx] = fail;
    p->reason[p->idx] = reason;
}

/** Попытка сорвалась: та же сеть ещё раз, потом следующая, потом пауза до нового круга */
static void next(wifi_plan_t *p, uint32_t now_ms)
{
    uint32_t pause = WIFI_PLAN_SETTLE_MS;
    if (++p->tries >= WIFI_PLAN_TRIES) {
        p->tries = 0;
        p->idx = (uint8_t)((p->idx + 1u) % p->nets);
        if (p->idx == p->first) {
            p->asked = 0;
            p->round_ms = p->round_ms ? p->round_ms * 2u : WIFI_PLAN_PAUSE_MIN_MS;
            if (p->round_ms > WIFI_PLAN_PAUSE_MAX_MS) p->round_ms = WIFI_PLAN_PAUSE_MAX_MS;
            pause = p->round_ms;
        }
    }
    wait(p, now_ms, pause);
}

/** Новый круг: с последней удачной сети, без накопленной паузы */
static void rewind(wifi_plan_t *p)
{
    p->idx = p->first;
    p->tries = 0;
    p->round_ms = 0;
}

/** Круг по просьбе человека */
static void ask(wifi_plan_t *p, uint32_t now_ms)
{
    rewind(p);
    p->asked = 1;
    p->stop = 0;
    wait(p, now_ms, WIFI_PLAN_SETTLE_MS);
}

void wifi_plan_init(wifi_plan_t *p, uint8_t nets, uint32_t now_ms)
{
    memset(p, 0, sizeof(*p));
    p->nets = nets < WIFI_PLAN_NETS_MAX ? nets : WIFI_PLAN_NETS_MAX;
    wait(p, now_ms, 0);
}

wifi_action_t wifi_plan_tick(wifi_plan_t *p, uint32_t now_ms, uint8_t phones, uint8_t moving)
{
    uint32_t spent = now_ms - p->since;
    switch (p->state) {
    case WIFI_PLAN_CONNECTING:
        if (spent < WIFI_PLAN_TRY_MS) return WIFI_DO_NOTHING;
        note(p, p->joined ? WIFI_FAIL_NO_ADDRESS : WIFI_FAIL_REFUSED, 0);
        next(p, now_ms);
        return WIFI_DO_DISCONNECT;
    case WIFI_PLAN_LEAVING:
        if (spent < p->pause_ms) return WIFI_DO_NOTHING;
        wait(p, now_ms, WIFI_PLAN_SETTLE_MS);
        return WIFI_DO_DISCONNECT;
    case WIFI_PLAN_PAUSE:
    case WIFI_PLAN_HELD:
        if (p->state == WIFI_PLAN_PAUSE && spent < p->pause_ms) return WIFI_DO_NOTHING;
        if (phones && (!p->asked || moving)) { p->state = WIFI_PLAN_HELD; return WIFI_DO_NOTHING; }
        if (p->state == WIFI_PLAN_HELD) rewind(p);
        p->state = WIFI_PLAN_CONNECTING;
        p->since = now_ms;
        return WIFI_DO_CONNECT;
    default:
        return WIFI_DO_NOTHING;
    }
}

void wifi_plan_joined(wifi_plan_t *p)
{
    if (p->state == WIFI_PLAN_CONNECTING) p->joined = 1;
}

void wifi_plan_got_ip(wifi_plan_t *p, uint8_t same_subnet, uint32_t now_ms)
{
    if (p->state != WIFI_PLAN_CONNECTING && p->state != WIFI_PLAN_ONLINE) return;
    p->tries = 0;
    p->asked = 0;
    p->round_ms = 0;
    p->since = now_ms;
    if (same_subnet) {
        note(p, WIFI_FAIL_SAME_SUBNET, 0);
        p->stop = 1;
        p->pause_ms = 0;
        p->state = WIFI_PLAN_LEAVING;
        return;
    }
    note(p, WIFI_FAIL_NONE, 0);
    p->first = p->idx;
    p->state = WIFI_PLAN_ONLINE;
}

void wifi_plan_lost(wifi_plan_t *p, uint8_t reason, uint32_t now_ms)
{
    if (p->state == WIFI_PLAN_CONNECTING) {
        if (reason == REASON_ASSOC_LEAVE && now_ms - p->since < ECHO_MS) return;
        note(p, wifi_fail_of(reason), reason);
        next(p, now_ms);
    } else if (p->state == WIFI_PLAN_ONLINE) {
        note(p, wifi_fail_of(reason), reason);
        if (p->lost < 0xFFFFu) p->lost++;
        wait(p, now_ms, WIFI_PLAN_SETTLE_MS);           /* сразу снова к той же сети */
    }
    /* Иначе — эхо своего отключения */
}

void wifi_plan_set_nets(wifi_plan_t *p, uint8_t nets, uint32_t now_ms)
{
    uint8_t busy = (p->state == WIFI_PLAN_ONLINE || p->state == WIFI_PLAN_CONNECTING);
    p->nets = nets < WIFI_PLAN_NETS_MAX ? nets : WIFI_PLAN_NETS_MAX;
    p->first = 0;
    memset(p->fail, 0, sizeof(p->fail));    /* номера сетей сменились */
    memset(p->reason, 0, sizeof(p->reason));
    ask(p, now_ms);
    if (busy) {
        p->state = WIFI_PLAN_LEAVING;
        p->pause_ms = WIFI_PLAN_LEAVE_MS;
    }
}

void wifi_plan_retry(wifi_plan_t *p, uint32_t now_ms)
{
    if (p->state == WIFI_PLAN_CONNECTING) p->asked = 1;     /* уже идёт: телефон ей больше не помеха */
    else if (p->state == WIFI_PLAN_PAUSE || p->state == WIFI_PLAN_HELD || p->state == WIFI_PLAN_STOPPED) ask(p, now_ms);
}

wifi_fail_t wifi_fail_of(uint8_t reason)
{
    switch (reason) {
    case REASON_NO_AP:
    case REASON_NO_AP_RSSI:        return WIFI_FAIL_NOT_FOUND;
    case REASON_NO_AP_SECURITY:
    case REASON_NO_AP_AUTHMODE:    return WIFI_FAIL_SECURITY;
    case REASON_4WAY_TIMEOUT:
    case REASON_HANDSHAKE_TIMEOUT:
    case REASON_AUTH_FAIL:         return WIFI_FAIL_PASSWORD;
    case REASON_BEACON_TIMEOUT:    return WIFI_FAIL_SIGNAL;
    default:                       return WIFI_FAIL_REFUSED;
    }
}

const char *wifi_fail_text(uint8_t fail)
{
    switch (fail) {
    case WIFI_FAIL_NOT_FOUND:   return "сеть не видна: проверьте имя и что роутер раздаёт 2,4 ГГц";
    case WIFI_FAIL_PASSWORD:    return "роутер не принял пароль";
    case WIFI_FAIL_SECURITY:    return "защита сети не подходит: нужна WPA2 или WPA3";
    case WIFI_FAIL_NO_ADDRESS:  return "роутер принял машину, но не дал ей адрес";
    case WIFI_FAIL_REFUSED:     return "роутер отказал или не ответил";
    case WIFI_FAIL_SIGNAL:      return "связь с роутером пропала";
    case WIFI_FAIL_SAME_SUBNET: return "адреса этой сети те же, что у точки доступа машины (192.168.4.x): смените их в роутере";
    default:                    return "";
    }
}

uint8_t wifi_same_subnet(uint32_t ip_a, uint32_t mask_a, uint32_t ip_b, uint32_t mask_b)
{
    uint32_t mask = mask_a & mask_b;                    /* сравнивать по более широкой сети */
    return ((ip_a ^ ip_b) & mask) == 0;
}
