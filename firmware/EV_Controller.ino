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
 *   10  мс (100 Гц): датчики руля — отсчёт HX711 и АЦП положения (ADR-0053)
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
#include "svc_steer.h"
#include "hal_hx711.h"
#include "app_main.h"
#include "app_debug.h"
#include "app_protocol.h"
#include "app_control.h"
#include "app_telemetry.h"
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
/* Датчики руля (ADR-0053): HX711 выдаёт 10 отсчётов в секунду, после
   перепайки RATE — 80. Опрос каждые 10 мс забирает каждый отсчёт и в
   быстром режиме. */
#define STEER_INTERVAL_MS   10

/* ====================================================================
 *  Задача: скорость + бинарная телеметрия (10 Гц)
 * ==================================================================== */

static void task_speed_telemetry(void)
{
    svc_speed_update();

    telemetry_packet_t t;
    app_telemetry_fill(&t);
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
 *  Реле задаёт svc_power (ADR-0039). Сверка держит микросхему
 *  настроенной: после сброса по питанию (AUDIT H-9) она настраивается
 *  заново в безопасном порядке. Отказы обменов видны в телеметрии v4.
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
 *  Задача: датчики руля (100 Гц)
 *
 *  Только измерение: усилие и положение идут в телеметрию, машина по
 *  ним ничего не решает (ADR-0053).
 * ==================================================================== */

static void task_steer(void)
{
    svc_steer_update();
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
           поэтому берём умолчание (100000, ADR-0056) и едем дальше. Случай
           возможен только при совпадении CRC на испорченных данных. */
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

    /* Тензодатчик руля: SCK в ноль. После сброса MCU вывод висел в
       воздухе, и HX711 мог уснуть; с нулём на SCK он просыпается, и
       первый отсчёт приходит через время установления — около 400 мс
       при 10 отсчётах в секунду (hal_hx711.h) */
    hal_hx711_init();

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
    svc_steer_init();           /* после привязки сигналов АЦП */
    app_protocol_init();
    app_protocol_set_telemetry_source(app_telemetry_fill);
    app_control_init();         /* супервизор: LOCKED до отпускания газа */

    app_scheduler_init();
    app_scheduler_add(app_control_step,     CONTROL_INTERVAL_MS);
    app_scheduler_add(task_speed_telemetry, SPEED_INTERVAL_MS);
    app_scheduler_add(task_debug,           DEBUG_INTERVAL_MS);
    app_scheduler_add(task_pca9535,         PCA9535_INTERVAL_MS);
    app_scheduler_add(task_lever,           LEVER_INTERVAL_MS);
    app_scheduler_add(task_steer,           STEER_INTERVAL_MS);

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
    app_debug_msg_P(UTIL_ROM_STR("Protocol 4.0.0: layered pedals"));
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
