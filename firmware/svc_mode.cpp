/**
 * @file svc_mode.cpp
 * @brief Режимы движения от рычага (ADR-0040)
 */
#include "svc_mode.h"
#include "cfg_board.h"
#include "hal_system.h"

static lever_pos_t last_sample;   /* прошлый отсчёт, для антидребезга */
static lever_pos_t stable;        /* два отсчёта подряд совпали */
static lever_pos_t effective;     /* после правила «в пути» */
static uint8_t     invalid_timing;
static uint32_t    invalid_since_ms;
static uint8_t     cur_reverse;   /* применённое направление */
static uint8_t     dir_pause;
static uint32_t    dir_changed_ms;
static uint8_t     was_park;
static uint8_t     reported;

void svc_mode_init(void)
{
    last_sample = stable = LEVER_UNKNOWN;
    effective = LEVER_P;
    invalid_timing = 0;
    cur_reverse = 0;
    dir_pause = 0;
    was_park = 1;
    reported = DRIVE_MODE_NEUTRAL;
}

/** Регистр входов → позиция. Выбранная позиция — 0 при PANEL_ACTIVE_LOW. */
static lever_pos_t decode(uint8_t port1, uint8_t ok)
{
    if (!ok) return LEVER_UNKNOWN;
    uint8_t sel = PANEL_ACTIVE_LOW ? (uint8_t)~port1 : port1;
    uint8_t n = 0;
    lever_pos_t p = LEVER_NONE;
    if (sel & (1u << PANEL_BIT_P))  { n++; p = LEVER_P;  }
    if (sel & (1u << PANEL_BIT_R))  { n++; p = LEVER_R;  }
    if (sel & (1u << PANEL_BIT_F1)) { n++; p = LEVER_F1; }
    if (sel & (1u << PANEL_BIT_F2)) { n++; p = LEVER_F2; }
    return (n > 1) ? LEVER_MULTI : p;
}

void svc_mode_lever_sample(uint8_t port1, uint8_t ok)
{
    lever_pos_t s = decode(port1, ok);
    if (s == last_sample) stable = s;   /* два отсчёта подряд — позиция */
    last_sample = s;
}

mode_decision_t svc_mode_update(uint8_t standstill, uint8_t limit_eco)
{
#if !BOARD_HAS_LEVER
    stable = LEVER_F1;                   /* стенд без рычага: всегда «вперёд 1» */
#endif
    uint32_t now = hal_system_millis();

    /* Рычаг в пути, две позиции или входы не прочитаны: до 0,3 с держим
       прошлую позицию, дальше — P. До первой позиции — P с самого начала. */
    if (stable == LEVER_P || stable == LEVER_R || stable == LEVER_F1 || stable == LEVER_F2) {
        effective = stable;
        invalid_timing = 0;
    } else {
        if (!invalid_timing) {
            invalid_timing = 1;
            invalid_since_ms = now;
        }
        if ((uint32_t)(now - invalid_since_ms) >= SVC_MODE_TRANSIT_MS) effective = LEVER_P;
    }

    mode_decision_t d;
    d.park  = (effective == LEVER_P) ? 1 : 0;
    d.hold  = 0;
    d.rearm = 0;

    /* Из P в движение — только после отпускания газа (ТЗ §6.4) */
    if (!d.park && was_park) d.rearm = 1;
    was_park = d.park;

    /* Вперёд ↔ назад — только через остановку и паузу (ТЗ §6.1). P
       направление не меняет. */
    uint8_t want = (effective == LEVER_R) ? 1 : (d.park ? cur_reverse : 0);
    if (want != cur_reverse) {
        d.hold = 1;
        if (standstill) {
            cur_reverse    = want;
            dir_pause      = 1;
            dir_changed_ms = now;
            d.rearm        = 1;
        }
    }
    if (dir_pause) {
        if ((uint32_t)(now - dir_changed_ms) < SVC_MODE_DIR_PAUSE_MS) d.hold = 1;
        else dir_pause = 0;
    }
    d.reverse = cur_reverse;

    const settings_t *s = cfg_settings_get();
    switch (effective) {
        case LEVER_R:  d.profile = DRIVE_MODE_REVERSE; break;
        case LEVER_F1: d.profile = limit_eco ? (uint8_t)DRIVE_MODE_ECO : s->lever_f1_profile; break;
        case LEVER_F2: d.profile = limit_eco ? (uint8_t)DRIVE_MODE_ECO : s->lever_f2_profile; break;
        default:       d.profile = DRIVE_MODE_NEUTRAL; break;   /* P: STOP, моторы свободны */
    }
    reported = d.profile;
    return d;
}

lever_pos_t svc_mode_lever(void)
{
    return stable;
}

uint8_t svc_mode_reported(void)
{
    return reported;
}
