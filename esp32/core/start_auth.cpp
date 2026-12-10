/**
 * @file start_auth.cpp
 * @brief Разрешение запуска на стороне ESP32 (ADR-0048)
 */
#include "start_auth.h"

#include <string.h>

static void grant(start_auth_t *a)
{
    a->session = 1;
    a->locked = 0;                 /* человек разрешил сам — запрет снят */
    a->want_unlock = 1;            /* UNLOCK уйдёт по такту; Nano не в START_LOCK — отменится кадром */
    a->unlock_sent = 0;
}

void start_auth_init(start_auth_t *a, const auth_store_t *store, uint8_t grace)
{
    auth_store_t s;                /* store может указывать в сам a */
    if (store) s = *store;
    else memset(&s, 0, sizeof(s));
    memset(a, 0, sizeof(*a));
    a->store = s;
    a->store.pin[AUTH_PIN_MAX] = 0;
    a->session = grace ? 1u : 0u;  /* UNLOCK — когда Nano покажет START_LOCK */
}

uint8_t start_auth_check_pin(start_auth_t *a, const char *pin, uint32_t now_ms)
{
    if (!a->store.pin[0]) return AUTH_NO_PIN;
    if (a->fails >= AUTH_TRIES_MAX) {
        if ((uint32_t)(now_ms - a->lockout_since) < AUTH_LOCKOUT_MS) return AUTH_LOCKED_OUT;
        a->fails = 0;                                   /* пауза кончилась */
    }
    if (!pin || strcmp(pin, a->store.pin) != 0) {
        a->fails++;
        if (a->fails >= AUTH_TRIES_MAX) a->lockout_since = now_ms;
        return AUTH_WRONG;
    }
    a->fails = 0;
    return AUTH_OK;
}

uint8_t start_auth_pin(start_auth_t *a, const char *pin, uint32_t now_ms)
{
    uint8_t r = start_auth_check_pin(a, pin, now_ms);
    if (r == AUTH_OK) grant(a);
    return r;
}

uint8_t start_auth_hello(start_auth_t *a, const uint8_t *token)
{
    if (a->locked) return 0;
    return start_auth_token(a, token);
}

uint8_t start_auth_token(start_auth_t *a, const uint8_t *token)
{
    for (uint8_t i = 0; i < AUTH_TOKENS_MAX; i++) {
        if ((a->store.used & (1u << i)) && memcmp(a->store.tokens[i], token, AUTH_TOKEN_LEN) == 0) {
            grant(a);
            return 1;
        }
    }
    return 0;
}

/** Подпись для JSON без экранирования: печатные ASCII, кроме " и \ */
static void clean_label(char *out, const char *in)
{
    size_t o = 0;
    for (; in && *in && o + 1 < AUTH_LABEL_LEN; in++) {
        char c = *in;
        if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') out[o++] = c;
    }
    out[o] = 0;
}

void start_auth_add_token(start_auth_t *a, const uint8_t *token, const char *label)
{
    uint8_t slot = AUTH_TOKENS_MAX;
    for (uint8_t i = 0; i < AUTH_TOKENS_MAX; i++) {
        if (!(a->store.used & (1u << i))) { slot = i; break; }
    }
    if (slot == AUTH_TOKENS_MAX) {                      /* все заняты — самая старая */
        slot = (uint8_t)(a->store.next % AUTH_TOKENS_MAX);
        a->store.next = (uint8_t)((slot + 1u) % AUTH_TOKENS_MAX);
    }
    memcpy(a->store.tokens[slot], token, AUTH_TOKEN_LEN);
    clean_label(a->store.labels[slot], label);
    a->store.used = (uint8_t)(a->store.used | (1u << slot));
    a->dirty = 1;
}

uint8_t start_auth_revoke(start_auth_t *a, uint8_t slot)
{
    if (slot >= AUTH_TOKENS_MAX || !(a->store.used & (1u << slot))) return 0;
    memset(a->store.tokens[slot], 0, AUTH_TOKEN_LEN);
    memset(a->store.labels[slot], 0, AUTH_LABEL_LEN);
    a->store.used = (uint8_t)(a->store.used & ~(1u << slot));
    a->dirty = 1;
    return 1;
}

void start_auth_forget_tokens(start_auth_t *a)
{
    memset(a->store.tokens, 0, sizeof(a->store.tokens));
    memset(a->store.labels, 0, sizeof(a->store.labels));
    a->store.used = 0;
    a->store.next = 0;
    a->dirty = 1;
}

uint8_t start_auth_set_pin(start_auth_t *a, const char *pin)
{
    size_t n = pin ? strlen(pin) : 0;
    if (n < AUTH_PIN_MIN || n > AUTH_PIN_MAX) return 0;
    for (size_t i = 0; i < n; i++) {
        if (pin[i] < '0' || pin[i] > '9') return 0;
    }
    memcpy(a->store.pin, pin, n + 1);
    a->dirty = 1;
    return 1;
}

void start_auth_on_telemetry(start_auth_t *a, uint8_t safety_state, uint32_t uptime_ms)
{
    /* Сброс Nano: время работы пошло заново. Первый кадр после включения
       ESP32 — тоже «заново»: так продолжается разрешение по часам. */
    uint8_t reset = (!a->have_uptime || uptime_ms < a->last_uptime) ? 1u : 0u;
    a->have_uptime = 1;
    a->last_uptime = uptime_ms;

    if (safety_state != AUTH_SAFETY_START_LOCK) {
        a->want_unlock = 0;                             /* разрешение принято или не нужно */
        a->unlock_sent = 0;
        return;
    }
    if (a->session && (reset || a->want_unlock)) {
        if (!a->want_unlock) {
            a->want_unlock = 1;
            a->unlock_sent = 0;
        }
        return;
    }
    /* START_LOCK без сброса Nano и без нашего UNLOCK в пути: машину
       заблокировали (LOCK из веба или по USB). Машина главнее памяти ESP32.
       Разрешения не было (обычное включение) — это не запрет. */
    if (a->session) a->locked = 1;
    a->session = 0;
    a->want_unlock = 0;
}

void start_auth_on_lock_ack(start_auth_t *a)
{
    a->session = 0;
    a->want_unlock = 0;
    a->locked = 1;
}

uint8_t start_auth_tick(start_auth_t *a, uint32_t now_ms)
{
    if (!a->want_unlock) return 0;
    if (a->unlock_sent && (uint32_t)(now_ms - a->last_unlock_ms) < AUTH_UNLOCK_REPEAT_MS) return 0;
    a->unlock_sent = 1;
    a->last_unlock_ms = now_ms;
    return 1;
}

uint8_t start_auth_session(const start_auth_t *a)
{
    return a->session;
}

uint8_t start_auth_grace(uint8_t clock_ok, uint8_t record_ok, uint8_t was_unlocked,
                         uint32_t alive_s, uint32_t now_s, uint16_t grace_min)
{
    if (!clock_ok || !record_ok || !was_unlocked || grace_min == 0) return 0;
    if (now_s < alive_s) return 0;                      /* часы пошли назад — не верить */
    return ((now_s - alive_s) <= (uint32_t)grace_min * 60u) ? 1u : 0u;
}
