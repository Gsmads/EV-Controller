/**
 * @file svc_safety.cpp
 * @brief Супервизор движения (ADR-0029, ADR-0030, ADR-0048)
 */
#include "svc_safety.h"
#include "hal_system.h"
#include "cfg_settings.h"

static safety_state_t state;
static uint8_t        gas_zero;         /* газ сейчас ноль */
static uint32_t       gas_zero_since_ms;/* с какого момента */
static uint8_t        idle;           /* ШИМ и цель — ноль */
static uint32_t       idle_since_ms;  /* с какого момента */
static speed_motion_t motion;
static uint8_t        unlocked;       /* запуск разрешён (ADR-0048) */

void svc_safety_init(void)
{
    /* Защёлка E-STOP переживает сброс MCU (ADR-0033): родитель нажал
       E-STOP, мост переоткрыл порт — DTR сбросил контроллер. Намерение
       «стоять» не должно исчезнуть вместе с ОЗУ. После подачи питания
       проверка не проходит, и машина начинает с LOCKED. */
    /* Разрешение запуска не хранится (ADR-0048 п. 7): после сброса MCU
       его повторит пульт, пока он включён. Без настройки запуск разрешён
       всегда — как было до ADR-0048. */
    unlocked = cfg_settings_get()->start_lock ? 0u : 1u;
    uint8_t r;
    if (hal_system_retained_read(&r) && r == SAFETY_RETAINED_ESTOP) {
        state = SAFETY_ESTOP;
    } else {
        /* газ в полу при включении — не едем; без разрешения — тем более */
        state = unlocked ? SAFETY_LOCKED : SAFETY_START_LOCK;
        hal_system_retained_write(0);
    }
    gas_zero = 0;               /* отпущен ли газ, покажет первый такт */
    /* После сброса машина может катиться (сброс по питанию на ходу),
       поэтому отсчёт наката начинается с включения, а движение —
       неизвестно, пока не скажут датчики. */
    idle = 1;
    idle_since_ms = hal_system_millis();
    motion = SPEED_MOTION_UNKNOWN;
}

uint16_t svc_safety_release_ms(void)
{
    uint16_t t = cfg_settings_get()->uart_pedal_timeout_ms;
    return (t > SAFETY_RELEASE_MIN_MS) ? t : (uint16_t)SAFETY_RELEASE_MIN_MS;
}

safety_state_t svc_safety_update(uint16_t gas_effective)
{
    uint32_t now = hal_system_millis();

    /* Сколько газ уже отпущен. Считается во всех состояниях, поэтому
       после снятия E-STOP при давно отпущенном газе пауза не нужна. */
    if (gas_effective != 0) {
        gas_zero = 0;
    } else if (!gas_zero) {
        gas_zero = 1;
        gas_zero_since_ms = now;
    }

    /* Блокировка снимается, когда газ отпущен непрерывно дольше сторожа
       виртуальной педали. Одного нулевого такта мало: после сброса MCU
       виртуальный газ обнулён инициализацией, а клиент продолжает его
       повторять, и следующий повтор вёз бы машину. E-STOP так не
       снимается: только svc_safety_estop_release(). */
    if (state == SAFETY_LOCKED && gas_zero &&
        (uint32_t)(now - gas_zero_since_ms) >= svc_safety_release_ms()) {
        state = SAFETY_DRIVE;
    }
    return state;
}

void svc_safety_outputs(uint16_t pwm, uint16_t target, speed_motion_t m)
{
    /* Цель тоже учитывается: в такте, где газ уже нажат, а рампа ещё
       не сдвинула ШИМ с нуля, драйверы уже разрешены (svc_motor). */
    uint8_t now_idle = (pwm == 0 && target == 0) ? 1 : 0;
    if (now_idle && !idle) idle_since_ms = hal_system_millis();
    idle = now_idle;
    motion = m;
}

void svc_safety_estop(void)
{
    state = SAFETY_ESTOP;
    hal_system_retained_write(SAFETY_RETAINED_ESTOP);
}

uint8_t svc_safety_estop_release(uint16_t gas_effective)
{
    if (state != SAFETY_ESTOP) return 1;    /* снимать нечего */
    if (gas_effective != 0)    return 0;    /* газ нажат: снятие сдвинуло бы машину */
    /* ехать — после отпускания газа; без разрешения — не ехать вовсе */
    state = unlocked ? SAFETY_LOCKED : SAFETY_START_LOCK;
    hal_system_retained_write(0);
    return 1;
}

void svc_safety_rearm(void)
{
    if (state == SAFETY_DRIVE) state = SAFETY_LOCKED;
}

void svc_safety_unlock(void)
{
    unlocked = 1;
    if (state == SAFETY_START_LOCK) state = SAFETY_LOCKED;  /* газ — после отпускания */
}

void svc_safety_lock(void)
{
    unlocked = 0;
    if (state == SAFETY_LOCKED || state == SAFETY_DRIVE) state = SAFETY_START_LOCK;
}

uint8_t svc_safety_unlocked(void)
{
    return unlocked;
}

safety_state_t svc_safety_get_state(void)
{
    return state;
}

uint8_t svc_safety_is_standstill(void)
{
    if (!idle) return 0;
    switch (motion) {
        case SPEED_MOTION_STOPPED: return 1;
        case SPEED_MOTION_MOVING:  return 0;
        default:
            /* Датчики молчат: стоянка — только когда с остановки ШИМ
               прошло время наката. */
            return ((uint32_t)(hal_system_millis() - idle_since_ms) >= SAFETY_COAST_MS) ? 1 : 0;
    }
}

uint16_t svc_safety_faults(void)
{
    switch (state) {
        case SAFETY_ESTOP:  return SAFETY_FAULT_ESTOP;
        case SAFETY_LOCKED: return SAFETY_FAULT_INTERLOCK;
        default:            return 0;
    }
}
