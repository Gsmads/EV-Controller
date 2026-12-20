/**
 * @file dash.cpp
 * @brief Что показывает круглый дисплей (ADR-0054)
 */
#include "dash.h"
#include "nano_link.h"
#include "lights.h"
#include "app_protocol.h"

#include <stdio.h>
#include <string.h>

static void put(char *dst, const char *src)
{
    strncpy(dst, src, DASH_TEXT_MAX - 1);
    dst[DASH_TEXT_MAX - 1] = 0;
}

/** Режим вождения: надпись в плашке и цвет */
static void mode_chip(uint8_t mode, const char **text, uint8_t *color)
{
    switch (mode) {
    case DASH_MODE_LOCKED:    *text = "БЛОКИРОВКА"; *color = DASH_COLOR_DIM;     break;
    case DASH_MODE_NEUTRAL:   *text = "НЕЙТРАЛЬ";   *color = DASH_COLOR_PARK;    break;
    case DASH_MODE_HANDBRAKE: *text = "РУЧНИК";     *color = DASH_COLOR_PARK;    break;
    case DASH_MODE_ECO:       *text = "ЭКО";        *color = DASH_COLOR_ECO;     break;
    case DASH_MODE_NORMAL:    *text = "НОРМА";      *color = DASH_COLOR_NORMAL;  break;
    case DASH_MODE_SPORT:     *text = "СПОРТ";      *color = DASH_COLOR_SPORT;   break;
    case DASH_MODE_REVERSE:   *text = "НАЗАД";      *color = DASH_COLOR_REVERSE; break;
    case DASH_MODE_PARENT:    *text = "РОДИТЕЛЬ";   *color = DASH_COLOR_PARENT;  break;
    case DASH_MODE_FAILSAFE:  *text = "АВАРИЙНЫЙ";  *color = DASH_COLOR_ALARM;   break;
    default:                  *text = "РЕЖИМ ?";    *color = DASH_COLOR_DIM;     break;
    }
}

static char lever_gear(uint8_t lever)
{
    switch (lever) {
    case DASH_LEVER_P:  return 'P';
    case DASH_LEVER_R:  return 'R';
    case DASH_LEVER_F1: return '1';
    case DASH_LEVER_F2: return '2';
    default:            return 0;      /* в пути, ошибка монтажа, не прочитан, неверная настройка */
    }
}

/** Скорость известна, если хоть одно колесо давало измерения (svc_speed: NO_DATA —
    «стоим или датчика нет, различить нельзя») */
static uint8_t speed_known(uint8_t sensors)
{
    uint8_t l = (uint8_t)(sensors & TLM_SENSORS_WHEEL_L_MASK);
    uint8_t r = (uint8_t)((sensors & TLM_SENSORS_WHEEL_R_MASK) >> TLM_SENSORS_WHEEL_R_SHIFT);
    return (l != DASH_SPEED_NO_DATA || r != DASH_SPEED_NO_DATA) ? 1u : 0u;
}

/** «4,7»; от 100 км/ч дробная часть не помещается в круг крупным шрифтом */
static void speed_text(uint16_t x10, char *i, size_t icap, char *f, size_t fcap)
{
    snprintf(i, icap, "%u", (unsigned)(x10 / 10u));
    if (x10 < 1000u) snprintf(f, fcap, ",%u", (unsigned)(x10 % 10u));
    else f[0] = 0;
}

void dash_init(dash_t *d, uint32_t now_ms)
{
    memset(d, 0, sizeof(*d));
    d->boot_ms = now_ms;
}

void dash_update(dash_t *d, const dash_input_t *in, uint32_t now_ms, dash_view_t *out)
{
    memset(out, 0, sizeof(*out));
    strcpy(out->speed_int, "—");
    out->accent = DASH_COLOR_DIM;

    /* ---- Связи нет или кадр не разобран: состояние машины неизвестно ---- */
    if (in->link != NANO_LINK_ALIVE) {
        if (in->link == NANO_LINK_NEVER && (uint32_t)(now_ms - d->boot_ms) < DASH_BOOT_MS) {
            out->screen = DASH_SCREEN_BOOT;
            put(out->line, "ищу Nano");
            return;
        }
        out->screen = DASH_SCREEN_NO_LINK;
        put(out->line, "Nano не отвечает");
    } else if (in->tlm == NANO_TLM_OTHER_VERSION) {
        out->screen = DASH_SCREEN_OTHER_VERSION;
        out->accent = DASH_COLOR_WARN;
        put(out->chip, "ОБНОВИТЕ");
        out->chip_color = DASH_COLOR_WARN;
        snprintf(out->line, sizeof(out->line), "Nano v%u, нужна v%u",
                 (unsigned)in->tlm_major, (unsigned)PROTO_VERSION_MAJOR);
    } else if (in->tlm != NANO_TLM_OK) {
        out->screen = DASH_SCREEN_NO_LINK;
        put(out->line, "нет телеметрии");
    }
    if (out->screen == DASH_SCREEN_NO_LINK) {
        put(out->chip, "НЕТ СВЯЗИ");
        out->chip_color = DASH_COLOR_ALARM;
    }

    /* Стрелки — в такт лампам: на всех экранах, кроме заставки */
    out->turn_left = (in->lamps & (1u << LIGHT_LEFT)) ? 1u : 0u;
    out->turn_right = (in->lamps & (1u << LIGHT_RIGHT)) ? 1u : 0u;
    if (out->screen == DASH_SCREEN_NO_LINK || out->screen == DASH_SCREEN_OTHER_VERSION) return;

    /* ---- Свежая телеметрия нашей версии ---- */
    uint8_t safety = (uint8_t)(in->state & TLM_STATE_SAFETY_MASK);
    uint8_t lever = (uint8_t)(in->lever_link & TLM_LEVER_MASK);
    uint8_t known = speed_known(in->sensors);
    if (known) {
        out->speed_known = 1;
        out->speed_x10 = in->speed_kmh_x10;
        speed_text(in->speed_kmh_x10, out->speed_int, sizeof(out->speed_int),
                   out->speed_frac, sizeof(out->speed_frac));
        if (!d->peak_known || in->speed_kmh_x10 > d->peak_x10) d->peak_x10 = in->speed_kmh_x10;
        d->peak_known = 1;
    }
    out->gear = lever_gear(lever);

    const char *chip;
    uint8_t color;
    mode_chip(in->drive_mode, &chip, &color);
    if (lever == DASH_LEVER_MULTI) { chip = "СБОЙ РЫЧАГА"; color = DASH_COLOR_ALARM; }
    else if (lever == DASH_LEVER_UNKNOWN) { chip = "РЫЧАГ ?"; color = DASH_COLOR_WARN; }
    else if (lever == DASH_LEVER_CONFIG) { chip = "НАСТРОЙКА РЫЧАГА"; color = DASH_COLOR_ALARM; }
    out->accent = color;
    put(out->chip, chip);
    out->chip_color = color;
    if (in->faults & DASH_FAULT_BENCH) {         /* стенд — режим, а не отказ: дуга по режиму */
        put(out->chip, "СТЕНД");
        out->chip_color = DASH_COLOR_WARN;
    }

    if ((in->faults & DASH_FAULT_ESTOP) || safety == DASH_SAFETY_ESTOP) {
        out->screen = DASH_SCREEN_ESTOP;
        out->accent = DASH_COLOR_ALARM;
        out->chip[0] = 0;
    } else if (safety == DASH_SAFETY_START_LOCK) {
        out->screen = DASH_SCREEN_START_LOCK;
        out->accent = DASH_COLOR_PARENT;
        out->chip[0] = 0;
    } else if (safety == DASH_SAFETY_LOCKED && in->gas_effective > 0) {
        /* Без газа блокировка — пауза в доли секунды (ADR-0030): экран не мигает */
        out->screen = DASH_SCREEN_INTERLOCK;
    } else if (lever == DASH_LEVER_P && (in->state & TLM_STATE_STANDSTILL)) {
        out->screen = DASH_SCREEN_PARK;
        out->accent = DASH_COLOR_PARK;
        if (!(in->faults & DASH_FAULT_BENCH)) {
            if (safety == DASH_SAFETY_DRIVE) { put(out->chip, "ГОТОВ"); out->chip_color = DASH_COLOR_READY; }
            else { put(out->chip, "ЖДИТЕ"); out->chip_color = DASH_COLOR_WARN; }
        }
        if (in->ip[0]) {
            out->wifi = 1;
            memcpy(out->line, in->ip, sizeof(in->ip));
            out->line[sizeof(in->ip) - 1] = 0;
        }
        if (d->peak_known) {
            char i[8], f[4];
            speed_text(d->peak_x10, i, sizeof(i), f, sizeof(f));
            if (!f[0]) snprintf(f, sizeof(f), ",%u", (unsigned)(d->peak_x10 % 10u));
            snprintf(out->peak, sizeof(out->peak), "макс. %s%s км/ч", i, f);
        }
    } else {
        out->screen = DASH_SCREEN_DRIVE;
        out->head = in->head_on ? 1u : 0u;
        out->phone = in->remote ? 1u : 0u;
    }
}
