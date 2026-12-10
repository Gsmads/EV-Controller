/**
 * @file web_files.cpp
 * @brief Поиск файла веба по пути запроса
 */
#include "web_files.h"
#include "web_assets.h"     /* сгенерирован pack_web.py в каталоге сборки */

#include <string.h>

const web_file_t *web_file_find(const char *path, size_t len)
{
    for (size_t i = 0; i < WEB_FILE_COUNT; i++) {
        const char *p = WEB_FILES[i].path;
        if (strlen(p) == len && memcmp(p, path, len) == 0) return &WEB_FILES[i];
    }
    return 0;
}
