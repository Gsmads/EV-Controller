/**
 * @file lights_store.cpp
 * @brief Настройки света во флеше
 */
#include "lights_store.h"

#include "nvs.h"
#include "esp_log.h"
#include <string.h>

#define NVS_NS          "lights"
#define STORE_VERSION   1u      /* меняется вместе с lights_cfg_t */

static const char *TAG = "lights";

typedef struct {
    uint8_t      version;
    lights_cfg_t cfg;
} blob_t;

void lights_store_load(lights_cfg_t *c)
{
    lights_cfg_default(c);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "Настроек света нет — умолчания");
        return;
    }
    blob_t b;
    size_t len = sizeof(b);
    esp_err_t r = nvs_get_blob(h, "cfg", &b, &len);
    nvs_close(h);
    if (r != ESP_OK || len != sizeof(b) || b.version != STORE_VERSION) {
        ESP_LOGW(TAG, "Настройки света другой версии или повреждены — умолчания");
        return;
    }
    if (lights_cfg_check(&b.cfg) != LIGHTS_CFG_OK) {
        ESP_LOGW(TAG, "Настройки света не проходят проверку — умолчания");
        return;
    }
    *c = b.cfg;
}

uint8_t lights_store_save(const lights_cfg_t *c)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return 0;
    blob_t b;
    memset(&b, 0, sizeof(b));
    b.version = STORE_VERSION;
    b.cfg = *c;
    esp_err_t r = nvs_set_blob(h, "cfg", &b, sizeof(b));
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    if (r != ESP_OK) ESP_LOGE(TAG, "Настройки света не записались");
    return r == ESP_OK ? 1u : 0u;
}
