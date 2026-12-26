/**
 * @file ev_bridge.cpp
 * @brief Задача моста: очередь событий → web_bridge (ADR-0046, ADR-0047);
 *        разрешение запуска: PIN и метки во флеше, простой по часам (ADR-0048);
 *        свет: входы и реле KC868, настройки во флеше (ADR-0049)
 */
#include "ev_bridge.h"
#include "nano_uart.h"
#include "web_server.h"
#include "web_bridge.h"
#include "web_json.h"
#include "auth_store.h"
#include "rtc.h"
#include "kc868_io.h"
#include "lights_store.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"

#include <string.h>

static const char *TAG = "ev_bridge";

enum { EV_NANO = 1, EV_OPEN, EV_CLOSE, EV_TEXT, EV_REQ };
enum { REQ_AUTH = 1, REQ_LIGHTS };

#define EV_DATA_MAX   256u    /* сообщение веба или кусок потока Nano */
#define EV_QUEUE_LEN  32u
#define LOG_EVERY_MS  10000u  /* сводка в консоль USB */
#define RTC_MARK_MS   30000u  /* отметка «машина включена» в часах: простой
                                 считается от неё, точность — эти 30 с */
#define INPUT_POLL_MS    20u  /* опрос входов KC868: рычаг */
#define RELAY_REFRESH_MS 1000u /* реле переписываются и без перемен: сбой на шине не держится */
#define LIGHTS_SEND_MS   1000u /* состояние света вкладкам — при переменах и не реже раза в 1 с */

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
static uint8_t       s_via_ap[CTL_MAX_CLIENTS];  /* вкладка пришла через точку доступа машины */
static volatile int  s_pults_on_ap;   /* сколько таких */
static volatile uint32_t s_dropped;   /* событий, не влезших в очередь */

/* Снимок для дисплея (ADR-0054): пишет задача моста, читает задача дисплея */
static portMUX_TYPE  s_dash_mux = portMUX_INITIALIZER_UNLOCKED;
static dash_input_t  s_dash;

/* Запросы страниц (/wifi, /lights) к задаче моста: по одному, с ответом */
static StaticSemaphore_t s_req_lock_buf, s_req_done_buf;
static SemaphoreHandle_t s_req_lock;    /* запросы — по одному */
static SemaphoreHandle_t s_req_done;    /* задача моста ответила */
static uint8_t           s_req_kind;    /* REQ_* */
static ev_auth_req_t     s_auth_req;
static ev_auth_resp_t    s_auth_resp;
static ev_lights_req_t   s_lights_req;
static ev_lights_resp_t  s_lights_resp;
static uint16_t s_grace_min;            /* минуты прощения из флеша */
static uint8_t  s_clock;                /* ev_clock_t при включении */
static uint8_t  s_marked = 0xFF;        /* с какой сессией была последняя отметка; 0xFF — не было */
static uint32_t s_last_mark;

/* Свет (ADR-0049): только задача моста */
static lights_t s_lights;
static uint32_t s_inputs_at;
static uint8_t  s_relays_written = 0xFF; /* что записано в реле; 0xFF — ещё ничего */
static uint8_t  s_relays_failed;
static uint32_t s_relays_at;
static uint8_t  s_lights_force;          /* разослать состояние сейчас */
static uint32_t s_lights_sent_at;
static uint8_t  s_lights_sig[16];        /* что разослано: без фазы мигания */
static char     s_lights_json[512];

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

void ev_bridge_client_open(uint8_t client, uint8_t via_ap) { post(EV_OPEN, client, &via_ap, 1, portMAX_DELAY); }
void ev_bridge_client_close(uint8_t client) { post(EV_CLOSE, client, 0, 0, portMAX_DELAY); }

int ev_bridge_client_text(uint8_t client, const char *text, size_t len)
{
    return post(EV_TEXT, client, text, len, pdMS_TO_TICKS(20));
}

int ev_bridge_moving(void) { return s_moving; }
int ev_bridge_pults_on_ap(void) { return s_pults_on_ap; }

/** Кто и через какую сеть смотрит — для поиска домашней сети (ADR-0058) */
static void note_pult(uint8_t client, uint8_t via_ap)
{
    if (client >= CTL_MAX_CLIENTS) return;
    s_via_ap[client] = via_ap;
    int n = 0;
    for (unsigned i = 0; i < CTL_MAX_CLIENTS; i++) n += s_via_ap[i];
    s_pults_on_ap = n;
}

void ev_bridge_dash(dash_input_t *out)
{
    taskENTER_CRITICAL(&s_dash_mux);
    *out = s_dash;
    taskEXIT_CRITICAL(&s_dash_mux);
}

/** Собрать снимок для дисплея из ядра моста и света */
static void dash_publish(void)
{
    dash_input_t d;
    memset(&d, 0, sizeof(d));
    d.link = nano_link_state(&s_bridge.link);
    d.tlm = nano_link_telemetry_state(&s_bridge.link);
    d.tlm_major = nano_link_telemetry_major(&s_bridge.link);
    const telemetry_packet_t *t = nano_link_telemetry(&s_bridge.link);
    if (t) {
        d.drive_mode = t->drive_mode;
        d.state = t->state;
        d.lever_link = t->lever_link;
        d.sensors = t->sensors;
        d.faults = t->faults;
        d.speed_kmh_x10 = t->speed_kmh_x10;
        d.gas_effective = t->gas_effective;
    }
    d.lamps = s_lights.out;
    d.head_on = s_lights.head_on;
    d.remote = s_bridge.link.remote;
    taskENTER_CRITICAL(&s_dash_mux);
    s_dash = d;
    taskEXIT_CRITICAL(&s_dash_mux);
}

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
    ESP_LOGI(TAG, "Nano %s; пакетов %lu, ошибок CRC %lu, мусора %lu; страниц %u; потеряно событий %lu; "
                  "ОЗУ свободно %u, наименьшее %u",
             st < 3 ? LINK[st] : "?",
             (unsigned long)s_bridge.rx.packets, (unsigned long)s_bridge.rx.crc_errors,
             (unsigned long)s_bridge.rx.junk, (unsigned)web_bridge_pages_open(&s_bridge),
             (unsigned long)s_dropped,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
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

/* ==== Свет ==== */

/** Команда с телефона (из web_bridge, в задаче моста) */
static void on_lights(uint8_t client, const web_lights_cmd_t *c, void *ctx)
{
    (void)client;
    (void)ctx;
    uint32_t t = now_ms();
    if (c->head >= 0) lights_head(&s_lights, (uint8_t)c->head);
    if (c->mode >= 0) lights_head_mode(&s_lights, (uint8_t)c->mode);
    if (c->turn >= 0) lights_turn(&s_lights, (uint8_t)c->turn, t);
    if (c->park >= 0) lights_park(&s_lights, (uint8_t)c->park);
    s_lights_force = 1;                  /* и пустая команда — просьба прислать состояние */
}

/** Что показывает вкладкам состояние, без фазы мигания: иначе рассылка
    шла бы три раза в секунду, пока горит поворотник */
static void lights_sig(uint8_t sig[16])
{
    const lights_t *l = &s_lights;
    memset(sig, 0, 16);
    sig[0] = l->head_on;
    sig[1] = l->head_mode;
    sig[2] = flashlight_mode(&l->head);
    sig[3] = flashlight_busy(&l->head);
    sig[4] = l->turn;
    sig[5] = l->park;
    sig[6] = (uint8_t)(l->out & ~((1u << LIGHT_LEFT) | (1u << LIGHT_RIGHT)));
    sig[7] = l->stop_why;
    sig[8] = l->stalk_known ? l->stalk : 0;
    sig[9] = l->stalk_known;
    sig[10] = l->stalk_error;
    sig[11] = l->raw;
    sig[12] = l->raw_ok;
    sig[13] = l->test;
}

static void lights_step(uint32_t t)
{
    if ((uint32_t)(t - s_inputs_at) >= INPUT_POLL_MS) {
        s_inputs_at = t;
        uint8_t closed = 0;
        uint8_t ok = kc868_inputs(&closed);
        lights_inputs(&s_lights, ok, closed, t);
    }
    /* Стоп-сигнал: тормоз и E-STOP — из свежей телеметрии нашей версии */
    const telemetry_packet_t *tl = nano_link_telemetry(&s_bridge.link);
    uint8_t known = (nano_link_state(&s_bridge.link) == NANO_LINK_ALIVE && tl) ? 1u : 0u;
    lights_nano(&s_lights, known, known ? tl->brake_effective : 0,
                known ? (uint8_t)((tl->faults & NANO_FAULT_ESTOP) != 0) : 0);
    lights_tick(&s_lights, t);

    /* Реле — при переменах и раз в секунду; не ответили — не чаще раза в секунду */
    uint8_t r = lights_relays(&s_lights);
    uint32_t since = t - s_relays_at;
    if ((r != s_relays_written && (!s_relays_failed || since >= RELAY_REFRESH_MS)) || since >= RELAY_REFRESH_MS) {
        s_relays_at = t;
        s_relays_failed = kc868_relays(r) ? 0u : 1u;
        if (!s_relays_failed) s_relays_written = r;
    }

    uint8_t sig[16];
    lights_sig(sig);
    if (s_lights_force || memcmp(sig, s_lights_sig, sizeof(sig)) != 0 ||
        (uint32_t)(t - s_lights_sent_at) >= LIGHTS_SEND_MS) {
        s_lights_force = 0;
        s_lights_sent_at = t;
        memcpy(s_lights_sig, sig, sizeof(sig));
        size_t n = web_json_lights(&s_lights, s_lights_json, sizeof(s_lights_json));
        if (n && web_bridge_pages_open(&s_bridge)) web_bridge_broadcast(&s_bridge, s_lights_json, n);
    }
}

/** Запрос страницы /lights */
static void lights_request(uint32_t t)
{
    const ev_lights_req_t *q = &s_lights_req;
    ev_lights_resp_t *r = &s_lights_resp;
    r->result = LIGHTS_CFG_OK;
    switch (q->op) {
    case EV_LIGHTS_SET:
    case EV_LIGHTS_DEFAULTS: {
        lights_cfg_t c = q->cfg;
        if (q->op == EV_LIGHTS_DEFAULTS) lights_cfg_default(&c);
        r->result = lights_cfg_check(&c);
        if (r->result != LIGHTS_CFG_OK) break;
        if (!lights_store_save(&c)) { r->result = EV_LIGHTS_NOT_SAVED; break; }
        lights_apply_cfg(&s_lights, &c, t);
        ESP_LOGI(TAG, "Настройки света сохранены");
        break;
    }
    case EV_LIGHTS_TEST_ON:  lights_test_relay(&s_lights, 1, t); break;
    case EV_LIGHTS_TEST_OFF: lights_test_relay(&s_lights, 0, t); break;
    case EV_LIGHTS_TEST_GAP: lights_test_gap(&s_lights, q->gap_ms, t); break;
    case EV_LIGHTS_TEST_END: lights_test_end(&s_lights, t); break;
    default: break;
    }
    lights_tick(&s_lights, t);
    s_lights_force = 1;
    r->cfg = s_lights.cfg;
    r->state_len = (uint16_t)web_json_lights(&s_lights, r->state, sizeof(r->state));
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
                note_pult(ev.client, ev.len && ev.data[0]);
                s_lights_force = 1;      /* новой вкладке — состояние света */
                break;
            case EV_CLOSE:
                web_bridge_client_close(&s_bridge, ev.client, t);
                note_pult(ev.client, 0);
                break;
            case EV_TEXT:
                web_bridge_client_message(&s_bridge, ev.client, ev.data, ev.len, t);
                break;
            case EV_REQ:
                if (s_req_kind == REQ_AUTH) auth_request(t);
                else if (s_req_kind == REQ_LIGHTS) lights_request(t);
                xSemaphoreGive(s_req_done);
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
        lights_step(t);
        dash_publish();
        if ((uint32_t)(t - last_log) >= LOG_EVERY_MS) {
            last_log = t;
            log_summary();
        }
    }
}

/** Запрос страницы: задача моста не блокируется дольше записи во флеш —
    ждать её можно сколько угодно, и ответ не придёт в чужой запрос */
static void request(uint8_t kind)
{
    s_req_kind = kind;
    post(EV_REQ, 0, 0, 0, portMAX_DELAY);
    xSemaphoreTake(s_req_done, portMAX_DELAY);
}

void ev_bridge_auth(const ev_auth_req_t *req, ev_auth_resp_t *resp)
{
    xSemaphoreTake(s_req_lock, portMAX_DELAY);
    s_auth_req = *req;
    s_auth_req.pin[sizeof(s_auth_req.pin) - 1] = 0;
    s_auth_req.new_pin[sizeof(s_auth_req.new_pin) - 1] = 0;
    request(REQ_AUTH);
    *resp = s_auth_resp;
    xSemaphoreGive(s_req_lock);
}

void ev_bridge_lights(const ev_lights_req_t *req, ev_lights_resp_t *resp)
{
    xSemaphoreTake(s_req_lock, portMAX_DELAY);
    s_lights_req = *req;
    request(REQ_LIGHTS);
    *resp = s_lights_resp;
    xSemaphoreGive(s_req_lock);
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
    s_req_lock = xSemaphoreCreateMutexStatic(&s_req_lock_buf);
    s_req_done = xSemaphoreCreateBinaryStatic(&s_req_done_buf);
    /* «Телефон подключён» — страница, которая держит управление (ADR-0047 E8) */
    web_bridge_init(&s_bridge, on_nano_send, NULL, on_web_send, NULL,
                    "RS232", NANO_UART_BAUD, WEB_REMOTE_CONTROLLER);
    /* Разрешение запуска (ADR-0048): до WiFi — PIN первого включения
       создаётся из шума, пока радио не занято */
    auth_store_load(&store);
    s_grace_min = auth_grace_minutes();
    web_bridge_auth_setup(&s_bridge, &store, boot_grace(), on_random, NULL);
    /* Свет (ADR-0049): реле выключены, пока задача не решит иначе */
    static lights_cfg_t lcfg;
    lights_store_load(&lcfg);
    kc868_io_init();
    lights_init(&s_lights, &lcfg, now_ms());
    web_bridge_lights_setup(&s_bridge, on_lights, NULL);
    xTaskCreate(bridge_task, "ev_bridge", 8192, NULL, 10, NULL);
    nano_uart_start();
}
