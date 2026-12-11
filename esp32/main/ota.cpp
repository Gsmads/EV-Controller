/**
 * @file ota.cpp
 * @brief Обновление прошивки ESP32 по WiFi (ТЗ §3.2, ADR-0050)
 */
#include "ota.h"
#include "ev_bridge.h"

#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_log.h"

#include <stdio.h>
#include <string.h>

#define OTA_CHUNK         4096u
#define OTA_RECV_RETRIES  5        /* подряд по 5 с тишины — связь оборвалась */
#define OTA_CONFIRM_MS    30000u   /* столько без сбоя — новая прошивка годная */
#define OTA_RESTART_MS    1500u    /* ответ успевает уйти */

static const char *TAG = "ota";

/** Ответ странице. msg — свои строки без кавычек и обратной косой */
static esp_err_t answer(httpd_req_t *req, int ok, const char *msg)
{
    char buf[320];
    int n = snprintf(buf, sizeof(buf), "{\"ok\":%s,\"msg\":\"%s\"}", ok ? "true" : "false", msg);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

esp_err_t ota_http_get(httpd_req_t *req)
{
    const esp_app_desc_t *d = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (run) esp_ota_get_state_partition(run, &st);
    char buf[400];
    int n = snprintf(buf, sizeof(buf),
                     "{\"project\":\"%.32s\",\"version\":\"%.32s\",\"date\":\"%.16s\",\"time\":\"%.16s\","
                     "\"idf\":\"%.32s\",\"partition\":\"%s\",\"pending\":%s}",
                     d->project_name, d->version, d->date, d->time, d->idf_ver,
                     run ? run->label : "?", st == ESP_OTA_IMG_PENDING_VERIFY ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, buf, n);
}

/** Начало файла: прошивка ли это ESP32 и нашего ли проекта. NULL — годится */
static const char *check_image(const char *buf, size_t have)
{
    const size_t off = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
    if (have < off + sizeof(esp_app_desc_t)) return "Файл слишком короткий для прошивки";
    if ((uint8_t)buf[0] != ESP_IMAGE_HEADER_MAGIC) return "Это не прошивка ESP32";
    esp_app_desc_t d;
    memcpy(&d, buf + off, sizeof(d));
    if (d.magic_word != ESP_APP_DESC_MAGIC_WORD) return "Это не прошивка ESP-IDF";
    const esp_app_desc_t *own = esp_app_get_description();
    if (strncmp(d.project_name, own->project_name, sizeof(d.project_name)) != 0)
        return "Это прошивка другого проекта, нужна ev_block1";
    return NULL;
}

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

esp_err_t ota_http_post(httpd_req_t *req)
{
    static char buf[OTA_CHUNK];          /* обработчики httpd идут по одному */

    /* Запись флеша на ходу задерживала бы приём линии, а перезапуск ESP32
       на ходу оставил бы Nano без пульта на несколько секунд */
    if (ev_bridge_moving()) return answer(req, 0, "Машина едет: прошивка обновляется только на стоянке");

    /* PIN — в заголовке, а не в адресе: адреса оседают в журналах.
       Неверные считаются вместе с неверными на пульте и на /wifi */
    ev_auth_req_t q;
    ev_auth_resp_t r;
    memset(&q, 0, sizeof(q));
    if (httpd_req_get_hdr_value_str(req, "X-PIN", q.pin, sizeof(q.pin)) != ESP_OK || !q.pin[0])
        return answer(req, 0, "Нужен PIN разрешения запуска");
    q.op = EV_AUTH_CHECK;
    ev_bridge_auth(&q, &r);
    if (r.result == EV_AUTH_WRONG_PIN) return answer(req, 0, "PIN неверный");
    if (r.result == EV_AUTH_PAUSE) return answer(req, 0, "Много неверных PIN подряд: подождите минуту");
    if (r.result != EV_AUTH_DONE) return answer(req, 0, "PIN не задан");

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return answer(req, 0, "Нет слота для новой прошивки");
    if (req->content_len < 1024 || req->content_len > part->size)
        return answer(req, 0, "Размер файла не подходит для прошивки");

    const size_t head = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    esp_ota_handle_t h = 0;
    bool begun = false;
    size_t got = 0, have = 0;
    int retries = 0;
    const char *fail = NULL;
    ESP_LOGI(TAG, "Новая прошивка, %u байт → %s", (unsigned)req->content_len, part->label);
    while (got < req->content_len) {
        size_t room = sizeof(buf) - have, left = req->content_len - got;
        int n = httpd_req_recv(req, buf + have, left < room ? left : room);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++retries <= OTA_RECV_RETRIES) continue;
        if (n <= 0) { fail = "Связь оборвалась во время загрузки"; break; }
        retries = 0;
        got += (size_t)n;
        have += (size_t)n;
        if (!begun) {
            if (have < head && got < req->content_len) continue;   /* ждём начало целиком */
            fail = check_image(buf, have);
            if (fail) break;
            /* Стирание по ходу записи: не держит флеш секунды подряд */
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { fail = "Не удалось начать запись"; break; }
            begun = true;
        }
        if (have < sizeof(buf) && got < req->content_len) continue;
        if (ev_bridge_moving()) { fail = "Машина поехала: обновление прервано, работает прежняя прошивка"; break; }
        if (esp_ota_write(h, buf, have) != ESP_OK) { fail = "Запись во флеш не удалась"; break; }
        have = 0;
    }
    if (!fail && have) {                 /* хвост: файл кончился внутри куска */
        if (esp_ota_write(h, buf, have) != ESP_OK) fail = "Запись во флеш не удалась";
    }
    if (fail) {
        if (begun) esp_ota_abort(h);
        ESP_LOGW(TAG, "Обновление прервано: %s", fail);
        return answer(req, 0, fail);
    }
    esp_err_t e = esp_ota_end(h);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "Образ не прошёл проверку: %s", esp_err_to_name(e));
        return answer(req, 0, e == ESP_ERR_OTA_VALIDATE_FAILED ? "Файл повреждён: проверка образа не прошла"
                                                                : "Не удалось закончить запись");
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) return answer(req, 0, "Не удалось выбрать новую прошивку для запуска");
    ESP_LOGI(TAG, "Новая прошивка записана в %s — перезапуск", part->label);
    answer(req, 1, "Записано. Машина перезапускается с новой прошивкой; если она не заработает — вернётся прежняя");

    static esp_timer_handle_t t;
    if (!t) {
        esp_timer_create_args_t a;
        memset(&a, 0, sizeof(a));
        a.callback = restart_cb;
        a.name = "ota_restart";
        if (esp_timer_create(&a, &t) != ESP_OK) t = NULL;
    }
    if (t) esp_timer_start_once(t, (uint64_t)OTA_RESTART_MS * 1000u);
    return ESP_OK;
}

static void confirm_cb(void *arg)
{
    (void)arg;
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
        ESP_LOGI(TAG, "Новая прошивка проработала 30 с — отмечена годной, откат отменён");
}

void ota_confirm_later(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) return;
    ESP_LOGW(TAG, "Прошивка новая и не проверена: 30 с без сбоя — годная, иначе загрузчик вернёт прежнюю");
    static esp_timer_handle_t t;
    esp_timer_create_args_t a;
    memset(&a, 0, sizeof(a));
    a.callback = confirm_cb;
    a.name = "ota_confirm";
    if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, (uint64_t)OTA_CONFIRM_MS * 1000u);
}
