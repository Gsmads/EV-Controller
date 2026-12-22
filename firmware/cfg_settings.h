/**
 * @file cfg_settings.h
 * @brief Менеджер настроек (EEPROM с CRC-защитой)
 *
 * Все настраиваемые параметры системы хранятся в единой структуре settings_t,
 * которая:
 * - при старте загружается из EEPROM (если CRC и magic валидны)
 * - при невалидных данных заполняется значениями по умолчанию
 * - может быть изменена по команде RS485 (SET_PARAM) без перепрошивки
 * - сохраняется в EEPROM явным вызовом cfg_settings_save()
 *
 * Структура EEPROM:
 *   [0x0000..0x0001]  MAGIC  (0x4556 = "EV")
 *   [0x0002]          VERSION (layout version, для миграции)
 *   [0x0003]          reserved
 *   [0x0004..0x00XX]  settings_t data
 *   [0x00XX+1..+2]    CRC16 (over magic+version+data)
 *
 * @version 2.0.0
 */
#pragma once

#include <stdint.h>
#include "cfg_board.h"   /* ADC_CHANNEL_COUNT */

/* ====================================================================
 *  Константы
 * ==================================================================== */

#define SETTINGS_MAGIC          0x4556  /* "EV" */
#define SETTINGS_VERSION        12      /* v12: входы рычага и их полярность (ADR-0057) */

/* Биты settings_t.motor_fwd_dir_high */
#define MOTOR_FWD_DIR_HIGH_LEFT   0x01
#define MOTOR_FWD_DIR_HIGH_RIGHT  0x02

/** Размеры settings_t прошлых версий — для миграции.
 *
 *  Поля всегда дописываются В КОНЕЦ структуры, поэтому блок любой прошлой
 *  версии является префиксом блока текущей. Это превращает миграцию в одно
 *  правило «прочитать префикс поверх умолчаний» вместо ветки на каждую пару
 *  версий. Нарушить порядок добавления — значит сломать все переходы сразу.
 */
#define SETTINGS_SIZE_V2        182     /* слоистые педали */
#define SETTINGS_SIZE_V3        186     /* + параметры UART */
#define SETTINGS_SIZE_V4        191     /* + каналы АЦП */
#define SETTINGS_SIZE_V5        195     /* + геометрия колеса и энкодера */
#define SETTINGS_SIZE_V6        197     /* + политики потери связи */
#define SETTINGS_SIZE_V7        199     /* + профили позиций рычага */
#define SETTINGS_SIZE_V8        211     /* + канал тока и опора АЦП */
#define SETTINGS_SIZE_V9        213     /* + фильтр дребезга энкодера */
#define SETTINGS_SIZE_V10       214     /* + разрешение запуска */
#define SETTINGS_SIZE_V11       214     /* раскладка v10, умолчание скорости 100000 */

/** Что делать при потере связи (ADR-0006). Номера хранятся в EEPROM
    и не меняются. */
typedef enum {
    LINK_POLICY_IGNORE          = 0,  /**< ничего */
    LINK_POLICY_RELEASE_VIRTUAL = 1,  /**< снять виртуальные педали сразу */
    LINK_POLICY_LIMIT_ECO       = 2,  /**< ехать можно, но только в Eco */
    LINK_POLICY_STOP            = 3,  /**< остановиться и стоять, пока связи нет */
    LINK_POLICY_COUNT
} link_policy_t;

#define SETTINGS_EEPROM_OFFSET  0       /* Начальный адрес в EEPROM */

/* ====================================================================
 *  Типы данных
 * ==================================================================== */

/** Тип кривой отклика педали (совпадает с util_math response_curve_t) */
typedef enum {
    PEDAL_CURVE_LINEAR    = 0,
    PEDAL_CURVE_QUADRATIC = 1,
    PEDAL_CURVE_S_CURVE   = 2
} pedal_curve_t;

/**
 * @brief Коды допустимых скоростей UART (ADR-0019)
 *
 * Скорость хранится кодом, а не числом: произвольное значение в настройки
 * попасть не может, и делитель никогда не окажется бессмысленным.
 *
 * ВАЖНО: коды только дописываются в конец. Перестановка изменила бы смысл
 * уже сохранённых в EEPROM значений — плата после обновления заговорила бы
 * на другой скорости.
 */
typedef enum {
    UART_BAUD_CODE_9600   = 0,
    UART_BAUD_CODE_19200  = 1,
    UART_BAUD_CODE_38400  = 2,
    UART_BAUD_CODE_57600  = 3,
    UART_BAUD_CODE_115200 = 4,
    UART_BAUD_CODE_250000 = 5,   /**< Умолчание до v11 (ADR-0015); при переносе становится 100000 */
    UART_BAUD_CODE_500000 = 6,
    UART_BAUD_CODE_100000 = 7,   /**< Умолчание с v11: линия RS232 к ESP32 (ADR-0056) */
    UART_BAUD_CODE_COUNT  = 8
} uart_baud_code_t;

/**
 * @brief Политика при нехватке места в буфере передачи (ADR-0016)
 *
 * Числовые значения совпадают с hal_uart_tx_policy_t. Дублирование
 * намеренное: cfg_settings — сквозной модуль и не включает заголовки HAL.
 */
typedef enum {
    TX_OVERFLOW_DROP_PACKET = 0,  /**< Умолчание: кадр не пишется целиком */
    TX_OVERFLOW_BLOCK       = 1   /**< Ждать освобождения места */
} tx_overflow_policy_t;

/** Идентификаторы режимов вождения */
typedef enum {
    DRIVE_MODE_LOCKED    = 0,
    DRIVE_MODE_NEUTRAL   = 1,
    DRIVE_MODE_HANDBRAKE = 2,
    DRIVE_MODE_ECO       = 3,
    DRIVE_MODE_NORMAL    = 4,
    DRIVE_MODE_SPORT     = 5,
    DRIVE_MODE_REVERSE   = 6,
    DRIVE_MODE_PARENT    = 7,
    DRIVE_MODE_FAILSAFE  = 8,
    DRIVE_MODE_COUNT     = 9
} drive_mode_id_t;

/**
 * @brief Профиль режима вождения
 *
 * Определяет характеристики движения для каждого режима.
 * Хранится в EEPROM как часть settings_t.
 */
typedef struct __attribute__((packed)) {
    uint16_t max_pwm;           /**< Максимальный PWM (0–1023) */
    uint16_t accel_rate;        /**< Скорость разгона (PWM/сек) */
    uint16_t decel_rate;        /**< Скорость замедления (отпускание газа) */
    uint16_t brake_rate_min;    /**< Мин. скорость торможения педалью */
    uint16_t brake_rate_max;    /**< Макс. скорость торможения педалью */
    uint16_t pwm_freq_hz;       /**< Целевая частота ШИМ (Гц) */
    uint8_t  pwm_resolution;    /**< Разрешение: 9 или 10 бит */
    uint8_t  direction;         /**< Только для чтения: направление задаёт рычаг (ADR-0040) */
    uint8_t  pedal_curve;       /**< Переопределение кривой (0xFF=глобальная) */
    uint8_t  _pad;              /**< Выравнивание до чётного размера */
} drive_profile_t;

/**
 * @brief Полная структура настроек
 *
 * Все поля, которые могут быть изменены удалённо.
 * Сохраняется в EEPROM с CRC16.
 *
 * ВАЖНО: при добавлении полей — инкрементировать SETTINGS_VERSION
 * и добавить миграцию в cfg_settings_migrate().
 */
typedef struct __attribute__((packed)) {
    /* --- Калибровка педалей --- */
    uint16_t pedal_gas_min;         /**< RAW АЦП: отпущена */
    uint16_t pedal_gas_max;         /**< RAW АЦП: нажата */
    uint16_t pedal_brake_min;
    uint16_t pedal_brake_max;
    uint8_t  pedal_gas_deadzone;    /**< Мёртвая зона (0–100) */
    uint8_t  pedal_brake_deadzone;
    uint8_t  pedal_gas_curve;       /**< pedal_curve_t */
    uint8_t  pedal_brake_curve;
    uint8_t  pedal_ema_alpha;       /**< EMA коэффициент (0–255) */
    uint8_t  _pad1;

    /* --- Профили режимов вождения --- */
    drive_profile_t profiles[DRIVE_MODE_COUNT];

    /* --- PID руля (EPS) --- */
    int16_t  eps_kp;                /**< ×100 */
    int16_t  eps_ki;                /**< ×100 */
    int16_t  eps_kd;                /**< ×100 */
    uint16_t eps_center;            /**< Калибровочный центр руля (АЦП) */

    /* --- Защита по току --- */
    uint16_t current_limit_soft_ma; /**< Мягкое ограничение (мА) */
    uint16_t current_limit_hard_ma; /**< Аварийное отключение (мА) */
    uint16_t current_limit_time_ms; /**< Время до аварийного отключения */

    /* --- Watchdog RS485 --- */
    uint16_t uart_timeout_ms;       /**< Таймаут потери связи */

    /* --- Электронный дифференциал --- */
    uint8_t  diff_enabled;          /**< 0=выкл, 1=вкл */
    uint8_t  diff_gain;             /**< ×100 (0..100 → 0.00..1.00) */

    /* --- Мотор --- */
    uint8_t  motor_deadzone;        /**< Минимальный PWM для вращения */
    /** Уровень DIR, при котором колесо крутится «вперёд» (ADR-0028):
        бит MOTOR_FWD_DIR_HIGH_LEFT/RIGHT установлен — DIR высокий.
        Зависит от того, как смонтирован мотор, и задаётся при сборке.
        Раньше это был байт выравнивания _pad2, всегда нулевой: старые
        блоки EEPROM читаются как «DIR низкий», раскладка не менялась. */
    uint8_t  motor_fwd_dir_high;

    /* --- Layered pedal model (v2) --- */
    uint8_t  gas_combinator;        /**< pedal_combinator_t для газа */
    uint8_t  brake_combinator;      /**< pedal_combinator_t для тормоза */
    uint16_t uart_pedal_timeout_ms; /**< Watchdog виртуальных педалей */

    /* --- Параметры UART (v3) ---
       Дописаны в конец намеренно: так блок версии 2 остаётся префиксом
       блока версии 3, и миграция сводится к чтению префикса. */
    uint8_t  uart_baud_code;        /**< uart_baud_code_t, ADR-0019 */
    uint8_t  uart_tx_policy;        /**< tx_overflow_policy_t, ADR-0016 */
    uint16_t uart_baud_probation_ms;/**< Испытательный период скорости, ADR-0019 */

    /* --- Каналы АЦП (v4), ADR-0009 ---
       Соответствие сигналов входам определяется тем, как легли провода при
       монтаже, и по схеме не восстанавливается. Это индексы каналов АЦП
       (0…7), а не номера выводов платы: любой сигнал читается с любого
       входа. Валидация — cfg_settings_validate_adc(). */
    uint8_t  adc_ch_pedal_gas;
    uint8_t  adc_ch_pedal_brake;
    uint8_t  adc_ch_current_right;
    uint8_t  adc_ch_current_left;
    uint8_t  adc_ch_steering_pos;

    /* --- Геометрия колеса и энкодера (v5), ADR-0023 ---
       Обе величины задают масштаб расчёта скорости и одометра: формула
       точна, но переводит период в километры в час именно через них.
       Обе определяются только замером на конкретной машине (CLAUDE.md §8),
       а замер — это подбор. В настройках они подбираются без перепрошивки
       (ADR-0017). Умолчания берутся из cfg_board.h. */
    uint16_t encoder_pulses_per_rev;
    uint16_t wheel_diameter_mm;

    /* --- Потеря связи (v6), ADR-0006 ---
       Пульт — ESP32: он шлёт LINK_STATUS раз в 200 мс (мост по USB пока
       не шлёт, ADR-0006). Политики
       действуют, только если пульт хоть раз был на связи с включения:
       машина без ESP32 не «теряет связь» вечно. */
    uint8_t  link_lost_policy;      /**< link_policy_t: пульт замолчал дольше uart_timeout_ms */
    uint8_t  remote_lost_policy;    /**< link_policy_t: телефон отключился от пульта */

    /* --- Рычаг P / R / 1 / 2 (v7), ADR-0040 ---
       Какой профиль «вперёд» работает на позициях 1 и 2: Eco, Normal или
       Sport. Что делает профиль, настраивается из веба; «снег» — шаблон,
       который веб записывает в один из трёх профилей. */
    uint8_t  lever_f1_profile;      /**< drive_mode_id_t: DRIVE_MODE_ECO…DRIVE_MODE_SPORT */
    uint8_t  lever_f2_profile;      /**< то же для позиции 2 */

    /* --- Канал тока и опора АЦП (v8), ADR-0045 ---
       Свойства платы, а не прошивки: владелец подбирает их на машине без
       перепрошивки (решение 09.12.2026). Умолчания — одноимённые константы
       cfg_board.h. Читает svc_current (ADR-0043). */
    uint16_t adc_ref_mv;            /**< Опора АЦП — напряжение AVCC, мВ */
    uint16_t current_mv_per_a_x10;  /**< Чувствительность датчика тока, 0,1 мВ/А */
    uint16_t current_zero_mv;       /**< Ноль датчика по паспорту, мВ: середина окна нуля */
    uint16_t current_zero_window_mv;/**< Замеренный ноль дальше этого от паспортного — датчика нет */
    uint16_t current_min_mv;        /**< Нижний край линейного участка канала, мВ */
    uint16_t current_max_mv;        /**< Верхний край: насыщение ОУ, мВ */

    /* --- Фильтр дребезга энкодера (v9), ADR-0045 ---
       Фронт раньше этого срока после предыдущего — наводка, а не импульс
       (ADR-0023). Подбирается по помехам на машине; умолчание —
       ENCODER_MIN_PERIOD_US из cfg_board.h. */
    uint16_t encoder_min_period_us;

    /* --- Разрешение запуска (v10), ADR-0048 ---
       1 — после включения машина стоит без питания моторов, пока пульт не
       пришлёт UNLOCK (пароль или доверенное устройство проверяет он).
       По умолчанию 0: без ESP32 машина с этой настройкой не поедет вовсе,
       поэтому включать — когда пульт стоит и проверен. Выключить можно
       с ноутбука по USB. */
    uint8_t  start_lock;

    /* --- Входы рычага (v12), ADR-0057 ---
       Номер входа — бит порта 1 PCA9535 (0…7), DIN_NONE — положение не
       назначено. din_active_high: бит N = 1 — вход N включён единицей,
       0 — нулём (замыкание на минус, как на плате владельца). Связку
       проверяет svc_mode: два положения на одном входе, разная полярность
       назначенных входов или ни одного входа — рычаг стоит в P. */
    uint8_t  din_lever_p;
    uint8_t  din_lever_r;
    uint8_t  din_lever_f1;
    uint8_t  din_lever_f2;
    uint8_t  din_active_high;

} settings_t;

/* ====================================================================
 *  Публичный API
 * ==================================================================== */

/** Результат проверки каналов АЦП. */
typedef enum {
    ADC_MAP_OK          = 0,  /**< Карта каналов пригодна */
    ADC_MAP_OUT_OF_RANGE= 1,  /**< Канал больше либо равен ADC_CHANNEL_COUNT */
    ADC_MAP_DUPLICATE   = 2,  /**< Два сигнала на одном канале */
    ADC_MAP_RESERVED    = 3   /**< Канал занят платой (A4/A5 — I2C) */
} adc_map_status_t;

/**
 * @brief Проверить карту каналов АЦП
 *
 * ADR-0009 требует двух условий: номер меньше восьми и два сигнала не
 * на одном канале. Второе важнее первого: совпадение каналов означает,
 * что педаль газа читает ток мотора, и это не отказ, а неверные данные,
 * выданные за верные.
 *
 * @param s Настройки
 * @return adc_map_status_t
 */
uint8_t cfg_settings_validate_adc(const settings_t *s);

/**
 * @brief Скорость в бодах по коду
 *
 * @param code Код из uart_baud_code_t
 * @return Скорость, бод; 0 если код недопустим — у отказа должно быть
 *         отличимое значение, а не подстановка умолчания молча
 */
uint32_t cfg_settings_baud_from_code(uint8_t code);

/**
 * @brief Инициализация: загрузка настроек из EEPROM
 *
 * Если magic/CRC невалидны или version не совпадает — сброс к defaults.
 * При несовпадении version (но валидном magic) — попытка миграции.
 */
void cfg_settings_init(void);

/**
 * @brief Сохранить текущие настройки в EEPROM и дождаться конца записи
 *
 * Записывает magic + version + settings + CRC16. Блокирует до 0,7 с,
 * поэтому из такта управления не вызывается (AUDIT S-9): там —
 * cfg_settings_save_start() и cfg_settings_save_step().
 */
void cfg_settings_save(void);

/**
 * @brief Начать сохранение в фоне (ADR-0034)
 *
 * Если сохранение уже идёт, оно начинается заново: записано будет то,
 * что лежит в настройках к моменту окончания записи.
 */
void cfg_settings_save_start(void);

/**
 * @brief Шаг фоновой записи (100 Гц, такт управления)
 *
 * Не больше одного записанного байта за вызов и никогда не ждёт память:
 * если прошлая запись не кончилась, шаг ничего не делает. Совпадающие
 * байты пропускаются. CRC пишется последним и только если записанный
 * образ совпадает с настройками — иначе проход повторяется.
 */
void cfg_settings_save_step(void);

/** @return 1, пока фоновое сохранение не закончено */
uint8_t cfg_settings_save_busy(void);

/** Сколько неудачных записей байта допускает одно сохранение */
#define CFG_SETTINGS_SAVE_WRITE_TRIES  3u

/**
 * @brief Кончилось ли последнее сохранение отказом памяти
 *
 * Каждый записанный байт проверяется чтением. Изношенная ячейка запись
 * не держит: после CFG_SETTINGS_SAVE_WRITE_TRIES неудач сохранение
 * прекращается, CRC не пишется. Новые значения не сохранены; до
 * выключения действуют настройки в ОЗУ. После перезапуска — прежний
 * блок, если до изношенной ячейки ничего не поменялось, иначе CRC не
 * сходится и берутся умолчания (SETTINGS_SRC_BAD_CRC). Протокол
 * отвечает на SAVE отказом ERR_SAVE_FAILED.
 *
 * Новое сохранение признак сбрасывает.
 * @return 1 — отказ; 0 — удалось или ещё идёт
 */
uint8_t cfg_settings_save_failed(void);

/**
 * @brief Сброс к заводским настройкам
 *
 * Заполняет settings_t значениями по умолчанию.
 * НЕ сохраняет в EEPROM автоматически — вызвать cfg_settings_save() отдельно.
 */
void cfg_settings_reset_defaults(void);

/**
 * @brief Получить указатель на текущие настройки (read-only)
 * @return Указатель на settings_t в RAM
 */
const settings_t* cfg_settings_get(void);

/**
 * @brief Получить указатель на настройки для записи — мимо реестра
 *
 * Только для тестов: так собирают блоки EEPROM, которые реестр не пустил
 * бы (ADR-0035). Прошивка этот вызов не использует и не должна: поле
 * пишется через cfg_settings_set_field(), где проверяются границы и связи
 * (ADR-0005).
 * @return Указатель на settings_t в RAM (mutable)
 */
settings_t* cfg_settings_get_mutable(void);

/**
 * @brief Получить профиль конкретного режима вождения
 * @param mode Идентификатор режима
 * @return Указатель на drive_profile_t (read-only)
 */
const drive_profile_t* cfg_settings_get_profile(drive_mode_id_t mode);

/**
 * @brief Записать один параметр по смещению в структуре
 *
 * Универсальная функция для обновления настроек по команде RS485 (SET_PARAM).
 * Обновляет только RAM-копию. Для сохранения в EEPROM — вызвать save().
 *
 * @param offset Смещение поля в settings_t (offsetof)
 * @param data   Указатель на данные
 * @param size   Размер поля (1, 2 или 4 байта)
 * @return 0 = OK, 1 = offset+size выходит за границы структуры
 */
uint8_t cfg_settings_set_field(uint16_t offset, const void *data, uint8_t size);

/**
 * @brief Получить размер структуры настроек (для проверки и телеметрии)
 */
uint16_t cfg_settings_get_size(void);

/**
 * @brief Проверка: были ли настройки загружены из EEPROM (или defaults)
 * @return 1 если загружены из EEPROM, 0 если defaults
 */
uint8_t cfg_settings_is_loaded_from_eeprom(void);

/**
 * @brief Откуда взяты действующие настройки (телеметрия v4)
 *
 * Причин взять умолчания несколько, и у того, у кого пропала
 * калибровка, это разные ответы: чистая память, повреждённый блок,
 * незнакомая версия, нарушенная связь полей, команда сброса.
 * Значение выставляют cfg_settings_init() и cfg_settings_reset_defaults().
 */
typedef enum {
    SETTINGS_SRC_BLANK        = 0, /**< В EEPROM нет образца: чистая память или чужие данные */
    SETTINGS_SRC_LOADED       = 1, /**< Блок нынешней версии принят */
    SETTINGS_SRC_MIGRATED     = 2, /**< Блок прежней версии перенесён, новые поля — умолчания */
    SETTINGS_SRC_BAD_CRC      = 3, /**< CRC не сошлась: блок повреждён, взяты умолчания */
    SETTINGS_SRC_BAD_VERSION  = 4, /**< Версия незнакома (новее прошивки), взяты умолчания */
    SETTINGS_SRC_BAD_RELATION = 5, /**< Нарушена связь полей: блок заменён умолчаниями целиком */
    SETTINGS_SRC_RESET        = 6  /**< Команда RESET_DEFAULTS */
} settings_source_t;

/** Смещение «поля нет»: у settings_t такого смещения не бывает */
#define CFG_SETTINGS_NO_FIELD   0xFFFFu

/** @return откуда взяты действующие настройки */
settings_source_t cfg_settings_source(void);

/**
 * @brief Сколько полей принятого блока заменено умолчаниями
 *
 * Поле, которое нынешний реестр не пускает (вне границ, ADR-0035),
 * получает умолчание, остальной блок принимается. Поля новее блока
 * (миграция) и блок, отброшенный целиком, сюда не входят.
 * @return число полей, не больше 255
 */
uint8_t cfg_settings_repaired_count(void);

/**
 * @brief Первое заменённое поле
 * @return смещение в settings_t, как в SET_PARAM; CFG_SETTINGS_NO_FIELD — замен не было
 */
uint16_t cfg_settings_repaired_first(void);
