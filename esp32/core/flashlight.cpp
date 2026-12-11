/**
 * @file flashlight.cpp
 * @brief Фара-фонарь: режим выбирается разрывами питания (ADR-0049)
 */
#include "flashlight.h"

#include <string.h>

void flashlight_init(flashlight_t *f, const flash_cfg_t *cfg, uint32_t now_ms)
{
    memset(f, 0, sizeof(*f));
    f->cfg = *cfg;
    if (f->cfg.modes < 1) f->cfg.modes = 1;
    if (f->cfg.modes > FLASH_MODES_MAX) f->cfg.modes = FLASH_MODES_MAX;
    f->phase = FLASH_RESETTING;          /* что было до включения ESP32 — неизвестно */
    f->since = now_ms;
}

void flashlight_set(flashlight_t *f, uint8_t target)
{
    if (target > f->cfg.modes) return;
    f->target = target;
}

uint8_t flashlight_relay(const flashlight_t *f)
{
    return (f->phase == FLASH_SETTLING || f->phase == FLASH_ON) ? 1u : 0u;
}

uint8_t flashlight_mode(const flashlight_t *f)
{
    return flashlight_relay(f) ? f->mode : 0u;
}

uint8_t flashlight_busy(const flashlight_t *f)
{
    if (!f->target) return flashlight_relay(f);
    return (flashlight_relay(f) && f->mode == f->target) ? 0u : 1u;
}

static void start_reset(flashlight_t *f, uint32_t now_ms)
{
    f->phase = FLASH_RESETTING;
    f->since = now_ms;
}

void flashlight_tick(flashlight_t *f, uint32_t now_ms)
{
    /* За один такт может пройти несколько фаз: сброс кончился — сразу
       включить. Каждая фаза либо ждёт, либо переходит дальше; петли нет. */
    for (int step = 0; step < 4; step++) {
        uint32_t el = now_ms - f->since;
        switch (f->phase) {
        case FLASH_RESETTING:
            if (el < f->cfg.reset_ms) return;
            f->phase = FLASH_OFF;
            f->mode = 0;
            break;
        case FLASH_OFF:
            if (!f->target) return;
            f->phase = FLASH_SETTLING;      /* после сброса — первый режим */
            f->mode = 1;
            f->since = now_ms;
            break;
        case FLASH_SETTLING:
            if (!f->target) { start_reset(f, now_ms); return; }
            if (el < f->cfg.on_ms) return;
            f->phase = FLASH_ON;
            break;
        case FLASH_ON:
            if (!f->target) { start_reset(f, now_ms); return; }
            if (f->target == f->mode) return;
            if (f->target > f->mode || f->cfg.wraps) {
                f->phase = FLASH_GAP;       /* вперёд или по кругу — коротким разрывом */
                f->since = now_ms;
            } else {
                start_reset(f, now_ms);     /* назад без круга — только сбросом */
            }
            return;
        case FLASH_GAP:
            /* Выключили посреди разрыва — это уже сброс, отсчёт с размыкания.
               Короче gap_ms разрыв не бывает: слишком короткий фонарь мог бы
               и не заметить. */
            if (!f->target) { f->phase = FLASH_RESETTING; return; }
            if (el < f->cfg.gap_ms) return;
            f->mode = (f->mode < f->cfg.modes) ? (uint8_t)(f->mode + 1) : 1u;
            f->phase = FLASH_SETTLING;
            f->since = now_ms;
            break;
        default:
            start_reset(f, now_ms);
            return;
        }
    }
}
