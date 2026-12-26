/**
 * @file cfg_settings.c
 * @brief Реализация менеджера настроек
 *
 * Взаимодействует с EEPROM через HAL (hal_nvm.h).
 * Полностью платформонезависимый, кроме вызовов HAL.
 */
#include "cfg_settings.h"
#include "cfg_board.h"
#include "cfg_params.h"
#include "hal_nvm.h"
#include "util_crc.h"
#include "svc_pedals.h"  /* For pedal_combinator_t enum */

#include <string.h>  /* memcpy, memset */
#include <stddef.h>  /* offsetof */

/* ====================================================================
 *  Внутренние данные
 * ==================================================================== */

/** RAM-копия настроек (рабочая) */
static settings_t current_settings;

/** Откуда взяты действующие настройки (телеметрия v4) */
static settings_source_t source = SETTINGS_SRC_BLANK;
/** Поля принятого блока, заменённые умолчаниями: сколько и первое */
static uint8_t  repaired_count;
static uint16_t repaired_first = CFG_SETTINGS_NO_FIELD;

/* ====================================================================
 *  Заголовок EEPROM
 * ==================================================================== */

typedef struct __attribute__((packed)) {
    uint16_t magic;
    uint8_t  version;
    uint8_t  reserved;
} eeprom_header_t;

#define EEPROM_HEADER_SIZE  sizeof(eeprom_header_t)
#define EEPROM_DATA_OFFSET  (SETTINGS_EEPROM_OFFSET + EEPROM_HEADER_SIZE)
#define EEPROM_CRC_OFFSET   (EEPROM_DATA_OFFSET + sizeof(settings_t))

/* ====================================================================
 *  Значения по умолчанию
 * ==================================================================== */

/**
 * @brief Заполнить структуру значениями по умолчанию
 *
 * Эти значения используются при:
 * - первом запуске (EEPROM пустой)
 * - несовпадении CRC (повреждённые данные)
 * - явном сбросе к заводским
 */
static void fill_defaults(settings_t *s)
{
    memset(s, 0, sizeof(settings_t));

    /* --- Педали --- */
    s->pedal_gas_min       = 10;
    s->pedal_gas_max       = 1000;
    s->pedal_brake_min     = 10;
    s->pedal_brake_max     = 1000;
    s->pedal_gas_deadzone  = 20;
    s->pedal_brake_deadzone= 20;
    s->pedal_gas_curve     = PEDAL_CURVE_LINEAR;
    s->pedal_brake_curve   = PEDAL_CURVE_LINEAR;
    s->pedal_ema_alpha     = 40;

    /* --- Профиль: Locked ---
       Не едет двумя слоями: потолок 0 и разгон 0 — потолок можно
       переписать по UART, разгон 0 рампу всё равно не поднимет. Спад
       и тормоз настоящие, Eco-уровня (ADR-0035 §4): если автомат режимов
       переведёт машину сюда на ходу, рампа снимает ШИМ этими темпами.
       Нулевой спад означал бы «никогда»: ШИМ замер бы, и в Neutral мотор
       тянул бы дальше. */
    s->profiles[DRIVE_MODE_LOCKED] = (drive_profile_t){
        .max_pwm = 0, .accel_rate = 0, .decel_rate = 400,
        .brake_rate_min = 300, .brake_rate_max = 1500,
        .pwm_freq_hz = 7812, .pwm_resolution = 10,
        .direction = 0, .pedal_curve = 0xFF, ._pad = 0
    };

    /* --- Профиль: Neutral --- */
    s->profiles[DRIVE_MODE_NEUTRAL] = s->profiles[DRIVE_MODE_LOCKED];

    /* --- Профиль: Handbrake --- */
    s->profiles[DRIVE_MODE_HANDBRAKE] = s->profiles[DRIVE_MODE_LOCKED];

    /* --- Профиль: Eco --- */
    s->profiles[DRIVE_MODE_ECO] = (drive_profile_t){
        .max_pwm       = 400,       /* ~40% */
        .accel_rate    = 200,       /* Медленный разгон */
        .decel_rate    = 400,       /* Плавное замедление */
        .brake_rate_min= 300,
        .brake_rate_max= 1500,
        .pwm_freq_hz   = 7812,     /* Phase-Correct, 10 бит */
        .pwm_resolution= 10,
        .direction     = 0,
        .pedal_curve   = PEDAL_CURVE_QUADRATIC,  /* Спокойный отклик */
        ._pad = 0
    };

    /* --- Профиль: Normal --- */
    s->profiles[DRIVE_MODE_NORMAL] = (drive_profile_t){
        .max_pwm       = 716,       /* ~70% */
        .accel_rate    = 400,       /* Средний разгон */
        .decel_rate    = 600,
        .brake_rate_min= 400,
        .brake_rate_max= 2000,
        .pwm_freq_hz   = 7812,
        .pwm_resolution= 10,
        .direction     = 0,
        .pedal_curve   = PEDAL_CURVE_LINEAR,
        ._pad = 0
    };

    /* --- Профиль: Sport --- */
    s->profiles[DRIVE_MODE_SPORT] = (drive_profile_t){
        .max_pwm       = 1023,      /* 100% */
        .accel_rate    = 800,       /* Быстрый разгон */
        .decel_rate    = 800,
        .brake_rate_min= 500,
        .brake_rate_max= 2500,
        .pwm_freq_hz   = 15625,    /* Phase-Correct, 9 бит */
        .pwm_resolution= 9,
        .direction     = 0,
        .pedal_curve   = 0xFF,      /* Глобальная кривая */
        ._pad = 0
    };

    /* --- Профиль: Reverse --- */
    s->profiles[DRIVE_MODE_REVERSE] = (drive_profile_t){
        .max_pwm       = 300,       /* ~30% */
        .accel_rate    = 150,       /* Медленный */
        .decel_rate    = 400,
        .brake_rate_min= 300,
        .brake_rate_max= 1500,
        .pwm_freq_hz   = 7812,
        .pwm_resolution= 10,
        .direction     = 1,         /* Reverse! */
        .pedal_curve   = PEDAL_CURVE_QUADRATIC,
        ._pad = 0
    };

    /* --- Профиль: Parent (Remote) --- */
    s->profiles[DRIVE_MODE_PARENT] = (drive_profile_t){
        .max_pwm       = 500,       /* По умолчанию 50%, переопределяется по UART */
        .accel_rate    = 300,
        .decel_rate    = 500,
        .brake_rate_min= 400,
        .brake_rate_max= 2000,
        .pwm_freq_hz   = 7812,
        .pwm_resolution= 10,
        .direction     = 0,
        .pedal_curve   = 0xFF,
        ._pad = 0
    };

    /* --- Профиль: Failsafe (потеря связи) ---
       Не разгоняется, как Locked; спад и тормоз Eco-уровня (ADR-0035).
       Прежние 200 нарушали обещания: спад с 1023 за 5,1 с, тормоз ребёнка
       в этом режиме — тоже 5,1 с. Как именно машина ведёт себя при потере
       связи, решает политика ADR-0006. */
    s->profiles[DRIVE_MODE_FAILSAFE] = (drive_profile_t){
        .max_pwm       = 0,
        .accel_rate    = 0,
        .decel_rate    = 400,
        .brake_rate_min= 300,
        .brake_rate_max= 1500,
        .pwm_freq_hz   = 7812,
        .pwm_resolution= 10,
        .direction     = 0,
        .pedal_curve   = 0xFF,
        ._pad = 0
    };

    /* --- EPS PID --- */
    s->eps_kp       = 200;      /* Kp = 2.00 */
    s->eps_ki       = 10;       /* Ki = 0.10 */
    s->eps_kd       = 50;       /* Kd = 0.50 */
    s->eps_center   = 512;      /* Центр руля */

    /* --- Защита по току --- */
    s->current_limit_soft_ma = 15000;   /* 15А — мягкое ограничение */
    s->current_limit_hard_ma = 20000;   /* 20А — аварийное отключение */
    s->current_limit_time_ms = 3000;    /* 3 сек до аварийного */

    /* --- Watchdog RS485 --- */
    s->uart_timeout_ms = 500;           /* пульт молчит 500 мс — связь потеряна */

    /* --- Электронный дифференциал --- */
    s->diff_enabled = 0;                /* Выключен по умолчанию */
    s->diff_gain    = 30;               /* 0.30 */

    /* --- Мотор --- */
    s->motor_deadzone = 30;             /* Минимальный PWM */

    /* --- Layered pedal model (v2 defaults) --- */
    s->gas_combinator       = PEDAL_COMBINE_MAX;       /* По умолчанию: max(physical, uart) */
    s->brake_combinator     = PEDAL_COMBINE_MAX;       /* Тормоз: всегда max — безопаснее */
    s->uart_pedal_timeout_ms = 200;                     /* Watchdog UART-педали */

    /* --- Параметры UART (v3) --- */
    s->uart_baud_code         = UART_BAUD_CODE_100000;  /* ADR-0056 */
    s->uart_tx_policy         = TX_OVERFLOW_DROP_PACKET;/* ADR-0016: умолчание */
    s->uart_baud_probation_ms = 10000;                  /* ADR-0019 */

    /* --- Каналы АЦП (v4), ADR-0009, ADR-0031 ---
       Карта по листу Analog_input и блок-схеме: ACCELERATOR — A6,
       BRAKE — A7, положение руля — A3. Токи моторов — A1 и A2 (A0 по
       блок-схеме — ток руля, для него поля пока нет). Какой ток правый,
       а какой левый, зависит от того, как легли кабели, — это проверяется
       при сборке и меняется из веба.
       Прежнее умолчание сажало газ на A0, то есть на датчик тока: машина
       стояла с мёртвыми педалями или ехала сама (AUDIT S-13). */
    s->adc_ch_pedal_gas      = 6;
    s->adc_ch_pedal_brake    = 7;
    s->adc_ch_current_right  = 1;
    s->adc_ch_current_left   = 2;
    s->adc_ch_steering_pos   = 3;

    /* --- Геометрия колеса и энкодера (ADR-0023) ---
       Умолчания из cfg_board.h. Оба значения выдуманы и подлежат замеру
       на машине (CLAUDE.md §8): по docs/HARDWARE_BRINGUP.md импульсов на
       оборот ожидается скорее 30-70, чем 12. */
    s->encoder_pulses_per_rev = ENCODER_PULSES_PER_REV;
    s->wheel_diameter_mm      = WHEEL_DIAMETER_MM;

    /* --- Потеря связи (v6), ADR-0006, решение владельца 06.12.2026 ---
       Телефон отключился — снять виртуальные педали; пульт замолчал —
       ехать только в Eco. */
    s->link_lost_policy   = LINK_POLICY_LIMIT_ECO;
    s->remote_lost_policy = LINK_POLICY_RELEASE_VIRTUAL;

    /* --- Рычаг (v7), ADR-0040: позиция 1 — Eco, позиция 2 — Normal;
       Sport включает родитель, назначив его на позицию из веба --- */
    s->lever_f1_profile = DRIVE_MODE_ECO;
    s->lever_f2_profile = DRIVE_MODE_NORMAL;

    /* --- Канал тока и опора АЦП (v8), ADR-0045: умолчания из cfg_board.h,
       подбор — на машине (HARDWARE_BRINGUP П-9) --- */
    s->adc_ref_mv             = (uint16_t)ADC_REF_MV;
    s->current_mv_per_a_x10   = (uint16_t)(CURRENT_SENSOR_MV_PER_A * 10);
    s->current_zero_mv        = CURRENT_SENSOR_ZERO_MV;
    s->current_zero_window_mv = CURRENT_ZERO_WINDOW_MV;
    s->current_min_mv         = CURRENT_CHANNEL_MIN_MV;
    s->current_max_mv         = CURRENT_CHANNEL_MAX_MV;

    /* --- Фильтр дребезга энкодера (v9), ADR-0045 --- */
    s->encoder_min_period_us  = ENCODER_MIN_PERIOD_US;
    s->start_lock             = 0;      /* ADR-0048: включает владелец, когда пульт проверен */

    /* --- Входы рычага (v12), ADR-0057: не назначены. Пока владелец не
       назначит входы, рычаг читается как «настроены неверно», и машина
       стоит в P. Прежняя зашитая раскладка (PANEL_BIT_*) на плате с
       половиной запаянных входов стояла бы на висящих входах (AUDIT H-12).
       Все входы включаются нулём (подтяжка к плюсу, замыкание на минус) --- */
    s->din_lever_p     = DIN_NONE;
    s->din_lever_r     = DIN_NONE;
    s->din_lever_f1    = DIN_NONE;
    s->din_lever_f2    = DIN_NONE;
    s->din_active_high = 0;
}

uint8_t cfg_settings_validate_adc(const settings_t *s)
{
    const uint8_t ch[5] = {
        s->adc_ch_pedal_gas, s->adc_ch_pedal_brake,
        s->adc_ch_current_right, s->adc_ch_current_left,
        s->adc_ch_steering_pos
    };
    for (uint8_t i = 0; i < 5; i++) {
        if (ch[i] >= ADC_CHANNEL_COUNT) {
            return ADC_MAP_OUT_OF_RANGE;
        }
        if (ADC_RESERVED_MASK & (1u << ch[i])) {
            return ADC_MAP_RESERVED;
        }
        for (uint8_t j = i + 1; j < 5; j++) {
            if (ch[i] == ch[j]) {
                return ADC_MAP_DUPLICATE;
            }
        }
    }
    return ADC_MAP_OK;
}

/** Таблица скоростей. Порядок соответствует uart_baud_code_t и не меняется. */
static const uint32_t baud_table[UART_BAUD_CODE_COUNT] = {
    9600UL, 19200UL, 38400UL, 57600UL, 115200UL, 250000UL, 500000UL, 100000UL
};

uint32_t cfg_settings_baud_from_code(uint8_t code)
{
    if (code >= UART_BAUD_CODE_COUNT) {
        return 0;   /* недопустимый код отличим от любой настоящей скорости */
    }
    return baud_table[code];
}

/* ====================================================================
 *  Внутренние функции EEPROM
 * ==================================================================== */

/**
 * @brief Вычислить CRC16 для заголовка + данных
 */
/**
 * @brief CRC блока настроек заданной версии и размера
 *
 * Версия и размер — параметры, а не константы, потому что при миграции
 * надо проверить целостность блока ПРОШЛОЙ версии его же правилами.
 */
static uint16_t compute_crc_of(const void *data, uint16_t size, uint8_t version)
{
    uint16_t crc = 0xFFFF;

    /* CRC по magic + version */
    uint16_t magic   = SETTINGS_MAGIC;
    uint8_t  reserved= 0;

    crc = util_crc16_update(crc, (uint8_t)(magic & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(magic >> 8));
    crc = util_crc16_update(crc, version);
    crc = util_crc16_update(crc, reserved);

    /* CRC по данным */
    const uint8_t *ptr = (const uint8_t *)data;
    for (uint16_t i = 0; i < size; i++) {
        crc = util_crc16_update(crc, ptr[i]);
    }

    return crc;
}

static uint16_t compute_crc(const settings_t *s)
{
    return compute_crc_of(s, sizeof(settings_t), SETTINGS_VERSION);
}

/* ====================================================================
 *  Публичный API
 * ==================================================================== */

/** Версия, с которой умолчание скорости — 100000 (ADR-0056). Число
    постоянное: при следующих версиях перенос с 11 и новее скорость не трогает. */
#define SETTINGS_VERSION_BAUD_100000  11

/** Размер блока настроек по номеру версии. 0 — версия неизвестна. */
static uint16_t size_of_version(uint8_t version)
{
    switch (version) {
        case 2: return SETTINGS_SIZE_V2;
        case 3: return SETTINGS_SIZE_V3;
        case 4: return SETTINGS_SIZE_V4;
        case 5: return SETTINGS_SIZE_V5;
        case 6: return SETTINGS_SIZE_V6;
        case 7: return SETTINGS_SIZE_V7;
        case 8: return SETTINGS_SIZE_V8;
        case 9: return SETTINGS_SIZE_V9;
        case 10: return SETTINGS_SIZE_V10;
        case 11: return SETTINGS_SIZE_V11;
        case SETTINGS_VERSION: return sizeof(settings_t);
        default: return 0;
    }
}

/**
 * @brief Привести блок из EEPROM к нынешним правилам реестра (ADR-0035)
 *
 * CRC подтверждает целость блока, но не годность. Блок мог записать
 * прежней прошивкой с более широкими границами: темп 200 тогда был
 * допустим, а теперь нарушает обещание отклика. Правило:
 *   - поле вне границ получает умолчание, остальные берутся из блока —
 *     калибровку, добытую замерами, ради одного темпа не теряем;
 *   - нарушенная связь (тормоз min выше max, пол выше потолка, негодная
 *     карта АЦП) — блок целиком заменяется умолчаниями: какая из двух
 *     сторон верна, не угадать (так же поступает ADR-0031 с картой АЦП).
 *
 * Умолчания строятся прямо в current_settings, годные поля перечитываются
 * из EEPROM: второй копии settings_t на стеке не нужно.
 *
 * @param size Сколько байт данных в блоке: у старых версий меньше,
 *             поля за его концом остаются умолчаниями
 * @return 1 — блок принят (возможно, с заменой полей), 0 — умолчания целиком
 */
static uint8_t adopt_block(uint16_t size)
{
    fill_defaults(&current_settings);
    uint8_t *dst = (uint8_t *)&current_settings;
    repaired_count = 0;
    repaired_first = CFG_SETTINGS_NO_FIELD;

    for (uint16_t i = 0; i < cfg_params_field_count(); i++) {
        param_desc_t d;
        (void)cfg_params_field(i, &d);
        uint8_t n = cfg_params_size(&d);
        if ((uint32_t)d.offset + n > size) continue;   /* поле новее блока */
        if (d.flags & PARAM_FLAG_READONLY) continue;    /* выравнивание */

        uint8_t raw[2];
        hal_nvm_read((uint16_t)(EEPROM_DATA_OFFSET + d.offset), raw, n);
        int32_t value;
        if (cfg_params_decode(&d, raw, n, &value) == PARAM_OK &&
            cfg_params_check(&d, value) == PARAM_OK) {
            memcpy(dst + d.offset, raw, n);
        } else {
            /* Поле осталось умолчанием: это должно быть видно в телеметрии.
               Поля перебираются не по возрастанию смещения (сначала
               скалярные, потом профили), поэтому первое — наименьшее. */
            if (repaired_count < 0xFF) repaired_count++;
            if (d.offset < repaired_first) repaired_first = d.offset;
        }
    }

    if (cfg_params_check_relations(&current_settings) != PARAM_OK) {
        fill_defaults(&current_settings);
        repaired_count = 0;                 /* блок отброшен целиком */
        repaired_first = CFG_SETTINGS_NO_FIELD;
        return 0;
    }
    return 1;
}

/**
 * @brief Миграция настроек прошлой версии в текущую
 *
 * Одно правило вместо ветки на каждую пару версий: поля дописываются только
 * в конец структуры, поэтому блок любой прошлой версии — префикс текущего.
 * Читаем префикс поверх умолчаний, новые поля остаются с умолчаниями.
 *
 * Без миграции первый же запуск после обновления сбрасывал бы калибровку
 * педалей, которую добывают замерами на железе.
 *
 * Целостность старого блока проверяется правилами ЕГО версии: CRC считался
 * по его размеру и его номеру версии.
 *
 * @param version Версия блока в EEPROM
 * @return SETTINGS_SRC_MIGRATED; если нельзя — почему: BAD_VERSION, BAD_CRC,
 *         BAD_RELATION (умолчания уже проставлены)
 */
static settings_source_t migrate_from(uint8_t version)
{
    uint16_t old_size = size_of_version(version);

    fill_defaults(&current_settings);

    if (old_size == 0 || old_size > sizeof(settings_t)) {
        return SETTINGS_SRC_BAD_VERSION;   /* незнакомая или более новая — угадывать нечего */
    }

    uint8_t *dst = (uint8_t *)&current_settings;

    /* CRC старого блока: считаем по мере чтения, не держа копию в RAM —
       на AVR лишние 186 байт стека заметны. */
    uint16_t crc = 0xFFFF;
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC & 0xFF));
    crc = util_crc16_update(crc, (uint8_t)(SETTINGS_MAGIC >> 8));
    crc = util_crc16_update(crc, version);
    crc = util_crc16_update(crc, 0);

    for (uint16_t i = 0; i < old_size; i++) {
        uint8_t b = hal_nvm_read_byte((uint16_t)(EEPROM_DATA_OFFSET + i));
        crc = util_crc16_update(crc, b);
        dst[i] = b;
    }

    uint8_t crc_buf[2];
    hal_nvm_read((uint16_t)(EEPROM_DATA_OFFSET + old_size), crc_buf, 2);
    uint16_t stored_crc = (uint16_t)crc_buf[0] | ((uint16_t)crc_buf[1] << 8);

    if (crc != stored_crc) {
        fill_defaults(&current_settings);   /* блок повреждён — не гадаем */
        return SETTINGS_SRC_BAD_CRC;
    }
    /* Блок цел: поля, которые нынешний реестр не пускает, получают
       умолчания, связи проверяются (ADR-0035). */
    if (!adopt_block(old_size)) {
        return SETTINGS_SRC_BAD_RELATION;
    }
    /* До v11 умолчанием скорости было 250000 (ADR-0015). Линия RS232 к ESP32
       по паспорту трансиверов держит не больше 120 кбит/с, и умолчание стало
       100000 (ADR-0056): плата, прошитая раньше, обязана заговорить на новой
       скорости, иначе новые ESP32 и мост её не услышат. Отличить прежнее
       умолчание от такого же выбора пользователя нельзя — переводятся оба;
       любая другая скорость остаётся. */
    if (version < SETTINGS_VERSION_BAUD_100000 &&
        current_settings.uart_baud_code == UART_BAUD_CODE_250000) {
        current_settings.uart_baud_code = UART_BAUD_CODE_100000;
    }
    return SETTINGS_SRC_MIGRATED;
}

void cfg_settings_init(void)
{
    source         = SETTINGS_SRC_BLANK;
    repaired_count = 0;
    repaired_first = CFG_SETTINGS_NO_FIELD;

    /* 1. Читаем заголовок */
    eeprom_header_t header;
    hal_nvm_read(SETTINGS_EEPROM_OFFSET,
                    (uint8_t *)&header, sizeof(header));

    /* 2. Проверяем magic */
    if (header.magic != SETTINGS_MAGIC) {
        fill_defaults(&current_settings);
        return;                                     /* SETTINGS_SRC_BLANK */
    }

    /* 3. Проверяем версию */
    if (header.version != SETTINGS_VERSION) {
        source = migrate_from(header.version);
        return;
    }

    /* 4. Читаем данные */
    hal_nvm_read(EEPROM_DATA_OFFSET,
                    (uint8_t *)&current_settings, sizeof(settings_t));

    /* 5. Читаем сохранённый CRC */
    uint8_t crc_buf[2];
    hal_nvm_read(EEPROM_CRC_OFFSET, crc_buf, 2);
    uint16_t stored_crc = (uint16_t)crc_buf[0] | ((uint16_t)crc_buf[1] << 8);

    /* 6. Проверяем CRC */
    uint16_t computed_crc = compute_crc(&current_settings);
    if (stored_crc != computed_crc) {
        fill_defaults(&current_settings);
        source = SETTINGS_SRC_BAD_CRC;
        return;
    }

    /* 7. Проверяем годность: каждое поле против реестра и связи полей,
       включая карту каналов АЦП (ADR-0009, ADR-0035). CRC подтверждает
       целостность блока, но не его осмысленность: два сигнала на одном
       канале означали бы, что педаль газа читает ток мотора, а темп,
       принятый прежней прошивкой с более широкими границами, нарушал бы
       обещание отклика. */
    source = adopt_block((uint16_t)sizeof(settings_t)) ? SETTINGS_SRC_LOADED
                                                       : SETTINGS_SRC_BAD_RELATION;
}

/* ====================================================================
 *  Фоновая запись (ADR-0034, AUDIT S-9)
 *
 *  Образ в EEPROM: заголовок, данные, CRC. Заголовок и данные пишутся
 *  по байту за такт из живых настроек, CRC — последним. Если настройки
 *  поменялись по ходу, записанный образ сшит из двух состояний: тогда
 *  CRC не пишется, и проход повторяется (совпадающие байты пропускаются,
 *  так что повтор короткий). Обрыв питания посреди записи даёт тот же
 *  исход, что и раньше: CRC не сходится, при старте — умолчания.
 * ==================================================================== */

typedef enum { SAVE_IDLE = 0, SAVE_DATA, SAVE_CRC } save_phase_t;

static save_phase_t save_phase = SAVE_IDLE;
static uint16_t     save_pos;
static uint16_t     save_crc;
/* Проверка записанного байта: адрес и значение, сверяются в следующем
   шаге, когда память освободится (AUDIT S-9, изношенная ячейка). */
static uint16_t     verify_addr;
static uint8_t      verify_val;
static uint8_t      verify_pending;
static uint8_t      write_failures;
static uint8_t      save_failed_flag;

#define SAVE_IMAGE_LEN  ((uint16_t)(EEPROM_HEADER_SIZE + sizeof(settings_t)))
/* Сколько совпадающих байт можно пролистать за один шаг: чтение быстрое,
   но такт управления должен оставаться коротким. */
#define SAVE_SCAN_MAX   32u

static uint8_t image_byte(uint16_t i)
{
    if (i < EEPROM_HEADER_SIZE) {
        eeprom_header_t h;
        h.magic    = SETTINGS_MAGIC;
        h.version  = SETTINGS_VERSION;
        h.reserved = 0;
        return ((const uint8_t *)&h)[i];
    }
    return ((const uint8_t *)&current_settings)[i - EEPROM_HEADER_SIZE];
}

/** Совпадает ли записанное в EEPROM с заголовком и настройками */
static uint8_t image_matches(void)
{
    for (uint16_t i = 0; i < SAVE_IMAGE_LEN; i++) {
        if (hal_nvm_read_byte((uint16_t)(SETTINGS_EEPROM_OFFSET + i)) != image_byte(i)) {
            return 0;
        }
    }
    return 1;
}

void cfg_settings_save_start(void)
{
    save_phase       = SAVE_DATA;
    save_pos         = 0;
    verify_pending   = 0;
    write_failures   = 0;
    save_failed_flag = 0;
}

uint8_t cfg_settings_save_failed(void)
{
    return save_failed_flag;
}

/** Записать байт и запомнить его для проверки в следующем шаге */
static void write_and_verify_later(uint16_t addr, uint8_t value)
{
    hal_nvm_write_byte(addr, value);        /* запись пошла; ждать не будем */
    verify_addr    = addr;
    verify_val     = value;
    verify_pending = 1;
}

uint8_t cfg_settings_save_busy(void)
{
    return (save_phase != SAVE_IDLE) ? 1 : 0;
}

void cfg_settings_save_step(void)
{
    if (save_phase == SAVE_IDLE) return;
    if (!hal_nvm_ready()) return;           /* прошлая запись ещё идёт */

    /* Прошлый записанный байт: сверка с тем, что писали, а не с нынешним
       образом — настройку могли поменять, и это не отказ памяти. Ячейка,
       не держащая запись, иначе повторялась бы до перезагрузки, а SAVE
       остался бы без ответа. */
    if (verify_pending) {
        verify_pending = 0;
        if (hal_nvm_read_byte(verify_addr) != verify_val) {
            write_failures++;
            if (write_failures >= CFG_SETTINGS_SAVE_WRITE_TRIES) {
                save_failed_flag = 1;
                save_phase = SAVE_IDLE;
                return;
            }
            /* Проход заново: совпадающие байты пропускаются, неудачный
               пишется ещё раз. Байт CRC иначе не переписался бы вовсе —
               сверка образа CRC не охватывает. */
            save_phase = SAVE_DATA;
            save_pos   = 0;
            return;
        }
    }

    if (save_phase == SAVE_DATA) {
        for (uint8_t n = 0; n < SAVE_SCAN_MAX && save_pos < SAVE_IMAGE_LEN; n++) {
            uint16_t addr = (uint16_t)(SETTINGS_EEPROM_OFFSET + save_pos);
            uint8_t want = image_byte(save_pos);
            save_pos++;
            if (hal_nvm_read_byte(addr) != want) {
                write_and_verify_later(addr, want);
                return;
            }
        }
        if (save_pos < SAVE_IMAGE_LEN) return;   /* дочитаем в следующем такте */

        /* Образ записан. Пока он писался, настройки могли поменяться —
           тогда он сшит из двух состояний, и CRC ему давать нельзя. */
        if (!image_matches()) {
            save_pos = 0;
            return;
        }
        save_crc   = compute_crc(&current_settings);
        save_phase = SAVE_CRC;
        save_pos   = 0;
        return;
    }

    /* SAVE_CRC: два байта, по одному за шаг, и шаг на проверку последнего.
       Во всех трёх — та же сверка образа: CRC посчитан по состоянию на
       конец записи данных, и настройку, поменянную в эти такты, он бы не
       подтвердил — новое значение потерялось бы, а ACK на SAVE ушёл
       (ревью PR #39; третий такт — симулятор, 23.12.2026). Сверка —
       чтение ~200 байт EEPROM, доли миллисекунды, и только в эти такты. */
    if (!image_matches()) {
        save_phase = SAVE_DATA;
        save_pos   = 0;
        return;
    }
    if (save_pos >= 2) {
        /* Оба байта CRC записаны, последний проверен, образ — нынешний */
        save_phase = SAVE_IDLE;
        return;
    }
    uint16_t addr = (uint16_t)(EEPROM_CRC_OFFSET + save_pos);
    uint8_t b = (save_pos == 0) ? (uint8_t)(save_crc & 0xFF) : (uint8_t)(save_crc >> 8);
    if (hal_nvm_read_byte(addr) != b) {
        write_and_verify_later(addr, b);
    }
    save_pos++;
}

void cfg_settings_save(void)
{
    cfg_settings_save_start();
    while (cfg_settings_save_busy()) {
        cfg_settings_save_step();           /* ждёт готовности памяти по кругу */
    }
}

void cfg_settings_reset_defaults(void)
{
    fill_defaults(&current_settings);
    source         = SETTINGS_SRC_RESET;
    repaired_count = 0;
    repaired_first = CFG_SETTINGS_NO_FIELD;
}

const settings_t* cfg_settings_get(void)
{
    return &current_settings;
}

settings_t* cfg_settings_get_mutable(void)
{
    return &current_settings;
}

const drive_profile_t* cfg_settings_get_profile(drive_mode_id_t mode)
{
    if (mode >= DRIVE_MODE_COUNT) return &current_settings.profiles[DRIVE_MODE_ECO];
    return &current_settings.profiles[mode];
}

uint8_t cfg_settings_set_field(uint16_t offset, const void *data, uint8_t size)
{
    /* Единственная охраняемая дверь для записи настроек (ADR-0005).
       Раньше здесь стояла только проверка выхода за границы структуры,
       из-за чего brake_rate_max = 0 отключал тормоз и уходил в EEPROM —
       дефект S-3 docs/AUDIT.md. Теперь запись проходит через реестр:
       поле должно существовать, размер совпадать, значение лежать
       в границах, которые следуют из устройства системы. */
    if ((uint32_t)offset + size > sizeof(settings_t)) {
        return PARAM_OUT_OF_BOUNDS;
    }

    param_desc_t desc;
    if (!cfg_params_find_by_offset(offset, &desc)) {
        return PARAM_UNKNOWN;
    }

    /* Поле, которое прошивка не читает (ADR-0044): запись ничего не
       изменила бы в машине, а ACK обещал бы обратное (CLAUDE.md §7). Блок
       из EEPROM такие поля по-прежнему загружает: проверка — только здесь,
       на записи. */
    if (desc.flags & PARAM_FLAG_UNUSED) {
        return PARAM_UNUSED;
    }

    int32_t value;
    uint8_t status = cfg_params_decode(&desc, data, size, &value);
    if (status != PARAM_OK) {
        return status;
    }

    status = cfg_params_check(&desc, value);
    if (status != PARAM_OK) {
        return status;
    }

    /* Связи полей (ADR-0035): годность зависит от соседей — тормоз min
       и max, пол мотора и потолки режимов, карта каналов АЦП. Значение
       кладётся на место, связи проверяются, при нарушении прежние байты
       возвращаются. Раньше для карты АЦП копировалась вся settings_t на
       стек; теперь копируются два байта поля. Негодный образ нельзя
       пускать даже в ОЗУ: после SAVE и перезагрузки он не прошёл бы
       проверку блока, и все настройки откатились бы к умолчаниям. */
    uint8_t *ptr = (uint8_t *)&current_settings;
    uint8_t  before[2];
    memcpy(before, ptr + offset, size);     /* size — 1 или 2: проверено decode */
    memcpy(ptr + offset, data, size);
    status = cfg_params_check_relations(&current_settings);
    if (status != PARAM_OK) {
        memcpy(ptr + offset, before, size);
        return status;
    }
    return PARAM_OK;
}

uint16_t cfg_settings_get_size(void)
{
    return sizeof(settings_t);
}

uint8_t cfg_settings_is_loaded_from_eeprom(void)
{
    return (source == SETTINGS_SRC_LOADED || source == SETTINGS_SRC_MIGRATED) ? 1 : 0;
}

settings_source_t cfg_settings_source(void)
{
    return source;
}

uint8_t cfg_settings_repaired_count(void)
{
    return repaired_count;
}

uint16_t cfg_settings_repaired_first(void)
{
    return repaired_first;
}
