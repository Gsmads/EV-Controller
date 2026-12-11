/**
 * @file lights.cpp
 * @brief Свет машины на ESP32 (ADR-0047 E3/E7, ADR-0049)
 */
#include "lights.h"

#include <string.h>

void lights_cfg_default(lights_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->relay[LIGHT_HEAD]  = 1;           /* ADR-0047 E7 */
    c->relay[LIGHT_LEFT]  = 2;
    c->relay[LIGHT_RIGHT] = 3;
    c->relay[LIGHT_STOP]  = 4;
    c->relay[LIGHT_PARK]  = 5;           /* ADR-0049 */
    c->input[STALK_UP]   = 1;            /* рычаг не прозвонён: умолчание выдумано */
    c->input[STALK_DOWN] = 2;
    c->input[STALK_PUSH] = 3;
    c->input[STALK_PULL] = 4;
    c->turn_per_min = 90;                /* ADR-0047 E3 */
    c->stop_unknown = 1;                 /* ADR-0049: без телеметрии стоп горит */
    c->head_closures[HEAD_MAX]   = 1;    /* владелец 10.12.2026: максимум, меньше, мигание */
    c->head_closures[HEAD_LOW]   = 2;
    c->head_closures[HEAD_BLINK] = 3;
    c->flash.gap_ms   = 300;             /* выдумано, уточнить на фонаре (CLAUDE.md §8) */
    c->flash.on_ms    = 300;
    c->flash.reset_ms = 3000;
    c->flash.modes    = 3;
    c->flash.wraps    = 0;               /* неизвестно — безопаснее считать, что нет */
}

/** Номера 1…n без повторов; 0 — не подключено, таких сколько угодно */
static uint8_t numbers_ok(const uint8_t *v, int count, uint8_t n)
{
    for (int i = 0; i < count; i++) {
        if (v[i] > n) return 0;
        for (int j = 0; j < i; j++) {
            if (v[i] && v[i] == v[j]) return 0;
        }
    }
    return 1;
}

uint8_t lights_cfg_check(const lights_cfg_t *c)
{
    if (!numbers_ok(c->relay, LIGHT_FN_COUNT, LIGHTS_IO)) return LIGHTS_BAD_RELAY;
    if (!numbers_ok(c->input, STALK_COUNT, LIGHTS_IO)) return LIGHTS_BAD_INPUT;
    if (c->turn_per_min < LIGHTS_TURN_MIN || c->turn_per_min > LIGHTS_TURN_MAX) return LIGHTS_BAD_RATE;
    const flash_cfg_t *f = &c->flash;
    if (f->gap_ms < 50 || f->gap_ms > 2000 || f->on_ms < 50 || f->on_ms > 5000 ||
        f->reset_ms < (uint32_t)f->gap_ms + 100u || f->reset_ms > 20000) return LIGHTS_BAD_FLASH;
    if (f->modes < 1 || f->modes > FLASH_MODES_MAX) return LIGHTS_BAD_MODES;
    for (int m = 0; m < HEAD_MODE_COUNT; m++) {
        if (c->head_closures[m] < 1 || c->head_closures[m] > f->modes) return LIGHTS_BAD_MODES;
    }
    if (c->stop_unknown > 1 || f->wraps > 1) return LIGHTS_BAD_FLAG;
    return LIGHTS_CFG_OK;
}

void lights_init(lights_t *l, const lights_cfg_t *c, uint32_t now_ms)
{
    memset(l, 0, sizeof(*l));
    l->cfg = *c;
    l->head_mode = HEAD_LOW;             /* без рычага — ближний */
    flashlight_init(&l->head, &c->flash, now_ms);
    l->stop_why = STOP_UNKNOWN;
    l->pending = 0xFF;                   /* первое чтение тоже ждёт, пока устоится */
    l->pending_since = now_ms;
}

void lights_apply_cfg(lights_t *l, const lights_cfg_t *c, uint32_t now_ms)
{
    l->cfg = *c;
    /* Другие времена — другой фонарь: что горит, неизвестно, заново через сброс */
    flashlight_init(&l->head, &c->flash, now_ms);
    /* Другие входы — положение рычага читается заново, как после включения */
    l->stalk_known = 0;
    l->pending = 0xFF;
    l->pending_since = now_ms;
}

/** Входы → положения рычага по настройке */
static uint8_t stalk_from_inputs(const lights_cfg_t *c, uint8_t closed)
{
    uint8_t s = 0;
    for (int p = 0; p < STALK_COUNT; p++) {
        uint8_t in = c->input[p];
        if (in && (closed >> (in - 1)) & 1u) s = (uint8_t)(s | (1u << p));
    }
    return s;
}

static void set_turn(lights_t *l, uint8_t turn, uint32_t now_ms)
{
    if (turn == l->turn) return;
    l->turn = turn;
    l->turn_since = now_ms;              /* первая вспышка — сразу */
}

/** Рычаг принят: что изменилось, то и действует (главнее последнее действие) */
static void stalk_accept(lights_t *l, uint8_t s, uint32_t now_ms)
{
    uint8_t first = !l->stalk_known;
    uint8_t was = l->stalk;
    l->stalk = s;
    l->stalk_known = 1;

    uint8_t up = (s >> STALK_UP) & 1u, down = (s >> STALK_DOWN) & 1u;
    l->stalk_error = (up && down) ? 1u : 0u;
    uint8_t turn_moved = first || ((s ^ was) & ((1u << STALK_UP) | (1u << STALK_DOWN)));
    if (turn_moved && !l->stalk_error) {
        set_turn(l, up ? TURN_RIGHT : down ? TURN_LEFT : TURN_OFF, now_ms);
    }
    if (first || ((s ^ was) & (1u << STALK_PUSH))) {
        l->head_mode = (s & (1u << STALK_PUSH)) ? HEAD_MAX : HEAD_LOW;
    }
    /* На себя — только нажатием: зажатое при включении фару не трогает */
    if (!first && (s & (1u << STALK_PULL)) && !(was & (1u << STALK_PULL))) {
        l->head_on = (uint8_t)!l->head_on;
    }
}

void lights_inputs(lights_t *l, uint8_t ok, uint8_t closed, uint32_t now_ms)
{
    l->raw_ok = ok ? 1u : 0u;
    if (!ok) return;                     /* не прочитали — рычаг прежний */
    l->raw = (uint8_t)(closed & 0x3Fu);
    uint8_t s = stalk_from_inputs(&l->cfg, l->raw);
    if (l->stalk_known && s == l->stalk) {
        l->pending = s;                  /* вернулось к принятому — дребезг кончился */
        l->pending_since = now_ms;
        return;
    }
    if (s != l->pending) {               /* новое положение: ждём, пока устоится */
        l->pending = s;
        l->pending_since = now_ms;
        return;
    }
    if ((uint32_t)(now_ms - l->pending_since) >= LIGHTS_DEBOUNCE_MS) stalk_accept(l, s, now_ms);
}

void lights_nano(lights_t *l, uint8_t known, uint16_t brake_effective, uint8_t estop)
{
    l->nano_known = known ? 1u : 0u;
    l->braking = (known && brake_effective > 0) ? 1u : 0u;
    l->estop = (known && estop) ? 1u : 0u;
}

void lights_head(lights_t *l, uint8_t on)
{
    l->head_on = on ? 1u : 0u;
}

void lights_head_mode(lights_t *l, uint8_t mode)
{
    if (mode < HEAD_MODE_COUNT) l->head_mode = mode;
}

void lights_turn(lights_t *l, uint8_t turn, uint32_t now_ms)
{
    if (turn <= TURN_HAZARD) set_turn(l, turn, now_ms);
}

void lights_park(lights_t *l, uint8_t on)
{
    l->park = on ? 1u : 0u;
}

void lights_test_relay(lights_t *l, uint8_t on, uint32_t now_ms)
{
    l->test = 1;
    l->test_on = on ? 1u : 0u;
    l->test_gap = 0;
    l->test_last = now_ms;
}

void lights_test_gap(lights_t *l, uint16_t ms, uint32_t now_ms)
{
    if (ms < 10 || ms > 10000) return;
    l->test = 1;
    l->test_gap = 1;
    l->test_gap_since = now_ms;
    l->test_gap_ms = ms;
    l->test_last = now_ms;
}

void lights_test_end(lights_t *l, uint32_t now_ms)
{
    if (!l->test) return;
    l->test = 0;
    l->test_gap = 0;
    /* Что фонарь показывает после ручных разрывов, ESP32 не знает: заново */
    flashlight_init(&l->head, &l->cfg.flash, now_ms);
}

void lights_tick(lights_t *l, uint32_t now_ms)
{
    if (l->test && (uint32_t)(now_ms - l->test_last) >= LIGHTS_TEST_IDLE_MS) lights_test_end(l, now_ms);
    if (l->test && l->test_gap && (uint32_t)(now_ms - l->test_gap_since) >= l->test_gap_ms) {
        l->test_gap = 0;                 /* разрыв кончился — замкнуть */
        l->test_on = 1;
    }

    /* Фара */
    flashlight_set(&l->head, l->head_on ? l->cfg.head_closures[l->head_mode] : 0u);
    flashlight_tick(&l->head, now_ms);
    uint8_t head_relay = l->test ? (uint8_t)(l->test_on && !l->test_gap) : flashlight_relay(&l->head);

    /* Поворотники: период 60000 / частота, горит первую половину */
    uint32_t period = 60000u / (l->cfg.turn_per_min ? l->cfg.turn_per_min : 90u);
    uint8_t flash = (l->turn != TURN_OFF) && ((uint32_t)(now_ms - l->turn_since) % period) < period / 2u;

    /* Стоп-сигнал */
    if (!l->nano_known) l->stop_why = STOP_UNKNOWN;
    else if (l->estop) l->stop_why = STOP_ESTOP;
    else if (l->braking) l->stop_why = STOP_BRAKE;
    else l->stop_why = STOP_NONE;
    uint8_t stop = (l->stop_why == STOP_UNKNOWN) ? l->cfg.stop_unknown : (l->stop_why != STOP_NONE);

    uint8_t out = 0;
    if (head_relay) out |= 1u << LIGHT_HEAD;
    if (flash && (l->turn == TURN_LEFT || l->turn == TURN_HAZARD)) out |= 1u << LIGHT_LEFT;
    if (flash && (l->turn == TURN_RIGHT || l->turn == TURN_HAZARD)) out |= 1u << LIGHT_RIGHT;
    if (stop) out |= 1u << LIGHT_STOP;
    if (l->park || l->head_on) out |= 1u << LIGHT_PARK;
    l->out = out;
}

uint8_t lights_relays(const lights_t *l)
{
    uint8_t r = 0;
    for (int f = 0; f < LIGHT_FN_COUNT; f++) {
        uint8_t n = l->cfg.relay[f];
        if (n && n <= LIGHTS_IO && (l->out >> f) & 1u) r = (uint8_t)(r | (1u << (n - 1)));
    }
    return r;
}
