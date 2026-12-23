/**
 * @file test_app_protocol.c
 * @brief Парсер бинарного протокола: устойчивость к мусору и битым кадрам
 *
 * Пункт 11 очереди 2 docs/AUDIT.md. Парсер — единственная дверь, через
 * которую в контроллер попадают команды извне, и до сих пор он не был
 * покрыт ничем.
 *
 * Проверяется то, что случается на настоящей линии RS485 рядом с моторами:
 * помеха перед кадром, оборванный кадр, сошедшийся не тот CRC, байт 0xFF
 * в данных (дефект B-2 жил именно здесь).
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/app_protocol.h"
#include "../firmware/cfg_settings.h"
#include "../firmware/cfg_params.h"
#include "../firmware/util_crc.h"
#include "../firmware/util_cobs.h"
#include "../firmware/hal_adc.h"
#include "../firmware/hal_encoder.h"
#include "../firmware/svc_pedals.h"
#include "../firmware/svc_speed.h"
#include "../firmware/svc_safety.h"
#include "../firmware/svc_motor.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

/* ====================================================================
 *  Моки HAL
 * ==================================================================== */

/* Вход: что «пришло» по линии */
static uint8_t  rx[256];
static uint16_t rx_len, rx_pos;

/* Выход: что контроллер ответил */
static uint8_t  tx[256];
static uint16_t tx_len;

int16_t hal_uart_read(void) {
    if (rx_pos >= rx_len) return -1;
    return (int16_t)rx[rx_pos++];
}
static uint8_t tx_full;              /* кольцо передачи полно: кадр отвергнут */
uint8_t hal_uart_write_buf(const uint8_t *buf, uint8_t len) {
    if (tx_full) return 0;
    for (uint8_t i = 0; i < len && tx_len < sizeof(tx); i++) tx[tx_len++] = buf[i];
    return 1;
}
void    hal_uart_write(uint8_t d) { (void)hal_uart_write_buf(&d, 1); }
void    hal_uart_init(uint32_t b) { (void)b; }
uint8_t hal_uart_available(void) { return (uint8_t)(rx_len - rx_pos); }
void    hal_uart_flush_rx(void) { rx_pos = rx_len; }
uint16_t hal_uart_tx_dropped(void) { return 0; }

static uint32_t mock_millis_value;
uint32_t hal_system_millis(void) { return mock_millis_value; }
static uint8_t retained_value, retained_valid;
uint8_t hal_system_retained_read(uint8_t *v) { if (!retained_valid) return 0; *v = retained_value; return 1; }
void hal_system_retained_write(uint8_t v) { retained_value = v; retained_valid = 1; }

static uint16_t signal_value[ANALOG_SIGNAL_COUNT];
uint16_t hal_adc_read_signal(analog_signal_t s) {
    return (s < ANALOG_SIGNAL_COUNT) ? signal_value[s] : 0;
}
uint16_t hal_adc_read(uint8_t c) { (void)c; return 0; }
void     hal_adc_init(void) {}
void     hal_encoder_init(void) {}
void     hal_encoder_take(encoder_channel_t c, encoder_sample_t *out) {
    (void)c;
    out->period_us = 0; out->last_pulse_us = 0; out->pulses = 0; out->has_period = 0;
}
uint16_t hal_encoder_glitch_count(encoder_channel_t c) { (void)c; return 0; }
void     hal_encoder_set_min_period(uint16_t us) { (void)us; }
uint32_t hal_system_micros(void) { return mock_millis_value * 1000UL; }

static uint8_t mock_nvm[1024];
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) {
    if (a + l <= sizeof(mock_nvm)) memcpy(b, mock_nvm + a, l);
}
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) {
    if (a + l <= sizeof(mock_nvm)) memcpy(mock_nvm + a, b, l);
}
uint8_t hal_nvm_read_byte(uint16_t a) { return (a < sizeof(mock_nvm)) ? mock_nvm[a] : 0xFF; }
static int stuck_nvm_addr = -1;      /* изношенная ячейка: запись не держится */
void    hal_nvm_write_byte(uint16_t a, uint8_t d) {
    if (a < sizeof(mock_nvm) && (int)a != stuck_nvm_addr) mock_nvm[a] = d;
}

uint8_t hal_nvm_ready(void) { return 1; }
/* svc_motor: протоколу нужен только режим стенда — запоминаем вызовы */
static uint8_t bench_on_mock, bench_bits_mock;
void svc_motor_bench(uint8_t enable, uint8_t bits) { bench_on_mock = enable; bench_bits_mock = bits; }
uint8_t svc_motor_bench_active(void) { return bench_on_mock; }
uint8_t svc_motor_bench_bits(void) { return bench_on_mock ? bench_bits_mock : 0; }

/* ====================================================================
 *  Помощники
 * ==================================================================== */

static void reset_all(void) {
    memset(mock_nvm, 0xFF, sizeof(mock_nvm));
    memset(signal_value, 0, sizeof(signal_value));
    rx_len = rx_pos = tx_len = 0;
    mock_millis_value = 1000;
    retained_valid = 0;                  /* подача питания */
    cfg_settings_init();
    svc_pedals_init();
    svc_speed_init();
    svc_safety_init();
    svc_safety_update(0);                /* газ отпущен… */
    mock_millis_value += svc_safety_release_ms();
    svc_safety_update(0);                /* …дольше паузы блокировки: DRIVE */
    svc_safety_outputs(0, 0, SPEED_MOTION_STOPPED);   /* стоим */
    bench_on_mock = bench_bits_mock = 0;
    app_protocol_set_telemetry_source(NULL);
    app_protocol_init();
}

static void feed(const uint8_t *bytes, uint16_t n) {
    for (uint16_t i = 0; i < n && rx_len < sizeof(rx); i++) rx[rx_len++] = bytes[i];
    /* Парсер берёт до 16 байт за вызов — гоняем, пока не кончатся */
    while (rx_pos < rx_len) app_protocol_update();
}

/** Собрать корректный кадр v3: COBS(cmd|payload|crc) и разделитель. */
static uint16_t build(uint8_t *out, uint8_t cmd, const uint8_t *payload, uint8_t plen) {
    uint8_t packet[PROTO_MAX_PACKET];
    uint8_t n = 0;
    packet[n++] = cmd;
    for (uint8_t i = 0; i < plen; i++) packet[n++] = payload[i];

    uint16_t crc = 0xFFFF;
    for (uint8_t i = 0; i < n; i++) crc = util_crc16_update(crc, packet[i]);
    packet[n++] = (uint8_t)(crc & 0xFF);
    packet[n++] = (uint8_t)(crc >> 8);

    int16_t enc = util_cobs_encode(packet, n, out, PROTO_MAX_ENCODED);
    if (enc < 0) return 0;
    out[enc] = PROTO_DELIMITER;
    return (uint16_t)(enc + 1);
}

/**
 * @brief Разобрать ответ контроллера и найти кадр с указанной командой
 *
 * Ответ разбирается ровно так же, как его разбирал бы веб: поток режется
 * по разделителю, каждая единица раскодируется и проверяется по CRC.
 * Тест не подглядывает в сырые байты — иначе он проверял бы не протокол,
 * а собственные представления о нём.
 *
 * @param cmd     Искомая команда ответа
 * @param out     Куда положить полезную нагрузку (может быть NULL)
 * @param out_len Куда положить её длину (может быть NULL)
 * @return 1 если найден
 */
static int find_response_ex(uint8_t cmd, uint8_t *out, uint8_t *out_len) {
    uint16_t start = 0;
    for (uint16_t i = 0; i < tx_len; i++) {
        if (tx[i] != PROTO_DELIMITER) continue;

        uint16_t unit_len = i - start;
        if (unit_len > 0 && unit_len <= PROTO_MAX_ENCODED) {
            uint8_t dec[PROTO_MAX_PACKET];
            int16_t n = util_cobs_decode(&tx[start], (uint8_t)unit_len, dec, sizeof(dec));
            if (n >= 3) {
                uint8_t body = (uint8_t)n - 2;
                uint16_t crc = 0xFFFF;
                for (uint8_t k = 0; k < body; k++) crc = util_crc16_update(crc, dec[k]);
                uint16_t got = (uint16_t)dec[body] | ((uint16_t)dec[body + 1] << 8);
                if (crc == got && dec[0] == cmd) {
                    if (out_len) *out_len = (uint8_t)(body - 1);
                    if (out) for (uint8_t k = 1; k < body; k++) out[k - 1] = dec[k];
                    return 1;
                }
            }
        }
        start = i + 1;
    }
    return 0;
}

static int find_response(uint8_t cmd) {
    return find_response_ex(cmd, 0, 0) ? 1 : -1;
}

/* ====================================================================
 *  Корректный обмен
 * ==================================================================== */

void test_ping_answered(void) {
    printf("--- test_ping_answered ---\n");
    reset_all();
    uint8_t f[8];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "на PING пришёл PONG");
}

void test_unknown_command_nacked(void) {
    printf("--- test_unknown_command_nacked ---\n");
    reset_all();
    uint8_t f[8];
    uint16_t n = build(f, 0x77, NULL, 0);
    feed(f, n);
    uint8_t pl[8]; uint8_t pl_len = 0;
    ASSERT_EQ(1, find_response_ex(RSP_NACK, pl, &pl_len),
              "неизвестная команда получила NACK, а не молчание");
    ASSERT_EQ(2, pl_len, "в отказе две байта: команда и код");
    ASSERT_EQ(0x77, pl[0], "отказ ссылается на исходную команду");
    ASSERT_EQ(ERR_UNKNOWN_CMD, pl[1], "код отказа — «неизвестная команда»");
}

/* ====================================================================
 *  Мусор и битые кадры
 * ==================================================================== */

void test_garbage_before_sync(void) {
    printf("--- test_garbage_before_sync ---\n");
    /* Мусор без разделителя — незакрытая единица обмена. Кадр,
       пришедший следом, закрывается своим разделителем и разбирается. */
    reset_all();
    uint8_t noise[5] = { 0x13, 0xFF, 0x7E, 0x01, 0x00 };
    feed(noise, 5);
    uint8_t f[8];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "помеха перед кадром не мешает разобрать кадр");
}

void test_bad_crc_dropped_silently(void) {
    printf("--- test_bad_crc_dropped_silently ---\n");
    reset_all();
    uint8_t f[PROTO_MAX_FRAME];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    /* Портим байт внутри кадра, не трогая разделитель: он на месте,
       поэтому граница кадра известна и повреждение локально. */
    f[1] ^= 0x55;
    if (f[1] == PROTO_DELIMITER) f[1] = 0x5A;
    feed(f, n);
    ASSERT_EQ(0, tx_len, "кадр с несошедшимся CRC отброшен без ответа");

    /* И парсер не заклинило */
    tx_len = 0;
    n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "следующий кадр разобран нормально");
}

void test_corruption_costs_only_its_own_frame(void) {
    printf("--- test_corruption_costs_only_its_own_frame ---\n");
    /*
     * Суть закрытия T-4 (ADR-0024). Пока разделитель кадра доходит,
     * повреждение остаётся внутри своего кадра: следующий разбирается
     * сразу, без потерь.
     *
     * Прежний формат этого не обеспечивал. Там длина кадра бралась из
     * поля LEN, и испорченный LEN заставлял парсер съесть до 61 чужого
     * байта — то есть повреждение одного байта уносило соседний кадр.
     * Теперь длины в кадре нет вовсе, границу задаёт разделитель,
     * которого внутри кадра не бывает.
     */
    reset_all();
    uint8_t f[PROTO_MAX_FRAME];

    /* Кадр с испорченной серединой: разделитель на месте */
    uint16_t n = build(f, CMD_PING, NULL, 0);
    f[1] ^= 0x7F;
    if (f[1] == PROTO_DELIMITER) f[1] = 0x3C;
    feed(f, n);
    ASSERT_EQ(0, tx_len, "испорченный кадр отброшен");

    /* Следующий кадр — сразу же, без промежуточного потерянного */
    n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0,
              "T-4: соседний кадр цел — повреждение не вышло за свои границы");
}

void test_lost_delimiter_costs_exactly_one_more_frame(void) {
    printf("--- test_lost_delimiter_costs_exactly_one_more_frame ---\n");
    /*
     * Честная граница возможностей COBS. Если передатчик оборвался на
     * середине кадра, разделитель в линию не ушёл — и сказать, что кадр
     * кончился, попросту нечему. Байты обрывка склеиваются со следующим
     * кадром, и он теряется вместе с ними.
     *
     * Что COBS всё же гарантирует: потеря ограничена ровно одним кадром,
     * и рассинхронизация не может продлиться дольше. Второй кадр после
     * обрыва разбирается всегда, при любых данных.
     *
     * Закрыть и этот случай может межкадровый таймаут поверх COBS —
     * молчание дольше времени передачи кадра означает конец кадра. Это
     * отдельное решение, оно не принято.
     */
    reset_all();
    uint8_t f[PROTO_MAX_FRAME];

    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, (uint16_t)(n - 1));             /* всё, кроме разделителя */
    ASSERT_EQ(0, tx_len, "оборванный кадр ответа не вызвал");

    n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(-1, find_response(RSP_PONG),
              "кадр, склеенный с обрывком, теряется — разделителя у обрывка не было");

    n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0,
              "но ровно через один кадр связь восстанавливается, и не позже");
}

void test_recovers_from_noise_in_the_middle_of_a_frame(void) {
    printf("--- test_recovers_from_noise_in_the_middle_of_a_frame ---\n");
    /* Половина кадра, помеха с байтом старой синхронизации 0xAA, затем
       разделитель. Прежний парсер мог принять 0xAA за начало кадра и
       уехать по ложной длине; здесь ложное начало невозможно в принципе. */
    reset_all();
    uint8_t f[PROTO_MAX_FRAME];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, (uint16_t)(n / 2));

    uint8_t noise[4] = { 0xAA, 0x3C, 0x7F, PROTO_DELIMITER };
    feed(noise, 4);

    n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0,
              "после помехи с разделителем следующий кадр разобран сразу");
}

void test_too_short_unit_rejected(void) {
    printf("--- test_too_short_unit_rejected ---\n");
    /* Поля длины в протоколе больше нет — длина следует из границ кадра.
       Осмысленный минимум: команда и два байта CRC. Всё короче — не кадр. */
    reset_all();
    uint8_t tiny[] = { 0x03, 0x11, 0x22, PROTO_DELIMITER };   /* два байта после разбора */
    feed(tiny, 4);
    ASSERT_EQ(0, tx_len, "кадр короче минимума отброшен без ответа");

    uint8_t f[PROTO_MAX_FRAME];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "и парсер остался рабочим");
}

/* Счётчик битых кадров уходит в телеметрию v4. Обнулившись после 65535,
   он показал бы «линия чистая» на самой шумной линии: замирает, как
   счётчик потерь передачи (util_ring). */
void test_bad_frame_counter_saturates(void) {
    printf("--- test_bad_frame_counter_saturates ---\n");
    reset_all();
    uint8_t tiny[] = { 0x03, 0x11, 0x22, PROTO_DELIMITER };
    for (uint32_t i = 0; i < 65535UL; i++) {
        rx_len = rx_pos = 0;
        feed(tiny, 4);
    }
    ASSERT_EQ(65535, app_protocol_bad_frames(), "65535 битых кадров посчитаны");
    rx_len = rx_pos = 0;
    feed(tiny, 4);
    ASSERT_EQ(65535, app_protocol_bad_frames(), "65536-й: счётчик замер, а не обнулился");
}

void test_empty_unit_is_not_an_error(void) {
    printf("--- test_empty_unit_is_not_an_error ---\n");
    /* Два разделителя подряд — пустая единица. Считать её испорченным
       кадром не за что: в линии просто ничего не было. */
    reset_all();
    uint8_t delims[4] = { PROTO_DELIMITER, PROTO_DELIMITER, PROTO_DELIMITER, PROTO_DELIMITER };
    feed(delims, 4);
    ASSERT_EQ(0, tx_len, "пустые единицы не вызывают ответа");

    uint8_t f[PROTO_MAX_FRAME];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "кадр после них разобран");
}

void test_oversized_unit_rejected(void) {
    printf("--- test_oversized_unit_rejected ---\n");
    /* Поток без разделителя длиннее любого возможного кадра. Приёмник
       обязан не переполнить буфер и восстановиться на разделителе. */
    reset_all();
    uint8_t flood[PROTO_MAX_ENCODED * 3];
    for (uint16_t i = 0; i < sizeof(flood); i++) flood[i] = (uint8_t)(i | 1);  /* без нулей */
    feed(flood, sizeof(flood));
    ASSERT_EQ(0, tx_len, "переросшая единица не породила ответа");

    uint8_t delim = PROTO_DELIMITER;
    feed(&delim, 1);

    uint8_t f[PROTO_MAX_FRAME];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0,
              "после переросшей единицы парсер разбирает следующий кадр");
}

/* ====================================================================
 *  B-2 на уровне протокола: байт 0xFF в данных
 * ==================================================================== */

void test_ff_byte_in_payload(void) {
    printf("--- test_ff_byte_in_payload ---\n");
    reset_all();
    /* Полный газ по UART: 1023 = 0xFF 0x03 — команда, которая раньше
       никогда не доходила, потому что 0xFF означал «буфер пуст». */
    uint8_t payload[2] = { 0xFF, 0x03 };
    uint8_t f[16];
    uint16_t n = build(f, CMD_SET_GAS_VIRTUAL, payload, 2);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "B-2: команда с байтом 0xFF дошла");
    ASSERT_EQ(1023, svc_pedals_get_gas_uart(), "B-2: и значение 1023 применилось целиком");
}

void test_ff_everywhere_in_payload(void) {
    printf("--- test_ff_everywhere_in_payload ---\n");
    reset_all();
    uint8_t payload[2] = { 0xFF, 0xFF };    /* 65535 — заведомо вне диапазона */
    uint8_t f[16];
    uint16_t n = build(f, CMD_SET_BRAKE_VIRTUAL, payload, 2);
    feed(f, n);
    ASSERT_EQ(1, tx_len > 0, "кадр из одних 0xFF в данных всё равно разобран");
}

/* ====================================================================
 *  Нулевой байт в данных: то, ради чего взят COBS
 * ==================================================================== */

void test_zero_byte_in_payload(void) {
    printf("--- test_zero_byte_in_payload ---\n");
    /* Разделитель кадра — 0x00, и он же встречается в данных постоянно:
       отпущенная педаль это 0x00 0x00. Кодирование обязано убрать его из
       кадра, иначе команда «отпустить газ» резала бы собственный кадр
       пополам. */
    reset_all();
    uint8_t payload[2] = { 0x00, 0x00 };    /* газ 0 */
    uint8_t f[16];
    uint16_t n = build(f, CMD_SET_GAS_VIRTUAL, payload, 2);

    for (uint16_t i = 0; i + 1 < n; i++) {
        ASSERT_EQ(0, f[i] == PROTO_DELIMITER ? 1 : 0,
                  "внутри кадра нет разделителя, хотя в данных одни нули");
    }
    ASSERT_EQ(PROTO_DELIMITER, f[n - 1], "разделитель стоит только в конце");

    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "команда с нулями в данных дошла");
    ASSERT_EQ(0, svc_pedals_get_gas_uart(), "и применилась: газ отпущен");
}

void test_zero_bytes_everywhere_in_a_long_payload(void) {
    printf("--- test_zero_bytes_everywhere_in_a_long_payload ---\n");
    /* Длинный кадр, набитый нулями вперемешку со значащими байтами:
       проверяем и отсутствие разделителя внутри, и обещанную прибавку
       ровно в один байт на кадр. */
    reset_all();
    uint8_t payload[PROTO_MAX_PAYLOAD];
    for (uint8_t i = 0; i < PROTO_MAX_PAYLOAD; i++) {
        payload[i] = (uint8_t)((i % 3 == 0) ? 0x00 : i);
    }
    uint8_t f[PROTO_MAX_FRAME];
    uint16_t n = build(f, CMD_SET_PARAM, payload, PROTO_MAX_PAYLOAD);

    /* build() собирает кадр без ведущего разделителя — так шлёт старый
       мост, и прошивка обязана такой кадр принимать. С ведущим 0x00
       (ADR-0032) в линии ровно PROTO_MAX_FRAME байт. */
    ASSERT_EQ(PROTO_MAX_FRAME - 1, n,
              "максимальный кадр без ведущего разделителя — PROTO_MAX_FRAME - 1 байт");
    int zeros_inside = 0;
    for (uint16_t i = 0; i + 1 < n; i++) if (f[i] == PROTO_DELIMITER) zeros_inside++;
    ASSERT_EQ(0, zeros_inside, "ни одного разделителя внутри самого длинного кадра");

    feed(f, n);
    ASSERT_EQ(1, tx_len > 0, "контроллер ответил — кадр разобран целиком");
}

/* ====================================================================
 *  Связка с реестром параметров
 * ==================================================================== */

void test_set_param_out_of_range_nacked(void) {
    printf("--- test_set_param_out_of_range_nacked ---\n");
    reset_all();
    /* brake_rate_max профиля ECO = 0 — отключение тормоза */
    uint16_t off = (uint16_t)(offsetof(settings_t, profiles)
                              + DRIVE_MODE_ECO * sizeof(drive_profile_t)
                              + offsetof(drive_profile_t, brake_rate_max));
    uint16_t before = cfg_settings_get_profile(DRIVE_MODE_ECO)->brake_rate_max;

    uint8_t payload[5] = { (uint8_t)(off & 0xFF), (uint8_t)(off >> 8), 2, 0x00, 0x00 };
    uint8_t f[16];
    uint16_t n = build(f, CMD_SET_PARAM, payload, 5);
    feed(f, n);

    int at = find_response(RSP_NACK);
    ASSERT_EQ(1, at >= 0, "S-3 через протокол: попытка обнулить тормоз получила NACK");
    ASSERT_EQ(before, cfg_settings_get_profile(DRIVE_MODE_ECO)->brake_rate_max,
              "S-3 через протокол: настройки не изменились");
}

void test_set_param_valid_acked(void) {
    printf("--- test_set_param_valid_acked ---\n");
    reset_all();
    uint16_t off = (uint16_t)offsetof(settings_t, pedal_gas_min);
    uint8_t payload[5] = { (uint8_t)(off & 0xFF), (uint8_t)(off >> 8), 2, 77, 0 };
    uint8_t f[16];
    uint16_t n = build(f, CMD_SET_PARAM, payload, 5);
    feed(f, n);
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "допустимое значение принято");
    ASSERT_EQ(77, cfg_settings_get()->pedal_gas_min, "и записано");
}

/* ====================================================================
 *  Два кадра подряд
 * ==================================================================== */

void test_two_frames_back_to_back(void) {
    printf("--- test_two_frames_back_to_back ---\n");
    reset_all();
    uint8_t stream[32];
    uint16_t n = build(stream, CMD_PING, NULL, 0);
    n += build(stream + n, CMD_PING, NULL, 0);
    feed(stream, n);

    /* Считаем ответы так же, как считал бы веб: по разделителям */
    int count = 0;
    uint16_t start = 0;
    for (uint16_t i = 0; i < tx_len; i++) {
        if (tx[i] != PROTO_DELIMITER) continue;
        uint8_t dec[PROTO_MAX_PACKET];
        int16_t d = util_cobs_decode(&tx[start], (uint8_t)(i - start), dec, sizeof(dec));
        if (d >= 3 && dec[0] == RSP_PONG) count++;
        start = i + 1;
    }
    ASSERT_EQ(2, count, "два кадра подряд дали два ответа");
}


/* ====================================================================
 *  Честные отказы (CLAUDE.md §7: не отвечать ACK на невыполненное)
 * ==================================================================== */

/** Найти NACK и вернуть его код ошибки; -1, если NACK нет. */
static int nack_code_for(uint8_t cmd) {
    uint8_t pl[8]; uint8_t pl_len = 0;
    if (!find_response_ex(RSP_NACK, pl, &pl_len) || pl_len != 2 || pl[0] != cmd) return -1;
    return pl[1];
}

void test_set_mode_is_not_implemented(void) {
    printf("--- test_set_mode_is_not_implemented ---\n");
    /* Режим из допустимого диапазона: раньше команда получала ACK и не
       делала ничего (AUDIT B-4). Пока режимов нет, честный ответ —
       «не реализовано», и веб обязан его показать. */
    reset_all();
    uint8_t f[16];
    uint8_t mode = DRIVE_MODE_SPORT;
    uint16_t n = build(f, CMD_SET_MODE, &mode, 1);
    feed(f, n);
    ASSERT_EQ(-1, find_response(RSP_ACK), "на смену режима нет ACK");
    ASSERT_EQ(ERR_NOT_IMPLEMENTED, nack_code_for(CMD_SET_MODE),
              "смена режима: NACK «не реализовано»");
}

void test_set_mode_out_of_range_still_bad_mode(void) {
    printf("--- test_set_mode_out_of_range_still_bad_mode ---\n");
    /* Неверный аргумент остаётся ошибкой аргумента: код «не реализовано»
       не должен маскировать испорченную команду. */
    reset_all();
    uint8_t f[16];
    uint8_t mode = DRIVE_MODE_COUNT;
    uint16_t n = build(f, CMD_SET_MODE, &mode, 1);
    feed(f, n);
    ASSERT_EQ(ERR_BAD_MODE, nack_code_for(CMD_SET_MODE),
              "режим вне таблицы: NACK «неверный режим»");
}

void test_set_telem_rate_is_not_implemented(void) {
    printf("--- test_set_telem_rate_is_not_implemented ---\n");
    /* Команда объявлена в протоколе и вызывается из веба, но не
       исполняется. Это не «неизвестная команда», а «не реализовано». */
    reset_all();
    uint8_t f[16];
    uint8_t hz = 10;
    uint16_t n = build(f, CMD_SET_TELEM_RATE, &hz, 1);
    feed(f, n);
    ASSERT_EQ(ERR_NOT_IMPLEMENTED, nack_code_for(CMD_SET_TELEM_RATE),
              "SET_TELEM_RATE: NACK «не реализовано»");
}

/* ====================================================================
 *  Ведущий разделитель (ADR-0032)
 * ==================================================================== */

void test_leading_delimiter_rescues_frame_after_fragment(void) {
    printf("--- test_leading_delimiter_rescues_frame_after_fragment ---\n");
    /* Обрывок кадра без закрывающего разделителя: так бывает, когда
       кольцо приёма переполнилось и последний байт потерян (AUDIT S-14).
       Без ведущего 0x00 следующий кадр склеится с обрывком и пропадёт,
       когда бы он ни пришёл. С ведущим 0x00 обрывок закрывается, и кадр,
       например E-STOP, проходит. */
    reset_all();
    uint8_t stream[32];
    uint16_t n = build(stream, CMD_PING, NULL, 0);
    n -= 2;                                 /* обрывок: хвост и разделитель потеряны */
    stream[n++] = PROTO_DELIMITER;          /* ведущий разделитель нового кадра */
    n += build(stream + n, CMD_EMERGENCY_STOP, NULL, 0);
    feed(stream, n);
    uint8_t pl[4]; uint8_t pl_len = 0;
    ASSERT_EQ(1, find_response_ex(RSP_ACK, pl, &pl_len), "кадр после обрывка получил ACK");
    ASSERT_EQ(CMD_EMERGENCY_STOP, pl[0], "подтверждён именно E-STOP");
}

void test_every_sent_frame_starts_with_delimiter(void) {
    printf("--- test_every_sent_frame_starts_with_delimiter ---\n");
    /* Правило симметрично: контроллер тоже открывает каждый кадр
       разделителем, чтобы потерянный хвост предыдущего не съел ответ
       (docs/ESP32_CONTRACT.md §2). Пустая единица между двумя 0x00
       приёмнику безвредна. */
    reset_all();
    uint8_t f[8];
    uint16_t n = build(f, CMD_PING, NULL, 0);
    feed(f, n);
    ASSERT_EQ(1, tx_len > 2, "ответ на PING отправлен");
    ASSERT_EQ(PROTO_DELIMITER, tx[0], "кадр открывается разделителем");
    ASSERT_EQ(PROTO_DELIMITER, tx[tx_len - 1], "и закрывается им же");
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "и по-прежнему разбирается как PONG");
}


/* ====================================================================
 *  E-STOP, стоянка, стенд, телеметрия по запросу (ADR-0028…0030)
 * ==================================================================== */

static void send_cmd(uint8_t cmd, const uint8_t *pl, uint8_t n) {
    uint8_t f[PROTO_MAX_FRAME];
    tx_len = 0;
    uint16_t len = build(f, cmd, pl, n);
    feed(f, len);
}

/** Довести фоновую запись настроек до конца, как это делают такты управления */
static void finish_save(void) {
    while (cfg_settings_save_busy()) cfg_settings_save_step();
    app_protocol_update();
}

/* Телеметрия v4 считает потерянные кадры протокола. Счётчик HAL считает
   отвергнутые блоки, а строки отладки пишутся по байту: каждый байт
   заставки, не влезший при старте, был бы «кадром», и веб показывал бы
   потери на исправной линии (ревью телеметрии v4). Протокол считает сам. */
void test_tx_drops_counted_per_frame(void) {
    printf("--- test_tx_drops_counted_per_frame ---\n");
    reset_all();
    ASSERT_EQ(0, app_protocol_tx_dropped(), "с запуска потерь нет");
    tx_full = 1;
    send_cmd(CMD_PING, NULL, 0);
    ASSERT_EQ(-1, find_response(RSP_PONG), "кольцо полно: PONG не ушёл");
    ASSERT_EQ(1, app_protocol_tx_dropped(), "один потерянный кадр — одна потеря");
    tx_full = 0;
    send_cmd(CMD_PING, NULL, 0);
    ASSERT_EQ(1, find_response(RSP_PONG) >= 0, "место есть — ушёл");
    ASSERT_EQ(1, app_protocol_tx_dropped(), "удачная отправка счётчик не трогает");
}

void test_estop_latches_beyond_pedal_watchdog(void) {
    printf("--- test_estop_latches_beyond_pedal_watchdog ---\n");
    /* AUDIT S-1: раньше E-STOP был виртуальным тормозом 1023, и через
       200 мс его снимал сторож педалей. Теперь — защёлка. */
    reset_all();
    send_cmd(CMD_EMERGENCY_STOP, NULL, 0);
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "E-STOP подтверждён");
    mock_millis_value += 5000;
    svc_pedals_update();
    svc_safety_update(0);
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "через 5 с E-STOP держится");
}

void test_estop_release_refused_with_gas(void) {
    printf("--- test_estop_release_refused_with_gas ---\n");
    reset_all();
    send_cmd(CMD_EMERGENCY_STOP, NULL, 0);
    uint8_t gas[2] = { 0x00, 0x02 };            /* виртуальный газ 512 */
    send_cmd(CMD_SET_GAS_VIRTUAL, gas, 2);
    svc_pedals_update();
    send_cmd(CMD_ESTOP_RELEASE, NULL, 0);
    ASSERT_EQ(ERR_GAS_PRESSED, nack_code_for(CMD_ESTOP_RELEASE), "газ нажат — отказ");
    ASSERT_EQ(SAFETY_ESTOP, svc_safety_get_state(), "E-STOP остался");
    uint8_t zero[2] = { 0, 0 };
    send_cmd(CMD_SET_GAS_VIRTUAL, zero, 2);
    svc_pedals_update();
    send_cmd(CMD_ESTOP_RELEASE, NULL, 0);
    uint8_t pl[4]; uint8_t pl_len = 0;
    ASSERT_EQ(1, find_response_ex(RSP_ACK, pl, &pl_len) && pl[0] == CMD_ESTOP_RELEASE,
              "газ отпущен — снят, ACK");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "после снятия — блокировка старта");
}

/* ADR-0048: LOCK — только на стоянке (остановить машину — это E-STOP),
   UNLOCK — всегда; разрешение не обходит блокировку старта (ADR-0030). */
void test_lock_only_at_standstill_unlock_always(void) {
    printf("--- test_lock_only_at_standstill_unlock_always ---\n");
    reset_all();
    svc_safety_outputs(250, 300, SPEED_MOTION_MOVING);
    send_cmd(CMD_LOCK, NULL, 0);
    ASSERT_EQ(ERR_NOT_STOPPED, nack_code_for(CMD_LOCK), "LOCK на ходу — отказ «только на стоянке»");
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "машина едет дальше");
    svc_safety_outputs(0, 0, SPEED_MOTION_STOPPED);
    send_cmd(CMD_LOCK, NULL, 0);
    uint8_t pl[4]; uint8_t pl_len = 0;
    ASSERT_EQ(1, find_response_ex(RSP_ACK, pl, &pl_len) && pl[0] == CMD_LOCK, "на стоянке — ACK");
    ASSERT_EQ(SAFETY_START_LOCK, svc_safety_get_state(), "запуск не разрешён");
    send_cmd(CMD_UNLOCK, NULL, 0);
    ASSERT_EQ(1, find_response_ex(RSP_ACK, pl, &pl_len) && pl[0] == CMD_UNLOCK, "UNLOCK — ACK");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "дальше — блокировка старта до отпускания газа");
}

void test_save_and_reset_only_at_standstill(void) {
    printf("--- test_save_and_reset_only_at_standstill ---\n");
    reset_all();
    svc_safety_outputs(250, 300, SPEED_MOTION_MOVING); /* ШИМ 250: едем */
    send_cmd(CMD_SAVE_SETTINGS, NULL, 0);
    ASSERT_EQ(ERR_NOT_STOPPED, nack_code_for(CMD_SAVE_SETTINGS), "SAVE на ходу — отказ");
    send_cmd(CMD_RESET_DEFAULTS, NULL, 0);
    ASSERT_EQ(ERR_NOT_STOPPED, nack_code_for(CMD_RESET_DEFAULTS), "сброс на ходу — отказ");
    svc_safety_outputs(0, 0, SPEED_MOTION_MOVING);    /* ШИМ 0, но катимся накатом */
    send_cmd(CMD_SAVE_SETTINGS, NULL, 0);
    ASSERT_EQ(ERR_NOT_STOPPED, nack_code_for(CMD_SAVE_SETTINGS), "накат — тоже не стоянка");
    svc_safety_outputs(0, 0, SPEED_MOTION_STOPPED);   /* стоим */
    send_cmd(CMD_SAVE_SETTINGS, NULL, 0);
    ASSERT_EQ(-1, find_response(RSP_ACK), "ACK не раньше, чем запись кончится (ADR-0034)");
    ASSERT_EQ(1, cfg_settings_save_busy(), "запись идёт в фоне");
    finish_save();
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "на стоянке SAVE принят: ACK по окончании записи");
    send_cmd(CMD_RESET_DEFAULTS, NULL, 0);
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "на стоянке сброс принят");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "после сброса — блокировка старта");
}

/** Команды, подтверждённые ACK, в порядке отправки ответов */
static uint8_t acked_in_order(uint8_t *out, uint8_t max) {
    uint8_t n_acks = 0;
    uint16_t start = 0;
    for (uint16_t i = 0; i < tx_len; i++) {
        if (tx[i] != PROTO_DELIMITER) continue;
        uint16_t unit_len = i - start;
        if (unit_len > 0 && unit_len <= PROTO_MAX_ENCODED) {
            uint8_t dec[PROTO_MAX_PACKET];
            int16_t n = util_cobs_decode(&tx[start], (uint8_t)unit_len, dec, sizeof(dec));
            if (n >= 4 && dec[0] == RSP_ACK && n_acks < max) out[n_acks++] = dec[1];
        }
        start = i + 1;
    }
    return n_acks;
}

/* Запись кончилась, ответ на SAVE ещё не ушёл, а в приёмнике уже лежит
   SET_PARAM. В EEPROM его значения нет, и порядок ответов обязан это
   говорить: сначала ACK на SAVE, потом ACK на SET. Раньше было наоборот,
   и новое значение выглядело сохранённым. */
void test_save_ack_precedes_later_set_param(void) {
    printf("--- test_save_ack_precedes_later_set_param ---\n");
    reset_all();
    send_cmd(CMD_SAVE_SETTINGS, NULL, 0);
    while (cfg_settings_save_busy()) cfg_settings_save_step();
    ASSERT_EQ(-1, find_response(RSP_ACK), "запись кончилась, ответа ещё нет");

    uint16_t off = (uint16_t)offsetof(settings_t, motor_deadzone);
    uint8_t pl[4] = { (uint8_t)(off & 0xFF), (uint8_t)(off >> 8), 1, 77 };
    send_cmd(CMD_SET_PARAM, pl, 4);
    uint8_t order[4] = { 0, 0, 0, 0 };
    ASSERT_EQ(2, acked_in_order(order, 4), "ответов два");
    ASSERT_EQ(CMD_SAVE_SETTINGS, order[0], "первым — ACK на SAVE");
    ASSERT_EQ(CMD_SET_PARAM, order[1], "за ним — ACK на SET_PARAM");
    ASSERT_EQ(77, cfg_settings_get()->motor_deadzone, "значение принято");
    cfg_settings_init();
    ASSERT_EQ(0, cfg_settings_get()->motor_deadzone == 77, "и в EEPROM его действительно нет");
}

/* Изношенная ячейка EEPROM: раньше SAVE оставался без ответа навсегда
   (AUDIT S-9). Теперь — отказ с кодом «память не записалась», и веб
   говорит, что после перезапуска будут умолчания. */
void test_save_on_worn_eeprom_is_nacked(void) {
    printf("--- test_save_on_worn_eeprom_is_nacked ---\n");
    reset_all();
    cfg_settings_get_mutable()->pedal_gas_min = 55;  /* меняем образ, чтобы было что писать */
    stuck_nvm_addr = 4;                              /* первый байт данных */
    send_cmd(CMD_SAVE_SETTINGS, NULL, 0);
    for (int i = 0; i < 5000 && cfg_settings_save_busy(); i++) cfg_settings_save_step();
    app_protocol_update();
    ASSERT_EQ(ERR_SAVE_FAILED, nack_code_for(CMD_SAVE_SETTINGS), "SAVE на изношенной ячейке — NACK 0x09");
    ASSERT_EQ(-1, find_response(RSP_ACK), "и никакого ACK");
    stuck_nvm_addr = -1;

    rx_len = rx_pos = tx_len = 0;
    send_cmd(CMD_SAVE_SETTINGS, NULL, 0);
    finish_save();
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "исправная память — снова ACK");
}

void test_set_param_rearms_interlock(void) {
    printf("--- test_set_param_rearms_interlock ---\n");
    reset_all();
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "до записи — можно ехать");
    uint8_t pl[5];
    uint16_t off = (uint16_t)offsetof(settings_t, motor_deadzone);
    pl[0] = (uint8_t)(off & 0xFF); pl[1] = (uint8_t)(off >> 8); pl[2] = 1; pl[3] = 25;
    send_cmd(CMD_SET_PARAM, pl, 4);
    ASSERT_EQ(1, find_response(RSP_ACK) >= 0, "параметр принят");
    ASSERT_EQ(SAFETY_LOCKED, svc_safety_get_state(), "запись настроек взвела блокировку");
}

void test_bench_only_under_estop(void) {
    printf("--- test_bench_only_under_estop ---\n");
    reset_all();
    uint8_t bits = 0x04;
    send_cmd(CMD_BENCH_OUTPUTS, &bits, 1);
    ASSERT_EQ(ERR_NEED_ESTOP, nack_code_for(CMD_BENCH_OUTPUTS), "без E-STOP стенд запрещён");
    ASSERT_EQ(0, bench_on_mock, "режим стенда не включился");
    send_cmd(CMD_EMERGENCY_STOP, NULL, 0);
    svc_safety_outputs(0, 0, SPEED_MOTION_STOPPED);
    send_cmd(CMD_BENCH_OUTPUTS, &bits, 1);
    ASSERT_EQ(1, bench_on_mock, "под E-STOP на стоянке — включён");
    ASSERT_EQ(0x04, bench_bits_mock, "с переданными битами");
    send_cmd(CMD_ESTOP_RELEASE, NULL, 0);
    ASSERT_EQ(0, bench_on_mock, "снятие E-STOP выключает стенд");
}

void test_bench_refusal_names_the_reason(void) {
    printf("--- test_bench_refusal_names_the_reason ---\n");
    /* E-STOP уже защёлкнут, но колёса ещё катятся: отказ должен говорить
       «не стоим» (0x06), а не «нужен E-STOP» (0x08) — его оператор уже
       нажал и видит (CLAUDE.md §7: показывать настоящую причину). */
    reset_all();
    send_cmd(CMD_EMERGENCY_STOP, NULL, 0);
    svc_safety_outputs(0, 0, SPEED_MOTION_MOVING);    /* ШИМ 0, катимся накатом */
    uint8_t bits = 0x04;
    send_cmd(CMD_BENCH_OUTPUTS, &bits, 1);
    ASSERT_EQ(ERR_NOT_STOPPED, nack_code_for(CMD_BENCH_OUTPUTS), "E-STOP есть, но катимся — 0x06");
    ASSERT_EQ(0, bench_on_mock, "режим стенда не включился");
}

/* Чтение настроек (развилка 7, решение владельца 09.12.2026): по номеру
   поля — описание из реестра, текущее значение и имя. Веб строит вкладку
   настроек из этих ответов и не знает раскладку settings_t сам. */
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static int32_t  rd32(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

void test_get_param_by_index(void) {
    printf("--- test_get_param_by_index ---\n");
    reset_all();
    uint8_t idx[2] = { 0, 0 };
    send_cmd(CMD_GET_PARAM, idx, 2);
    uint8_t pl[64]; uint8_t n = 0;
    ASSERT_EQ(1, find_response_ex(RSP_PARAM, pl, &n), "ответ RSP_PARAM");
    param_desc_t d;
    (void)cfg_params_field(0, &d);
    char name[CFG_PARAMS_NAME_MAX + 1];
    uint8_t name_len = cfg_params_field_name(0, name, sizeof(name));
    ASSERT_EQ(23 + name_len, n, "длина ответа: 23 байта и имя");
    ASSERT_EQ(0, rd16(pl + 0), "номер поля");
    ASSERT_EQ((int)cfg_params_field_count(), rd16(pl + 2), "всего полей");
    ASSERT_EQ(d.id, rd16(pl + 4), "id из реестра");
    ASSERT_EQ(d.offset, rd16(pl + 6), "смещение в settings_t");
    ASSERT_EQ(d.type, pl[8], "тип");
    ASSERT_EQ(d.flags, pl[9], "флаги");
    ASSERT_EQ(d.min, rd32(pl + 10), "нижняя граница");
    ASSERT_EQ(d.max, rd32(pl + 14), "верхняя граница");
    ASSERT_EQ(cfg_settings_get()->pedal_gas_min, rd32(pl + 18), "текущее значение");
    ASSERT_EQ(name_len, pl[22], "длина имени");
    ASSERT_EQ(0, memcmp(pl + 23, name, name_len), "имя — как в реестре");

    /* Записали — читается новое значение */
    uint8_t setp[5] = { (uint8_t)d.offset, (uint8_t)(d.offset >> 8), 2, 42, 0 };
    send_cmd(CMD_SET_PARAM, setp, 5);
    send_cmd(CMD_GET_PARAM, idx, 2);
    (void)find_response_ex(RSP_PARAM, pl, &n);
    ASSERT_EQ(42, rd32(pl + 18), "после записи читается новое значение");

    /* Поле профиля со знаком: имя с режимом и значение */
    uint16_t last = (uint16_t)(cfg_params_field_count() - 1);
    uint8_t lidx[2] = { (uint8_t)last, (uint8_t)(last >> 8) };
    send_cmd(CMD_GET_PARAM, lidx, 2);
    ASSERT_EQ(1, find_response_ex(RSP_PARAM, pl, &n), "последнее поле читается");
    name_len = cfg_params_field_name(last, name, sizeof(name));
    ASSERT_EQ(0, memcmp(pl + 23, name, name_len), "и его имя с режимом");

    uint16_t past = cfg_params_field_count();
    uint8_t pidx[2] = { (uint8_t)past, (uint8_t)(past >> 8) };
    send_cmd(CMD_GET_PARAM, pidx, 2);
    ASSERT_EQ(ERR_PARAM_RANGE, nack_code_for(CMD_GET_PARAM), "за последним полем — NACK 0x04");
    send_cmd(CMD_GET_PARAM, idx, 1);
    ASSERT_EQ(ERR_BAD_PAYLOAD, nack_code_for(CMD_GET_PARAM), "без номера — NACK 0x02");
}

/* Поле, которое прошивка не читает (ADR-0044): запись — NACK «не
   реализовано», в том числе на ходу; описание поля несёт флаг 0x10 */
void test_unused_param_not_implemented(void) {
    printf("--- test_unused_param_not_implemented ---\n");
    reset_all();
    int16_t kp = cfg_settings_get()->eps_kp;
    uint16_t off = (uint16_t)offsetof(settings_t, eps_kp);
    uint8_t setp[5] = { (uint8_t)off, (uint8_t)(off >> 8), 2, 44, 1 };
    send_cmd(CMD_SET_PARAM, setp, 5);
    ASSERT_EQ(ERR_NOT_IMPLEMENTED, nack_code_for(CMD_SET_PARAM), "eps_kp: NACK 0x05");
    ASSERT_EQ(kp, cfg_settings_get()->eps_kp, "значение не изменилось");
    ASSERT_EQ(SAFETY_DRIVE, svc_safety_get_state(), "отказ не взводит блокировку старта");

    /* Кривая педали профиля пишется только на стоянке, но она не действует
       вовсе: на ходу ответ тот же, а не «сначала остановитесь» */
    svc_safety_outputs(250, 300, SPEED_MOTION_MOVING);
    off = (uint16_t)(offsetof(settings_t, profiles) + DRIVE_MODE_ECO * sizeof(drive_profile_t)
                     + offsetof(drive_profile_t, pedal_curve));
    uint8_t setc[4] = { (uint8_t)off, (uint8_t)(off >> 8), 1, 1 };
    send_cmd(CMD_SET_PARAM, setc, 4);
    ASSERT_EQ(ERR_NOT_IMPLEMENTED, nack_code_for(CMD_SET_PARAM), "pedal_curve на ходу: тоже 0x05");

    /* Описание eps_kp: флаг «не используется» */
    char name[CFG_PARAMS_NAME_MAX + 1];
    uint16_t at = 0xFFFF;
    for (uint16_t i = 0; i < cfg_params_field_count(); i++) {
        (void)cfg_params_field_name(i, name, sizeof(name));
        if (strcmp(name, "eps_kp") == 0) at = i;
    }
    uint8_t idx[2] = { (uint8_t)at, (uint8_t)(at >> 8) };
    send_cmd(CMD_GET_PARAM, idx, 2);
    uint8_t pl[64]; uint8_t n = 0;
    ASSERT_EQ(1, find_response_ex(RSP_PARAM, pl, &n), "описание eps_kp читается");
    ASSERT_EQ(0x10, pl[9] & 0x10, "во флагах — «не используется»");
}

static void fake_telemetry(telemetry_packet_t *t) {
    memset(t, 0, sizeof(*t));
    t->faults = 0x0001;
    t->uptime_ms = 1234;
}

void test_get_telemetry(void) {
    printf("--- test_get_telemetry ---\n");
    reset_all();
    send_cmd(CMD_GET_TELEMETRY, NULL, 0);
    ASSERT_EQ(ERR_NOT_IMPLEMENTED, nack_code_for(CMD_GET_TELEMETRY),
              "без источника — «не реализовано», а не пустой ACK");
    app_protocol_set_telemetry_source(fake_telemetry);
    send_cmd(CMD_GET_TELEMETRY, NULL, 0);
    uint8_t pl[64]; uint8_t pl_len = 0;
    ASSERT_EQ(1, find_response_ex(RSP_TELEMETRY, pl, &pl_len), "по запросу пришла телеметрия");
    ASSERT_EQ((int)sizeof(telemetry_packet_t), pl_len, "полный пакет");
    /* Версия и режим по байту, 14 полей по 2 байта: faults — с 30-го
       (вся раскладка v4 — test_telemetry_layout в test_app_control.c) */
    ASSERT_EQ((int)offsetof(telemetry_packet_t, faults), 30, "faults на смещении 30");
    ASSERT_EQ(1, pl[30], "faults из источника");
}

int main(void) {
    printf("=========================================\n");
    printf("  app_protocol Unit Tests\n");
    printf("=========================================\n\n");

    test_ping_answered();
    test_unknown_command_nacked();
    test_garbage_before_sync();
    test_bad_crc_dropped_silently();
    test_corruption_costs_only_its_own_frame();
    test_lost_delimiter_costs_exactly_one_more_frame();
    test_recovers_from_noise_in_the_middle_of_a_frame();
    test_too_short_unit_rejected();
    test_bad_frame_counter_saturates();
    test_tx_drops_counted_per_frame();
    test_empty_unit_is_not_an_error();
    test_oversized_unit_rejected();
    test_ff_byte_in_payload();
    test_ff_everywhere_in_payload();
    test_zero_byte_in_payload();
    test_zero_bytes_everywhere_in_a_long_payload();
    test_set_param_out_of_range_nacked();
    test_set_param_valid_acked();
    test_two_frames_back_to_back();
    test_set_mode_is_not_implemented();
    test_set_mode_out_of_range_still_bad_mode();
    test_set_telem_rate_is_not_implemented();
    test_leading_delimiter_rescues_frame_after_fragment();
    test_every_sent_frame_starts_with_delimiter();
    test_estop_latches_beyond_pedal_watchdog();
    test_estop_release_refused_with_gas();
    test_lock_only_at_standstill_unlock_always();
    test_save_and_reset_only_at_standstill();
    test_save_ack_precedes_later_set_param();
    test_save_on_worn_eeprom_is_nacked();
    test_set_param_rearms_interlock();
    test_unused_param_not_implemented();
    test_bench_only_under_estop();
    test_bench_refusal_names_the_reason();
    test_get_telemetry();
    test_get_param_by_index();

    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
