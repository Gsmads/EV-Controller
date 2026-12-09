/**
 * @file web_files.h
 * @brief Веб, вшитый в прошивку: путь запроса → сжатые gzip данные
 *
 * Таблицу собирает esp32/tools/pack_web.py при сборке: tools/gui/static
 * (тот же веб, что раздаёт мост) и страницы ESP32 из esp32/web.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char    *path;   /**< путь запроса, например "/js/app.js" */
    const char    *mime;   /**< Content-Type */
    const uint8_t *gz;     /**< содержимое, сжатое gzip */
    size_t         len;    /**< длина сжатого */
} web_file_t;

/**
 * @brief Найти файл по пути запроса
 * @param path Путь без строки запроса ("?…"), длина len
 * @return Файл или NULL
 */
const web_file_t *web_file_find(const char *path, size_t len);
