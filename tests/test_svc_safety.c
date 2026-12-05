/**
 * @file test_svc_safety.c
 * @brief Супервизор движения: защёлка E-STOP и блокировка старта
 *
 * ADR-0029: E-STOP — состояние, а не значение педали; снимается только
 * явной командой и только при отпущенном газе.
 * ADR-0030: после включения, снятия E-STOP и смены настроек ехать можно
 * лишь после того, как газ хоть раз стал нулём.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include "../firmware/svc_safety.h"

static int pass = 0, fail = 0;

static uint32_t now_ms = 1000;
uint32_t hal_system_millis(void) { return now_ms; }
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

void test_power_up_with_gas_pressed_stays_locked(void) {
    printf("--- test_power_up_with_gas_pressed_stays_locked ---\n");
    svc_safety_init();
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "после включения — блокировка");
    for (int i = 0; i < 100; i++) svc_safety_update(800);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "газ в полу с включения — машина не едет");
    ASSERT_EQ(SAFETY_FAULT_INTERLOCK, svc_safety_faults() & SAFETY_FAULT_INTERLOCK,
              "в телеметрии видно: ждём отпускания газа");
    svc_safety_update(0);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "газ отпущен — можно ехать");
    ASSERT_EQ(0, svc_safety_faults(), "отказов нет");
    svc_safety_update(800);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "нажатие после отпускания — едем");
}

void test_estop_latches(void) {
    printf("--- test_estop_latches ---\n");
    svc_safety_init();
    svc_safety_update(0);
    svc_safety_estop();
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "E-STOP — отдельное состояние");
    for (int i = 0; i < 1000; i++) svc_safety_update(0);   /* 10 с */
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "через 10 с E-STOP держится сам");
    ASSERT_EQ(SAFETY_FAULT_ESTOP, svc_safety_faults() & SAFETY_FAULT_ESTOP, "и виден в телеметрии");
}

void test_estop_release_needs_gas_released(void) {
    printf("--- test_estop_release_needs_gas_released ---\n");
    svc_safety_init();
    svc_safety_update(0);
    svc_safety_estop();
    ASSERT_EQ(0, svc_safety_estop_release(500), "газ нажат — снять нельзя");
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "E-STOP остался");
    ASSERT_EQ(1, svc_safety_estop_release(0), "газ отпущен — снят");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "после снятия — снова блокировка старта");
    svc_safety_update(0);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "газ ноль — можно ехать");
}

void test_estop_release_when_not_latched_is_harmless(void) {
    printf("--- test_estop_release_when_not_latched_is_harmless ---\n");
    svc_safety_init();
    svc_safety_update(0);
    ASSERT_EQ(1, svc_safety_estop_release(0), "снимать нечего — тоже успех");
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "состояние не изменилось");
}

void test_rearm_on_settings_change(void) {
    printf("--- test_rearm_on_settings_change ---\n");
    svc_safety_init();
    svc_safety_update(0);
    svc_safety_update(600);
    svc_safety_rearm();
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "смена настроек на ходу — блокировка");
    svc_safety_update(600);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "газ не отпускали — не едем");
    svc_safety_update(0);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "отпустили — едем");
}

void test_rearm_does_not_clear_estop(void) {
    printf("--- test_rearm_does_not_clear_estop ---\n");
    svc_safety_init();
    svc_safety_estop();
    svc_safety_rearm();
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "смена настроек E-STOP не снимает");
}

void test_standstill(void) {
    printf("--- test_standstill ---\n");
    svc_safety_init();
    svc_safety_outputs(0, 0, SPEED_MOTION_STOPPED);
    ASSERT_EQ(1, svc_safety_is_standstill(), "ШИМ и цель 0, колёса стоят — стоянка");
    svc_safety_outputs(120, 200, SPEED_MOTION_MOVING);
    ASSERT_EQ(0, svc_safety_is_standstill(), "ШИМ не ноль — не стоянка");
    svc_safety_outputs(0, 200, SPEED_MOTION_STOPPED);
    ASSERT_EQ(0, svc_safety_is_standstill(),
              "ШИМ ещё ноль, но цель уже есть — драйверы разрешены, не стоянка");
    svc_safety_outputs(0, 0, SPEED_MOTION_MOVING);
    ASSERT_EQ(0, svc_safety_is_standstill(), "колёса катятся накатом — не стоянка");
}

void test_standstill_with_silent_sensors(void) {
    printf("--- test_standstill_with_silent_sensors ---\n");
    /* Датчики скорости молчат: колесо без данных — не «стоит». Стоянкой
       считается момент через SAFETY_COAST_MS после остановки ШИМ. */
    now_ms = 1000;
    svc_safety_init();
    svc_safety_outputs(0, 0, SPEED_MOTION_UNKNOWN);
    ASSERT_EQ(0, svc_safety_is_standstill(),
              "сразу после включения — неизвестно, катится ли машина (сброс на ходу)");
    now_ms += SAFETY_COAST_MS;
    svc_safety_outputs(0, 0, SPEED_MOTION_UNKNOWN);
    ASSERT_EQ(1, svc_safety_is_standstill(), "через время наката — стоянка");

    svc_safety_outputs(300, 300, SPEED_MOTION_UNKNOWN);      /* поехали */
    now_ms += 5000;
    svc_safety_outputs(0, 0, SPEED_MOTION_UNKNOWN);          /* ШИМ ноль */
    ASSERT_EQ(0, svc_safety_is_standstill(), "ШИМ только что стал нулём — ещё не стоянка");
    now_ms += SAFETY_COAST_MS - 10;
    svc_safety_outputs(0, 0, SPEED_MOTION_UNKNOWN);
    ASSERT_EQ(0, svc_safety_is_standstill(), "за 10 мс до конца наката — ещё нет");
    now_ms += 10;
    ASSERT_EQ(1, svc_safety_is_standstill(), "отсчёт идёт от остановки ШИМ, а не от вызова");
    svc_safety_outputs(0, 0, SPEED_MOTION_MOVING);
    ASSERT_EQ(0, svc_safety_is_standstill(), "датчики ожили и видят движение — не стоянка");
}

int main(void) {
    printf("=========================================\n");
    printf("  svc_safety Unit Tests\n");
    printf("=========================================\n\n");

    test_power_up_with_gas_pressed_stays_locked();
    test_estop_latches();
    test_estop_release_needs_gas_released();
    test_estop_release_when_not_latched_is_harmless();
    test_rearm_on_settings_change();
    test_rearm_does_not_clear_estop();
    test_standstill();
    test_standstill_with_silent_sensors();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
