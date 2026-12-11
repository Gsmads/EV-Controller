#!/usr/bin/env python3
"""Сторож: JSON веба у ESP32 и у моста совпадает (ADR-0012, ADR-0046).

Веб говорит с мостом (tools/gui/server.py) и с ESP32 (esp32/core/web_json)
одним и тем же JSON. Здесь оба разбирают одни и те же данные, и результаты
сравниваются:

  * телеметрия: случайные кадры v5 и кадры с метками «нет данных»,
    в том числе кадры прошивки 5.0–5.2 на 57 байт без полей руля
    (ADR-0053) — parse_telemetry моста против web_json_telemetry;
  * параметры: случайные ответы RSP_PARAM — parse_param против
    web_json_param;
  * команды: сообщения веба, включая значения по умолчанию, обрезку,
    дроби, строки с числами и негодные данные, — build_payload моста
    против web_json_parse;
  * имена команд: COMMAND_MAP моста против таблицы ESP32.

Мост не импортируется: ему нужны pyserial и websockets. Функции берутся из
его исходника разбором синтаксиса и выполняются отдельно — это ровно тот
код, который работает в мосте.

Нужен собранный ./test_web_json (make run собирает его раньше).
Коды возврата: 0 — совпадает, 1 — расхождение, 2 — проверить не удалось.
"""

import ast
import json
import os
import random
import struct
import subprocess
import sys
import typing

HERE = os.path.dirname(os.path.realpath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BRIDGE = os.path.join(ROOT, "tools", "gui", "server.py")
DUMP = os.path.join(HERE, "test_web_json")


def broken(msg):
    print("ОТКАЗ СТОРОЖА: %s" % msg, file=sys.stderr)
    sys.exit(2)


def bridge_namespace():
    """Константы, parse_telemetry, parse_param и build_payload из исходника моста."""
    try:
        with open(BRIDGE, encoding="utf-8") as fh:
            tree = ast.parse(fh.read(), BRIDGE)
    except (OSError, SyntaxError) as err:
        broken("не удалось разобрать %s: %s" % (BRIDGE, err))
    wanted_funcs = {"parse_telemetry", "parse_param"}
    body = []
    for node in tree.body:
        if isinstance(node, ast.Assign) and all(isinstance(t, ast.Name) for t in node.targets):
            body.append(node)
        elif isinstance(node, ast.FunctionDef) and node.name in wanted_funcs:
            body.append(node)
        elif isinstance(node, ast.ClassDef) and node.name == "TelemetryVersionError":
            body.append(node)
        elif isinstance(node, ast.ClassDef) and node.name == "EVServer":
            for item in node.body:
                if isinstance(item, ast.FunctionDef) and item.name == "build_payload":
                    body.append(item)
        elif isinstance(node, ast.Assert):
            body.append(node)
    module = ast.Module(body=body, type_ignores=[])
    ns = {"struct": struct, "Optional": typing.Optional, "__name__": "bridge_extract"}
    try:
        exec(compile(module, BRIDGE, "exec"), ns)
    except Exception as err:   # noqa: BLE001 — любой отказ здесь значит «проверить не удалось»
        broken("код моста не выполнился отдельно: %s" % err)
    for name in ("parse_telemetry", "parse_param", "build_payload", "COMMAND_MAP",
                 "TELEMETRY_SIZE", "TELEMETRY_MIN_SIZE", "PROTO_VERSION_MAJOR", "PARAM_HEAD"):
        if name not in ns:
            broken("в мосте не найдено %s" % name)
    return ns


class Dump:
    def __init__(self):
        if not os.path.exists(DUMP):
            broken("нет %s — соберите тест (make run)" % DUMP)
        self.p = subprocess.Popen([DUMP, "--dump"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, text=True)

    def ask(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().rstrip("\n")

    def names(self):
        self.p.stdin.write("N\n")
        self.p.stdin.flush()
        out = {}
        while True:
            row = self.p.stdout.readline().rstrip("\n")
            if row == "END" or row == "":
                return out
            name, cmd = row.split()
            out[name] = int(cmd)


def telemetry_frames(ns, rnd):
    size = ns["TELEMETRY_SIZE"]
    base = ns["TELEMETRY_MIN_SIZE"]
    major = ns["PROTO_VERSION_MAJOR"]
    frames = []
    for i in range(300):
        b = bytearray(rnd.getrandbits(8) for _ in range(size))
        b[0] = major
        if i % 5 == 0:
            b[26:28] = struct.pack("<h", -32768)        # ток слева — «нет данных»
        if i % 7 == 0:
            b[28:30] = struct.pack("<h", -32768)        # и справа
        if i % 3 == 0:
            b[42:44] = b"\xff\xff"                       # замен настроек не было
        if i % 4 == 0:
            b[base:base + 2] = struct.pack("<h", -32768)  # усилие на руле — «нет данных»
        if i % 6 == 0:
            b = b[:base]                                 # прошивка 5.0–5.2: полей руля нет
        frames.append(bytes(b))
    return frames


def param_payloads(ns, rnd):
    head = ns["PARAM_HEAD"]
    out = []
    for i in range(100):
        name = "".join(rnd.choice("abcdefghijklmnopqrstuvwxyz_.0123") for _ in range(rnd.randint(0, 31)))
        b = bytearray(rnd.getrandbits(8) for _ in range(head))
        b[22] = len(name)
        out.append(bytes(b) + name.encode("ascii"))
    return out


COMMANDS = [
    {"cmd": "setGasVirtual", "value": 512}, {"cmd": "setGasVirtual", "value": 5000},
    {"cmd": "setGasVirtual", "value": -3}, {"cmd": "setGasVirtual"},
    {"cmd": "setGasVirtual", "value": 300.9}, {"cmd": "setGasVirtual", "value": "77"},
    {"cmd": "setGasVirtual", "value": None}, {"cmd": "setGasVirtual", "value": True},
    {"cmd": "setBrakeVirtual", "value": 1023}, {"cmd": "setBrakeVirtual", "value": 0},
    {"cmd": "setMode", "mode": 3}, {"cmd": "setMode", "mode": -1}, {"cmd": "setMode"},
    {"cmd": "emergencyStop"}, {"cmd": "releaseControl"}, {"cmd": "releaseEstop"},
    {"cmd": "benchOutputs"}, {"cmd": "benchOutputs", "bits": None}, {"cmd": "benchOutputs", "bits": 0x24},
    {"cmd": "benchOutputs", "bits": 300},
    {"cmd": "setParam", "offset": 266, "size": 2, "value": -2},
    {"cmd": "setParam", "offset": 0, "size": 1, "value": 300},
    {"cmd": "setParam", "offset": 10, "size": 4, "value": 70000},
    {"cmd": "setParam", "offset": 10, "size": 3, "value": 0x123456},
    {"cmd": "setParam", "offset": 10, "size": 0, "value": 5},
    {"cmd": "setParam", "offset": 10, "size": 9, "value": 5},
    {"cmd": "setParam", "offset": 70000, "size": 2, "value": 1},
    {"cmd": "setParam", "offset": 10, "size": -1, "value": 1},
    {"cmd": "setParam", "offset": 10, "value": 1}, {"cmd": "setParam", "size": 2, "value": 1},
    {"cmd": "setParam", "offset": "12", "size": "2", "value": "-5"},
    {"cmd": "saveSettings"}, {"cmd": "resetDefaults"}, {"cmd": "resetOdometer"},
    {"cmd": "getParam", "index": 7}, {"cmd": "getParam"}, {"cmd": "getParam", "index": 70000},
    {"cmd": "getTelemetry"}, {"cmd": "setTelemRate"}, {"cmd": "setTelemRate", "hz": 20},
    {"cmd": "ping"}, {"cmd": "takeControl"}, {"cmd": "fly"}, {"value": 3}, {"cmd": 5},
]


def bridge_command(ns, msg):
    name = msg.get("cmd")
    if name == "takeControl":
        return "TAKE"
    if not name or not isinstance(name, str) or name not in ns["COMMAND_MAP"]:
        return "UNKNOWN"
    try:
        payload = ns["build_payload"](None, name, msg)
    except Exception:          # noqa: BLE001 — мост в этом случае команду не шлёт
        return "BAD"
    return "COMMAND %d %s" % (ns["COMMAND_MAP"][name], payload.hex())


def main():
    ns = bridge_namespace()
    rnd = random.Random(20261209)
    dump = Dump()
    problems = []

    frames = telemetry_frames(ns, rnd)
    short = sum(1 for f in frames if len(f) < ns["TELEMETRY_SIZE"])
    for frame in frames:
        want = ns["parse_telemetry"](frame)
        got = json.loads(dump.ask("T " + frame.hex()))
        if want != got:
            diff = sorted(k for k in set(want) | set(got) if want.get(k) != got.get(k))
            problems.append("телеметрия %s…: расходятся %s" % (frame[:8].hex(), ", ".join(diff[:6])))
            break

    for payload in param_payloads(ns, rnd):
        want = ns["parse_param"](payload)
        got = json.loads(dump.ask("P " + payload.hex()))
        if want != got:
            problems.append("параметр %s…: мост %s, ESP32 %s" % (payload[:6].hex(), want, got))
            break

    for msg in COMMANDS:
        want = bridge_command(ns, msg)
        got = dump.ask("C " + json.dumps(msg))
        if want != got:
            problems.append("команда %s: мост «%s», ESP32 «%s»" % (json.dumps(msg), want, got))

    names = dump.names()
    if names != dict(ns["COMMAND_MAP"]):
        problems.append("имена команд: мост %s, ESP32 %s" % (sorted(ns["COMMAND_MAP"].items()), sorted(names.items())))

    for p in problems:
        print(p)
    if problems:
        return 1
    print("Сторож ADR-0012: JSON ESP32 совпадает с мостом "
          "(%d кадров телеметрии, из них %d на %d байт, 100 параметров, %d команд, %d имён)."
          % (len(frames), short, ns["TELEMETRY_MIN_SIZE"], len(COMMANDS), len(names)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
