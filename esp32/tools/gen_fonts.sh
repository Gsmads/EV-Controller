#!/bin/sh
# ============================================================================
#  Шрифты круглого дисплея (ADR-0054): Inter → массивы C для LVGL 9
#
#  Запуск из корня репозитория:
#      esp32/tools/gen_fonts.sh [папка с Inter-*.otf и InterDisplay-*.otf]
#  По умолчанию — /usr/share/fonts/opentype/inter (пакет fonts-inter в
#  Debian и Ubuntu). Те же файлы — https://rsms.me/inter/ (Inter 4.0).
#
#  Нужен Node.js: утилиту lv_font_conv 1.5.3 (лицензия MIT) npx скачает сам.
#  Она нужна только здесь, на компьютере: в прошивку попадают готовые
#  массивы из esp32/main/fonts. Лицензия Inter — SIL OFL 1.1, текст рядом
#  с массивами: esp32/main/fonts/LICENSE-Inter.txt.
#
#  Набор знаков у каждого размера свой — только то, что дисплей пишет этим
#  размером: флеш не тратится на лишнее. Новая надпись с новой буквой —
#  дописать знак сюда и перезапустить.
# ============================================================================
set -e
SRC="${1:-/usr/share/fonts/opentype/inter}"
OUT="$(cd "$(dirname "$0")/../main/fonts" && pwd)"
CONV="${LV_FONT_CONV:-npx --yes lv_font_conv@1.5.3}"   # своя копия утилиты: LV_FONT_CONV=путь
COMMON="--bpp 4 --format lvgl --no-compress --lv-include lvgl.h"
CYR="0x401,0x410-0x44F,0x451"                 # А–я, Ё, ё
TEXT="0x20-0x7E,$CYR,0xAB,0xBB,0x2014,0x2026" # латиница, цифры, знаки, «» — …
UPPER="0x20-0x5F,0x401,0x410-0x42F"           # плашки: только прописные

gen() {
    name=$1
    shift
    (cd "$SRC" && $CONV $COMMON "$@" --lv-font-name "$name" -o "$OUT/$name.c")
    echo "$name.c"
}

# Скорость: целые и дробная часть, тире «нет данных»
gen ev_font_speed74 --font InterDisplay-SemiBold.otf --size 74 --symbols "0123456789—"
gen ev_font_frac36  --font InterDisplay-SemiBold.otf --size 36 --symbols ",0123456789"
# «СТОП» на E-STOP и «EV» на заставке
gen ev_font_big46   --font InterDisplay-Bold.otf     --size 46 --symbols "СТОПEV"
# Заголовки: «Отпусти газ», «Запуск заблокирован», «Стоянка»
gen ev_font_title22 --font Inter-Bold.otf            --size 22 -r "$TEXT"
# Позиции рычага
gen ev_font_gear17  --font Inter-Bold.otf            --size 17 --symbols "PR12"
# Плашки: «ЭКО», «НЕТ СВЯЗИ»
gen ev_font_chip14  --font Inter-SemiBold.otf        --size 14 -r "$UPPER"
# Подписи: «км/ч», «Nano не отвечает», адрес, «макс. 14,2 км/ч»
gen ev_font_text14  --font Inter-Medium.otf          --size 14 -r "$TEXT"
# Числа у концов шкалы
gen ev_font_small12 --font Inter-Medium.otf          --size 12 --symbols "0123456789"
