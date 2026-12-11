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
#include <string.h>
#include <stddef.h>
#include "../firmware/svc_safety.h"
#include "../firmware/cfg_settings.h"
#include "../firmware/hal_nvm.h"

static int pass = 0, fail = 0;

static uint32_t now_ms = 1000;
uint32_t hal_system_millis(void) { return now_ms; }

/* ОЗУ, переживающее сброс MCU (.noinit). power_cycle() — подача питания:
   содержимое случайно, проверка не проходит. */
static uint8_t retained_value, retained_valid;
uint8_t hal_system_retained_read(uint8_t *v) { if (!retained_valid) return 0; *v = retained_value; return 1; }
void hal_system_retained_write(uint8_t v) { retained_value = v; retained_valid = 1; }
static void power_cycle(void) { retained_valid = 0; retained_value = 0xE5; }

/* hal_nvm — пустая EEPROM, настройки по умолчанию */
static uint8_t nvm[1024];
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(b, nvm + a, l); }
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(nvm + a, b, l); }
uint8_t hal_nvm_read_byte(uint16_t a) { return a < sizeof(nvm) ? nvm[a] : 0xFF; }
void hal_nvm_write_byte(uint16_t a, uint8_t d) { if (a < sizeof(nvm)) nvm[a] = d; }

uint8_t hal_nvm_ready(void) { return 1; }
/** Держать газ ms миллисекунд: такт управления 100 Гц */
static void hold(uint16_t gas, int ms) {
    for (int t = 0; t < ms; t += 10) { svc_safety_update(gas); now_ms += 10; }
}

static void init_all(void) {
    memset(nvm, 0xFF, sizeof(nvm));
    power_cycle();
    cfg_settings_init();
    svc_safety_init();
}
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

void test_power_up_with_gas_pressed_stays_locked(void) {
    printf("--- test_power_up_with_gas_pressed_stays_locked ---\n");
    init_all();
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "после включения — блокировка");
    hold(800, 1000);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "газ в полу с включения — машина не едет");
    ASSERT_EQ(SAFETY_FAULT_INTERLOCK, svc_safety_faults() & SAFETY_FAULT_INTERLOCK,
              "в телеметрии видно: ждём отпускания газа");
    hold(0, 150);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(),
              "газ отпущен 0,15 с — ещё блокировка: это может быть пауза между повторами");
    hold(0, 100);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "отпущен дольше 0,2 с — можно ехать");
    ASSERT_EQ(0, svc_safety_faults(), "отказов нет");
    hold(800, 10);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "нажатие после отпускания — едем");
}

void test_estop_latches(void) {
    printf("--- test_estop_latches ---\n");
    init_all();
    hold(0, 300);
    svc_safety_estop();
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "E-STOP — отдельное состояние");
    hold(0, 10000);
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "через 10 с E-STOP держится сам");
    ASSERT_EQ(SAFETY_FAULT_ESTOP, svc_safety_faults() & SAFETY_FAULT_ESTOP, "и виден в телеметрии");
}

void test_estop_release_needs_gas_released(void) {
    printf("--- test_estop_release_needs_gas_released ---\n");
    init_all();
    hold(0, 300);
    svc_safety_estop();
    hold(500, 100);
    ASSERT_EQ(0, svc_safety_estop_release(500), "газ нажат — снять нельзя");
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "E-STOP остался");
    hold(0, 10);
    ASSERT_EQ(1, svc_safety_estop_release(0), "газ отпущен — снят");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "после снятия — снова блокировка старта");
    hold(0, 100);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "газ ноль всего 0,1 с — ещё ждём");
    hold(0, 200);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "газ ноль дольше 0,2 с — можно ехать");
}

void test_estop_release_when_not_latched_is_harmless(void) {
    printf("--- test_estop_release_when_not_latched_is_harmless ---\n");
    init_all();
    hold(0, 300);
    ASSERT_EQ(1, svc_safety_estop_release(0), "снимать нечего — тоже успех");
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "состояние не изменилось");
}

void test_rearm_on_settings_change(void) {
    printf("--- test_rearm_on_settings_change ---\n");
    init_all();
    hold(0, 300);
    hold(600, 100);
    svc_safety_rearm();
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "смена настроек на ходу — блокировка");
    hold(600, 1000);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "газ не отпускали — не едем");
    hold(0, 300);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "отпустили — едем");
}

void test_rearm_does_not_clear_estop(void) {
    printf("--- test_rearm_does_not_clear_estop ---\n");
    init_all();
    svc_safety_estop();
    svc_safety_rearm();
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "смена настроек E-STOP не снимает");
}

void test_standstill(void) {
    printf("--- test_standstill ---\n");
    init_all();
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
    init_all();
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

void test_gas_gaps_shorter_than_watchdog_keep_lock(void) {
    printf("--- test_gas_gaps_shorter_than_watchdog_keep_lock ---\n");
    /* Виртуальная педаль, которую держат: повтор раз в 100 мс, сторож
       педали 200 мс — газ не падает в ноль вовсе. Если клиент повторяет
       реже сторожа, между повторами появляются нули короче паузы. Ни те,
       ни другие не снимают блокировку. Дребезг физической педали у нуля —
       тоже. */
    init_all();
    for (int i = 0; i < 20; i++) { hold(600, 200); hold(0, 150); }
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "нули по 0,15 с между нажатиями — блокировка");
    for (int i = 0; i < 50; i++) { hold(0, 40); hold(3, 10); }
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "дребезг у нуля — блокировка");
    hold(0, 210);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "чистый ноль дольше 0,2 с — едем");
}

void test_release_time_follows_pedal_watchdog(void) {
    printf("--- test_release_time_follows_pedal_watchdog ---\n");
    /* Владелец удлинил сторож виртуальной педали до 0,5 с: клиент вправе
       повторять раз в 0,4 с, и пауза блокировки должна быть не короче. */
    init_all();
    uint16_t t = 500;
    ASSERT_EQ(0, cfg_settings_set_field((uint16_t)offsetof(settings_t, uart_pedal_timeout_ms),
                                        &t, sizeof(t)), "сторож педали 500 мс принят");
    hold(0, 400);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "0,4 с нуля — меньше сторожа, блокировка");
    hold(0, 110);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "дольше сторожа — едем");
}

void test_estop_latch_survives_mcu_reset(void) {
    printf("--- test_estop_latch_survives_mcu_reset ---\n");
    /* ADR-0033: защёлка переживает сброс MCU (DTR при переоткрытии порта,
       кнопка, watchdog, провал питания с уцелевшим ОЗУ), но не подачу
       питания. Раньше сброс стирал её, и машина ехала от следующего
       нажатия газа, хотя E-STOP никто не снимал (ревью PR #38, R-1). */
    init_all();
    hold(0, 300);
    svc_safety_estop();
    svc_safety_init();                          /* сброс MCU, ОЗУ уцелело */
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "после сброса E-STOP по-прежнему защёлкнут");
    ASSERT_EQ(SAFETY_FAULT_ESTOP, svc_safety_faults() & SAFETY_FAULT_ESTOP, "и виден в телеметрии");
    hold(0, 5000);
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "газ отпущен 5 с — защёлка держится");

    ASSERT_EQ(1, svc_safety_estop_release(0), "снять можно только командой");
    svc_safety_init();                          /* ещё один сброс */
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "снятая защёлка не возвращается после сброса");

    svc_safety_estop();
    power_cycle();                              /* выключили и включили питание */
    svc_safety_init();
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(),
              "после подачи питания защёлки нет: ОЗУ случайно, проверка не проходит");
}

/* ====================================================================
 *  Разрешение запуска (ADR-0048, ТЗ §3.3): после включения машина ждёт
 *  разрешения от пульта; E-STOP главнее; блокировка старта (ADR-0030)
 *  после разрешения остаётся
 * ==================================================================== */

static void enable_start_lock(void) {
    uint8_t one = 1;
    ASSERT_EQ(0, cfg_settings_set_field((uint16_t)offsetof(settings_t, start_lock), &one, 1),
              "настройка start_lock записана");
}

void test_start_lock_off_by_default(void) {
    printf("--- test_start_lock_off_by_default ---\n");
    init_all();
    ASSERT_EQ(0, cfg_settings_get()->start_lock, "по умолчанию блокировки при включении нет");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "как раньше: только блокировка старта");
    ASSERT_EQ(1, svc_safety_unlocked(), "запуск разрешён");
    hold(0, 300);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "газ отпущен — едем, как раньше");
}

void test_start_lock_at_power_up(void) {
    printf("--- test_start_lock_at_power_up ---\n");
    init_all();
    enable_start_lock();
    svc_safety_init();                          /* включение с настройкой */
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "после включения запуск не разрешён");
    ASSERT_EQ(0, svc_safety_unlocked(), "разрешения нет");
    hold(0, 10000);
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "газ отпущен 10 с — всё равно стоим");
    ASSERT_EQ(0, svc_safety_faults(), "это не отказ и не ожидание газа");
    hold(800, 100);
    svc_safety_unlock();
    ASSERT_EQ(1, svc_safety_unlocked(), "разрешение есть");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(),
              "разрешили при нажатом газе — сначала отпустить газ (ADR-0030)");
    hold(800, 1000);
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "газ не отпущен — не едем");
    hold(0, 300);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "отпустили — едем");
}

void test_lock_and_unlock(void) {
    printf("--- test_lock_and_unlock ---\n");
    init_all();                                 /* настройка выключена */
    hold(0, 300);
    svc_safety_lock();
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "LOCK работает и без настройки");
    ASSERT_EQ(0, svc_safety_unlocked(), "разрешение снято");
    svc_safety_rearm();
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "смена настроек блокировку не снимает");
    ASSERT_EQ(1, svc_safety_estop_release(0), "снимать E-STOP нечего");
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "и снятие E-STOP её не снимает");
    hold(0, 1000);
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "газ отпущен — всё равно стоим");
    svc_safety_unlock();
    hold(0, 300);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "UNLOCK, газ отпущен — едем");
    svc_safety_unlock();
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "повторный UNLOCK ничего не меняет");
}

void test_estop_wins_over_start_lock(void) {
    printf("--- test_estop_wins_over_start_lock ---\n");
    init_all();
    enable_start_lock();
    svc_safety_init();
    svc_safety_estop();
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "E-STOP главнее блокировки");
    svc_safety_unlock();
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "разрешение запуска E-STOP не снимает");
    ASSERT_EQ(1, svc_safety_estop_release(0), "E-STOP снят");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "разрешение уже было — блокировка старта");
    svc_safety_lock();
    svc_safety_estop();
    ASSERT_EQ(1, svc_safety_estop_release(0), "снова снят");
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(),
              "разрешение сняли до E-STOP — после снятия снова запрет");
}

void test_mcu_reset_drops_unlock(void) {
    printf("--- test_mcu_reset_drops_unlock ---\n");
    /* ADR-0048 п. 7: разрешение живёт, пока включена ESP32, — после сброса
       Nano она повторяет UNLOCK. Nano разрешение не хранит. */
    init_all();
    enable_start_lock();
    svc_safety_init();
    svc_safety_unlock();
    hold(0, 300);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "разрешён, едем");
    svc_safety_init();                          /* сброс MCU, ОЗУ уцелело */
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "после сброса — снова запрет, ждём UNLOCK");
    ASSERT_EQ(0, svc_safety_unlocked(), "разрешения нет");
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
    test_gas_gaps_shorter_than_watchdog_keep_lock();
    test_release_time_follows_pedal_watchdog();
    test_estop_latch_survives_mcu_reset();
    test_start_lock_off_by_default();
    test_start_lock_at_power_up();
    test_lock_and_unlock();
    test_estop_wins_over_start_lock();
    test_mcu_reset_drops_unlock();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
