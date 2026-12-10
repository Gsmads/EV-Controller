/**
 * @file web_server.cpp
 * @brief Веб на порту 80, WebSocket на порту 8765, страница WiFi (ADR-0047)
 */
#include "web_server.h"
#include "web_files.h"
#include "ev_bridge.h"
#include "wifi_mgr.h"
#include "web_bridge.h"         /* WEB_BRIDGE_JSON_MAX, CTL_MAX_CLIENTS */

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char *TAG = "web";

#define HTTP_PORT        80
#define WS_PORT          8765     /* js/app.js: ws://адрес:8765, как у моста */
#define HTTP_SOCKETS     4
#define WS_SOCKETS       6        /* не больше CTL_MAX_CLIENTS */
#define WS_MSG_MAX       512u     /* сообщения веба — десятки байт */
#define OUT_SLOTS        12       /* буферы отправки: кадр телеметрии на 6 вкладок и ответы */

static httpd_handle_t s_http;
static httpd_handle_t s_ws;

/* ====================================================================
 *  Места вкладок: номер клиента моста ↔ сокет
 * ==================================================================== */

static int               s_fd[CTL_MAX_CLIENTS];
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;

static int slot_take(int fd)
{
    int slot = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < (int)CTL_MAX_CLIENTS; i++) {
        if (s_fd[i] < 0) { s_fd[i] = fd; slot = i; break; }
    }
    xSemaphoreGive(s_lock);
    return slot;
}

static int slot_find(int fd, int release)
{
    int slot = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < (int)CTL_MAX_CLIENTS; i++) {
        if (s_fd[i] == fd) {
            slot = i;
            if (release) s_fd[i] = -1;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    return slot;
}

static int fd_of(uint8_t slot)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int fd = s_fd[slot];
    xSemaphoreGive(s_lock);
    return fd;
}

/* ====================================================================
 *  WebSocket
 * ==================================================================== */

/** Мёртвую вкладку (телефон ушёл из зоны WiFi) TCP замечает за ~5 с,
    а не за минуты: управление освобождается вовремя. TCP_NODELAY — чтобы
    короткие ответы (ACK на E-STOP) не ждали склейки пакетов. */
static esp_err_t ws_open_fn(httpd_handle_t hd, int fd)
{
    (void)hd;
    int on = 1, idle = 2, intvl = 1, cnt = 3;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    return ESP_OK;
}

/** Сервер зовёт это вместо close(): сокет закрываем сами */
static void ws_close_fn(httpd_handle_t hd, int fd)
{
    (void)hd;
    int slot = slot_find(fd, 1);
    if (slot >= 0) ev_bridge_client_close((uint8_t)slot);
    close(fd);
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    if (req->method == HTTP_GET) {          /* рукопожатие прошло: новая вкладка */
        int slot = slot_take(fd);
        if (slot < 0) {
            ESP_LOGW(TAG, "WebSocket: мест нет, соединение закрыто");
            return ESP_FAIL;
        }
        ev_bridge_client_open((uint8_t)slot);
        return ESP_OK;
    }

    httpd_ws_frame_t f;
    memset(&f, 0, sizeof(f));
    esp_err_t r = httpd_ws_recv_frame(req, &f, 0);     /* только длина */
    if (r != ESP_OK) return r;
    if (f.len > WS_MSG_MAX) return ESP_FAIL;            /* не наш веб — закрыть */
    uint8_t buf[WS_MSG_MAX];
    f.payload = buf;
    if (f.len > 0) {
        r = httpd_ws_recv_frame(req, &f, f.len);
        if (r != ESP_OK) return r;
    }
    if (f.type != HTTPD_WS_TYPE_TEXT) return ESP_OK;
    int slot = slot_find(fd, 0);
    if (slot >= 0) ev_bridge_client_text((uint8_t)slot, (const char *)buf, f.len);
    return ESP_OK;
}

typedef struct {
    int          fd;
    size_t       len;
    volatile int busy;          /* ставит задача моста, снимает задача сервера */
    char         data[WEB_BRIDGE_JSON_MAX];
} ws_out_t;

static ws_out_t          s_out[OUT_SLOTS];
static volatile uint32_t s_out_dropped;

static void ws_send_work(void *arg)
{
    ws_out_t *o = (ws_out_t *)arg;
    httpd_ws_frame_t f;
    memset(&f, 0, sizeof(f));
    f.final = true;
    f.type = HTTPD_WS_TYPE_TEXT;
    f.payload = (uint8_t *)o->data;
    f.len = o->len;
    httpd_ws_send_frame_async(s_ws, o->fd, &f);
    __atomic_store_n(&o->busy, 0, __ATOMIC_RELEASE);
}

void web_ws_send(uint8_t client, const char *json, size_t len)
{
    if (!s_ws || client >= CTL_MAX_CLIENTS || len > WEB_BRIDGE_JSON_MAX) return;
    int fd = fd_of(client);
    if (fd < 0) return;
    for (int i = 0; i < OUT_SLOTS; i++) {
        ws_out_t *o = &s_out[i];
        if (__atomic_load_n(&o->busy, __ATOMIC_ACQUIRE)) continue;
        o->fd = fd;
        o->len = len;
        memcpy(o->data, json, len);
        __atomic_store_n(&o->busy, 1, __ATOMIC_RELEASE);
        if (httpd_queue_work(s_ws, ws_send_work, o) == ESP_OK) return;
        __atomic_store_n(&o->busy, 0, __ATOMIC_RELEASE);
        break;
    }
    s_out_dropped = s_out_dropped + 1;
}

/* ====================================================================
 *  Файлы веба
 * ==================================================================== */

static esp_err_t file_get(httpd_req_t *req)
{
    const char *uri = req->uri;
    size_t n = strcspn(uri, "?#");
    const web_file_t *f;
    if (n == 1) f = web_file_find("/index.html", 11);
    else if (n == 5 && memcmp(uri, "/wifi", 5) == 0) f = web_file_find("/wifi.html", 10);
    else f = web_file_find(uri, n);
    if (!f) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Нет такой страницы");
    httpd_resp_set_type(req, f->mime);
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)f->gz, (ssize_t)f->len);
}

/* ====================================================================
 *  /api/wifi — страница /wifi (ADR-0047 E6)
 * ==================================================================== */

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/** Поле формы application/x-www-form-urlencoded.
    @return 1 — есть, 0 — нет, −1 — не помещается в out */
static int form_get(const char *body, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    out[0] = 0;
    for (const char *p = body; p && *p;) {
        const char *amp = strchr(p, '&');
        size_t seg = amp ? (size_t)(amp - p) : strlen(p);
        if (seg >= klen + 1 && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t o = 0;
            for (size_t i = klen + 1; i < seg; i++) {
                char c = p[i];
                if (c == '+') {
                    c = ' ';
                } else if (c == '%' && i + 2 < seg && hexval(p[i + 1]) >= 0 && hexval(p[i + 2]) >= 0) {
                    c = (char)(hexval(p[i + 1]) * 16 + hexval(p[i + 2]));
                    i += 2;
                }
                if (o + 1 >= cap) { out[0] = 0; return -1; }
                out[o++] = c;
            }
            out[o] = 0;
            return 1;
        }
        p = amp ? amp + 1 : NULL;
    }
    return 0;
}

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

/** Перезапуск через 1,5 с: ответ успевает уйти */
static void restart_soon(void)
{
    static esp_timer_handle_t t;
    if (!t) {
        esp_timer_create_args_t a;
        memset(&a, 0, sizeof(a));
        a.callback = restart_cb;
        a.name = "restart";
        if (esp_timer_create(&a, &t) != ESP_OK) return;
    }
    esp_timer_start_once(t, 1500 * 1000);
}

/** Ответ странице. msg — свои строки без кавычек и обратной косой */
static esp_err_t reply(httpd_req_t *req, int ok, const char *msg)
{
    char buf[320];
    int n = snprintf(buf, sizeof(buf), "{\"ok\":%s,\"msg\":\"%s\"}", ok ? "true" : "false", msg);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t api_wifi_get(httpd_req_t *req)
{
    char buf[512];
    size_t n = wifi_mgr_status_json(buf, sizeof(buf));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, buf, (ssize_t)n);
}

static esp_err_t api_wifi_post(httpd_req_t *req)
{
    char body[400];
    if (req->content_len >= sizeof(body)) return reply(req, 0, "Слишком длинный запрос");
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    body[got] = 0;

    /* Смена WiFi перезапускает ESP32: на ходу Nano на 2–3 с потеряла бы пульт */
    if (ev_bridge_moving()) return reply(req, 0, "Машина едет: WiFi меняется только на стоянке");

    char action[16], ssid[33], pass[65];
    if (form_get(body, "action", action, sizeof(action)) != 1) return reply(req, 0, "Не указано действие");

    if (strcmp(action, "save") == 0) {
        if (form_get(body, "ssid", ssid, sizeof(ssid)) != 1 || !ssid[0])
            return reply(req, 0, "Имя сети — от 1 до 32 знаков");
        if (form_get(body, "pass", pass, sizeof(pass)) < 0 || (pass[0] && strlen(pass) < 8))
            return reply(req, 0, "Пароль сети — от 8 до 64 знаков или пусто для открытой сети");
        if (wifi_mgr_save_network(ssid, pass) != ESP_OK) return reply(req, 0, "Не сохранилось");
        restart_soon();
        return reply(req, 1, "Сохранено. Машина перезапускается и подключается к сети. "
                             "Не нашлась — снова раздаст свою точку доступа");
    }
    if (strcmp(action, "forget") == 0) {
        if (wifi_mgr_forget_all() != ESP_OK) return reply(req, 0, "Не получилось");
        restart_soon();
        return reply(req, 1, "Сети забыты. Машина перезапускается и раздаёт свою точку доступа");
    }
    if (strcmp(action, "ap") == 0) {
        if (form_get(body, "pass", pass, sizeof(pass)) != 1 || strlen(pass) < 8 || strlen(pass) > 63)
            return reply(req, 0, "Пароль точки доступа — от 8 до 63 знаков");
        if (wifi_mgr_set_ap_password(pass) != ESP_OK) return reply(req, 0, "Не сохранилось");
        restart_soon();
        return reply(req, 1, "Пароль сменён. Машина перезапускается: подключитесь с новым паролем");
    }
    return reply(req, 0, "Неизвестное действие");
}

/* ====================================================================
 *  Запуск
 * ==================================================================== */

void web_server_start(void)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    for (int i = 0; i < (int)CTL_MAX_CLIENTS; i++) s_fd[i] = -1;

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.server_port = HTTP_PORT;
    hc.ctrl_port = 32768;
    hc.max_open_sockets = HTTP_SOCKETS;
    hc.lru_purge_enable = true;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    hc.stack_size = 6144;
    if (httpd_start(&s_http, &hc) == ESP_OK) {
        httpd_uri_t u;
        memset(&u, 0, sizeof(u));
        u.uri = "/api/wifi";
        u.method = HTTP_GET;
        u.handler = api_wifi_get;
        httpd_register_uri_handler(s_http, &u);
        u.method = HTTP_POST;
        u.handler = api_wifi_post;
        httpd_register_uri_handler(s_http, &u);
        u.uri = "/*";                       /* последним: остальное — файлы веба */
        u.method = HTTP_GET;
        u.handler = file_get;
        httpd_register_uri_handler(s_http, &u);
        ESP_LOGI(TAG, "Веб: порт %d", HTTP_PORT);
    } else {
        ESP_LOGE(TAG, "Веб не запустился");
    }

    httpd_config_t wc = HTTPD_DEFAULT_CONFIG();
    wc.server_port = WS_PORT;
    wc.ctrl_port = 32769;
    wc.max_open_sockets = WS_SOCKETS;
    wc.open_fn = ws_open_fn;
    wc.close_fn = ws_close_fn;
    wc.stack_size = 6144;
    if (httpd_start(&s_ws, &wc) == ESP_OK) {
        httpd_uri_t u;
        memset(&u, 0, sizeof(u));
        u.uri = "/";
        u.method = HTTP_GET;
        u.handler = ws_handler;
        u.is_websocket = true;
        u.handle_ws_control_frames = false;
        httpd_register_uri_handler(s_ws, &u);
        ESP_LOGI(TAG, "WebSocket: порт %d", WS_PORT);
    } else {
        ESP_LOGE(TAG, "WebSocket не запустился");
    }
}
