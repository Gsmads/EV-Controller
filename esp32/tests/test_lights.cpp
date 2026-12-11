/**
 * @file test_lights.cpp
 * @brief Свет на ESP32: рычаг, поворотники, фара, габариты, стоп (ADR-0049)
 *
 * Умолчания: реле 1 — фара, 2 — левый, 3 — правый, 4 — стоп, 5 — габариты;
 * входы 1 — вверх, 2 — вниз, 3 — от себя, 4 — на себя (биты 0…3).
 * Такт — 10 мс, опрос входов — раз в 20 мс, как в оболочке.
 * Поворотник 90 в минуту: период 60000 / 90 = 666 мс (целое), горит
 * первые 333 мс.
 */
#include <stdio.h>
#include <string.h>
#include "lights.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)

enum { UP = 1, DOWN = 2, PUSH = 4, PULL = 8 };
enum { R_HEAD = 1, R_LEFT = 2, R_RIGHT = 3, R_STOP = 4, R_PARK = 5 };

static lights_t L;
static uint32_t now;

static void setup(void) {
    lights_cfg_t c;
    lights_cfg_default(&c);
    now = 0;
    lights_init(&L, &c, now);
    lights_nano(&L, 1, 0, 0);
    lights_tick(&L, now);
}

/** Входы держатся ms миллисекунд: такт 10 мс, опрос 20 мс */
static void hold(uint8_t bits, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
        now += 10;
        if (now % 20 == 0) lights_inputs(&L, 1, bits, now);
        lights_tick(&L, now);
    }
}

static int relay(int n) { return (lights_relays(&L) >> (n - 1)) & 1; }

static void at(uint32_t t) { while (now < t) { now += 10; lights_tick(&L, now); } }

void test_cfg_check(void) {
    printf("--- test_cfg_check ---\n");
    lights_cfg_t d, c;
    lights_cfg_default(&d);
    ASSERT_EQ(LIGHTS_CFG_OK, lights_cfg_check(&d), "умолчания годятся");
    ASSERT_EQ(90, d.turn_per_min, "90 вспышек в минуту (ADR-0047 E3)");
    ASSERT_EQ(5, d.relay[LIGHT_PARK], "габариты — реле 5 (ADR-0049)");

    c = d; c.relay[LIGHT_STOP] = 7;   ASSERT_EQ(LIGHTS_BAD_RELAY, lights_cfg_check(&c), "реле 7 нет");
    c = d; c.relay[LIGHT_STOP] = 1;   ASSERT_EQ(LIGHTS_BAD_RELAY, lights_cfg_check(&c), "одно реле у двух функций");
    c = d; c.relay[LIGHT_STOP] = 0; c.relay[LIGHT_PARK] = 0;
    ASSERT_EQ(LIGHTS_CFG_OK, lights_cfg_check(&c), "0 — не подключено, и таких может быть несколько");
    c = d; c.input[STALK_PULL] = 7;   ASSERT_EQ(LIGHTS_BAD_INPUT, lights_cfg_check(&c), "входа 7 нет");
    c = d; c.input[STALK_PULL] = 1;   ASSERT_EQ(LIGHTS_BAD_INPUT, lights_cfg_check(&c), "один вход у двух положений");
    c = d; c.input[STALK_PULL] = 0;   ASSERT_EQ(LIGHTS_CFG_OK, lights_cfg_check(&c), "положение не подключено");
    c = d; c.turn_per_min = 59;       ASSERT_EQ(LIGHTS_BAD_RATE, lights_cfg_check(&c), "59 в минуту — мало");
    c = d; c.turn_per_min = 121;      ASSERT_EQ(LIGHTS_BAD_RATE, lights_cfg_check(&c), "121 — много");
    c = d; c.turn_per_min = 60;       ASSERT_EQ(LIGHTS_CFG_OK, lights_cfg_check(&c), "60 — можно");
    c = d; c.flash.gap_ms = 49;       ASSERT_EQ(LIGHTS_BAD_FLASH, lights_cfg_check(&c), "разрыв короче 50 мс");
    c = d; c.flash.gap_ms = 2001;     ASSERT_EQ(LIGHTS_BAD_FLASH, lights_cfg_check(&c), "разрыв длиннее 2 с");
    c = d; c.flash.on_ms = 49;        ASSERT_EQ(LIGHTS_BAD_FLASH, lights_cfg_check(&c), "горение короче 50 мс");
    c = d; c.flash.reset_ms = (uint16_t)(d.flash.gap_ms + 99);
    ASSERT_EQ(LIGHTS_BAD_FLASH, lights_cfg_check(&c), "сброс должен быть длиннее разрыва хотя бы на 100 мс");
    c = d; c.flash.reset_ms = (uint16_t)(d.flash.gap_ms + 100);
    ASSERT_EQ(LIGHTS_CFG_OK, lights_cfg_check(&c), "на 100 — можно");
    c = d; c.flash.reset_ms = 20001;  ASSERT_EQ(LIGHTS_BAD_FLASH, lights_cfg_check(&c), "сброс длиннее 20 с");
    c = d; c.flash.modes = 0;         ASSERT_EQ(LIGHTS_BAD_MODES, lights_cfg_check(&c), "режимов 0");
    c = d; c.flash.modes = 9;         ASSERT_EQ(LIGHTS_BAD_MODES, lights_cfg_check(&c), "режимов 9");
    c = d; c.head_closures[HEAD_BLINK] = 4;
    ASSERT_EQ(LIGHTS_BAD_MODES, lights_cfg_check(&c), "мигание — четвёртое замыкание при трёх режимах");
    c = d; c.head_closures[HEAD_LOW] = 0;
    ASSERT_EQ(LIGHTS_BAD_MODES, lights_cfg_check(&c), "0 замыканий");
    c = d; c.stop_unknown = 2;        ASSERT_EQ(LIGHTS_BAD_FLAG, lights_cfg_check(&c), "флаг 2");
    c = d; c.flash.wraps = 2;         ASSERT_EQ(LIGHTS_BAD_FLAG, lights_cfg_check(&c), "по кругу 2");
}

void test_turn_blink(void) {
    printf("--- test_turn_blink ---\n");
    setup();
    at(1000);
    lights_turn(&L, TURN_LEFT, now);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_LEFT), "левый — сразу вспышка");
    at(1330);
    ASSERT_EQ(1, relay(R_LEFT), "1330: ещё горит");
    at(1340);
    ASSERT_EQ(0, relay(R_LEFT), "1340: погас (горит 333 мс)");
    at(1660);
    ASSERT_EQ(0, relay(R_LEFT), "1660: не горит");
    at(1670);
    ASSERT_EQ(1, relay(R_LEFT), "1670: следующая вспышка (период 666 мс)");
    ASSERT_EQ(0, relay(R_RIGHT), "правый не горит");

    lights_turn(&L, TURN_HAZARD, now);
    int same = 1, toggles = 0, prev = -1;
    for (int i = 0; i < 300; i++) {
        at(now + 10);
        if (relay(R_LEFT) != relay(R_RIGHT)) same = 0;
        if (prev >= 0 && relay(R_LEFT) != prev) toggles++;
        prev = relay(R_LEFT);
    }
    ASSERT_EQ(1, same, "аварийка: оба вместе");
    /* Отсчёт с 10 по 3000 мс от включения: фронты на 333, 666, 999, 1332,
       1665, 1998, 2331, 2664 и 2997 мс — девять */
    ASSERT_EQ(9, toggles, "аварийка 3 с: девять фронтов");
    lights_turn(&L, TURN_OFF, now);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_LEFT) | relay(R_RIGHT), "выключили — оба не горят");

    lights_cfg_t c;
    lights_cfg_default(&c);
    c.turn_per_min = 60;
    lights_apply_cfg(&L, &c, now);
    uint32_t t0 = now;
    lights_turn(&L, TURN_RIGHT, now);
    at(t0 + 490);
    ASSERT_EQ(1, relay(R_RIGHT), "60 в минуту: 490 мс — горит");
    at(t0 + 500);
    ASSERT_EQ(0, relay(R_RIGHT), "500 мс — погас");
}

void test_stalk_turns(void) {
    printf("--- test_stalk_turns ---\n");
    setup();
    hold(0, 100);
    ASSERT_EQ(TURN_OFF, L.turn, "рычаг в середине");
    hold(UP, 40);
    ASSERT_EQ(TURN_OFF, L.turn, "40 мс — ещё не принято");
    hold(UP, 60);
    ASSERT_EQ(TURN_RIGHT, L.turn, "вверх — правый");
    ASSERT_EQ(1, relay(R_RIGHT), "горит правый");
    hold(0, 100);
    ASSERT_EQ(TURN_OFF, L.turn, "в середину — выключен");
    hold(DOWN, 100);
    ASSERT_EQ(TURN_LEFT, L.turn, "вниз — левый");
    hold(0, 100);
    hold(UP, 30);
    hold(0, 100);
    ASSERT_EQ(TURN_OFF, L.turn, "дребезг 30 мс не принят");
    hold(UP | DOWN, 100);
    ASSERT_EQ(1, L.stalk_error, "вверх и вниз сразу — провода перепутаны");
    ASSERT_EQ(TURN_OFF, L.turn, "поворотник не трогаем");
    hold(0, 100);
    ASSERT_EQ(0, L.stalk_error, "развели — ошибки нет");
}

void test_stalk_at_boot(void) {
    printf("--- test_stalk_at_boot ---\n");
    lights_cfg_t c;
    lights_cfg_default(&c);
    now = 0;
    lights_init(&L, &c, now);
    ASSERT_EQ(HEAD_LOW, L.head_mode, "без рычага — ближний");
    hold(UP | PUSH | PULL, 100);
    ASSERT_EQ(TURN_RIGHT, L.turn, "рычаг вверх при включении — горит правый");
    ASSERT_EQ(HEAD_MAX, L.head_mode, "от себя при включении — дальний");
    ASSERT_EQ(0, L.head_on, "на себя при включении фару не включает: только нажатием");
    hold(UP | PUSH, 100);
    hold(UP | PUSH | PULL, 100);
    ASSERT_EQ(1, L.head_on, "отпустили и потянули — включена");
}

void test_pull_and_push(void) {
    printf("--- test_pull_and_push ---\n");
    setup();
    hold(0, 100);
    hold(PULL, 100);
    ASSERT_EQ(1, L.head_on, "на себя — фара включена");
    ASSERT_EQ(2, L.head.target, "ближний — второе замыкание фонаря");
    hold(PULL, 1000);
    ASSERT_EQ(1, L.head_on, "держат — не мигает включением");
    hold(0, 100);
    hold(PUSH, 100);
    ASSERT_EQ(HEAD_MAX, L.head_mode, "от себя — дальний");
    ASSERT_EQ(1, L.head.target, "максимум — первое замыкание");
    hold(0, 100);
    ASSERT_EQ(HEAD_LOW, L.head_mode, "вернули — ближний");
    hold(PULL, 100);
    ASSERT_EQ(0, L.head_on, "снова на себя — выключена");
    ASSERT_EQ(0, L.head.target, "фонарь — выключить");
    hold(PUSH, 100);
    ASSERT_EQ(0, L.head_on, "от себя фару не включает (ADR-0049 п. 3)");
}

void test_phone_head_and_relay(void) {
    printf("--- test_phone_head_and_relay ---\n");
    setup();
    lights_head(&L, 1);
    lights_head_mode(&L, HEAD_BLINK);
    lights_tick(&L, now);
    ASSERT_EQ(3, L.head.target, "мигание — третье замыкание");
    int ok = 1;
    for (int i = 0; i < 600; i++) {
        at(now + 10);
        if (relay(R_HEAD) != flashlight_relay(&L.head)) ok = 0;
    }
    ASSERT_EQ(1, ok, "реле фары — то, что решает фонарь");
    ASSERT_EQ(3, flashlight_mode(&L.head), "через сброс и два разрыва горит мигание");
    lights_head(&L, 0);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_HEAD), "выключили — реле разомкнуто");
    lights_head_mode(&L, 7);
    ASSERT_EQ(HEAD_BLINK, L.head_mode, "неизвестный режим не принят");
}

void test_last_action_wins(void) {
    printf("--- test_last_action_wins ---\n");
    setup();
    hold(UP, 100);
    ASSERT_EQ(TURN_RIGHT, L.turn, "рычаг вверх — правый");
    lights_turn(&L, TURN_HAZARD, now);
    hold(UP, 500);
    ASSERT_EQ(TURN_HAZARD, L.turn, "телефон включил аварийку — рычаг стоит, не перебивает");
    lights_turn(&L, TURN_OFF, now);
    hold(UP, 500);
    ASSERT_EQ(TURN_OFF, L.turn, "телефон выключил — рычаг вверху, но его не двигали");
    hold(0, 100);
    hold(DOWN, 100);
    ASSERT_EQ(TURN_LEFT, L.turn, "двинули рычаг — он главнее");
    lights_turn(&L, TURN_RIGHT, now);
    ASSERT_EQ(TURN_RIGHT, L.turn, "а потом телефон — главнее он");

    /* Действует то, что двигали: фара рычагом поворотник не трогает */
    lights_turn(&L, TURN_HAZARD, now);
    hold(DOWN | PULL, 100);
    ASSERT_EQ(1, L.head_on, "на себя — фара");
    ASSERT_EQ(TURN_HAZARD, L.turn, "аварийка с телефона осталась");
    hold(DOWN | PUSH, 100);
    ASSERT_EQ(TURN_HAZARD, L.turn, "от себя — тоже не трогает");
}

void test_park(void) {
    printf("--- test_park ---\n");
    setup();
    ASSERT_EQ(0, relay(R_PARK), "габариты не горят");
    lights_park(&L, 1);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_PARK), "с телефона — горят");
    lights_park(&L, 0);
    lights_head(&L, 1);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_PARK), "включена фара — горят");
    lights_head(&L, 0);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_PARK), "фару выключили — погасли");
}

void test_stop(void) {
    printf("--- test_stop ---\n");
    lights_cfg_t c;
    lights_cfg_default(&c);
    now = 0;
    lights_init(&L, &c, now);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_STOP), "телеметрии ещё не было — стоп горит (ADR-0049)");
    ASSERT_EQ(STOP_UNKNOWN, L.stop_why, "почему — неизвестно");
    lights_nano(&L, 1, 0, 0);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_STOP), "тормоз отпущен — не горит");
    lights_nano(&L, 1, 1, 0);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_STOP), "тормоз нажат (больше нуля) — горит");
    ASSERT_EQ(STOP_BRAKE, L.stop_why, "из-за тормоза");
    lights_nano(&L, 1, 0, 1);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_STOP), "E-STOP защёлкнут — горит");
    ASSERT_EQ(STOP_ESTOP, L.stop_why, "из-за E-STOP");
    c.stop_unknown = 0;
    lights_apply_cfg(&L, &c, now);
    lights_nano(&L, 0, 0, 0);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_STOP), "настройка: без телеметрии не гореть");
}

void test_mapping(void) {
    printf("--- test_mapping ---\n");
    lights_cfg_t c;
    lights_cfg_default(&c);
    c.relay[LIGHT_STOP] = 6;
    c.relay[LIGHT_PARK] = 0;
    c.input[STALK_UP] = 6;
    c.input[STALK_DOWN] = 5;
    now = 0;
    lights_init(&L, &c, now);
    lights_nano(&L, 1, 10, 0);
    lights_park(&L, 1);
    lights_tick(&L, now);
    ASSERT_EQ(0x20, lights_relays(&L) & 0x38, "стоп — на реле 6; габариты никуда не подключены");
    hold(0x20, 100);
    ASSERT_EQ(TURN_RIGHT, L.turn, "вверх — теперь вход 6");
    hold(0x01, 100);
    ASSERT_EQ(TURN_OFF, L.turn, "вход 1 больше ничего не значит");
}

void test_inputs_fail_keep_state(void) {
    printf("--- test_inputs_fail_keep_state ---\n");
    setup();
    hold(UP, 100);
    for (int i = 0; i < 20; i++) {
        now += 10;
        if (now % 20 == 0) lights_inputs(&L, 0, 0, now);
        lights_tick(&L, now);
    }
    ASSERT_EQ(TURN_RIGHT, L.turn, "опрос не удался — положение рычага прежнее");
    ASSERT_EQ(0, L.raw_ok, "и это видно");
}

/* Подбор фонаря со страницы ESP32 (вопрос 1 §6): реле фары — вручную */
void test_flashlight_tuning(void) {
    printf("--- test_flashlight_tuning ---\n");
    setup();
    lights_test_relay(&L, 1, now);
    lights_tick(&L, now);
    ASSERT_EQ(1, relay(R_HEAD), "замкнуть — горит, хотя фара не включена");
    ASSERT_EQ(1, L.test, "идёт подбор");
    at(now + 1000);
    uint32_t t0 = now;
    lights_test_gap(&L, 500, now);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_HEAD), "разрыв — разомкнуто");
    at(t0 + 490);
    ASSERT_EQ(0, relay(R_HEAD), "490 мс — ещё разомкнуто");
    at(t0 + 500);
    ASSERT_EQ(1, relay(R_HEAD), "500 мс — замкнуто снова");
    lights_test_relay(&L, 0, now);
    lights_tick(&L, now);
    ASSERT_EQ(0, relay(R_HEAD), "разомкнуть");
    lights_test_gap(&L, 5, now);
    ASSERT_EQ(0, L.test_gap, "разрыв короче 10 мс не принят");

    /* Конец подбора: что горит, неизвестно — фара через сброс */
    lights_head(&L, 1);
    lights_head_mode(&L, HEAD_MAX);
    uint32_t t1 = now;
    lights_test_end(&L, now);
    at(t1 + 2990);
    ASSERT_EQ(0, relay(R_HEAD), "после подбора фара ждёт сброс фонаря");
    at(t1 + 3000);
    ASSERT_EQ(1, relay(R_HEAD), "через 3 с — включена");
    ASSERT_EQ(0, L.test, "подбор кончился");

    /* Забыли закончить — через 2 минуты без команд подбор кончается сам */
    lights_head(&L, 0);
    lights_test_relay(&L, 1, now);
    uint32_t t2 = now;
    at(t2 + LIGHTS_TEST_IDLE_MS - 10);
    ASSERT_EQ(1, L.test, "1:59,99 — ещё подбор");
    at(t2 + LIGHTS_TEST_IDLE_MS);
    ASSERT_EQ(0, L.test, "2 минуты без команд — конец");
    ASSERT_EQ(0, relay(R_HEAD), "фара выключена — реле разомкнуто");
}

int main(void) {
    test_cfg_check();
    test_turn_blink();
    test_stalk_turns();
    test_stalk_at_boot();
    test_pull_and_push();
    test_phone_head_and_relay();
    test_last_action_wins();
    test_park();
    test_stop();
    test_mapping();
    test_inputs_fail_keep_state();
    test_flashlight_tuning();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
