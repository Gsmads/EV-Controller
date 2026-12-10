/**
 * @file auth_store.cpp
 * @brief Хранилище разрешения запуска в NVS (ADR-0048)
 */
#include "auth_store.h"

#include "nvs.h"
#include "esp_log.h"
#include "esp_random.h"
#include "bootloader_random.h"

#include <string.h>

#define NVS_NS  "auth"

static const char *TAG = "auth";

/* Метки с подписями одним блоком: другой длины (прошлая раскладка) — не
   читается, и устройства подтверждаются PIN заново */
typedef struct {
    uint8_t tokens[AUTH_TOKENS_MAX][AUTH_TOKEN_LEN];
    char    labels[AUTH_TOKENS_MAX][AUTH_LABEL_LEN];
    uint8_t used;
    uint8_t next;
} tokens_blob_t;

/** 4–6 цифр: иначе запись во флеше испорчена, и PIN создаётся заново */
static int pin_valid(const char *p)
{
    size_t n = strlen(p);
    if (n < AUTH_PIN_MIN || n > AUTH_PIN_MAX) return 0;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return 0;
    }
    return 1;
}

void auth_store_load(auth_store_t *s)
{
    memset(s, 0, sizeof(*s));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s->pin);
        if (nvs_get_str(h, "pin", s->pin, &len) != ESP_OK) s->pin[0] = 0;
        static tokens_blob_t b;       /* 322 байта — не на стеке главной задачи */
        len = sizeof(b);
        if (nvs_get_blob(h, "tok", &b, &len) == ESP_OK && len == sizeof(b)) {
            memcpy(s->tokens, b.tokens, sizeof(s->tokens));
            memcpy(s->labels, b.labels, sizeof(s->labels));
            for (int i = 0; i < AUTH_TOKENS_MAX; i++) s->labels[i][AUTH_LABEL_LEN - 1] = 0;
            s->used = b.used;
            s->next = b.next;
        }
        nvs_close(h);
    }
    if (!pin_valid(s->pin)) {
        /* Первое включение: свой PIN у каждой машины. WiFi ещё не включён —
           источник случайности включаем на время. */
        bootloader_random_enable();
        for (int i = 0; i < AUTH_PIN_MAX; i++) s->pin[i] = (char)('0' + esp_random() % 10u);
        bootloader_random_disable();
        s->pin[AUTH_PIN_MAX] = 0;
        auth_store_save(s);
    }
    ESP_LOGI(TAG, "PIN разрешения запуска: %s; доверенных устройств: %d",
             s->pin, __builtin_popcount(s->used));
}

uint8_t auth_store_save(const auth_store_t *s)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "Хранилище разрешения не открылось");
        return 0;
    }
    static tokens_blob_t b;           /* пишет одна задача: при первом включении главная, дальше — моста */
    memcpy(b.tokens, s->tokens, sizeof(b.tokens));
    memcpy(b.labels, s->labels, sizeof(b.labels));
    b.used = s->used;
    b.next = s->next;
    esp_err_t r = nvs_set_str(h, "pin", s->pin);
    if (r == ESP_OK) r = nvs_set_blob(h, "tok", &b, sizeof(b));
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) ESP_LOGE(TAG, "Хранилище разрешения не записалось");
    return r == ESP_OK ? 1u : 0u;
}

uint16_t auth_grace_minutes(void)
{
    nvs_handle_t h;
    uint16_t m = AUTH_GRACE_MIN_DEFAULT;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u16(h, "grace", &m) != ESP_OK || m > AUTH_GRACE_MIN_MAX) m = AUTH_GRACE_MIN_DEFAULT;
        nvs_close(h);
    }
    return m;
}

uint8_t auth_set_grace_minutes(uint16_t m)
{
    nvs_handle_t h;
    if (m > AUTH_GRACE_MIN_MAX || nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return 0;
    esp_err_t r = nvs_set_u16(h, "grace", m);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r == ESP_OK ? 1u : 0u;
}
