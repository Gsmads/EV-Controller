/**
 * @file wifi_plan.cpp
 * @brief Когда подключаться к домашней сети и когда нужна своя точка доступа (ADR-0058)
 */
#include "wifi_plan.h"

#include <string.h>

/* Коды драйвера: esp_wifi_types_generic.h, wifi_err_reason_t (ESP-IDF 5.5) */
#define REASON_4WAY_TIMEOUT           15u
#define REASON_BEACON_TIMEOUT         200u
#define REASON_NO_AP                  201u
#define REASON_AUTH_FAIL              202u
#define REASON_HANDSHAKE_TIMEOUT      204u
#define REASON_NO_AP_SECURITY         210u
#define REASON_NO_AP_AUTHMODE         211u
#define REASON_NO_AP_RSSI             212u

/** Событие о своём же отключении может прийти, когда новая попытка уже началась.
    Настоящей неудачи так рано не бывает: один поиск по каналам дольше */
#define ECHO_MS                       1000u

/** Ждать ms, потом пробовать; пробовать нечего — остановиться */
static void wait(wifi_plan_t *p, uint32_t now_ms, uint32_t ms)
{
    p->state = p->stop ? WIFI_PLAN_STOPPED : p->nets ? WIFI_PLAN_PAUSE : WIFI_PLAN_NONE;
    p->since = now_ms;
    p->pause_ms = ms;
    p->joined = 0;
}

/** Велеть отключиться и запомнить когда: драйверу нужно время */
static wifi_action_t drop(wifi_plan_t *p, uint32_t now_ms)
{
    p->drop_ms = now_ms;
    return WIFI_DO_DISCONNECT;
}

/** Причина — у той сети, с которой не вышло: у соседней она другая */
static void note(wifi_plan_t *p, wifi_fail_t fail, uint8_t reason)
{
    p->fail[p->idx] = (uint8_t)fail;
    p->reason[p->idx] = reason;
}

/** Круг кончился: снова с последней удачной сети, но после растущей паузы */
static void end_round(wifi_plan_t *p, uint32_t now_ms)
{
    p->idx = p->first;
    p->tries = 0;
    p->round_ms = p->round_ms ? p->round_ms * 2u : WIFI_PLAN_PAUSE_MIN_MS;
    if (p->round_ms > WIFI_PLAN_PAUSE_MAX_MS) p->round_ms = WIFI_PLAN_PAUSE_MAX_MS;
    wait(p, now_ms, p->round_ms);
}

/** Попытка сорвалась: та же сеть ещё раз (again), следующая или конец круга */
static void next(wifi_plan_t *p, uint32_t now_ms, uint8_t again)
{
    if (again && ++p->tries < WIFI_PLAN_TRIES) { wait(p, now_ms, WIFI_PLAN_SETTLE_MS); return; }
    p->tries = 0;
    p->idx = (uint8_t)((p->idx + 1u) % p->nets);
    if (p->idx == p->first) end_round(p, now_ms);
    else wait(p, now_ms, WIFI_PLAN_SETTLE_MS);
}

/** Новый круг сейчас: по просьбе человека */
static void restart(wifi_plan_t *p, uint32_t now_ms)
{
    p->idx = p->first;
    p->tries = 0;
    p->round_ms = 0;
    p->stop = 0;
    wait(p, now_ms, WIFI_PLAN_SETTLE_MS);
}

/** Поиск мешал бы: машина едет, а пульт с E-STOP — через точку доступа */
static uint8_t held(wifi_plan_t *p, uint32_t now_ms, const wifi_plan_in_t *in)
{
    if (in->pults) { p->had_pult = 1; p->pult_ms = now_ms; }
    else if (now_ms - p->pult_ms >= WIFI_PLAN_PULT_MS) p->had_pult = 0;
    if (in->moving) { p->moved = 1; p->moved_ms = now_ms; }
    else if (now_ms - p->moved_ms >= WIFI_PLAN_STAND_MS) p->moved = 0;
    return p->had_pult && p->moved;
}

void wifi_plan_init(wifi_plan_t *p, uint8_t nets, uint32_t now_ms)
{
    memset(p, 0, sizeof(*p));
    p->nets = nets < WIFI_PLAN_NETS_MAX ? nets : WIFI_PLAN_NETS_MAX;
    p->drop_ms = now_ms - WIFI_PLAN_SETTLE_MS;
    wait(p, now_ms, 0);
}

wifi_action_t wifi_plan_tick(wifi_plan_t *p, uint32_t now_ms, const wifi_plan_in_t *in)
{
    uint8_t busy = held(p, now_ms, in);
    uint32_t spent = now_ms - p->since;
    /* Без домашней сети к машине иначе не попасть, а на ходу телефон рядом может
       до этой сети и не доставать. Событие об обрыве могло и потеряться: linked */
    if (p->state != WIFI_PLAN_ONLINE || !in->linked || in->moving) p->ap_off = 0;
    switch (p->state) {
    case WIFI_PLAN_ONLINE:
        return WIFI_DO_NOTHING;
    case WIFI_PLAN_CONNECTING:
        if (busy && !p->joined) {               /* поехали посреди поиска */
            end_round(p, now_ms);
            return drop(p, now_ms);
        }
        if (spent < WIFI_PLAN_TRY_MS) return WIFI_DO_NOTHING;
        note(p, p->joined ? WIFI_FAIL_NO_ADDRESS : WIFI_FAIL_REFUSED, 0);
        next(p, now_ms, 1);
        return drop(p, now_ms);
    case WIFI_PLAN_LEAVING:
        /* Поехали — не ждать: прежняя попытка могла ещё искать сеть */
        if (spent < p->pause_ms && !busy) return WIFI_DO_NOTHING;
        wait(p, now_ms, WIFI_PLAN_SETTLE_MS);
        return drop(p, now_ms);
    default:
        break;
    }
    /* Отключиться велено, а драйвер в сети: при двух роутерах с одним именем
       он на это молча идёт ко второму. Повторять, пока не отключится */
    if (in->linked) return now_ms - p->drop_ms < WIFI_PLAN_SETTLE_MS ? WIFI_DO_NOTHING : drop(p, now_ms);
    if (p->state != WIFI_PLAN_PAUSE && p->state != WIFI_PLAN_HELD) return WIFI_DO_NOTHING;
    if (p->state == WIFI_PLAN_PAUSE && spent < p->pause_ms) return WIFI_DO_NOTHING;
    if (busy) { p->state = WIFI_PLAN_HELD; return WIFI_DO_NOTHING; }
    p->state = WIFI_PLAN_CONNECTING;
    p->since = now_ms;
    return WIFI_DO_CONNECT;
}

void wifi_plan_joined(wifi_plan_t *p)
{
    if (p->state == WIFI_PLAN_CONNECTING) p->joined = 1;
}

/** Отключиться на ближайшем такте или через ms */
static void leave(wifi_plan_t *p, uint32_t now_ms, uint32_t ms)
{
    p->state = WIFI_PLAN_LEAVING;
    p->since = now_ms;
    p->pause_ms = ms;
}

void wifi_plan_got_ip(wifi_plan_t *p, wifi_ip_t what, uint32_t now_ms)
{
    if (p->state != WIFI_PLAN_CONNECTING && p->state != WIFI_PLAN_ONLINE) return;
    if (what == WIFI_IP_OTHER_NET) { leave(p, now_ms, 0); return; }
    p->tries = 0;
    p->round_ms = 0;
    if (what == WIFI_IP_SAME_SUBNET) {
        note(p, WIFI_FAIL_SAME_SUBNET, 0);
        p->stop = 1;
        leave(p, now_ms, 0);
        return;
    }
    note(p, WIFI_FAIL_NONE, 0);
    p->first = p->idx;
    p->state = WIFI_PLAN_ONLINE;
    p->since = now_ms;
}

void wifi_plan_lost(wifi_plan_t *p, uint8_t reason, uint32_t now_ms)
{
    wifi_fail_t fail = wifi_fail_of(reason);
    if (p->state == WIFI_PLAN_CONNECTING) {
        if (reason && now_ms - p->since < ECHO_MS) return;
        note(p, fail, reason);
        next(p, now_ms, fail != WIFI_FAIL_NOT_FOUND);   /* не видна — второй раз искать ни к чему */
    } else if (p->state == WIFI_PLAN_ONLINE) {
        note(p, fail, reason);
        if (p->lost < 0xFFFFu) p->lost++;
        wait(p, now_ms, WIFI_PLAN_SETTLE_MS);           /* сразу снова к той же сети */
    }
    /* Иначе — эхо своего отключения */
}

void wifi_plan_set_nets(wifi_plan_t *p, uint8_t nets, uint32_t now_ms)
{
    uint8_t busy = (p->state == WIFI_PLAN_ONLINE || p->state == WIFI_PLAN_CONNECTING || p->state == WIFI_PLAN_LEAVING);
    p->nets = nets < WIFI_PLAN_NETS_MAX ? nets : WIFI_PLAN_NETS_MAX;
    p->first = 0;
    memset(p->fail, 0, sizeof(p->fail));    /* номера сетей сменились */
    memset(p->reason, 0, sizeof(p->reason));
    restart(p, now_ms);
    if (busy) leave(p, now_ms, WIFI_PLAN_LEAVE_MS);
}

void wifi_plan_retry(wifi_plan_t *p, uint32_t now_ms)
{
    if (p->state == WIFI_PLAN_PAUSE || p->state == WIFI_PLAN_HELD || p->state == WIFI_PLAN_STOPPED) restart(p, now_ms);
}

void wifi_plan_ap(wifi_plan_t *p, uint8_t on) { p->ap_off = !on; }

const char *wifi_ap_keep_text(uint8_t state, uint8_t from_ap, uint8_t pults)
{
    if (state != WIFI_PLAN_ONLINE) return "Выключить можно, когда машина в домашней сети: иначе к ней не подключиться.";
    if (from_ap) return "Выключить можно, открыв эту страницу из домашней сети: тогда видно, что машина открывается и оттуда.";
    if (pults)   return "Выключить можно, когда закроют пульт, открытый с точки доступа: на нём E-STOP.";
    return "";
}

wifi_fail_t wifi_fail_of(uint8_t reason)
{
    switch (reason) {
    case REASON_NO_AP:
    case REASON_NO_AP_RSSI:        return WIFI_FAIL_NOT_FOUND;
    case REASON_NO_AP_SECURITY:
    case REASON_NO_AP_AUTHMODE:    return WIFI_FAIL_SECURITY;
    case REASON_4WAY_TIMEOUT:
    case REASON_AUTH_FAIL:         return WIFI_FAIL_PASSWORD;
    case REASON_HANDSHAKE_TIMEOUT: return WIFI_FAIL_HANDSHAKE;
    case REASON_BEACON_TIMEOUT:    return WIFI_FAIL_SIGNAL;
    default:                       return WIFI_FAIL_REFUSED;
    }
}

const char *wifi_fail_text(uint8_t fail)
{
    switch (fail) {
    case WIFI_FAIL_NOT_FOUND:     return "сеть не видна: проверьте имя и что роутер раздаёт 2,4 ГГц";
    case WIFI_FAIL_PASSWORD:      return "роутер не принял пароль";
    case WIFI_FAIL_HANDSHAKE:     return "вход не закончился: неверный пароль или слабый сигнал";
    case WIFI_FAIL_NEED_PASSWORD: return "сеть закрыта паролем, а он не введён";
    case WIFI_FAIL_SECURITY:      return "защита сети не подходит: нужна WPA2 или WPA3";
    case WIFI_FAIL_NO_ADDRESS:    return "роутер принял машину, но не дал ей адрес";
    case WIFI_FAIL_REFUSED:       return "роутер отказал или не ответил";
    case WIFI_FAIL_SIGNAL:        return "связь с роутером пропала";
    case WIFI_FAIL_SAME_SUBNET:   return "адреса этой сети те же, что у точки доступа машины (192.168.4.x): смените их в роутере";
    default:                      return "";
    }
}

uint8_t wifi_same_subnet(uint32_t ip_a, uint32_t mask_a, uint32_t ip_b, uint32_t mask_b)
{
    uint32_t mask = mask_a & mask_b;                    /* сравнивать по более широкой сети */
    return ((ip_a ^ ip_b) & mask) == 0;
}

uint8_t wifi_on_ap(uint32_t ip, uint32_t ap_ip, uint32_t ap_mask)
{
    return ap_mask != 0 && wifi_same_subnet(ip, ap_mask, ap_ip, ap_mask);
}
