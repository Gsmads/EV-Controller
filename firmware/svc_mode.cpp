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

static_assert(LEVER_P == 0 && LEVER_R == 1 && LEVER_F1 == 2 && LEVER_F2 == 3,
              "decode() берёт позицию по номеру входа в списке din_lever_*");

/**
 * @brief Регистр входов → позиция по настройкам din_* (ADR-0057)
 *
 * Вход включён, когда его уровень совпадает с его битом din_active_high.
 * Связка проверяется при каждом чтении, потому что поля меняются по одному
 * и реестр её не проверяет. LEVER_CONFIG — два положения на одном входе,
 * номер входа за пределами порта, ни одного назначенного входа или разная
 * полярность у назначенных входов. Одна полярность на весь рычаг — ради
 * отказа в безопасную сторону: отвалился общий провод рычага, подтяжки
 * подняли все входы в 1, и это либо «ничего не замкнуто» (включены нулём),
 * либо «замкнуто несколько» (включены единицей) — оба ведут в P. При
 * разной полярности такой обрыв читался бы одним из положений, в том числе R.
 */
static lever_pos_t decode(uint8_t port1, uint8_t ok)
{
    if (!ok) return LEVER_UNKNOWN;
    const settings_t *s = cfg_settings_get();
    const uint8_t in[4] = { s->din_lever_p, s->din_lever_r,
                            s->din_lever_f1, s->din_lever_f2 };
    const uint8_t active = (uint8_t)~(port1 ^ s->din_active_high);
    uint8_t used = 0;              /* маска назначенных входов */
    uint8_t n = 0;
    lever_pos_t p = LEVER_NONE;
    for (uint8_t i = 0; i < 4; i++) {
        if (in[i] == DIN_NONE) continue;          /* положения нет на рычаге */
        if (in[i] >= DIN_COUNT) return LEVER_CONFIG;
        const uint8_t bit = (uint8_t)(1u << in[i]);
        if (used & bit) return LEVER_CONFIG;      /* два положения на одном входе */
        used |= bit;
        if (active & bit) { n++; p = (lever_pos_t)i; }
    }
    const uint8_t high = (uint8_t)(s->din_active_high & used);
    if (used == 0 || (high != 0 && high != used)) return LEVER_CONFIG;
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
