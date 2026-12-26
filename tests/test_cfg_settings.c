/**
 * @file test_cfg_settings.c
 * @brief Юнит-тест cfg_settings с мок-EEPROM
 *
 * Компиляция:
 *   gcc -std=c11 -o test_cfg_settings test_cfg_settings.c \
 *       ../cfg/cfg_settings.c ../util/util_crc.c
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/cfg_settings.h"
#include "../firmware/cfg_params.h"
#include "../firmware/util_crc.h"
#include "../firmware/cfg_board.h"
#include "../firmware/svc_pedals.h"

static int pass = 0, fail = 0;
#define ASSERT(cond, msg) do { if (cond) pass++; else { printf("  FAIL: %s\n", msg); fail++; } } while(0)
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ==== Mock EEPROM ==== */
static uint8_t mock_eeprom[1024];

void hal_nvm_read(uint16_t addr, uint8_t *buf, uint16_t len) {
    if (addr + len <= sizeof(mock_eeprom))
        memcpy(buf, mock_eeprom + addr, len);
}

void hal_nvm_write(uint16_t addr, const uint8_t *buf, uint16_t len) {
    if (addr + len <= sizeof(mock_eeprom))
        memcpy(mock_eeprom + addr, buf, len);
}

uint8_t hal_nvm_read_byte(uint16_t addr) {
    return (addr < sizeof(mock_eeprom)) ? mock_eeprom[addr] : 0xFF;
}

static int mock_byte_writes;
static int mock_last_addr = -1;     /* куда была последняя побайтовая запись */
static int mock_stuck_addr = -1;    /* изношенная ячейка: запись не меняет её */
void hal_nvm_write_byte(uint16_t addr, uint8_t data) {
    if (addr < sizeof(mock_eeprom)) {
        if ((int)addr != mock_stuck_addr) mock_eeprom[addr] = data;
        mock_byte_writes++; mock_last_addr = addr;
    }
}

/* Готовность памяти: 0 — прошлая запись ещё идёт (3,3 мс на AVR) */
static uint8_t mock_ready = 1;
uint8_t hal_nvm_ready(void) { return mock_ready; }
/* ==== Tests ==== */

void test_defaults_on_empty_eeprom(void) {
    printf("--- test_defaults_on_empty_eeprom ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    cfg_settings_init();

    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(), "should use defaults");

    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(10,  s->pedal_gas_min, "default gas_min");
    ASSERT_EQ(1000,s->pedal_gas_max, "default gas_max");
    ASSERT_EQ(40,  s->pedal_ema_alpha, "default ema_alpha");
    ASSERT_EQ(200, s->eps_kp, "default eps_kp");
    ASSERT_EQ(512, s->eps_center, "default eps_center");
}

void test_save_and_reload(void) {
    printf("--- test_save_and_reload ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    /* Init defaults and modify */
    cfg_settings_init();
    settings_t *s = cfg_settings_get_mutable();
    s->pedal_gas_min = 42;
    s->pedal_gas_max = 999;
    s->eps_kp = 350;
    cfg_settings_save();

    /* Reinitialize — should load from EEPROM */
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "should load from EEPROM");

    const settings_t *s2 = cfg_settings_get();
    ASSERT_EQ(42,  s2->pedal_gas_min, "saved gas_min");
    ASSERT_EQ(999, s2->pedal_gas_max, "saved gas_max");
    ASSERT_EQ(350, s2->eps_kp, "saved eps_kp");
}

void test_crc_corruption(void) {
    printf("--- test_crc_corruption ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    /* Save valid settings */
    cfg_settings_init();
    settings_t *s = cfg_settings_get_mutable();
    s->pedal_gas_min = 77;
    cfg_settings_save();

    /* Corrupt one byte in data area */
    mock_eeprom[10] ^= 0x55;

    /* Reload — should fall back to defaults */
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(), "corrupted → defaults");

    const settings_t *s2 = cfg_settings_get();
    ASSERT_EQ(10, s2->pedal_gas_min, "back to default gas_min");
}

void test_reset_defaults(void) {
    printf("--- test_reset_defaults ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    cfg_settings_init();
    settings_t *s = cfg_settings_get_mutable();
    s->pedal_gas_min = 123;

    cfg_settings_reset_defaults();

    const settings_t *s2 = cfg_settings_get();
    ASSERT_EQ(10, s2->pedal_gas_min, "reset to default");
}

void test_drive_profiles(void) {
    printf("--- test_drive_profiles ---\n");
    cfg_settings_reset_defaults();

    const drive_profile_t *eco = cfg_settings_get_profile(DRIVE_MODE_ECO);
    ASSERT_EQ(400, eco->max_pwm, "Eco max_pwm = 400");
    ASSERT_EQ(200, eco->accel_rate, "Eco accel = 200");
    ASSERT_EQ(0,   eco->direction, "Eco direction = forward");

    const drive_profile_t *sport = cfg_settings_get_profile(DRIVE_MODE_SPORT);
    ASSERT_EQ(1023, sport->max_pwm, "Sport max_pwm = 1023");
    ASSERT_EQ(9,    sport->pwm_resolution, "Sport = 9-bit");

    const drive_profile_t *rev = cfg_settings_get_profile(DRIVE_MODE_REVERSE);
    ASSERT_EQ(1, rev->direction, "Reverse direction = 1");
    ASSERT_EQ(300, rev->max_pwm, "Reverse max_pwm = 300");

    const drive_profile_t *fs = cfg_settings_get_profile(DRIVE_MODE_FAILSAFE);
    ASSERT_EQ(0, fs->max_pwm, "Failsafe max_pwm = 0");
    ASSERT(fs->decel_rate > 0, "Failsafe has decel_rate for soft stop");
}

void test_set_field(void) {
    printf("--- test_set_field ---\n");
    cfg_settings_reset_defaults();

    uint16_t new_val = 555;
    uint16_t offset = offsetof(settings_t, pedal_gas_max);
    uint8_t result = cfg_settings_set_field(offset, &new_val, sizeof(new_val));
    ASSERT_EQ(0, result, "set_field returns 0 on success");
    ASSERT_EQ(555, cfg_settings_get()->pedal_gas_max, "field updated");

    /* Out of bounds */
    result = cfg_settings_set_field(sizeof(settings_t) - 1, &new_val, sizeof(new_val));
    ASSERT_EQ(1, result, "set_field returns 1 on overflow");
}

void test_settings_size(void) {
    printf("--- test_settings_size ---\n");
    uint16_t sz = cfg_settings_get_size();
    /* Таблица размеров прошлых версий держит миграцию: v6 — это v5 плюс
       два байта политик связи. Разъедется — миграция прочтёт не то. */
    ASSERT_EQ(SETTINGS_SIZE_V5 + 2, SETTINGS_SIZE_V6, "v6 = v5 + два байта политик связи");
    ASSERT_EQ(SETTINGS_SIZE_V6 + 2, SETTINGS_SIZE_V7, "v7 = v6 + два байта профилей рычага");
    ASSERT_EQ(SETTINGS_SIZE_V7 + 12, SETTINGS_SIZE_V8, "v8 = v7 + шесть полей канала тока по два байта");
    ASSERT_EQ(SETTINGS_SIZE_V8 + 2, SETTINGS_SIZE_V9, "v9 = v8 + порог фильтра энкодера");
    ASSERT_EQ(SETTINGS_SIZE_V9 + 1, SETTINGS_SIZE_V10, "v10 = v9 + разрешение запуска");
    ASSERT_EQ(SETTINGS_SIZE_V10, SETTINGS_SIZE_V11, "v11 = v10: раскладка та же, сменилось умолчание скорости");
    ASSERT_EQ(SETTINGS_SIZE_V11 + 5, sz, "v12 = v11 + четыре входа рычага и маска полярности");
    printf("  INFO: settings_t size = %u bytes\n", sz);
    /* Must fit in EEPROM with header + CRC */
    ASSERT(sz + 4 + 2 <= 1024, "settings + header + crc fits in 1KB EEPROM");
    /* Reasonable size check */
    ASSERT(sz > 50, "settings has reasonable content");
    ASSERT(sz < 800, "settings leaves room for future expansion");
}


/* ==== Параметры UART (v3): ADR-0016, ADR-0019 ==== */

void test_uart_defaults(void) {
    printf("--- test_uart_defaults ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    const settings_t *s = cfg_settings_get();

    ASSERT_EQ(UART_BAUD_CODE_100000, s->uart_baud_code,
              "ADR-0056: умолчание скорости — 100000");
    ASSERT_EQ(TX_OVERFLOW_DROP_PACKET, s->uart_tx_policy,
              "ADR-0016: умолчание политики — отбрасывать пакет, а не ждать");
    ASSERT_EQ(10000, s->uart_baud_probation_ms,
              "ADR-0019: испытательный период 10 секунд");
}

void test_baud_table(void) {
    printf("--- test_baud_table ---\n");
    ASSERT_EQ(9600,   cfg_settings_baud_from_code(UART_BAUD_CODE_9600),   "код 0 -> 9600");
    ASSERT_EQ(115200, cfg_settings_baud_from_code(UART_BAUD_CODE_115200), "код 4 -> 115200");
    ASSERT_EQ(250000, cfg_settings_baud_from_code(UART_BAUD_CODE_250000), "код 5 -> 250000");
    ASSERT_EQ(500000, cfg_settings_baud_from_code(UART_BAUD_CODE_500000), "код 6 -> 500000");
    ASSERT_EQ(100000, cfg_settings_baud_from_code(UART_BAUD_CODE_100000), "код 7 -> 100000");
    ASSERT_EQ(7, UART_BAUD_CODE_100000, "новый код дописан в конец: прежние коды не сдвинулись");
    ASSERT_EQ(0, cfg_settings_baud_from_code(UART_BAUD_CODE_COUNT),
              "код вне таблицы даёт 0, а не подстановку умолчания молча");
    ASSERT_EQ(0, cfg_settings_baud_from_code(255), "заведомо чужой код тоже 0");
}

/* Собираем в мок-EEPROM блок настроек версии 2 и проверяем, что миграция
   сохраняет калибровку педалей. Прежний код на несовпадении версии просто
   сбрасывал всё к умолчаниям — а калибровку добывают замерами на железе. */
void test_migration_from_v2(void) {
    printf("--- test_migration_from_v2 ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    const uint16_t V2_SIZE = 182;
    const uint16_t DATA_OFF = 4;

    /* Данные версии 2: узнаваемый образец плюс калибровка в известных местах */
    uint8_t v2[182];
    for (uint16_t i = 0; i < V2_SIZE; i++) v2[i] = (uint8_t)(i & 0xFF);
    /* pedal_gas_min = 123, pedal_gas_max = 987 — первые два поля структуры */
    v2[0] = 123 & 0xFF; v2[1] = (123 >> 8) & 0xFF;
    v2[2] = 987 & 0xFF; v2[3] = (987 >> 8) & 0xFF;

    /* Заголовок: magic, version = 2 */
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 2;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v2, V2_SIZE);

    /* CRC по правилам версии 2: magic + version(2) + reserved + 182 байта */
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 2);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < V2_SIZE; i++) crc = util_crc16_update(crc, v2[i]);
    mock_eeprom[DATA_OFF + V2_SIZE]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + V2_SIZE + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();

    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(),
              "миграция: настройки взяты из EEPROM, а не сброшены");
    ASSERT_EQ(123, s->pedal_gas_min, "миграция: калибровка педали газа сохранена");
    ASSERT_EQ(987, s->pedal_gas_max, "миграция: верхняя точка сохранена");
    ASSERT_EQ(UART_BAUD_CODE_100000, s->uart_baud_code,
              "миграция: новое поле получило умолчание");
    ASSERT_EQ(TX_OVERFLOW_DROP_PACKET, s->uart_tx_policy,
              "миграция: политика получила умолчание");
}

void test_migration_rejects_corrupt_v2(void) {
    printf("--- test_migration_rejects_corrupt_v2 ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 2;
    mock_eeprom[3] = 0;
    /* Данные есть, CRC мусорный */
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(),
              "повреждённый блок версии 2 не мигрируется, берутся умолчания");
}

void test_migration_unknown_version(void) {
    printf("--- test_migration_unknown_version ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 99;                    /* версия из будущего */
    mock_eeprom[3] = 0;
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(),
              "незнакомая версия — умолчания, а не попытка угадать раскладку");
}


/* ==== Каналы АЦП (v4): ADR-0009 ==== */

void test_adc_defaults(void) {
    printf("--- test_adc_defaults ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    /* Карта по листу Analog_input и блок-схеме (ADR-0031): педали на A6/A7,
       токи моторов на A1/A2 (A0 — ток руля), положение руля на A3.
       Прежнее умолчание сажало газ на датчик тока (AUDIT S-13). */
    ASSERT_EQ(6, s->adc_ch_pedal_gas,     "газ — канал 6 (ACCELERATOR)");
    ASSERT_EQ(7, s->adc_ch_pedal_brake,   "тормоз — канал 7 (BRAKE)");
    ASSERT_EQ(1, s->adc_ch_current_right, "ток правого — канал 1");
    ASSERT_EQ(2, s->adc_ch_current_left,  "ток левого — канал 2");
    ASSERT_EQ(3, s->adc_ch_steering_pos,  "руль — канал 3");
    ASSERT_EQ(ADC_MAP_OK, cfg_settings_validate_adc(s), "умолчания проходят проверку");
}

void test_adc_validation(void) {
    printf("--- test_adc_validation ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    settings_t *s = cfg_settings_get_mutable();

    s->adc_ch_pedal_gas = 8;
    ASSERT_EQ(ADC_MAP_OUT_OF_RANGE, cfg_settings_validate_adc(s),
              "канал 8 вне диапазона: у ATmega328P их восемь, 0..7");
    s->adc_ch_pedal_gas = 255;
    ASSERT_EQ(ADC_MAP_OUT_OF_RANGE, cfg_settings_validate_adc(s), "255 тоже вне диапазона");

    s->adc_ch_pedal_gas = 0;
    ASSERT_EQ(ADC_MAP_OK, cfg_settings_validate_adc(s), "возврат в диапазон — снова годно");

    s->adc_ch_pedal_brake = 0;
    ASSERT_EQ(ADC_MAP_DUPLICATE, cfg_settings_validate_adc(s),
              "ADR-0009: газ и тормоз на одном канале — педаль читала бы чужой датчик");
    s->adc_ch_current_left = 3;
    s->adc_ch_pedal_brake = 1;
    ASSERT_EQ(ADC_MAP_DUPLICATE, cfg_settings_validate_adc(s),
              "совпадение любых двух каналов, не только соседних полей");
}

void test_adc_i2c_channels_reserved(void) {
    printf("--- test_adc_i2c_channels_reserved ---\n");
    /* A4 и A5 на плате — шина I2C с подтяжкой к +5V. Сигнал, назначенный
       на них, читает 1023: газ там — полный газ (AUDIT S-13). */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    settings_t *s = cfg_settings_get_mutable();
    s->adc_ch_pedal_gas = 4;
    ASSERT_EQ(ADC_MAP_RESERVED, cfg_settings_validate_adc(s), "канал 4 занят I2C (SDA)");
    s->adc_ch_pedal_gas = 5;
    ASSERT_EQ(ADC_MAP_RESERVED, cfg_settings_validate_adc(s), "канал 5 занят I2C (SCL)");
    s->adc_ch_pedal_gas = 6;
    ASSERT_EQ(ADC_MAP_OK, cfg_settings_validate_adc(s), "обратно на A6 — годно");
}

void test_adc_map_guarded_at_write(void) {
    printf("--- test_adc_map_guarded_at_write ---\n");
    /* Карту задают из веба при сборке (ADR-0009). Если пускать в ОЗУ
       негодную карту, после SAVE и перезагрузки все настройки молча
       откатятся к умолчаниям. Поэтому негодная карта не принимается
       уже при записи поля. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    uint8_t v;
    v = 7;   /* занят тормозом */
    ASSERT_EQ(PARAM_RELATION,
              cfg_settings_set_field(offsetof(settings_t, adc_ch_pedal_gas), &v, 1),
              "газ на канал тормоза — отказ: связь полей карты");
    v = 4;
    ASSERT_EQ(PARAM_RELATION,
              cfg_settings_set_field(offsetof(settings_t, adc_ch_pedal_gas), &v, 1),
              "газ на I2C — отказ");
    ASSERT_EQ(6, cfg_settings_get()->adc_ch_pedal_gas, "после отказов карта не изменилась");
    v = 0;   /* свободный канал */
    ASSERT_EQ(PARAM_OK,
              cfg_settings_set_field(offsetof(settings_t, adc_ch_pedal_gas), &v, 1),
              "газ на свободный канал 0 — принят");
    ASSERT_EQ(0, cfg_settings_get()->adc_ch_pedal_gas, "и записан");
}

void test_adc_bad_map_in_eeprom_rejected(void) {
    printf("--- test_adc_bad_map_in_eeprom_rejected ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    settings_t *m = cfg_settings_get_mutable();
    m->pedal_gas_min = 111;
    m->adc_ch_pedal_brake = m->adc_ch_pedal_gas;   /* негодная карта */
    cfg_settings_save();                            /* CRC сойдётся! */

    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(),
              "целый по CRC, но бессмысленный блок не принимается");
    ASSERT_EQ(10, cfg_settings_get()->pedal_gas_min, "взяты умолчания");
}

/* S-11, ADR-0035: целый по CRC блок, нарушающий реестр, приводится
   к нынешним правилам. Поле вне границ получает умолчание, остальное
   берётся из блока: калибровку, добытую замерами, ради одного темпа не
   теряем. Нарушенная связь — блок целиком заменяется умолчаниями. Иначе
   значение, принятое прежней прошивкой с более широкими границами, жило
   бы дальше: decel_rate = 1 — ШИМ от 400 до нуля 400 с. */
void test_block_violating_registry_adopted(void) {
    printf("--- test_block_violating_registry_adopted ---\n");
    settings_t *m;

    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->pedal_gas_min = 111;                                /* калибровка */
    m->profiles[DRIVE_MODE_ECO].decel_rate = 1;            /* вне границ */
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "блок принят");
    ASSERT_EQ(400, cfg_settings_get_profile(DRIVE_MODE_ECO)->decel_rate,
              "decel_rate = 1 заменён умолчанием 400");
    ASSERT_EQ(111, cfg_settings_get()->pedal_gas_min, "калибровка сохранена");

    /* Блок прежней прошивки: в её умолчаниях темпы профилей без движения
       были нулями, Failsafe — 200. Миграции существуют, чтобы калибровка
       переживала обновление (ADR-0017), — и это обновление тоже. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->pedal_gas_min = 111;
    for (int i = DRIVE_MODE_LOCKED; i <= DRIVE_MODE_HANDBRAKE; i++) {
        m->profiles[i].accel_rate = 0;     m->profiles[i].decel_rate = 0;
        m->profiles[i].brake_rate_min = 0; m->profiles[i].brake_rate_max = 0;
    }
    m->profiles[DRIVE_MODE_FAILSAFE].accel_rate = 0;
    m->profiles[DRIVE_MODE_FAILSAFE].decel_rate = 200;
    m->profiles[DRIVE_MODE_FAILSAFE].brake_rate_min = 200;
    m->profiles[DRIVE_MODE_FAILSAFE].brake_rate_max = 200;
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "блок прежних умолчаний принят");
    ASSERT_EQ(111, cfg_settings_get()->pedal_gas_min, "калибровка пережила обновление");
    ASSERT_EQ(400, cfg_settings_get_profile(DRIVE_MODE_NEUTRAL)->decel_rate,
              "Neutral: нулевой темп заменён настоящим");
    ASSERT_EQ(1500, cfg_settings_get_profile(DRIVE_MODE_FAILSAFE)->brake_rate_max,
              "Failsafe: тормоз 200 заменён 1500");
    ASSERT_EQ(300, cfg_settings_get_profile(DRIVE_MODE_FAILSAFE)->brake_rate_min,
              "Failsafe: и нижний темп тормоза тоже");

#if !BOARD_BRAKE_COMBINATOR_ANY
    /* Блок отладочной сборки в рабочей прошивке: тормоз возвращается к MAX,
       калибровка остаётся (REVIEW строка 7) */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->pedal_gas_min = 111;
    m->brake_combinator = PEDAL_COMBINE_PHYSICAL_ONLY;
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "блок отладочной сборки принят");
    ASSERT_EQ(PEDAL_COMBINE_MAX, cfg_settings_get()->brake_combinator,
              "комбинатор тормоза вернулся к MAX");
    ASSERT_EQ(111, cfg_settings_get()->pedal_gas_min, "калибровка осталась");
#endif

    /* Связь нарушена: какая сторона верна, не угадать — умолчания целиком */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->pedal_gas_min = 111;
    m->profiles[DRIVE_MODE_SPORT].brake_rate_min = 2600;   /* выше max 2500 */
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(),
              "brake_rate_min выше brake_rate_max — блок не принят");
    ASSERT_EQ(10, cfg_settings_get()->pedal_gas_min, "умолчания целиком");
    ASSERT_EQ(500, cfg_settings_get_profile(DRIVE_MODE_SPORT)->brake_rate_min,
              "и в профиле тоже");

    /* Поле вне границ заменено, но умолчание конфликтует с соседом из
       блока: brake_rate_max = 5 → 2500, а brake_rate_min в блоке 3000. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->profiles[DRIVE_MODE_SPORT].brake_rate_min = 3000;
    m->profiles[DRIVE_MODE_SPORT].brake_rate_max = 5;
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_is_loaded_from_eeprom(),
              "замена поля нарушила связь — умолчания целиком");
}

/* Телеметрия v4: откуда взяты настройки и какие поля заменены. У того,
   у кого пропала калибровка, должно быть объяснение: чистая память,
   повреждённый блок, незнакомая версия, нарушенная связь полей или
   команда сброса — это разные ответы, а не один «умолчания». */
static uint16_t profile_field_offset(int mode, size_t field) {
    return (uint16_t)(offsetof(settings_t, profiles)
                      + (size_t)mode * sizeof(drive_profile_t) + field);
}

void test_settings_source_reported(void) {
    printf("--- test_settings_source_reported ---\n");
    settings_t *m;

    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_BLANK, cfg_settings_source(), "чистая память: образца нет");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "заменённых полей нет");
    ASSERT_EQ(CFG_SETTINGS_NO_FIELD, cfg_settings_repaired_first(), "и первого тоже");

    cfg_settings_get_mutable()->pedal_gas_min = 42;
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_LOADED, cfg_settings_source(), "записанный блок принят как есть");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "без замен");

    mock_eeprom[10] ^= 0x55;
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_BAD_CRC, cfg_settings_source(), "испорченный байт: CRC");

    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 99;                    /* версия из будущего */
    mock_eeprom[3] = 0;
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_BAD_VERSION, cfg_settings_source(), "незнакомая версия");

    mock_eeprom[2] = 2;                     /* версия 2, CRC мусорная */
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_BAD_CRC, cfg_settings_source(),
              "старый блок с битой CRC: повреждение, а не версия");

    /* Два поля вне границ: оба заменены, первое — с меньшим смещением */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->profiles[DRIVE_MODE_SPORT].decel_rate = 1;
    m->profiles[DRIVE_MODE_ECO].decel_rate = 1;
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_LOADED, cfg_settings_source(), "блок принят");
    ASSERT_EQ(2, cfg_settings_repaired_count(), "заменено два поля");
    ASSERT_EQ(profile_field_offset(DRIVE_MODE_ECO, offsetof(drive_profile_t, decel_rate)),
              cfg_settings_repaired_first(), "первое из них — decel_rate Eco");

    /* Связь нарушена: блок заменён целиком, отдельных замен нет */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    m = cfg_settings_get_mutable();
    m->profiles[DRIVE_MODE_SPORT].brake_rate_min = 2600;   /* выше max 2500 */
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_BAD_RELATION, cfg_settings_source(), "нарушена связь полей");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "блок отброшен целиком");
    ASSERT_EQ(CFG_SETTINGS_NO_FIELD, cfg_settings_repaired_first(), "первого замененного нет");

    /* Блок с заменой поля, затем сброс командой: замены забыты */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    cfg_settings_get_mutable()->profiles[DRIVE_MODE_ECO].decel_rate = 1;
    cfg_settings_save();
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_repaired_count(), "одно поле заменено");
    cfg_settings_reset_defaults();
    ASSERT_EQ(SETTINGS_SRC_RESET, cfg_settings_source(), "сброс к заводским командой");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "после сброса замен нет");
    ASSERT_EQ(CFG_SETTINGS_NO_FIELD, cfg_settings_repaired_first(), "и первого тоже");
}

/* Блок версии 5 (до политик связи): префикс нынешнего. Калибровка
   сохраняется, политики получают умолчания (ADR-0006). */
void test_migration_from_v5(void) {
    printf("--- test_migration_from_v5 ---\n");
    /* Годный блок v5 берём из умолчаний: шаблон «i & 0xFF» реестр
       теперь правит по полям, а здесь проверяется сама миграция. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    uint8_t v5[SETTINGS_SIZE_V5];
    memcpy(v5, cfg_settings_get(), SETTINGS_SIZE_V5);
    v5[0] = 88; v5[1] = 0;            /* pedal_gas_min = 88 */

    const uint16_t DATA_OFF = 4;
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 5;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v5, SETTINGS_SIZE_V5);
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 5);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < SETTINGS_SIZE_V5; i++) crc = util_crc16_update(crc, v5[i]);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V5]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V5 + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "версия 5 мигрирована");
    ASSERT_EQ(SETTINGS_SRC_MIGRATED, cfg_settings_source(), "источник: перенос старой версии");
    ASSERT_EQ(88, s->pedal_gas_min, "калибровка сохранена");
    ASSERT_EQ(LINK_POLICY_LIMIT_ECO, s->link_lost_policy, "пульт замолчал — по умолчанию только Eco");
    ASSERT_EQ(LINK_POLICY_RELEASE_VIRTUAL, s->remote_lost_policy,
              "телефон отключился — по умолчанию снять виртуальные педали");
}

/* Канал тока и опора АЦП (v8, ADR-0045): умолчания — константы cfg_board.h */
void test_current_channel_defaults(void) {
    printf("--- test_current_channel_defaults ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(5000, s->adc_ref_mv, "опора АЦП — 5,00 В");
    ASSERT_EQ(1000, s->current_mv_per_a_x10, "ACS712-20A: 100 мВ/А");
    ASSERT_EQ(2500, s->current_zero_mv, "ноль датчика — 2,5 В");
    ASSERT_EQ(300, s->current_zero_window_mv, "окно нуля ±0,3 В");
    ASSERT_EQ(500, s->current_min_mv, "край датчика снизу — 0,5 В (−20 А)");
    ASSERT_EQ(3000, s->current_max_mv, "край LM224 сверху — 3,0 В");
    ASSERT_EQ(200, s->encoder_min_period_us, "фильтр энкодера — 200 мкс (v9)");
}

/* Блок версии 7 (до канала тока): префикс нынешнего. Настройки владельца
   сохраняются, канал тока получает умолчания. */
void test_migration_from_v7(void) {
    printf("--- test_migration_from_v7 ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    uint8_t v7[SETTINGS_SIZE_V7];
    memcpy(v7, cfg_settings_get(), SETTINGS_SIZE_V7);
    v7[0] = 77; v7[1] = 0;                                     /* pedal_gas_min = 77 */
    v7[offsetof(settings_t, lever_f1_profile)] = DRIVE_MODE_SPORT;

    const uint16_t DATA_OFF = 4;
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 7;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v7, SETTINGS_SIZE_V7);
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 7);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < SETTINGS_SIZE_V7; i++) crc = util_crc16_update(crc, v7[i]);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V7]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V7 + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(SETTINGS_SRC_MIGRATED, cfg_settings_source(), "версия 7 перенесена");
    ASSERT_EQ(77, s->pedal_gas_min, "калибровка педали сохранена");
    ASSERT_EQ(DRIVE_MODE_SPORT, s->lever_f1_profile, "профиль позиции «1» сохранён");
    ASSERT_EQ(5000, s->adc_ref_mv, "опора АЦП — умолчание");
    ASSERT_EQ(3000, s->current_max_mv, "край канала тока — умолчание");
    ASSERT_EQ(200, s->encoder_min_period_us, "фильтр энкодера — умолчание");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "замен умолчаниями нет");
}

/* Блок версии 9 (до разрешения запуска, ADR-0048): настройки владельца
   сохраняются, а блокировка при включении — выключена. Иначе обновление
   прошивки оставило бы машину без ESP32 стоять. */
void test_migration_from_v9(void) {
    printf("--- test_migration_from_v9 ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    uint8_t v9[SETTINGS_SIZE_V9];
    memcpy(v9, cfg_settings_get(), SETTINGS_SIZE_V9);
    v9[0] = 66; v9[1] = 0;                                     /* pedal_gas_min = 66 */
    v9[offsetof(settings_t, encoder_min_period_us)] = 0x2C;    /* 300 мкс */
    v9[offsetof(settings_t, encoder_min_period_us) + 1] = 0x01;

    const uint16_t DATA_OFF = 4;
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 9;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v9, SETTINGS_SIZE_V9);
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 9);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < SETTINGS_SIZE_V9; i++) crc = util_crc16_update(crc, v9[i]);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V9]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V9 + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(SETTINGS_SRC_MIGRATED, cfg_settings_source(), "версия 9 перенесена");
    ASSERT_EQ(66, s->pedal_gas_min, "калибровка педали сохранена");
    ASSERT_EQ(300, s->encoder_min_period_us, "фильтр энкодера сохранён");
    ASSERT_EQ(0, s->start_lock, "блокировка при включении — выключена");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "замен умолчаниями нет");
}

/* Блок версии 10 с одним полем скорости. До v11 умолчанием было 250000
   (ADR-0015); линия RS232 к ESP32 по паспорту трансиверов держит не больше
   120 кбит/с, и умолчание стало 100000 (ADR-0056). Плата, прошитая раньше,
   хранит 250000 — после обновления она обязана заговорить на 100000, иначе
   новая ESP32 и новый мост её не услышат. Скорость, выбранная иначе,
   остаётся как есть. */
static void put_v10_block(uint8_t baud_code, uint16_t gas_min)
{
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    uint8_t v10[SETTINGS_SIZE_V10];
    memcpy(v10, cfg_settings_get(), SETTINGS_SIZE_V10);
    v10[offsetof(settings_t, pedal_gas_min)]     = (uint8_t)(gas_min & 0xFF);
    v10[offsetof(settings_t, pedal_gas_min) + 1] = (uint8_t)(gas_min >> 8);
    v10[offsetof(settings_t, uart_baud_code)]    = baud_code;
    v10[offsetof(settings_t, start_lock)]        = 1;

    const uint16_t DATA_OFF = 4;
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 10;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v10, SETTINGS_SIZE_V10);
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 10);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < SETTINGS_SIZE_V10; i++) crc = util_crc16_update(crc, v10[i]);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V10]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V10 + 1] = (uint8_t)(crc >> 8);
}

void test_migration_from_v10_baud(void) {
    printf("--- test_migration_from_v10_baud ---\n");
    put_v10_block(UART_BAUD_CODE_250000, 77);
    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(SETTINGS_SRC_MIGRATED, cfg_settings_source(), "версия 10 перенесена");
    ASSERT_EQ(UART_BAUD_CODE_100000, s->uart_baud_code,
              "прежнее умолчание 250000 стало новым умолчанием 100000");
    ASSERT_EQ(100000, cfg_settings_baud_from_code(s->uart_baud_code),
              "и порт откроется на 100000");
    ASSERT_EQ(77, s->pedal_gas_min, "калибровка педали сохранена");
    ASSERT_EQ(1, s->start_lock, "разрешение запуска сохранено");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "это перенос, а не замена испорченного");

    put_v10_block(UART_BAUD_CODE_115200, 77);
    cfg_settings_init();
    s = cfg_settings_get();
    ASSERT_EQ(UART_BAUD_CODE_115200, s->uart_baud_code,
              "скорость, выбранная иначе, не трогается");

    /* Блок уже версии 11 со скоростью 250000 — это выбор пользователя
       после обновления, а не прежнее умолчание. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    cfg_settings_get_mutable()->uart_baud_code = UART_BAUD_CODE_250000;
    cfg_settings_save();
    cfg_settings_init();
    s = cfg_settings_get();
    ASSERT_EQ(SETTINGS_SRC_LOADED, cfg_settings_source(), "своя версия читается без переноса");
    ASSERT_EQ(UART_BAUD_CODE_250000, s->uart_baud_code, "выбор пользователя в v11 остаётся");
}

/* v12 (ADR-0057): входы рычага и полярность — из настроек. Блок v11
   переносится со всеми прежними настройками, а входы рычага остаются не
   назначены: прежняя раскладка на плате владельца стояла бы на висящих
   входах (AUDIT H-12). До назначения машина стоит в P (test_svc_mode). */
void test_migration_from_v11_din(void) {
    printf("--- test_migration_from_v11_din ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    const settings_t *d0 = cfg_settings_get();
    ASSERT_EQ(DIN_NONE, d0->din_lever_p, "умолчание: P не назначена");
    ASSERT_EQ(DIN_NONE, d0->din_lever_r, "R не назначена");
    ASSERT_EQ(DIN_NONE, d0->din_lever_f1, "«1» не назначена");
    ASSERT_EQ(DIN_NONE, d0->din_lever_f2, "«2» не назначена");
    ASSERT_EQ(0, d0->din_active_high, "все включены нулём");

    uint8_t v11[SETTINGS_SIZE_V11];
    memcpy(v11, cfg_settings_get(), SETTINGS_SIZE_V11);
    v11[offsetof(settings_t, pedal_gas_min)] = 88;
    v11[offsetof(settings_t, pedal_gas_min) + 1] = 0;
    v11[offsetof(settings_t, uart_baud_code)] = UART_BAUD_CODE_250000;   /* выбор пользователя в v11 */

    const uint16_t DATA_OFF = 4;
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 11;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v11, SETTINGS_SIZE_V11);
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 11);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < SETTINGS_SIZE_V11; i++) crc = util_crc16_update(crc, v11[i]);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V11]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + SETTINGS_SIZE_V11 + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();
    ASSERT_EQ(SETTINGS_SRC_MIGRATED, cfg_settings_source(), "версия 11 перенесена");
    ASSERT_EQ(88, s->pedal_gas_min, "калибровка сохранена");
    ASSERT_EQ(UART_BAUD_CODE_250000, s->uart_baud_code, "скорость, выбранная в v11, не тронута");
    ASSERT_EQ(DIN_NONE, s->din_lever_p, "входы рычага после переноса не назначены");
    ASSERT_EQ(DIN_NONE, s->din_lever_r, "R");
    ASSERT_EQ(0, s->din_active_high, "полярность — включены нулём");
    ASSERT_EQ(0, cfg_settings_repaired_count(), "замен умолчаниями нет");
}

/* Блок версии 3: v2 плюс четыре байта параметров UART. Проверяем, что
   обобщённая миграция тянет и его, а не только версию 2. */
void test_migration_from_v3(void) {
    printf("--- test_migration_from_v3 ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    const uint16_t V3_SIZE = 186;
    const uint16_t DATA_OFF = 4;

    uint8_t v3[186];
    for (uint16_t i = 0; i < V3_SIZE; i++) v3[i] = (uint8_t)(i & 0xFF);
    v3[0] = 55;  v3[1] = 0;          /* pedal_gas_min = 55 */
    v3[2] = 200; v3[3] = 3;          /* pedal_gas_max = 968 */
    v3[182] = UART_BAUD_CODE_115200; /* скорость, выставленная пользователем */
    v3[183] = TX_OVERFLOW_BLOCK;     /* политика, выставленная пользователем */
    v3[184] = 0x88; v3[185] = 0x13;  /* probation = 5000 */

    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 3;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v3, V3_SIZE);

    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 3);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < V3_SIZE; i++) crc = util_crc16_update(crc, v3[i]);
    mock_eeprom[DATA_OFF + V3_SIZE]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + V3_SIZE + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();

    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "версия 3 мигрирована");
    ASSERT_EQ(55,  s->pedal_gas_min, "калибровка сохранена");
    ASSERT_EQ(968, s->pedal_gas_max, "верхняя точка сохранена");
    ASSERT_EQ(UART_BAUD_CODE_115200, s->uart_baud_code,
              "выбранная пользователем скорость сохранена");
    ASSERT_EQ(TX_OVERFLOW_BLOCK, s->uart_tx_policy, "выбранная политика сохранена");
    ASSERT_EQ(5000, s->uart_baud_probation_ms, "испытательный период сохранён");
    ASSERT_EQ(6, s->adc_ch_pedal_gas, "новое поле версии 4 получило умолчание");
    ASSERT_EQ(2, s->adc_ch_current_left, "и последнее новое поле тоже");
}

/* Блок версии 4: v3 плюс пять байт каналов АЦП. Проверяем, что миграция
   тянет и его, и что новые поля версии 5 получают умолчания. Это третья
   версия подряд, которую вытягивает один и тот же обобщённый код — ради
   этого поля и дописываются строго в конец. */
void test_migration_from_v4(void) {
    printf("--- test_migration_from_v4 ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));

    const uint16_t V4_SIZE = SETTINGS_SIZE_V4;
    const uint16_t DATA_OFF = 4;

    uint8_t v4[SETTINGS_SIZE_V4];
    for (uint16_t i = 0; i < V4_SIZE; i++) v4[i] = (uint8_t)(i & 0xFF);
    v4[0] = 77;  v4[1] = 0;          /* pedal_gas_min = 77 */
    v4[186] = 7;                     /* adc_ch_pedal_gas, выставлен пользователем */
    v4[187] = 0;                     /* adc_ch_pedal_brake */
    v4[188] = 2; v4[189] = 6; v4[190] = 3;

    mock_eeprom[0] = SETTINGS_MAGIC & 0xFF;
    mock_eeprom[1] = (SETTINGS_MAGIC >> 8) & 0xFF;
    mock_eeprom[2] = 4;
    mock_eeprom[3] = 0;
    memcpy(mock_eeprom + DATA_OFF, v4, V4_SIZE);

    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, 4);
    crc = util_crc16_update(crc, 0);
    for (uint16_t i = 0; i < V4_SIZE; i++) crc = util_crc16_update(crc, v4[i]);
    mock_eeprom[DATA_OFF + V4_SIZE]     = (uint8_t)(crc & 0xFF);
    mock_eeprom[DATA_OFF + V4_SIZE + 1] = (uint8_t)(crc >> 8);

    cfg_settings_init();
    const settings_t *s = cfg_settings_get();

    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "версия 4 мигрирована");
    ASSERT_EQ(77, s->pedal_gas_min, "калибровка сохранена");
    ASSERT_EQ(7, s->adc_ch_pedal_gas, "выставленный пользователем канал сохранён");
    ASSERT_EQ(3, s->adc_ch_steering_pos, "и последний канал версии 4 тоже");
    ASSERT_EQ(ENCODER_PULSES_PER_REV, s->encoder_pulses_per_rev,
              "новое поле версии 5 получило умолчание");
    ASSERT_EQ(WHEEL_DIAMETER_MM, s->wheel_diameter_mm,
              "и второе новое поле тоже");
}

void test_background_save_step_rules(void) {
    printf("--- test_background_save_step_rules ---\n");
    /* ADR-0034: шаг фоновой записи не ждёт память и пишет не больше
       байта за вызов; занятая память — шаг ничего не делает. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    cfg_settings_save_start();
    ASSERT_EQ(1, cfg_settings_save_busy(), "запись началась");
    mock_ready = 0;
    mock_byte_writes = 0;
    for (int i = 0; i < 10; i++) cfg_settings_save_step();
    ASSERT_EQ(0, mock_byte_writes, "память занята — ни одной записи");
    mock_ready = 1;
    int steps = 0, worst = 0;
    while (cfg_settings_save_busy() && steps < 1000) {
        mock_byte_writes = 0;
        cfg_settings_save_step();
        if (mock_byte_writes > worst) worst = mock_byte_writes;
        steps++;
    }
    ASSERT_EQ(1, worst, "не больше байта за шаг");
    ASSERT(steps < 1000, "запись кончилась");
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "образ читается, CRC сошёлся");

    /* Повторное сохранение того же: совпадающие байты пропускаются */
    mock_byte_writes = 0;
    steps = 0;
    cfg_settings_save_start();
    while (cfg_settings_save_busy() && steps < 1000) { cfg_settings_save_step(); steps++; }
    ASSERT_EQ(0, mock_byte_writes, "ничего не поменялось — ни одной записи");
    ASSERT(steps < 20, "и всего несколько шагов");
}

/** Старший байт CRC, который запись дала бы нынешним настройкам */
static uint8_t crc_hi_of_ram(void) {
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, SETTINGS_VERSION);
    crc = util_crc16_update(crc, 0);
    const uint8_t *b = (const uint8_t *)cfg_settings_get();
    for (size_t i = 0; i < sizeof(settings_t); i++) crc = util_crc16_update(crc, b[i]);
    return (uint8_t)(crc >> 8);
}

/* Изношенная ячейка не держит запись. Раньше сверка образа не сходилась
   никогда, запись повторялась до перезагрузки по ~14 раз в секунду, а SAVE
   оставался без ответа (AUDIT S-9, ревью PR #39). Теперь каждый записанный
   байт проверяется чтением; после трёх неудач запись прекращается
   с признаком отказа, и протокол отвечает NACK. */
void test_save_gives_up_on_worn_cell(void) {
    printf("--- test_save_gives_up_on_worn_cell ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    cfg_settings_get_mutable()->pedal_gas_min = 42;
    mock_stuck_addr = 4;                /* первый байт pedal_gas_min */
    mock_byte_writes = 0;
    cfg_settings_save_start();
    int steps = 0;
    while (cfg_settings_save_busy() && steps < 5000) { cfg_settings_save_step(); steps++; }
    ASSERT(steps < 5000, "запись кончилась, а не крутится до перезагрузки");
    ASSERT_EQ(1, cfg_settings_save_failed(), "и кончилась отказом");
    ASSERT(mock_byte_writes < 300, "ячейку не долбили: попыток немного");
    mock_stuck_addr = -1;

    /* Ячейка в порядке — отказа нет, и прежний отказ забыт */
    cfg_settings_save_start();
    steps = 0;
    while (cfg_settings_save_busy() && steps < 5000) { cfg_settings_save_step(); steps++; }
    ASSERT_EQ(0, cfg_settings_save_failed(), "исправная память — запись удалась");
    cfg_settings_init();
    ASSERT_EQ(42, cfg_settings_get()->pedal_gas_min, "и записанное читается");

    /* Последний байт CRC тоже проверяется: его отказ — тоже отказ.
       Новое значение подбирается так, чтобы старший байт CRC сменился:
       иначе писать в залипшую ячейку было бы нечего. */
    const int crc_hi_addr = 4 + (int)sizeof(settings_t) + 1;
    uint16_t v = 43;
    do { cfg_settings_get_mutable()->pedal_gas_min = v++; }
    while (crc_hi_of_ram() == mock_eeprom[crc_hi_addr]);
    mock_stuck_addr = crc_hi_addr;
    cfg_settings_save_start();
    steps = 0;
    while (cfg_settings_save_busy() && steps < 5000) { cfg_settings_save_step(); steps++; }
    ASSERT_EQ(1, cfg_settings_save_failed(), "CRC не записалась — отказ, а не ACK");
    mock_stuck_addr = -1;
}

/* Что остаётся в EEPROM после отказа записи. Проход пишет отличающиеся
   байты по порядку и на изношенной ячейке останавливается, CRC не
   пишется. Значит, после перезапуска — прежний блок, если до изношенной
   ячейки ничего не поменялось, иначе CRC не сходится и берутся умолчания.
   Именно это и говорит NACK 0x09 (ревью телеметрии v4: раньше документы
   обещали умолчания всегда). */
void test_failed_save_leaves_old_block_or_defaults(void) {
    printf("--- test_failed_save_leaves_old_block_or_defaults ---\n");
    int steps;

    /* Отличается только байт на изношенной ячейке: прежний блок цел */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    cfg_settings_get_mutable()->pedal_gas_min = 42;
    cfg_settings_save();
    cfg_settings_get_mutable()->pedal_gas_min = 43;
    mock_stuck_addr = 4;                          /* pedal_gas_min, младший байт */
    cfg_settings_save_start();
    for (steps = 0; steps < 5000 && cfg_settings_save_busy(); steps++) cfg_settings_save_step();
    mock_stuck_addr = -1;
    ASSERT_EQ(1, cfg_settings_save_failed(), "запись не удалась");
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_LOADED, cfg_settings_source(), "после перезапуска — прежний блок");
    ASSERT_EQ(42, cfg_settings_get()->pedal_gas_min, "с прежним значением");

    /* До изношенной ячейки байт успел записаться: CRC не сходится */
    cfg_settings_get_mutable()->pedal_gas_min = 50;      /* адрес 4 — запишется */
    cfg_settings_get_mutable()->pedal_gas_max = 990;     /* адрес 6 — залип */
    mock_stuck_addr = 6;
    cfg_settings_save_start();
    for (steps = 0; steps < 5000 && cfg_settings_save_busy(); steps++) cfg_settings_save_step();
    mock_stuck_addr = -1;
    ASSERT_EQ(1, cfg_settings_save_failed(), "запись не удалась");
    cfg_settings_init();
    ASSERT_EQ(SETTINGS_SRC_BAD_CRC, cfg_settings_source(), "после перезапуска — умолчания: CRC не сошлась");
    ASSERT_EQ(10, cfg_settings_get()->pedal_gas_min, "калибровка — умолчание");
}

void test_background_save_survives_change_mid_write(void) {
    printf("--- test_background_save_survives_change_mid_write ---\n");
    /* Настройку поменяли, пока шла запись: образ был бы сшит из двух
       состояний. CRC такому образу давать нельзя — проход повторяется,
       и в EEPROM оказывается последнее состояние целиком. */
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    cfg_settings_save_start();
    for (int i = 0; i < 50; i++) cfg_settings_save_step();     /* полпути */
    /* Меняется поле, которое уже записано (байты образа 4–5): только так
       образ сшивается из двух состояний. Поле впереди записи (ревью
       PR #39: так было раньше) дописалось бы и без повтора прохода. */
    uint8_t gm[2] = { 111, 0 };
    ASSERT_EQ(0, cfg_settings_set_field((uint16_t)offsetof(settings_t, pedal_gas_min), gm, 2),
              "уже записанный параметр меняется посреди записи");
    int steps = 0;
    while (cfg_settings_save_busy() && steps < 2000) { cfg_settings_save_step(); steps++; }
    ASSERT(steps < 2000, "запись всё равно кончилась");
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "образ целый: CRC сошёлся");
    ASSERT_EQ(111, cfg_settings_get()->pedal_gas_min, "и в нём новое значение");
}

/* Профили без движения держатся двумя слоями: потолок 0 и нулевой разгон.
   Потолок пишется по UART в любой момент; нулевой разгон не даёт рампе
   подняться и тогда. Спад и тормоз у них настоящие (ADR-0035 §4):
   машину, переведённую сюда на ходу, рампа обязана остановить. */
void test_motionless_profiles_cannot_accelerate(void) {
    printf("--- test_motionless_profiles_cannot_accelerate ---\n");
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    const drive_mode_id_t still[] = { DRIVE_MODE_LOCKED, DRIVE_MODE_NEUTRAL,
                                      DRIVE_MODE_HANDBRAKE, DRIVE_MODE_FAILSAFE };
    for (unsigned i = 0; i < sizeof(still) / sizeof(still[0]); i++) {
        const drive_profile_t *p = cfg_settings_get_profile(still[i]);
        char msg[96];
        snprintf(msg, sizeof(msg), "режим %d: потолок 0", (int)still[i]);
        ASSERT_EQ(0, p->max_pwm, msg);
        snprintf(msg, sizeof(msg), "режим %d: разгон 0", (int)still[i]);
        ASSERT_EQ(0, p->accel_rate, msg);
        snprintf(msg, sizeof(msg), "режим %d: спад не медленнее 341/с", (int)still[i]);
        ASSERT(p->decel_rate >= 341, msg);
    }
}

/* Ревью PR #39: образ записан и сверен, CRC посчитан — дальше два шага
   пишут его байты. Если настройку поменяли в эти два такта, CRC
   подтверждал старое состояние: новое значение терялось, а ACK на SAVE
   уходил. На машине окно — 20 мс. */
void test_change_during_crc_phase_is_saved(void) {
    printf("--- test_change_during_crc_phase_is_saved ---\n");
    const int crc_addr = (int)(SETTINGS_EEPROM_OFFSET + 4 + sizeof(settings_t));
    uint8_t dz = 40;
    memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_set_field((uint16_t)offsetof(settings_t, motor_deadzone), &dz, 1),
              "до записи: 40");
    cfg_settings_save_start();
    mock_last_addr = -1;
    int steps = 0;
    while (cfg_settings_save_busy() && mock_last_addr != crc_addr && steps < 2000) {
        cfg_settings_save_step(); steps++;
    }
    ASSERT_EQ(crc_addr, mock_last_addr, "дошли до первого байта CRC");
    ASSERT_EQ(1, cfg_settings_save_busy(), "второй байт CRC ещё не записан");

    dz = 77;
    ASSERT_EQ(0, cfg_settings_set_field((uint16_t)offsetof(settings_t, motor_deadzone), &dz, 1),
              "настройка меняется между байтами CRC");
    steps = 0;
    while (cfg_settings_save_busy() && steps < 2000) { cfg_settings_save_step(); steps++; }
    ASSERT(steps < 2000, "запись кончилась");
    cfg_settings_init();
    ASSERT_EQ(1, cfg_settings_is_loaded_from_eeprom(), "блок целый");
    ASSERT_EQ(77, cfg_settings_get()->motor_deadzone, "записано состояние на конец записи — 77, а не 40");
}

/* Симулятор AVR, 23.12.2026: настройка, поменянная в последнем шаге —
   оба байта CRC уже в памяти, запись ещё числится идущей, — в EEPROM
   не попадала, а ACK на SAVE уходил. Правило проверяется в каждом шаге,
   а не в одном выбранном: всё, что поменяли, пока запись идёт, после неё
   лежит в EEPROM. */
void test_change_at_any_step_of_save_is_saved(void) {
    printf("--- test_change_at_any_step_of_save_is_saved ---\n");
    int checked = 0, lost = 0, first_lost = -1;
    for (int k = 0; k < 2000; k++) {
        memset(mock_eeprom, 0xFF, sizeof(mock_eeprom));
        cfg_settings_init();
        cfg_settings_save_start();
        for (int i = 0; i < k && cfg_settings_save_busy(); i++) cfg_settings_save_step();
        if (!cfg_settings_save_busy()) break;      /* запись кончилась — и правило тоже */
        checked++;
        uint8_t dz = 77;
        cfg_settings_set_field((uint16_t)offsetof(settings_t, motor_deadzone), &dz, 1);
        for (int i = 0; i < 2000 && cfg_settings_save_busy(); i++) cfg_settings_save_step();
        cfg_settings_init();
        if (!cfg_settings_is_loaded_from_eeprom() || cfg_settings_get()->motor_deadzone != 77) {
            lost++;
            if (first_lost < 0) first_lost = k;
        }
    }
    ASSERT(checked > 200, "пройден каждый шаг записи в чистую память");
    ASSERT_EQ(-1, first_lost, "шага, в котором изменение теряется, нет");
    ASSERT_EQ(0, lost, "и всего потерянных изменений — 0");
}

int main(void) {
    printf("=========================================\n");
    printf("  cfg_settings Unit Tests\n");
    printf("=========================================\n\n");
    test_defaults_on_empty_eeprom();
    test_save_and_reload();
    test_crc_corruption();
    test_reset_defaults();
    test_drive_profiles();
    test_set_field();
    test_settings_size();
    test_current_channel_defaults();
    test_migration_from_v7();
    test_migration_from_v9();
    test_migration_from_v10_baud();
    test_migration_from_v11_din();
    test_uart_defaults();
    test_baud_table();
    test_migration_from_v2();
    test_migration_rejects_corrupt_v2();
    test_migration_unknown_version();
    test_migration_from_v4();
    test_migration_from_v5();
    test_adc_defaults();
    test_adc_validation();
    test_adc_i2c_channels_reserved();
    test_adc_map_guarded_at_write();
    test_adc_bad_map_in_eeprom_rejected();
    test_block_violating_registry_adopted();
    test_settings_source_reported();
    test_migration_from_v3();
    test_background_save_step_rules();
    test_background_save_survives_change_mid_write();
    test_change_during_crc_phase_is_saved();
    test_change_at_any_step_of_save_is_saved();
    test_save_gives_up_on_worn_cell();
    test_failed_save_leaves_old_block_or_defaults();
    test_motionless_profiles_cannot_accelerate();
    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
