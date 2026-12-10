/**
 * @file test_ctl_arbiter.cpp
 * @brief Один управляющий клиент (ADR-0041) на стороне ESP32 — как у моста
 *
 * Список классов команд дополнительно сверяет с мостом сторож
 * check_arbiter_vs_bridge.py; здесь — поведение: кто берёт управление,
 * кому отказ, как часто, что происходит при уходе клиента.
 */
#include <stdio.h>
#include "ctl_arbiter.h"
#include "app_protocol.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)

void test_classes(void) {
    printf("--- test_classes ---\n");
    const uint8_t control[] = { CMD_SET_GAS_VIRTUAL, CMD_SET_BRAKE_VIRTUAL, CMD_SET_MODE,
                                CMD_RELEASE_CTRL, CMD_ESTOP_RELEASE, CMD_SET_PARAM,
                                CMD_SAVE_SETTINGS, CMD_RESET_DEFAULTS, CMD_RESET_ODOMETER,
                                CMD_SET_TELEM_RATE, CMD_BENCH_OUTPUTS, CMD_UNLOCK, CMD_LOCK };
    const uint8_t anyone[]  = { CMD_EMERGENCY_STOP, CMD_GET_PARAM, CMD_GET_TELEMETRY, CMD_PING };
    for (unsigned i = 0; i < sizeof(control); i++)
        ASSERT_EQ(CTL_CONTROL, ctl_class_of(control[i]), "управляющая команда");
    for (unsigned i = 0; i < sizeof(anyone); i++)
        ASSERT_EQ(CTL_ANYONE, ctl_class_of(anyone[i]), "команда любого");
    ASSERT_EQ(CTL_INTERNAL, ctl_class_of(CMD_LINK_STATUS), "LINK_STATUS шлёт только сама ESP32");
    ASSERT_EQ(CTL_UNKNOWN, ctl_class_of(0x99), "неизвестная команда");
}

void test_first_control_command_takes(void) {
    printf("--- test_first_control_command_takes ---\n");
    ctl_arbiter_t a;
    ctl_init(&a);
    uint8_t changed = 0;
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&a), "при включении управление свободно");
    ASSERT_EQ(CTL_FORWARD, ctl_check(&a, 1, CMD_PING, 0, &changed), "ping — от любого");
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&a), "и управление не берёт");
    ASSERT_EQ(CTL_FORWARD, ctl_check(&a, 1, CMD_SET_GAS_VIRTUAL, 10, &changed), "газ от первого — пересылается");
    ASSERT_EQ(1, changed, "и управление перешло к нему");
    ASSERT_EQ(1, ctl_controller(&a), "управляет клиент 1");
    ASSERT_EQ(CTL_FORWARD, ctl_check(&a, 1, CMD_SET_GAS_VIRTUAL, 20, &changed), "свой газ — пересылается");
    ASSERT_EQ(0, changed, "без смены управляющего");
}

void test_refusals_rate_limited(void) {
    printf("--- test_refusals_rate_limited ---\n");
    ctl_arbiter_t a;
    ctl_init(&a);
    uint8_t changed = 0;
    (void)ctl_check(&a, 1, CMD_SET_GAS_VIRTUAL, 0, &changed);
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_SET_GAS_VIRTUAL, 0, &changed), "чужой газ — отказ с NACK 0xF1");
    ASSERT_EQ(CTL_REFUSE_QUIET, ctl_check(&a, 2, CMD_SET_GAS_VIRTUAL, 100, &changed),
              "повтор через 100 мс — отказ без NACK: журнал не засыпается");
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_SET_BRAKE_VIRTUAL, 150, &changed),
              "другая команда — свой отказ: чужой тормоз тоже нельзя");
    ASSERT_EQ(CTL_REFUSE_QUIET, ctl_check(&a, 2, CMD_SET_GAS_VIRTUAL, 999, &changed), "999 мс — ещё тихо");
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_SET_GAS_VIRTUAL, 1000, &changed), "через секунду — снова NACK");
    ASSERT_EQ(CTL_FORWARD, ctl_check(&a, 2, CMD_EMERGENCY_STOP, 1100, &changed),
              "E-STOP от чужой вкладки — пересылается: остановить может каждый");
    ASSERT_EQ(1, ctl_controller(&a), "управление не сменилось");

    /* Правил больше шестнадцати (ADR-0048 добавил два): отказ по команде
       из хвоста таблицы помнится так же, как по первой */
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_LOCK, 2000, &changed), "чужой LOCK — отказ");
    ASSERT_EQ(CTL_REFUSE_QUIET, ctl_check(&a, 2, CMD_LOCK, 2100, &changed), "повтор — тихо");
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_UNLOCK, 2100, &changed), "чужой UNLOCK — свой отказ");
    ASSERT_EQ(CTL_REFUSE_QUIET, ctl_check(&a, 2, CMD_UNLOCK, 2200, &changed), "и его повтор — тихо");
}

void test_take_and_leave(void) {
    printf("--- test_take_and_leave ---\n");
    ctl_arbiter_t a;
    ctl_init(&a);
    uint8_t changed = 0;
    (void)ctl_check(&a, 1, CMD_SET_GAS_VIRTUAL, 0, &changed);
    ASSERT_EQ(1, ctl_take(&a, 2), "кнопка «Взять управление» — переход");
    ASSERT_EQ(0, ctl_take(&a, 2), "повторное нажатие — без перехода");
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 1, CMD_SET_GAS_VIRTUAL, 10, &changed),
              "газ прежней вкладки — отказ; её газ снимет сторож Nano через 200 мс");
    ASSERT_EQ(0, ctl_client_gone(&a, 1), "ушла не управляющая — управление не освобождается");
    ASSERT_EQ(2, ctl_controller(&a), "управляет по-прежнему 2");
    ASSERT_EQ(1, ctl_client_gone(&a, 2), "ушла управляющая — управление свободно");
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&a), "никто не управляет");
    ASSERT_EQ(CTL_FORWARD, ctl_check(&a, 3, CMD_SET_PARAM, 20, &changed), "свободное — первая команда берёт");
    ASSERT_EQ(1, changed, "переход разослать всем");
}

void test_gone_client_refusals_forgotten(void) {
    printf("--- test_gone_client_refusals_forgotten ---\n");
    ctl_arbiter_t a;
    ctl_init(&a);
    uint8_t changed = 0;
    (void)ctl_check(&a, 1, CMD_SET_GAS_VIRTUAL, 0, &changed);
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_SET_GAS_VIRTUAL, 0, &changed), "отказ клиенту 2");
    (void)ctl_client_gone(&a, 2);
    ASSERT_EQ(CTL_REFUSE, ctl_check(&a, 2, CMD_SET_GAS_VIRTUAL, 10, &changed),
              "новый клиент на том же номере получает свой NACK, а не тишину прежнего");
}

void test_drop_internal_and_bad(void) {
    printf("--- test_drop_internal_and_bad ---\n");
    ctl_arbiter_t a;
    ctl_init(&a);
    uint8_t changed = 0;
    ASSERT_EQ(CTL_DROP, ctl_check(&a, 1, CMD_LINK_STATUS, 0, &changed),
              "LINK_STATUS от клиента не пересылается: её шлёт только ESP32");
    ASSERT_EQ(CTL_DROP, ctl_check(&a, 1, 0x99, 0, &changed), "неизвестная команда — нет");
    ASSERT_EQ(CTL_DROP, ctl_check(&a, CTL_MAX_CLIENTS, CMD_PING, 0, &changed), "номер клиента за пределами — нет");
    ASSERT_EQ(CTL_NOBODY, ctl_controller(&a), "управление не взято");
}

int main(void) {
    printf("=== test_ctl_arbiter ===\n");
    test_classes();
    test_first_control_command_takes();
    test_refusals_rate_limited();
    test_take_and_leave();
    test_gone_client_refusals_forgotten();
    test_drop_internal_and_bad();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
