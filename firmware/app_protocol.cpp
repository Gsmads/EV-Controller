/**
 * @file app_protocol.cpp
 * @brief Реализация бинарного протокола (v2 — layered pedals)
 *
 * Парсер больше не конечный автомат. Кадры разделяются байтом 0x00,
 * которого внутри кадра не бывает по построению (COBS, ADR-0024), поэтому
 * разбор сводится к «копить до разделителя, раскодировать, проверить CRC».
 * Состояния «жду длину» и «жду N байт данных» исчезли, а вместе с ними и
 * дефект T-4: потеря части потока больше не уносит следующий кадр.
 *
 * Все UART-команды управления педалями идут через svc_pedals.
 * svc_pedals сам управляет watchdog'ом — если команды не приходят,
 * виртуальные педали сами сбрасываются в 0.
 *
 * @version 3.0.0
 */
#include "app_protocol.h"
#include "hal_uart.h"
#include "hal_system.h"
#include "cfg_settings.h"
#include "svc_pedals.h"
#include "svc_speed.h"
#include "svc_safety.h"
#include "cfg_params.h"
#include "svc_motor.h"
#include "svc_link.h"
#include "util_crc.h"
#include "util_cobs.h"

#include <stddef.h>  /* NULL */

/* ====================================================================
 *  Состояния парсера
 * ==================================================================== */

/* Парсер накапливает байты между разделителями. Состояния не нужны:
   единственное решение принимается на разделителе. */

/* ====================================================================
 *  Внутренние данные
 * ==================================================================== */

/* Приёмный буфер: закодированный кадр без разделителя.
   Раскодирование идёт прямо в нём — выход COBS всегда короче входа,
   а записи попадают в уже прочитанные байты (util_cobs.h). Это экономит
   отдельный буфер на 63 байта, что на 2 КБ ОЗУ заметно. */
static uint8_t  rx_buf[PROTO_MAX_ENCODED];
static uint8_t  rx_len;
static uint8_t  rx_too_long;      /* единица обмена уже длиннее кадра */
static uint16_t rx_bad_frames;
static uint16_t tx_dropped;     /* кадры протокола, не влезшие в кольцо передачи */

/** Учесть отброшенный кадр. Счётчик замирает на 65535, а не обнуляется:
    обнулившийся, он показал бы «линия чистая» на самой шумной линии. */
static void count_bad_frame(void)
{
    if (rx_bad_frames != 0xFFFFu) rx_bad_frames++;
}
static app_protocol_telemetry_fn telemetry_source = NULL;

/* ====================================================================
 *  Отправка пакетов
 * ==================================================================== */

static void send_packet(uint8_t cmd, const uint8_t *payload, uint8_t payload_len)
{
    if (payload_len > PROTO_MAX_PAYLOAD) {
        return;                 /* кадр такой длины протоколом не предусмотрен */
    }

    /* Буферы статические, а не на стеке: вместе это 128 байт, заметная
       доля стека AVR. Функция не реентерантна и из обработчиков прерываний
       не вызывается, поэтому один комплект на всех безопасен. */
    static uint8_t packet[PROTO_MAX_PACKET];
    static uint8_t frame[PROTO_MAX_FRAME];

    uint8_t n = 0;
    packet[n++] = cmd;
    for (uint8_t i = 0; i < payload_len; i++) {
        packet[n++] = payload[i];
    }

    uint16_t crc = 0xFFFF;
    for (uint8_t i = 0; i < n; i++) {
        crc = util_crc16_update(crc, packet[i]);
    }
    packet[n++] = (uint8_t)(crc & 0xFF);
    packet[n++] = (uint8_t)(crc >> 8);

    /* Ведущий разделитель закрывает обрывок, который мог остаться
       у приёмника от потерянных байт: без него обрывок съел бы этот кадр
       (ADR-0032). Пустая единица между двумя 0x00 приёмнику безвредна. */
    frame[0] = PROTO_DELIMITER;
    int16_t enc = util_cobs_encode(packet, n, &frame[1], PROTO_MAX_ENCODED);
    if (enc < 0) {
        /* Недостижимо: PROTO_MAX_ENCODED посчитан из PROTO_MAX_PACKET с
           учётом прибавки COBS. Молчать всё равно нельзя. */
        count_bad_frame();
        return;
    }
    frame[enc + 1] = PROTO_DELIMITER;

    /* Кадр уходит одним блоком: решение об отбрасывании принимается там,
       где известна его длина (ADR-0016). Побайтовая отправка при нехватке
       места оставила бы в линии обрывок. */
    if (!hal_uart_write_buf(frame, (uint8_t)(enc + 2))) {
        /* Кадр отвергнут целиком (DROP_PACKET). Считаем здесь, а не в HAL:
           счётчик HAL считает и байты отладочного текста. Замирает на 65535. */
        if (tx_dropped != 0xFFFFu) tx_dropped++;
    }
}

static void send_ack(uint8_t original_cmd)
{
    send_packet(RSP_ACK, &original_cmd, 1);
}

static void send_nack(uint8_t original_cmd, uint8_t error_code)
{
    uint8_t payload[2] = { original_cmd, error_code };
    send_packet(RSP_NACK, payload, 2);
}

/* ====================================================================
 *  Обработчики команд
 * ==================================================================== */

static void handle_set_gas_virtual(const uint8_t *payload, uint8_t len)
{
    if (len < 2) { send_nack(CMD_SET_GAS_VIRTUAL, ERR_BAD_PAYLOAD); return; }
    uint16_t v = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);
    svc_pedals_set_uart_gas(v);
    send_ack(CMD_SET_GAS_VIRTUAL);
}

static void handle_set_brake_virtual(const uint8_t *payload, uint8_t len)
{
    if (len < 2) { send_nack(CMD_SET_BRAKE_VIRTUAL, ERR_BAD_PAYLOAD); return; }
    uint16_t v = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);
    svc_pedals_set_uart_brake(v);
    send_ack(CMD_SET_BRAKE_VIRTUAL);
}

static void handle_set_mode(const uint8_t *payload, uint8_t len)
{
    if (len < 1) { send_nack(CMD_SET_MODE, ERR_BAD_PAYLOAD); return; }
    if (payload[0] >= DRIVE_MODE_COUNT) {
        send_nack(CMD_SET_MODE, ERR_BAD_MODE);
        return;
    }
    /* Автомата режимов ещё нет: машина всегда едет по профилю Eco.
       Раньше здесь был ACK, и веб показывал режим, которого нет (AUDIT
       B-4). Честный ответ — «не реализовано» (заход 2). */
    send_nack(CMD_SET_MODE, ERR_NOT_IMPLEMENTED);
}

static void handle_emergency_stop(void)
{
    /* E-STOP — состояние, а не значение педали (ADR-0029, AUDIT S-1).
       Раньше здесь ставился виртуальный тормоз 1023, и через 200 мс его
       снимал сторож педалей: при газе в полу машина снова разгонялась.
       Теперь защёлка держится, пока её не снимут командой при отпущенном
       газе. ШИМ сводит к нулю цикл управления максимальным темпом тормоза.
       Виртуальный газ обнуляется, чтобы после снятия он не вернулся сам. */
    svc_safety_estop();
    svc_pedals_set_uart_gas(0);
    send_ack(CMD_EMERGENCY_STOP);
}

static void handle_link_status(const uint8_t *payload, uint8_t len)
{
    /* Пульт объявляет себя и сообщает, подключён ли к нему телефон
       (ADR-0006). Шлёт раз в 200 мс и сразу при смене флага. */
    if (len < 1) { send_nack(CMD_LINK_STATUS, ERR_BAD_PAYLOAD); return; }
    svc_link_status(payload[0]);
    send_ack(CMD_LINK_STATUS);
}

static void handle_estop_release(void)
{
    if (!svc_safety_estop_release(svc_pedals_get_gas())) {
        send_nack(CMD_ESTOP_RELEASE, ERR_GAS_PRESSED);
        return;
    }
    svc_motor_bench(0, 0);          /* стенд живёт только под E-STOP */
    send_ack(CMD_ESTOP_RELEASE);
}

/* Разрешение запуска (ADR-0048). Пароль и доверенные устройства проверяет
   пульт (ESP32), Nano исполняет. UNLOCK не обходит блокировку старта:
   ехать — после отпускания газа (ADR-0030). */
static void handle_unlock(void)
{
    svc_safety_unlock();
    send_ack(CMD_UNLOCK);
}

static void handle_lock(void)
{
    /* На ходу — отказ: блокировка не останавливает машину, это делает
       E-STOP (ADR-0048 п. 6). */
    if (!svc_safety_is_standstill()) {
        send_nack(CMD_LOCK, ERR_NOT_STOPPED);
        return;
    }
    svc_safety_lock();
    send_ack(CMD_LOCK);
}

static void handle_bench_outputs(const uint8_t *payload, uint8_t len)
{
    if (len == 0) {                 /* выключить режим стенда */
        svc_motor_bench(0, 0);
        send_ack(CMD_BENCH_OUTPUTS);
        return;
    }
    /* Произвольные биты 595 — только под защёлкнутым E-STOP и на стоянке:
       BRAKE на ходу жжёт ключи драйвера (паспорт ZS-X11H), а снятый STOP
       при ненулевом ШИМ — это езда. Причины отказа разные, и оператор
       должен видеть настоящую: E-STOP он, может быть, уже нажал. */
    if (svc_safety_get_state() != SAFETY_ESTOP) {
        send_nack(CMD_BENCH_OUTPUTS, ERR_NEED_ESTOP);
        return;
    }
    /* Стенд — удерживаемая команда: клиент повторяет её, иначе через
       SVC_MOTOR_BENCH_TIMEOUT_MS стенд гаснет. Повтор тех же битов только
       продлевает их: выходы не меняются, а на замере M1 колесо крутят
       рукой, и проверка стоянки отвергла бы продление. */
    if (svc_motor_bench_active() && svc_motor_bench_bits() == payload[0]) {
        svc_motor_bench(1, payload[0]);
        send_ack(CMD_BENCH_OUTPUTS);
        return;
    }
    if (!svc_safety_is_standstill()) {
        send_nack(CMD_BENCH_OUTPUTS, ERR_NOT_STOPPED);
        return;
    }
    svc_motor_bench(1, payload[0]);
    send_ack(CMD_BENCH_OUTPUTS);
}

static void handle_release_control(void)
{
    /* Сброс обеих UART-педалей в 0 → управление возвращается к физическим */
    svc_pedals_release_uart();
    send_ack(CMD_RELEASE_CTRL);
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, int32_t v)
{
    uint32_t u = (uint32_t)v;
    p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
}

static_assert(RSP_PARAM_HEAD + CFG_PARAMS_NAME_MAX <= PROTO_MAX_PAYLOAD,
              "ответ RSP_PARAM с самым длинным именем влезает в кадр");

/**
 * Поле реестра по номеру: описание, текущее значение и имя (ADR-0042).
 * Только чтение — на ходу тоже можно.
 */
static void handle_get_param(const uint8_t *payload, uint8_t len)
{
    if (len < 2) { send_nack(CMD_GET_PARAM, ERR_BAD_PAYLOAD); return; }
    uint16_t index = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);

    param_desc_t d;
    if (!cfg_params_field(index, &d)) {
        send_nack(CMD_GET_PARAM, ERR_PARAM_RANGE);     /* за последним полем */
        return;
    }
    int32_t value = 0;
    const uint8_t *base = (const uint8_t *)cfg_settings_get();
    (void)cfg_params_decode(&d, base + d.offset, cfg_params_size(&d), &value);

    uint8_t out[RSP_PARAM_HEAD + CFG_PARAMS_NAME_MAX + 1];
    put16(&out[0], index);
    put16(&out[2], cfg_params_field_count());
    put16(&out[4], d.id);
    put16(&out[6], d.offset);
    out[8] = d.type;
    out[9] = d.flags;
    put32(&out[10], d.min);
    put32(&out[14], d.max);
    put32(&out[18], value);
    uint8_t name_len = cfg_params_field_name(index, (char *)&out[RSP_PARAM_HEAD],
                                             (uint8_t)(CFG_PARAMS_NAME_MAX + 1));
    out[22] = name_len;
    send_packet(RSP_PARAM, out, (uint8_t)(RSP_PARAM_HEAD + name_len));
}

static void handle_set_param(const uint8_t *payload, uint8_t len)
{
    if (len < 4) { send_nack(CMD_SET_PARAM, ERR_BAD_PAYLOAD); return; }

    uint16_t offset = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);
    uint8_t  size   = payload[2];

    if (size == 0 || size > 4 || (3 + size) > len) {
        send_nack(CMD_SET_PARAM, ERR_BAD_PAYLOAD);
        return;
    }

    param_desc_t desc;
    uint8_t known = cfg_params_find_by_offset(offset, &desc);

    /* Поле, которое прошивка не читает (ADR-0044): «не реализовано», и на
       ходу тоже — остановка его не оживит. */
    if (known && (desc.flags & PARAM_FLAG_UNUSED)) {
        send_nack(CMD_SET_PARAM, ERR_NOT_IMPLEMENTED);
        return;
    }

    /* Поля, смена которых на ходу опасна (полярность DIR — реверс под
       газом), пишутся только на стоянке. */
    if (known && (desc.flags & PARAM_FLAG_REQUIRES_STOP) && !svc_safety_is_standstill()) {
        send_nack(CMD_SET_PARAM, ERR_NOT_STOPPED);
        return;
    }

    uint8_t result = cfg_settings_set_field(offset, &payload[3], size);
    if (result != 0) {
        send_nack(CMD_SET_PARAM, result == PARAM_UNUSED ? ERR_NOT_IMPLEMENTED : ERR_PARAM_RANGE);
        return;
    }

    /* Любая смена настроек взводит блокировку старта (ADR-0030): новая
       калибровка может превратить отпущенную педаль в нажатую. */
    svc_safety_rearm();
    send_ack(CMD_SET_PARAM);
}

/* ACK на SAVE отправляется, когда фоновая запись завершилась: ACK
   на невыполненное действие запрещён (CLAUDE.md §7). */
static uint8_t save_ack_pending;

static void handle_save_settings(void)
{
    /* Запись идёт в фоне, по байту за такт (ADR-0034), и такт управления
       больше не замирает (AUDIT S-9). Ограничение «только на стоянке»
       оставлено: снять его — отдельное решение, а запись на ходу никому
       не нужна. */
    if (!svc_safety_is_standstill()) {
        send_nack(CMD_SAVE_SETTINGS, ERR_NOT_STOPPED);
        return;
    }
    cfg_settings_save_start();
    save_ack_pending = 1;
}

static void handle_reset_defaults(void)
{
    /* Сброс откатывает калибровку педалей и поднимает пониженный потолок
       профиля (AUDIT S-12): только на стоянке и с блокировкой старта. */
    if (!svc_safety_is_standstill()) {
        send_nack(CMD_RESET_DEFAULTS, ERR_NOT_STOPPED);
        return;
    }
    cfg_settings_reset_defaults();
    svc_safety_rearm();
    send_ack(CMD_RESET_DEFAULTS);
}

static void handle_get_telemetry(void)
{
    if (telemetry_source == NULL) {
        send_nack(CMD_GET_TELEMETRY, ERR_NOT_IMPLEMENTED);
        return;
    }
    telemetry_packet_t t;
    telemetry_source(&t);
    app_protocol_send_telemetry(&t);
}

static void handle_reset_odometer(void)
{
    svc_speed_reset_odometer();
    send_ack(CMD_RESET_ODOMETER);
}

/* ====================================================================
 *  Диспетчер команд
 * ==================================================================== */

static void dispatch_packet(const uint8_t *packet, uint8_t len)
{
    uint8_t cmd = packet[0];
    const uint8_t *payload = &packet[1];
    uint8_t payload_len = len - 1;

    switch (cmd) {
        case CMD_SET_GAS_VIRTUAL:   handle_set_gas_virtual(payload, payload_len);   break;
        case CMD_SET_BRAKE_VIRTUAL: handle_set_brake_virtual(payload, payload_len); break;
        case CMD_SET_MODE:          handle_set_mode(payload, payload_len);          break;
        case CMD_EMERGENCY_STOP:    handle_emergency_stop();                         break;
        case CMD_RELEASE_CTRL:      handle_release_control();                        break;
        case CMD_ESTOP_RELEASE:     handle_estop_release();                          break;
        case CMD_LINK_STATUS:       handle_link_status(payload, payload_len);       break;
        case CMD_UNLOCK:            handle_unlock();                                 break;
        case CMD_LOCK:              handle_lock();                                   break;
        case CMD_BENCH_OUTPUTS:     handle_bench_outputs(payload, payload_len);     break;
        case CMD_SET_PARAM:         handle_set_param(payload, payload_len);         break;
        case CMD_GET_PARAM:         handle_get_param(payload, payload_len);         break;
        case CMD_SAVE_SETTINGS:     handle_save_settings();                          break;
        case CMD_RESET_DEFAULTS:    handle_reset_defaults();                         break;
        case CMD_RESET_ODOMETER:    handle_reset_odometer();                         break;
        case CMD_GET_TELEMETRY:     handle_get_telemetry();                          break;
        case CMD_SET_TELEM_RATE:    send_nack(cmd, ERR_NOT_IMPLEMENTED);            break;
        case CMD_PING:              send_packet(RSP_PONG, NULL, 0);                 break;
        default:                    send_nack(cmd, ERR_UNKNOWN_CMD);                break;
    }
}

/* ====================================================================
 *  Парсер
 *
 *  Кадры разделяются байтом 0x00. Внутри кадра его не бывает: COBS
 *  убирает нули из данных (ADR-0024). Поэтому разбор состоит из двух
 *  правил, и ни одно из них ничего не угадывает:
 *    - не разделитель -> дописать в буфер;
 *    - разделитель    -> попытаться разобрать накопленное.
 *
 *  Отсюда и восстановление после сбоя: что бы ни пришло в линию, первый
 *  же 0x00 закрывает испорченную единицу, и следующий кадр разбирается
 *  с чистого места. Прежний парсер искал начало по байту 0xAA, который
 *  встречается в данных, и после оборванного кадра терял следующий
 *  (дефект T-4).
 * ==================================================================== */

static void parser_reset(void)
{
    rx_len = 0;
    rx_too_long = 0;
}

/**
 * @brief Разобрать накопленную единицу обмена
 *
 * Раскодирование идёт на месте, в rx_buf: выход COBS всегда короче входа.
 */
static void parser_take_unit(void)
{
    int16_t n = util_cobs_decode(rx_buf, rx_len, rx_buf, sizeof(rx_buf));

    /* Минимум осмысленного кадра — команда и две байта CRC */
    if (n < 3) {
        count_bad_frame();
        return;
    }

    uint8_t body = (uint8_t)n - 2;          /* команда и полезная нагрузка */

    uint16_t crc = 0xFFFF;
    for (uint8_t i = 0; i < body; i++) {
        crc = util_crc16_update(crc, rx_buf[i]);
    }
    uint16_t crc_received = (uint16_t)rx_buf[body] |
                            ((uint16_t)rx_buf[body + 1] << 8);

    if (crc != crc_received) {
        count_bad_frame();
        return;
    }

    svc_link_frame();               /* целый кадр — связь с пультом жива (ADR-0006) */
    dispatch_packet(rx_buf, body);
}

static void parser_feed(uint8_t byte)
{
    if (byte == PROTO_DELIMITER) {
        if (rx_too_long) {
            /* Единица обмена не могла быть кадром: она длиннее любого
               возможного. Разделитель её закрывает — следующий кадр
               начинается с чистого места. */
            count_bad_frame();
        } else if (rx_len > 0) {
            parser_take_unit();
        }
        /* rx_len == 0 означает два разделителя подряд: пустая единица,
           считать её испорченным кадром не за что. */
        parser_reset();
        return;
    }

    if (rx_too_long) return;                /* ждём разделителя */

    if (rx_len >= sizeof(rx_buf)) {
        rx_too_long = 1;
        return;
    }
    rx_buf[rx_len++] = byte;
}

/* ====================================================================
 *  Публичный API
 * ==================================================================== */

void app_protocol_init(void)
{
    parser_reset();
    rx_bad_frames = 0;
    tx_dropped = 0;
    save_ack_pending = 0;
}

void app_protocol_set_telemetry_source(app_protocol_telemetry_fn fn)
{
    telemetry_source = fn;
}

uint16_t app_protocol_bad_frames(void)
{
    return rx_bad_frames;
}

uint16_t app_protocol_tx_dropped(void)
{
    return tx_dropped;
}

void app_protocol_update(void)
{
    /* Фоновое сохранение завершилось — теперь ответ честный: ACK, если
       память приняла запись, иначе отказ (изношенная ячейка). Ответ
       уходит до разбора входящих: SET_PARAM из этого же вызова в EEPROM
       уже не попал, и его ACK обязан быть после ACK на SAVE. */
    if (save_ack_pending && !cfg_settings_save_busy()) {
        save_ack_pending = 0;
        if (cfg_settings_save_failed()) {
            send_nack(CMD_SAVE_SETTINGS, ERR_SAVE_FAILED);
        } else {
            send_ack(CMD_SAVE_SETTINGS);
        }
    }

    /* До 16 байт за вызов, чтобы не блокировать */
    uint8_t max_bytes = 16;
    while (max_bytes-- > 0) {
        int16_t byte = hal_uart_read();
        if (byte < 0) break;    /* B-2: пустота непредставима в данных */
        parser_feed((uint8_t)byte);
    }
}

void app_protocol_send_telemetry(const telemetry_packet_t *telem)
{
    send_packet(RSP_TELEMETRY, (const uint8_t *)telem, sizeof(telemetry_packet_t));
}
