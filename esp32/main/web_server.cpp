/**
 * @file web_server.cpp
 * @brief Веб на порту 80, WebSocket на порту 8765, страница WiFi (ADR-0047)
 *        и разрешения запуска (ADR-0048), страница света (ADR-0049)
 */
#include "web_server.h"
#include "web_files.h"
#include "ev_bridge.h"
#include "wifi_mgr.h"
#include "web_bridge.h"         /* WEB_BRIDGE_JSON_MAX, CTL_MAX_CLIENTS */
#include "web_json.h"           /* WEB_WIFI_JSON_MAX */
#include "ota.h"

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *TAG = "web";

#define HTTP_PORT        80
#define WS_PORT          8765     /* js/app.js: ws://адрес:8765, как у моста */
#define HTTP_SOCKETS     4
#define WS_SOCKETS       6        /* не больше CTL_MAX_CLIENTS */
#define WS_CHECK_US      30000    /* как часто смотреть, стало ли новое соединение вкладкой */
#define WS_MSG_MAX       512u     /* сообщения веба — десятки байт */
#define WS_RECV_WAIT_S   1        /* сколько ждать недосланный кусок сообщения: остальные вкладки ждут вместе с нами */
#define OUT_SLOTS        12       /* буферы отправки: кадр телеметрии на 6 вкладок и ответы */
#define OUT_KICK_MS      200u     /* задание серверу потерялось — дать новое */

static httpd_handle_t s_http;
static httpd_handle_t s_ws;

/* ====================================================================
 *  Места вкладок: номер клиента моста ↔ сокет
 * ==================================================================== */

static int               s_fd[CTL_MAX_CLIENTS];
static volatile uint8_t  s_missed[CTL_MAX_CLIENTS];  /* вкладка пропустила важное: см. «Отправка вкладкам» */
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;

static int slot_take(int fd)
{
    int slot = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < (int)CTL_MAX_CLIENTS; i++) {
        if (s_fd[i] < 0) { s_fd[i] = fd; s_missed[i] = 0; slot = i; break; }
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
 *  WebSocket: новое соединение становится вкладкой
 *
 *  ESP-IDF до 5.5.4 после рукопожатия звала ws_handler с методом GET, и
 *  вкладка открывалась там. С 5.5.5 (и 6.0.1) не зовёт: соединение открыто,
 *  а мост о нём не знает и молчит (AUDIT W-20). Свой обработчик на этот
 *  случай у сервера есть, только если он включён в sdkconfig. Поэтому
 *  спрашиваем сами: httpd_ws_get_fd_info() есть во всех версиях.
 *
 *  Всё, кроме таймера, выполняет задача сервера: гонок за s_new нет.
 * ==================================================================== */

static_assert(WS_SOCKETS <= CTL_MAX_CLIENTS, "место у моста есть для каждого соединения");

static int                s_new[WS_SOCKETS];    /* соединения без рукопожатия; -1 — свободно */
static esp_timer_handle_t s_new_timer;

static void new_drop(int fd)
{
    for (int i = 0; i < WS_SOCKETS; i++) if (s_new[i] == fd) s_new[i] = -1;
}

static void new_add(int fd)
{
    for (int i = 0; i < WS_SOCKETS; i++) {
        if (s_new[i] < 0) { s_new[i] = fd; break; }
    }
    esp_timer_start_once(s_new_timer, WS_CHECK_US);     /* уже заведён — не ошибка */
}

/** Адрес IPv4 соединения: устройства (peer) или свой, на который оно пришло; 0 — не узнали */
static uint32_t addr_of(int fd, bool peer)
{
    struct sockaddr_storage a;
    socklen_t len = sizeof(a);
    int r = peer ? getpeername(fd, (struct sockaddr *)&a, &len) : getsockname(fd, (struct sockaddr *)&a, &len);
    if (r != 0) return 0;
    uint32_t ip;
    if (a.ss_family == AF_INET) memcpy(&ip, &((const struct sockaddr_in *)&a)->sin_addr, sizeof(ip));
    else memcpy(&ip, (const uint8_t *)&((const struct sockaddr_in6 *)&a)->sin6_addr + 12, sizeof(ip));  /* ::ffff:a.b.c.d */
    return ip;
}

/** Вкладка пришла на адрес точки доступа. На ней отзывается и домашний адрес, но
    пришедшая на него с домашней сетью и пропадёт: поиск сети ей только поможет.
    Не узнали — считаем, что на адрес точки доступа: ошибка в эту сторону только
    откладывает поиск на ходу (ADR-0058) */
static uint8_t via_ap(int fd)
{
    uint32_t ip = addr_of(fd, false);
    return ip == 0 || wifi_mgr_is_ap_addr(ip);
}

/** Устройство — на точке доступа машины, какой бы её адрес оно ни открыло (AUDIT W-23) */
static uint8_t on_ap(int fd)
{
    uint32_t ip = addr_of(fd, true);
    return ip == 0 || wifi_mgr_on_ap(ip);
}

/** Сколько пультов открыто с таких устройств */
static uint8_t pults_on_ap(void)
{
    uint8_t n = 0;
    for (uint8_t i = 0; i < CTL_MAX_CLIENTS; i++) {
        int fd = fd_of(i);
        if (fd >= 0 && on_ap(fd)) n++;
    }
    return n;
}

/** Рукопожатие прошло: место для вкладки и весть мосту. Повтор — прежнее место.
    @return место; -1 — мест нет */
static int tab_open(int fd)
{
    int slot = slot_find(fd, 0);
    if (slot >= 0) return slot;
    new_drop(fd);
    slot = slot_take(fd);
    if (slot >= 0) ev_bridge_client_open((uint8_t)slot, via_ap(fd));
    return slot;
}

/** Кто из новых уже вкладка. Остались без рукопожатия — посмотреть ещё раз */
static void check_new(void *arg)
{
    (void)arg;
    int left = 0;
    for (int i = 0; i < WS_SOCKETS; i++) {
        int fd = s_new[i];
        if (fd < 0) continue;
        if (httpd_ws_get_fd_info(s_ws, fd) == HTTPD_WS_CLIENT_WEBSOCKET) tab_open(fd);
        else left = 1;
    }
    if (left) esp_timer_start_once(s_new_timer, WS_CHECK_US);
}

static void on_new_timer(void *arg)
{
    (void)arg;
    if (httpd_queue_work(s_ws, check_new, NULL) != ESP_OK) esp_timer_start_once(s_new_timer, WS_CHECK_US);
}

/* ====================================================================
 *  WebSocket
 * ==================================================================== */

/** Отправка без ожидания: ею сервер шлёт и своё (рукопожатие, PONG). Ушло не
    всё — ошибка: границу кадра уже не найти */
static int ws_send_now(httpd_handle_t hd, int fd, const char *buf, size_t len, int flags)
{
    (void)hd;
    int n = send(fd, buf, len, flags | MSG_DONTWAIT);
    return n == (int)len ? n : HTTPD_SOCK_ERR_FAIL;
}

/** Мёртвую вкладку (телефон ушёл из зоны WiFi) TCP замечает за ~5 с,
    а не за минуты: управление освобождается вовремя. TCP_NODELAY — чтобы
    короткие ответы (ACK на E-STOP) не ждали склейки пакетов. */
static esp_err_t ws_open_fn(httpd_handle_t hd, int fd)
{
    int on = 1, idle = 2, intvl = 1, cnt = 3;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    httpd_sess_set_send_override(hd, fd, ws_send_now);
    new_add(fd);
    return ESP_OK;
}

/** Сервер зовёт это вместо close(): сокет закрываем сами */
static void ws_close_fn(httpd_handle_t hd, int fd)
{
    (void)hd;
    new_drop(fd);
    int slot = slot_find(fd, 1);
    if (slot >= 0) ev_bridge_client_close((uint8_t)slot);
    close(fd);
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    int slot = tab_open(httpd_req_to_sockfd(req));
    if (slot < 0) return ESP_FAIL;
    if (req->method == HTTP_GET) return ESP_OK;         /* само рукопожатие: ESP-IDF до 5.5.4 */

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
    if (f.type == HTTPD_WS_TYPE_TEXT) ev_bridge_client_text((uint8_t)slot, (const char *)buf, f.len);
    return ESP_OK;
}

/* ====================================================================
 *  Отправка вкладкам
 *
 *  Задача сервера одна на всех. Пока она ждала бы, что одна вкладка примет
 *  данные, команды остальных не читаются, и E-STOP тоже: завис один телефон —
 *  E-STOP с другого шёл до 5 с (AUDIT W-22). Поэтому не ждём никого:
 *   - телеметрия уходит, пока в буфере соединения свободна половина: вкладка
 *     отстала — пропустим, через 0,1 с будет новая. Другая половина остаётся
 *     коротким и важным ответам;
 *   - ответ не поместился — вкладка пропустила важное. Как только она снова
 *     принимает данные, закрываем соединение: подключится сама и получит всё
 *     заново. Не раньше: у ушедшего телефона незаконченное закрытие держало бы
 *     память минутами, а так TCP сам бросит его за ~5 с.
 *
 *  Сообщение уходит одним send() вместе с заголовком кадра. Функция сервера
 *  шлёт их порознь, а это вдвое больше пакетов, и «есть место» у lwIP считает
 *  и пакеты (8): вкладка, которая подтверждает не сразу, выглядела бы отставшей.
 *
 *  Кладёт только задача моста, забирает только задача сервера.
 * ==================================================================== */

#define WS_HEAD_MAX 4u

typedef struct {
    size_t  len;                /* вместе с заголовком */
    uint8_t client;
    uint8_t may_skip;           /* телеметрия */
    char    frame[WS_HEAD_MAX + WEB_BRIDGE_JSON_MAX];
} ws_out_t;

static_assert(WEB_BRIDGE_JSON_MAX <= UINT16_MAX, "длина сообщения — в заголовке из 4 байт");
#ifdef TCP_SNDLOWAT
static_assert(WS_HEAD_MAX + WEB_BRIDGE_JSON_MAX <= TCP_SNDLOWAT, "«есть место» у lwIP — это место под целый кадр");
#endif

static ws_out_t s_out[OUT_SLOTS];
static uint32_t s_out_put;      /* сообщений положено */
static uint32_t s_out_got;      /* сообщений забрано */
static uint32_t s_out_kick_ms;  /* когда серверу дано задание */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/** Заголовок текстового кадра от сервера (RFC 6455, §5.2). @return его длина */
static size_t ws_head(char *h, size_t len)
{
    h[0] = (char)0x81;                                  /* последний кусок, текст */
    if (len < 126) { h[1] = (char)len; return 2; }
    h[1] = 126;
    h[2] = (char)(len >> 8);
    h[3] = (char)(len & 0xFF);
    return 4;
}

/** Прямо сейчас: to_write — примет ещё один кадр целиком; иначе — от вкладки есть непрочитанное */
static bool ready(int fd, bool to_write)
{
    fd_set s;
    FD_ZERO(&s);
    FD_SET(fd, &s);
    struct timeval at_once = { 0, 0 };
    return select(fd + 1, to_write ? NULL : &s, to_write ? &s : NULL, NULL, &at_once) == 1;
}

static void ws_send_one(const ws_out_t *o)
{
    int fd = fd_of(o->client);
    if (fd < 0) return;                                 /* вкладка успела закрыться */
    if (s_missed[o->client]) {
        /* Непрочитанное — сначала: там может быть E-STOP, а закрытие его выбросит */
        if (ready(fd, true) && !ready(fd, false)) {
            ESP_LOGW(TAG, "вкладка %u отстала и пропустила ответ: закрываю, подключится сама", o->client);
            shutdown(fd, SHUT_RDWR);                    /* дальше сервер закроет сам: ws_close_fn */
        }
        return;
    }
    if (o->may_skip && !ready(fd, true)) return;
    if (httpd_socket_send(s_ws, fd, o->frame, o->len, 0) < 0) s_missed[o->client] = 1;
}

/** Всё, что накопилось, по порядку */
static void ws_flush(void *arg)
{
    (void)arg;
    uint32_t got = s_out_got;
    while (got != __atomic_load_n(&s_out_put, __ATOMIC_SEQ_CST)) {
        ws_send_one(&s_out[got % OUT_SLOTS]);
        __atomic_store_n(&s_out_got, ++got, __ATOMIC_SEQ_CST);
    }
}

void web_ws_send(uint8_t client, const char *json, size_t len)
{
    if (!s_ws || client >= CTL_MAX_CLIENTS || len > WEB_BRIDGE_JSON_MAX || fd_of(client) < 0) return;
    uint32_t put = s_out_put, now = now_ms();
    uint8_t may_skip = web_json_is_telemetry(json, len) ? 1 : 0;
    bool full = put - __atomic_load_n(&s_out_got, __ATOMIC_SEQ_CST) >= OUT_SLOTS;
    if (full) {
        if (!may_skip) s_missed[client] = 1;
    } else {
        ws_out_t *o = &s_out[put % OUT_SLOTS];
        size_t head = ws_head(o->frame, len);
        memcpy(o->frame + head, json, len);
        o->len = head + len;
        o->client = client;
        o->may_skip = may_skip;
        __atomic_store_n(&s_out_put, put + 1, __ATOMIC_SEQ_CST);
    }
    /* Одно задание забирает всё. Очередь заданий у сервера короткая (6), и
       лишние он теряет: до ESP-IDF 5.5.4 — молча. Поэтому задание — когда
       было пусто, или прежнее, похоже, потерялось */
    bool idle = !full && __atomic_load_n(&s_out_got, __ATOMIC_SEQ_CST) == put;
    if (!idle && now - s_out_kick_ms < OUT_KICK_MS) return;
    s_out_kick_ms = now;
    httpd_queue_work(s_ws, ws_flush, NULL);             /* не вышло — через OUT_KICK_MS снова */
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
    else if (n == 7 && memcmp(uri, "/lights", 7) == 0) f = web_file_find("/lights.html", 12);
    else if (n == 7 && memcmp(uri, "/update", 7) == 0) f = web_file_find("/update.html", 12);
    else if (n == 6 && memcmp(uri, "/drive", 6) == 0) f = web_file_find("/drive.html", 11);
    else f = web_file_find(uri, n);
    if (!f) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Нет такой страницы");
    httpd_resp_set_type(req, f->mime);
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)f->gz, (ssize_t)f->len);
}

/* ====================================================================
 *  /api/wifi — страница /wifi (ADR-0058)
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
    char buf[WEB_WIFI_JSON_MAX];
    size_t n = wifi_mgr_status_json(on_ap(httpd_req_to_sockfd(req)), pults_on_ap(), buf, sizeof(buf));
    if (n == 0) return httpd_resp_send_500(req);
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

    /* Поиск новой сети уводит радио на другие каналы, а новый пароль
       перезапускает ESP32: на ходу пульт с E-STOP на это время пропал бы */
    if (ev_bridge_moving()) return reply(req, 0, "Машина едет: WiFi меняется только на стоянке");

    char action[16], ssid[33], pass[65];
    if (form_get(body, "action", action, sizeof(action)) != 1) return reply(req, 0, "Не указано действие");

    if (strcmp(action, "save") == 0) {
        if (form_get(body, "ssid", ssid, sizeof(ssid)) != 1 || !ssid[0])
            return reply(req, 0, "Имя сети — от 1 до 32 знаков");
        for (const char *c = ssid; *c; c++)
            if ((unsigned char)*c < 0x20) return reply(req, 0, "В имени сети непечатный знак");
        if (form_get(body, "pass", pass, sizeof(pass)) < 0 || (pass[0] && strlen(pass) < 8))
            return reply(req, 0, "Пароль сети — от 8 до 64 знаков или пусто для открытой сети");
        if (wifi_mgr_save_network(ssid, pass) != ESP_OK) return reply(req, 0, "Не сохранилось");
        return reply(req, 1, "Сохранено, подключаюсь. Точка доступа машины перейдёт на канал роутера: "
                             "связь с ней может прерваться на несколько секунд");
    }
    if (strcmp(action, "forget") == 0) {
        if (wifi_mgr_forget_all() != ESP_OK) return reply(req, 0, "Не получилось");
        return reply(req, 1, "Сети забыты. Осталась точка доступа машины");
    }
    if (strcmp(action, "retry") == 0) {
        wifi_mgr_retry();
        return reply(req, 1, "Ищу домашнюю сеть. Связь с точкой доступа машины может прерваться на несколько секунд");
    }
    if (strcmp(action, "ap_off") == 0) {
        const char *keep = wifi_mgr_ap_keep(on_ap(httpd_req_to_sockfd(req)), pults_on_ap());
        if (keep[0]) return reply(req, 0, keep);
        wifi_mgr_ap(false);
        return reply(req, 1, "Выключаю точку доступа");
    }
    if (strcmp(action, "ap_on") == 0) {
        wifi_mgr_ap(true);
        return reply(req, 1, "Включаю точку доступа");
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
 *  /api/auth — разрешение запуска на странице /wifi (ADR-0048)
 * ==================================================================== */

/** Подписи устройств почищены ядром (start_auth): печатные ASCII без " и \ —
    в JSON их можно ставить как есть */
static esp_err_t auth_json(httpd_req_t *req, const ev_auth_resp_t *r, int ok, const char *msg)
{
    static const char *const CLOCK[] = { "none", "running", "restarted" };
    char buf[1024];
    size_t n = (size_t)snprintf(buf, sizeof(buf),
                     "{\"ok\":%s,\"msg\":\"%s\",\"session\":%s,"
                     "\"clock\":\"%s\",\"grace\":%u,\"grace_max\":%u,\"devices\":[",
                     ok ? "true" : "false", msg, r->session ? "true" : "false",
                     r->clock < 3 ? CLOCK[r->clock] : "none",
                     (unsigned)r->grace_min, (unsigned)AUTH_GRACE_MIN_MAX);
    for (uint8_t i = 0; i < r->devices && i < AUTH_TOKENS_MAX && n < sizeof(buf); i++) {
        n += (size_t)snprintf(buf + n, sizeof(buf) - n, "%s{\"n\":%u,\"label\":\"%s\",\"head\":\"%s\"}",
                              i ? "," : "", (unsigned)r->dev[i].slot, r->dev[i].label, r->dev[i].head);
    }
    if (n < sizeof(buf)) n += (size_t)snprintf(buf + n, sizeof(buf) - n, "]}");
    if (n >= sizeof(buf)) return reply(req, 0, "Ответ не поместился");   /* 8 устройств — около 600 байт */
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, buf, (ssize_t)n);
}

static esp_err_t api_auth_get(httpd_req_t *req)
{
    ev_auth_req_t q;
    ev_auth_resp_t r;
    memset(&q, 0, sizeof(q));
    q.op = EV_AUTH_INFO;
    ev_bridge_auth(&q, &r);
    return auth_json(req, &r, 1, "");
}

static esp_err_t api_auth_post(httpd_req_t *req)
{
    char body[200];
    if (req->content_len >= sizeof(body)) return reply(req, 0, "Слишком длинный запрос");
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    body[got] = 0;

    /* Запись во флеш на ходу останавливает кэш на десятки миллисекунд:
       приём UART и E-STOP с веба ждали бы. Как и WiFi — только на стоянке. */
    if (ev_bridge_moving()) return reply(req, 0, "Машина едет: разрешение запуска настраивается только на стоянке");

    ev_auth_req_t q;
    memset(&q, 0, sizeof(q));
    char action[16], num[8];
    if (form_get(body, "action", action, sizeof(action)) != 1) return reply(req, 0, "Не указано действие");
    int pr = form_get(body, "pin", q.pin, sizeof(q.pin));
    if (pr == 0 || (pr == 1 && !q.pin[0])) return reply(req, 0, "Нужен текущий PIN");
    if (pr < 0) return reply(req, 0, "PIN неверный");      /* длиннее 6 цифр верным не бывает */

    const char *done = "";
    if (strcmp(action, "pin") == 0) {
        if (form_get(body, "new", q.new_pin, sizeof(q.new_pin)) != 1)
            return reply(req, 0, "Новый PIN — от 4 до 6 цифр");
        q.op = EV_AUTH_SET_PIN;
        done = "PIN сменён. Доверенные устройства остаются доверенными";
    } else if (strcmp(action, "forget") == 0) {
        q.op = EV_AUTH_FORGET;
        done = "Доверенные устройства забыты: на каждом снова нужен PIN";
    } else if (strcmp(action, "revoke") == 0) {
        char *end = NULL;
        if (form_get(body, "n", num, sizeof(num)) != 1 || !num[0]) return reply(req, 0, "Не указано устройство");
        unsigned long n = strtoul(num, &end, 10);
        if (*end || n >= AUTH_TOKENS_MAX) return reply(req, 0, "Нет такого устройства");
        q.op = EV_AUTH_REVOKE;
        q.slot = (uint8_t)n;
        done = "Устройство отозвано: на нём снова нужен PIN";
    } else if (strcmp(action, "grace") == 0) {
        char *end = NULL;
        if (form_get(body, "minutes", num, sizeof(num)) != 1 || !num[0]) return reply(req, 0, "Не указаны минуты");
        unsigned long m = strtoul(num, &end, 10);
        if (*end || m > AUTH_GRACE_MIN_MAX) return reply(req, 0, "Минуты — от 0 до 1440");
        q.op = EV_AUTH_GRACE;
        q.grace_min = (uint16_t)m;
        done = "Сохранено: действует со следующего включения машины";
    } else {
        return reply(req, 0, "Неизвестное действие");
    }

    ev_auth_resp_t r;
    ev_bridge_auth(&q, &r);
    switch (r.result) {
    case EV_AUTH_DONE:      return auth_json(req, &r, 1, done);
    case EV_AUTH_WRONG_PIN: return auth_json(req, &r, 0, "PIN неверный");
    case EV_AUTH_PAUSE:     return auth_json(req, &r, 0, "Много неверных PIN подряд: подождите минуту");
    case EV_AUTH_NO_PIN:    return auth_json(req, &r, 0, "PIN не задан");
    case EV_AUTH_BAD_VALUE: return auth_json(req, &r, 0, q.op == EV_AUTH_SET_PIN ? "Новый PIN — от 4 до 6 цифр"
                                                       : q.op == EV_AUTH_REVOKE  ? "Нет такого устройства"
                                                                                 : "Минуты — от 0 до 1440");
    default:                return auth_json(req, &r, 0, "Флеш не принял запись: не сохранено");
    }
}

/* ====================================================================
 *  /api/lights — страница /lights.html (ADR-0049)
 * ==================================================================== */

/** Число из формы: 1 — есть и это целое 0…65535 */
static int form_u16(const char *body, const char *key, uint16_t *out)
{
    char num[8];
    char *end = NULL;
    if (form_get(body, key, num, sizeof(num)) != 1 || !num[0]) return 0;
    unsigned long v = strtoul(num, &end, 10);
    if (*end || v > 65535ul) return 0;
    *out = (uint16_t)v;
    return 1;
}

static esp_err_t lights_json(httpd_req_t *req, const ev_lights_resp_t *r, int ok, const char *msg)
{
    const lights_cfg_t *c = &r->cfg;
    char buf[900];
    int n = snprintf(buf, sizeof(buf),
        "{\"ok\":%s,\"msg\":\"%s\",\"cfg\":{\"relay\":[%u,%u,%u,%u,%u],\"input\":[%u,%u,%u,%u],"
        "\"turnPerMin\":%u,\"stopUnknown\":%s,\"closures\":[%u,%u,%u],\"gapMs\":%u,\"onMs\":%u,"
        "\"resetMs\":%u,\"modes\":%u,\"wraps\":%s},\"state\":%s}",
        ok ? "true" : "false", msg,
        c->relay[LIGHT_HEAD], c->relay[LIGHT_LEFT], c->relay[LIGHT_RIGHT], c->relay[LIGHT_STOP], c->relay[LIGHT_PARK],
        c->input[STALK_UP], c->input[STALK_DOWN], c->input[STALK_PUSH], c->input[STALK_PULL],
        c->turn_per_min, c->stop_unknown ? "true" : "false",
        c->head_closures[HEAD_MAX], c->head_closures[HEAD_LOW], c->head_closures[HEAD_BLINK],
        c->flash.gap_ms, c->flash.on_ms, c->flash.reset_ms, c->flash.modes, c->flash.wraps ? "true" : "false",
        r->state_len ? r->state : "null");
    if (n <= 0 || (size_t)n >= sizeof(buf)) return reply(req, 0, "Ответ не поместился");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t api_lights_get(httpd_req_t *req)
{
    static ev_lights_req_t q;            /* обработчики httpd идут по одному */
    static ev_lights_resp_t r;
    memset(&q, 0, sizeof(q));
    q.op = EV_LIGHTS_GET;
    ev_bridge_lights(&q, &r);
    return lights_json(req, &r, 1, "");
}

/** Поля формы «сохранить» → настройки; 0 — не все поля */
static int lights_form(const char *body, lights_cfg_t *c)
{
    static const char *const RELAY_KEYS[LIGHT_FN_COUNT] = { "r_head", "r_left", "r_right", "r_stop", "r_park" };
    static const char *const INPUT_KEYS[STALK_COUNT] = { "i_up", "i_down", "i_push", "i_pull" };
    static const char *const CLOSURE_KEYS[HEAD_MODE_COUNT] = { "c_max", "c_low", "c_blink" };
    uint16_t v;
    for (int i = 0; i < LIGHT_FN_COUNT; i++) {
        if (!form_u16(body, RELAY_KEYS[i], &v) || v > 255) return 0;
        c->relay[i] = (uint8_t)v;
    }
    for (int i = 0; i < STALK_COUNT; i++) {
        if (!form_u16(body, INPUT_KEYS[i], &v) || v > 255) return 0;
        c->input[i] = (uint8_t)v;
    }
    for (int i = 0; i < HEAD_MODE_COUNT; i++) {
        if (!form_u16(body, CLOSURE_KEYS[i], &v) || v > 255) return 0;
        c->head_closures[i] = (uint8_t)v;
    }
    if (!form_u16(body, "turn", &v) || v > 255) return 0;
    c->turn_per_min = (uint8_t)v;
    if (!form_u16(body, "stop_unknown", &v) || v > 255) return 0;
    c->stop_unknown = (uint8_t)v;
    if (!form_u16(body, "gap", &c->flash.gap_ms) || !form_u16(body, "on", &c->flash.on_ms) ||
        !form_u16(body, "reset", &c->flash.reset_ms)) return 0;
    if (!form_u16(body, "modes", &v) || v > 255) return 0;
    c->flash.modes = (uint8_t)v;
    if (!form_u16(body, "wraps", &v) || v > 255) return 0;
    c->flash.wraps = (uint8_t)v;
    return 1;
}

static esp_err_t api_lights_post(httpd_req_t *req)
{
    char body[600];
    if (req->content_len >= sizeof(body)) return reply(req, 0, "Слишком длинный запрос");
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    body[got] = 0;

    /* Запись во флеш на ходу останавливает кэш, а подбор фонаря на ходу
       ни к чему — только на стоянке, как WiFi */
    if (ev_bridge_moving()) return reply(req, 0, "Машина едет: свет настраивается только на стоянке");

    static ev_lights_req_t q;
    static ev_lights_resp_t r;
    memset(&q, 0, sizeof(q));
    char action[16];
    if (form_get(body, "action", action, sizeof(action)) != 1) return reply(req, 0, "Не указано действие");
    const char *done = "";
    if (strcmp(action, "save") == 0) {
        if (!lights_form(body, &q.cfg)) return reply(req, 0, "Не все поля заполнены числами");
        q.op = EV_LIGHTS_SET;
        done = "Сохранено";
    } else if (strcmp(action, "defaults") == 0) {
        q.op = EV_LIGHTS_DEFAULTS;
        done = "Умолчания восстановлены";
    } else if (strcmp(action, "test_on") == 0) {
        q.op = EV_LIGHTS_TEST_ON;
        done = "Подбор: реле фары замкнуто";
    } else if (strcmp(action, "test_off") == 0) {
        q.op = EV_LIGHTS_TEST_OFF;
        done = "Подбор: реле фары разомкнуто";
    } else if (strcmp(action, "test_gap") == 0) {
        if (!form_u16(body, "ms", &q.gap_ms) || q.gap_ms < 10 || q.gap_ms > 10000)
            return reply(req, 0, "Разрыв — от 10 до 10000 мс");
        q.op = EV_LIGHTS_TEST_GAP;
        done = "Подбор: разрыв сделан";
    } else if (strcmp(action, "test_end") == 0) {
        q.op = EV_LIGHTS_TEST_END;
        done = "Подбор закончен: фара — как выбрано, через сброс фонаря";
    } else {
        return reply(req, 0, "Неизвестное действие");
    }

    ev_bridge_lights(&q, &r);
    switch (r.result) {
    case LIGHTS_CFG_OK:     return lights_json(req, &r, 1, done);
    case LIGHTS_BAD_RELAY:  return lights_json(req, &r, 0, "Реле — от 0 до 6, у каждой функции своё");
    case LIGHTS_BAD_INPUT:  return lights_json(req, &r, 0, "Входы — от 0 до 6, у каждого положения рычага свой");
    case LIGHTS_BAD_RATE:   return lights_json(req, &r, 0, "Вспышек в минуту — от 60 до 120");
    case LIGHTS_BAD_FLASH:  return lights_json(req, &r, 0, "Фонарь: разрыв 50–2000 мс, горение 50–5000 мс, "
                                                          "сброс длиннее разрыва хотя бы на 100 мс и не больше 20000");
    case LIGHTS_BAD_MODES:  return lights_json(req, &r, 0, "Режимов у фонаря 1–8, замыканий у режима — не больше, чем режимов");
    case LIGHTS_BAD_FLAG:   return lights_json(req, &r, 0, "Флажки — да или нет");
    default:                return lights_json(req, &r, 0, "Флеш не принял запись: не сохранено");
    }
}

/* ====================================================================
 *  Запуск
 * ==================================================================== */

void web_server_start(void)
{
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    for (int i = 0; i < (int)CTL_MAX_CLIENTS; i++) s_fd[i] = -1;
    for (int i = 0; i < WS_SOCKETS; i++) s_new[i] = -1;
    esp_timer_create_args_t ta;
    memset(&ta, 0, sizeof(ta));
    ta.callback = on_new_timer;
    ta.name = "ws_new";
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_new_timer));

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.server_port = HTTP_PORT;
    hc.ctrl_port = 32768;
    hc.max_open_sockets = HTTP_SOCKETS;
    hc.lru_purge_enable = true;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    hc.max_uri_handlers = 12;           /* WiFi, PIN, свет — по два, файлы — один; с запасом */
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
        u.uri = "/api/auth";
        u.method = HTTP_GET;
        u.handler = api_auth_get;
        httpd_register_uri_handler(s_http, &u);
        u.method = HTTP_POST;
        u.handler = api_auth_post;
        httpd_register_uri_handler(s_http, &u);
        u.uri = "/api/lights";
        u.method = HTTP_GET;
        u.handler = api_lights_get;
        httpd_register_uri_handler(s_http, &u);
        u.method = HTTP_POST;
        u.handler = api_lights_post;
        httpd_register_uri_handler(s_http, &u);
        u.uri = "/api/ota";              /* обновление прошивки (ADR-0050) */
        u.method = HTTP_GET;
        u.handler = ota_http_get;
        httpd_register_uri_handler(s_http, &u);
        u.method = HTTP_POST;
        u.handler = ota_http_post;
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
    wc.recv_wait_timeout = WS_RECV_WAIT_S;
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
