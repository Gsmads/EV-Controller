/**
 * @file ev_bridge.cpp
 * @brief Задача моста: очередь событий → web_bridge (ADR-0046, ADR-0047);
 *        разрешение запуска: PIN и метки во флеше, простой по часам (ADR-0048)
 */
#include "ev_bridge.h"
#include "nano_uart.h"
#include "web_server.h"
#include "web_bridge.h"
#include "auth_store.h"
#include "rtc.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_random.h"

#include <string.h>

static const char *TAG = "ev_bridge";

enum { EV_NANO = 1, EV_OPEN, EV_CLOSE, EV_TEXT, EV_AUTH };

#define EV_DATA_MAX   256u    /* сообщение веба или кусок потока Nano */
#define EV_QUEUE_LEN  32u
#define LOG_EVERY_MS  10000u  /* сводка в консоль USB */
#define RTC_MARK_MS   30000u  /* отметка «машина включена» в часах: простой
                                 считается от неё, точность — эти 30 с */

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

/* Разрешение запуска: запрос страницы /wifi и ответ задачи моста */
static StaticSemaphore_t s_auth_lock_buf, s_auth_done_buf;
static SemaphoreHandle_t s_auth_lock;   /* запросы — по одному */
static SemaphoreHandle_t s_auth_done;   /* задача моста ответила */
static ev_auth_req_t     s_auth_req;
static ev_auth_resp_t    s_auth_resp;
static uint16_t s_grace_min;            /* минуты прощения из флеша */
static uint8_t  s_clock;                /* ev_clock_t при включении */
static uint8_t  s_marked = 0xFF;        /* с какой сессией была последняя отметка; 0xFF — не было */
static uint32_t s_last_mark;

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

/** Метки доверенных устройств: WiFi к этому времени включён, и esp_fill_random
    берёт настоящий шум радиотракта */
static void on_random(uint8_t *buf, size_t n, void *ctx)
{
    (void)ctx;
    esp_fill_random(buf, n);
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

/** Запрос страницы /wifi: проверка PIN — в ядре, вместе со счётом неверных */
static void auth_request(uint32_t t)
{
    const ev_auth_req_t *q = &s_auth_req;
    ev_auth_resp_t *r = &s_auth_resp;
    start_auth_t *a = &s_bridge.auth;
    r->result = EV_AUTH_DONE;
    if (q->op != EV_AUTH_INFO) {
        uint8_t c = start_auth_check_pin(a, q->pin, t);
        if (c == AUTH_WRONG) r->result = EV_AUTH_WRONG_PIN;
        else if (c == AUTH_LOCKED_OUT) r->result = EV_AUTH_PAUSE;
        else if (c == AUTH_NO_PIN) r->result = EV_AUTH_NO_PIN;
        else if (q->op == EV_AUTH_SET_PIN) {
            if (!start_auth_set_pin(a, q->new_pin)) r->result = EV_AUTH_BAD_VALUE;
            else ESP_LOGI(TAG, "PIN разрешения запуска сменён со страницы");
        } else if (q->op == EV_AUTH_FORGET) {
            start_auth_forget_tokens(a);
            ESP_LOGI(TAG, "Доверенные устройства забыты");
        } else if (q->op == EV_AUTH_REVOKE) {
            if (!start_auth_revoke(a, q->slot)) r->result = EV_AUTH_BAD_VALUE;
            else ESP_LOGI(TAG, "Доверенное устройство %u отозвано", (unsigned)q->slot);
        } else if (q->op == EV_AUTH_GRACE) {
            if (q->grace_min > AUTH_GRACE_MIN_MAX) r->result = EV_AUTH_BAD_VALUE;
            else if (!auth_set_grace_minutes(q->grace_min)) r->result = EV_AUTH_NOT_SAVED;
            else s_grace_min = q->grace_min;
        }
        /* PIN и метки — во флеш сразу: ответ «сохранено» должен быть правдой */
        if (a->dirty) {
            if (!auth_store_save(&a->store) && r->result == EV_AUTH_DONE) r->result = EV_AUTH_NOT_SAVED;
            a->dirty = 0;
        }
    }
    static const char HEX[] = "0123456789abcdef";
    r->devices = 0;
    for (uint8_t i = 0; i < AUTH_TOKENS_MAX; i++) {
        if (!(a->store.used & (1u << i))) continue;
        ev_auth_device_t *d = &r->dev[r->devices++];
        d->slot = i;
        memcpy(d->label, a->store.labels[i], AUTH_LABEL_LEN);
        d->label[AUTH_LABEL_LEN - 1] = 0;
        d->head[0] = HEX[a->store.tokens[i][0] >> 4];
        d->head[1] = HEX[a->store.tokens[i][0] & 15];
        d->head[2] = HEX[a->store.tokens[i][1] >> 4];
        d->head[3] = HEX[a->store.tokens[i][1] & 15];
        d->head[4] = 0;
    }
    r->session = start_auth_session(a);
    r->clock = s_clock;
    r->grace_min = s_grace_min;
}

/** Отметиться в часах: раз в RTC_MARK_MS и сразу, как разрешение дано или
    кончилось. Не записалось (часы не отвечают) — следующая попытка через
    RTC_MARK_MS: обмен по I2C не должен занимать задачу моста каждый такт. */
static void rtc_mark(uint32_t t)
{
    uint8_t session = start_auth_session(&s_bridge.auth);
    if (session == s_marked && (uint32_t)(t - s_last_mark) < RTC_MARK_MS) return;
    s_last_mark = t;
    s_marked = session;
    uint32_t now_s;
    if (rtc_now(&now_s) != RTC_NO_ANSWER) rtc_record_write(session, now_s);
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
            case EV_AUTH:
                auth_request(t);
                xSemaphoreGive(s_auth_done);
                break;
            default:
                break;
            }
        }
        uint32_t t = now_ms();
        web_bridge_tick(&s_bridge, t);
        update_moving();
        /* Новая метка доверенного устройства (после верного PIN) — во флеш */
        if (s_bridge.auth.dirty) {
            auth_store_save(&s_bridge.auth.store);
            s_bridge.auth.dirty = 0;
        }
        rtc_mark(t);
        if ((uint32_t)(t - last_log) >= LOG_EVERY_MS) {
            last_log = t;
            log_summary();
        }
    }
}

void ev_bridge_auth(const ev_auth_req_t *req, ev_auth_resp_t *resp)
{
    xSemaphoreTake(s_auth_lock, portMAX_DELAY);
    s_auth_req = *req;
    s_auth_req.pin[sizeof(s_auth_req.pin) - 1] = 0;
    s_auth_req.new_pin[sizeof(s_auth_req.new_pin) - 1] = 0;
    /* Задача моста не блокируется дольше записи во флеш: ждать её можно
       сколько угодно, и ответ не придёт в чужой запрос */
    post(EV_AUTH, 0, 0, 0, portMAX_DELAY);
    xSemaphoreTake(s_auth_done, portMAX_DELAY);
    *resp = s_auth_resp;
    xSemaphoreGive(s_auth_lock);
}

/** Продолжить ли разрешение после включения: часы и запись прошлого включения */
static uint8_t boot_grace(void)
{
    uint32_t now_s = 0, alive_s = 0;
    uint8_t was = 0;
    uint8_t st = rtc_now(&now_s);
    s_clock = (st == RTC_RUNNING) ? EV_CLOCK_RUNNING
            : (st == RTC_RESTARTED) ? EV_CLOCK_RESTARTED : EV_CLOCK_NONE;
    uint8_t rec = (st == RTC_RUNNING) ? rtc_record_read(&was, &alive_s) : 0;
    uint8_t g = start_auth_grace(st == RTC_RUNNING, rec, was, alive_s, now_s, s_grace_min);
    if (g) {
        ESP_LOGI(TAG, "Разрешение запуска продолжается: простой %lu с, прощается до %u мин",
                 (unsigned long)(now_s - alive_s), (unsigned)s_grace_min);
    } else if (st == RTC_RUNNING && rec && was && now_s >= alive_s) {
        ESP_LOGI(TAG, "Разрешение запуска — заново: простой %lu мин, прощается до %u мин",
                 (unsigned long)((now_s - alive_s) / 60u), (unsigned)s_grace_min);
    } else {
        ESP_LOGI(TAG, "Разрешение запуска — заново (%s)",
                 st != RTC_RUNNING ? "время простоя неизвестно"
                 : !rec ? "записи о прошлом включении нет"
                 : !was ? "в прошлый раз запуск не был разрешён" : "часы пошли назад");
    }
    return g;
}

void ev_bridge_start(void)
{
    static auth_store_t store;        /* 330 байт — не на стеке главной задачи */
    s_q = xQueueCreateStatic(EV_QUEUE_LEN, sizeof(ev_event_t), s_qstore, &s_qbuf);
    s_auth_lock = xSemaphoreCreateMutexStatic(&s_auth_lock_buf);
    s_auth_done = xSemaphoreCreateBinaryStatic(&s_auth_done_buf);
    /* «Телефон подключён» — страница, которая держит управление (ADR-0047 E8) */
    web_bridge_init(&s_bridge, on_nano_send, NULL, on_web_send, NULL,
                    "UART TTL", NANO_UART_BAUD, WEB_REMOTE_CONTROLLER);
    /* Разрешение запуска (ADR-0048): до WiFi — PIN первого включения
       создаётся из шума, пока радио не занято */
    auth_store_load(&store);
    s_grace_min = auth_grace_minutes();
    web_bridge_auth_setup(&s_bridge, &store, boot_grace(), on_random, NULL);
    xTaskCreate(bridge_task, "ev_bridge", 8192, NULL, 10, NULL);
    nano_uart_start();
}
