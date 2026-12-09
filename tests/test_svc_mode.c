/**
 * @file test_svc_mode.c
 * @brief Режимы от рычага P / R / 1 / 2 (ADR-0040)
 *
 * Время, настройки и EEPROM — моки. Рычаг подаётся отсчётами регистра
 * входов PCA9535 раз в 50 мс, как это делает задача опроса.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/svc_mode.h"
#include "../firmware/cfg_settings.h"
#include "../firmware/cfg_board.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

static uint32_t now_ms;
uint32_t hal_system_millis(void) { return now_ms; }
static uint8_t nvm[1024];
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(b, nvm + a, l); }
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(nvm + a, b, l); }
uint8_t hal_nvm_read_byte(uint16_t a) { return a < sizeof(nvm) ? nvm[a] : 0xFF; }
void hal_nvm_write_byte(uint16_t a, uint8_t d) { if (a < sizeof(nvm)) nvm[a] = d; }
uint8_t hal_nvm_ready(void) { return 1; }

/** Регистр входов: выбранная позиция читается как 0 (PANEL_ACTIVE_LOW) */
static uint8_t port_of(lever_pos_t p) {
    uint8_t sel = 0;
    if (p == LEVER_P)  sel = (uint8_t)(1u << PANEL_BIT_P);
    if (p == LEVER_R)  sel = (uint8_t)(1u << PANEL_BIT_R);
    if (p == LEVER_F1) sel = (uint8_t)(1u << PANEL_BIT_F1);
    if (p == LEVER_F2) sel = (uint8_t)(1u << PANEL_BIT_F2);
    if (p == LEVER_MULTI) sel = (uint8_t)((1u << PANEL_BIT_F1) | (1u << PANEL_BIT_R));
    return (uint8_t)~sel;
}

static int rearms;
/** n тактов по 10 мс; отсчёт рычага — каждые 5 тактов (20 Гц) */
static mode_decision_t run(lever_pos_t p, int n, uint8_t standstill, uint8_t eco) {
    mode_decision_t d;
    memset(&d, 0, sizeof(d));
    for (int i = 0; i < n; i++) {
        now_ms += 10;
        if (now_ms % 50 == 0) svc_mode_lever_sample(port_of(p), p != LEVER_UNKNOWN);
        d = svc_mode_update(standstill, eco);
        if (d.rearm) rearms++;
    }
    return d;
}

static void fresh(void) {
    memset(nvm, 0xFF, sizeof(nvm));
    cfg_settings_init();
    now_ms = 1000;
    rearms = 0;
    svc_mode_init();
}

void test_boot_is_park(void) {
    printf("--- test_boot_is_park ---\n");
    fresh();
    mode_decision_t d = svc_mode_update(1, 0);
    ASSERT_EQ(1, d.park, "до первого отсчёта — P");
    ASSERT_EQ(DRIVE_MODE_NEUTRAL, d.profile, "профиль Neutral");
    d = run(LEVER_NONE, 100, 1, 0);
    ASSERT_EQ(1, d.park, "рычаг не подключён — 1 с, всё ещё P");
}

void test_forward_positions_and_profiles(void) {
    printf("--- test_forward_positions_and_profiles ---\n");
    fresh();
    mode_decision_t d = run(LEVER_F1, 20, 1, 0);
    ASSERT_EQ(0, d.park, "позиция 1 — едем");
    ASSERT_EQ(DRIVE_MODE_ECO, d.profile, "позиция 1 — Eco по умолчанию");
    ASSERT_EQ(0, d.reverse, "вперёд");
    ASSERT_EQ(1, rearms, "выход из P взвёл блокировку один раз");
    d = run(LEVER_F2, 20, 0, 0);
    ASSERT_EQ(DRIVE_MODE_NORMAL, d.profile, "позиция 2 — Normal по умолчанию");
    ASSERT_EQ(1, rearms, "1 → 2 на ходу блокировку не взводит");
    uint8_t v = DRIVE_MODE_SPORT;
    cfg_settings_set_field((uint16_t)offsetof(settings_t, lever_f2_profile), &v, 1);
    d = run(LEVER_F2, 2, 0, 0);
    ASSERT_EQ(DRIVE_MODE_SPORT, d.profile, "Sport назначен на позицию 2 из веба");
    d = run(LEVER_F2, 2, 0, 1);
    ASSERT_EQ(DRIVE_MODE_ECO, d.profile, "пульт молчит — только Eco (ADR-0006)");
    ASSERT_EQ(DRIVE_MODE_ECO, svc_mode_reported(), "и в телеметрии Eco");
}

void test_transit_holds_last_position(void) {
    printf("--- test_transit_holds_last_position ---\n");
    fresh();
    run(LEVER_F1, 20, 0, 0);
    mode_decision_t d = run(LEVER_NONE, 20, 0, 0);
    ASSERT_EQ(0, d.park, "рычаг в пути 0,2 с — прошлая позиция держится");
    ASSERT_EQ(DRIVE_MODE_ECO, d.profile, "и профиль тот же");
    d = run(LEVER_F2, 20, 0, 0);
    ASSERT_EQ(DRIVE_MODE_NORMAL, d.profile, "доехал до 2 — Normal, без остановки");
    ASSERT_EQ(1, rearms, "переключение 1 → 2 через «в пути» не взвело блокировку");
    d = run(LEVER_NONE, 40, 0, 0);
    ASSERT_EQ(1, d.park, "в пути дольше 0,3 с — P");
    d = run(LEVER_F2, 20, 1, 0);
    ASSERT_EQ(2, rearms, "из P снова в 2 — блокировка взведена");
}

void test_bad_inputs_are_park(void) {
    printf("--- test_bad_inputs_are_park ---\n");
    fresh();
    run(LEVER_F1, 20, 0, 0);
    mode_decision_t d = run(LEVER_MULTI, 40, 0, 0);
    ASSERT_EQ(1, d.park, "две позиции сразу дольше 0,3 с — P");
    ASSERT_EQ(LEVER_MULTI, svc_mode_lever(), "и это видно");
    run(LEVER_F1, 20, 0, 0);
    d = run(LEVER_UNKNOWN, 40, 0, 0);
    ASSERT_EQ(1, d.park, "PCA9535 молчит дольше 0,3 с — P");
}

void test_glitch_filtered(void) {
    printf("--- test_glitch_filtered ---\n");
    fresh();
    run(LEVER_F1, 20, 0, 0);
    /* Один отсчёт R между отсчётами 1 — дребезг, не позиция */
    mode_decision_t d = run(LEVER_R, 5, 0, 0);
    d = run(LEVER_F1, 20, 0, 0);
    ASSERT_EQ(0, d.reverse, "одиночный отсчёт R не развернул машину");
    ASSERT_EQ(0, d.hold, "и не остановил");
}

void test_reverse_only_through_stop(void) {
    printf("--- test_reverse_only_through_stop ---\n");
    fresh();
    run(LEVER_F1, 20, 1, 0);
    run(LEVER_F1, 20, 0, 0);                     /* едем */
    mode_decision_t d = run(LEVER_R, 20, 0, 0);  /* R на ходу */
    ASSERT_EQ(1, d.hold, "R на ходу — цель ноль");
    ASSERT_EQ(0, d.reverse, "DIR не меняется, пока колёса крутятся");
    int before = rearms;
    d = run(LEVER_R, 1, 1, 0);                   /* встали */
    ASSERT_EQ(1, d.reverse, "встали — DIR назад");
    ASSERT_EQ(1, d.hold, "и пауза");
    ASSERT_EQ(before + 1, rearms, "смена направления взвела блокировку");
    d = run(LEVER_R, 9, 1, 0);
    ASSERT_EQ(1, d.hold, "через 0,09 с ещё пауза");
    d = run(LEVER_R, 2, 1, 0);
    ASSERT_EQ(0, d.hold, "через 0,11 с — можно ехать назад");
    ASSERT_EQ(DRIVE_MODE_REVERSE, d.profile, "профиль Reverse");
    d = run(LEVER_P, 20, 1, 0);
    ASSERT_EQ(1, d.reverse, "P не меняет направление");
    d = run(LEVER_F1, 20, 1, 0);
    ASSERT_EQ(0, d.reverse, "из P вперёд на стоянке — снова вперёд");
}

int main(void) {
    printf("=========================================\n");
    printf("  svc_mode Unit Tests\n");
    printf("=========================================\n\n");
    test_boot_is_park();
    test_forward_positions_and_profiles();
    test_transit_holds_last_position();
    test_bad_inputs_are_park();
    test_glitch_filtered();
    test_reverse_only_through_stop();
    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
