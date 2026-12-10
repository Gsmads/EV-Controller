#!/usr/bin/env python3
"""
Вшивает веб в прошивку ESP32: каждый файл сжимается gzip и становится
массивом байт в заголовке C. Таблица WEB_FILES связывает путь запроса
с данными и типом.

    pack_web.py ВЫХОД.h КАТАЛОГ [КАТАЛОГ...]

Каталоги — корни сайта: файл КАТАЛОГ/js/app.js отдаётся по пути /js/app.js.
Один путь в двух каталогах — ошибка, а не тихая подмена.

Сборка ESP-IDF вызывает скрипт сама (esp32/main/CMakeLists.txt): веб — тот
же tools/gui/static, что раздаёт мост, плюс страницы ESP32 из esp32/web.
gzip с mtime=0: одинаковые файлы дают одинаковую прошивку.
"""
import gzip
import os
import sys

MIME = {
    '.html': 'text/html; charset=utf-8',
    '.js': 'text/javascript; charset=utf-8',
    '.css': 'text/css; charset=utf-8',
    '.json': 'application/json',
    '.svg': 'image/svg+xml',
    '.png': 'image/png',
    '.ico': 'image/x-icon',
    '.txt': 'text/plain; charset=utf-8',
}


def collect(roots):
    files = {}
    for root in roots:
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames.sort()
            for name in sorted(filenames):
                if name.startswith('.'):
                    continue
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, root).replace(os.sep, '/')
                url = '/' + rel
                if url in files:
                    raise SystemExit(f'pack_web: путь {url} есть и в {files[url]}, и в {full}')
                files[url] = full
    return files


def c_string(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    out, roots = sys.argv[1], sys.argv[2:]
    files = collect(roots)
    lines = [
        '/* Сгенерировано esp32/tools/pack_web.py — не править руками */',
        '#pragma once',
        '#include <stdint.h>',
        '#include <stddef.h>',
        '#include "web_files.h"',
        '',
    ]
    table = []
    raw_total = gz_total = 0
    for i, (url, path) in enumerate(sorted(files.items())):
        ext = os.path.splitext(path)[1].lower()
        mime = MIME.get(ext)
        if mime is None:
            raise SystemExit(f'pack_web: неизвестный тип файла {path}')
        with open(path, 'rb') as f:
            raw = f.read()
        gz = gzip.compress(raw, compresslevel=9, mtime=0)
        raw_total += len(raw)
        gz_total += len(gz)
        lines.append(f'/* {url}: {len(raw)} -> {len(gz)} байт */')
        lines.append(f'static const uint8_t WEB_F{i}[{len(gz)}] = {{')
        for k in range(0, len(gz), 24):
            lines.append('    ' + ','.join(f'0x{b:02x}' for b in gz[k:k + 24]) + ',')
        lines.append('};')
        table.append(f'    {{ {c_string(url)}, {c_string(mime)}, WEB_F{i}, sizeof(WEB_F{i}) }},')
    lines.append('')
    lines.append(f'/* Всего {len(files)} файлов: {raw_total} байт, сжато {gz_total} */')
    lines.append('static const web_file_t WEB_FILES[] = {')
    lines.extend(table)
    lines.append('};')
    lines.append('#define WEB_FILE_COUNT (sizeof(WEB_FILES) / sizeof(WEB_FILES[0]))')
    text = '\n'.join(lines) + '\n'
    # Перезаписать, только если изменилось: иначе каждая сборка пересобирала бы веб
    try:
        with open(out, 'r', encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(out, 'w', encoding='utf-8') as f:
        f.write(text)


if __name__ == '__main__':
    main()
