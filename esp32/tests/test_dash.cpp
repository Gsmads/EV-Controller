/**
 * @file test_dash.cpp
 * @brief Что показывает круглый дисплей (ADR-0054): экраны, порядок важности,
 *        скорость, режим, значки, наибольшая скорость
 *
 * Эталоны строк набраны вручную по макету, который утвердил владелец
 * 19.12.2026, с поправками ADR-0054 (часов нет: DS1307 не выставлены).
 */
#include <stdio.h>
#include <string.h>
#include "dash.h"
#include "nano_link.h"
#include "lights.h"
#include "app_protocol.h"
/* Оригиналы значений, которые dash.h копирует */
#include "svc_mode.h"
#include "svc_speed.h"
#include "svc_safety.h"
#include "app_control.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((long)(a) == (long)(b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)
#define ASSERT_STR(a, b, msg) do { if (strcmp((a), (b)) == 0) pass++; else { \
    printf("  FAIL: %s (exp=\"%s\" got=\"%s\")\n", msg, (a), (b)); fail++; } } while (0)

/** Колесо: speed_state_t в поле sensors */
static uint8_t wheels(uint8_t l, uint8_t r) { return (uint8_t)(l | (r << TLM_SENSORS_WHEEL_R_SHIFT)); }

/** Едем: связь есть, телеметрия нашей версии, 1-я, ЭКО, 4,7 км/ч */
static dash_input_t driving(void) {
    dash_input_t in;
    memset(&in, 0, sizeof(in));
    in.link = NANO_LINK_ALIVE;
    in.tlm = NANO_TLM_OK;
    in.tlm_major = PROTO_VERSION_MAJOR;
    in.drive_mode = DRIVE_MODE_ECO;
    in.state = SAFETY_DRIVE;
    in.lever_link = LEVER_F1;
    in.sensors = wheels(SPEED_MOVING, SPEED_MOVING);
    in.speed_kmh_x10 = 47;
    in.wifi = 2;
    strcpy(in.ip, "192.168.4.1");
    return in;
}

static dash_view_t view_at(dash_t *d, const dash_input_t *in, uint32_t t) {
    dash_view_t v;
    memset(&v, 0x5A, sizeof(v));          /* мусор: модуль обязан заполнить всё */
    dash_update(d, in, t, &v);
    return v;
}

static dash_view_t view(const dash_input_t *in) {
    dash_t d;
    dash_init(&d, 0);
    return view_at(&d, in, 10000);
}

void test_copies_match_nano(void) {
    printf("--- test_copies_match_nano ---\n");
    ASSERT_EQ(LEVER_P, DASH_LEVER_P, "LEVER_P");
    ASSERT_EQ(LEVER_R, DASH_LEVER_R, "LEVER_R");
    ASSERT_EQ(LEVER_F1, DASH_LEVER_F1, "LEVER_F1");
    ASSERT_EQ(LEVER_F2, DASH_LEVER_F2, "LEVER_F2");
    ASSERT_EQ(LEVER_MULTI, DASH_LEVER_MULTI, "LEVER_MULTI");
    ASSERT_EQ(LEVER_UNKNOWN, DASH_LEVER_UNKNOWN, "LEVER_UNKNOWN");
    ASSERT_EQ(LEVER_CONFIG, DASH_LEVER_CONFIG, "LEVER_CONFIG");
    ASSERT_EQ(SPEED_NO_DATA, DASH_SPEED_NO_DATA, "SPEED_NO_DATA");
    ASSERT_EQ(SAFETY_LOCKED, DASH_SAFETY_LOCKED, "SAFETY_LOCKED");
    ASSERT_EQ(SAFETY_DRIVE, DASH_SAFETY_DRIVE, "SAFETY_DRIVE");
    ASSERT_EQ(SAFETY_ESTOP, DASH_SAFETY_ESTOP, "SAFETY_ESTOP");
    ASSERT_EQ(SAFETY_START_LOCK, DASH_SAFETY_START_LOCK, "SAFETY_START_LOCK");
    ASSERT_EQ(SAFETY_FAULT_ESTOP, DASH_FAULT_ESTOP, "SAFETY_FAULT_ESTOP");
    ASSERT_EQ(CONTROL_FAULT_BENCH, DASH_FAULT_BENCH, "CONTROL_FAULT_BENCH");
    ASSERT_EQ(DRIVE_MODE_LOCKED, DASH_MODE_LOCKED, "DRIVE_MODE_LOCKED");
    ASSERT_EQ(DRIVE_MODE_NEUTRAL, DASH_MODE_NEUTRAL, "DRIVE_MODE_NEUTRAL");
    ASSERT_EQ(DRIVE_MODE_HANDBRAKE, DASH_MODE_HANDBRAKE, "DRIVE_MODE_HANDBRAKE");
    ASSERT_EQ(DRIVE_MODE_ECO, DASH_MODE_ECO, "DRIVE_MODE_ECO");
    ASSERT_EQ(DRIVE_MODE_NORMAL, DASH_MODE_NORMAL, "DRIVE_MODE_NORMAL");
    ASSERT_EQ(DRIVE_MODE_SPORT, DASH_MODE_SPORT, "DRIVE_MODE_SPORT");
    ASSERT_EQ(DRIVE_MODE_REVERSE, DASH_MODE_REVERSE, "DRIVE_MODE_REVERSE");
    ASSERT_EQ(DRIVE_MODE_PARENT, DASH_MODE_PARENT, "DRIVE_MODE_PARENT");
    ASSERT_EQ(DRIVE_MODE_FAILSAFE, DASH_MODE_FAILSAFE, "DRIVE_MODE_FAILSAFE");
    ASSERT_EQ(TLM_STATE_SAFETY_MASK, 0x03, "состояние супервизора — два младших бита");
}

void test_boot_then_no_link(void) {
    printf("--- test_boot_then_no_link ---\n");
    dash_t d;
    dash_init(&d, 1000);
    dash_input_t in;
    memset(&in, 0, sizeof(in));            /* NANO_LINK_NEVER, NANO_TLM_NONE */
    dash_view_t v = view_at(&d, &in, 1000);
    ASSERT_EQ(DASH_SCREEN_BOOT, v.screen, "сразу после включения — заставка");
    ASSERT_STR("ищу Nano", v.line, "заставка: ищем Nano");
    v = view_at(&d, &in, 1000 + DASH_BOOT_MS - 1);
    ASSERT_EQ(DASH_SCREEN_BOOT, v.screen, "до DASH_BOOT_MS — заставка");
    v = view_at(&d, &in, 1000 + DASH_BOOT_MS);
    ASSERT_EQ(DASH_SCREEN_NO_LINK, v.screen, "Nano так и не ответила — нет связи");
    ASSERT_STR("Nano не отвечает", v.line, "подпись: Nano не отвечает");
    ASSERT_STR("НЕТ СВЯЗИ", v.chip, "плашка");
    ASSERT_EQ(DASH_COLOR_ALARM, v.chip_color, "плашка красная");
    ASSERT_EQ(0, v.gear, "рычаг неизвестен — ни одна позиция не подсвечена");
    ASSERT_EQ(0, v.speed_known, "скорость неизвестна");
    ASSERT_STR("—", v.speed_int, "вместо скорости — тире");
    ASSERT_STR("", v.speed_frac, "без дробной части");
    ASSERT_EQ(0, v.speed_x10, "дуга пустая");
    ASSERT_EQ(DASH_COLOR_DIM, v.accent, "дуга серая");
}

void test_stale_telemetry_hidden(void) {
    printf("--- test_stale_telemetry_hidden ---\n");
    dash_input_t in = driving();
    in.link = NANO_LINK_LOST;              /* кадр нашей версии есть, но устарел */
    dash_view_t v = view(&in);
    ASSERT_EQ(DASH_SCREEN_NO_LINK, v.screen, "связь пропала — нет связи, хоть кадр и есть");
    ASSERT_EQ(0, v.speed_known, "старую скорость не показываем");
    ASSERT_STR("—", v.speed_int, "тире");
    ASSERT_EQ(0, v.gear, "старое положение рычага не показываем");
    ASSERT_STR("Nano не отвечает", v.line, "подпись");

    in = driving();
    in.tlm = NANO_TLM_NONE;                /* пакеты идут, телеметрии нет */
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_NO_LINK, v.screen, "без телеметрии — нет связи");
    ASSERT_STR("нет телеметрии", v.line, "подпись: пакеты есть, телеметрии нет");
}

void test_other_version(void) {
    printf("--- test_other_version ---\n");
    dash_input_t in = driving();
    in.tlm = NANO_TLM_OTHER_VERSION;
    in.tlm_major = 6;
    dash_view_t v = view(&in);
    ASSERT_EQ(DASH_SCREEN_OTHER_VERSION, v.screen, "другая версия протокола");
    ASSERT_STR("Nano v6, нужна v5", v.line, "какая пришла и какая нужна");
    ASSERT_STR("ОБНОВИТЕ", v.chip, "плашка");
    ASSERT_EQ(DASH_COLOR_WARN, v.chip_color, "жёлтая");
    ASSERT_EQ(0, v.speed_known, "кадр не разобран — скорости нет");
    ASSERT_EQ(PROTO_VERSION_MAJOR, 5, "эталон подписи написан для версии 5");
}

void test_priority(void) {
    printf("--- test_priority ---\n");
    dash_input_t in = driving();
    in.faults = DASH_FAULT_ESTOP;
    in.state = SAFETY_ESTOP;
    in.gas_effective = 500;
    dash_view_t v = view(&in);
    ASSERT_EQ(DASH_SCREEN_ESTOP, v.screen, "E-STOP главнее всего");
    ASSERT_EQ(DASH_COLOR_ALARM, v.accent, "красный");
    ASSERT_STR("", v.chip, "плашки нет");

    in = driving();
    in.faults = DASH_FAULT_ESTOP;          /* бит защёлки — даже если состояние другое */
    in.state = SAFETY_START_LOCK;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_ESTOP, v.screen, "бит защёлки E-STOP главнее запрета запуска");

    in = driving();
    in.state = SAFETY_START_LOCK;
    in.gas_effective = 500;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_START_LOCK, v.screen, "запуск не разрешён — главнее «отпусти газ»");
    ASSERT_EQ(DASH_COLOR_PARENT, v.accent, "фиолетовый");

    in = driving();
    in.state = SAFETY_LOCKED;
    in.gas_effective = 1;
    in.lever_link = LEVER_P;
    in.drive_mode = DRIVE_MODE_NEUTRAL;
    in.state |= TLM_STATE_STANDSTILL;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_INTERLOCK, v.screen, "газ нажат при блокировке старта — главнее стоянки");
    ASSERT_STR("НЕЙТРАЛЬ", v.chip, "плашка — режим, как на макете");

    in = driving();
    in.state = SAFETY_LOCKED;              /* газ отпущен: пауза блокировки, доли секунды */
    in.gas_effective = 0;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_DRIVE, v.screen, "блокировка без газа — не «отпусти газ»: экран не мигает");

    in = driving();
    in.lever_link = LEVER_P;
    in.drive_mode = DRIVE_MODE_NEUTRAL;
    in.state = SAFETY_DRIVE | TLM_STATE_STANDSTILL;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_PARK, v.screen, "P и стоим — стоянка");
    ASSERT_EQ('P', v.gear, "подсвечена P");
    ASSERT_EQ(DASH_COLOR_PARK, v.accent, "светло-серый");

    in.state = SAFETY_DRIVE;               /* в P, но катимся */
    in.speed_kmh_x10 = 12;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_DRIVE, v.screen, "в P катимся — экран езды со скоростью");
    ASSERT_EQ('P', v.gear, "подсвечена P");
    ASSERT_STR("НЕЙТРАЛЬ", v.chip, "режим — нейтраль");
}

void test_speed_text(void) {
    printf("--- test_speed_text ---\n");
    dash_input_t in = driving();
    dash_view_t v = view(&in);
    ASSERT_EQ(DASH_SCREEN_DRIVE, v.screen, "едем");
    ASSERT_EQ(1, v.speed_known, "скорость известна");
    ASSERT_STR("4", v.speed_int, "4,7: целые");
    ASSERT_STR(",7", v.speed_frac, "4,7: дробная через запятую");
    ASSERT_EQ(47, v.speed_x10, "для дуги");

    in.speed_kmh_x10 = 0;
    in.sensors = wheels(SPEED_STOPPED, SPEED_STOPPED);
    v = view(&in);
    ASSERT_STR("0", v.speed_int, "колёса стоят — 0,0");
    ASSERT_STR(",0", v.speed_frac, "0,0");
    ASSERT_EQ(1, v.speed_known, "ноль измерен, а не придуман");

    in.speed_kmh_x10 = 123;
    in.sensors = wheels(SPEED_MOVING, SPEED_NO_DATA);
    v = view(&in);
    ASSERT_STR("12", v.speed_int, "одно колесо с данными — скорость известна: 12,3");
    ASSERT_STR(",3", v.speed_frac, "12,3");

    in.speed_kmh_x10 = 999;
    v = view(&in);
    ASSERT_STR("99", v.speed_int, "99,9");
    ASSERT_STR(",9", v.speed_frac, "99,9");

    in.speed_kmh_x10 = 1000;
    v = view(&in);
    ASSERT_STR("100", v.speed_int, "от 100 км/ч — без дробной части");
    ASSERT_STR("", v.speed_frac, "100");
    ASSERT_EQ(1000, v.speed_x10, "дуга получает как есть, обрежет оболочка");

    in.speed_kmh_x10 = 65535;
    v = view(&in);
    ASSERT_STR("6553", v.speed_int, "самое большое значение влезает");

    in.speed_kmh_x10 = 0;
    in.sensors = wheels(SPEED_NO_DATA, SPEED_NO_DATA);
    v = view(&in);
    ASSERT_EQ(0, v.speed_known, "оба колеса без данных — скорость неизвестна");
    ASSERT_STR("—", v.speed_int, "тире, а не ноль");
    ASSERT_STR("", v.speed_frac, "без дробной");
    ASSERT_EQ(0, v.speed_x10, "дуга пустая");
}

static void check_mode(uint8_t mode, uint8_t lever, const char *chip, uint8_t color, char gear, const char *msg) {
    dash_input_t in = driving();
    in.drive_mode = mode;
    in.lever_link = lever;
    dash_view_t v = view(&in);
    char m[96];
    snprintf(m, sizeof(m), "%s: плашка", msg);
    ASSERT_STR(chip, v.chip, m);
    snprintf(m, sizeof(m), "%s: цвет плашки", msg);
    ASSERT_EQ(color, v.chip_color, m);
    snprintf(m, sizeof(m), "%s: цвет дуги", msg);
    ASSERT_EQ(color, v.accent, m);
    snprintf(m, sizeof(m), "%s: позиция рычага", msg);
    ASSERT_EQ(gear, v.gear, m);
}

void test_modes(void) {
    printf("--- test_modes ---\n");
    check_mode(DRIVE_MODE_ECO, LEVER_F1, "ЭКО", DASH_COLOR_ECO, '1', "1-я, ЭКО");
    check_mode(DRIVE_MODE_NORMAL, LEVER_F1, "НОРМА", DASH_COLOR_NORMAL, '1', "1-я, НОРМА");
    check_mode(DRIVE_MODE_SPORT, LEVER_F2, "СПОРТ", DASH_COLOR_SPORT, '2', "2-я, СПОРТ");
    check_mode(DRIVE_MODE_REVERSE, LEVER_R, "НАЗАД", DASH_COLOR_REVERSE, 'R', "задний ход");
    check_mode(DRIVE_MODE_NEUTRAL, LEVER_P, "НЕЙТРАЛЬ", DASH_COLOR_PARK, 'P', "нейтраль");
    check_mode(DRIVE_MODE_HANDBRAKE, LEVER_P, "РУЧНИК", DASH_COLOR_PARK, 'P', "ручник");
    check_mode(DRIVE_MODE_PARENT, LEVER_F1, "РОДИТЕЛЬ", DASH_COLOR_PARENT, '1', "родитель");
    check_mode(DRIVE_MODE_LOCKED, LEVER_F1, "БЛОКИРОВКА", DASH_COLOR_DIM, '1', "блокировка");
    check_mode(DRIVE_MODE_FAILSAFE, LEVER_F1, "АВАРИЙНЫЙ", DASH_COLOR_ALARM, '1', "аварийный");
    check_mode(42, LEVER_F1, "РЕЖИМ ?", DASH_COLOR_DIM, '1', "незнакомый режим");
    /* Рычаг: в пути — ни одна позиция; ошибка монтажа и непрочитанные входы — в плашке */
    check_mode(DRIVE_MODE_ECO, LEVER_NONE, "ЭКО", DASH_COLOR_ECO, 0, "рычаг в пути");
    check_mode(DRIVE_MODE_NEUTRAL, LEVER_MULTI, "СБОЙ РЫЧАГА", DASH_COLOR_ALARM, 0, "две позиции сразу");
    check_mode(DRIVE_MODE_NEUTRAL, LEVER_UNKNOWN, "РЫЧАГ ?", DASH_COLOR_WARN, 0, "входы не прочитаны");
    /* Входы рычага настроены неверно (ADR-0057): машина в P, плашка — куда смотреть */
    check_mode(DRIVE_MODE_NEUTRAL, LEVER_CONFIG, "НАСТРОЙКА РЫЧАГА", DASH_COLOR_ALARM, 0, "входы рычага настроены неверно");
}

void test_bench(void) {
    printf("--- test_bench ---\n");
    dash_input_t in = driving();
    in.faults = DASH_FAULT_BENCH;
    dash_view_t v = view(&in);
    ASSERT_STR("СТЕНД", v.chip, "ручной режим стенда — в плашке");
    ASSERT_EQ(DASH_COLOR_WARN, v.chip_color, "жёлтая");
    ASSERT_EQ(DASH_COLOR_ECO, v.accent, "дуга — по режиму");

    in.lever_link = LEVER_P;
    in.drive_mode = DRIVE_MODE_NEUTRAL;
    in.state = SAFETY_DRIVE | TLM_STATE_STANDSTILL;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_PARK, v.screen, "стоянка");
    ASSERT_STR("СТЕНД", v.chip, "и на стоянке");
}

void test_park(void) {
    printf("--- test_park ---\n");
    dash_t d;
    dash_init(&d, 0);
    dash_input_t in = driving();
    in.lever_link = LEVER_P;
    in.drive_mode = DRIVE_MODE_NEUTRAL;
    in.state = SAFETY_DRIVE | TLM_STATE_STANDSTILL;
    in.sensors = wheels(SPEED_NO_DATA, SPEED_NO_DATA);
    in.speed_kmh_x10 = 0;
    dash_view_t v = view_at(&d, &in, 100);
    ASSERT_EQ(DASH_SCREEN_PARK, v.screen, "стоянка");
    ASSERT_STR("ГОТОВ", v.chip, "можно ехать — готов");
    ASSERT_EQ(DASH_COLOR_READY, v.chip_color, "зелёный");
    ASSERT_STR("192.168.4.1", v.line, "адрес машины");
    ASSERT_EQ(1, v.wifi, "значок WiFi");
    ASSERT_STR("", v.peak, "с включения не ездили — наибольшей скорости нет");

    in.state = SAFETY_LOCKED | TLM_STATE_STANDSTILL;
    v = view_at(&d, &in, 110);
    ASSERT_STR("ЖДИТЕ", v.chip, "пауза блокировки старта");
    ASSERT_EQ(DASH_COLOR_WARN, v.chip_color, "жёлтый");

    in.state = SAFETY_DRIVE | TLM_STATE_STANDSTILL;
    in.wifi = 0;
    in.ip[0] = 0;
    v = view_at(&d, &in, 120);
    ASSERT_STR("", v.line, "адреса нет — строки нет");
    ASSERT_EQ(0, v.wifi, "и значка нет");
}

void test_peak(void) {
    printf("--- test_peak ---\n");
    dash_t d;
    dash_init(&d, 0);
    dash_input_t in = driving();
    in.speed_kmh_x10 = 87;
    view_at(&d, &in, 100);
    in.speed_kmh_x10 = 142;
    view_at(&d, &in, 200);
    in.speed_kmh_x10 = 95;
    view_at(&d, &in, 300);

    in.link = NANO_LINK_LOST;              /* устаревший кадр не считается */
    in.speed_kmh_x10 = 300;
    view_at(&d, &in, 400);
    in = driving();
    in.sensors = wheels(SPEED_NO_DATA, SPEED_NO_DATA);   /* неизвестная — тоже */
    in.speed_kmh_x10 = 250;
    view_at(&d, &in, 500);

    in = driving();
    in.lever_link = LEVER_P;
    in.drive_mode = DRIVE_MODE_NEUTRAL;
    in.state = SAFETY_DRIVE | TLM_STATE_STANDSTILL;
    in.sensors = wheels(SPEED_STOPPED, SPEED_STOPPED);
    in.speed_kmh_x10 = 0;
    dash_view_t v = view_at(&d, &in, 600);
    ASSERT_EQ(DASH_SCREEN_PARK, v.screen, "стоянка");
    ASSERT_STR("макс. 14,2 км/ч", v.peak, "наибольшая известная скорость с включения");

    in.speed_kmh_x10 = 1234;               /* на стоянке скорость не растёт, но правило одно */
    in.sensors = wheels(SPEED_MOVING, SPEED_MOVING);
    in.state = SAFETY_DRIVE;
    view_at(&d, &in, 700);
    in.state = SAFETY_DRIVE | TLM_STATE_STANDSTILL;
    v = view_at(&d, &in, 800);
    ASSERT_STR("макс. 123,4 км/ч", v.peak, "от 100 км/ч дробная остаётся");
}

void test_icons(void) {
    printf("--- test_icons ---\n");
    dash_input_t in = driving();
    dash_view_t v = view(&in);
    ASSERT_EQ(0, v.turn_left, "поворотники не горят — стрелок нет");
    ASSERT_EQ(0, v.turn_right, "");
    ASSERT_EQ(0, v.head, "фара выключена — значка нет");
    ASSERT_EQ(0, v.phone, "телефон не держит управление — значка нет");
    ASSERT_STR("", v.line, "на экране езды нижней строки нет");
    ASSERT_STR("", v.peak, "наибольшая скорость — только на стоянке");

    in.lamps = (uint8_t)(1u << LIGHT_LEFT);
    in.head_on = 1;
    in.remote = 1;
    v = view(&in);
    ASSERT_EQ(1, v.turn_left, "левая лампа горит — левая стрелка");
    ASSERT_EQ(0, v.turn_right, "правая — нет");
    ASSERT_EQ(1, v.head, "фара");
    ASSERT_EQ(1, v.phone, "телефон");

    in.lamps = (uint8_t)((1u << LIGHT_LEFT) | (1u << LIGHT_RIGHT));
    v = view(&in);
    ASSERT_EQ(1, v.turn_left, "аварийка: обе");
    ASSERT_EQ(1, v.turn_right, "аварийка: обе");

    in.lamps = (uint8_t)(1u << LIGHT_HEAD);   /* фара горит, поворотники в паузе мигания */
    v = view(&in);
    ASSERT_EQ(0, v.turn_left, "пауза мигания — стрелка гаснет вместе с лампой");

    in.lamps = (uint8_t)(1u << LIGHT_RIGHT);
    in.faults = DASH_FAULT_ESTOP;
    v = view(&in);
    ASSERT_EQ(DASH_SCREEN_ESTOP, v.screen, "E-STOP");
    ASSERT_EQ(1, v.turn_right, "стрелки видны и на E-STOP");
    ASSERT_EQ(0, v.head, "значки нижнего ряда — только на экране езды");
    ASSERT_EQ(0, v.phone, "");

    dash_t d;
    dash_init(&d, 0);
    dash_input_t boot;
    memset(&boot, 0, sizeof(boot));
    boot.lamps = (uint8_t)(1u << LIGHT_LEFT);
    v = view_at(&d, &boot, 10);
    ASSERT_EQ(DASH_SCREEN_BOOT, v.screen, "заставка");
    ASSERT_EQ(0, v.turn_left, "на заставке стрелок нет");
}

int main(void) {
    printf("=== test_dash ===\n");
    test_copies_match_nano();
    test_boot_then_no_link();
    test_stale_telemetry_hidden();
    test_other_version();
    test_priority();
    test_speed_text();
    test_modes();
    test_bench();
    test_park();
    test_peak();
    test_icons();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
