/**
 * @file web_bridge.cpp
 * @brief Мост на ESP32 — как tools/gui/server.py (ADR-0012, ADR-0041, ADR-0046)
 */
#include "web_bridge.h"
#include "web_json.h"

#include <stdio.h>
#include <string.h>

static_assert(NANO_LINK_LOST_MS == 500u, "текст о потере связи говорит «0,5 с»");

/* ====================================================================
 *  Отправка. web_send не вызывает мост обратно: buf один на всех.
 * ==================================================================== */

uint8_t web_bridge_pages_open(const web_bridge_t *b)
{
    uint8_t n = 0;
    for (uint8_t c = 0; c < CTL_MAX_CLIENTS; c++) n = (uint8_t)(n + (b->open[c] ? 1u : 0u));
    return n;
}

static uint8_t anyone(const web_bridge_t *b) { return web_bridge_pages_open(b) > 0; }

/** n — длина JSON в buf; 0 — не влез, не посылается */
static void to_client(web_bridge_t *b, uint8_t client, size_t n)
{
    if (n == 0) { b->json_overflow++; return; }
    if (b->web_send) b->web_send(client, b->buf, n, b->web_ctx);
}

static void to_all(web_bridge_t *b, size_t n)
{
    if (n == 0) { b->json_overflow++; return; }
    for (uint8_t c = 0; c < CTL_MAX_CLIENTS; c++) {
        if (b->open[c] && b->web_send) b->web_send(c, b->buf, n, b->web_ctx);
    }
}

void web_bridge_broadcast(web_bridge_t *b, const char *json, size_t len)
{
    if (!len) return;
    for (uint8_t c = 0; c < CTL_MAX_CLIENTS; c++) {
        if (b->open[c] && b->web_send) b->web_send(c, json, len, b->web_ctx);
    }
}

void web_bridge_lights_setup(web_bridge_t *b, web_lights_fn fn, void *ctx)
{
    b->lights_fn = fn;
    b->lights_ctx = ctx;
}

static void log_all(web_bridge_t *b, const char *text)
{
    if (anyone(b)) to_all(b, web_json_log(text, strlen(text), b->buf, sizeof(b->buf)));
}

/** Каждой вкладке — своё «кто управляет» */
static void control_all(web_bridge_t *b)
{
    uint8_t who = ctl_controller(&b->arb);
    for (uint8_t c = 0; c < CTL_MAX_CLIENTS; c++) {
        if (!b->open[c]) continue;
        to_client(b, c, web_json_control(who == c, who != CTL_NOBODY, b->buf, sizeof(b->buf)));
    }
}

/** Бит «телефон подключён» по правилу, которое выбрал владелец (E8).
    Уходит сразу, если поменялся (§3.8). */
static void update_remote(web_bridge_t *b, uint32_t now_ms)
{
    uint8_t on = (b->remote_rule == WEB_REMOTE_CONTROLLER)
                     ? (uint8_t)(ctl_controller(&b->arb) != CTL_NOBODY)
                     : (uint8_t)(web_bridge_pages_open(b) > 0);
    nano_link_set_remote(&b->link, on, now_ms);
}

/* ====================================================================
 *  Что сказать вебу о связи
 * ==================================================================== */

static uint8_t view_of(const web_bridge_t *b)
{
    uint8_t st = nano_link_state(&b->link);
    if (st == NANO_LINK_NEVER) return WEB_LINK_NEVER;
    if (st == NANO_LINK_LOST) return WEB_LINK_LOST;
    if (nano_link_telemetry_state(&b->link) == NANO_TLM_OTHER_VERSION) return WEB_LINK_OTHER_VERSION;
    return WEB_LINK_OK;
}

/** Почему кадр телеметрии не разобран — те же подсказки, что у моста
    (server.py parse_telemetry), только ждёт и обновляется ESP32 */
static void tlm_error_text(uint8_t len, uint8_t major, char *out, size_t cap)
{
    char hint[160];
    if (len == 36) {
        snprintf(hint, sizeof(hint), "похоже на протокол 3.x: обновите прошивку");
    } else if (len > 0 && major > PROTO_VERSION_MAJOR) {
        snprintf(hint, sizeof(hint), "прошивка говорит протоколом %u.x: обновите ESP32", (unsigned)major);
    } else if (len > 0 && major < PROTO_VERSION_MAJOR) {
        snprintf(hint, sizeof(hint), "прошивка говорит протоколом %u.x: обновите прошивку", (unsigned)major);
    } else {
        snprintf(hint, sizeof(hint), "кадр не той длины или версии");
    }
    snprintf(out, cap, "телеметрия %u байт, ESP32 ждёт протокол %u.x (от %u байт): %s",
             (unsigned)len, (unsigned)PROTO_VERSION_MAJOR, (unsigned)TLM_V5_MIN_SIZE, hint);
}

static size_t status_json(web_bridge_t *b, uint8_t view)
{
    char err[320];
    err[0] = 0;
    if (view == WEB_LINK_NEVER) snprintf(err, sizeof(err), "от Nano не было ни одного пакета");
    else if (view == WEB_LINK_LOST) snprintf(err, sizeof(err), "нет пакетов от Nano дольше 0,5 с");
    else if (view == WEB_LINK_OTHER_VERSION) tlm_error_text(b->bad_len, b->bad_major, err, sizeof(err));
    uint8_t connected = (view == WEB_LINK_OK || view == WEB_LINK_OTHER_VERSION) ? 1u : 0u;
    return web_json_status(connected, b->port, b->baud, err[0] ? err : 0, b->buf, sizeof(b->buf));
}

/** Разослать status, если вебу сказано не то, что есть сейчас */
static void sync_status(web_bridge_t *b)
{
    uint8_t v = view_of(b);
    if (v == b->shown && (v != WEB_LINK_OTHER_VERSION ||
                          (b->shown_len == b->bad_len && b->shown_major == b->bad_major))) return;
    b->shown = v;
    b->shown_len = b->bad_len;
    b->shown_major = b->bad_major;
    if (anyone(b)) to_all(b, status_json(b, v));
}

/* ====================================================================
 *  От Nano
 * ==================================================================== */

static void on_telemetry(web_bridge_t *b, const uint8_t *payload, uint8_t plen)
{
    if (nano_link_telemetry_state(&b->link) == NANO_TLM_OTHER_VERSION) {
        /* Как у моста: о каждом новом объяснении — раз в журнал и в status,
           а не 10 раз в секунду */
        uint8_t major = plen ? payload[0] : 0;
        uint8_t fresh = (!b->bad_logged || b->bad_len != plen || b->bad_major != major) ? 1u : 0u;
        b->bad_len = plen;
        b->bad_major = major;
        if (fresh) {
            char err[320], line[352];
            b->bad_logged = 1;
            tlm_error_text(plen, major, err, sizeof(err));
            snprintf(line, sizeof(line), "[ТЕЛЕМЕТРИЯ] %s", err);
            log_all(b, line);
        }
        sync_status(b);
        return;
    }
    if (b->bad_logged) {                   /* снова читается: отказы — заново */
        b->bad_logged = 0;
        b->refusal_logged = 0;
    }
    sync_status(b);
    const telemetry_packet_t *t = nano_link_telemetry(&b->link);
    if (t && anyone(b)) {
        to_all(b, web_json_telemetry(t, nano_link_telemetry_len(&b->link), b->buf, sizeof(b->buf)));
    }
}

static void on_packet(web_bridge_t *b, const uint8_t *pkt, uint8_t len, uint32_t now_ms)
{
    nano_link_on_packet(&b->link, pkt, len, now_ms);
    const uint8_t *payload = pkt + 1;
    uint8_t plen = (uint8_t)(len - 1);
    if (pkt[0] == RSP_TELEMETRY) {
        /* Разрешение запуска следит за машиной: START_LOCK после сброса
           Nano — повторить UNLOCK; без сброса — разрешение кончилось */
        const telemetry_packet_t *t = nano_link_telemetry(&b->link);
        if (t) start_auth_on_telemetry(&b->auth, (uint8_t)(t->state & TLM_STATE_SAFETY_MASK), t->uptime_ms);
        on_telemetry(b, payload, plen);
        return;
    }
    if (pkt[0] == RSP_ACK && plen >= 1 && payload[0] == CMD_LOCK) start_auth_on_lock_ack(&b->auth);
    sync_status(b);                        /* первый пакет любого рода — связь есть */
    if (!anyone(b)) return;
    switch (pkt[0]) {
    case RSP_ACK:
        if (plen >= 1) to_all(b, web_json_ack(payload[0], b->buf, sizeof(b->buf)));
        break;
    case RSP_NACK:
        if (plen >= 2) to_all(b, web_json_nack(payload[0], payload[1], b->buf, sizeof(b->buf)));
        break;
    case RSP_PARAM:
        if (plen >= RSP_PARAM_HEAD) to_all(b, web_json_param(payload, plen, b->buf, sizeof(b->buf)));
        break;
    case RSP_PONG:
        to_all(b, web_json_pong(b->buf, sizeof(b->buf)));
        break;
    default:
        break;
    }
}

/** Края строки, которые мост убирает: .strip("\r\n\x00 \t") */
static uint8_t edge(uint8_t c) { return c == '\r' || c == '\n' || c == 0 || c == ' ' || c == '\t'; }

static void on_text(web_bridge_t *b, const uint8_t *s, uint8_t n)
{
    uint8_t a = 0;
    while (a < n && edge(s[a])) a++;
    while (n > a && edge(s[n - 1])) n--;
    if (n == a || !anyone(b)) return;
    to_all(b, web_json_log((const char *)s + a, (size_t)(n - a), b->buf, sizeof(b->buf)));
}

/* ====================================================================
 *  Публичное
 * ==================================================================== */

void web_bridge_init(web_bridge_t *b, nano_send_fn nano_send, void *nano_ctx,
                     web_send_fn web_send, void *web_ctx,
                     const char *port, uint32_t baud, uint8_t remote_rule)
{
    memset(b, 0, sizeof(*b));
    start_auth_init(&b->auth, NULL, 0);
    nano_link_init(&b->link, nano_send, nano_ctx);
    nano_rx_init(&b->rx);
    ctl_init(&b->arb);
    b->web_send = web_send;
    b->web_ctx = web_ctx;
    b->port = port ? port : "";
    b->baud = baud;
    b->remote_rule = remote_rule;
    b->shown = WEB_LINK_NEVER;
}

void web_bridge_tick(web_bridge_t *b, uint32_t now_ms)
{
    nano_link_tick(&b->link, now_ms);
    if (start_auth_tick(&b->auth, now_ms)) (void)nano_link_send(&b->link, CMD_UNLOCK, 0, 0);
    sync_status(b);
}

void web_bridge_auth_setup(web_bridge_t *b, const auth_store_t *store, uint8_t grace,
                           web_random_fn rnd, void *rnd_ctx)
{
    start_auth_init(&b->auth, store, grace);
    b->rnd = rnd;
    b->rnd_ctx = rnd_ctx;
}

void web_bridge_nano_rx(web_bridge_t *b, const uint8_t *data, size_t n, uint32_t now_ms)
{
    for (size_t i = 0; i < n; i++) {
        nano_rx_kind_t kind = nano_rx_feed(&b->rx, data[i]);
        if (kind == NANO_RX_PACKET) on_packet(b, b->rx.packet, b->rx.packet_len, now_ms);
        else if (kind == NANO_RX_TEXT) on_text(b, b->rx.unit, b->rx.text_len);
    }
}

void web_bridge_client_open(web_bridge_t *b, uint8_t client, uint32_t now_ms)
{
    if (client >= CTL_MAX_CLIENTS) return;
    if (b->open[client]) web_bridge_client_close(b, client, now_ms);   /* прежнее соединение на этом месте ушло */
    sync_status(b);
    b->open[client] = 1;

    /* Как у моста: состояние связи, последний кадр, кто управляет. Кадр —
       только если он описывает машину сейчас: Nano на связи и кадр своей
       версии. Иначе веб показал бы старые числа как свежие. */
    to_client(b, client, status_json(b, b->shown));
    const telemetry_packet_t *t = nano_link_telemetry(&b->link);
    if (b->shown == WEB_LINK_OK && t) {
        to_client(b, client, web_json_telemetry(t, nano_link_telemetry_len(&b->link),
                                                b->buf, sizeof(b->buf)));
    }
    uint8_t who = ctl_controller(&b->arb);
    to_client(b, client, web_json_control(who == client, who != CTL_NOBODY, b->buf, sizeof(b->buf)));
    update_remote(b, now_ms);
}

void web_bridge_client_close(web_bridge_t *b, uint8_t client, uint32_t now_ms)
{
    if (client >= CTL_MAX_CLIENTS || !b->open[client]) return;
    b->open[client] = 0;
    /* Управляющая ушла — управление свободно; удерживаемый ею газ снимет
       сторож виртуальной педали Nano через 200 мс, как у моста */
    if (ctl_client_gone(&b->arb, client)) control_all(b);
    update_remote(b, now_ms);
}

/** 32 шестнадцатеричных знака → 16 байт; пустая строка или не те знаки — 0 */
static uint8_t hex_token(const char *hex, uint8_t *out)
{
    if (!hex || strlen(hex) != 2u * AUTH_TOKEN_LEN) return 0;
    for (size_t i = 0; i < AUTH_TOKEN_LEN; i++) {
        uint8_t v = 0;
        for (int k = 0; k < 2; k++) {
            char c = hex[2 * i + (size_t)k];
            v = (uint8_t)(v << 4);
            if (c >= '0' && c <= '9') v = (uint8_t)(v | (uint8_t)(c - '0'));
            else if (c >= 'a' && c <= 'f') v = (uint8_t)(v | (uint8_t)(c - 'a' + 10));
            else return 0;
        }
        out[i] = v;
    }
    return 1;
}

static void unlock_refused(web_bridge_t *b, uint8_t client, uint8_t err)
{
    to_client(b, client, web_json_nack(CMD_UNLOCK, err, b->buf, sizeof(b->buf)));
}

static void handle_unlock(web_bridge_t *b, uint8_t client, const web_cmd_t *cmd, uint32_t now_ms)
{
    uint8_t tok[AUTH_TOKEN_LEN];
    if (hex_token(cmd->token, tok) && start_auth_token(&b->auth, tok)) return;
    if (!b->auth.store.pin[0]) { unlock_refused(b, client, WEB_ERR_NO_PIN); return; }
    if (!cmd->pin[0])          { unlock_refused(b, client, WEB_ERR_NEED_PIN); return; }
    uint8_t r = start_auth_pin(&b->auth, cmd->pin, now_ms);
    if (r == AUTH_LOCKED_OUT)  { unlock_refused(b, client, WEB_ERR_PIN_PAUSE); return; }
    if (r != AUTH_OK)          { unlock_refused(b, client, WEB_ERR_WRONG_PIN); return; }
    if (cmd->remember && b->rnd) {
        uint8_t t[AUTH_TOKEN_LEN];
        b->rnd(t, sizeof(t), b->rnd_ctx);
        start_auth_add_token(&b->auth, t, cmd->label);
        to_client(b, client, web_json_token(t, sizeof(t), b->buf, sizeof(b->buf)));
    }
}

void web_bridge_client_message(web_bridge_t *b, uint8_t client,
                               const char *text, size_t len, uint32_t now_ms)
{
    /* Сообщение с неоткрытого места управление не берёт: освободить его
       потом было бы некому */
    if (client >= CTL_MAX_CLIENTS || !b->open[client]) return;

    web_cmd_t cmd;
    uint8_t kind = web_json_parse(text, len, &cmd);
    if (kind == WEB_IN_BAD) { b->bad_msgs++; return; }
    if (kind == WEB_IN_UNKNOWN) { b->unknown_msgs++; return; }
    if (kind == WEB_IN_HELLO) {
        /* Метка доверенного устройства: разрешение без PIN (ADR-0048 п. 3–4),
           если в этом включении запуск не запрещали. Управление
           приветствие не берёт. */
        uint8_t tok[AUTH_TOKEN_LEN];
        if (hex_token(cmd.token, tok)) (void)start_auth_hello(&b->auth, tok);
        return;
    }
    if (kind == WEB_IN_LIGHTS) {
        /* Свет — от любой вкладки и управление не берёт (ADR-0049) */
        if (b->lights_fn) b->lights_fn(client, &cmd.lights, b->lights_ctx);
        else b->unknown_msgs++;
        return;
    }
    if (kind == WEB_IN_TAKE_CONTROL) {
        if (ctl_take(&b->arb, client)) {
            control_all(b);
            update_remote(b, now_ms);
        }
        return;
    }

    uint8_t changed = 0;
    uint8_t verdict = ctl_check(&b->arb, client, cmd.cmd, now_ms, &changed);
    if (changed) {
        control_all(b);
        update_remote(b, now_ms);
    }
    if (verdict == CTL_REFUSE) {
        to_client(b, client, web_json_nack(cmd.cmd, CTL_ERR_NOT_CONTROLLER, b->buf, sizeof(b->buf)));
        return;
    }
    if (verdict != CTL_FORWARD) return;

    /* Разрешение запуска (ADR-0048): в Nano уходит только после метки или
       PIN, и не отсюда, а по такту — пока Nano не выйдет из START_LOCK. */
    if (cmd.cmd == CMD_UNLOCK) {
        handle_unlock(b, client, &cmd, now_ms);
        return;
    }

    /* E-STOP — до подтверждения, повторяет сама ESP32 (§3.2) */
    if (cmd.cmd == CMD_EMERGENCY_STOP) {
        nano_link_estop(&b->link, now_ms);
        return;
    }
    if (nano_link_send(&b->link, cmd.cmd, cmd.payload, cmd.len) == NANO_SEND_BLIND && !b->refusal_logged) {
        char err[320], line[512];
        b->refusal_logged = 1;
        tlm_error_text(b->bad_len, b->bad_major, err, sizeof(err));
        snprintf(line, sizeof(line), "[ESP32] газ, стенд, снятие E-STOP и запись настроек не "
                                     "пересылаются, пока телеметрия не читается: %s", err);
        log_all(b, line);
    }
}
