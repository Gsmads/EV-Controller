/**
 * @file wifi_mgr.cpp
 * @brief WiFi машины: своя точка доступа и домашняя сеть — вместе (ADR-0058)
 *
 * Когда подключаться к домашней сети и когда нужна точка доступа, решает ядро
 * (esp32/core/wifi_plan, тесты на компьютере). Здесь — сам WiFi: события
 * драйвера и просьбы страницы идут через очередь в одну задачу, она же держит
 * снимок состояния для страницы /wifi и дисплея.
 */
#include "wifi_mgr.h"
#include "wifi_plan.h"
#include "web_json.h"
#include "ev_bridge.h"           /* едет ли машина, открыт ли пульт через точку доступа */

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
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "wifi";

#define NVS_NS       "wifi"
#define HOSTNAME     "ev-car"   /* имя для DHCP (http://ev-car у многих роутеров) и mDNS (http://ev-car.local) */
#define TICK_MS      200        /* такт задачи: WIFI_PLAN_* — сотни миллисекунд и больше */
#define START_MS     3000u      /* ожидание включения WiFi */
#define RESTART_MS   5000       /* WiFi не включился — попробовать ещё раз */
#define AP_RETRY_MS  1000u      /* точка доступа не переключилась — через столько снова */
#define HOME_DWELL_MS 150       /* при поиске: столько на своём канале между чужими (30–150) */

static_assert(WIFI_SAVED_MAX == WIFI_PLAN_NETS_MAX, "сетей в ядре и во флеше — поровну");

typedef struct {
    char ssid[33];
    char pass[65];
} net_t;

/* События драйвера и просьбы страницы — задаче WiFi */
enum { EV_STARTED = 1, EV_JOINED, EV_GOT_IP, EV_LOST, EV_NETS, EV_RETRY, EV_AP };
typedef struct {
    uint8_t type;
    uint8_t arg;               /* EV_LOST — код причины; EV_GOT_IP — адреса совпали с точкой доступа; EV_AP — включить */
} wifi_ev_t;

static net_t              s_saved[WIFI_SAVED_MAX];   /* под s_lock: пишет страница, читает задача WiFi */
static int                s_saved_n;
static web_wifi_t         s_status;                  /* под s_lock: снимок для страницы и дисплея */
static char               s_ap_ssid[33];
static char               s_ap_pass[65];
static esp_netif_t       *s_sta_if;
static esp_netif_t       *s_ap_if;
static QueueHandle_t      s_q;
static SemaphoreHandle_t  s_lock;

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

static void post(uint8_t type, uint8_t arg)
{
    wifi_ev_t ev = { type, arg };
    /* Потерянное событие не страшно: попытка кончится по времени */
    if (xQueueSend(s_q, &ev, pdMS_TO_TICKS(100)) != pdTRUE) ESP_LOGW(TAG, "Очередь WiFi полна, событие %u потеряно", (unsigned)type);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            post(EV_STARTED, 0);
        } else if (id == WIFI_EVENT_STA_CONNECTED) {
            post(EV_JOINED, 0);
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            post(EV_LOST, ((const wifi_event_sta_disconnected_t *)data)->reason);
        } else if (id == WIFI_EVENT_AP_STACONNECTED) {
            const wifi_event_ap_staconnected_t *e = (const wifi_event_ap_staconnected_t *)data;
            ESP_LOGI(TAG, "К точке доступа подключился " MACSTR, MAC2STR(e->mac));
        } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
            const wifi_event_ap_stadisconnected_t *e = (const wifi_event_ap_stadisconnected_t *)data;
            ESP_LOGI(TAG, "От точки доступа отключился " MACSTR, MAC2STR(e->mac));
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Адрес машины в сети: " IPSTR, IP2STR(&e->ip_info.ip));
        esp_netif_ip_info_t ap;
        uint8_t same = (esp_netif_get_ip_info(s_ap_if, &ap) == ESP_OK &&
                        wifi_same_subnet(e->ip_info.ip.addr, e->ip_info.netmask.addr, ap.ip.addr, ap.netmask.addr));
        post(EV_GOT_IP, same);
    }
}

/* ====================================================================
 *  Задача WiFi
 * ==================================================================== */

/** Имя и пароль точки доступа. Можно только после того, как она в режиме WiFi есть */
static esp_err_t ap_config(void)
{
    wifi_config_t c;
    memset(&c, 0, sizeof(c));
    copy_field(c.ap.ssid, sizeof(c.ap.ssid), s_ap_ssid);
    c.ap.ssid_len = (uint8_t)strlen(s_ap_ssid);
    copy_field(c.ap.password, sizeof(c.ap.password), s_ap_pass);
    c.ap.channel = 1;                       /* в домашней сети — канал роутера: радио одно */
    c.ap.max_connection = 4;
    c.ap.authmode = WIFI_AUTH_WPA2_PSK;
    return esp_wifi_set_config(WIFI_IF_AP, &c);
}

/** Без сна (AUDIT W-18): со сном команды и E-STOP из домашней сети ждут
    маяка роутера, а рассылки для всех — «у кого этот адрес?», «кто
    ev-car.local?» — могут теряться. Экономить незачем: питание от машины */
static void no_sleep(void)
{
    if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK) ESP_LOGW(TAG, "Сон WiFi не выключился");
}

/** Точка доступа и клиент домашней сети — сразу оба */
static bool radio_start(void)
{
    esp_err_t r = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (r == ESP_OK) r = ap_config();
    if (r == ESP_OK) r = esp_wifi_start();
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "WiFi не включился: %s", esp_err_to_name(r));
        return false;
    }
    no_sleep();
    ESP_LOGI(TAG, "Своя точка доступа «%s», адрес 192.168.4.1", s_ap_ssid);
    return true;
}

/** Включить или выключить точку доступа при работающем WiFi: клиент домашней сети остаётся */
static bool ap_switch(bool on)
{
    esp_err_t r = esp_wifi_set_mode(on ? WIFI_MODE_APSTA : WIFI_MODE_STA);
    if (r == ESP_OK && on) {
        r = ap_config();
        if (r != ESP_OK) esp_wifi_set_mode(WIFI_MODE_STA);      /* без нашего пароля ей быть нельзя */
    }
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "Точка доступа не %s: %s", on ? "включилась" : "выключилась", esp_err_to_name(r));
        return false;
    }
    no_sleep();
    if (on) ESP_LOGI(TAG, "Своя точка доступа снова включена");
    else ESP_LOGI(TAG, "Своя точка доступа выключена: включится, когда машина поедет, потеряет домашнюю сеть или перезапустится");
    return true;
}

/** Поиск сети уводит радио с канала точки доступа на 120 мс и больше. Между
    чужими каналами — подольше на своём, чтобы пульт успевал сказать своё.
    Действует и на поиск при подключении; можно только после включения */
static void soften_scan(void)
{
    wifi_scan_default_params_t c;
    memset(&c, 0, sizeof(c));               /* 0 — значение по умолчанию */
    c.home_chan_dwell_time = HOME_DWELL_MS;
    esp_err_t r = esp_wifi_set_scan_parameters(&c);
    if (r != ESP_OK) ESP_LOGW(TAG, "Настройка поиска не принята: %s", esp_err_to_name(r));
}

/** Начать попытку. false — драйвер её не принял */
static bool sta_connect(int idx)
{
    net_t n;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool have = idx < s_saved_n;
    if (have) n = s_saved[idx];
    xSemaphoreGive(s_lock);
    if (!have) return false;

    wifi_config_t c;
    memset(&c, 0, sizeof(c));
    copy_field(c.sta.ssid, sizeof(c.sta.ssid), n.ssid);
    copy_field(c.sta.password, sizeof(c.sta.password), n.pass);
    c.sta.threshold.authmode = n.pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    /* Все каналы, а не первая найденная точка: с репитером или двумя роутерами
       одного имени первой попалась бы и самая дальняя */
    c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    ESP_LOGI(TAG, "Пробую сеть «%s»", n.ssid);
    esp_err_t r = esp_wifi_set_config(WIFI_IF_STA, &c);
    if (r == ESP_OK) r = esp_wifi_connect();
    if (r == ESP_OK) return true;
    ESP_LOGW(TAG, "Подключение не началось: %s", esp_err_to_name(r));
    esp_wifi_disconnect();                  /* не осталось ли прежней попытки */
    return false;
}

/** Сколько устройств на точке доступа машины */
static uint8_t phones_on_ap(void)
{
    wifi_sta_list_t l;
    return esp_wifi_ap_get_sta_list(&l) == ESP_OK ? (uint8_t)l.num : 0u;
}

static void put_ip(char out[16], esp_netif_t *nif)
{
    esp_netif_ip_info_t info;
    out[0] = 0;
    if (nif && esp_netif_get_ip_info(nif, &info) == ESP_OK && info.ip.addr) snprintf(out, 16, IPSTR, IP2STR(&info.ip));
}

/** Снимок состояния для страницы /wifi и дисплея */
static void publish(const wifi_plan_t *p, const wifi_ap_record_t *router, bool ap_on)
{
    web_wifi_t st;
    memset(&st, 0, sizeof(st));
    st.state = p->state;
    st.cur = p->idx;
    memcpy(st.fail, p->fail, sizeof(st.fail));      /* закрытая сеть без пароля — ниже */
    memcpy(st.reason, p->reason, sizeof(st.reason));
    st.lost = p->lost;
    memcpy(st.ap_ssid, s_ap_ssid, sizeof(st.ap_ssid));
    if (ap_on) {
        st.ap_on = 1;
        st.phones = phones_on_ap();
        put_ip(st.ap_ip, s_ap_if);
    }
    if (p->state == WIFI_PLAN_ONLINE) {
        put_ip(st.ip, s_sta_if);
        st.rssi = router->rssi;
        st.channel = router->primary;
        st.tkip = router->group_cipher == WIFI_CIPHER_TYPE_TKIP;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_saved_n; i++) {
        memcpy(st.saved[i], s_saved[i].ssid, sizeof(st.saved[i]));
        /* Без пароля драйвер ищет открытую сеть и про закрытую говорит «защита не та» */
        if (st.fail[i] == WIFI_FAIL_SECURITY && !s_saved[i].pass[0]) st.fail[i] = WIFI_FAIL_NEED_PASSWORD;
    }
    st.saved_n = (uint8_t)s_saved_n;
    s_status = st;
    xSemaphoreGive(s_lock);
}

static void on_lost(wifi_plan_t *p, uint8_t reason, uint32_t t)
{
    uint8_t was = p->state, idx = p->idx;
    wifi_plan_lost(p, reason, t);
    if (p->state != was) ESP_LOGW(TAG, "Домашняя сеть: %s (код %u)", wifi_fail_text(p->fail[idx]), (unsigned)reason);
}

/** Адрес от той ли сети, к которой подключаемся: прежняя попытка могла закончиться позже */
static bool same_net(const wifi_plan_t *p, const wifi_ap_record_t *router)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool same = p->idx < s_saved_n && strcmp((const char *)router->ssid, s_saved[p->idx].ssid) == 0;
    xSemaphoreGive(s_lock);
    return same;
}

static void wifi_task(void *arg)
{
    (void)arg;
    while (!radio_start()) {                /* без точки доступа к машине не попасть */
        esp_wifi_stop();
        vTaskDelay(pdMS_TO_TICKS(RESTART_MS));
    }

    static wifi_plan_t plan;
    static wifi_ap_record_t router;
    bool started = false, ap_on = true;
    uint32_t t0 = now_ms(), ap_failed = t0 - AP_RETRY_MS;
    wifi_plan_init(&plan, (uint8_t)s_saved_n, t0);
    for (;;) {
        wifi_ev_t ev;
        bool got = xQueueReceive(s_q, &ev, pdMS_TO_TICKS(TICK_MS)) == pdTRUE;
        wifi_plan_in_t in;
        in.linked = esp_wifi_sta_get_ap_info(&router) == ESP_OK;
        in.pults = (uint8_t)ev_bridge_pults_on_ap();
        in.moving = ev_bridge_moving() ? 1u : 0u;
        if (!in.linked) memset(&router, 0, sizeof(router));
        uint32_t t = now_ms();
        if (got) {
            switch (ev.type) {
            case EV_STARTED: started = true; soften_scan(); break;
            case EV_JOINED:  wifi_plan_joined(&plan); break;
            case EV_GOT_IP:
                if (in.linked && !same_net(&plan, &router)) wifi_plan_got_ip(&plan, WIFI_IP_OTHER_NET, t);
                else wifi_plan_got_ip(&plan, ev.arg ? WIFI_IP_SAME_SUBNET : WIFI_IP_OK, t);
                if (ev.arg) ESP_LOGW(TAG, "Домашняя сеть: %s", wifi_fail_text(WIFI_FAIL_SAME_SUBNET));
                break;
            case EV_LOST:    on_lost(&plan, ev.arg, t); break;
            case EV_NETS:
                xSemaphoreTake(s_lock, portMAX_DELAY);
                ev.arg = (uint8_t)s_saved_n;
                xSemaphoreGive(s_lock);
                wifi_plan_set_nets(&plan, ev.arg, t);
                break;
            case EV_RETRY:   wifi_plan_retry(&plan, t); break;
            case EV_AP:      wifi_plan_ap(&plan, ev.arg); break;
            default: break;
            }
        }
        if (started || (uint32_t)(t - t0) >= START_MS) {
            uint8_t was = plan.state, idx = plan.idx;
            wifi_action_t what = wifi_plan_tick(&plan, t, &in);
            /* Сразу, до подключения к сети: посреди него режим WiFi не менять */
            bool ap_want = !plan.ap_off;
            if (ap_want != ap_on && t - ap_failed >= AP_RETRY_MS) {
                if (ap_switch(ap_want)) ap_on = ap_want;
                else ap_failed = t;
            }
            switch (what) {
            case WIFI_DO_CONNECT:
                if (!sta_connect(plan.idx)) on_lost(&plan, 0, now_ms());
                break;
            case WIFI_DO_DISCONNECT:
                /* Время попытки вышло: драйвер об этом сам не скажет */
                if (was == WIFI_PLAN_CONNECTING && plan.fail[idx]) ESP_LOGW(TAG, "Домашняя сеть: %s", wifi_fail_text(plan.fail[idx]));
                esp_wifi_disconnect();
                break;
            default: break;
            }
        }
        publish(&plan, &router, ap_on);
    }
}

void wifi_mgr_start(void)
{
    load();
    ensure_ap_pass();
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "EV-Car-%02X%02X", mac[4], mac[5]);

    s_q = xQueueCreate(16, sizeof(wifi_ev_t));
    s_lock = xSemaphoreCreateMutex();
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
 *  Страница /wifi и дисплей
 * ==================================================================== */

static void snapshot(web_wifi_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

bool wifi_mgr_is_ap_addr(uint32_t ip)
{
    esp_netif_ip_info_t info;
    return s_ap_if && esp_netif_get_ip_info(s_ap_if, &info) == ESP_OK && info.ip.addr == ip;
}

bool wifi_mgr_on_ap(uint32_t ip)
{
    esp_netif_ip_info_t info;
    return s_ap_if && esp_netif_get_ip_info(s_ap_if, &info) == ESP_OK && wifi_on_ap(ip, info.ip.addr, info.netmask.addr);
}

int wifi_mgr_addr(char *ip, size_t cap)
{
    if (cap == 0) return 0;
    ip[0] = 0;
    if (!s_lock) return 0;                    /* дисплей запускается раньше WiFi */
    web_wifi_t st;
    snapshot(&st);
    int home = st.ip[0] != 0;
    snprintf(ip, cap, "%s", home ? st.ip : st.ap_ip);
    return home ? 1 : st.ap_ip[0] ? 2 : 0;
}

size_t wifi_mgr_status_json(uint8_t from_ap, uint8_t pults, char *out, size_t cap)
{
    web_wifi_t st;
    snapshot(&st);
    st.from_ap = from_ap;
    st.pults = pults;
    return web_json_wifi(&st, out, cap);
}

const char *wifi_mgr_ap_keep(uint8_t from_ap, uint8_t pults)
{
    web_wifi_t st;
    snapshot(&st);
    return wifi_ap_keep_text(st.state, from_ap, pults);
}

void wifi_mgr_ap(bool on) { post(EV_AP, on ? 1 : 0); }

esp_err_t wifi_mgr_save_network(const char *ssid, const char *pass)
{
    if (!ssid[0] || strlen(ssid) > 32 || strlen(pass) > 64) return ESP_ERR_INVALID_ARG;
    net_t list[WIFI_SAVED_MAX];
    int n = 0;
    memset(list, 0, sizeof(list));
    memcpy(list[0].ssid, ssid, strlen(ssid) + 1);
    memcpy(list[0].pass, pass, strlen(pass) + 1);
    n = 1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_saved_n && n < WIFI_SAVED_MAX; i++) {
        if (strcmp(s_saved[i].ssid, ssid) == 0) continue;     /* та же сеть — новым паролем */
        list[n++] = s_saved[i];
    }
    esp_err_t r = save_list(list, n);
    if (r == ESP_OK) {
        memcpy(s_saved, list, sizeof(list));
        s_saved_n = n;
    }
    xSemaphoreGive(s_lock);
    if (r == ESP_OK) post(EV_NETS, 0);
    return r;
}

esp_err_t wifi_mgr_forget_all(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t r = save_list(NULL, 0);
    if (r == ESP_OK) s_saved_n = 0;
    xSemaphoreGive(s_lock);
    if (r == ESP_OK) post(EV_NETS, 0);
    return r;
}

void wifi_mgr_retry(void) { post(EV_RETRY, 0); }

esp_err_t wifi_mgr_set_ap_password(const char *pass)
{
    size_t l = strlen(pass);
    if (l < 8 || l > 63) return ESP_ERR_INVALID_ARG;
    esp_err_t r = save_ap_pass(pass);
    if (r == ESP_OK) memcpy(s_ap_pass, pass, l + 1);
    return r;
}
