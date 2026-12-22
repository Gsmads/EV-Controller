/**
 * @file test_app_control.c
 * @brief Сквозная цепочка «педаль / команда → супервизор → рампа → выходы»
 *
 * Настоящие app_control, app_protocol, svc_pedals, svc_safety, svc_ramp,
 * svc_motor, drv_hc595, cfg_settings. Подменено только железо: АЦП,
 * UART, таймер, EEPROM, энкодеры, ШИМ и выводы. Выводы 595 моделируются
 * регистром, поэтому проверяется то, что увидит драйвер ZS-X11H: ШИМ
 * и биты STOP/DIR/BRAKE.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/app_control.h"
#include "../firmware/app_protocol.h"
#include "../firmware/svc_pedals.h"
#include "../firmware/svc_ramp.h"
#include "../firmware/svc_motor.h"
#include "../firmware/svc_speed.h"
#include "../firmware/svc_safety.h"
#include "../firmware/cfg_settings.h"
#include "../firmware/cfg_params.h"
#include "../firmware/cfg_board.h"
#include "../firmware/hal_adc.h"
#include "../firmware/hal_pwm.h"
#include "../firmware/hal_gpio.h"
#include "../firmware/hal_encoder.h"
#include "../firmware/util_crc.h"
#include "../firmware/util_cobs.h"
#include "../firmware/hal_i2c.h"
#include "../firmware/drv_pca9535.h"
#include "../firmware/svc_link.h"
#include "../firmware/svc_mode.h"
#include "../firmware/app_telemetry.h"
#include "../firmware/hal_system.h"
#include "../firmware/svc_current.h"
#include "../firmware/svc_steer.h"
#include "../firmware/hal_hx711.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)
#define ASSERT_TRUE(c, msg) ASSERT_EQ(1, (c) ? 1 : 0, msg)

/* ====================================================================
 *  Железо
 * ==================================================================== */

static uint32_t now_ms;
uint32_t hal_system_millis(void) { return now_ms; }
uint32_t hal_system_micros(void) { return now_ms * 1000UL; }

/* ОЗУ, переживающее сброс MCU (.noinit), — ADR-0033 */
static uint8_t retained_value, retained_valid;
uint8_t hal_system_retained_read(uint8_t *v) { if (!retained_valid) return 0; *v = retained_value; return 1; }
void hal_system_retained_write(uint8_t v) { retained_value = v; retained_valid = 1; }
static uint8_t reset_cause_mock;
uint8_t hal_system_reset_cause(void) { return reset_cause_mock; }

static uint16_t adc[ANALOG_SIGNAL_COUNT];
uint16_t hal_adc_read_signal(analog_signal_t s) { return s < ANALOG_SIGNAL_COUNT ? adc[s] : 0; }

/* HX711 (ADR-0053): что вернёт следующий опрос */
static uint8_t hx_next = HX711_NOT_READY;
static int32_t hx_raw = 0;
void    hal_hx711_init(void) {}
uint8_t hal_hx711_take(int32_t *raw) {
    uint8_t r = hx_next;
    if (r == HX711_SAMPLE) *raw = hx_raw;
    hx_next = HX711_NOT_READY;
    return r;
}
uint16_t hal_adc_read(uint8_t c) { (void)c; return 0; }
void     hal_adc_init(void) {}

void     hal_encoder_init(void) {}
/* Датчики скорости: нет данных (не подключены), колёса стоят или едут.
   Раньше мок всегда отвечал «нет данных», и ни один тест не проходил
   через ветку «колёса крутятся» (ревью PR #38). */
enum { ENC_NONE, ENC_STOPPED, ENC_MOVING };
static int enc_mode;
static uint16_t enc_pulses[ENCODER_COUNT];   /* импульсы до следующего снятия */
void     hal_encoder_take(encoder_channel_t c, encoder_sample_t *o) {
    o->pulses = enc_pulses[c]; enc_pulses[c] = 0;
    o->has_period    = (enc_mode != ENC_NONE);
    o->period_us     = 12500;                         /* 15 км/ч, если едет */
    o->last_pulse_us = (enc_mode == ENC_MOVING) ? now_ms * 1000UL : 0;
}
uint16_t hal_encoder_glitch_count(encoder_channel_t c) { (void)c; return 0; }
void     hal_encoder_set_min_period(uint16_t us) { (void)us; }

/* EEPROM: запись байта на AVR идёт 3,3 мс. Счётчик записей за такт
   показывает, не застревает ли такт управления в EEPROM (AUDIT S-9). */
static uint8_t nvm[1024];
static int nvm_writes;
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(b, nvm + a, l); }
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) { memcpy(nvm + a, b, l); nvm_writes += l; } }
uint8_t hal_nvm_read_byte(uint16_t a) { return a < sizeof(nvm) ? nvm[a] : 0xFF; }
void hal_nvm_write_byte(uint16_t a, uint8_t d) { if (a < sizeof(nvm)) { nvm[a] = d; nvm_writes++; } }
uint8_t hal_nvm_ready(void) { return 1; }

/* UART */
static uint8_t  rx[512]; static uint16_t rx_len, rx_pos;
static uint8_t  tx[2048]; static uint16_t tx_len;
int16_t hal_uart_read(void) { return rx_pos < rx_len ? (int16_t)rx[rx_pos++] : -1; }
static uint8_t tx_full;              /* кольцо передачи полно: кадр отвергнут */
uint8_t hal_uart_write_buf(const uint8_t *b, uint8_t n) {
    if (tx_full) return 0;
    for (uint8_t i = 0; i < n && tx_len < sizeof(tx); i++) tx[tx_len++] = b[i];
    return 1;
}
void    hal_uart_write(uint8_t d) { (void)hal_uart_write_buf(&d, 1); }
void    hal_uart_init(uint32_t b) { (void)b; }
uint8_t hal_uart_available(void) { return (uint8_t)(rx_len - rx_pos); }
void    hal_uart_flush_rx(void) { rx_pos = rx_len; }
uint16_t hal_uart_tx_dropped(void) { return 0; }

/* ШИМ: что ушло на драйвер */
static uint16_t pwm_out;
void hal_pwm_init(pwm_timer_id_t t, const pwm_config_t *c) { (void)t; (void)c; pwm_out = 0; }
void hal_pwm_set(pwm_timer_id_t t, pwm_channel_t ch, uint16_t v) { (void)t; (void)ch; (void)v; }
uint16_t hal_pwm_get(pwm_timer_id_t t, pwm_channel_t ch) { (void)t; (void)ch; return pwm_out; }
void hal_pwm_set_both(pwm_timer_id_t t, uint16_t a, uint16_t b) { (void)t; (void)b; pwm_out = a; }
void hal_pwm_reconfigure(pwm_timer_id_t t, const pwm_config_t *c) { (void)t; (void)c; }
uint16_t hal_pwm_calc_top(uint32_t f, pwm_mode_t m, uint8_t p) { (void)f; (void)m; (void)p; return 1023; }
uint16_t hal_pwm_get_frequency(pwm_timer_id_t t) { (void)t; return 7812; }
uint16_t hal_pwm_get_top(pwm_timer_id_t t) { (void)t; return 1023; }

/* Выводы и модель 74HC595 */
/* I2C: модель PCA9535 — регистры и уровни на выводах реле (порт 0).
   Вывод-вход — реле выключено (затвор притянут к земле). */
static uint8_t pca_reg[8];
static uint8_t lever_port = 0xFF;     /* входы порта 1: выбранная позиция — 0 */
static void pca_power_on(void) {
    memset(pca_reg, 0, sizeof(pca_reg));
    pca_reg[PCA9535_REG_OUTPUT0] = 0xFF; pca_reg[PCA9535_REG_OUTPUT1] = 0xFF;
    pca_reg[PCA9535_REG_CONFIG0] = 0xFF; pca_reg[PCA9535_REG_CONFIG1] = 0xFF;
}
/** Поставить рычаг: позиция замыкает свой вход на землю */
static void set_lever(int bit) { lever_port = (uint8_t)(bit < 0 ? 0xFF : ~(1u << bit)); }
static uint8_t relays(void) {
    return (uint8_t)(pca_reg[PCA9535_REG_OUTPUT0] & (uint8_t)~pca_reg[PCA9535_REG_CONFIG0]);
}
void    hal_i2c_init(void) {}
static uint8_t pca_dead;              /* микросхема не отвечает */
uint8_t hal_i2c_write_buf(uint8_t a, uint8_t r, const uint8_t *b, uint8_t n) {
    if (a != PCA9535_ADDR || pca_dead) return HAL_I2C_NACK_ADDR;
    for (uint8_t i = 0; i < n; i++) if (r + i >= 2 && r + i < 8) pca_reg[r + i] = b[i];
    return HAL_I2C_OK;
}
uint8_t hal_i2c_read_buf(uint8_t a, uint8_t r, uint8_t *b, uint8_t n) {
    if (a != PCA9535_ADDR || pca_dead) return HAL_I2C_NACK_ADDR;
    pca_reg[PCA9535_REG_INPUT1] = lever_port;
    for (uint8_t i = 0; i < n; i++) b[i] = pca_reg[(r + i) & 7];
    return HAL_I2C_OK;
}
uint8_t hal_i2c_write_reg(uint8_t a, uint8_t r, uint8_t d) { return hal_i2c_write_buf(a, r, &d, 1); }
uint8_t hal_i2c_read_reg(uint8_t a, uint8_t r, uint8_t *d)  { return hal_i2c_read_buf(a, r, d, 1); }

static uint8_t lvl[32], is_out[32], shreg, q595;
static unsigned latches;              /* подъёмов защёлки 595 с начала теста */
static uint8_t iso(uint8_t p) { return is_out[p] ? lvl[p] : 1; }
static void edge(uint8_t p, uint8_t b, uint8_t a) {
    if (b == 0 && a == 1) {
        if (p == PIN_SPI_SCK) shreg = (uint8_t)((shreg << 1) | iso(PIN_SPI_MOSI));
        if (p == PIN_HC595_LATCH) { q595 = shreg; latches++; }
    }
}
void hal_gpio_mode(uint8_t p, gpio_mode_t m) { uint8_t b = iso(p); is_out[p] = (m == GPIO_OUTPUT); edge(p, b, iso(p)); }
void hal_gpio_write(uint8_t p, gpio_state_t s) { uint8_t b = iso(p); lvl[p] = (s == GPIO_HIGH); edge(p, b, iso(p)); }
gpio_state_t hal_gpio_read(uint8_t p) { return lvl[p] ? GPIO_HIGH : GPIO_LOW; }

/* ====================================================================
 *  Помощники
 * ==================================================================== */

#define BIT(n) (1u << (n))
static const uint8_t DRIVE = BIT(HC595_BIT_STOP_LEFT) | BIT(HC595_BIT_STOP_RIGHT);

static void boot(void);

/** Подача питания: EEPROM пуст, ОЗУ и 595 — мусор */
static void power_on(uint16_t gas_adc, uint16_t brake_adc) {
    memset(nvm, 0xFF, sizeof(nvm));
    shreg = 0xFF; q595 = 0xFF;        /* мусор после подачи питания */
    pca_power_on();                   /* выводы — входы, реле обесточены */
    set_lever(PANEL_BIT_F1);          /* рычаг в позиции 1 */
    retained_valid = 0;               /* .noinit случайно — проверка не проходит */
    now_ms = 1000;
    adc[ANALOG_PEDAL_GAS] = gas_adc;
    adc[ANALOG_PEDAL_BRAKE] = brake_adc;
    adc[ANALOG_CURRENT_LEFT] = 0;     /* датчиков тока нет, пока тест */
    adc[ANALOG_CURRENT_RIGHT] = 0;    /* их не подключит */
    adc[ANALOG_STEERING_POS] = 600;   /* руль где-то посередине */
    hx_next = HX711_NOT_READY;        /* HX711 молчит */
    enc_mode = ENC_STOPPED;           /* датчики есть, машина стоит */
    memset(enc_pulses, 0, sizeof(enc_pulses));
    pca_dead = 0;
    tx_full = 0;
    reset_cause_mock = HAL_RESET_POWER_ON;
    boot();
}

/** Сброс MCU (DTR, кнопка, watchdog): выводы в Hi-Z, приём потерян, а 595,
    EEPROM и ОЗУ .noinit своё сохранили */
static void mcu_reset(void) {
    now_ms += 1400;                   /* старый загрузчик */
    boot();
}

/* С v12 входы рычага по умолчанию не назначены (ADR-0057), а сквозные
   тесты ездят рычагом: boot() назначает раскладку П-7, как это сделал бы
   владелец. Тест умолчаний её выключает. */
static int lever_layout = 1;
static void lever_layout_p7(void) {
    settings_t *s = cfg_settings_get_mutable();
    s->din_lever_p  = PANEL_BIT_P;  s->din_lever_r  = PANEL_BIT_R;
    s->din_lever_f1 = PANEL_BIT_F1; s->din_lever_f2 = PANEL_BIT_F2;
}

static void boot(void) {
    memset(lvl, 0, sizeof(lvl)); memset(is_out, 0, sizeof(is_out));
    rx_len = rx_pos = tx_len = 0;
    /* тот же порядок, что в setup() */
    svc_motor_safe_init();
    cfg_settings_init();
    if (lever_layout) lever_layout_p7();
    drv_pca9535_init();
    svc_motor_init();
    svc_pedals_init();
    svc_speed_init();
    svc_ramp_init();
    app_protocol_init();
    app_control_init();
    hal_hx711_init();
    svc_steer_init();
}

/* Период такта управления. Планировщик обещает «не чаще 10 мс», а при
   загрузке выходит больше (AUDIT T-1); тест может это изобразить. */
static uint32_t tick_ms = 10;

static void ticks(int n) {
    /* Как планировщик: такт управления 100 Гц, рычаг 20 Гц, скорость 10 Гц */
    for (int i = 0; i < n; i++) {
        now_ms += tick_ms;
        if ((now_ms / 10) % 5 == 0) {
            uint8_t b = 0xFF;
            uint8_t ok = (drv_pca9535_read_inputs(&b) == HAL_I2C_OK) ? 1 : 0;
            svc_mode_lever_sample(b, ok);
        }
        app_control_step();
        if ((now_ms / 10) % 10 == 0) svc_speed_update();
    }
}

/** Газ отпущен дольше паузы блокировки старта (0,2 с): можно ехать */
static void settle(void) { ticks(25); }

static void send(uint8_t cmd, const uint8_t *pl, uint8_t n) {
    uint8_t pk[PROTO_MAX_PACKET]; uint8_t k = 0;
    pk[k++] = cmd; for (uint8_t i = 0; i < n; i++) pk[k++] = pl[i];
    uint16_t crc = 0xFFFF; for (uint8_t i = 0; i < k; i++) crc = util_crc16_update(crc, pk[i]);
    pk[k++] = (uint8_t)crc; pk[k++] = (uint8_t)(crc >> 8);
    rx[rx_len++] = 0;
    int16_t e = util_cobs_encode(pk, k, &rx[rx_len], PROTO_MAX_ENCODED);
    rx_len += (uint16_t)e; rx[rx_len++] = 0;
}

/** Последний отказ на команду: код ошибки или -1 */
static int last_nack(uint8_t cmd) {
    int code = -1; uint16_t start = 0;
    for (uint16_t i = 0; i < tx_len; i++) {
        if (tx[i] != 0) continue;
        if (i > start) {
            uint8_t d[PROTO_MAX_PACKET];
            int16_t n = util_cobs_decode(&tx[start], (uint8_t)(i - start), d, sizeof(d));
            if (n >= 5 && d[0] == RSP_NACK && d[1] == cmd) code = d[2];
        }
        start = i + 1;
    }
    return code;
}
static int acked(uint8_t cmd) {
    uint16_t start = 0; int ok = 0;
    for (uint16_t i = 0; i < tx_len; i++) {
        if (tx[i] != 0) continue;
        if (i > start) {
            uint8_t d[PROTO_MAX_PACKET];
            int16_t n = util_cobs_decode(&tx[start], (uint8_t)(i - start), d, sizeof(d));
            if (n >= 4 && d[0] == RSP_ACK && d[1] == cmd) ok = 1;
        }
        start = i + 1;
    }
    return ok;
}

/* ====================================================================
 *  Сценарии
 * ==================================================================== */

void test_safe_outputs_from_first_instant(void) {
    printf("--- test_safe_outputs_from_first_instant ---\n");
    power_on(10, 10);
    ASSERT_EQ(0x00, q595, "сразу после старта в 595 безопасный шаблон, мусора нет");
    ASSERT_EQ(0, pwm_out, "ШИМ ноль");
}

/** n тактов подряд; сколько из них прошло без подъёма защёлки 595 */
static int ticks_without_latch(int n) {
    int missed = 0;
    for (int i = 0; i < n; i++) {
        unsigned before = latches;
        ticks(1);
        if (latches == before) missed++;
    }
    return missed;
}

/* Аппаратный сторож выходов (ADR-0055) держит OE# 595 включённым, а реле
   питания — разрешёнными, только пока защёлка 595 дёргается. Сторож ждёт
   около 100 мс, прошивка обещает импульс защёлки каждый такт (10 мс) в
   любом состоянии. Считаем подъёмы: в покое защёлка в единице, перед
   каждым подъёмом был спад — по нему сторож и запускается. «Писать в 595
   только перемены» отключало бы машину через 0,1 с ровной езды — этот
   тест такое не пропустит. */
void test_595_latched_every_step(void) {
    printf("--- test_595_latched_every_step ---\n");
    power_on(10, 10);
    ASSERT_EQ(0, ticks_without_latch(30), "блокировка старта: импульс каждый такт");
    ASSERT_EQ(0, ticks_without_latch(30), "стоим, газ отпущен");
    adc[ANALOG_PEDAL_GAS] = 900;
    ASSERT_EQ(0, ticks_without_latch(200), "едем с одним и тем же шаблоном 595");
    ASSERT_TRUE(pwm_out > 0, "и правда едем");
    send(CMD_EMERGENCY_STOP, NULL, 0);
    ASSERT_EQ(0, ticks_without_latch(100), "E-STOP");
    adc[ANALOG_PEDAL_GAS] = 10;
    set_lever(PANEL_BIT_P);
    ASSERT_EQ(0, ticks_without_latch(100), "рычаг в P, питание моторов снято");
    mcu_reset();
    ASSERT_EQ(0, ticks_without_latch(30), "после сброса MCU — снова каждый такт");
}

void test_gas_held_at_power_up_does_not_drive(void) {
    printf("--- test_gas_held_at_power_up_does_not_drive ---\n");
    power_on(900, 10);                 /* газ в полу при включении */
    ticks(300);                        /* 3 с */
    ASSERT_EQ(0, pwm_out, "3 с с газом в полу — ШИМ ноль (блокировка старта)");
    ASSERT_EQ(0x00, q595, "драйверы в STOP");
    ASSERT_TRUE(app_control_get_faults() & SAFETY_FAULT_INTERLOCK, "в телеметрии: ждём отпускания");
    adc[ANALOG_PEDAL_GAS] = 10;  ticks(50);
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_TRUE(pwm_out > 150, "отпустил и нажал — поехали");
    ASSERT_EQ(DRIVE, q595, "драйверы разрешены, DIR по умолчанию низкий");
}

void test_release_gas_returns_to_stop(void) {
    printf("--- test_release_gas_returns_to_stop ---\n");
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(200);
    ASSERT_TRUE(pwm_out > 300, "газ в полу — ШИМ около потолка Eco");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(200);
    ASSERT_EQ(0, pwm_out, "газ отпущен — ШИМ ноль");
    ASSERT_EQ(0x00, q595, "стоим — драйверы снова в STOP");
}

void test_estop_holds_against_gas(void) {
    printf("--- test_estop_holds_against_gas ---\n");
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(200);
    uint16_t before = pwm_out;
    send(CMD_EMERGENCY_STOP, NULL, 0);
    ticks(1);
    ASSERT_TRUE(acked(CMD_EMERGENCY_STOP), "E-STOP подтверждён");
    ticks(40);                         /* 0,4 с: Eco 400 / 1500 в с ≈ 0,27 с */
    ASSERT_EQ(0, pwm_out, "ШИМ сведён к нулю максимальным темпом тормоза");
    ASSERT_TRUE(before > 0, "до этого ехали");
    ASSERT_EQ(0x00, q595, "после нуля ШИМ драйверы в STOP");
    ticks(500);                        /* 5 с, газ всё ещё в полу */
    ASSERT_EQ(0, pwm_out, "через 5 с с газом в полу E-STOP держит");
    ASSERT_TRUE(app_control_get_faults() & SAFETY_FAULT_ESTOP, "в телеметрии виден E-STOP");
}

void test_estop_release_rules(void) {
    printf("--- test_estop_release_rules ---\n");
    power_on(10, 10);
    settle();
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(2);
    adc[ANALOG_PEDAL_GAS] = 900; ticks(30);
    tx_len = 0;
    send(CMD_ESTOP_RELEASE, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_GAS_PRESSED, last_nack(CMD_ESTOP_RELEASE), "газ нажат — снять нельзя");
    ASSERT_EQ(0, pwm_out, "машина стоит");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    tx_len = 0;
    send(CMD_ESTOP_RELEASE, NULL, 0); ticks(1);
    ASSERT_TRUE(acked(CMD_ESTOP_RELEASE), "газ отпущен — снят");
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_TRUE(pwm_out > 150, "после снятия нажатие газа — едем");
}

void test_save_refused_while_driving(void) {
    printf("--- test_save_refused_while_driving ---\n");
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    tx_len = 0;
    send(CMD_SAVE_SETTINGS, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_SAVE_SETTINGS),
              "SAVE на ходу — отказ: только на стоянке (ADR-0030)");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(200);
    tx_len = 0;
    send(CMD_SAVE_SETTINGS, NULL, 0);
    ticks(300);                        /* фоновая запись: байт за такт (ADR-0034) */
    ASSERT_TRUE(acked(CMD_SAVE_SETTINGS), "на стоянке — принят, ACK по окончании записи");
}

void test_save_refused_on_first_tick_of_gas(void) {
    printf("--- test_save_refused_on_first_tick_of_gas ---\n");
    /* Признак стоянки должен описывать выходы, которые действуют сейчас.
       Раньше он считался в начале такта по ШИМ позапрошлого такта, и SAVE
       в первом такте после нажатия газа получал ACK при ШИМ > 0 и снятом
       STOP, а запись EEPROM замораживала этот ШИМ до 0,7 с (AUDIT S-9). */
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900;
    int n = 0;
    while (pwm_out == 0 && n < 20) { ticks(1); n++; }
    ASSERT_TRUE(pwm_out > 0, "газ нажат — ШИМ пошёл");
    ASSERT_EQ(DRIVE, q595, "драйверы разрешены");
    tx_len = 0;
    send(CMD_SAVE_SETTINGS, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_SAVE_SETTINGS),
              "первый же такт с ШИМ > 0 — уже не стоянка");
    send(CMD_RESET_DEFAULTS, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_RESET_DEFAULTS), "сброс настроек — тоже");
}

void test_bench_outputs_under_estop(void) {
    printf("--- test_bench_outputs_under_estop ---\n");
    power_on(10, 10);
    settle();
    uint8_t bits = (uint8_t)(BIT(HC595_BIT_STOP_RIGHT));
    tx_len = 0;
    send(CMD_BENCH_OUTPUTS, &bits, 1); ticks(1);
    ASSERT_EQ(ERR_NEED_ESTOP, last_nack(CMD_BENCH_OUTPUTS), "без E-STOP — отказ");
    /* Датчики скорости опрашиваются 10 раз в секунду: до первого опроса
       движение неизвестно и стенд ждал бы время наката. */
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(20);
    send(CMD_BENCH_OUTPUTS, &bits, 1); ticks(2);
    ASSERT_EQ(bits, q595, "под E-STOP биты стенда на выходах 595");
    ASSERT_EQ(0, pwm_out, "ШИМ при этом ноль");
    ASSERT_TRUE(app_control_get_faults() & CONTROL_FAULT_BENCH, "в телеметрии видно: стенд");
    adc[ANALOG_PEDAL_GAS] = 900; ticks(50);
    ASSERT_EQ(0, pwm_out, "газ под E-STOP не действует и на стенде");
    /* Фильтр педали (EMA, τ ≈ 60 мс) возвращает газ к нулю не мгновенно:
       через 0,1 с после отпускания он ещё около 18 %, и снятие было бы
       правильно отклонено. Ждём 0,5 с. */
    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    tx_len = 0;
    send(CMD_ESTOP_RELEASE, NULL, 0); ticks(2);
    ASSERT_TRUE(acked(CMD_ESTOP_RELEASE), "газ отпущен — E-STOP снят");
    ASSERT_EQ(0x00, q595, "снятие E-STOP вернуло безопасный шаблон");
}

void test_bench_waits_when_speed_unknown(void) {
    printf("--- test_bench_waits_when_speed_unknown ---\n");
    /* Датчики скорости не подключены: «колёса стоят» узнать неоткуда.
       Раньше отсутствие данных считалось стоянкой, и BRAKE через стенд
       принимался через 0,3 с после E-STOP на скорости, пока машина ещё
       катилась (ревью PR #38). Теперь без данных стоянка — не раньше
       чем через SAFETY_COAST_MS после остановки ШИМ. */
    power_on(10, 10);
    enc_mode = ENC_NONE;
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(200);
    ASSERT_TRUE(pwm_out > 0, "едем");
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(40);
    ASSERT_EQ(0, pwm_out, "через 0,4 с после E-STOP ШИМ ноль");
    uint8_t brake = (uint8_t)(BIT(HC595_BIT_BRAKE_LEFT) | BIT(HC595_BIT_BRAKE_RIGHT));
    tx_len = 0;
    send(CMD_BENCH_OUTPUTS, &brake, 1); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_BENCH_OUTPUTS),
              "скорость неизвестна, ШИМ ноль только что — машина может катиться");
    ASSERT_EQ(0x00, q595, "BRAKE не выставлен");
    send(CMD_SAVE_SETTINGS, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_SAVE_SETTINGS), "SAVE — тоже");
    ticks((int)(SAFETY_COAST_MS / 10));
    tx_len = 0;
    send(CMD_BENCH_OUTPUTS, &brake, 1); ticks(1);
    ASSERT_TRUE(acked(CMD_BENCH_OUTPUTS), "после времени наката — стоянка, стенд принят");
    ASSERT_EQ(brake, q595, "биты стенда на выходах");
}

void test_bench_at_known_standstill_and_motion(void) {
    printf("--- test_bench_at_known_standstill_and_motion ---\n");
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(200);
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(40);
    ASSERT_EQ(0, pwm_out, "ШИМ ноль");
    uint8_t brake = (uint8_t)(BIT(HC595_BIT_BRAKE_LEFT) | BIT(HC595_BIT_BRAKE_RIGHT));
    tx_len = 0;
    send(CMD_BENCH_OUTPUTS, &brake, 1); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_BENCH_OUTPUTS), "датчики видят накат — отказ");
    enc_mode = ENC_STOPPED; ticks(20);
    tx_len = 0;
    send(CMD_BENCH_OUTPUTS, &brake, 1); ticks(1);
    ASSERT_TRUE(acked(CMD_BENCH_OUTPUTS), "датчики видят остановку — ждать не нужно");
}

void test_virtual_gas_held_across_reset_does_not_drive(void) {
    printf("--- test_virtual_gas_held_across_reset_does_not_drive ---\n");
    /* Клиент держит виртуальный газ и повторяет команду раз в 100 мс
       (ESP32_CONTRACT §3.1), E-STOP защёлкнут. Пропадает питание логики
       (реле, мотор) — ОЗУ не уцелело, и защёлки после старта нет (сброс
       с уцелевшим ОЗУ её сохраняет — следующий тест, ADR-0033). Виртуальный
       газ обнулён инициализацией, и блокировка старта снималась в первом
       же такте — следующий повтор газа вёз машину (ревью PR #38). Теперь
       блокировка снимается, только когда газ отпущен непрерывно дольше
       сторожа виртуальной педали. */
    uint8_t g600[2] = { 0x58, 0x02 };           /* 600 */
    power_on(10, 10);
    ticks(30);
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(1);
    for (int i = 0; i < 10; i++) { send(CMD_SET_GAS_VIRTUAL, g600, 2); ticks(10); }
    ASSERT_EQ(0, pwm_out, "E-STOP держит против повторов");

    power_on(10, 10);                           /* питание вернулось; клиент повторяет дальше */
    ticks(5);                                   /* первый повтор — через 50 мс */
    int max_pwm = 0;
    for (int i = 0; i < 30; i++) {              /* 3 с повторов */
        send(CMD_SET_GAS_VIRTUAL, g600, 2);
        for (int k = 0; k < 10; k++) { ticks(1); if (pwm_out > max_pwm) max_pwm = pwm_out; }
    }
    ASSERT_EQ(0, max_pwm, "повторы виртуального газа после сброса машину не двигают");
    ASSERT_EQ(0x00, q595, "драйверы в STOP");
    ASSERT_TRUE(app_control_get_faults() & SAFETY_FAULT_INTERLOCK,
                "в телеметрии видно: ждём отпускания газа");

    ticks(50);                                  /* клиент отпустил: сторож + 0,2 с */
    ASSERT_EQ(0, app_control_get_faults() & SAFETY_FAULT_INTERLOCK, "газ отпущен — блокировки нет");
    send(CMD_SET_GAS_VIRTUAL, g600, 2); ticks(10);
    ASSERT_TRUE(pwm_out > 0, "новое нажатие — едем");
}

static void set_param_u8(uint16_t off, uint8_t v) {
    uint8_t pl[4] = { (uint8_t)(off & 0xFF), (uint8_t)(off >> 8), 1, v };
    send(CMD_SET_PARAM, pl, 4);
}

void test_direction_polarity_only_at_standstill(void) {
    printf("--- test_direction_polarity_only_at_standstill ---\n");
    /* Запись 0x0702 на ходу переворачивала DIR на следующем такте при
       ШИМ 353 и снятом STOP — 890 мс реверса под газом (ревью PR #38). */
    uint16_t off = (uint16_t)offsetof(settings_t, motor_fwd_dir_high);
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(200);
    ASSERT_TRUE(pwm_out > 300, "едем");
    tx_len = 0;
    set_param_u8(off, 3); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_SET_PARAM), "полярность на ходу — отказ");
    int flipped = 0;
    for (int i = 0; i < 100; i++) { ticks(1); if (q595 & (BIT(HC595_BIT_DIR_LEFT) | BIT(HC595_BIT_DIR_RIGHT))) flipped = 1; }
    ASSERT_EQ(0, flipped, "DIR на ходу не менялся");
    ASSERT_EQ(0, cfg_settings_get()->motor_fwd_dir_high, "настройка не записана");

    adc[ANALOG_PEDAL_GAS] = 10; ticks(100);
    enc_mode = ENC_STOPPED; ticks(20);
    tx_len = 0;
    set_param_u8(off, 3); ticks(1);
#if BOARD_595_LAYOUT_CONFIRMED
    ASSERT_TRUE(acked(CMD_SET_PARAM), "на стоянке — принято");
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(20);
    ASSERT_EQ(DRIVE | BIT(HC595_BIT_DIR_LEFT) | BIT(HC595_BIT_DIR_RIGHT), q595,
              "новая полярность — со следующего старта");
#else
    /* Раскладка 595 не подтверждена прозвонкой A-2: полярность заперта
       в нуле (BOARD_595_LAYOUT_CONFIRMED). Защёлку полярности на стоянке
       проверяет test_svc_motor. */
    ASSERT_EQ(ERR_PARAM_RANGE, last_nack(CMD_SET_PARAM),
              "до прозвонки A-2 полярность не меняется и на стоянке");
#endif
}

void test_bench_is_a_held_command(void) {
    printf("--- test_bench_is_a_held_command ---\n");
    /* Стенд держится, пока клиент повторяет команду. Повтор тех же битов
       проверяет только E-STOP: на замере M1 колесо крутят рукой, датчики
       видят движение, а выходы при этом не меняются. Новые биты при
       движении — отказ. */
    power_on(10, 10);
    settle();
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(20);
    uint8_t bits = (uint8_t)(BIT(HC595_BIT_STOP_LEFT) | BIT(HC595_BIT_STOP_RIGHT));
    send(CMD_BENCH_OUTPUTS, &bits, 1); ticks(1);
    ASSERT_EQ(bits, q595, "стенд включён");
    enc_mode = ENC_MOVING;                      /* колесо крутят рукой */
    for (int i = 0; i < 30; i++) { send(CMD_BENCH_OUTPUTS, &bits, 1); ticks(10); }
    ASSERT_EQ(bits, q595, "3 с повторов при вращении — стенд держится");
    uint8_t brake = (uint8_t)(BIT(HC595_BIT_BRAKE_LEFT));
    tx_len = 0;
    send(CMD_BENCH_OUTPUTS, &brake, 1); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_BENCH_OUTPUTS), "новые биты при вращении — отказ");
    ticks(100);                                 /* клиент пропал */
    ASSERT_EQ(0x00, q595, "без повтора стенд погас: 595 в безопасном шаблоне");
    ASSERT_EQ(0, app_control_get_faults() & CONTROL_FAULT_BENCH, "и в телеметрии");
}

void test_estop_latch_survives_mcu_reset(void) {
    printf("--- test_estop_latch_survives_mcu_reset ---\n");
    /* ADR-0033. E-STOP защёлкнут, клиент держит виртуальный газ и повторяет
       его. Мост переоткрыл порт — DTR сбросил MCU. Раньше защёлка стиралась,
       и после отпускания педали машина ехала от следующего нажатия, хотя
       E-STOP никто не снимал. Теперь защёлка в ОЗУ .noinit переживает
       сброс: снять её можно только командой ESTOP_RELEASE. */
    uint8_t g600[2] = { 0x58, 0x02 };
    power_on(10, 10);
    settle();
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(2);
    mcu_reset();
    ticks(5);
    int max_pwm = 0;
    for (int i = 0; i < 30; i++) {
        send(CMD_SET_GAS_VIRTUAL, g600, 2);
        for (int k = 0; k < 10; k++) { ticks(1); if (pwm_out > max_pwm) max_pwm = pwm_out; }
    }
    ASSERT_EQ(0, max_pwm, "повторы газа после сброса — ШИМ ноль");
    ASSERT_TRUE(app_control_get_faults() & SAFETY_FAULT_ESTOP, "в телеметрии: E-STOP защёлкнут");
    ticks(100);                                 /* клиент отпустил газ */
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);    /* ребёнок жмёт педаль */
    ASSERT_EQ(0, pwm_out, "педаль после сброса машину не двигает: защёлку не снимали");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(60);
    tx_len = 0;
    send(CMD_ESTOP_RELEASE, NULL, 0); ticks(1);
    ASSERT_TRUE(acked(CMD_ESTOP_RELEASE), "снятие командой при отпущенном газе");
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_TRUE(pwm_out > 0, "после снятия и отпускания — едем");

    /* подача питания защёлку не хранит */
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(2);
    power_on(10, 10);
    ticks(5);
    ASSERT_EQ(0, app_control_get_faults() & SAFETY_FAULT_ESTOP, "после подачи питания защёлки нет");
}

void test_save_writes_in_background(void) {
    printf("--- test_save_writes_in_background ---\n");
    /* AUDIT S-9: SAVE писал около 200 байт EEPROM подряд, на AVR это
       до 0,7 с, и всё это время такт управления стоял: педали, E-STOP
       и ШИМ замирали. Теперь запись идёт в фоне — не больше байта за
       такт, а ACK приходит, когда образ записан и CRC сошёлся. */
    power_on(10, 10);
    settle();
    tx_len = 0;
    send(CMD_SAVE_SETTINGS, NULL, 0);
    int max_per_tick = 0, ack_tick = -1;
    for (int i = 0; i < 400; i++) {
        nvm_writes = 0;
        ticks(1);
        if (nvm_writes > max_per_tick) max_per_tick = nvm_writes;
        if (ack_tick < 0 && acked(CMD_SAVE_SETTINGS)) ack_tick = i + 1;
    }
    ASSERT_TRUE(max_per_tick <= 1, "не больше одного байта EEPROM за такт");
    ASSERT_TRUE(ack_tick > 0, "ACK пришёл, когда запись завершилась");
    cfg_settings_init();
    ASSERT_TRUE(cfg_settings_is_loaded_from_eeprom(), "записанный образ читается: CRC сошёлся");

    /* E-STOP во время сохранения обрабатывается в тот же такт. EEPROM
       стёрта, поэтому запись длинная — около 200 тактов. Проверяется, что
       запись к этому такту ещё идёт: блокирующая запись (ревью PR #39)
       закончилась бы внутри обработчика SAVE и прошла бы прежнюю проверку. */
    memset(nvm, 0xFF, sizeof(nvm));
    send(CMD_SAVE_SETTINGS, NULL, 0);
    send(CMD_EMERGENCY_STOP, NULL, 0);
    ticks(1);
    ASSERT_TRUE(cfg_settings_save_busy(), "запись ещё идёт");
    ASSERT_TRUE(app_control_get_faults() & SAFETY_FAULT_ESTOP, "а E-STOP уже защёлкнут — в тот же такт");
}

void test_reset_defaults_at_standstill_rearms(void) {
    printf("--- test_reset_defaults_at_standstill_rearms ---\n");
    power_on(10, 10);
    ticks(20);                         /* первый опрос датчиков скорости */
    send(CMD_RESET_DEFAULTS, NULL, 0); ticks(1);
    ASSERT_TRUE(acked(CMD_RESET_DEFAULTS), "на стоянке сброс принят");
    /* Сброс снимает и назначение входов рычага (ADR-0057): машина в P,
       пока их не назначат заново */
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_EQ(0, pwm_out, "после сброса входы рычага не назначены — стоим");
    ASSERT_EQ(LEVER_CONFIG, svc_mode_lever(), "рычаг: входы настроены неверно");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(20);
    lever_layout_p7();                 /* владелец назначил входы заново */
    ticks(60);                         /* газ отпущен дольше сторожа педали */
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_TRUE(pwm_out > 0, "газ отпущен до нажатия — едем");
    /* а вот если газ уже был нажат в момент сброса — нет */
    adc[ANALOG_PEDAL_GAS] = 10; ticks(200);
    adc[ANALOG_PEDAL_GAS] = 900; ticks(2);
    send(CMD_RESET_DEFAULTS, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_RESET_DEFAULTS), "газ нажат, ШИМ растёт — не стоянка");
}

/* ====================================================================
 *  Только на стоянке (ADR-0035 §6, AUDIT S-12): поля, смена которых
 *  действует сразу и опасна, пока машина ещё катится после записи.
 *  Любая запись взводит блокировку старта (ADR-0030), и газ перестаёт
 *  действовать; но спад ШИМ длится до 3 с, и всё это время новое значение
 *  уже работает: тормоз читается по-новому, DIR переворачивается,
 *  таймер перенастраивается.
 * ==================================================================== */

static const uint16_t STOP_ONLY_IDS[] = {
    0x0106, 0x0107,                                  /* ШИМ */
    0x0201, 0x0202, 0x0203, 0x0204, 0x0205,          /* чтение педалей */
    0x0206, 0x0207, 0x0208, 0x0209,
    0x0702,                                          /* полярность DIR */
    0x0801, 0x0802,                                  /* комбинаторы */
    0x0A01, 0x0A02, 0x0A03, 0x0A04, 0x0A05,          /* карта АЦП */
};
#define STOP_ONLY_COUNT ((int)(sizeof(STOP_ONLY_IDS) / sizeof(STOP_ONLY_IDS[0])))

/** Смещение поля в settings_t; поле профиля — в профиле Eco */
static uint16_t field_offset(const param_desc_t *d, uint16_t id) {
    if (id >= 0x0100 && id < 0x0200)
        return (uint16_t)(offsetof(settings_t, profiles)
                          + DRIVE_MODE_ECO * sizeof(drive_profile_t) + d->offset);
    return d->offset;
}

/** Записать полю его же нынешнее значение по протоколу */
static void rewrite_param(uint16_t id) {
    param_desc_t d;
    if (!cfg_params_find_by_id(id, &d)) { ASSERT_TRUE(0, "id есть в реестре"); return; }
    uint16_t off = field_offset(&d, id);
    uint8_t size = (d.type == PARAM_U8) ? 1 : 2;
    uint8_t pl[5] = { (uint8_t)off, (uint8_t)(off >> 8), size, 0, 0 };
    memcpy(&pl[3], (const uint8_t *)cfg_settings_get() + off, size);
    send(CMD_SET_PARAM, pl, (uint8_t)(3 + size));
}

void test_stop_only_fields_refused_while_moving(void) {
    printf("--- test_stop_only_fields_refused_while_moving ---\n");
    char msg[96];
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(200);
    ASSERT_TRUE(pwm_out > 0, "едем");

    uint16_t pwm_before = pwm_out;
    for (int i = 0; i < STOP_ONLY_COUNT; i++) {
        tx_len = 0;
        rewrite_param(STOP_ONLY_IDS[i]); ticks(1);
        snprintf(msg, sizeof(msg), "0x%04X на ходу — NACK «только на стоянке»", STOP_ONLY_IDS[i]);
        ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_SET_PARAM), msg);
    }
    /* Отказ ничего не меняет — и блокировку старта не взводит. Прежняя
       проверка «ШИМ больше нуля» проходила и со взводом: за 21 такт ШИМ
       успевал спасть только с 357 до 273 (ревью PR #39). */
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "после отказов супервизор по-прежнему «ехать»");
    ASSERT_TRUE(app_control_get_target() > 0, "цель не обнулилась");
    ASSERT_EQ(pwm_before, pwm_out, "ШИМ тот же, что до отказов");

    /* Направление профиля задаёт рычаг (ADR-0040): поле только для
       чтения, отказ и на ходу, и на стоянке */
    tx_len = 0;
    rewrite_param(0x0108); ticks(1);
    ASSERT_EQ(ERR_PARAM_RANGE, last_nack(CMD_SET_PARAM), "направление профиля не пишется");

    /* Кривую педали профиля прошивка не читает (T-7, ADR-0044): «не
       реализовано», а не «только на стоянке» */
    tx_len = 0;
    rewrite_param(0x0109); ticks(1);
    ASSERT_EQ(ERR_NOT_IMPLEMENTED, last_nack(CMD_SET_PARAM), "кривая профиля: не реализовано");

    /* Поля, которые родитель меняет на ходу: потолок, темпы, пол */
    tx_len = 0;
    rewrite_param(0x0101); ticks(1);
    ASSERT_TRUE(acked(CMD_SET_PARAM), "потолок режима пишется и на ходу");

    adc[ANALOG_PEDAL_GAS] = 10; ticks(400);
    enc_mode = ENC_STOPPED; ticks(20);
    for (int i = 0; i < STOP_ONLY_COUNT; i++) {
        tx_len = 0;
        rewrite_param(STOP_ONLY_IDS[i]); ticks(1);
        snprintf(msg, sizeof(msg), "0x%04X на стоянке — принято", STOP_ONLY_IDS[i]);
        ASSERT_TRUE(acked(CMD_SET_PARAM), msg);
    }
}

/* ====================================================================
 *  Обещания отклика на нижних границах реестра (ADR-0035)
 *
 *  Все темпы и фильтр поставлены на самое медленное, что пускает реестр,
 *  потолок Eco — на всю шкалу 1023. Худший случай для тормоза: мёртвая
 *  зона 100 и квадратичная кривая. Обещания должны держаться и здесь.
 * ==================================================================== */

static void set16(uint16_t off, uint16_t v) {
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    ASSERT_EQ(PARAM_OK, cfg_settings_set_field(off, b, 2), "граница реестра принята");
}
static void set8(uint16_t off, uint8_t v) {
    ASSERT_EQ(PARAM_OK, cfg_settings_set_field(off, &v, 1), "граница реестра принята");
}
#define ECO(field) ((uint16_t)(offsetof(settings_t, profiles) \
    + DRIVE_MODE_ECO * sizeof(drive_profile_t) + offsetof(drive_profile_t, field)))

static void slowest_allowed(void) {
    power_on(10, 10);
    set16(ECO(max_pwm), 1023);
    set16(ECO(accel_rate), 2046);
    set16(ECO(decel_rate), 341);
    set16(ECO(brake_rate_min), 293);
    set16(ECO(brake_rate_max), 1023);
    set8(offsetof(settings_t, pedal_ema_alpha), 23);
    set8(offsetof(settings_t, pedal_brake_deadzone), 100);
    set8(offsetof(settings_t, pedal_brake_curve), PEDAL_CURVE_QUADRATIC);
    settle();
}

/** Тактов до нуля ШИМ, не больше limit */
static int ticks_to_zero(int limit) {
    int n = 0;
    while (pwm_out > 0 && n < limit) { ticks(1); n++; }
    return n;
}

void test_promises_hold_at_registry_floors(void) {
    printf("--- test_promises_hold_at_registry_floors ---\n");
    int n;

    /* Разгон не быстрее 0,5 с: 2046 в с — это 50 тактов на шкалу.
       Газ — чуть дальше калиброванного максимума 1000: ровно в максимуме
       целочисленный фильтр останавливается на 999, и цель 1020, а не 1023
       (AUDIT T-11). */
    slowest_allowed();
    adc[ANALOG_PEDAL_GAS] = 1010;
    ticks(49);
    ASSERT_TRUE(pwm_out < 1023, "разгон: за 0,49 с полная шкала не набрана");
    ticks(100);
    ASSERT_EQ(1023, pwm_out, "разгон: полная шкала набрана");

    /* Отпущенный газ: 1023 → 0 не дольше 3 с */
    adc[ANALOG_PEDAL_GAS] = 10;
    n = ticks_to_zero(1000);
    printf("    отпущенный газ: %d тактов\n", n);
    ASSERT_TRUE(n <= 300, "отпущенный газ: ШИМ ноль не позже 3,00 с");

    /* Полный тормоз при газе в полу: фильтр плюс темп — не дольше 1,2 с */
    adc[ANALOG_PEDAL_GAS] = 1010; ticks(150);
    ASSERT_EQ(1023, pwm_out, "снова полная шкала");
    adc[ANALOG_PEDAL_BRAKE] = 1000;    /* ровно максимум — худший случай */
    n = ticks_to_zero(1000);
    printf("    полный тормоз: %d тактов\n", n);
    ASSERT_TRUE(n <= 120, "полный тормоз: ШИМ ноль не позже 1,2 с");

    /* E-STOP: темп brake_rate_max мимо фильтра — не дольше 1,0 с */
    adc[ANALOG_PEDAL_BRAKE] = 10; ticks(50);
    ticks(150);
    ASSERT_EQ(1023, pwm_out, "и снова полная шкала");
    send(CMD_EMERGENCY_STOP, NULL, 0);
    n = ticks_to_zero(1000);
    printf("    E-STOP: %d тактов\n", n);
    ASSERT_TRUE(n <= 100, "E-STOP: ШИМ ноль не позже 1,00 с");
}

void test_promises_hold_on_slow_loop(void) {
    printf("--- test_promises_hold_on_slow_loop (T-1) ---\n");
    /* Цикл перегружен: такт идёт раз в 11 мс (91 Гц). Рампа считала, что
       тактов ровно 100 в секунду, и отпущенный газ на нижней границе
       реестра снимал ШИМ 300 тактов = 3,3 с вместо обещанных 3,0.
       Эталон: 341/с · 11 мс = 3,751 ед/такт, 1023 / 3,751 = 272,7 —
       ноль на 273-м такте, через 3003 мс: обещание с точностью до такта. */
    slowest_allowed();
    tick_ms = 11;
    adc[ANALOG_PEDAL_GAS] = 1010; ticks(150);
    ASSERT_EQ(1023, pwm_out, "полная шкала");
    adc[ANALOG_PEDAL_GAS] = 10;
    uint32_t t0 = now_ms;
    (void)ticks_to_zero(1000);
    uint32_t took = now_ms - t0;
    printf("    отпущенный газ при такте 11 мс: %u мс\n", (unsigned)took);
    ASSERT_TRUE(took <= 3000 + 11, "ШИМ ноль не позже 3,0 с реального времени (плюс такт)");

    /* E-STOP: 1023/с · 11 мс = 11,253 ед/такт → 91 такт = 1001 мс */
    adc[ANALOG_PEDAL_GAS] = 1010; ticks(150);
    send(CMD_EMERGENCY_STOP, NULL, 0);
    t0 = now_ms;
    (void)ticks_to_zero(1000);
    took = now_ms - t0;
    printf("    E-STOP при такте 11 мс: %u мс\n", (unsigned)took);
    ASSERT_TRUE(took <= 1000 + 11, "E-STOP: не позже 1,0 с реального времени (плюс такт)");
    tick_ms = 10;
}

/* ====================================================================
 *  Телеметрия v4 (развилка 5, решение владельца 06.12.2026)
 * ==================================================================== */

/** Собрать кадр. Метка 0xA5 в каждом байте: незаполненное поле видно. */
static telemetry_packet_t tlm(void) {
    telemetry_packet_t t;
    memset(&t, 0xA5, sizeof(t));
    app_telemetry_fill(&t);
    return t;
}
static int safety_of(const telemetry_packet_t *t) { return t->state & TLM_STATE_SAFETY_MASK; }
static int peer_of(const telemetry_packet_t *t) {
    return (t->lever_link & TLM_LINK_MASK) >> TLM_LINK_SHIFT;
}

/* Раскладка закреплена таблицей PROTOCOL.md и разбором в server.py:
   сдвиг любого поля — несовместимость, и ловится здесь. */
void test_telemetry_layout(void) {
    printf("--- test_telemetry_layout ---\n");
    ASSERT_EQ(60, (int)sizeof(telemetry_packet_t), "кадр 5.3 — 60 байт");
    ASSERT_EQ(PROTO_MAX_PAYLOAD, (int)sizeof(telemetry_packet_t), "кадр заполнен до предела протокола");
    ASSERT_EQ(57, TLM_V5_MIN_SIZE, "кадр 5.0–5.2 — 57 байт, его приёмники тоже принимают");
    ASSERT_EQ(0,  (int)offsetof(telemetry_packet_t, proto_major), "версия — первый байт");
    ASSERT_EQ(1,  (int)offsetof(telemetry_packet_t, drive_mode), "режим");
    ASSERT_EQ(2,  (int)offsetof(telemetry_packet_t, gas_physical), "педали с 2-го");
    ASSERT_EQ(14, (int)offsetof(telemetry_packet_t, target_pwm), "цель ШИМ");
    ASSERT_EQ(20, (int)offsetof(telemetry_packet_t, speed_rpm_l), "обороты");
    ASSERT_EQ(26, (int)offsetof(telemetry_packet_t, current_ma_l), "токи");
    ASSERT_EQ(30, (int)offsetof(telemetry_packet_t, faults), "faults — на прежнем месте");
    ASSERT_EQ(32, (int)offsetof(telemetry_packet_t, uptime_ms), "uptime — на прежнем месте");
    ASSERT_EQ(36, (int)offsetof(telemetry_packet_t, state), "состояние");
    ASSERT_EQ(37, (int)offsetof(telemetry_packet_t, lever_link), "рычаг и связь");
    ASSERT_EQ(38, (int)offsetof(telemetry_packet_t, sensors), "датчики");
    ASSERT_EQ(39, (int)offsetof(telemetry_packet_t, panel_inputs), "входы панели");
    ASSERT_EQ(40, (int)offsetof(telemetry_packet_t, reset_cause), "причина сброса");
    ASSERT_EQ(41, (int)offsetof(telemetry_packet_t, settings_source), "источник настроек");
    ASSERT_EQ(42, (int)offsetof(telemetry_packet_t, settings_repaired), "заменённое поле");
    ASSERT_EQ(44, (int)offsetof(telemetry_packet_t, rx_bad_frames), "битые кадры");
    ASSERT_EQ(46, (int)offsetof(telemetry_packet_t, tx_dropped), "потери передачи");
    ASSERT_EQ(48, (int)offsetof(telemetry_packet_t, late_steps), "опоздавшие такты");
    ASSERT_EQ(50, (int)offsetof(telemetry_packet_t, pca9535_faults), "отказы PCA9535");
    ASSERT_EQ(52, (int)offsetof(telemetry_packet_t, pulses_l), "импульсы левого");
    ASSERT_EQ(54, (int)offsetof(telemetry_packet_t, pulses_r), "импульсы правого");
    ASSERT_EQ(56, (int)offsetof(telemetry_packet_t, longest_step_ms), "самый длинный такт — на прежнем месте");
    ASSERT_EQ(57, (int)offsetof(telemetry_packet_t, steer_force), "усилие на руле — сразу за прежним кадром");
    ASSERT_EQ(TLM_V5_MIN_SIZE, (int)offsetof(telemetry_packet_t, steer_force), "новые поля — за кадром 5.0");
    ASSERT_EQ(59, (int)offsetof(telemetry_packet_t, steer_pos), "положение руля — последнее");
}

/* Только что включили, газ отпущен, рычаг в 1: каждое поле — правда о
   машине, и ни одно не осталось меткой. */
void test_telemetry_at_power_on(void) {
    printf("--- test_telemetry_at_power_on ---\n");
    power_on(10, 10);
    settle();
    telemetry_packet_t t = tlm();
    ASSERT_EQ(5, t.proto_major, "версия протокола 5");
    ASSERT_EQ(DRIVE_MODE_ECO, t.drive_mode, "рычаг в 1 — профиль позиции 1, Eco");
    ASSERT_EQ(SAFETY_DRIVE, safety_of(&t), "газ отпущен дольше паузы — DRIVE");
    ASSERT_TRUE(t.state & TLM_STATE_STANDSTILL, "стоим: датчики видят колёса стоящими");
    ASSERT_EQ(0, t.state & TLM_STATE_OUTPUTS_ON, "газа нет — драйверы в STOP");
    ASSERT_TRUE(t.state & TLM_STATE_MOTOR_POWER, "можно ехать — реле моторов включены");
    ASSERT_EQ(0, t.state & (TLM_STATE_REVERSE | TLM_STATE_DIR_HOLD | TLM_STATE_SAVING),
              "вперёд, без паузы, запись не идёт");
    ASSERT_EQ(LEVER_F1, t.lever_link & TLM_LEVER_MASK, "рычаг — 1");
    ASSERT_EQ(LINK_PEER_NEVER, peer_of(&t), "пульт не объявлялся");
    ASSERT_EQ(0, t.lever_link & TLM_LINK_REMOTE, "телефона нет");
    ASSERT_EQ(SPEED_STOPPED, t.sensors & TLM_SENSORS_WHEEL_L_MASK, "левое колесо стоит");
    ASSERT_EQ(SPEED_STOPPED, (t.sensors & TLM_SENSORS_WHEEL_R_MASK) >> TLM_SENSORS_WHEEL_R_SHIFT,
              "правое колесо стоит");
    ASSERT_EQ(PCA9535_LINK_OK, (t.sensors & TLM_SENSORS_PCA_MASK) >> TLM_SENSORS_PCA_SHIFT,
              "PCA9535 отвечает");
    ASSERT_EQ((uint8_t)~(1u << PANEL_BIT_F1), t.panel_inputs, "замкнут вход позиции 1");
    ASSERT_EQ(HAL_RESET_POWER_ON, t.reset_cause, "причина сброса — из HAL");
    ASSERT_EQ(SETTINGS_SRC_BLANK, t.settings_source & TLM_SETTINGS_SRC_MASK,
              "EEPROM пуст — образца нет");
    ASSERT_EQ(0, t.settings_source >> TLM_SETTINGS_FIXED_SHIFT, "замен нет");
    ASSERT_EQ(0xFFFF, t.settings_repaired, "заменённого поля нет");
    ASSERT_EQ(0, t.rx_bad_frames, "битых кадров нет");
    ASSERT_EQ(0, t.tx_dropped, "потерь передачи нет");
    ASSERT_EQ(0, t.late_steps, "опозданий нет");
    ASSERT_EQ(0, t.pca9535_faults, "отказов PCA9535 нет");
    ASSERT_EQ(0, t.pulses_l, "импульсов нет");
    ASSERT_EQ(10, t.longest_step_ms, "самый длинный такт 10 мс");
    ASSERT_EQ(TLM_CURRENT_NO_DATA, t.current_ma_l,
              "датчиков тока нет — «нет данных», а не ноль (AUDIT T-12)");
    ASSERT_EQ(TLM_CURRENT_NO_DATA, t.current_ma_r, "и справа");
    ASSERT_TRUE(t.uptime_ms == now_ms, "uptime — время MCU");
    ASSERT_EQ(TLM_STEER_NO_DATA, t.steer_force,
              "HX711 молчит — «нет данных», а не ноль (ADR-0053)");
    ASSERT_EQ(150, t.steer_pos, "положение руля: АЦП 600 / 4");
}

/* Состояние следует за машиной: газ, E-STOP, остановка, рычаг R */
void test_telemetry_follows_the_car(void) {
    printf("--- test_telemetry_follows_the_car ---\n");
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(100);
    telemetry_packet_t t = tlm();
    ASSERT_TRUE(t.state & TLM_STATE_OUTPUTS_ON, "газ — драйверы разрешены");
    ASSERT_EQ(0, t.state & TLM_STATE_STANDSTILL, "едем — не стоянка");
    ASSERT_EQ(SPEED_MOVING, t.sensors & TLM_SENSORS_WHEEL_L_MASK, "колесо едет");
    ASSERT_TRUE(t.current_pwm > 0 && t.target_pwm > 0, "ШИМ и цель не ноль");

    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(1);
    t = tlm();
    ASSERT_EQ(SAFETY_ESTOP, safety_of(&t), "E-STOP защёлкнут");
    ASSERT_TRUE(t.state & TLM_STATE_OUTPUTS_ON, "спад ШИМ идёт на разрешённых драйверах");
    ASSERT_TRUE(t.state & TLM_STATE_MOTOR_POWER, "катимся — реле ещё включены");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(150);
    enc_mode = ENC_STOPPED; ticks(20);
    t = tlm();
    ASSERT_TRUE(t.state & TLM_STATE_STANDSTILL, "встали");
    ASSERT_EQ(0, t.state & TLM_STATE_OUTPUTS_ON, "драйверы в STOP");
    ASSERT_EQ(0, t.state & TLM_STATE_MOTOR_POWER, "после E-STOP на стоянке реле выключены");

    send(CMD_ESTOP_RELEASE, NULL, 0); settle();
    set_lever(PANEL_BIT_R);
    int seen_hold = 0;
    for (int i = 0; i < 60; i++) {
        ticks(1);
        if (tlm().state & TLM_STATE_DIR_HOLD) seen_hold = 1;
    }
    t = tlm();
    ASSERT_EQ(LEVER_R, t.lever_link & TLM_LEVER_MASK, "рычаг — R");
    ASSERT_EQ(DRIVE_MODE_REVERSE, t.drive_mode, "режим — Reverse");
    ASSERT_TRUE(t.state & TLM_STATE_REVERSE, "направление «назад» защёлкнуто");
    ASSERT_EQ(1, seen_hold, "пауза смены направления была видна");
    ASSERT_EQ(0, t.state & TLM_STATE_DIR_HOLD, "и кончилась");
}

/* Ток моторов (ADR-0043): ноль меряется на стоянке, в кадре — среднее
   за период со знаком, край канала — бит в sensors */
/** Отсчёт HX711 прочитан задачей руля — что ушло в кадр */
static int16_t steer_force_of(int32_t raw) {
    hx_next = HX711_SAMPLE; hx_raw = raw;
    svc_steer_update();
    return tlm().steer_force;
}

/* Датчики руля (ADR-0053). Усилие — отсчёт HX711 / 256 с округлением
   вниз: у каждого значения кадра ровно 256 отсчётов, у нуля тоже.
   Эталоны посчитаны вручную:
     1000 / 256 = 3,906          → 3
     −1 / 256 = −0,0039          → −1 (вниз, не к нулю)
     −257 / 256 = −1,0039        → −2
     8 388 607 / 256 = 32 767,996 → 32 767
     −8 388 352 / 256 = −32 767   → −32 767
     −8 388 353 / 256 = −32 767,004 → −32 768 — это метка «нет данных»,
       прижимается к −32 767; −8 388 608 (нижний край HX711) — так же.
   Положение — АЦП / 4: 1023 → 255, 4 → 1, 3 → 0. */
void test_telemetry_steer(void) {
    printf("--- test_telemetry_steer ---\n");
    power_on(10, 10);
    settle();
    ASSERT_EQ(0, steer_force_of(0), "ноль");
    ASSERT_EQ(0, steer_force_of(255), "255 — ещё ноль");
    ASSERT_EQ(1, steer_force_of(256), "256 — единица");
    ASSERT_EQ(3, steer_force_of(1000), "1000 → 3");
    ASSERT_EQ(-1, steer_force_of(-1), "−1 → −1: вниз, а не к нулю");
    ASSERT_EQ(-1, steer_force_of(-256), "−256 → −1");
    ASSERT_EQ(-2, steer_force_of(-257), "−257 → −2");
    ASSERT_EQ(32767, steer_force_of(8388607), "верхний край HX711");
    ASSERT_EQ(-32767, steer_force_of(-8388352), "−32 767 ровно");
    ASSERT_EQ(-32767, steer_force_of(-8388353), "−32 768 совпало бы с меткой — прижато");
    ASSERT_EQ(-32767, steer_force_of(-8388608), "нижний край HX711 — не метка");

    /* Отсчёт стареет: 500 мс без нового — «нет данных» */
    (void)steer_force_of(5000);
    now_ms += SVC_STEER_STALE_MS;
    ASSERT_EQ(19, tlm().steer_force, "500 мс — ещё последний отсчёт");
    now_ms += 1;
    ASSERT_EQ(TLM_STEER_NO_DATA, tlm().steer_force, "501 мс — нет данных");

    /* Линия DOUT залипла — сразу «нет данных» */
    (void)steer_force_of(5000);
    hx_next = HX711_STUCK; svc_steer_update();
    ASSERT_EQ(TLM_STEER_NO_DATA, tlm().steer_force, "DOUT не поднялся — нет данных");

    /* Положение */
    adc[ANALOG_STEERING_POS] = 1023; svc_steer_update();
    ASSERT_EQ(255, tlm().steer_pos, "1023 → 255");
    adc[ANALOG_STEERING_POS] = 4; svc_steer_update();
    ASSERT_EQ(1, tlm().steer_pos, "4 → 1");
    adc[ANALOG_STEERING_POS] = 3; svc_steer_update();
    ASSERT_EQ(0, tlm().steer_pos, "3 → 0");
    adc[ANALOG_STEERING_POS] = 512; svc_steer_update();
    ASSERT_EQ(128, tlm().steer_pos, "512 → 128");
}

void test_telemetry_current(void) {
    printf("--- test_telemetry_current ---\n");
    power_on(10, 10);
    adc[ANALOG_CURRENT_LEFT] = 512; adc[ANALOG_CURRENT_RIGHT] = 512;
    settle(); ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH));
    telemetry_packet_t t = tlm();
    ASSERT_EQ(0, t.current_ma_l, "стоим: ноль замерен, тока нет — 0 мА");
    ASSERT_EQ(0, t.current_ma_r, "и справа");
    ASSERT_EQ(0, t.sensors & (TLM_SENSORS_CURRENT_L_AT_LEAST | TLM_SENSORS_CURRENT_R_AT_LEAST),
              "края канала не было");

    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(50);
    adc[ANALOG_CURRENT_LEFT] = 532; adc[ANALOG_CURRENT_RIGHT] = 614;
    (void)tlm();                                  /* начать период */
    ticks(10);
    t = tlm();
    ASSERT_TRUE(t.state & TLM_STATE_OUTPUTS_ON, "едем");
    ASSERT_EQ(977, t.current_ma_l, "левый: 532 → 977 мА");
    ASSERT_EQ(0, t.sensors & TLM_SENSORS_CURRENT_L_AT_LEAST, "левый на линейном участке");
    ASSERT_EQ(4980, t.current_ma_r, "правый: 614 → 4980 мА");
    ASSERT_TRUE(t.sensors & TLM_SENSORS_CURRENT_R_AT_LEAST, "правый у края LM224: не меньше");
    ASSERT_EQ(SPEED_MOVING, t.sensors & TLM_SENSORS_WHEEL_L_MASK, "биты колёс не задеты");
    ASSERT_EQ(PCA9535_LINK_OK, (t.sensors & TLM_SENSORS_PCA_MASK) >> TLM_SENSORS_PCA_SHIFT,
              "биты PCA9535 не задеты");

    /* Встали — ноль перемеряется. Разъём левого выпал: «нет данных» */
    adc[ANALOG_PEDAL_GAS] = 10; ticks(400);
    enc_mode = ENC_STOPPED; ticks(50);
    adc[ANALOG_CURRENT_LEFT] = 0; adc[ANALOG_CURRENT_RIGHT] = 512;
    ASSERT_TRUE(tlm().state & TLM_STATE_STANDSTILL, "стоим");
    ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH));
    t = tlm();
    ASSERT_EQ(TLM_CURRENT_NO_DATA, t.current_ma_l, "левый: ноль вне окна — нет данных");
    ASSERT_EQ(0, t.sensors & TLM_SENSORS_CURRENT_L_AT_LEAST, "у «нет данных» нет и края");
    ASSERT_EQ(0, t.current_ma_r, "правый: ноль перемерен, тока нет");
}

/* Стенд ноль не меряет: снятый ~STOP может крутить мотор (AUDIT H-1),
   и ноль, замеренный под током, врал бы во всех кадрах до следующей
   стоянки */
void test_bench_does_not_zero_current(void) {
    printf("--- test_bench_does_not_zero_current ---\n");
    power_on(10, 10);
    settle();                                     /* датчиков ещё нет: 0 */
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(20);
    adc[ANALOG_CURRENT_LEFT] = 512; adc[ANALOG_CURRENT_RIGHT] = 512;
    uint8_t bits = (uint8_t)(BIT(HC595_BIT_STOP_RIGHT));
    for (int i = 0; i < 10; i++) { send(CMD_BENCH_OUTPUTS, &bits, 1); ticks(10); }
    ASSERT_TRUE(app_control_get_faults() & CONTROL_FAULT_BENCH, "стенд держится");
    telemetry_packet_t t = tlm();
    ASSERT_EQ(TLM_CURRENT_NO_DATA, t.current_ma_l, "на стенде ноль не замерен");
    ASSERT_EQ(TLM_CURRENT_NO_DATA, t.current_ma_r, "и справа");
    ticks(40);                                    /* стенд истёк: 300 мс без повтора */
    ASSERT_EQ(0, app_control_get_faults() & CONTROL_FAULT_BENCH, "стенд погас");
    ticks((int)(SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH));
    t = tlm();
    ASSERT_EQ(0, t.current_ma_l, "без стенда ноль замерен");
}

/* Связь, запись настроек, счётчики */
void test_telemetry_link_save_and_counters(void) {
    printf("--- test_telemetry_link_save_and_counters ---\n");
    power_on(10, 10);
    settle();
    uint8_t remote = 0x01;
    send(CMD_LINK_STATUS, &remote, 1); ticks(1);
    telemetry_packet_t t = tlm();
    ASSERT_EQ(LINK_PEER_ALIVE, peer_of(&t), "пульт на связи");
    ASSERT_TRUE(t.lever_link & TLM_LINK_REMOTE, "телефон подключён");
    ticks(60);                                    /* 600 мс тишины */
    t = tlm();
    ASSERT_EQ(LINK_PEER_LOST, peer_of(&t), "пульт замолчал дольше 500 мс");
    ASSERT_TRUE(t.faults & CONTROL_FAULT_LINK_LOST, "и бит faults");

    send(CMD_SAVE_SETTINGS, NULL, 0); ticks(1);
    ASSERT_TRUE(tlm().state & TLM_STATE_SAVING, "SAVE: запись идёт в фоне");
    ticks(400);
    ASSERT_EQ(0, tlm().state & TLM_STATE_SAVING, "запись кончилась");

    uint8_t junk[] = { 0x00, 0x03, 0x11, 0x22, 0x00 };   /* короче минимума */
    for (unsigned i = 0; i < sizeof(junk); i++) rx[rx_len++] = junk[i];
    send(CMD_PING, NULL, 0);                      /* ответ не влезет: кольцо полно */
    tx_full = 1;
    tick_ms = 35; ticks(1); tick_ms = 10;
    tx_full = 0;
    enc_pulses[ENCODER_LEFT] = 45; enc_pulses[ENCODER_RIGHT] = 44;
    ticks(10);                                    /* svc_speed_update раз в 100 мс */
    pca_dead = 1; ticks(10); pca_dead = 0;
    t = tlm();
    ASSERT_EQ(1, t.rx_bad_frames, "битый кадр посчитан");
    ASSERT_EQ(1, t.tx_dropped, "потерянный кадр PONG посчитан протоколом");
    ASSERT_EQ(1, t.late_steps, "такт 35 мс — опоздание");
    ASSERT_EQ(35, t.longest_step_ms, "самый длинный — 35 мс");
    ASSERT_EQ(45, t.pulses_l, "импульсы левого");
    ASSERT_EQ(44, t.pulses_r, "импульсы правого");
    ASSERT_TRUE(t.pca9535_faults > 0, "отказы PCA9535 посчитаны");
    ASSERT_EQ(PCA9535_LINK_FAULT, (t.sensors & TLM_SENSORS_PCA_MASK) >> TLM_SENSORS_PCA_SHIFT,
              "последний обмен не удался");
}

/* Источник настроек после перезагрузки: записанный блок — LOADED,
   поле вне границ — заменено, и это видно */
void test_telemetry_settings_source(void) {
    printf("--- test_telemetry_settings_source ---\n");
    power_on(10, 10);
    settle();
    send(CMD_SAVE_SETTINGS, NULL, 0); ticks(400);
    ASSERT_TRUE(acked(CMD_SAVE_SETTINGS), "SAVE подтверждён");
    reset_cause_mock = HAL_RESET_EXTERNAL | HAL_RESET_RAM_KEPT;
    mcu_reset();
    telemetry_packet_t t = tlm();
    ASSERT_EQ(SETTINGS_SRC_LOADED, t.settings_source & TLM_SETTINGS_SRC_MASK, "блок принят");
    ASSERT_EQ(HAL_RESET_EXTERNAL | HAL_RESET_RAM_KEPT, t.reset_cause,
              "сброс по DTR: вывод RESET, ОЗУ уцелело");

    /* Портим темп в EEPROM в обход реестра: CRC пересчитывает SAVE.
       SAVE — только на стоянке, а после сброса она известна не сразу. */
    settle();
    cfg_settings_get_mutable()->profiles[DRIVE_MODE_ECO].decel_rate = 1;
    send(CMD_SAVE_SETTINGS, NULL, 0); ticks(400);
    ASSERT_TRUE(acked(CMD_SAVE_SETTINGS), "SAVE подтверждён");
    mcu_reset();
    t = tlm();
    ASSERT_EQ(SETTINGS_SRC_LOADED, t.settings_source & TLM_SETTINGS_SRC_MASK, "блок принят");
    ASSERT_EQ(1, t.settings_source >> TLM_SETTINGS_FIXED_SHIFT, "одно поле заменено");
    ASSERT_EQ((int)(offsetof(settings_t, profiles) + DRIVE_MODE_ECO * sizeof(drive_profile_t)
                    + offsetof(drive_profile_t, decel_rate)),
              t.settings_repaired, "и это decel_rate Eco");
}

/* Такт управления опоздал. Планировщик обещает «не чаще 10 мс»; такт
   длиннее двух периодов — пропущенный такт, и рампа в нём режет рост
   (SVC_RAMP_DT_UP_MAX_MS, ADR-0037). Телеметрия v4 показывает, сколько
   таких тактов было с включения и какой самый длинный: перегрузка цикла
   должна быть видна, а не угадываться по поведению машины. */
void test_late_steps_counted(void) {
    printf("--- test_late_steps_counted ---\n");
    power_on(0, 0);
    ticks(100);
    ASSERT_EQ(0, app_control_late_steps(), "такты по 10 мс: опозданий нет");
    ASSERT_EQ(10, app_control_longest_step_ms(), "самый длинный такт 10 мс");

    tick_ms = 20; ticks(1);
    ASSERT_EQ(0, app_control_late_steps(), "20 мс: рампа рост ещё не режет, не опоздание");
    tick_ms = 21; ticks(1);
    ASSERT_EQ(1, app_control_late_steps(), "21 мс: пропущен такт");
    ASSERT_EQ(21, app_control_longest_step_ms(), "самый длинный 21 мс");
    tick_ms = 400; ticks(1);
    ASSERT_EQ(2, app_control_late_steps(), "400 мс: ещё одно опоздание");
    ASSERT_EQ(255, app_control_longest_step_ms(), "длиннее 255 мс показывается как 255");
    tick_ms = 10; ticks(10);
    ASSERT_EQ(2, app_control_late_steps(), "счётчик сам не обнуляется");
    ASSERT_EQ(255, app_control_longest_step_ms(), "максимум тоже");

    mcu_reset();
    ticks(1);
    ASSERT_EQ(0, app_control_late_steps(), "после сброса MCU счёт с нуля");
    ASSERT_EQ(10, app_control_longest_step_ms(), "и максимум тоже");
}

/* ====================================================================
 *  Реле питания моторов (решение владельца 06.12.2026, ADR-0039)
 * ==================================================================== */

#define MOTOR_RELAYS (PCA9535_OUT_RELAY_LEFT | PCA9535_OUT_RELAY_RIGHT)

void test_motor_relays_follow_supervisor(void) {
    printf("--- test_motor_relays_follow_supervisor ---\n");
    /* Пока супервизор не разрешил ехать, у моторов нет питания: полный
       газ от молчащего MCU (AUDIT H-1) на этом отрезке безвреден. */
    power_on(900, 10);                 /* газ в полу при включении */
    ticks(100);
    ASSERT_EQ(0, relays(), "газ в полу при включении — реле выключены");

    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);   /* фильтр спадает, потом 0,2 с покоя */
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "блокировка снята");
    ASSERT_EQ(MOTOR_RELAYS, relays(), "блокировка снята — реле моторов включены");
    ASSERT_EQ(0, relays() & PCA9535_OUT_RELAY_EPS, "реле руля выключено: усилителя руля нет");

    /* E-STOP на ходу: реле держатся, пока ШИМ спадает и колёса крутятся,
       — разрыв под током жжёт контакты; на стоянке — выключаются. */
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(200);
    send(CMD_EMERGENCY_STOP, NULL, 0); ticks(50);
    ASSERT_EQ(0, pwm_out, "E-STOP: ШИМ ноль");
    ASSERT_EQ(MOTOR_RELAYS, relays(), "колёса ещё крутятся — реле держатся");
    enc_mode = ENC_STOPPED; ticks(20);
    ASSERT_EQ(0, relays(), "E-STOP и стоянка — питание моторов снято");

    /* Снятие E-STOP: только при отпущенном газе, затем блокировка старта */
    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    tx_len = 0;
    send(CMD_ESTOP_RELEASE, NULL, 0); ticks(1);
    ASSERT_TRUE(acked(CMD_ESTOP_RELEASE), "E-STOP снят");
    /* Газ отпущен уже 0,5 с — дольше сторожа, поэтому «ехать» разрешено
       в том же такте (ADR-0030), и питание моторов возвращается сразу. */
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "газ отпущен давно — сразу «ехать»");
    ASSERT_EQ(MOTOR_RELAYS, relays(), "и реле моторов снова включены");
}

/* Разрешение запуска (ADR-0048): с включённой настройкой машина после
   включения стоит без питания моторов, что бы ни делали педали, пока
   пульт не разрешит запуск. Дальше — обычная блокировка старта. */
void test_start_lock_keeps_motors_unpowered(void) {
    printf("--- test_start_lock_keeps_motors_unpowered ---\n");
    power_on(10, 10);
    settle();                          /* датчики сказали «стоим»: SAVE можно */
    set8((uint16_t)offsetof(settings_t, start_lock), 1);
    tx_len = 0;
    send(CMD_SAVE_SETTINGS, NULL, 0);
    ticks(400);                        /* фоновая запись (ADR-0034) */
    ASSERT_TRUE(acked(CMD_SAVE_SETTINGS), "настройка сохранена");
    mcu_reset();                       /* включение с настройкой */
    ticks(50);
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "после включения запуск не разрешён");
    adc[ANALOG_PEDAL_GAS] = 900; ticks(300);
    ASSERT_EQ(0, pwm_out, "газ в полу 3 с — ШИМ ноль");
    ASSERT_EQ(0, relays(), "питания моторов нет");
    telemetry_packet_t t = tlm();
    ASSERT_EQ(SAFETY_START_LOCK, safety_of(&t), "в телеметрии — «запуск не разрешён» (3)");

    tx_len = 0;
    send(CMD_UNLOCK, NULL, 0); ticks(1);
    ASSERT_TRUE(acked(CMD_UNLOCK), "UNLOCK подтверждён");
    ticks(100);
    ASSERT_EQ(0, pwm_out, "газ всё ещё в полу — блокировка старта держит (ADR-0030)");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "газ отпущен — можно ехать");
    ASSERT_EQ(MOTOR_RELAYS, relays(), "питание моторов подано");

    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(100);
    tx_len = 0;
    send(CMD_LOCK, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_NOT_STOPPED, last_nack(CMD_LOCK), "на ходу LOCK — отказ, машина едет");
    ASSERT_TRUE(pwm_out > 0, "едем дальше");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(100); enc_mode = ENC_STOPPED; ticks(50);
    tx_len = 0;
    send(CMD_LOCK, NULL, 0); ticks(1);
    ASSERT_TRUE(acked(CMD_LOCK), "на стоянке LOCK принят");
    ticks(10);
    ASSERT_EQ(0, relays(), "питание моторов снято");
}

/* ====================================================================
 *  Потеря связи с пультом (ADR-0006, решение владельца 06.12.2026)
 * ==================================================================== */

/** n тактов; пульт шлёт LINK_STATUS каждые 200 мс, а при газе > 0 —
    ещё и виртуальный газ каждые 100 мс, как удерживаемую команду */
static void ticks_with_peer(int n, uint8_t flags, uint16_t vgas) {
    for (int i = 0; i < n; i++) {
        if (i % 20 == 0) { uint8_t f = flags; send(CMD_LINK_STATUS, &f, 1); }
        if (vgas && i % 10 == 0) {
            uint8_t g[2] = { (uint8_t)vgas, (uint8_t)(vgas >> 8) };
            send(CMD_SET_GAS_VIRTUAL, g, 2);
        }
        ticks(1);
    }
}

void test_phone_gone_releases_virtual_gas_at_once(void) {
    printf("--- test_phone_gone_releases_virtual_gas_at_once ---\n");
    /* Родитель ведёт машину с телефона, и телефон отключился от ESP32.
       Виртуальный газ снимается в тот же такт, не дожидаясь сторожа
       педали (200 мс). */
    power_on(10, 10);
    settle();
    ticks_with_peer(100, LINK_STATUS_REMOTE, 900);
    ASSERT_TRUE(svc_pedals_get_gas_uart() > 0, "виртуальный газ держится");
    uint8_t f = 0;
    send(CMD_LINK_STATUS, &f, 1); ticks(1);
    ASSERT_EQ(0, svc_pedals_get_gas_uart(), "телефон ушёл — виртуальный газ снят в тот же такт");
}

void test_peer_silent_stop_policy_holds(void) {
    printf("--- test_peer_silent_stop_policy_holds ---\n");
    /* Политика STOP: пульт замолчал — машина останавливается и стоит,
       пока связи нет, даже если ребёнок отпустит и снова нажмёт газ. */
    power_on(10, 10);
    uint8_t v = LINK_POLICY_STOP;
    ASSERT_EQ(PARAM_OK, cfg_settings_set_field((uint16_t)offsetof(settings_t, link_lost_policy), &v, 1),
              "политика STOP задана");
    settle();
    adc[ANALOG_PEDAL_GAS] = 900;
    ticks_with_peer(200, 0, 0);
    ASSERT_TRUE(pwm_out > 0, "пульт на связи — едем от физической педали");

    ticks(60);                          /* 0,6 с тишины: больше 500 мс */
    ASSERT_TRUE(app_control_get_faults() & CONTROL_FAULT_LINK_LOST, "в телеметрии: связь потеряна");
    ASSERT_EQ(0, app_control_get_target(), "цель — ноль");
    ticks(300);
    ASSERT_EQ(0, pwm_out, "машина встала");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_EQ(0, pwm_out, "отпустил и нажал газ — стоит, пока связи нет");

    adc[ANALOG_PEDAL_GAS] = 10;
    ticks_with_peer(50, 0, 0);
    ASSERT_EQ(0, app_control_get_faults() & CONTROL_FAULT_LINK_LOST, "пульт вернулся");
    adc[ANALOG_PEDAL_GAS] = 900;
    ticks_with_peer(100, 0, 0);
    ASSERT_TRUE(pwm_out > 0, "связь есть, газ был отпущен — снова едем");
}

void test_link_status_needs_payload(void) {
    printf("--- test_link_status_needs_payload ---\n");
    power_on(10, 10);
    tx_len = 0;
    send(CMD_LINK_STATUS, NULL, 0); ticks(1);
    ASSERT_EQ(ERR_BAD_PAYLOAD, last_nack(CMD_LINK_STATUS), "LINK_STATUS без флагов — NACK");
    tx_len = 0;
    uint8_t f = LINK_STATUS_REMOTE;
    send(CMD_LINK_STATUS, &f, 1); ticks(1);
    ASSERT_TRUE(acked(CMD_LINK_STATUS), "с флагами — ACK");
}

/* ====================================================================
 *  Рычаг P / R / 1 / 2 (ADR-0040)
 * ==================================================================== */

void test_lever_park_stops_and_cuts_power(void) {
    printf("--- test_lever_park_stops_and_cuts_power ---\n");
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(200);
    ASSERT_TRUE(pwm_out > 0, "едем в позиции 1");
    ASSERT_EQ(DRIVE_MODE_ECO, svc_mode_reported(), "режим — Eco");
    set_lever(PANEL_BIT_P); ticks(20);
    ASSERT_EQ(0, app_control_get_target(), "P на ходу — цель ноль, хоть газ в полу");
    ASSERT_EQ(DRIVE_MODE_NEUTRAL, svc_mode_reported(), "в телеметрии — Neutral");
    ticks(200);
    ASSERT_EQ(0, pwm_out, "ШИМ сведён к нулю");
    ASSERT_EQ(MOTOR_RELAYS, relays(), "колёса крутятся — реле держатся");
    enc_mode = ENC_STOPPED; ticks(20);
    ASSERT_EQ(0, relays(), "P и стоянка — питание моторов снято");

    /* Из P в 1 с газом в полу — не едем, пока газ не отпущен (ТЗ §6.4) */
    set_lever(PANEL_BIT_F1); ticks(100);
    ASSERT_EQ(0, pwm_out, "из P с газом в полу — стоим");
    ASSERT_EQ(0, relays(), "и питания нет: блокировка старта");
    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    ASSERT_EQ(MOTOR_RELAYS, relays(), "газ отпущен — питание подано");
    adc[ANALOG_PEDAL_GAS] = 900; ticks(100);
    ASSERT_TRUE(pwm_out > 0, "и поехали");
}

void test_lever_reverse_only_through_stop(void) {
    printf("--- test_lever_reverse_only_through_stop ---\n");
    const uint8_t DIR_BOTH = (uint8_t)(BIT(HC595_BIT_DIR_LEFT) | BIT(HC595_BIT_DIR_RIGHT));
    power_on(10, 10);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; enc_mode = ENC_MOVING; ticks(200);
    ASSERT_EQ(DRIVE, q595, "вперёд: DIR низкий");

    /* R на ходу, газ в полу: машина тормозит до остановки, DIR не трогается */
    set_lever(PANEL_BIT_R);
    int dir_flipped_while_moving = 0;
    for (int i = 0; i < 300; i++) {
        ticks(1);
        if ((q595 & DIR_BOTH) && pwm_out > 0) dir_flipped_while_moving = 1;
    }
    ASSERT_EQ(0, dir_flipped_while_moving, "DIR не меняется, пока ШИМ не ноль");
    ASSERT_EQ(0, pwm_out, "встали");
    enc_mode = ENC_STOPPED; ticks(30);
    ASSERT_EQ(DRIVE_MODE_REVERSE, svc_mode_reported(), "режим — Reverse");
    ASSERT_EQ(0, pwm_out, "газ всё ещё в полу — назад не едем: блокировка");

    adc[ANALOG_PEDAL_GAS] = 10; ticks(50);
    adc[ANALOG_PEDAL_GAS] = 900; ticks(200);
    ASSERT_TRUE(pwm_out > 0, "отпустил и нажал — едем назад");
    ASSERT_EQ(DRIVE | DIR_BOTH, q595, "DIR обоих колёс — назад");
    ASSERT_TRUE(pwm_out <= 300, "потолок Reverse — 300");
}

void test_lever_not_wired_stays_parked(void) {
    printf("--- test_lever_not_wired_stays_parked ---\n");
    /* Рычаг не подключён: ни одна позиция не выбрана — машина в P.
       Для стенда без рычага — BOARD_HAS_LEVER 0 (cfg_board.h). */
    power_on(10, 10);
    set_lever(-1);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(200);
    ASSERT_EQ(0, pwm_out, "газ в полу без рычага — стоим");
    ASSERT_EQ(LEVER_NONE, svc_mode_lever(), "рычаг: ни одной позиции");
    ASSERT_EQ(0, relays(), "питание моторов не подано");
}

void test_lever_unassigned_by_default_stays_parked(void) {
    printf("--- test_lever_unassigned_by_default_stays_parked ---\n");
    /* Плата из коробки или после обновления до v12: входы рычага не
       назначены. Замкнут прежний вход позиции 1, газ в полу — машина стоит
       в P, пока владелец не назначит входы, а телеметрия называет причину */
    lever_layout = 0;
    power_on(10, 10);
    set_lever(PANEL_BIT_F1);
    settle();
    adc[ANALOG_PEDAL_GAS] = 900; ticks(200);
    ASSERT_EQ(0, pwm_out, "входы не назначены — стоим");
    ASSERT_EQ(LEVER_CONFIG, svc_mode_lever(), "рычаг: входы настроены неверно");
    ASSERT_EQ(0, relays(), "питание моторов не подано");
    telemetry_packet_t tl = tlm();
    ASSERT_EQ(LEVER_CONFIG, tl.lever_link & TLM_LEVER_MASK, "в телеметрии — код 7");
    lever_layout = 1;
}

int main(void) {
    printf("=========================================\n");
    printf("  app_control (end-to-end) Unit Tests\n");
    printf("=========================================\n\n");

    test_safe_outputs_from_first_instant();
    test_595_latched_every_step();
    test_gas_held_at_power_up_does_not_drive();
    test_release_gas_returns_to_stop();
    test_estop_holds_against_gas();
    test_estop_release_rules();
    test_save_refused_while_driving();
    test_save_refused_on_first_tick_of_gas();
    test_bench_outputs_under_estop();
    test_bench_waits_when_speed_unknown();
    test_bench_at_known_standstill_and_motion();
    test_reset_defaults_at_standstill_rearms();
    test_virtual_gas_held_across_reset_does_not_drive();
    test_direction_polarity_only_at_standstill();
    test_bench_is_a_held_command();
    test_estop_latch_survives_mcu_reset();
    test_save_writes_in_background();
    test_promises_hold_at_registry_floors();
    test_stop_only_fields_refused_while_moving();
    test_promises_hold_on_slow_loop();
    test_motor_relays_follow_supervisor();
    test_start_lock_keeps_motors_unpowered();
    test_phone_gone_releases_virtual_gas_at_once();
    test_peer_silent_stop_policy_holds();
    test_link_status_needs_payload();
    test_lever_park_stops_and_cuts_power();
    test_lever_reverse_only_through_stop();
    test_lever_not_wired_stays_parked();
    test_lever_unassigned_by_default_stays_parked();
    test_late_steps_counted();
    test_telemetry_layout();
    test_telemetry_at_power_on();
    test_telemetry_follows_the_car();
    test_telemetry_link_save_and_counters();
    test_telemetry_current();
    test_telemetry_steer();
    test_bench_does_not_zero_current();
    test_telemetry_settings_source();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
