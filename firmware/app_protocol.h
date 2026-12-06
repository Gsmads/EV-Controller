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
 * @version 3.0.0
 */
#pragma once
#include <stdint.h>

/* ====================================================================
 *  Константы
 * ==================================================================== */

#define PROTO_DELIMITER     0x00
#define PROTO_MAX_PAYLOAD   60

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

#define CMD_SET_PARAM          0x10    /* u16 offset + u8 size + data */
#define CMD_SAVE_SETTINGS      0x11    /* —: сохранить в EEPROM */
#define CMD_RESET_DEFAULTS     0x12    /* —: сброс к заводским */
#define CMD_RESET_ODOMETER     0x13    /* —: сброс одометра */

#define CMD_GET_TELEMETRY      0x20    /* —: запрос одного пакета */
#define CMD_SET_TELEM_RATE     0x21    /* uint8: авто-телеметрия (0=off, 1–50 Гц) */
#define CMD_BENCH_OUTPUTS      0x30    /* uint8: биты 595 вручную; без данных — выключить (ADR-0028) */
#define CMD_PING               0xFE    /* —: keepalive */

/* --- Ответы Controller → Host --- */
#define RSP_ACK             0x80
#define RSP_NACK            0x81
#define RSP_TELEMETRY       0x82
#define RSP_PONG            0x83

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

/* ====================================================================
 *  Структура телеметрии (расширенная v2)
 *
 *  Размер: 36 байт
 * ==================================================================== */

typedef struct __attribute__((packed)) {
    /* Педали — раздельно по источникам */
    uint16_t gas_physical;       /* Физическая педаль газа (АЦП), 0–1023 */
    uint16_t gas_uart;           /* Виртуальный газ (UART), 0–1023 */
    uint16_t gas_effective;      /* После комбинатора, 0–1023 */
    uint16_t brake_physical;
    uint16_t brake_uart;
    uint16_t brake_effective;

    /* PWM */
    uint16_t target_pwm;         /* Целевой PWM (0–1023) */
    uint16_t current_pwm;        /* Текущий PWM после рампы (0–1023) */
    uint16_t pwm_freq_hz;        /* Частота ШИМ */

    /* Скорость */
    uint16_t speed_rpm_l;        /* RPM левого колеса */
    uint16_t speed_rpm_r;        /* RPM правого колеса */
    uint16_t speed_kmh_x10;      /* км/ч × 10 (XX.X) */

    /* Токи (заглушка до MVP-3) */
    uint16_t current_ma_l;
    uint16_t current_ma_r;

    /* Статус */
    uint8_t  drive_mode;         /* drive_mode_id_t */
    uint8_t  uart_active_flags;  /* bit 0: gas_uart>0, bit 1: brake_uart>0 */
    uint16_t faults;             /* Биты: 0x0001 E-STOP защёлкнут,
                                    0x0002 ждём отпускания газа (блокировка
                                    старта), 0x0004 выходы в режиме стенда.
                                    См. svc_safety.h, app_control.h */
    uint32_t uptime_ms;          /* Время работы */
} telemetry_packet_t;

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
 * должно быть видно (CLAUDE.md §7).
 *
 * Пока доступен только изнутри прошивки: вывод его в телеметрию — это
 * правка формата пакета и идёт вместе с остальными счётчиками.
 */
uint16_t app_protocol_bad_frames(void);

/**
 * @brief Обработка входящих байтов (вызывать 100 Гц)
 * Неблокирующий: до 16 байт за вызов.
 */
void app_protocol_update(void);

/** Отправить пакет телеметрии */
void app_protocol_send_telemetry(const telemetry_packet_t *telem);
