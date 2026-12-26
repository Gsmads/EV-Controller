/**
 * @file wifi_mgr.cpp
 * @brief WiFi машины: сохранённые сети, иначе своя точка доступа (ADR-0047 E6)
 */
#include "wifi_mgr.h"

#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "bootloader_random.h"
#include "nvs.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "wifi";

#define NVS_NS       "wifi"
#define HOSTNAME     "ev-car"   /* имя для DHCP (http://ev-car у многих роутеров) и mDNS (http://ev-car.local) */
#define BIT_STARTED  (1u << 0)
#define BIT_GOT_IP   (1u << 1)
#define BIT_FAILED   (1u << 2)

enum { MODE_NONE = 0, MODE_STA, MODE_AP };

typedef struct {
    char ssid[33];
    char pass[65];
} net_t;

static net_t              s_saved[WIFI_SAVED_MAX];
static int                s_saved_n;
static char               s_ap_ssid[33];
static char               s_ap_pass[65];
static char               s_sta_ssid[33];
static esp_netif_t       *s_sta_if;
static esp_netif_t       *s_ap_if;
static EventGroupHandle_t s_eg;
static volatile int       s_mode;
static volatile int       s_trying;        /* перебор сетей при включении */
static volatile uint32_t  s_lost_since;    /* мс; 0 — сеть есть */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ====================================================================
 *  NVS: до WIFI_SAVED_MAX сетей и пароль точки доступа
 * ==================================================================== */

static void load(void)
{
    nvs_handle_t h;
    s_saved_n = 0;
    s_ap_pass[0] = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;    /* ещё ничего не сохраняли */
    uint8_t n = 0;
    nvs_get_u8(h, "cnt", &n);
    for (int i = 0; i < (int)n && i < WIFI_SAVED_MAX; i++) {
        char ks[12], kp[12];
        snprintf(ks, sizeof(ks), "s%d", i);
        snprintf(kp, sizeof(kp), "p%d", i);
        net_t *e = &s_saved[s_saved_n];
        size_t len = sizeof(e->ssid);
        if (nvs_get_str(h, ks, e->ssid, &len) != ESP_OK || !e->ssid[0]) continue;
        len = sizeof(e->pass);
        if (nvs_get_str(h, kp, e->pass, &len) != ESP_OK) e->pass[0] = 0;
        s_saved_n++;
    }
    size_t len = sizeof(s_ap_pass);
    if (nvs_get_str(h, "ap_pass", s_ap_pass, &len) != ESP_OK) s_ap_pass[0] = 0;
    nvs_close(h);
}

static esp_err_t save_list(const net_t *list, int n)
{
    nvs_handle_t h;
    esp_err_t r = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (r != ESP_OK) return r;
    for (int i = 0; i < WIFI_SAVED_MAX && r == ESP_OK; i++) {
        char ks[12], kp[12];
        snprintf(ks, sizeof(ks), "s%d", i);
        snprintf(kp, sizeof(kp), "p%d", i);
        if (i < n) {
            r = nvs_set_str(h, ks, list[i].ssid);
            if (r == ESP_OK) r = nvs_set_str(h, kp, list[i].pass);
        } else {
            nvs_erase_key(h, ks);            /* нет ключа — не ошибка */
            nvs_erase_key(h, kp);
        }
    }
    if (r == ESP_OK) r = nvs_set_u8(h, "cnt", (uint8_t)n);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r;
}

static esp_err_t save_ap_pass(const char *pass)
{
    nvs_handle_t h;
    esp_err_t r = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (r != ESP_OK) return r;
    r = nvs_set_str(h, "ap_pass", pass);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r;
}

/** Свой пароль у каждой машины (ТЗ §8): при первом включении — случайный.
    WiFi ещё не включён, поэтому источник случайности включаем на время. */
static void ensure_ap_pass(void)
{
    if (strlen(s_ap_pass) >= 8) return;
    static const char ABC[] = "abcdefghjkmnpqrstuvwxyz23456789";   /* без 0/o и 1/l/i */
    bootloader_random_enable();
    for (int i = 0; i < 10; i++) s_ap_pass[i] = ABC[esp_random() % (sizeof(ABC) - 1)];
    bootloader_random_disable();
    s_ap_pass[10] = 0;
    if (save_ap_pass(s_ap_pass) != ESP_OK) ESP_LOGE(TAG, "Пароль точки доступа не сохранился");
}

static void copy_field(uint8_t *dst, size_t cap, const char *src)
{
    size_t l = strlen(src);
    if (l > cap) l = cap;
    memcpy(dst, src, l);
}

/* ====================================================================
 *  События WiFi
 * ==================================================================== */

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            xEventGroupSetBits(s_eg, BIT_STARTED);
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            if (s_trying) {
                xEventGroupSetBits(s_eg, BIT_FAILED);
            } else if (s_mode == MODE_STA) {
                if (s_lost_since == 0) {
                    uint32_t t = now_ms();
                    s_lost_since = t ? t : 1u;
                    ESP_LOGW(TAG, "Сеть «%s» пропала, переподключаюсь", s_sta_ssid);
                }
                esp_wifi_connect();
            }
        } else if (id == WIFI_EVENT_AP_STACONNECTED) {
            wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)data;
            ESP_LOGI(TAG, "К точке доступа подключился " MACSTR, MAC2STR(e->mac));
        } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
            wifi_event_ap_stadisconnected_t *e = (wifi_event_ap_stadisconnected_t *)data;
            ESP_LOGI(TAG, "От точки доступа отключился " MACSTR, MAC2STR(e->mac));
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Адрес машины в сети: " IPSTR, IP2STR(&e->ip_info.ip));
        s_lost_since = 0;
        xEventGroupSetBits(s_eg, BIT_GOT_IP);
    }
}

/* ====================================================================
 *  Режимы
 * ==================================================================== */

static int try_network(const net_t *n)
{
    wifi_config_t c;
    memset(&c, 0, sizeof(c));
    copy_field(c.sta.ssid, sizeof(c.sta.ssid), n->ssid);
    copy_field(c.sta.password, sizeof(c.sta.password), n->pass);
    c.sta.threshold.authmode = n->pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    if (esp_wifi_set_config(WIFI_IF_STA, &c) != ESP_OK) return 0;
    xEventGroupClearBits(s_eg, BIT_GOT_IP | BIT_FAILED);
    if (esp_wifi_connect() != ESP_OK) return 0;
    EventBits_t b = xEventGroupWaitBits(s_eg, BIT_GOT_IP | BIT_FAILED, pdTRUE, pdFALSE,
                                        pdMS_TO_TICKS(WIFI_TRY_MS));
    if (b & BIT_GOT_IP) return 1;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    return 0;
}

/** Каждая сеть — до двух попыток: роутеры иногда срывают первое рукопожатие */
static int connect_saved(void)
{
    s_trying = 1;
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    xEventGroupWaitBits(s_eg, BIT_STARTED, pdFALSE, pdFALSE, pdMS_TO_TICKS(3000));
    /* Без сна (AUDIT W-18): по умолчанию приёмник спит между маяками роутера,
       и рассылки для всех — «у кого этот адрес?», «кто ev-car.local?» —
       теряются. Плата в сети есть, а открыть её неоткуда. */
    if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK) ESP_LOGW(TAG, "Сон WiFi не выключился");
    for (int i = 0; i < s_saved_n; i++) {
        ESP_LOGI(TAG, "Пробую сеть «%s»", s_saved[i].ssid);
        if (try_network(&s_saved[i]) || try_network(&s_saved[i])) {
            memcpy(s_sta_ssid, s_saved[i].ssid, sizeof(s_sta_ssid));
            s_lost_since = 0;
            s_mode = MODE_STA;
            s_trying = 0;
            return 1;
        }
    }
    s_trying = 0;
    ESP_LOGW(TAG, "Ни одна сохранённая сеть не ответила");
    return 0;
}

static void start_ap(void)
{
    s_mode = MODE_NONE;                     /* без переподключений к сети */
    esp_wifi_stop();
    wifi_config_t c;
    memset(&c, 0, sizeof(c));
    copy_field(c.ap.ssid, sizeof(c.ap.ssid), s_ap_ssid);
    c.ap.ssid_len = (uint8_t)strlen(s_ap_ssid);
    copy_field(c.ap.password, sizeof(c.ap.password), s_ap_pass);
    c.ap.channel = 1;
    c.ap.max_connection = 4;
    c.ap.authmode = WIFI_AUTH_WPA2_PSK;
    esp_wifi_set_mode(WIFI_MODE_AP);
    esp_wifi_set_config(WIFI_IF_AP, &c);
    esp_wifi_start();
    s_mode = MODE_AP;
    ESP_LOGI(TAG, "Своя точка доступа «%s», адрес 192.168.4.1", s_ap_ssid);
}

static void wifi_task(void *arg)
{
    (void)arg;
    if (s_saved_n > 0 && connect_saved()) {
        /* Домашняя сеть пропала надолго (машина уехала из зоны) — телефону
           нужна прямая связь: своя точка доступа */
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            uint32_t lost = s_lost_since;
            if (lost && (uint32_t)(now_ms() - lost) >= WIFI_LOST_TO_AP_MS) {
                ESP_LOGW(TAG, "Сети «%s» нет дольше %u с", s_sta_ssid, (unsigned)(WIFI_LOST_TO_AP_MS / 1000u));
                break;
            }
        }
    }
    start_ap();
    vTaskDelete(NULL);
}

void wifi_mgr_start(void)
{
    load();
    ensure_ap_pass();
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "EV-Car-%02X%02X", mac[4], mac[5]);

    s_eg = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_if = esp_netif_create_default_wifi_sta();
    s_ap_if = esp_netif_create_default_wifi_ap();
    /* Имя уходит роутеру в запросе DHCP — до первого подключения */
    esp_netif_set_hostname(s_sta_if, HOSTNAME);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);   /* список сетей храним сами */
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL);

    /* mDNS (ADR-0051): ev-car.local на обоих интерфейсах — в своей точке
       доступа и в домашней сети. Одно имя — один адрес страницы, и метка
       доверенного устройства одна на оба режима (ADR-0048). Не поднялся —
       работают адреса */
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(HOSTNAME);
        mdns_instance_name_set("EV Controller");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    } else {
        ESP_LOGW(TAG, "mDNS не поднялся: имя %s.local не откроется, адреса работают", HOSTNAME);
    }

    /* Пароль печатается при каждом запуске: без него к машине не подключиться */
    ESP_LOGI(TAG, "Точка доступа машины: «%s», пароль «%s»; сохранённых сетей: %d; имя — http://%s.local",
             s_ap_ssid, s_ap_pass, s_saved_n, HOSTNAME);
    xTaskCreate(wifi_task, "wifi_mgr", 4096, NULL, 3, NULL);
}

/* ====================================================================
 *  Страница /wifi
 * ==================================================================== */

/** Дописать строку JSON в кавычках; управляющие символы выбрасываются */
static void put_quoted(char *out, size_t cap, size_t *n, const char *s)
{
    if (*n + 1 < cap) out[(*n)++] = '"';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20) continue;
        if (c == '"' || c == '\\') {
            if (*n + 2 < cap) { out[(*n)++] = '\\'; out[(*n)++] = (char)c; }
        } else if (*n + 1 < cap) {
            out[(*n)++] = (char)c;
        }
    }
    if (*n + 1 < cap) out[(*n)++] = '"';
    out[*n < cap ? *n : cap - 1] = 0;
}

static void put_raw(char *out, size_t cap, size_t *n, const char *s)
{
    for (; *s && *n + 1 < cap; s++) out[(*n)++] = *s;
    out[*n] = 0;
}

int wifi_mgr_addr(char *ip, size_t cap)
{
    if (cap == 0) return 0;
    ip[0] = 0;
    int mode = s_mode;
    esp_netif_ip_info_t info;
    esp_netif_t *nif = (mode == MODE_AP) ? s_ap_if : s_sta_if;
    if (mode != MODE_NONE && nif && esp_netif_get_ip_info(nif, &info) == ESP_OK && info.ip.addr)
        snprintf(ip, cap, IPSTR, IP2STR(&info.ip));
    return mode == MODE_STA ? 1 : mode == MODE_AP ? 2 : 0;
}

size_t wifi_mgr_status_json(char *out, size_t cap)
{
    if (cap == 0) return 0;
    size_t n = 0;
    int mode = s_mode;
    char ip[20] = "";
    esp_netif_ip_info_t info;
    esp_netif_t *nif = (mode == MODE_AP) ? s_ap_if : s_sta_if;
    if (mode != MODE_NONE && nif && esp_netif_get_ip_info(nif, &info) == ESP_OK && info.ip.addr)
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&info.ip));

    put_raw(out, cap, &n, "{\"mode\":");
    put_quoted(out, cap, &n, mode == MODE_STA ? "sta" : mode == MODE_AP ? "ap" : "none");
    put_raw(out, cap, &n, ",\"ssid\":");
    put_quoted(out, cap, &n, mode == MODE_STA ? s_sta_ssid : "");
    put_raw(out, cap, &n, ",\"ip\":");
    put_quoted(out, cap, &n, ip);
    put_raw(out, cap, &n, ",\"ap_ssid\":");
    put_quoted(out, cap, &n, s_ap_ssid);
    put_raw(out, cap, &n, ",\"saved\":[");
    for (int i = 0; i < s_saved_n; i++) {
        if (i) put_raw(out, cap, &n, ",");
        put_quoted(out, cap, &n, s_saved[i].ssid);
    }
    put_raw(out, cap, &n, "]}");
    return n;
}

esp_err_t wifi_mgr_save_network(const char *ssid, const char *pass)
{
    if (!ssid[0] || strlen(ssid) > 32 || strlen(pass) > 64) return ESP_ERR_INVALID_ARG;
    net_t list[WIFI_SAVED_MAX];
    int n = 0;
    memset(list, 0, sizeof(list));
    memcpy(list[0].ssid, ssid, strlen(ssid) + 1);
    memcpy(list[0].pass, pass, strlen(pass) + 1);
    n = 1;
    for (int i = 0; i < s_saved_n && n < WIFI_SAVED_MAX; i++) {
        if (strcmp(s_saved[i].ssid, ssid) == 0) continue;     /* та же сеть — новым паролем */
        list[n++] = s_saved[i];
    }
    esp_err_t r = save_list(list, n);
    if (r == ESP_OK) {
        memcpy(s_saved, list, sizeof(list));
        s_saved_n = n;
    }
    return r;
}

esp_err_t wifi_mgr_forget_all(void)
{
    esp_err_t r = save_list(NULL, 0);
    if (r == ESP_OK) s_saved_n = 0;
    return r;
}

esp_err_t wifi_mgr_set_ap_password(const char *pass)
{
    size_t l = strlen(pass);
    if (l < 8 || l > 63) return ESP_ERR_INVALID_ARG;
    esp_err_t r = save_ap_pass(pass);
    if (r == ESP_OK) memcpy(s_ap_pass, pass, l + 1);
    return r;
}
