#!/usr/bin/env python3
"""Сторож: правила «кто какую команду может слать» у ESP32 и у моста совпадают.

ADR-0041 действует и для моста по USB (tools/gui/server.py), и для ESP32
(esp32/core/ctl_arbiter.cpp): веб должен вести себя одинаково с обоими
(ADR-0012). Списки ведутся в двух местах на двух языках, поэтому сверяются
здесь, по исходникам, без запуска моста:

  * server.py: COMMAND_MAP (имя → CMD_*), CONTROL_COMMANDS, ANYONE_COMMANDS;
  * ctl_arbiter.cpp: таблица RULES ({ CMD_*, CTL_* }).

Каждая команда моста должна стоять в таблице ESP32 с тем же классом, и
наоборот — кроме внутренних (LINK_STATUS шлёт только сама ESP32).

Коды возврата: 0 — совпадают, 1 — расхождение, 2 — разобрать не удалось.
"""

import os
import re
import sys

HERE = os.path.dirname(os.path.realpath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BRIDGE = os.path.join(ROOT, "tools", "gui", "server.py")
ARBITER = os.path.join(ROOT, "esp32", "core", "ctl_arbiter.cpp")


def fail(msg):
    print("ОТКАЗ СТОРОЖА: %s" % msg, file=sys.stderr)
    sys.exit(2)


def read(path):
    try:
        with open(path, encoding="utf-8") as fh:
            return fh.read()
    except OSError as err:
        fail("не удалось прочитать %s: %s" % (path, err))


def name_set(text, var):
    m = re.search(var + r"\s*=\s*\{(.*?)\}", text, re.S)
    if not m:
        fail("в server.py не найдено %s" % var)
    return set(re.findall(r"'(\w+)'", m.group(1)))


def main():
    bridge = read(BRIDGE)
    arbiter = read(ARBITER)

    m = re.search(r"COMMAND_MAP\s*=\s*\{(.*?)\n\}", bridge, re.S)
    if not m:
        fail("в server.py не найден COMMAND_MAP")
    command_map = dict(re.findall(r"'(\w+)'\s*:\s*(CMD_\w+)", m.group(1)))
    control = name_set(bridge, "CONTROL_COMMANDS")
    anyone = name_set(bridge, "ANYONE_COMMANDS")
    if len(command_map) < 10 or not control or not anyone:
        fail("списки моста распознаны не целиком (%d команд)" % len(command_map))

    rules = dict(re.findall(r"\{\s*(CMD_\w+)\s*,\s*(CTL_\w+)\s*\}", arbiter))
    if len(rules) < 10:
        fail("таблица RULES в ctl_arbiter.cpp распознана не целиком (%d строк)" % len(rules))

    problems = []
    for name, cmd in sorted(command_map.items()):
        want = "CTL_CONTROL" if name in control else "CTL_ANYONE" if name in anyone else None
        if want is None:
            problems.append("мост: команда %s не отнесена ни к управляющим, ни к доступным всем" % name)
            continue
        got = rules.get(cmd)
        if got is None:
            problems.append("ESP32: нет правила для %s (%s в мосте)" % (cmd, name))
        elif got != want:
            problems.append("%s (%s): у моста %s, у ESP32 %s" % (cmd, name, want, got))
    bridge_cmds = set(command_map.values())
    for cmd, cls in sorted(rules.items()):
        if cmd not in bridge_cmds and cls != "CTL_INTERNAL":
            problems.append("ESP32: правило %s есть, а в мосте такой команды нет" % cmd)

    for p in problems:
        print(p)
    if problems:
        return 1
    print("Сторож ADR-0041: правила ESP32 совпадают с мостом (%d команд)." % len(command_map))
    return 0


if __name__ == "__main__":
    sys.exit(main())
