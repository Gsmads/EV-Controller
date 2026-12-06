/**
 * @file EV_Controller.ino
 * @brief Главный скетч контроллера детского электромобиля
 *
 * АРХИТЕКТУРА УПРАВЛЕНИЯ (v2 — layered pedals):
 *
 *   physical_gas (ADC) ─┐
 *                       ├─> combinator() ─> effective_gas ──┐
 *   uart_gas (cmd)     ─┘                                    │
 *                                                            ├─> супервизор ─> ramp ─> motor
 *   physical_brake (ADC)─┐                                   │
 *                        ├─> combinator() ─> effective_brake┘
 *   uart_brake (cmd)    ─┘
 *
 * Никакой бинарной "control_source" — физические педали ВСЕГДА live.
 * UART просто накладывается сверху через комбинатор (по умолчанию MAX).
 * Watchdog svc_pedals: если UART-команд нет uart_pedal_timeout_ms — сброс в 0.
 * Ехать или нет, решает супервизор svc_safety: блокировка старта и защёлка
 * E-STOP (ADR-0029, ADR-0030). Такт управления — app_control.
 *
 * Задачи планировщика:
 *   10  мс (100 Гц): app_control_step — протокол, педали, супервизор, рампа, выходы
 *   100 мс (10 Гц):  скорость колёс + бинарная телеметрия
 *   200 мс (5 Гц):   текстовая телеметрия (Serial Monitor)
 *
 * @version 2.0.0 (MVP-1 + Layered Pedals + Protocol)
 */

#include <stddef.h>        /* NULL: раньше приходил из Arduino.h */

#include "cfg_board.h"
#include "hal_gpio.h"
#include "hal_adc.h"
#include "hal_pwm.h"
#include "hal_system.h"
#include "hal_nvm.h"
#include "hal_uart.h"
#include "hal_encoder.h"
#include "hal_i2c.h"
#include "drv_pca9535.h"
#include "svc_mode.h"
#include "cfg_settings.h"
#include "util_math.h"
#include "util_crc.h"
#include "svc_pedals.h"
#include "svc_ramp.h"
#include "svc_motor.h"
#include "svc_speed.h"
#include "app_main.h"
#include "app_debug.h"
#include "app_protocol.h"
#include "app_control.h"
#include "PRINT.h"
#include "util_rom.h"

/* Частоты вызова у рампы больше нет: по ADR-0037 она шагает по фактически
   прошедшему времени. Интервал — только «не чаще чем»; такт длиннее двух
   интервалов считается опозданием (app_control_late_steps). */
#define CONTROL_INTERVAL_MS APP_CONTROL_PERIOD_MS
/* Частоты вызова у скорости больше нет: по ADR-0023 измерение опирается
   на метки времени импульсов, а не на интервал между вызовами. Такт
   задаёт только свежесть телеметрии. */
#define SPEED_INTERVAL_MS   100
#define DEBUG_INTERVAL_MS   200
/* Сверка PCA9535: сброс микросхемы по питанию возвращает её выводы во
   входы; за 100 мс сверка настраивает её заново (drv_pca9535.h). */
#define PCA9535_INTERVAL_MS 100
/* Опрос рычага P / R / 1 / 2: позиция принимается после двух совпавших
   отсчётов, то есть за 50–100 мс (ADR-0040) */
#define LEVER_INTERVAL_MS   50

/* ====================================================================
 *  Телеметрия
 * ==================================================================== */

/**
 * @brief Собрать пакет телеметрии
 *
 * Одна функция на два пути: периодическая отправка (10 Гц) и ответ
 * на GET_TELEMETRY (app_protocol_set_telemetry_source).
 */
static void fill_telemetry(telemetry_packet_t *t)
{
    /* Педали — раздельно по источникам */
    t->gas_physical   = svc_pedals_get_gas_physical();
    t->gas_uart       = svc_pedals_get_gas_uart();
    t->gas_effective  = svc_pedals_get_gas();
    t->brake_physical = svc_pedals_get_brake_physical();
    t->brake_uart     = svc_pedals_get_brake_uart();
    t->brake_effective= svc_pedals_get_brake();

    /* PWM: цель — та, что решил супервизор, а не педаль */
    t->target_pwm   = app_control_get_target();
    t->current_pwm  = svc_ramp_get_current();
    t->pwm_freq_hz  = svc_motor_get_frequency();

    /* Скорость */
    t->speed_rpm_l   = svc_speed_get_rpm(SPEED_WHEEL_LEFT);
    t->speed_rpm_r   = svc_speed_get_rpm(SPEED_WHEEL_RIGHT);
    t->speed_kmh_x10 = svc_speed_get_kmh_x10();

    /* Токи — заглушка до защиты по току (заход 3) */
    t->current_ma_l = 0;
    t->current_ma_r = 0;

    /* Статус. Режим — Eco: автомата режимов ещё нет, и машина едет
       именно по этому профилю (app_control_init). */
    t->drive_mode        = svc_mode_reported();   /* режим от рычага (ADR-0040) */
    t->uart_active_flags = svc_pedals_get_uart_active_flags();
    t->faults            = app_control_get_faults();
    t->uptime_ms         = hal_system_millis();
}

/* ====================================================================
 *  Задача: скорость + бинарная телеметрия (10 Гц)
 * ==================================================================== */

static void task_speed_telemetry(void)
{
    svc_speed_update();

    telemetry_packet_t t;
    fill_telemetry(&t);
    app_protocol_send_telemetry(&t);
}

/* ====================================================================
 *  Задача: текстовая телеметрия для Serial Monitor (5 Гц)
 *  Срабатывает реже, чтобы не мешать бинарной телеметрии.
 * ==================================================================== */

static void task_debug(void)
{
    app_debug_telemetry(
        svc_pedals_get_gas(),
        svc_pedals_get_brake(),
        app_control_get_target(),
        svc_ramp_get_current(),
        svc_motor_get_frequency());
}

/* ====================================================================
 *  Задача: сверка PCA9535 (10 Гц)
 *
 *  Политики реле пока нет — её решает владелец (развилка 3 PR #39), и
 *  все реле заданы выключенными. Сверка держит микросхему настроенной:
 *  после сброса по питанию (AUDIT H-9) она настраивается заново в
 *  безопасном порядке. Отказы считаются и уйдут в телеметрию v4.
 * ==================================================================== */

static void task_pca9535(void)
{
    (void)drv_pca9535_check();
}

/* ====================================================================
 *  Задача: опрос рычага (20 Гц)
 *
 *  Непрочитанные входы не выдаются за «ничего не выбрано»: автомат
 *  режимов получает признак отказа и через 0,3 с переходит в P.
 * ==================================================================== */

static void task_lever(void)
{
    uint8_t bits = 0xFF;
    uint8_t ok = (drv_pca9535_read_inputs(&bits) == HAL_I2C_OK) ? 1 : 0;
    svc_mode_lever_sample(bits, ok);
}

/* ====================================================================
 *  Задача: сброс аппаратного watchdog (ADR-0022)
 *
 *  Задача существует только при WATCHDOG_ENABLED = 1. Смысл именно в
 *  том, что её выполняет планировщик: если зависнет любая задача,
 *  планировщик до этой не дойдёт, сброса не будет и MCU перезагрузится.
 *  Сброс из loop() в обход планировщика такой гарантии не даёт.
 * ==================================================================== */

#if WATCHDOG_ENABLED
static void task_watchdog(void)
{
    hal_system_wdt_reset();
}
#endif

/* ====================================================================
 *  SETUP / LOOP
 * ==================================================================== */

void setup()
{
    /* Первым делом — безопасные выходы: ШИМ-выводы в нулевом газе, в 595
       шаблон «оба драйвера в STOP». До этой строки выводы в Hi-Z, а на
       нынешней плате это полный газ (AUDIT H-1, ADR-0028). Настройки ещё
       не прочитаны и не нужны. */
    svc_motor_safe_init();

    hal_system_init();

    /* Настройки читаются ДО порта: в них лежит скорость обмена (ADR-0019),
       а EEPROM от порта не зависит. Обратный порядок означал бы, что порт
       открывается на одной скорости, а настройки требуют другой. */
    cfg_settings_init();

    const settings_t *cfg = cfg_settings_get();
    uint32_t baud = cfg_settings_baud_from_code(cfg->uart_baud_code);
    if (baud == 0) {
        /* Код вне таблицы. Сообщить об этом некуда — порта ещё нет, —
           поэтому берём умолчание ADR-0015 и едем дальше. Случай возможен
           только при совпадении CRC на испорченных данных. */
        baud = UART_BAUD_DEFAULT;
    }
    hal_uart_init(baud);
    hal_uart_set_tx_policy((hal_uart_tx_policy_t)cfg->uart_tx_policy);

    hal_adc_init();

    /* Привязка сигналов к каналам АЦП (ADR-0020). Делается здесь, а не
       внутри HAL: номера приходят из настроек, и читает настройки тот,
       кто их знает. Сервисы после этого работают с именами сигналов.
       Порядок важен — привязка обязана быть до первого чтения, иначе
       сигнал считается непривязанным и даёт 0 со счётчиком. */
    hal_adc_bind(ANALOG_PEDAL_GAS,      cfg->adc_ch_pedal_gas);
    hal_adc_bind(ANALOG_PEDAL_BRAKE,    cfg->adc_ch_pedal_brake);
    hal_adc_bind(ANALOG_CURRENT_RIGHT,  cfg->adc_ch_current_right);
    hal_adc_bind(ANALOG_CURRENT_LEFT,   cfg->adc_ch_current_left);
    hal_adc_bind(ANALOG_STEERING_POS,   cfg->adc_ch_steering_pos);

    /* Расширитель портов: сначала нули в регистр выходов, потом
       направление — ни одно реле не щёлкает при настройке. Если
       микросхемы нет, вызов вернёт отказ за доли миллисекунды: ожидания
       на шине ограничены (hal_i2c.h). */
    hal_i2c_init();
    (void)drv_pca9535_init();

    svc_motor_init();
    svc_pedals_init();
    svc_speed_init();  /* инициализирует hal_encoder ISR */
    svc_ramp_init();
    app_protocol_init();
    app_protocol_set_telemetry_source(fill_telemetry);
    app_control_init();         /* супервизор: LOCKED до отпускания газа */

    app_scheduler_init();
    app_scheduler_add(app_control_step,     CONTROL_INTERVAL_MS);
    app_scheduler_add(task_speed_telemetry, SPEED_INTERVAL_MS);
    app_scheduler_add(task_debug,           DEBUG_INTERVAL_MS);
    app_scheduler_add(task_pca9535,         PCA9535_INTERVAL_MS);
    app_scheduler_add(task_lever,           LEVER_INTERVAL_MS);

#if WATCHDOG_ENABLED
    /* Watchdog включается ПОСЛЕ всей инициализации: EEPROM, АЦП и порт
       настраиваются один раз и укладываются в такт, но считать их время
       заранее незачем - до этой строки watchdog просто не работает.
       Первый сброс делается сразу, чтобы отсчёт начался с нуля. */
    hal_system_wdt_enable();
    hal_system_wdt_reset();
    app_scheduler_add(task_watchdog, WATCHDOG_KICK_INTERVAL_MS);
#endif

    app_debug_init();
    app_debug_msg_P(UTIL_ROM_STR("Protocol v2: layered pedals"));
}

void loop()
{
    app_scheduler_run();
}

/* ====================================================================
 *  Точка входа
 *
 *  main() свой при любой сборке, и прятать его под #ifndef ARDUINO нельзя.
 *  Иначе Arduino IDE берёт main() из ядра, тот тянет init() из wiring.c,
 *  а wiring.c приносит свой обработчик Timer0. Обработчик Timer0 уже есть
 *  в HAL (системный тик), и компоновка падает с «multiple definition of
 *  __vector_16» (AUDIT DOC-1).
 *
 *  Со своим main() компоновщику не нужен ни один объект из ядра: IDE
 *  собирает тот же бинарник, что и Makefile (ADR-0025). init() ядра не
 *  вызывается и не нужен — HAL настраивает всё сам.
 * ==================================================================== */

int main(void)
{
    setup();
    for (;;) {
        loop();
    }
}
