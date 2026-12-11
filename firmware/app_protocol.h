/**
 * @file app_protocol.h
 * @brief Бинарный протокол управления (UART / RS485)
 *
 * Формат кадра (v3, ADR-0024):
 *   [ COBS( CMD | PAYLOAD... | CRC16_L | CRC16_H ) ] [ 0x00 ]
 *
 *   CMD:     идентификатор команды
 *   PAYLOAD: 0..60 байт
 *   CRC16:   CRC16-CCITT по CMD + PAYLOAD, little-endian
 *   0x00:    разделитель кадров
 *
 * Байта синхронизации и поля длины больше нет. Кодирование COBS
 * гарантирует, что 0x00 не встретится внутри кадра ни при каких данных,
 * поэтому разделитель однозначен, а длина кадра следует из его границ.
 *
 * Что это даёт: приёмник, потерявший часть потока, восстанавливается на
 * ближайшем 0x00 — без угадывания и без таймаутов. Прежний протокол
 * искал начало по байту 0xAA, который в данных встречается свободно,
 * и терял следующий кадр после каждого оборванного (дефект T-4).
 *
 * МОДЕЛЬ УПРАВЛЕНИЯ (v2 — layered pedals):
 *   svc_pedals хранит physical (АЦП) И uart (виртуальные) значения.
 *   Комбинатор (cfg_settings.gas/brake_combinator) объединяет их.
 *   По умолчанию MAX → родитель может «доложить» поверх ребёнка.
 *
 *   SET_GAS_VIRTUAL / SET_BRAKE_VIRTUAL — основные команды управления.
 *   Watchdog: если команда не приходит uart_pedal_timeout_ms (200мс) —
 *   виртуальная педаль сбрасывается в 0 автоматически.
 *
 * @version 5.3.0
 */
#pragma once
#include <stdint.h>

/* ====================================================================
 *  Константы
 * ==================================================================== */

#define PROTO_DELIMITER     0x00
#define PROTO_MAX_PAYLOAD   60

/** Старшая версия протокола: первый байт кадра телеметрии. Мост и ESP32
    сверяют его и не разбирают кадр другой версии (PROTOCOL.md). */
#define PROTO_VERSION_MAJOR 5

/* Пакет до кодирования: команда, полезная нагрузка, CRC */
#define PROTO_MAX_PACKET    (1 + PROTO_MAX_PAYLOAD + 2)   /* 63 */
/* COBS добавляет один байт на кадр и ещё по одному на каждые полные
   254 байта данных. 63 байта в 254 укладываются, значит ровно +1. */
#define PROTO_MAX_ENCODED   (PROTO_MAX_PACKET + 1)        /* 64 */
/* В линию уходит закодированный пакет плюс разделитель */
/* Кадр в линии: ведущий 0x00, COBS, замыкающий 0x00 (ADR-0024, ADR-0032) */
#define PROTO_MAX_FRAME     (PROTO_MAX_ENCODED + 2)       /* 66 */

/* --- Команды Host → Controller --- */
#define CMD_SET_GAS_VIRTUAL    0x01    /* uint16: виртуальный газ 0–1023 */
#define CMD_SET_BRAKE_VIRTUAL  0x02    /* uint16: виртуальный тормоз 0–1023 */
#define CMD_SET_MODE           0x03    /* uint8:  drive_mode_id_t */
#define CMD_EMERGENCY_STOP     0x04    /* —: мягкая аварийная остановка */
#define CMD_RELEASE_CTRL       0x05    /* —: сбросить обе UART-педали в 0 */
#define CMD_ESTOP_RELEASE      0x06    /* —: снять защёлку E-STOP (ADR-0029) */
#define CMD_LINK_STATUS        0x07    /* uint8 флаги: пульт на связи, бит 0 — телефон подключён (ADR-0006) */
#define CMD_UNLOCK             0x08    /* —: разрешить запуск (ADR-0048); пароль проверяет пульт */
#define CMD_LOCK               0x09    /* —: запретить запуск, только на стоянке (ADR-0048) */

#define CMD_SET_PARAM          0x10    /* u16 offset + u8 size + data */
#define CMD_SAVE_SETTINGS      0x11    /* —: сохранить в EEPROM */
#define CMD_RESET_DEFAULTS     0x12    /* —: сброс к заводским */
#define CMD_RESET_ODOMETER     0x13    /* —: сброс одометра */
#define CMD_GET_PARAM          0x14    /* u16 номер поля реестра → RSP_PARAM */

#define CMD_GET_TELEMETRY      0x20    /* —: запрос одного пакета */
#define CMD_SET_TELEM_RATE     0x21    /* uint8: авто-телеметрия (0=off, 1–50 Гц) */
#define CMD_BENCH_OUTPUTS      0x30    /* uint8: биты 595 вручную; без данных — выключить (ADR-0028) */
#define CMD_PING               0xFE    /* —: keepalive */

/* --- Ответы Controller → Host --- */
#define RSP_ACK             0x80
#define RSP_NACK            0x81
#define RSP_TELEMETRY       0x82
#define RSP_PONG            0x83
/**
 * Поле реестра настроек (ответ на CMD_GET_PARAM, протокол 4.1.0):
 *   u16 номер, u16 всего полей, u16 id, u16 смещение в settings_t,
 *   u8 тип (param_type_t), u8 флаги (param_flag_t),
 *   i32 min, i32 max, i32 текущее значение,
 *   u8 длина имени, имя (ASCII, без нуля): «pedal_gas_min», «eco.decel_rate».
 * 23 байта и имя. Веб строит вкладку настроек из этих ответов
 * (решение владельца 09.12.2026, ADR-0042).
 */
#define RSP_PARAM           0x84
#define RSP_PARAM_HEAD      23

/* --- Коды ошибок --- */
#define ERR_UNKNOWN_CMD     0x01
#define ERR_BAD_PAYLOAD     0x02
#define ERR_BAD_MODE        0x03
#define ERR_PARAM_RANGE     0x04
/** Команда известна, но не исполняется: функции ещё нет. Отвечать ACK
    на невыполненное действие запрещено (CLAUDE.md §7), веб показывает
    этот отказ человеку. */
#define ERR_NOT_IMPLEMENTED 0x05
/** Команда допустима только на стоянке: ШИМ ноль и колёса стоят по
    датчикам скорости; если датчики молчат — не раньше SAFETY_COAST_MS
    (10 с) после остановки ШИМ (svc_safety_is_standstill). Сброс к
    заводским меняет калибровку педалей (AUDIT S-12); SAVE оставлен
    на стоянке по ADR-0030, хотя запись теперь фоновая (ADR-0034). Стенд отвечает этим кодом, когда E-STOP уже
    защёлкнут, но машина ещё не встала. */
#define ERR_NOT_STOPPED     0x06
/** Газ нажат: снятие E-STOP сдвинуло бы машину (ADR-0029) */
#define ERR_GAS_PRESSED     0x07
/** Команда стенда допустима только при защёлкнутом E-STOP (ADR-0028) */
#define ERR_NEED_ESTOP      0x08
/** EEPROM не приняла запись: ячейка не держит значение (износ). Новые
    значения не сохранены, до выключения действуют настройки в ОЗУ; после
    перезапуска — прежний блок или умолчания, смотря какие байты успели
    записаться (cfg_settings_save_failed, AUDIT S-9). */
#define ERR_SAVE_FAILED     0x09

/* ====================================================================
 *  Структура телеметрии v5 (протокол 5.3.0)
 *
 *  Размер: 60 байт — ровно PROTO_MAX_PAYLOAD: следующее поле в этот кадр
 *  уже не войдёт (ADR-0053). Порядок и смысл полей обязаны совпадать
 *  с таблицей docs/PROTOCOL.md и с разбором в tools/gui/server.py. Новое
 *  поле дописывается в конец; перестановка или смена смысла — новая
 *  старшая версия.
 * ==================================================================== */

/** Кадр 5.0–5.2: 57 байт, без полей руля. Мост и ESP32 принимают и его,
    поля руля тогда — «нет в кадре» (ADR-0053). */
#define TLM_V5_MIN_SIZE  57

typedef struct __attribute__((packed)) {
    uint8_t  proto_major;        /*  0: PROTO_VERSION_MAJOR */
    uint8_t  drive_mode;         /*  1: drive_mode_id_t от рычага; P — Neutral (ADR-0040) */

    /* Педали — раздельно по источникам, 0–1023 */
    uint16_t gas_physical;       /*  2: физическая педаль газа (АЦП) */
    uint16_t gas_uart;           /*  4: виртуальный газ (UART) */
    uint16_t gas_effective;      /*  6: после комбинатора */
    uint16_t brake_physical;     /*  8 */
    uint16_t brake_uart;         /* 10 */
    uint16_t brake_effective;    /* 12 */

    /* ШИМ */
    uint16_t target_pwm;         /* 14: цель, решённая супервизором, 0–1023 */
    uint16_t current_pwm;        /* 16: после рампы, 0–1023 */
    uint16_t pwm_freq_hz;        /* 18: настоящая частота таймера */

    /* Скорость: 0 при колесе без данных — смотреть состояние в sensors */
    uint16_t speed_rpm_l;        /* 20 */
    uint16_t speed_rpm_r;        /* 22 */
    uint16_t speed_kmh_x10;      /* 24 */

    /* Токи (ADR-0043): мА со знаком, среднее за период кадра;
       TLM_CURRENT_NO_DATA — нет данных, бит «не меньше» — в sensors */
    int16_t  current_ma_l;       /* 26 */
    int16_t  current_ma_r;       /* 28 */

    uint16_t faults;             /* 30: SAFETY_FAULT_*, CONTROL_FAULT_* */
    uint32_t uptime_ms;          /* 32 */

    /* Состояние целиком (TLM_STATE_*, TLM_LEVER_*, TLM_SENSORS_*) */
    uint8_t  state;              /* 36: супервизор, стоянка, выходы, реле, направление */
    uint8_t  lever_link;         /* 37: рычаг, пульт, телефон */
    uint8_t  sensors;            /* 38: колёса, связь с PCA9535, край канала тока */
    uint8_t  panel_inputs;       /* 39: входы порта 1 PCA9535 как прочитаны */
    uint8_t  reset_cause;        /* 40: HAL_RESET_* */
    uint8_t  settings_source;    /* 41: settings_source_t и число заменённых полей */
    uint16_t settings_repaired;  /* 42: смещение первого заменённого поля; 0xFFFF — нет */

    /* Счётчики с включения */
    uint16_t rx_bad_frames;      /* 44: кадры, отброшенные при разборе */
    uint16_t tx_dropped;         /* 46: кадры, не влезшие в буфер передачи */
    uint16_t late_steps;         /* 48: такты управления длиннее 20 мс */
    uint16_t pca9535_faults;     /* 50: неудачные обмены с PCA9535 */
    uint16_t pulses_l;           /* 52: импульсы левого колеса, по модулю 65536 */
    uint16_t pulses_r;           /* 54: импульсы правого колеса */
    uint8_t  longest_step_ms;    /* 56: самый длинный такт, 255 — и длиннее */

    /* Датчики руля (5.3.0, ADR-0053): только измерение, машина по ним
       ничего не решает */
    int16_t  steer_force;        /* 57: отсчёт HX711 / 256 с округлением вниз;
                                        TLM_STEER_NO_DATA — нет данных */
    uint8_t  steer_pos;          /* 59: АЦП положения руля / 4, 0–255 */
} telemetry_packet_t;

/** Ток мотора неизвестен: ноль датчика не замерен или вне окна — датчика
    нет, он не привязан к каналу или неисправен. Ноль был бы неотличим от
    «мотор не потребляет» (CLAUDE.md §7, AUDIT T-12). Настоящий ток по
    модулю не больше 28 А (svc_current.cpp), с меткой не совпадает. */
#define TLM_CURRENT_NO_DATA      ((int16_t)(-32767 - 1))

/** Усилие на руле неизвестно: свежего годного отсчёта HX711 нет дольше
    SVC_STEER_STALE_MS или линия DOUT залипла — модуля нет, он без питания
    или неисправен. Ноль был бы неотличим от «руль отпущен» (CLAUDE.md §7).
    Нижний край шкалы HX711 даёт −32768 и прижимается к −32767. */
#define TLM_STEER_NO_DATA        ((int16_t)(-32767 - 1))

/* Поле state */
#define TLM_STATE_SAFETY_MASK    0x03u  /**< safety_state_t: 0 LOCKED, 1 DRIVE, 2 ESTOP, 3 START_LOCK (5.2.0) */
#define TLM_STATE_STANDSTILL     0x04u  /**< стоянка (svc_safety_is_standstill) */
#define TLM_STATE_OUTPUTS_ON     0x08u  /**< драйверы колёс разрешены (MOTOR_OUT_DRIVE) */
#define TLM_STATE_MOTOR_POWER    0x10u  /**< реле питания моторов включены (ADR-0039) */
#define TLM_STATE_REVERSE        0x20u  /**< защёлкнуто направление «назад» */
#define TLM_STATE_DIR_HOLD       0x40u  /**< цель ноль: пауза смены направления (ADR-0040) */
#define TLM_STATE_SAVING         0x80u  /**< идёт фоновая запись настроек (ADR-0034) */

/* Поле lever_link */
#define TLM_LEVER_MASK           0x07u  /**< lever_pos_t */
#define TLM_LINK_SHIFT           3      /**< link_peer_t: 0 не было, 1 на связи, 2 замолчал */
#define TLM_LINK_MASK            0x18u
#define TLM_LINK_REMOTE          0x20u  /**< к пульту подключён телефон (LINK_STATUS бит 0) */

/* Поле sensors */
#define TLM_SENSORS_WHEEL_L_MASK 0x03u  /**< speed_state_t левого колеса */
#define TLM_SENSORS_WHEEL_R_SHIFT 2     /**< speed_state_t правого колеса */
#define TLM_SENSORS_WHEEL_R_MASK 0x0Cu
#define TLM_SENSORS_PCA_SHIFT    4      /**< pca9535_link_t */
#define TLM_SENSORS_PCA_MASK     0x30u
/** Ток мотора за кадр — нижняя оценка: хоть один замер вышел за линейный
    участок канала, и настоящий ток по модулю не меньше (ADR-0043) */
#define TLM_SENSORS_CURRENT_L_AT_LEAST 0x40u
#define TLM_SENSORS_CURRENT_R_AT_LEAST 0x80u

/* Поле settings_source */
#define TLM_SETTINGS_SRC_MASK    0x0Fu  /**< settings_source_t */
#define TLM_SETTINGS_FIXED_SHIFT 4      /**< сколько полей заменено, 15 — и больше */

/* ====================================================================
 *  API
 * ==================================================================== */

/** Инициализация парсера */
void app_protocol_init(void);

/** Кто собирает телеметрию: заполняет пакет целиком */
typedef void (*app_protocol_telemetry_fn)(telemetry_packet_t *t);

/**
 * @brief Указать, откуда брать телеметрию для ответа на GET_TELEMETRY
 *
 * Телеметрию собирает слой приложения из многих сервисов; протокол
 * только отправляет. Без источника GET_TELEMETRY получает NACK
 * «не реализовано». По контракту с ESP32 на полудуплексной линии
 * телеметрию опрашивают именно этой командой (ESP32_CONTRACT.md §4).
 */
void app_protocol_set_telemetry_source(app_protocol_telemetry_fn fn);

/**
 * @brief Сколько кадров отброшено при разборе
 *
 * Считаются все причины: не раскодировался COBS, кадр короче минимума,
 * не сошлась CRC, единица обмена длиннее максимального кадра. Счётчик
 * не обнуляется — растущее значение означает проблему на линии, и это
 * должно быть видно (CLAUDE.md §7). В телеметрии v4 — rx_bad_frames.
 */
uint16_t app_protocol_bad_frames(void);

/**
 * @brief Сколько кадров протокола не влезло в кольцо передачи
 *
 * Только кадры: телеметрия, ответы. Счётчик HAL (hal_uart_tx_dropped)
 * считает отвергнутые блоки, а отладочный текст пишется по байту, и
 * заставка при старте, не влезшая в кольцо, выглядела бы потерей кадров.
 * Замирает на 65535. В телеметрии v4 — tx_dropped.
 */
uint16_t app_protocol_tx_dropped(void);

/**
 * @brief Обработка входящих байтов (вызывать 100 Гц)
 * Неблокирующий: до 16 байт за вызов.
 */
void app_protocol_update(void);

/** Отправить пакет телеметрии */
void app_protocol_send_telemetry(const telemetry_packet_t *telem);
