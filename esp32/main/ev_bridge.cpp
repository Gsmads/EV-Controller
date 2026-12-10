/**
 * @file ev_bridge.cpp
 * @brief Задача моста: очередь событий → web_bridge (ADR-0046, ADR-0047)
 */
#include "ev_bridge.h"
#include "nano_uart.h"
#include "web_server.h"
#include "web_bridge.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "esp_log.h"

#include <string.h>

static const char *TAG = "ev_bridge";

enum { EV_NANO = 1, EV_OPEN, EV_CLOSE, EV_TEXT };

#define EV_DATA_MAX   256u    /* сообщение веба или кусок потока Nano */
#define EV_QUEUE_LEN  32u
#define LOG_EVERY_MS  10000u  /* сводка в консоль USB */

typedef struct {
    uint8_t  type;
    uint8_t  client;
    uint16_t len;
    char     data[EV_DATA_MAX];
} ev_event_t;

static StaticQueue_t s_qbuf;
static uint8_t       s_qstore[EV_QUEUE_LEN * sizeof(ev_event_t)];
static QueueHandle_t s_q;
static web_bridge_t  s_bridge;        /* только задача моста трогает его */
static volatile int  s_moving;
static volatile uint32_t s_dropped;   /* событий, не влезших в очередь */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void on_nano_send(const uint8_t *frame, uint16_t len, void *ctx)
{
    (void)ctx;
    nano_uart_write(frame, len);
}

static void on_web_send(uint8_t client, const char *json, size_t len, void *ctx)
{
    (void)ctx;
    web_ws_send(client, json, len);
}

/** Подключение и отключение вкладки терять нельзя — ждём места в очереди
    сколько угодно. Поток Nano и сообщения веба — не дольше 20 мс. */
static int post(uint8_t type, uint8_t client, const void *data, size_t len, TickType_t wait)
{
    ev_event_t ev;
    if (len > EV_DATA_MAX) return 0;
    ev.type = type;
    ev.client = client;
    ev.len = (uint16_t)len;
    if (len) memcpy(ev.data, data, len);
    if (xQueueSend(s_q, &ev, wait) != pdTRUE) {
        s_dropped = s_dropped + 1;
        return 0;
    }
    return 1;
}

void ev_bridge_nano_bytes(const uint8_t *data, size_t len)
{
    while (len > 0) {
        size_t n = (len > EV_DATA_MAX) ? EV_DATA_MAX : len;
        post(EV_NANO, 0, data, n, pdMS_TO_TICKS(20));
        data += n;
        len -= n;
    }
}

void ev_bridge_client_open(uint8_t client)  { post(EV_OPEN, client, 0, 0, portMAX_DELAY); }
void ev_bridge_client_close(uint8_t client) { post(EV_CLOSE, client, 0, 0, portMAX_DELAY); }

int ev_bridge_client_text(uint8_t client, const char *text, size_t len)
{
    return post(EV_TEXT, client, text, len, pdMS_TO_TICKS(20));
}

int ev_bridge_moving(void) { return s_moving; }

static void update_moving(void)
{
    const telemetry_packet_t *t = nano_link_telemetry(&s_bridge.link);
    s_moving = (nano_link_state(&s_bridge.link) == NANO_LINK_ALIVE && t &&
                !(t->state & TLM_STATE_STANDSTILL)) ? 1 : 0;
}

static void log_summary(void)
{
    static const char *const LINK[] = { "ещё не выходила на связь", "на связи", "молчит" };
    uint8_t st = nano_link_state(&s_bridge.link);
    ESP_LOGI(TAG, "Nano %s; пакетов %lu, ошибок CRC %lu, мусора %lu; страниц %u; потеряно событий %lu",
             st < 3 ? LINK[st] : "?",
             (unsigned long)s_bridge.rx.packets, (unsigned long)s_bridge.rx.crc_errors,
             (unsigned long)s_bridge.rx.junk, (unsigned)web_bridge_pages_open(&s_bridge),
             (unsigned long)s_dropped);
}

static void bridge_task(void *arg)
{
    (void)arg;
    static ev_event_t ev;             /* 260 байт — не на стеке */
    uint32_t last_log = now_ms();
    for (;;) {
        if (xQueueReceive(s_q, &ev, pdMS_TO_TICKS(10)) == pdTRUE) {
            uint32_t t = now_ms();
            switch (ev.type) {
            case EV_NANO:
                web_bridge_nano_rx(&s_bridge, (const uint8_t *)ev.data, ev.len, t);
                break;
            case EV_OPEN:
                web_bridge_client_open(&s_bridge, ev.client, t);
                break;
            case EV_CLOSE:
                web_bridge_client_close(&s_bridge, ev.client, t);
                break;
            case EV_TEXT:
                web_bridge_client_message(&s_bridge, ev.client, ev.data, ev.len, t);
                break;
            default:
                break;
            }
        }
        uint32_t t = now_ms();
        web_bridge_tick(&s_bridge, t);
        update_moving();
        if ((uint32_t)(t - last_log) >= LOG_EVERY_MS) {
            last_log = t;
            log_summary();
        }
    }
}

void ev_bridge_start(void)
{
    s_q = xQueueCreateStatic(EV_QUEUE_LEN, sizeof(ev_event_t), s_qstore, &s_qbuf);
    /* «Телефон подключён» — страница, которая держит управление (ADR-0047 E8) */
    web_bridge_init(&s_bridge, on_nano_send, NULL, on_web_send, NULL,
                    "UART TTL", NANO_UART_BAUD, WEB_REMOTE_CONTROLLER);
    xTaskCreate(bridge_task, "ev_bridge", 8192, NULL, 10, NULL);
    nano_uart_start();
}
