/**
 * @file web_json.cpp
 * @brief JSON веба на ESP32 — как у моста (ADR-0012, ADR-0046)
 */
#include "web_json.h"

#include <stdio.h>
#include <string.h>

/* ====================================================================
 *  Имена команд веба — те же, что COMMAND_MAP моста. Сверяет сторож
 *  check_json_vs_bridge.py.
 * ==================================================================== */

typedef struct {
    const char *name;
    uint8_t cmd;
} web_name_t;

static const web_name_t NAMES[] = {
    { "setGasVirtual",   CMD_SET_GAS_VIRTUAL },
    { "setBrakeVirtual", CMD_SET_BRAKE_VIRTUAL },
    { "setMode",         CMD_SET_MODE },
    { "emergencyStop",   CMD_EMERGENCY_STOP },
    { "releaseControl",  CMD_RELEASE_CTRL },
    { "releaseEstop",    CMD_ESTOP_RELEASE },
    { "unlock",          CMD_UNLOCK },
    { "lock",            CMD_LOCK },
    { "benchOutputs",    CMD_BENCH_OUTPUTS },
    { "setParam",        CMD_SET_PARAM },
    { "saveSettings",    CMD_SAVE_SETTINGS },
    { "resetDefaults",   CMD_RESET_DEFAULTS },
    { "resetOdometer",   CMD_RESET_ODOMETER },
    { "getParam",        CMD_GET_PARAM },
    { "getTelemetry",    CMD_GET_TELEMETRY },
    { "setTelemRate",    CMD_SET_TELEM_RATE },
    { "ping",            CMD_PING },
};
#define NAME_COUNT (sizeof(NAMES) / sizeof(NAMES[0]))

const char *web_json_command_name(uint8_t cmd)
{
    for (size_t i = 0; i < NAME_COUNT; i++) {
        if (NAMES[i].cmd == cmd) return NAMES[i].name;
    }
    return 0;
}

/* ====================================================================
 *  Запись JSON
 * ==================================================================== */

typedef struct {
    char  *p;
    size_t cap;
    size_t n;
    int    ok;
    int    fields;
} jw_t;

static void jw_raw(jw_t *w, const char *s, size_t l)
{
    if (!w->ok || w->n + l + 1 > w->cap) { w->ok = 0; return; }
    memcpy(w->p + w->n, s, l);
    w->n += l;
    w->p[w->n] = 0;
}

static void jw_str(jw_t *w, const char *s) { jw_raw(w, s, strlen(s)); }

/** Строка JSON с кавычками и экранированием; UTF-8 проходит как есть */
static void jw_quoted(jw_t *w, const char *s, size_t len)
{
    jw_raw(w, "\"", 1);
    for (size_t i = 0; i < len && w->ok; i++) {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        if (c == '"')       jw_raw(w, "\\\"", 2);
        else if (c == '\\') jw_raw(w, "\\\\", 2);
        else if (c == '\n') jw_raw(w, "\\n", 2);
        else if (c == '\r') jw_raw(w, "\\r", 2);
        else if (c == '\t') jw_raw(w, "\\t", 2);
        else if (c < 0x20) { snprintf(esc, sizeof(esc), "\\u%04x", c); jw_raw(w, esc, 6); }
        else jw_raw(w, (const char *)&s[i], 1);
    }
    jw_raw(w, "\"", 1);
}

static void jw_begin(jw_t *w, char *out, size_t cap, const char *type)
{
    w->p = out; w->cap = cap; w->n = 0; w->ok = (out != 0 && cap > 0); w->fields = 0;
    if (w->ok) out[0] = 0;
    jw_str(w, "{\"type\":");
    jw_quoted(w, type, strlen(type));
    w->fields = 1;
}

static void jw_key(jw_t *w, const char *key)
{
    jw_str(w, w->fields ? ",\"" : "\"");
    jw_str(w, key);
    jw_str(w, "\":");
    w->fields++;
}

static void jw_int(jw_t *w, const char *key, long long v)
{
    char b[24];
    snprintf(b, sizeof(b), "%lld", v);
    jw_key(w, key);
    jw_str(w, b);
}

static void jw_bool(jw_t *w, const char *key, int v)
{
    jw_key(w, key);
    jw_str(w, v ? "true" : "false");
}

static void jw_null(jw_t *w, const char *key)
{
    jw_key(w, key);
    jw_str(w, "null");
}

static size_t jw_end(jw_t *w)
{
    jw_str(w, "}");
    if (!w->ok) {
        if (w->p && w->cap) w->p[0] = 0;
        return 0;
    }
    return w->n;
}

/* ====================================================================
 *  Исходящие
 * ==================================================================== */

size_t web_json_telemetry(const telemetry_packet_t *t, uint8_t len, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "telemetry");
    jw_int(&w, "protoMajor", t->proto_major);
    jw_int(&w, "driveMode", t->drive_mode);
    jw_int(&w, "gasPhysical", t->gas_physical);
    jw_int(&w, "gasUart", t->gas_uart);
    jw_int(&w, "gasEffective", t->gas_effective);
    jw_int(&w, "brakePhysical", t->brake_physical);
    jw_int(&w, "brakeUart", t->brake_uart);
    jw_int(&w, "brakeEffective", t->brake_effective);
    jw_int(&w, "targetPwm", t->target_pwm);
    jw_int(&w, "currentPwm", t->current_pwm);
    jw_int(&w, "pwmFreqHz", t->pwm_freq_hz);
    jw_int(&w, "speedRpmL", t->speed_rpm_l);
    jw_int(&w, "speedRpmR", t->speed_rpm_r);
    jw_int(&w, "speedKmhX10", t->speed_kmh_x10);
    /* Ток (ADR-0043): «нет данных» — null, а не ноль */
    if (t->current_ma_l == TLM_CURRENT_NO_DATA) jw_null(&w, "currentMaL");
    else jw_int(&w, "currentMaL", t->current_ma_l);
    if (t->current_ma_r == TLM_CURRENT_NO_DATA) jw_null(&w, "currentMaR");
    else jw_int(&w, "currentMaR", t->current_ma_r);
    jw_bool(&w, "currentAtLeastL", t->current_ma_l != TLM_CURRENT_NO_DATA &&
                                   (t->sensors & TLM_SENSORS_CURRENT_L_AT_LEAST));
    jw_bool(&w, "currentAtLeastR", t->current_ma_r != TLM_CURRENT_NO_DATA &&
                                   (t->sensors & TLM_SENSORS_CURRENT_R_AT_LEAST));
    jw_int(&w, "faults", t->faults);
    jw_int(&w, "uptimeMs", t->uptime_ms);
    jw_int(&w, "safetyState", t->state & TLM_STATE_SAFETY_MASK);
    jw_bool(&w, "standstill", t->state & TLM_STATE_STANDSTILL);
    jw_bool(&w, "outputsOn", t->state & TLM_STATE_OUTPUTS_ON);
    jw_bool(&w, "motorPower", t->state & TLM_STATE_MOTOR_POWER);
    jw_bool(&w, "reverse", t->state & TLM_STATE_REVERSE);
    jw_bool(&w, "dirHold", t->state & TLM_STATE_DIR_HOLD);
    jw_bool(&w, "saving", t->state & TLM_STATE_SAVING);
    jw_int(&w, "lever", t->lever_link & TLM_LEVER_MASK);
    jw_int(&w, "peer", (t->lever_link & TLM_LINK_MASK) >> TLM_LINK_SHIFT);
    jw_bool(&w, "remote", t->lever_link & TLM_LINK_REMOTE);
    jw_int(&w, "wheelStateL", t->sensors & TLM_SENSORS_WHEEL_L_MASK);
    jw_int(&w, "wheelStateR", (t->sensors & TLM_SENSORS_WHEEL_R_MASK) >> TLM_SENSORS_WHEEL_R_SHIFT);
    jw_int(&w, "pcaLink", (t->sensors & TLM_SENSORS_PCA_MASK) >> TLM_SENSORS_PCA_SHIFT);
    jw_int(&w, "panelInputs", t->panel_inputs);
    jw_int(&w, "resetCause", t->reset_cause);
    jw_int(&w, "settingsSource", t->settings_source & TLM_SETTINGS_SRC_MASK);
    jw_int(&w, "settingsRepairedCount", t->settings_source >> TLM_SETTINGS_FIXED_SHIFT);
    if (t->settings_repaired == 0xFFFFu) jw_null(&w, "settingsRepairedOffset");
    else jw_int(&w, "settingsRepairedOffset", t->settings_repaired);
    jw_int(&w, "rxBadFrames", t->rx_bad_frames);
    jw_int(&w, "txDropped", t->tx_dropped);
    jw_int(&w, "lateSteps", t->late_steps);
    jw_int(&w, "pcaFaults", t->pca9535_faults);
    jw_int(&w, "pulsesL", t->pulses_l);
    jw_int(&w, "pulsesR", t->pulses_r);
    jw_int(&w, "longestStepMs", t->longest_step_ms);
    /* Датчики руля (ADR-0053) — в единицах датчиков: отсчёты HX711 (в кадре
       шагом 256) и АЦП 0–1023 (шагом 4). null у усилия — нет данных или
       поля нет в кадре; у положения — только второе. */
    uint8_t steer = (len >= sizeof(telemetry_packet_t)) ? 1u : 0u;
    if (!steer || t->steer_force == TLM_STEER_NO_DATA) jw_null(&w, "steerForceRaw");
    else jw_int(&w, "steerForceRaw", (long long)t->steer_force * 256);
    if (!steer) jw_null(&w, "steerPosAdc");
    else jw_int(&w, "steerPosAdc", (long long)t->steer_pos * 4);
    return jw_end(&w);
}

size_t web_json_ack(uint8_t cmd, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "ack");
    jw_int(&w, "cmd", cmd);
    return jw_end(&w);
}

size_t web_json_nack(uint8_t cmd, uint8_t err, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "nack");
    jw_int(&w, "cmd", cmd);
    jw_int(&w, "err", err);
    return jw_end(&w);
}

int web_json_is_telemetry(const char *json, size_t len)
{
    static const char HEAD[] = "{\"type\":\"telemetry\",";
    return len >= sizeof(HEAD) - 1 && memcmp(json, HEAD, sizeof(HEAD) - 1) == 0;
}

size_t web_json_pong(char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "pong");
    return jw_end(&w);
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static int32_t rd32(const uint8_t *p)
{
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

size_t web_json_param(const uint8_t *payload, uint8_t len, char *out, size_t cap)
{
    if (len < RSP_PARAM_HEAD) return 0;
    uint8_t name_len = payload[22];
    if (name_len > len - RSP_PARAM_HEAD) name_len = (uint8_t)(len - RSP_PARAM_HEAD);
    jw_t w;
    jw_begin(&w, out, cap, "param");
    jw_int(&w, "index", rd16(&payload[0]));
    jw_int(&w, "count", rd16(&payload[2]));
    jw_int(&w, "id", rd16(&payload[4]));
    jw_int(&w, "offset", rd16(&payload[6]));
    jw_int(&w, "ptype", payload[8]);
    jw_int(&w, "flags", payload[9]);
    jw_int(&w, "min", rd32(&payload[10]));
    jw_int(&w, "max", rd32(&payload[14]));
    jw_int(&w, "value", rd32(&payload[18]));
    jw_key(&w, "name");
    jw_quoted(&w, (const char *)&payload[RSP_PARAM_HEAD], name_len);
    return jw_end(&w);
}

/* Имена — по номерам head_mode_t и turn_t */
static const char *const HEAD_MODES[HEAD_MODE_COUNT] = { "max", "low", "blink" };
static const char *const TURNS[] = { "off", "left", "right", "hazard" };
static const char *const STOP_WHY[] = { "none", "brake", "estop", "unknown" };

/** Строковое поле по номеру из таблицы; номер вне таблицы — dflt */
static void jw_name(jw_t *w, const char *key, const char *const *names, unsigned count, unsigned i, unsigned dflt)
{
    const char *s = names[i < count ? i : dflt];
    jw_key(w, key);
    jw_quoted(w, s, strlen(s));
}

size_t web_json_lights(const lights_t *l, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "lights");
    jw_bool(&w, "head", l->head_on);
    jw_name(&w, "mode", HEAD_MODES, HEAD_MODE_COUNT, l->head_mode, HEAD_LOW);
    jw_int(&w, "lit", flashlight_mode(&l->head));
    jw_bool(&w, "busy", flashlight_busy(&l->head));
    jw_name(&w, "turn", TURNS, 4, l->turn, TURN_OFF);
    jw_bool(&w, "park", l->park);
    jw_bool(&w, "parkLit", (l->out >> LIGHT_PARK) & 1u);
    jw_bool(&w, "stop", (l->out >> LIGHT_STOP) & 1u);
    jw_name(&w, "stopWhy", STOP_WHY, 4, l->stop_why, STOP_UNKNOWN);
    jw_int(&w, "stalk", l->stalk_known ? l->stalk : 0);
    jw_bool(&w, "stalkKnown", l->stalk_known);
    jw_bool(&w, "stalkError", l->stalk_error);
    jw_int(&w, "inputs", l->raw);
    jw_bool(&w, "inputsOk", l->raw_ok);
    jw_int(&w, "relays", lights_relays(l));
    jw_bool(&w, "test", l->test);
    return jw_end(&w);
}

static const char *const WIFI_STATES[] = { "none", "connecting", "online", "pause", "held", "leaving", "stopped" };

static void jw_text(jw_t *w, const char *key, const char *s)
{
    jw_key(w, key);
    jw_quoted(w, s, strlen(s));
}

size_t web_json_wifi(const web_wifi_t *s, char *out, size_t cap)
{
    jw_t w;
    uint8_t cur = s->cur < WIFI_PLAN_NETS_MAX ? s->cur : 0;
    jw_begin(&w, out, cap, "wifi");
    jw_name(&w, "home", WIFI_STATES, 7, s->state, WIFI_PLAN_NONE);
    jw_text(&w, "ssid", cur < s->saved_n ? s->saved[cur] : "");
    jw_text(&w, "ip", s->ip);
    jw_int(&w, "rssi", s->rssi);
    jw_int(&w, "channel", s->channel);
    jw_bool(&w, "tkip", s->tkip);
    jw_int(&w, "lost", s->lost);
    jw_text(&w, "apSsid", s->ap_ssid);
    jw_text(&w, "apIp", s->ap_ip);
    jw_bool(&w, "apOn", s->ap_on);
    jw_text(&w, "apKeep", s->ap_on ? wifi_ap_keep_text(s->state, s->from_ap, s->pults) : "");
    jw_int(&w, "phones", s->phones);
    jw_bool(&w, "fromAp", s->from_ap);
    jw_key(&w, "saved");
    jw_str(&w, "[");
    for (uint8_t i = 0; i < s->saved_n && i < WIFI_PLAN_NETS_MAX; i++) {
        jw_str(&w, i ? ",{" : "{");
        w.fields = 0;
        jw_text(&w, "ssid", s->saved[i]);
        jw_text(&w, "why", wifi_fail_text(s->fail[i]));
        jw_int(&w, "reason", s->reason[i]);
        jw_str(&w, "}");
    }
    jw_str(&w, "]");
    return jw_end(&w);
}

size_t web_json_control(uint8_t you, uint8_t held, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "control");
    jw_bool(&w, "you", you);
    jw_bool(&w, "held", held);
    return jw_end(&w);
}

size_t web_json_status(uint8_t connected, const char *port, uint32_t baud,
                       const char *error, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "status");
    jw_key(&w, "state");
    const char *st = connected ? "connected" : "disconnected";
    jw_quoted(&w, st, strlen(st));
    jw_key(&w, "port");
    jw_quoted(&w, port ? port : "", port ? strlen(port) : 0);
    jw_int(&w, "baud", baud);
    if (error) { jw_key(&w, "error"); jw_quoted(&w, error, strlen(error)); }
    else jw_null(&w, "error");
    return jw_end(&w);
}

size_t web_json_token(const uint8_t *token, size_t token_len, char *out, size_t cap)
{
    static const char HEX[] = "0123456789abcdef";
    char hex[2 * 32 + 1];
    if (token_len > 32) token_len = 32;
    for (size_t i = 0; i < token_len; i++) {
        hex[2 * i] = HEX[token[i] >> 4];
        hex[2 * i + 1] = HEX[token[i] & 0x0F];
    }
    jw_t w;
    jw_begin(&w, out, cap, "token");
    jw_key(&w, "token");
    jw_quoted(&w, hex, 2 * token_len);
    return jw_end(&w);
}

size_t web_json_log(const char *text, size_t len, char *out, size_t cap)
{
    jw_t w;
    jw_begin(&w, out, cap, "log");
    jw_key(&w, "message");
    jw_quoted(&w, text, len);
    return jw_end(&w);
}

/* ====================================================================
 *  Разбор входящего: плоский объект
 * ==================================================================== */

typedef enum { JV_NONE = 0, JV_NULL, JV_BOOL, JV_NUM, JV_STR } jv_type_t;

typedef struct {
    uint8_t   type;
    long long num;        /* JV_NUM — целая часть, к нулю, как int() моста; JV_BOOL — 0 или 1 */
    char      str[40];    /* JV_STR, обрезанная строка помечена str_cut; метка — 32 знака */
    uint8_t   str_cut;
} jv_t;

typedef struct {
    const char *s;
    size_t n;
    size_t i;
} jr_t;

static void jr_ws(jr_t *r)
{
    while (r->i < r->n && (r->s[r->i] == ' ' || r->s[r->i] == '\t' ||
                           r->s[r->i] == '\n' || r->s[r->i] == '\r')) r->i++;
}

static int jr_lit(jr_t *r, const char *lit)
{
    size_t l = strlen(lit);
    if (r->i + l > r->n || memcmp(r->s + r->i, lit, l) != 0) return 0;
    r->i += l;
    return 1;
}

/** Строка в кавычках; экранирование разбирается. \\uXXXX вне ASCII и \\u0000 —
    «?»: нуль оборвал бы строку C, и "ping\\u0000" совпал бы с "ping", а у моста
    это другое имя. С «?» не совпадает ни одно имя и ни один ключ, как у моста */
static int jr_string(jr_t *r, char *buf, size_t cap, uint8_t *cut)
{
    size_t o = 0;
    if (cut) *cut = 0;
    if (r->i >= r->n || r->s[r->i] != '"') return 0;
    r->i++;
    while (r->i < r->n) {
        char c = r->s[r->i++];
        if (c == '"') { if (cap) buf[o < cap ? o : cap - 1] = 0; return 1; }
        if ((unsigned char)c < 0x20) return 0;
        if (c == '\\') {
            if (r->i >= r->n) return 0;
            char e = r->s[r->i++];
            switch (e) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': {
                if (r->i + 4 > r->n) return 0;
                unsigned v = 0;
                for (int k = 0; k < 4; k++) {
                    char h = r->s[r->i++];
                    v <<= 4;
                    if (h >= '0' && h <= '9') v |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') v |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v |= (unsigned)(h - 'A' + 10);
                    else return 0;
                }
                c = (v > 0 && v < 0x80) ? (char)v : '?';
                break;
            }
            default: return 0;
            }
        }
        if (o + 1 < cap) buf[o++] = c;
        else if (cut) *cut = 1;
    }
    return 0;
}

/** Число JSON: целая часть, дробь отбрасывается к нулю (как int() моста);
    экспонента — отказ: наш веб её не шлёт */
static int jr_number(jr_t *r, long long *out)
{
    int neg = 0;
    long long v = 0;
    size_t start;
    if (r->i < r->n && r->s[r->i] == '-') { neg = 1; r->i++; }
    start = r->i;
    while (r->i < r->n && r->s[r->i] >= '0' && r->s[r->i] <= '9') {
        if (v < 100000000000LL) v = v * 10 + (r->s[r->i] - '0');
        r->i++;
    }
    if (r->i == start) return 0;
    if (r->i < r->n && r->s[r->i] == '.') {
        r->i++;
        size_t f = r->i;
        while (r->i < r->n && r->s[r->i] >= '0' && r->s[r->i] <= '9') r->i++;
        if (r->i == f) return 0;
    }
    if (r->i < r->n && (r->s[r->i] == 'e' || r->s[r->i] == 'E')) return 0;
    *out = neg ? -v : v;
    return 1;
}

static int jr_value(jr_t *r, jv_t *v)
{
    jr_ws(r);
    memset(v, 0, sizeof(*v));
    if (r->i >= r->n) return 0;
    char c = r->s[r->i];
    if (c == '"') { v->type = JV_STR; return jr_string(r, v->str, sizeof(v->str), &v->str_cut); }
    if (c == 't') { v->type = JV_BOOL; v->num = 1; return jr_lit(r, "true"); }
    if (c == 'f') { v->type = JV_BOOL; v->num = 0; return jr_lit(r, "false"); }
    if (c == 'n') { v->type = JV_NULL; return jr_lit(r, "null"); }
    if (c == '-' || (c >= '0' && c <= '9')) { v->type = JV_NUM; return jr_number(r, &v->num); }
    return 0;     /* вложенный объект или массив — не наш формат */
}

/** Целое из значения, как int() моста: число, true/false, строка с целым */
static int jv_int(const jv_t *v, long long *out)
{
    if (v->type == JV_NUM || v->type == JV_BOOL) { *out = v->num; return 1; }
    if (v->type != JV_STR || v->str_cut) return 0;
    jr_t r = { v->str, strlen(v->str), 0 };
    jr_ws(&r);
    int neg = 0;
    if (r.i < r.n && (r.s[r.i] == '-' || r.s[r.i] == '+')) { neg = (r.s[r.i] == '-'); r.i++; }
    size_t start = r.i;
    long long x = 0;
    while (r.i < r.n && r.s[r.i] >= '0' && r.s[r.i] <= '9') {
        if (x < 100000000000LL) x = x * 10 + (r.s[r.i] - '0');
        r.i++;
    }
    if (r.i == start) return 0;
    jr_ws(&r);
    if (r.i != r.n) return 0;
    *out = neg ? -x : x;
    return 1;
}

/* Ключи, которые читает мост */
enum { K_CMD = 0, K_VALUE, K_MODE, K_OFFSET, K_SIZE, K_INDEX, K_HZ, K_BITS,
       K_PIN, K_TOKEN, K_REMEMBER, K_LABEL, K_HEAD, K_TURN, K_PARK, K_COUNT };
static const char *const KEYS[K_COUNT] = { "cmd", "value", "mode", "offset", "size", "index", "hz", "bits",
                                           "pin", "token", "remember", "label", "head", "turn", "park" };

/** Поля разрешения запуска (ADR-0048) — только ESP32 */
static void auth_fields(const jv_t *vals, web_cmd_t *out)
{
    memset(out->pin, 0, sizeof(out->pin));
    memset(out->token, 0, sizeof(out->token));
    memset(out->label, 0, sizeof(out->label));
    out->remember = 0;
    const jv_t *p = &vals[K_PIN];
    if (p->type != JV_NONE) {
        /* Слишком длинный или не строкой — «?»: не совпадёт ни с каким PIN,
           а попытку посчитают */
        if (p->type == JV_STR && !p->str_cut && strlen(p->str) < sizeof(out->pin) - 1) strcpy(out->pin, p->str);
        else strcpy(out->pin, "?");
        if (!out->pin[0]) strcpy(out->pin, "?");
    }
    const jv_t *t = &vals[K_TOKEN];
    if (t->type == JV_STR && !t->str_cut && strlen(t->str) == 32) {
        uint8_t ok = 1;
        for (int i = 0; i < 32 && ok; i++) {
            char c = t->str[i];
            if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) ok = 0;
            out->token[i] = c;
        }
        if (!ok) memset(out->token, 0, sizeof(out->token));
    }
    const jv_t *r = &vals[K_REMEMBER];
    out->remember = ((r->type == JV_BOOL || r->type == JV_NUM) && r->num != 0) ? 1u : 0u;
    const jv_t *l = &vals[K_LABEL];
    if (l->type == JV_STR) {
        size_t n = strlen(l->str);
        if (n > sizeof(out->label) - 1) n = sizeof(out->label) - 1;
        memcpy(out->label, l->str, n);
        out->label[n] = 0;
    }
}

/** Строка из списка → номер; нет ключа — −1; не строка или не из списка — 0 и отказ */
static int8_t pick(const jv_t *v, const char *const *names, int count, uint8_t *ok)
{
    if (v->type == JV_NONE) return -1;
    if (v->type == JV_STR && !v->str_cut) {
        for (int i = 0; i < count; i++) {
            if (strcmp(v->str, names[i]) == 0) return (int8_t)i;
        }
    }
    *ok = 0;
    return -1;
}

static int8_t flag(const jv_t *v, uint8_t *ok)
{
    if (v->type == JV_NONE) return -1;
    if (v->type == JV_BOOL) return v->num ? 1 : 0;
    *ok = 0;
    return -1;
}

/** Свет с телефона (ADR-0049): неизвестное значение — отказ, а не догадка */
static uint8_t lights_fields(const jv_t *vals, web_lights_cmd_t *out)
{
    uint8_t ok = 1;
    out->head = flag(&vals[K_HEAD], &ok);
    out->mode = pick(&vals[K_MODE], HEAD_MODES, HEAD_MODE_COUNT, &ok);
    out->turn = pick(&vals[K_TURN], TURNS, 4, &ok);
    out->park = flag(&vals[K_PARK], &ok);
    return ok;
}

/** Целое по ключу; ключа нет — dflt, если он задан (has_dflt), иначе отказ */
static int arg(const jv_t *vals, int k, int has_dflt, long long dflt, long long *out)
{
    if (vals[k].type == JV_NONE) {
        if (!has_dflt) return 0;
        *out = dflt;
        return 1;
    }
    return jv_int(&vals[k], out);
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF); }

uint8_t web_json_parse(const char *json, size_t len, web_cmd_t *out)
{
    jr_t r = { json, len, 0 };
    jv_t vals[K_COUNT];
    memset(vals, 0, sizeof(vals));

    jr_ws(&r);
    if (r.i >= r.n || r.s[r.i] != '{') return WEB_IN_BAD;
    r.i++;
    jr_ws(&r);
    if (r.i < r.n && r.s[r.i] == '}') {
        r.i++;
    } else {
        for (;;) {
            char key[24];
            uint8_t cut = 0;
            jr_ws(&r);
            if (!jr_string(&r, key, sizeof(key), &cut)) return WEB_IN_BAD;
            jr_ws(&r);
            if (r.i >= r.n || r.s[r.i] != ':') return WEB_IN_BAD;
            r.i++;
            jv_t v;
            if (!jr_value(&r, &v)) return WEB_IN_BAD;
            for (int k = 0; k < K_COUNT; k++) {
                if (!cut && strcmp(key, KEYS[k]) == 0) vals[k] = v;   /* повтор ключа — последний, как в dict */
            }
            jr_ws(&r);
            if (r.i < r.n && r.s[r.i] == ',') { r.i++; continue; }
            if (r.i < r.n && r.s[r.i] == '}') { r.i++; break; }
            return WEB_IN_BAD;
        }
    }
    jr_ws(&r);
    if (r.i != r.n) return WEB_IN_BAD;

    /* Мост: нет имени или имя неизвестно — пропустить с записью в журнал */
    if (vals[K_CMD].type != JV_STR || vals[K_CMD].str_cut) return WEB_IN_UNKNOWN;
    const char *name = vals[K_CMD].str;
    if (strcmp(name, "takeControl") == 0) return WEB_IN_TAKE_CONTROL;
    auth_fields(vals, out);
    if (strcmp(name, "hello") == 0) return WEB_IN_HELLO;
    if (strcmp(name, "lights") == 0) return lights_fields(vals, &out->lights) ? WEB_IN_LIGHTS : WEB_IN_BAD;
    const web_name_t *wn = 0;
    for (size_t i = 0; i < NAME_COUNT; i++) {
        if (strcmp(name, NAMES[i].name) == 0) wn = &NAMES[i];
    }
    if (!wn) return WEB_IN_UNKNOWN;

    /* Данные — как build_payload моста */
    out->cmd = wn->cmd;
    out->len = 0;
    long long v = 0;
    switch (wn->cmd) {
    case CMD_SET_GAS_VIRTUAL:
    case CMD_SET_BRAKE_VIRTUAL:
        if (!arg(vals, K_VALUE, 1, 0, &v)) return WEB_IN_BAD;
        if (v < 0) v = 0;
        if (v > 1023) v = 1023;
        put16(out->payload, (unsigned)v);
        out->len = 2;
        break;
    case CMD_SET_MODE:
        if (!arg(vals, K_MODE, 1, 0, &v)) return WEB_IN_BAD;
        out->payload[0] = (uint8_t)(v & 0xFF);
        out->len = 1;
        break;
    case CMD_SET_PARAM: {
        long long off = 0, size = 0, value = 0;
        if (!arg(vals, K_OFFSET, 0, 0, &off) || !arg(vals, K_SIZE, 0, 0, &size) ||
            !arg(vals, K_VALUE, 0, 0, &value)) return WEB_IN_BAD;
        if (off < 0 || off > 0xFFFF || size < 0 || size > 0xFF) return WEB_IN_BAD;
        uint32_t u = (uint32_t)(value & 0xFFFFFFFFLL);
        uint8_t n = (size == 1) ? 1 : (size == 2) ? 2 : (uint8_t)(size < 4 ? size : 4);
        put16(out->payload, (unsigned)off);
        out->payload[2] = (uint8_t)size;
        for (uint8_t i = 0; i < n; i++) out->payload[3 + i] = (uint8_t)(u >> (8 * i));
        out->len = (uint8_t)(3 + n);
        break;
    }
    case CMD_GET_PARAM:
        if (!arg(vals, K_INDEX, 1, 0, &v)) return WEB_IN_BAD;
        put16(out->payload, (unsigned)(v & 0xFFFF));
        out->len = 2;
        break;
    case CMD_SET_TELEM_RATE:
        if (!arg(vals, K_HZ, 1, 10, &v)) return WEB_IN_BAD;
        out->payload[0] = (uint8_t)(v & 0xFF);
        out->len = 1;
        break;
    case CMD_BENCH_OUTPUTS:
        /* Без битов (нет ключа или null) — выключить режим стенда (ADR-0028) */
        if (vals[K_BITS].type == JV_NONE || vals[K_BITS].type == JV_NULL) break;
        if (!jv_int(&vals[K_BITS], &v)) return WEB_IN_BAD;
        out->payload[0] = (uint8_t)(v & 0xFF);
        out->len = 1;
        break;
    default:
        break;     /* остальные команды без данных */
    }
    return WEB_IN_COMMAND;
}
