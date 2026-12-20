/**
 * @file test_cfg_params.c
 * @brief Реестр параметров: одна охраняемая дверь для записи настроек
 *
 * Дефект S-3 docs/AUDIT.md. Раньше cfg_settings_set_field проверяла только
 * выход за границы структуры, поэтому brake_rate_max = 0 отключал тормоз
 * и сохранялся в EEPROM.
 *
 * Границы в реестре следуют из устройства системы, а не из вкуса: АЦП
 * десятибитный, кривых отклика три, каналов АЦП восемь, датчик тока меряет
 * до 20 А, темп торможения ноль означает отсутствие торможения.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/cfg_settings.h"
#include "../firmware/cfg_params.h"
#include "../firmware/svc_pedals.h"
#include "../firmware/cfg_board.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ==== Мок долговременной памяти ==== */
static uint8_t mock_nvm[1024];
void hal_nvm_read(uint16_t addr, uint8_t *buf, uint16_t len) {
    if (addr + len <= sizeof(mock_nvm)) memcpy(buf, mock_nvm + addr, len);
}
void hal_nvm_write(uint16_t addr, const uint8_t *buf, uint16_t len) {
    if (addr + len <= sizeof(mock_nvm)) memcpy(mock_nvm + addr, buf, len);
}
uint8_t hal_nvm_read_byte(uint16_t addr) {
    return (addr < sizeof(mock_nvm)) ? mock_nvm[addr] : 0xFF;
}
void hal_nvm_write_byte(uint16_t addr, uint8_t d) {
    if (addr < sizeof(mock_nvm)) mock_nvm[addr] = d;
}

uint8_t hal_nvm_ready(void) { return 1; }
static void fresh(void) {
    memset(mock_nvm, 0xFF, sizeof(mock_nvm));
    cfg_settings_init();
}

/** Записать u16 по смещению. */
static uint8_t set_u16(uint16_t offset, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };
    return cfg_settings_set_field(offset, b, 2);
}
/** Записать u8 по смещению. */
static uint8_t set_u8(uint16_t offset, uint8_t v) {
    return cfg_settings_set_field(offset, &v, 1);
}

#define OFF_PROFILE(i, field) \
    ((uint16_t)(offsetof(settings_t, profiles) + (i) * sizeof(drive_profile_t) \
                + offsetof(drive_profile_t, field)))

/* ====================================================================
 *  S-3: значения, ломающие поведение
 * ==================================================================== */

void test_zero_brake_rate_rejected(void) {
    printf("--- test_zero_brake_rate_rejected ---\n");
    fresh();
    uint16_t off = OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_max);
    uint16_t before = cfg_settings_get_profile(DRIVE_MODE_ECO)->brake_rate_max;

    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(off, 0),
              "S-3: brake_rate_max = 0 отвергнут — это отключение тормоза");
    ASSERT_EQ(before, cfg_settings_get_profile(DRIVE_MODE_ECO)->brake_rate_max,
              "S-3: настройки не изменились");

    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_min), 0),
              "S-3: brake_rate_min = 0 тоже отвергнут");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, decel_rate), 0),
              "decel_rate = 0 — машина не замедляется при отпускании газа");
}

void test_zero_ema_alpha_rejected(void) {
    printf("--- test_zero_ema_alpha_rejected ---\n");
    fresh();
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, pedal_ema_alpha), 0),
              "alpha = 0 останавливает фильтр: педаль замирает навсегда");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, pedal_ema_alpha), 1),
              "alpha = 1 тоже: после отпускания газа ШИМ спадал 9,6 с (S-11)");
}

void test_adc_raw_bounds(void) {
    printf("--- test_adc_raw_bounds ---\n");
    fresh();
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, pedal_gas_max), 1023),
              "верхняя точка калибровки 1023 — предел десятибитного АЦП");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(offsetof(settings_t, pedal_gas_max), 1024),
              "1024 отвергнуто: АЦП столько не выдаёт");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(offsetof(settings_t, pedal_gas_max), 65535),
              "и тем более 65535");
}

void test_enum_bounds(void) {
    printf("--- test_enum_bounds ---\n");
    fresh();
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, pedal_gas_curve), 2),
              "кривая 2 (s-curve) допустима");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, pedal_gas_curve), 3),
              "кривой 3 не существует");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, gas_combinator), PEDAL_COMBINE_COUNT),
              "комбинатора за пределом перечисления не существует");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, adc_ch_pedal_gas), ADC_CHANNEL_COUNT),
              "канала АЦП за пределом не существует");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, uart_baud_code), UART_BAUD_CODE_COUNT),
              "кода скорости за пределом таблицы не существует");
}

/* Входы рычага и полярность (ADR-0057): номер входа 0…7 или 0xFF — «не
   назначен»; менять — только на стоянке. Неверную связку запись не
   отвергает: поля меняются по одному в любом порядке, а рычаг при неверной
   связке стоит в P (test_svc_mode). */
void test_din_params(void) {
    printf("--- test_din_params ---\n");
    fresh();
    static const struct { uint16_t id; uint16_t off; } F[] = {
        { 0x0D03, offsetof(settings_t, din_lever_p) },
        { 0x0D04, offsetof(settings_t, din_lever_r) },
        { 0x0D05, offsetof(settings_t, din_lever_f1) },
        { 0x0D06, offsetof(settings_t, din_lever_f2) },
    };
    for (unsigned i = 0; i < sizeof(F) / sizeof(F[0]); i++) {
        param_desc_t d;
        ASSERT_EQ(1, cfg_params_find_by_id(F[i].id, &d), "вход рычага описан в реестре");
        ASSERT_EQ(F[i].off, d.offset, "по своему смещению");
        ASSERT_EQ(1, (d.flags & PARAM_FLAG_REQUIRES_STOP) ? 1 : 0, "менять — на стоянке");
        ASSERT_EQ(1, (d.flags & PARAM_FLAG_ALLOW_FF) ? 1 : 0, "0xFF — не назначен");
        ASSERT_EQ(DIN_COUNT - 1, d.max, "входов восемь");
        ASSERT_EQ(PARAM_OK, set_u8(F[i].off, 7), "вход 7 допустим");
        ASSERT_EQ(PARAM_OK, set_u8(F[i].off, DIN_NONE), "«не назначен» допустим");
        ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(F[i].off, DIN_COUNT), "входа 8 нет");
    }
    param_desc_t m;
    ASSERT_EQ(1, cfg_params_find_by_id(0x0D07, &m), "маска полярности описана");
    ASSERT_EQ(offsetof(settings_t, din_active_high), m.offset, "по своему смещению");
    ASSERT_EQ(1, (m.flags & PARAM_FLAG_REQUIRES_STOP) ? 1 : 0, "менять — на стоянке");
    ASSERT_EQ(255, m.max, "любая маска");
    fresh();
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, din_lever_r), PANEL_BIT_F1),
              "два положения на одном входе запись не отвергает (связку проверяет рычаг)");
}

void test_current_limit_bounded_by_sensor(void) {
    printf("--- test_current_limit_bounded_by_sensor ---\n");
    fresh();
    /* Защиты по току нет (ADR-0043), и запись порога отвергается
       (ADR-0044). Граница в описании осталась: её получит защита. */
    param_desc_t d;
    ASSERT_EQ(1, cfg_params_find_by_offset(offsetof(settings_t, current_limit_hard_ma), &d),
              "порог тока описан в реестре");
    ASSERT_EQ(20000, d.max, "граница — 20 А, предел датчика ACS712-20A");
}

/* ====================================================================
 *  S-11: границы из обещаний отклика (ADR-0035)
 *
 *  Эталоны посчитаны вручную, такт управления 100 Гц:
 *    - отпущенный газ, 1023 → 0: темп 341 даёт 1023/341 = 3,000 с — в
 *      обещанных 3 с; темп 340 даёт 3,009 с — уже нарушение;
 *    - лёгкий тормоз: 1023/293 = 3,49 с — в обещанных 3,5 с; 292 — 3,503 с;
 *    - полный тормоз и E-STOP: 1023/1023 = 1,000 с; 1022 — 1,001 с;
 *    - разгон 0 → 1023 не быстрее 0,5 с: 1023/2046 = 0,500 с; 2047 — 0,4998 с;
 *    - фильтр педали показывает 90 % скачка за n = ln 0,1 / ln(1 − α/256)
 *      тактов: α = 23 → 24,46, то есть 25 тактов = 250 мс; α = 22 → 25,5,
 *      то есть 26 тактов = 260 мс;
 *    - вход скорости ZS-X11H по паспорту — 50 Гц…20 кГц; Timer1 с делителем
 *      1 в Phase-Correct ниже 16 000 000 / (2 × 65535) = 122,07 Гц не идёт,
 *      значит 123…20000;
 *    - сторож виртуальной педали: клиент повторяет команду раз в 100 мс
 *      (PROTOCOL.md), значит не короче 200 мс; веб, замолчавший с газом,
 *      ведёт машину не дольше 1 с.
 * ==================================================================== */

/** Граница u16: bad отвергнуто и не записано, good принято. */
static void edge_u16(uint16_t off, uint16_t bad, uint16_t good, const char *what) {
    char msg[160];
    uint8_t before[2];
    memcpy(before, (const uint8_t *)cfg_settings_get() + off, 2);
    snprintf(msg, sizeof(msg), "%s: %u отвергнуто", what, (unsigned)bad);
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(off, bad), msg);
    snprintf(msg, sizeof(msg), "%s: после отказа поле не изменилось", what);
    ASSERT_EQ(0, memcmp(before, (const uint8_t *)cfg_settings_get() + off, 2), msg);
    snprintf(msg, sizeof(msg), "%s: %u принято", what, (unsigned)good);
    ASSERT_EQ(PARAM_OK, set_u16(off, good), msg);
}

void test_release_and_brake_floors(void) {
    printf("--- test_release_and_brake_floors ---\n");
    fresh();
    edge_u16(OFF_PROFILE(DRIVE_MODE_ECO, decel_rate), 340, 341,
             "decel_rate: отпущенный газ снимает ШИМ не дольше 3 с");
    edge_u16(OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_min), 292, 293,
             "brake_rate_min: лёгкий тормоз — не дольше 3,5 с");
    edge_u16(OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_max), 1022, 1023,
             "brake_rate_max: полный тормоз и E-STOP — не дольше 1 с");
    /* Одно описание на все профили: граница действует и в Sport */
    edge_u16(OFF_PROFILE(DRIVE_MODE_SPORT, brake_rate_max), 1022, 1023,
             "brake_rate_max в Sport");
}

void test_accel_ceiling(void) {
    printf("--- test_accel_ceiling ---\n");
    fresh();
    /* Нулевой разгон — «режим не разгоняется». В отличие от нулевого спада
       это безопасно: машина просто не едет. Им держатся профили без
       движения, даже если их потолок кто-то поднимет (ревью PR #39). */
    ASSERT_EQ(PARAM_OK, set_u16(OFF_PROFILE(DRIVE_MODE_NEUTRAL, accel_rate), 0),
              "accel_rate = 0 допустим: режим не разгоняется");
    edge_u16(OFF_PROFILE(DRIVE_MODE_SPORT, accel_rate), 2047, 2046,
             "accel_rate: 0 → 1023 не быстрее 0,5 с");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(OFF_PROFILE(DRIVE_MODE_SPORT, accel_rate), 65535),
              "T-9: темп 65535 — скачок за такт, отвергнут");
}

void test_pedal_filter_floor(void) {
    printf("--- test_pedal_filter_floor ---\n");
    fresh();
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, pedal_ema_alpha), 22),
              "alpha 22: 90 % скачка за 260 мс — дольше обещанных 250 мс");
    ASSERT_EQ(40, cfg_settings_get()->pedal_ema_alpha, "после отказа фильтр прежний");
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, pedal_ema_alpha), 23),
              "alpha 23: 25 тактов = 250 мс — принято");
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, pedal_ema_alpha), 255),
              "alpha 255 — фильтр почти выключен, отклик быстрее — принято");
}

void test_pwm_frequency_passport(void) {
    printf("--- test_pwm_frequency_passport ---\n");
    fresh();
    edge_u16(OFF_PROFILE(DRIVE_MODE_SPORT, pwm_freq_hz), 20001, 20000,
             "pwm_freq_hz: паспорт ZS-X11H — до 20 кГц");
    edge_u16(OFF_PROFILE(DRIVE_MODE_SPORT, pwm_freq_hz), 122, 123,
             "pwm_freq_hz: ниже 123 Гц таймер не настраивается");
}

void test_pedal_watchdog_bounds(void) {
    printf("--- test_pedal_watchdog_bounds ---\n");
    fresh();
    edge_u16(offsetof(settings_t, uart_pedal_timeout_ms), 199, 200,
             "uart_pedal_timeout_ms: короче двух повторов клиента — педаль мигает");
    edge_u16(offsetof(settings_t, uart_pedal_timeout_ms), 1001, 1000,
             "uart_pedal_timeout_ms: замолчавший веб ведёт машину не дольше 1 с");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u16(offsetof(settings_t, uart_pedal_timeout_ms), 65535),
              "65535 — сторож фактически выключен (AUDIT S-3, таблица) — отвергнуто");
}

/* ====================================================================
 *  S-11: связи полей. Значение допустимо само по себе, но не вместе
 *  с соседями. Отказ — PARAM_RELATION, поле остаётся прежним.
 * ==================================================================== */

void test_lever_profiles_and_direction(void) {
    printf("--- test_lever_profiles_and_direction ---\n");
    fresh();
    /* На позиции 1 и 2 рычага — только профили «вперёд» (ADR-0040) */
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, lever_f2_profile), DRIVE_MODE_SPORT),
              "Sport на позицию 2 — можно");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, lever_f1_profile), DRIVE_MODE_REVERSE),
              "Reverse на позицию «вперёд» — нельзя");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, lever_f1_profile), DRIVE_MODE_NEUTRAL),
              "профиль без движения — тоже нельзя");
    /* Направление задаёт рычаг: поле профиля только для чтения */
    ASSERT_EQ(PARAM_READONLY, set_u8(OFF_PROFILE(DRIVE_MODE_ECO, direction), 1),
              "Eco назад записать нельзя");
}

void test_link_policy_bounds(void) {
    printf("--- test_link_policy_bounds ---\n");
    fresh();
    /* Пульт шлёт LINK_STATUS раз в 200 мс: сторож короче двух периодов
       даёт ложные потери; сверху — отказ замечен не позже 2 с. */
    edge_u16(offsetof(settings_t, uart_timeout_ms), 399, 400,
             "uart_timeout_ms: не короче двух периодов LINK_STATUS");
    edge_u16(offsetof(settings_t, uart_timeout_ms), 2001, 2000,
             "uart_timeout_ms: отказ пульта замечен не позже 2 с");
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, link_lost_policy), LINK_POLICY_STOP),
              "политика STOP допустима");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, remote_lost_policy), LINK_POLICY_COUNT),
              "политики за пределом перечисления нет");
}

void test_brake_rate_order(void) {
    printf("--- test_brake_rate_order ---\n");
    fresh();
    /* Eco: 300…1500. Сильнее нажатие — слабее тормоз: так быть не может,
       а на AVR формула при min > max ещё и проваливается (T-8). */
    ASSERT_EQ(PARAM_RELATION, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_min), 1501),
              "brake_rate_min выше brake_rate_max — отказ");
    ASSERT_EQ(300, cfg_settings_get_profile(DRIVE_MODE_ECO)->brake_rate_min,
              "после отказа brake_rate_min прежний");
    ASSERT_EQ(PARAM_OK, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_min), 1500),
              "равенство допустимо: тормоз не зависит от силы нажатия");
    ASSERT_EQ(PARAM_RELATION, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, brake_rate_max), 1499),
              "и с другой стороны: brake_rate_max ниже brake_rate_min — отказ");
    ASSERT_EQ(1500, cfg_settings_get_profile(DRIVE_MODE_ECO)->brake_rate_max,
              "после отказа brake_rate_max прежний");
}

void test_deadzone_below_ceiling(void) {
    printf("--- test_deadzone_below_ceiling ---\n");
    fresh();
    /* Пол мотора (motor_deadzone = 30) не может быть выше потолка режима:
       иначе Eco, ограниченный родителем до 100, едет на 255. */
    ASSERT_EQ(PARAM_OK, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, max_pwm), 100),
              "потолок Eco 100 выше пола 30 — принят");
    ASSERT_EQ(PARAM_RELATION, set_u8(offsetof(settings_t, motor_deadzone), 101),
              "пол 101 выше потолка Eco 100 — отказ");
    ASSERT_EQ(30, cfg_settings_get()->motor_deadzone, "после отказа пол прежний");
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, motor_deadzone), 100),
              "пол, равный потолку, допустим");
    ASSERT_EQ(PARAM_RELATION, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, max_pwm), 99),
              "потолок ниже пола — отказ и со стороны потолка");
    ASSERT_EQ(100, cfg_settings_get_profile(DRIVE_MODE_ECO)->max_pwm, "потолок прежний");
    ASSERT_EQ(PARAM_OK, set_u16(OFF_PROFILE(DRIVE_MODE_ECO, max_pwm), 0),
              "потолок 0 — режим без движения, пол к нему не относится");
}

void test_pedal_calibration_order(void) {
    printf("--- test_pedal_calibration_order ---\n");
    fresh();
    /* min >= max: util_map_u16 отдаёт 0 при любом нажатии. Для газа это
       мёртвая педаль, для тормоза — тормоз, которого нет. */
    ASSERT_EQ(PARAM_RELATION, set_u16(offsetof(settings_t, pedal_brake_min), 1000),
              "тормоз: min, равный max, — отказ");
    ASSERT_EQ(10, cfg_settings_get()->pedal_brake_min, "калибровка тормоза прежняя");
    ASSERT_EQ(PARAM_RELATION, set_u16(offsetof(settings_t, pedal_brake_max), 10),
              "тормоз: max, равный min, — отказ");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, pedal_brake_min), 999),
              "тормоз: min ниже max — принят");
    ASSERT_EQ(PARAM_RELATION, set_u16(offsetof(settings_t, pedal_gas_min), 1001),
              "газ: min выше max — отказ");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, pedal_gas_min), 164),
              "газ: холловая педаль в покое 0,8 В — принята");
}

void test_brake_combinator_max_only(void) {
    printf("--- test_brake_combinator_max_only ---\n");
    fresh();
    /* Решение REVIEW строка 7: в машине тормоз — всегда сильнейший из двух.
       UART_PRIORITY даёт лёгкому тормозу из веба перебить полный тормоз
       ребёнка, PHYSICAL_ONLY отнимает тормоз у родителя, UART_ONLY —
       у ребёнка. Все пять — только в отладочной сборке. */
#if BOARD_BRAKE_COMBINATOR_ANY
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, brake_combinator), PEDAL_COMBINE_UART_ONLY),
              "отладочная сборка: любой комбинатор тормоза");
#else
    for (uint8_t c = PEDAL_COMBINE_ADDITIVE_CLAMP; c < PEDAL_COMBINE_COUNT; c++) {
        char msg[128];
        snprintf(msg, sizeof(msg), "комбинатор тормоза %u в рабочей сборке — отказ", (unsigned)c);
        ASSERT_EQ(PARAM_OUT_OF_RANGE, set_u8(offsetof(settings_t, brake_combinator), c), msg);
    }
    ASSERT_EQ(PEDAL_COMBINE_MAX, cfg_settings_get()->brake_combinator, "тормоз остался MAX");
#endif
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, brake_combinator), PEDAL_COMBINE_MAX),
              "MAX допустим всегда");
    ASSERT_EQ(PARAM_OK, set_u8(offsetof(settings_t, gas_combinator), PEDAL_COMBINE_UART_ONLY),
              "газ — любой: газ, отнятый у ребёнка, машину не разгонит");
}

void test_defaults_pass_registry(void) {
    printf("--- test_defaults_pass_registry ---\n");
    fresh();
    /* Каждое поле умолчаний, записанное обратно своим же значением, должно
       пройти реестр. Иначе умолчания сами нарушают обещания: так было
       с нулевыми темпами профилей Locked, Neutral, Handbrake и Failsafe. */
    int refused = 0, checked = 0;
    for (uint16_t off = 0; off < sizeof(settings_t); off++) {
        param_desc_t d;
        if (!cfg_params_find_by_offset(off, &d) || d.offset != off) continue;
        if (d.flags & PARAM_FLAG_READONLY) continue;
        uint8_t size = (d.type == PARAM_U8) ? 1 : 2;
        uint8_t cur[2];
        memcpy(cur, (const uint8_t *)cfg_settings_get() + off, size);
        /* Поле, которое прошивка не читает, не пишется (ADR-0044), но его
           умолчание всё равно обязано лежать в границах: иначе блок из
           EEPROM при загрузке считался бы испорченным */
        uint8_t st;
        if (d.flags & PARAM_FLAG_UNUSED) {
            int32_t v = 0;
            (void)cfg_params_decode(&d, cur, size, &v);
            st = cfg_params_check(&d, v);
        } else {
            st = cfg_settings_set_field(off, cur, size);
        }
        checked++;
        if (st != PARAM_OK) {
            refused++;
            printf("    умолчание отвергнуто: id 0x%04X, смещение %u, статус %u\n",
                   (unsigned)d.id, (unsigned)off, (unsigned)st);
        }
    }
    ASSERT_EQ(0, refused, "все умолчания проходят границы и связи");
    ASSERT_EQ(1, checked > 100, "проверены все поля, включая девять профилей");
}

/* ====================================================================
 *  Механика реестра
 * ==================================================================== */

void test_readonly_padding(void) {
    printf("--- test_readonly_padding ---\n");
    fresh();
    ASSERT_EQ(PARAM_READONLY, set_u8(offsetof(settings_t, _pad1), 5),
              "байт выравнивания не предназначен для записи");
}

void test_unknown_offset(void) {
    printf("--- test_unknown_offset ---\n");
    fresh();
    /* Смещение внутрь поля, а не на его начало */
    ASSERT_EQ(PARAM_UNKNOWN, set_u8((uint16_t)(offsetof(settings_t, pedal_gas_min) + 1), 7),
              "середина поля — не поле: раньше сюда молча писался мусор");
}

void test_out_of_bounds(void) {
    printf("--- test_out_of_bounds ---\n");
    fresh();
    ASSERT_EQ(PARAM_OUT_OF_BOUNDS, set_u16((uint16_t)(sizeof(settings_t) - 1), 1),
              "запись за конец структуры отвергнута");
}

void test_size_mismatch(void) {
    printf("--- test_size_mismatch ---\n");
    fresh();
    ASSERT_EQ(PARAM_SIZE_MISMATCH, set_u8(offsetof(settings_t, pedal_gas_min), 5),
              "один байт в двухбайтовое поле — рассинхронизация схемы веба");
    ASSERT_EQ(PARAM_SIZE_MISMATCH, set_u16(offsetof(settings_t, motor_deadzone), 5),
              "два байта в однобайтовое поле — то же самое");
}

void test_allow_ff_sentinel(void) {
    printf("--- test_allow_ff_sentinel ---\n");
    fresh();
    /* Единственное поле с меткой 0xFF — кривая педали профиля. Её не читает
       никто (T-7), и запись отвергается (ADR-0044), поэтому метка
       проверяется по описанию: им же проверяется блок из EEPROM */
    param_desc_t d;
    ASSERT_EQ(1, cfg_params_find_by_offset(OFF_PROFILE(DRIVE_MODE_SPORT, pedal_curve), &d),
              "кривая педали профиля описана");
    ASSERT_EQ(PARAM_OK, cfg_params_check(&d, 0xFF),
              "0xFF в профиле означает «брать общую кривую» и допустим");
    ASSERT_EQ(PARAM_OK, cfg_params_check(&d, 2), "обычное значение тоже");
    ASSERT_EQ(PARAM_OUT_OF_RANGE, cfg_params_check(&d, 3), "а 3 — нет");
}

void test_valid_write_lands(void) {
    printf("--- test_valid_write_lands ---\n");
    fresh();
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, pedal_gas_min), 42),
              "допустимое значение принято");
    ASSERT_EQ(42, cfg_settings_get()->pedal_gas_min, "и записано");

    uint16_t off = OFF_PROFILE(DRIVE_MODE_SPORT, max_pwm);
    ASSERT_EQ(PARAM_OK, set_u16(off, 900), "запись в профиль принята");
    ASSERT_EQ(900, cfg_settings_get_profile(DRIVE_MODE_SPORT)->max_pwm, "и попала в нужный профиль");
    ASSERT_EQ(1023, cfg_settings_get_profile(DRIVE_MODE_ECO)->max_pwm == 900 ? 900 : 1023,
              "соседний профиль не задет");
}

void test_every_profile_validated(void) {
    printf("--- test_every_profile_validated ---\n");
    fresh();
    /* Одно описание поля профиля обслуживает все девять профилей */
    int rejected = 0;
    for (int i = 0; i < DRIVE_MODE_COUNT; i++) {
        if (set_u16(OFF_PROFILE(i, brake_rate_max), 0) == PARAM_OUT_OF_RANGE) rejected++;
    }
    ASSERT_EQ(DRIVE_MODE_COUNT, rejected, "нулевой тормоз отвергнут во всех девяти профилях");
}

/* ====================================================================
 *  Таблица
 * ==================================================================== */

void test_fields_cover_settings(void) {
    printf("--- test_fields_cover_settings ---\n");
    /* Блок из EEPROM переносится в ОЗУ по полям реестра (ADR-0035). Байт,
       не описанный ни одним полем, при загрузке молча стал бы умолчанием.
       Поэтому каждое новое поле settings_t обязано попасть в реестр. */
    static uint8_t cover[sizeof(settings_t)];
    memset(cover, 0, sizeof(cover));
    for (uint16_t i = 0; i < cfg_params_field_count(); i++) {
        param_desc_t d;
        cfg_params_field(i, &d);
        for (uint8_t b = 0; b < cfg_params_size(&d); b++) {
            if (d.offset + b < sizeof(settings_t)) cover[d.offset + b]++;
        }
    }
    int holes = 0, twice = 0;
    for (uint16_t i = 0; i < sizeof(settings_t); i++) {
        if (cover[i] == 0) holes++;
        if (cover[i] > 1) twice++;
    }
    ASSERT_EQ(0, holes, "каждый байт settings_t описан полем реестра");
    ASSERT_EQ(0, twice, "и ни один — дважды");
    param_desc_t d;
    ASSERT_EQ(0, cfg_params_field(cfg_params_field_count(), &d), "за последним полем — ничего");
}

void test_registry_lookup(void) {
    printf("--- test_registry_lookup ---\n");
    param_desc_t d;
    ASSERT_EQ(1, cfg_params_find_by_id(0x0201, &d), "поиск по идентификатору находит поле");
    ASSERT_EQ(offsetof(settings_t, pedal_gas_min), d.offset, "смещение то самое");
    ASSERT_EQ(PARAM_U16, d.type, "тип тот самый");
    ASSERT_EQ(0, cfg_params_find_by_id(0xFFFF, &d), "несуществующий идентификатор не находится");
    ASSERT_EQ(1, cfg_params_count() > 0, "реестр не пуст");
}

void test_every_descriptor_sane(void) {
    printf("--- test_every_descriptor_sane ---\n");
    int bad_range = 0, bad_id = 0;
    for (uint8_t i = 0; i < cfg_params_count(); i++) {
        param_desc_t d;
        cfg_params_get(i, &d);
        if (d.min > d.max) bad_range++;
        if (d.id == 0) bad_id++;
        /* Идентификаторы уникальны */
        for (uint8_t j = 0; j < i; j++) {
            param_desc_t e;
            cfg_params_get(j, &e);
            if (e.id == d.id) bad_id++;
        }
    }
    ASSERT_EQ(0, bad_range, "ни у одного параметра min не больше max");
    ASSERT_EQ(0, bad_id, "идентификаторы ненулевые и не повторяются");
}

/* Чтение настроек (решение владельца 09.12.2026, развилка 7): веб строит
   вкладку настроек сам из ответов прошивки, и новая настройка не требует
   правки веба. Значит, имя поля отдаёт прошивка — то самое имя из
   settings_t, чтобы они никогда не разошлись. У полей профиля впереди
   режим: eco.decel_rate. */
void test_every_field_has_a_name(void) {
    printf("--- test_every_field_has_a_name ---\n");
    fresh();
    char names[160][CFG_PARAMS_NAME_MAX + 1];
    uint16_t n = cfg_params_field_count();
    ASSERT_EQ(1, n <= 160, "поля помещаются в проверку");
    int empty = 0, dup = 0, too_long = 0, bad_char = 0;
    for (uint16_t i = 0; i < n; i++) {
        uint8_t len = cfg_params_field_name(i, names[i], sizeof(names[i]));
        if (len == 0) empty++;
        if (len > CFG_PARAMS_NAME_MAX || strlen(names[i]) != len) too_long++;
        for (uint8_t k = 0; k < len; k++) {
            char c = names[i][k];
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.')) bad_char++;
        }
        for (uint16_t j = 0; j < i; j++) if (strcmp(names[i], names[j]) == 0) dup++;
    }
    ASSERT_EQ(0, empty, "у каждого поля есть имя");
    ASSERT_EQ(0, dup, "имена не повторяются");
    ASSERT_EQ(0, too_long, "имена влезают в CFG_PARAMS_NAME_MAX");
    ASSERT_EQ(0, bad_char, "имена — строчная латиница, цифры, _ и точка");

    /* Эталоны: имя совпадает со смещением поля */
    int found_gas_min = 0, found_eco_decel = 0, found_failsafe_max = 0;
    for (uint16_t i = 0; i < n; i++) {
        param_desc_t d;
        (void)cfg_params_field(i, &d);
        if (strcmp(names[i], "pedal_gas_min") == 0)
            found_gas_min = (d.offset == offsetof(settings_t, pedal_gas_min));
        if (strcmp(names[i], "eco.decel_rate") == 0)
            found_eco_decel = (d.offset == offsetof(settings_t, profiles)
                               + DRIVE_MODE_ECO * sizeof(drive_profile_t)
                               + offsetof(drive_profile_t, decel_rate));
        if (strcmp(names[i], "failsafe.brake_rate_max") == 0)
            found_failsafe_max = (d.offset == offsetof(settings_t, profiles)
                                  + DRIVE_MODE_FAILSAFE * sizeof(drive_profile_t)
                                  + offsetof(drive_profile_t, brake_rate_max));
    }
    ASSERT_EQ(1, found_gas_min, "pedal_gas_min — на своём смещении");
    ASSERT_EQ(1, found_eco_decel, "eco.decel_rate — темп спада профиля Eco");
    ASSERT_EQ(1, found_failsafe_max, "failsafe.brake_rate_max — самое длинное имя");

    char buf[CFG_PARAMS_NAME_MAX + 1];
    ASSERT_EQ(0, cfg_params_field_name(n, buf, sizeof(buf)), "за последним полем — имени нет");
    ASSERT_EQ(0, cfg_params_field_name(0, buf, 4), "короткий буфер — отказ, а не обрезанное имя");
}

/* ====================================================================
 *  Канал тока и опора АЦП (ADR-0045): границы и связи
 *
 *  Опора — питание ATmega328P на 16 МГц: 4,5…5,5 В по даташиту, AVCC
 *  соединена с VCC. Чувствительность ноль — деление на ноль. Ноль датчика
 *  лежит внутри линейного участка канала: min < ноль < max.
 * ==================================================================== */

void test_current_channel_bounds(void) {
    printf("--- test_current_channel_bounds ---\n");
    fresh();
    edge_u16(offsetof(settings_t, adc_ref_mv), 4499, 4500, "опора АЦП снизу");
    edge_u16(offsetof(settings_t, adc_ref_mv), 5501, 5500, "опора АЦП сверху");
    edge_u16(offsetof(settings_t, current_mv_per_a_x10), 0, 1, "чувствительность");
    edge_u16(offsetof(settings_t, current_max_mv), 5501, 4500, "край сверху (rail-to-rail — 4,5 В)");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, current_max_mv), 3000), "край сверху — обратно 3,0 В");
    ASSERT_EQ(PARAM_RELATION, set_u16(offsetof(settings_t, current_min_mv), 2600),
              "край снизу выше нуля — связь нарушена");
    ASSERT_EQ(PARAM_RELATION, set_u16(offsetof(settings_t, current_max_mv), 2400),
              "край сверху ниже нуля — связь нарушена");
    ASSERT_EQ(PARAM_RELATION, set_u16(offsetof(settings_t, current_zero_mv), 3000),
              "ноль на краю — связь нарушена");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, current_zero_mv), 2600), "ноль внутри — можно");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, current_zero_window_mv), 50), "окно нуля — можно");
    param_desc_t d;
    ASSERT_EQ(1, cfg_params_find_by_offset(offsetof(settings_t, adc_ref_mv), &d), "опора в реестре");
    ASSERT_EQ(0, d.flags & PARAM_FLAG_REQUIRES_STOP, "меняется и на ходу: это только замер");

    /* Фильтр энкодера (v9): 0 — фильтр выключен; сверху — предел типа,
       65,5 мс, и он заведомо меньше порога остановки 500 мс: фильтр не
       превратит едущее колесо в стоящее */
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, encoder_min_period_us), 0), "фильтр 0 — выключен");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, encoder_min_period_us), 65535), "предел типа");
    ASSERT_EQ(1, cfg_params_find_by_offset(offsetof(settings_t, encoder_min_period_us), &d),
              "фильтр в реестре");
    ASSERT_EQ(PARAM_FLAG_TYPE_MAX, d.flags & PARAM_FLAG_TYPE_MAX, "верх — предел типа, сужается после замеров");
}

/* ====================================================================
 *  W-10, ADR-0044: поля, которые прошивка не читает
 *
 *  Список сверен поиском чтений по firmware/ 09.12.2026. Его же держит
 *  CI-сторож tools/ci/check_unused_params.py: появилась функция — поле
 *  уходит отсюда вместе с флагом.
 * ==================================================================== */

static const char *const UNUSED_FIELDS[] = {
    "eps_kp", "eps_ki", "eps_kd", "eps_center",
    "current_limit_soft_ma", "current_limit_hard_ma", "current_limit_time_ms",
    "diff_enabled", "diff_gain", "uart_baud_probation_ms",
};

static int listed_unused(const char *name) {
    const char *dot = strchr(name, '.');
    if (dot && strcmp(dot + 1, "pedal_curve") == 0) return 1;   /* T-7: во всех профилях */
    for (size_t i = 0; i < sizeof(UNUSED_FIELDS) / sizeof(UNUSED_FIELDS[0]); i++)
        if (strcmp(name, UNUSED_FIELDS[i]) == 0) return 1;
    return 0;
}

void test_unused_fields_flagged(void) {
    printf("--- test_unused_fields_flagged ---\n");
    fresh();
    uint16_t n = cfg_params_field_count();
    int flagged = 0, mismatch = 0, readonly_too = 0;
    for (uint16_t i = 0; i < n; i++) {
        param_desc_t d;
        char name[CFG_PARAMS_NAME_MAX + 1];
        (void)cfg_params_field(i, &d);
        (void)cfg_params_field_name(i, name, sizeof(name));
        int has = (d.flags & PARAM_FLAG_UNUSED) ? 1 : 0;
        flagged += has;
        if (has && (d.flags & PARAM_FLAG_READONLY)) readonly_too++;
        if (has != listed_unused(name)) {
            mismatch++;
            printf("    %s: флаг %d, в списке %d\n", name, has, listed_unused(name));
        }
    }
    ASSERT_EQ(19, flagged, "19 полей: 10 одиночных и кривая педали в 9 профилях");
    ASSERT_EQ(0, mismatch, "флаг стоит ровно у непрочитанных полей");
    ASSERT_EQ(0, readonly_too, "«только чтение» и «не используется» не смешиваются");
}

void test_unused_field_write_refused(void) {
    printf("--- test_unused_field_write_refused ---\n");
    fresh();
    int16_t kp = cfg_settings_get()->eps_kp;
    ASSERT_EQ(PARAM_UNUSED, set_u16(offsetof(settings_t, eps_kp), 300),
              "eps_kp: руля нет — запись отвергнута");
    ASSERT_EQ(kp, cfg_settings_get()->eps_kp, "и значение не изменилось");
    ASSERT_EQ(PARAM_UNUSED, set_u16(offsetof(settings_t, current_limit_hard_ma), 10000),
              "порог тока: защиты нет — отвергнута");
    uint8_t curve = cfg_settings_get_profile(DRIVE_MODE_ECO)->pedal_curve;
    ASSERT_EQ(PARAM_UNUSED, set_u8(OFF_PROFILE(DRIVE_MODE_ECO, pedal_curve), (uint8_t)(curve == 2 ? 0 : 2)),
              "кривая педали профиля не действует (T-7) — отвергнута");
    ASSERT_EQ(curve, cfg_settings_get_profile(DRIVE_MODE_ECO)->pedal_curve, "и не изменилась");
    ASSERT_EQ(PARAM_OK, set_u16(offsetof(settings_t, pedal_gas_min), 20),
              "прочитанное прошивкой поле пишется как раньше");
}

int main(void) {
    printf("=========================================\n");
    printf("  cfg_params Unit Tests\n");
    printf("=========================================\n\n");

    test_zero_brake_rate_rejected();
    test_zero_ema_alpha_rejected();
    test_adc_raw_bounds();
    test_enum_bounds();
    test_din_params();
    test_current_limit_bounded_by_sensor();
    test_release_and_brake_floors();
    test_accel_ceiling();
    test_pedal_filter_floor();
    test_pwm_frequency_passport();
    test_pedal_watchdog_bounds();
    test_lever_profiles_and_direction();
    test_link_policy_bounds();
    test_brake_rate_order();
    test_deadzone_below_ceiling();
    test_pedal_calibration_order();
    test_brake_combinator_max_only();
    test_defaults_pass_registry();
    test_readonly_padding();
    test_unknown_offset();
    test_out_of_bounds();
    test_size_mismatch();
    test_allow_ff_sentinel();
    test_valid_write_lands();
    test_every_profile_validated();
    test_fields_cover_settings();
    test_registry_lookup();
    test_every_descriptor_sane();
    test_every_field_has_a_name();
    test_current_channel_bounds();
    test_unused_fields_flagged();
    test_unused_field_write_refused();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
