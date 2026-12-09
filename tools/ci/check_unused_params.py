#!/usr/bin/env python3
"""Сторож флага «не используется» в реестре настроек (ADR-0044, AUDIT W-10).

Поле settings_t, которое прошивка не читает, помечено в реестре
(firmware/cfg_params.cpp) флагом UNUSED: запись в него отвергается NACK «не
реализовано», а веб показывает его серым. Флаг полезен, только пока он
правдив, и этот сторож держит его правдивым в обе стороны:

  * поле с флагом, которое кто-то читает, — функция появилась, а флаг
    забыли снять: веб прячет работающую настройку, запись отвергается;
  * поле без флага, которое не читает никто, — запись получает ACK и ничего
    не меняет в машине (CLAUDE.md §7).

«Читает» — в коде firmware/ (кроме cfg_params.cpp и cfg_settings.cpp, где
поле описано, получает умолчание и проверяется) есть обращение `.поле` или
`->поле`. Комментарии и строковые литералы не считаются: исходник чистится
так же, как в check_layer_boundaries.py, — тем же кодом.

Поля «только чтение» (выравнивание, направление профиля) не проверяются:
их запись отвергается и так.

Коды возврата: 0 — флаг совпадает с кодом, 1 — расхождение, 2 — проверить
не удалось (нет реестра, записи не распознаны, нечитаемый файл).

ЧЕГО ЭТОТ СТОРОЖ НЕ ПОКРЫВАЕТ:

  * Совпадение имён. Обращение `.direction` к полю другой структуры
    засчитается как чтение поля настроек с тем же именем. Сторож тогда
    промолчит о непрочитанном поле; ложной тревоги это не даёт.
  * Чтение не по имени: по смещению, через memcpy или указатель на байты.
    Такое чтение сторож не увидит и потребует флаг.
  * Смысл чтения. Поле, которое читается и ни на что не влияет, сторож
    считает используемым.

Запуск:
    tools/ci/check_unused_params.py
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from check_layer_boundaries import (  # noqa: E402  (путь задан строкой выше)
    GuardError, RC_BROKEN, RC_CLEAN, RC_VIOLATION, read_source, sources,
)

REGISTRY = "firmware/cfg_params.cpp"
# Где поле описано, получает умолчание, мигрирует и проверяется. Обращения
# здесь — не использование.
NOT_USE = {REGISTRY, "firmware/cfg_settings.cpp"}

# { { 0x0109, P(pedal_curve), PARAM_U8, STOP_ONLY | PARAM_FLAG_ALLOW_FF | UNUSED,
# Флаги — от типа до следующей запятой; выражение может переноситься.
ENTRY = re.compile(
    r"\{\s*\{\s*(0x[0-9A-Fa-f]+)\s*,\s*([SP])\s*\(\s*(\w+)\s*\)\s*,"
    r"\s*(PARAM_U8|PARAM_U16|PARAM_I16)\s*,\s*([^,]*?)\s*,")

# Реестр описывает десятки полей. Меньше — значит записи перестали
# распознаваться, и «расхождений нет» было бы ложью.
MIN_ENTRIES = 20


def registry_entries():
    """[(id, имя поля, флаги — множество слов, номер строки)] из реестра."""
    lines = read_source(REGISTRY)
    text = "\n".join(clean for _, _, clean in lines)
    entries = []
    for m in ENTRY.finditer(text):
        line = text.count("\n", 0, m.start()) + 1
        flags = set(re.findall(r"\w+", m.group(5)))
        entries.append((m.group(1), m.group(3), flags, line))
    if len(entries) < MIN_ENTRIES:
        raise GuardError(
            "в %s распознано записей реестра: %d, ожидалось не меньше %d.\n"
            "Формат записи изменился — сторож его не понимает."
            % (REGISTRY, len(entries), MIN_ENTRIES))
    return entries


def reads(names):
    """{имя поля: [файл:строка, ...]} для обращений .имя и ->имя."""
    pattern = re.compile(r"(?:\.|->)\s*(" + "|".join(sorted(names)) + r")\b")
    found = {name: [] for name in names}
    for path in sources("firmware"):
        if path in NOT_USE:
            continue
        for num, _, clean in read_source(path):
            for m in pattern.finditer(clean):
                found[m.group(1)].append("%s:%d" % (path, num))
    return found


def check():
    entries = registry_entries()
    checked = [(i, n, f, ln) for i, n, f, ln in entries if "PARAM_FLAG_READONLY" not in f]
    found = reads({name for _, name, _, _ in checked})

    stale, missing = [], []
    for ident, name, flags, line in checked:
        unused = bool(flags & {"UNUSED", "PARAM_FLAG_UNUSED"})
        if unused and found[name]:
            stale.append((ident, name, line, found[name]))
        elif not unused and not found[name]:
            missing.append((ident, name, line))

    for ident, name, line, where in stale:
        print("%s:%d: %s (%s) помечено «не используется», но его читают: %s.\n"
              "    Функция появилась — снимите флаг UNUSED той же правкой."
              % (REGISTRY, line, name, ident, ", ".join(where[:3])))
    for ident, name, line in missing:
        print("%s:%d: %s (%s) не читает никто, а флага нет: запись получит ACK "
              "и ничего не изменит.\n    Поставьте флаг UNUSED (ADR-0044)."
              % (REGISTRY, line, name, ident))
    if stale or missing:
        return RC_VIOLATION
    unused_count = sum(1 for _, _, f, _ in checked if f & {"UNUSED", "PARAM_FLAG_UNUSED"})
    print("Сторож W-10: флаг «не используется» совпадает с кодом "
          "(записей реестра %d, с флагом %d)." % (len(entries), unused_count))
    return RC_CLEAN


def main():
    try:
        return check()
    except GuardError as err:
        print(file=sys.stderr)
        print("ОТКАЗ СТОРОЖА: %s" % err, file=sys.stderr)
        print("Это не расхождение, а невозможность проверить. Код возврата 2.", file=sys.stderr)
        return RC_BROKEN


if __name__ == "__main__":
    sys.exit(main())
