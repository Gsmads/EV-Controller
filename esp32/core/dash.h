/**
 * @file dash.h
 * @brief Что показывает круглый дисплей (ADR-0054): экран, режим, скорость, значки
 *
 * Модуль решает только «что показать» — по снимку состояния ESP32 и
 * последней телеметрии Nano. Как рисовать, решает оболочка
 * (esp32/main/display.cpp), поэтому правила проверяются на компьютере
 * (esp32/tests/test_dash.cpp).
 *
 * Правила:
 *   - дисплей только показывает: команд не шлёт и на езду не влияет;
 *   - неизвестное — отдельное состояние: «—» и «нет связи», а не ноль
 *     (CLAUDE.md §7). Устаревшая телеметрия (Nano замолчала) не
 *     показывается вовсе;
 *   - порядок важности: E-STOP → запуск не разрешён → «отпусти газ» →
 *     стоянка → езда; до них — нет связи и другая версия протокола;
 *   - показывается только включённое: поворотник, фара, телефон.
 *
 * Время — параметром now_ms: модуль не знает часов и проверяется на
 * компьютере.
 */
#pragma once
#include <stdint.h>

#define DASH_BOOT_MS     3000u  /**< столько после включения ждём первого пакета Nano, дальше — «нет связи» */
#define DASH_SCALE_KMH   99u    /**< верх шкалы скорости: с запасом для проверки моторов (владелец 19.12.2026) */
#define DASH_TEXT_MAX    40u    /**< байт UTF-8 на строку вместе с нулём */

/* Значения из прошивки Nano — копии: ядро ESP32 не тянет её заголовки.
   Совпадение с оригиналами проверяет test_dash. */
#define DASH_LEVER_P         0u       /**< lever_pos_t LEVER_P (svc_mode.h) */
#define DASH_LEVER_R         1u
#define DASH_LEVER_F1        2u
#define DASH_LEVER_F2        3u
#define DASH_LEVER_MULTI     5u       /**< замкнуто больше одной позиции */
#define DASH_LEVER_UNKNOWN   6u       /**< входы не прочитаны */
#define DASH_LEVER_CONFIG    7u       /**< входы рычага настроены неверно (ADR-0057) */
#define DASH_SPEED_NO_DATA   0u       /**< speed_state_t SPEED_NO_DATA (svc_speed.h) */
#define DASH_SAFETY_LOCKED   0u       /**< safety_state_t (svc_safety.h) */
#define DASH_SAFETY_DRIVE    1u
#define DASH_SAFETY_ESTOP    2u
#define DASH_SAFETY_START_LOCK 3u
#define DASH_FAULT_ESTOP     0x0001u  /**< SAFETY_FAULT_ESTOP */
#define DASH_FAULT_BENCH     0x0004u  /**< CONTROL_FAULT_BENCH (app_control.h) */
#define DASH_MODE_LOCKED     0u       /**< drive_mode_id_t (cfg_settings.h) */
#define DASH_MODE_NEUTRAL    1u
#define DASH_MODE_HANDBRAKE  2u
#define DASH_MODE_ECO        3u
#define DASH_MODE_NORMAL     4u
#define DASH_MODE_SPORT      5u
#define DASH_MODE_REVERSE    6u
#define DASH_MODE_PARENT     7u
#define DASH_MODE_FAILSAFE   8u

/** Экран целиком */
typedef enum {
    DASH_SCREEN_BOOT = 0,      /**< включение: ждём Nano */
    DASH_SCREEN_NO_LINK,       /**< Nano молчит или телеметрии нет */
    DASH_SCREEN_OTHER_VERSION, /**< телеметрия другой версии протокола */
    DASH_SCREEN_ESTOP,         /**< E-STOP защёлкнут */
    DASH_SCREEN_START_LOCK,    /**< запуск не разрешён (ADR-0048) */
    DASH_SCREEN_INTERLOCK,     /**< газ нажат, пока старт заблокирован (ADR-0030) */
    DASH_SCREEN_PARK,          /**< рычаг в P, машина стоит */
    DASH_SCREEN_DRIVE          /**< езда: скорость, режим, значки */
} dash_screen_t;

/** Цвет — названием: оттенок выбирает оболочка */
typedef enum {
    DASH_COLOR_DIM = 0,  /**< серый: данных нет */
    DASH_COLOR_PARK,     /**< светло-серый: стоянка, нейтраль */
    DASH_COLOR_ECO,      /**< зелёный */
    DASH_COLOR_NORMAL,   /**< голубой */
    DASH_COLOR_SPORT,    /**< оранжевый */
    DASH_COLOR_REVERSE,  /**< жёлтый: назад */
    DASH_COLOR_PARENT,   /**< фиолетовый: родитель, разрешение запуска */
    DASH_COLOR_READY,    /**< зелёный: готов ехать */
    DASH_COLOR_WARN,     /**< жёлтый: предупреждение */
    DASH_COLOR_ALARM     /**< красный */
} dash_color_t;

/** Снимок состояния для дисплея. Связь, телеметрию и свет собирает задача
    моста, WiFi — задача дисплея. */
typedef struct {
    uint8_t  link;            /**< nano_link_state_t */
    uint8_t  tlm;             /**< nano_tlm_state_t */
    uint8_t  tlm_major;       /**< старшая версия последнего кадра */
    /* Поля телеметрии — только при tlm == NANO_TLM_OK */
    uint8_t  drive_mode;      /**< drive_mode_id_t */
    uint8_t  state;           /**< TLM_STATE_* */
    uint8_t  lever_link;      /**< TLM_LEVER_*, TLM_LINK_* */
    uint8_t  sensors;         /**< TLM_SENSORS_* */
    uint16_t faults;          /**< SAFETY_FAULT_*, CONTROL_FAULT_* */
    uint16_t speed_kmh_x10;
    uint16_t gas_effective;   /**< газ после комбинатора, 0–1023 */
    /* ESP32 */
    uint8_t  lamps;           /**< что горит: биты LIGHT_* (lights.h), поворотники — с фазой мигания */
    uint8_t  head_on;         /**< фара включена */
    uint8_t  remote;          /**< управление держит телефон (LINK_STATUS бит 0) */
    uint8_t  wifi;            /**< 0 — нет сети, 1 — домашняя сеть, 2 — своя точка доступа */
    char     ip[16];          /**< адрес машины в сети; пусто — адреса нет */
} dash_input_t;

/** Что показать */
typedef struct {
    uint8_t  screen;              /**< dash_screen_t */
    char     gear;                /**< подсвеченная позиция рычага: 'P', 'R', '1', '2'; 0 — ни одна */
    uint8_t  accent;              /**< dash_color_t: дуга скорости и позиция рычага */
    uint8_t  speed_known;         /**< 0 — скорость неизвестна: «—» */
    uint16_t speed_x10;           /**< для дуги, км/ч × 10; неизвестна — 0 */
    char     speed_int[8];        /**< целые км/ч или «—» */
    char     speed_frac[4];       /**< «,7»; пусто, если скорость неизвестна или от 100 км/ч */
    char     chip[DASH_TEXT_MAX]; /**< надпись в плашке: «ЭКО», «НЕТ СВЯЗИ»; пусто — плашки нет */
    uint8_t  chip_color;          /**< dash_color_t */
    char     line[DASH_TEXT_MAX]; /**< нижняя строка: адрес, «Nano не отвечает» */
    char     peak[DASH_TEXT_MAX]; /**< стоянка: «макс. 14,2 км/ч»; пусто — с включения не ездили */
    uint8_t  turn_left;           /**< стрелка горит — в такт лампе */
    uint8_t  turn_right;
    uint8_t  head;                /**< значок фары */
    uint8_t  phone;               /**< значок телефона: управление держит телефон */
    uint8_t  wifi;                /**< значок WiFi рядом с адресом */
} dash_view_t;

/** Память модуля между вызовами */
typedef struct {
    uint32_t boot_ms;     /**< когда включились */
    uint8_t  peak_known;  /**< скорость с включения хоть раз была известна */
    uint16_t peak_x10;    /**< наибольшая известная скорость с включения */
} dash_t;

/**
 * @brief Начальное состояние
 * @param d      Память модуля
 * @param now_ms Время включения
 */
void dash_init(dash_t *d, uint32_t now_ms);

/**
 * @brief Что показать сейчас
 *
 * Частота вызова: каждый кадр дисплея (20–30 раз в секунду); чаще телеметрии
 * смысла нет, реже — поворотник мигнёт с опозданием.
 *
 * @param d      Память модуля: наибольшая скорость с включения
 * @param in     Снимок состояния
 * @param now_ms Время
 * @param out    Что показать
 */
void dash_update(dash_t *d, const dash_input_t *in, uint32_t now_ms, dash_view_t *out);
