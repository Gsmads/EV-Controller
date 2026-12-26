#!/usr/bin/env python3
"""
EV Controller — WebSocket Server

Мост между Serial-портом контроллера (Arduino Nano через USB-UART)
и веб-интерфейсом в браузере.

Архитектура:

    ┌──────────────┐   USB-UART    ┌──────────┐   WebSocket   ┌─────────┐
    │  Arduino     │ ◀══════════▶  │  server  │ ◀══════════▶  │ browser │
    │  Nano        │ 100000 baud   │  (this)  │  port 8765    │  (JS)   │
    │  binary proto│               │          │  JSON proto   │         │
    └──────────────┘               └──────────┘               └─────────┘

Сервер:
- Открывает Serial-порт и WebSocket (порт 8765)
- Парсит бинарные пакеты от Arduino (CRC16-CCITT)
- Конвертирует телеметрию в JSON, отправляет всем подключённым клиентам
- Принимает JSON-команды от клиентов, конвертирует в бинарные пакеты,
  отправляет Arduino
- Отслеживает соединение, переподключается при потере

Зависимости:  pip install pyserial websockets

Запуск:
    python server.py                          # автопоиск порта
    python server.py --port /dev/ttyUSB0      # явный порт
    python server.py --port COM3              # Windows; скорость 100000 (ADR-0056)
    python server.py --baud 250000            # плата со старой прошивкой (до ADR-0056)
    python server.py --ws-port 8765           # другой порт WebSocket
    python server.py --log-dir logs           # телеметрия в CSV, файл на запуск
"""

import argparse
import asyncio
import csv
import json
import logging
import socket
from urllib.parse import urlsplit
import struct
import sys
import time
from pathlib import Path
from typing import Optional, Set

try:
    import serial
    import serial.tools.list_ports
    import websockets
    from websockets.server import WebSocketServerProtocol
except ImportError:
    print("ERROR: установите зависимости: pip install pyserial websockets")
    sys.exit(1)

# ============================================================================
#  Константы протокола (должны совпадать с app_protocol.h)
# ============================================================================

PROTO_DELIMITER = 0x00
UART_BAUD_DEFAULT = 100000        # cfg_board.h, ADR-0056 (было 250000, ADR-0015)

# Пауза перед повторным открытием порта после ошибки. Каждое открытие
# сбрасывает Nano через DTR (автосброс платы), а 595 держит выходы через
# сброс. Пауза обязана быть заметно больше срока жизни режима стенда
# (SVC_MOTOR_BENCH_TIMEOUT_MS = 0,3 с): к сбросу снятый на стенде ~STOP
# должен уже погаснуть, иначе загрузчик — это полный газ на вывешенном
# колесе (AUDIT H-1, ADR-0028 §7).
SERIAL_REOPEN_DELAY_S = 2.0

# Сколько байтов вкладка может не забрать, прежде чем мост её отключит:
# около 7 с телеметрии. Здоровая вкладка забирает всё сразу, а отключённая
# подключается заново сама.
TAB_BUFFER_MAX = 64 * 1024
FAULT_BENCH = 0x0004              # app_control.h: выходы 595 в режиме стенда
PROTO_MAX_PAYLOAD = 60
PROTO_MAX_PACKET = 1 + PROTO_MAX_PAYLOAD + 2      # cmd + payload + CRC = 63
PROTO_MAX_ENCODED = PROTO_MAX_PACKET + 1          # COBS: +1 байт = 64

# Команды Host → Controller
CMD_SET_GAS_VIRTUAL    = 0x01
CMD_SET_BRAKE_VIRTUAL  = 0x02
CMD_SET_MODE           = 0x03
CMD_EMERGENCY_STOP     = 0x04
CMD_RELEASE_CTRL       = 0x05
CMD_ESTOP_RELEASE      = 0x06
CMD_UNLOCK             = 0x08
CMD_LOCK               = 0x09
CMD_BENCH_OUTPUTS      = 0x30
CMD_SET_PARAM          = 0x10
CMD_SAVE_SETTINGS      = 0x11
CMD_RESET_DEFAULTS     = 0x12
CMD_RESET_ODOMETER     = 0x13
CMD_GET_PARAM          = 0x14
CMD_GET_TELEMETRY      = 0x20
CMD_SET_TELEM_RATE     = 0x21
CMD_PING               = 0xFE

# Ответы Controller → Host
RSP_ACK       = 0x80
RSP_NACK      = 0x81
RSP_TELEMETRY = 0x82
RSP_PONG      = 0x83
RSP_PARAM     = 0x84

# Ответ RSP_PARAM (протокол 4.1.0, ADR-0042): номер, всего полей, id,
# смещение, тип, флаги, min, max, значение, длина имени — 23 байта, затем имя
PARAM_FMT = "<HHHHBBiiiB"
PARAM_HEAD = struct.calcsize(PARAM_FMT)
assert PARAM_HEAD == 23

# Телеметрия v5 (протокол 5.3.0). Раскладка — telemetry_packet_t
# в app_protocol.h и таблица docs/PROTOCOL.md; little-endian, без выравнивания:
#   proto_major, drive_mode                       — 2 × uint8
#   gas_phys, gas_uart, gas_eff,
#   brake_phys, brake_uart, brake_eff,
#   target_pwm, current_pwm, pwm_freq,
#   rpm_l, rpm_r, kmh_x10                         — 12 × uint16
#   current_ma_l, current_ma_r                    — 2 × int16 (ADR-0043)
#   faults (uint16), uptime_ms (uint32)
#   state, lever_link, sensors, panel_inputs,
#   reset_cause, settings_source                  — 6 × uint8
#   settings_repaired, rx_bad_frames, tx_dropped,
#   late_steps, pca9535_faults, pulses_l, pulses_r — 7 × uint16
#   longest_step_ms                               — uint8
#   steer_force (int16), steer_pos (uint8)        — с 5.3.0 (ADR-0053)
PROTO_VERSION_MAJOR = 5
# Кадр прошивки 5.0–5.2 — 57 байт, без полей руля. Принимается: поля руля
# дописаны в конец, остальные на прежних местах (TLM_V5_MIN_SIZE).
TELEMETRY_BASE_FMT = "<BB12H2hHI6B7HB"
TELEMETRY_STEER_FMT = "<hB"
TELEMETRY_MIN_SIZE = struct.calcsize(TELEMETRY_BASE_FMT)
TELEMETRY_SIZE = TELEMETRY_MIN_SIZE + struct.calcsize(TELEMETRY_STEER_FMT)
assert TELEMETRY_MIN_SIZE == 57, "кадр 5.0–5.2 — 57 байт"
assert TELEMETRY_SIZE == 60, "telemetry_packet_t 5.3 — 60 байт"
# Ток неизвестен (TLM_CURRENT_NO_DATA): ноль датчика не замерен или вне окна
CURRENT_NO_DATA = -32768
# Усилие на руле неизвестно (TLM_STEER_NO_DATA): HX711 молчит или DOUT залип
STEER_NO_DATA = -32768

# Команды, которые мост не пересылает, пока не может прочитать телеметрию
# (прошивка другой версии протокола): вслепую нельзя ни ехать, ни снимать
# E-STOP, ни писать настройки по смещениям, которые могли поменяться.
BLIND_REFUSED_COMMANDS = {'setGasVirtual', 'benchOutputs', 'releaseEstop', 'setParam', 'unlock'}

# Один управляющий клиент (ADR-0041, ESP32_CONTRACT п. 4). Педали, стенд,
# снятие E-STOP и запись настроек принимаются только от вкладки, которая
# держит управление. E-STOP, ping и запрос телеметрии — от любой: остановить
# машину может каждый, кто её видит. Тормоз — тоже только от управляющей:
# чужая вкладка, отпуская свой тормоз, слала бы ноль и снимала бы тормоз
# управляющей до её следующего повтора, а снятие тормоза — отказ в опасную
# сторону (ADR-0006).
# Разрешение и запрет запуска (ADR-0048) — тоже только от управляющей:
# это решение о том, поедет ли машина.
CONTROL_COMMANDS = {'setGasVirtual', 'setBrakeVirtual', 'benchOutputs', 'releaseEstop',
                    'releaseControl', 'setParam', 'saveSettings', 'resetDefaults',
                    'resetOdometer', 'setMode', 'setTelemRate', 'unlock', 'lock'}
ANYONE_COMMANDS = {'emergencyStop', 'ping', 'getTelemetry', 'getParam'}
# Отказ моста, а не прошивки: коды 0xF0 и выше прошивка не выдаёт
BRIDGE_ERR_NOT_CONTROLLER = 0xF1
# Удерживаемые команды повторяются 10 раз в секунду; отказ на каждую
# засыпал бы журнал вкладки — не чаще раза в секунду на команду
REFUSAL_REPEAT_S = 1.0

# Маппинг JSON-команд (от веба) в CMD-байты
COMMAND_MAP = {
    'setGasVirtual':   CMD_SET_GAS_VIRTUAL,
    'setBrakeVirtual': CMD_SET_BRAKE_VIRTUAL,
    'setMode':         CMD_SET_MODE,
    'emergencyStop':   CMD_EMERGENCY_STOP,
    'releaseControl':  CMD_RELEASE_CTRL,
    'releaseEstop':    CMD_ESTOP_RELEASE,
    # Разрешение запуска (ADR-0048). Мост пароль не спрашивает: доступ
    # к USB — уже доступ к машине. Пароль проверяет ESP32.
    'unlock':          CMD_UNLOCK,
    'lock':            CMD_LOCK,
    'benchOutputs':    CMD_BENCH_OUTPUTS,
    'setParam':        CMD_SET_PARAM,
    'saveSettings':    CMD_SAVE_SETTINGS,
    'resetDefaults':   CMD_RESET_DEFAULTS,
    'resetOdometer':   CMD_RESET_ODOMETER,
    'getParam':        CMD_GET_PARAM,
    'getTelemetry':    CMD_GET_TELEMETRY,
    # Прошивка пока отвечает NACK 0x05 «не реализовано»; без строки здесь
    # мост молча выбрасывал команду, и веб не получал вообще ничего
    'setTelemRate':    CMD_SET_TELEM_RATE,
    'ping':            CMD_PING,
}
# Каждая команда отнесена к одной из двух групп (ADR-0041): новая команда
# без решения «кто её может слать» не должна молча стать доступной всем
assert set(COMMAND_MAP) == CONTROL_COMMANDS | ANYONE_COMMANDS, \
    "команда моста не отнесена ни к управляющим, ни к доступным всем"
assert not (CONTROL_COMMANDS & ANYONE_COMMANDS)


# ============================================================================
#  CRC16-CCITT (должна совпадать с util_crc.cpp)
# ============================================================================

def crc16_ccitt(data: bytes, init: int = 0xFFFF) -> int:
    crc = init
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if (crc & 0x8000) else (crc << 1)
            crc &= 0xFFFF
    return crc

# ============================================================================
#  Сборка и разбор пакетов
# ============================================================================

# ============================================================================
#  COBS (должен совпадать с firmware/util_cobs.cpp)
#
#  Кодирование убирает байт 0x00 из данных, поэтому 0x00 можно
#  использовать как разделитель кадров: внутри кадра он невозможен
#  при любых данных. Подробности и отклонённые варианты — ADR-0024.
# ============================================================================

def cobs_encode(data: bytes) -> bytes:
    out = bytearray()
    code_pos = 0
    out.append(0)          # место под первый байт-код
    code = 1
    n = len(data)

    for i, b in enumerate(data):
        if b != 0:
            out.append(b)
            code += 1
            if code != 0xFF:
                continue
        out[code_pos] = code
        code = 1
        if b == 0 or i + 1 < n:
            code_pos = len(out)
            out.append(0)
        else:
            code_pos = -1   # хвостовой код не нужен
    if code_pos >= 0:
        out[code_pos] = code
    return bytes(out)


def cobs_decode(data: bytes) -> Optional[bytes]:
    """Раскодировать. None означает «это не кадр»."""
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        code = data[i]
        i += 1
        if code == 0:
            return None                 # нуля внутри кадра не бывает
        for _ in range(code - 1):
            if i >= n:
                return None             # группа обещала больше, чем пришло
            if data[i] == 0:
                return None
            out.append(data[i])
            i += 1
        if code != 0xFF and i < n:
            out.append(0)
    return bytes(out)


# ============================================================================
#  Сборка и разбор кадров
# ============================================================================

def build_packet(cmd: int, payload: bytes = b"") -> bytes:
    """Собрать кадр: 0x00 + COBS(CMD | PAYLOAD | CRC16) + 0x00.

    Ведущий разделитель закрывает обрывок, оставшийся в разборщике
    контроллера от потерянных байт. Без него обрывок склеился бы
    со следующим кадром и тот пропал бы, когда бы ни пришёл, даже
    E-STOP через минуту (AUDIT S-14, ADR-0032).
    """
    packet = bytes([cmd]) + payload
    crc = crc16_ccitt(packet)
    packet += struct.pack("<H", crc)
    return bytes([PROTO_DELIMITER]) + cobs_encode(packet) + bytes([PROTO_DELIMITER])


def parse_param(payload: bytes) -> Optional[dict]:
    """Поле реестра настроек из RSP_PARAM (ADR-0042).

    Веб строит вкладку настроек из этих ответов: имя, тип, флаги и границы
    отдаёт прошивка, поэтому новая настройка не требует правки веба.
    """
    if len(payload) < PARAM_HEAD:
        return None
    (index, count, pid, offset, ptype, flags,
     vmin, vmax, value, name_len) = struct.unpack(PARAM_FMT, payload[:PARAM_HEAD])
    name = payload[PARAM_HEAD:PARAM_HEAD + name_len].decode('ascii', errors='replace')
    return {'type': 'param', 'index': index, 'count': count, 'id': pid,
            'offset': offset, 'ptype': ptype, 'flags': flags,
            'min': vmin, 'max': vmax, 'value': value, 'name': name}


class TelemetryVersionError(ValueError):
    """Кадр телеметрии другой версии протокола: разбирать его нельзя."""


def parse_telemetry(payload: bytes) -> dict:
    """Распарсить telemetry_packet_t v5 (57 или 60 байт) в JSON-словарь.

    Битовые поля раскладываются здесь: браузер о двоичном формате не знает.
    Перечисления (состояние супервизора, рычаг, колёса) остаются числами —
    подписи к ним в static/js/protocol.js, как у driveMode и faults.

    Кадр другой версии не разбирается: поля стоят на других местах, и
    веб показал бы чужие числа как правду. Вместо этого — исключение
    с объяснением для человека.
    """
    if len(payload) < TELEMETRY_MIN_SIZE or payload[0] != PROTO_VERSION_MAJOR:
        if len(payload) == 36:
            hint = "похоже на протокол 3.x: обновите прошивку"
        elif payload and payload[0] > PROTO_VERSION_MAJOR:
            hint = f"прошивка говорит протоколом {payload[0]}.x: обновите мост"
        elif payload and payload[0] < PROTO_VERSION_MAJOR:
            hint = f"прошивка говорит протоколом {payload[0]}.x: обновите прошивку"
        else:
            hint = "кадр не той длины или версии"
        raise TelemetryVersionError(
            f"телеметрия {len(payload)} байт, мост ждёт протокол "
            f"{PROTO_VERSION_MAJOR}.x (от {TELEMETRY_MIN_SIZE} байт): {hint}")

    (proto_major, drive_mode,
     gas_phys, gas_uart, gas_eff, brake_phys, brake_uart, brake_eff,
     target_pwm, current_pwm, pwm_freq,
     rpm_l, rpm_r, kmh_x10, cur_l, cur_r,
     faults, uptime_ms,
     state, lever_link, sensors, panel_inputs, reset_cause, settings_source,
     settings_repaired, rx_bad, tx_dropped, late_steps, pca_faults,
     pulses_l, pulses_r, longest_step) = struct.unpack(TELEMETRY_BASE_FMT, payload[:TELEMETRY_MIN_SIZE])
    # Поля руля (5.3.0): в кадре прошивки 5.0–5.2 их нет — None
    steer_force = steer_pos = None
    if len(payload) >= TELEMETRY_SIZE:
        steer_force, steer_pos = struct.unpack(TELEMETRY_STEER_FMT,
                                               payload[TELEMETRY_MIN_SIZE:TELEMETRY_SIZE])

    return {
        "type":            "telemetry",
        "protoMajor":      proto_major,
        "driveMode":       drive_mode,
        "gasPhysical":     gas_phys,
        "gasUart":         gas_uart,
        "gasEffective":    gas_eff,
        "brakePhysical":   brake_phys,
        "brakeUart":       brake_uart,
        "brakeEffective":  brake_eff,
        "targetPwm":       target_pwm,
        "currentPwm":      current_pwm,
        "pwmFreqHz":       pwm_freq,
        "speedRpmL":       rpm_l,
        "speedRpmR":       rpm_r,
        "speedKmhX10":     kmh_x10,
        # Ток, мА со знаком, среднее за период кадра (ADR-0043). None — нет
        # данных: ноль датчика не замерен или вне окна. AtLeast — был замер
        # за краем канала, настоящий ток по модулю не меньше показанного.
        "currentMaL":      None if cur_l == CURRENT_NO_DATA else cur_l,
        "currentMaR":      None if cur_r == CURRENT_NO_DATA else cur_r,
        "currentAtLeastL": cur_l != CURRENT_NO_DATA and bool(sensors & 0x40),
        "currentAtLeastR": cur_r != CURRENT_NO_DATA and bool(sensors & 0x80),
        "faults":          faults,
        "uptimeMs":        uptime_ms,
        # state (TLM_STATE_*)
        "safetyState":     state & 0x03,          # 0 LOCKED, 1 DRIVE, 2 ESTOP, 3 START_LOCK
        "standstill":      bool(state & 0x04),
        "outputsOn":       bool(state & 0x08),
        "motorPower":      bool(state & 0x10),
        "reverse":         bool(state & 0x20),
        "dirHold":         bool(state & 0x40),
        "saving":          bool(state & 0x80),
        # lever_link (TLM_LEVER_*, TLM_LINK_*)
        "lever":           lever_link & 0x07,     # lever_pos_t
        "peer":            (lever_link >> 3) & 0x03,   # 0 не было, 1 на связи, 2 замолчал
        "remote":          bool(lever_link & 0x20),
        # sensors (TLM_SENSORS_*)
        "wheelStateL":     sensors & 0x03,        # 0 нет данных, 1 стоит, 2 едет
        "wheelStateR":     (sensors >> 2) & 0x03,
        "pcaLink":         (sensors >> 4) & 0x03,      # 0 неизвестно, 1 ок, 2 отказ
        "panelInputs":     panel_inputs,
        "resetCause":      reset_cause,           # биты HAL_RESET_*
        "settingsSource":  settings_source & 0x0F,     # settings_source_t
        "settingsRepairedCount": settings_source >> 4, # 15 — и больше
        "settingsRepairedOffset": None if settings_repaired == 0xFFFF else settings_repaired,
        "rxBadFrames":     rx_bad,
        "txDropped":       tx_dropped,
        "lateSteps":       late_steps,
        "pcaFaults":       pca_faults,
        "pulsesL":         pulses_l,
        "pulsesR":         pulses_r,
        "longestStepMs":   longest_step,
        # Датчики руля (ADR-0053), в единицах датчиков: отсчёты HX711 (в кадре
        # — шагом 256) и АЦП 0–1023 (шагом 4). None у усилия — нет данных
        # (HX711 молчит, DOUT залип) или поля нет в кадре; у положения —
        # только второе: прошивка Nano старше 5.3.0.
        "steerForceRaw":   None if steer_force in (None, STEER_NO_DATA) else steer_force * 256,
        "steerPosAdc":     None if steer_pos is None else steer_pos * 4,
    }

# ============================================================================
#  Парсер входящего потока от Arduino
# ============================================================================

class PacketParser:
    """Разбор входящего потока от контроллера.

    Конечного автомата больше нет. Поток режется по разделителю 0x00,
    которого внутри кадра не бывает по построению (COBS, ADR-0024).
    Каждая единица между разделителями либо раскодируется в кадр, либо
    показывается как отладочный текст.

    Отладочный текст и двоичные кадры идут в одном порту. Прошивка
    завершает каждую строку отладки тем же байтом 0x00 (app_debug.cpp),
    поэтому текст — такая же единица обмена, просто не проходящая
    проверку CRC. Без этого строка склеилась бы со следующим кадром и
    потерялись бы обе.
    """

    def __init__(self):
        self.unit = bytearray()
        self.too_long = False
        self.stats = {'tx': 0, 'rx': 0, 'crc_err': 0}

    def feed(self, byte: int):
        """Скормить парсеру один байт. Возвращает (kind, payload) либо None."""
        if byte != PROTO_DELIMITER:
            if self.too_long:
                return None                       # ждём разделителя
            if len(self.unit) >= PROTO_MAX_ENCODED:
                # Единица длиннее любого возможного кадра. Это может быть
                # длинная строка отладки, поэтому не выбрасываем её молча:
                # копим до разделителя и показываем как текст, если она
                # окажется печатной.
                self.too_long = True
            self.unit.append(byte)
            return None

        unit = bytes(self.unit)
        self.unit.clear()
        was_too_long = self.too_long
        self.too_long = False

        if not unit:
            return None                           # два разделителя подряд

        if not was_too_long:
            decoded = cobs_decode(unit)
            if decoded is not None and len(decoded) >= 3:
                body, crc_recv = decoded[:-2], struct.unpack("<H", decoded[-2:])[0]
                self.stats['rx'] += 1
                if crc16_ccitt(body) == crc_recv:
                    return ('packet', body)
                self.stats['crc_err'] += 1
                return None

        # Кадром не оказалось. Если это печатный текст — это отладочный
        # вывод прошивки, и его надо показать, а не проглотить.
        text = unit.decode("ascii", errors="replace").strip("\r\n\x00 \t")
        if text and all(32 <= c < 127 or c in (9, 10, 13) for c in unit):
            return ('text', text)
        return None


# ============================================================================
#  Запись телеметрии в CSV
# ============================================================================

class TelemetryLog:
    """Строка CSV на каждый кадр телеметрии — для статистики обкатки.

    Владелец собирается обкатать машину и собрать статистику токов на
    разных дорогах и в разных режимах, а уже по ней решать про защиту и
    характер движения (ADR-0043). Файл — на каждый запуск моста, имя по
    времени: прежняя запись не затирается, а столбцы одного файла не
    меняются посреди записи.

    Столбцы — поля разобранного кадра в порядке parse_telemetry() и
    время компьютера первым. «Нет данных» (None) — пустая ячейка, а не
    ноль; признаки — 0 и 1. Строка уходит на диск сразу: выдернутый USB
    или упавший мост теряет не больше одного кадра.
    """

    def __init__(self, directory: Path):
        directory.mkdir(parents=True, exist_ok=True)
        name = time.strftime("telemetry-%Y%m%d-%H%M%S.csv")
        self.path = directory / name
        self.file = open(self.path, "x", newline="", encoding="utf-8", buffering=1)
        self.writer = csv.writer(self.file)
        self.columns = None
        self.rows = 0

    def write(self, telem: dict):
        if self.columns is None:
            self.columns = [k for k in telem if k != "type"]
            self.writer.writerow(["hostTime"] + self.columns)
        now = time.time()
        stamp = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now))
        row = [f"{stamp}.{int(now * 1000) % 1000:03d}"]
        for k in self.columns:
            v = telem.get(k)
            row.append("" if v is None else int(v) if isinstance(v, bool) else v)
        self.writer.writerow(row)
        self.rows += 1

    def close(self):
        self.file.close()


# ============================================================================
#  Главный сервер
# ============================================================================

class EVServer:
    def __init__(self, port: str, baud: int, telemetry_log: Optional[TelemetryLog] = None):
        self.port_name = port
        self.baud = baud
        self.telemetry_log = telemetry_log            # CSV для статистики, если задан
        self.ser: Optional[serial.Serial] = None
        self.parser = PacketParser()
        self.clients: Set[WebSocketServerProtocol] = set()
        self.last_telemetry: Optional[dict] = None
        self.telemetry_error: Optional[str] = None   # последний отказ разбора
        self.refusal_logged = False                   # об отказе пересылки уже сказали
        self.controller = None                        # вкладка, держащая управление (ADR-0041)
        self.refused_at = {}                          # (вкладка, команда) -> время отказа
        self.log = logging.getLogger("ev")

    # ---- Serial ----

    async def open_serial(self):
        """Открыть Serial-порт с переподключением."""
        while True:
            try:
                self.ser = serial.Serial(
                    self.port_name, self.baud, timeout=0.05, write_timeout=0.1)
                self.log.info(f"Serial opened: {self.port_name} @ {self.baud}")
                # Порт открыт заново — Nano сброшен по DTR, и что он скажет,
                # неизвестно. Прежний отказ разбора забывается: если версия
                # всё ещё не та, первый же кадр сообщит об этом снова. Иначе
                # дедупликация молчала бы, а вкладка получила бы error=None.
                self.telemetry_error = None
                self.refusal_logged = False
                await self.broadcast_status('connected')
                return
            except Exception as e:
                self.log.warning(f"Serial open failed: {e}, retrying in 2s...")
                await self.broadcast_status('disconnected', str(e))
                await asyncio.sleep(2)

    def read_available(self) -> bytes:
        """Первый байт — с ожиданием до таймаута порта, остальное — сколько есть."""
        ser = self.ser
        if not ser:
            return b""
        first = ser.read(1)
        if not first:
            return b""
        waiting = ser.in_waiting
        return first + (ser.read(waiting) if waiting else b"")

    async def serial_read_loop(self):
        """Фоновая задача: читает Serial, парсит пакеты, рассылает клиентам."""
        await self.open_serial()
        while True:
            try:
                # Чтение в отдельном потоке: сколько пришло, не дожидаясь
                # полных 64 байт. Прежнее read(64) ждало таймаут порта
                # (50 мс), если кадр был короче, — каждый ответ Nano,
                # включая ACK на E-STOP, приходил на 50 мс позже.
                raw = await asyncio.get_event_loop().run_in_executor(
                    None, self.read_available)
                if not raw:
                    await asyncio.sleep(0.01)
                    continue

                for byte in raw:
                    result = self.parser.feed(byte)
                    if result is None:
                        continue
                    kind, data = result
                    if kind == 'text':
                        await self.broadcast({'type': 'log', 'message': data})
                    elif kind == 'packet':
                        await self.handle_packet(data)

            except (serial.SerialException, OSError) as e:
                self.log.error(f"Serial error: {e}, reconnecting in "
                               f"{SERIAL_REOPEN_DELAY_S:.0f} s (DTR will reset the Nano)...")
                if self.last_telemetry and (self.last_telemetry.get('faults', 0) & FAULT_BENCH):
                    self.log.warning("Bench mode was active: the firmware drops it after "
                                     "0.3 s without repeats, before the port is reopened")
                if self.ser:
                    try: self.ser.close()
                    except Exception: pass
                self.ser = None
                # Последний пакет больше не описывает контроллер: после
                # переоткрытия порта Nano сбросится. Новому клиенту его не
                # повторяем, иначе веб покажет, например, защёлку E-STOP,
                # которой уже нет.
                self.last_telemetry = None
                await self.broadcast_status('disconnected', str(e))
                await asyncio.sleep(SERIAL_REOPEN_DELAY_S)
                await self.open_serial()

    async def handle_packet(self, data: bytes):
        """Разобрать пакет от контроллера и переправить веб-клиентам."""
        if len(data) < 1:
            return
        cmd = data[0]
        payload = data[1:]

        if cmd == RSP_TELEMETRY:
            try:
                telem = parse_telemetry(payload)
            except TelemetryVersionError as e:
                # Раз на каждое новое объяснение, а не 10 раз в секунду
                if str(e) != self.telemetry_error:
                    self.telemetry_error = str(e)
                    self.last_telemetry = None    # новой вкладке — не старый кадр
                    self.log.warning(str(e))
                    await self.broadcast({'type': 'log', 'message': f'[ТЕЛЕМЕТРИЯ] {e}'})
                    await self.broadcast_status('connected', error=str(e))
                return
            if self.telemetry_error:
                self.telemetry_error = None
                self.refusal_logged = False
                await self.broadcast_status('connected')
            self.last_telemetry = telem
            self.log_telemetry(telem)
            await self.broadcast(telem)
        elif cmd == RSP_ACK and len(payload) >= 1:
            await self.broadcast({'type': 'ack', 'cmd': payload[0]})
        elif cmd == RSP_NACK and len(payload) >= 2:
            await self.broadcast({'type': 'nack', 'cmd': payload[0], 'err': payload[1]})
        elif cmd == RSP_PARAM:
            param = parse_param(payload)
            if param:
                await self.broadcast(param)
        elif cmd == RSP_PONG:
            await self.broadcast({'type': 'pong'})

    # ---- WebSocket ----

    async def handle_client(self, ws: WebSocketServerProtocol):
        """Обработчик одного веб-клиента."""
        self.clients.add(ws)
        self.log.info(f"Client connected: {ws.remote_address}, total: {len(self.clients)}")

        # Отправить статус подключения сразу. Отказ разбора телеметрии
        # (прошивка другой версии) — тоже: вкладка, открытая после него,
        # иначе стояла бы без данных и без объяснения.
        await ws.send(json.dumps({
            'type': 'status',
            'state': 'connected' if self.ser else 'disconnected',
            'port': self.port_name,
            'baud': self.baud,
            'error': self.telemetry_error,
        }))
        # И последнюю телеметрию (если есть)
        if self.last_telemetry:
            await ws.send(json.dumps(self.last_telemetry))
        await ws.send(json.dumps(self.control_status(ws)))

        try:
            async for raw_msg in ws:
                try:
                    msg = json.loads(raw_msg)
                    await self.handle_client_message(ws, msg)
                except json.JSONDecodeError:
                    self.log.warning(f"Bad JSON from client: {raw_msg[:80]}")
                except Exception as e:
                    self.log.warning(f"Error handling client msg: {e}")
        except websockets.exceptions.ConnectionClosed:
            pass
        finally:
            self.clients.discard(ws)
            self.refused_at = {k: v for k, v in self.refused_at.items() if k[0] is not ws}
            self.log.info(f"Client disconnected, total: {len(self.clients)}")
            if ws is self.controller:
                # Управление освобождается; удерживаемый ею газ снимет
                # сторож виртуальной педали через 200 мс
                self.controller = None
                await self.broadcast_control()

    def control_status(self, ws) -> dict:
        """Кто держит управление — с точки зрения этой вкладки."""
        return {'type': 'control', 'you': ws is self.controller,
                'held': self.controller is not None}

    def log_telemetry(self, telem: dict):
        """Кадр в CSV. Отказ диска не роняет мост: запись выключается с сообщением."""
        if self.telemetry_log is None:
            return
        try:
            self.telemetry_log.write(telem)
        except OSError as e:
            self.log.error(f"Запись телеметрии в {self.telemetry_log.path} "
                           f"остановлена после {self.telemetry_log.rows} кадров: {e}")
            self.telemetry_log = None

    async def broadcast_control(self):
        """Разослать каждой вкладке её состояние управления, никого не дожидаясь."""
        for c in self.clients:
            websockets.broadcast([c], json.dumps(self.control_status(c)))

    async def refuse_not_controller(self, ws, cmd_name: str):
        """Отказ вкладке без управления — в виде NACK с кодом моста."""
        key = (ws, cmd_name)
        now = time.monotonic()
        if now - self.refused_at.get(key, -REFUSAL_REPEAT_S) < REFUSAL_REPEAT_S:
            return
        self.refused_at[key] = now
        try:
            await ws.send(json.dumps({'type': 'nack', 'cmd': COMMAND_MAP[cmd_name],
                                      'err': BRIDGE_ERR_NOT_CONTROLLER}))
        except Exception:
            pass

    async def handle_client_message(self, ws, msg: dict):
        """Команда от веб-клиента → бинарный пакет на Arduino."""
        cmd_name = msg.get('cmd')
        if cmd_name == 'takeControl':
            # Явная передача управления этой вкладке. Газ прежней вкладки
            # отсюда отвергается, и сторож снимет его через 200 мс.
            if self.controller is not ws:
                self.controller = ws
                await self.broadcast_control()
            return
        if cmd_name == 'hello':
            # Метку доверенного устройства читает только ESP32 (ADR-0048):
            # мосту по USB пароль не нужен, а журнал от этого не засоряется
            return
        if not cmd_name or cmd_name not in COMMAND_MAP:
            self.log.warning(f"Unknown command: {cmd_name}")
            return

        if cmd_name in CONTROL_COMMANDS:
            if self.controller is None:
                self.controller = ws              # свободно — первая команда берёт
                await self.broadcast_control()
            elif self.controller is not ws:
                await self.refuse_not_controller(ws, cmd_name)
                return

        # Телеметрия не читается (прошивка другой версии протокола):
        # состояние машины не видно, а смещения настроек могут быть
        # другими. Команды, которые двигают колёса, снимают E-STOP или
        # пишут настройки, не пересылаются. E-STOP, тормоз и остальное —
        # пересылаются.
        if self.telemetry_error and cmd_name in BLIND_REFUSED_COMMANDS:
            if not self.refusal_logged:
                self.refusal_logged = True
                await self.broadcast({'type': 'log', 'message':
                    f'[МОСТ] газ, стенд, снятие E-STOP и запись настроек не '
                    f'пересылаются, пока телеметрия не читается: {self.telemetry_error}'})
            return

        cmd = COMMAND_MAP[cmd_name]
        payload = self.build_payload(cmd_name, msg)
        packet = build_packet(cmd, payload)

        if self.ser:
            try:
                self.ser.write(packet)
                self.parser.stats['tx'] += 1
            except Exception as e:
                self.log.error(f"Serial write failed: {e}")

    def build_payload(self, cmd_name: str, msg: dict) -> bytes:
        """Сформировать payload для команды на основе JSON."""
        if cmd_name in ('setGasVirtual', 'setBrakeVirtual'):
            v = int(msg.get('value', 0))
            v = max(0, min(1023, v))
            return struct.pack("<H", v)

        if cmd_name == 'setMode':
            return bytes([int(msg.get('mode', 0)) & 0xFF])

        if cmd_name == 'setParam':
            offset = int(msg['offset'])
            size = int(msg['size'])
            value = int(msg['value'])
            if size == 1:
                data = struct.pack("<B", value & 0xFF)
            elif size == 2:
                data = struct.pack("<H", value & 0xFFFF)
            else:
                data = struct.pack("<I", value & 0xFFFFFFFF)[:size]
            return struct.pack("<HB", offset, size) + data

        if cmd_name == 'getParam':
            return struct.pack("<H", int(msg.get('index', 0)) & 0xFFFF)

        if cmd_name == 'setTelemRate':
            return bytes([int(msg.get('hz', 10)) & 0xFF])

        if cmd_name == 'benchOutputs':
            # Без битов — выключить режим стенда (ADR-0028)
            bits = msg.get('bits')
            return b"" if bits is None else bytes([int(bits) & 0xFF])

        # Все остальные команды без payload
        return b""

    # ---- Broadcast ----

    async def broadcast(self, msg: dict):
        """Отправить JSON-сообщение всем вкладкам, никого не дожидаясь (AUDIT W-24).

        ws.send() ждёт, пока вкладка примет данные, а зависшая вкладка или
        телефон, вышедший из зоны WiFi, не примут их никогда. Поэтому данные
        ложатся в буфер каждой вкладки, а отставшую мост отключает сам:
        библиотека этого не сделает — её ping ждёт места в том же буфере.
        """
        if not self.clients:
            return
        websockets.broadcast(self.clients, json.dumps(msg))
        for ws in self.clients:
            if ws.transport.get_write_buffer_size() > TAB_BUFFER_MAX:
                self.log.warning(f"Client {ws.remote_address} does not read, disconnected")
                ws.transport.abort()

    async def broadcast_status(self, state: str, error: str = None):
        await self.broadcast({
            'type': 'status',
            'state': state,
            'port': self.port_name,
            'baud': self.baud,
            'error': error,
        })

    # ---- Main ----

    async def run(self, ws_host: str, ws_port: int, http_port: int,
                  extra_origins: list = ()):
        # Запускаем Serial-цикл в фоне
        serial_task = asyncio.create_task(self.serial_read_loop())

        # Запускаем простой HTTP-сервер для статических файлов
        http_task = asyncio.create_task(self.run_http_server(ws_host, http_port))

        # Запускаем WebSocket-сервер. Браузер пускает к ws://localhost любую
        # открытую в нём страницу: политика одного источника на WebSocket
        # не действует. Поэтому сервер сам сверяет заголовок Origin и
        # принимает только страницы своего же HTTP-сервера (AUDIT S-15, W-3).
        origins = allowed_origins(ws_host, http_port, extra_origins)
        self.log.info("Allowed origins: " + ", ".join(o or "<без Origin>" for o in origins))
        async with websockets.serve(self.handle_client, ws_host, ws_port,
                                    origins=origins):
            self.log.info(f"WebSocket listening on ws://{ws_host}:{ws_port}")
            self.log.info(f"GUI:    http://{ws_host}:{http_port}/")
            await asyncio.gather(serial_task, http_task)

    async def run_http_server(self, host: str, port: int):
        """Простой HTTP-сервер для отдачи static/ файлов (без зависимостей)."""
        import http.server
        import functools
        static_dir = Path(__file__).parent / 'static'
        if not static_dir.exists():
            self.log.warning(f"static/ directory not found at {static_dir}")
            return

        class NoFrameHandler(http.server.SimpleHTTPRequestHandler):
            """Страницу управления нельзя встроить в чужую страницу.

            Проверка Origin пускает только наш GUI, но чужая страница может
            показать наш GUI в прозрачном iframe и подставить его кнопки
            под клики пользователя: E-STOP снят, газ, стенд (clickjacking,
            ревью PR #38). Браузер не встроит страницу с этими заголовками.
            """
            def end_headers(self):
                self.send_header('X-Frame-Options', 'DENY')
                self.send_header('Content-Security-Policy', "frame-ancestors 'none'")
                super().end_headers()

        handler = functools.partial(NoFrameHandler, directory=str(static_dir))
        loop = asyncio.get_event_loop()
        httpd = http.server.ThreadingHTTPServer((host, port), handler)
        try:
            await loop.run_in_executor(None, httpd.serve_forever)
        finally:
            # Ctrl+C отменяет эту задачу, но поток с serve_forever() сам не
            # кончается, и asyncio.run() при выходе ждал бы его вечно
            # (Python 3.11) или 5 минут (3.12 и новее): мост «висел» после
            # Ctrl+C. shutdown() останавливает цикл сервера за время его
            # опроса, до 0,5 с.
            httpd.shutdown()
            httpd.server_close()

# ============================================================================
#  Утилиты
# ============================================================================

def normalize_origin(origin: str) -> str:
    """Привести Origin к виду, в котором его присылает браузер.

    Браузер пишет имя хоста строчными, не пишет порт по умолчанию
    (80 у http, 443 у https) и не ставит косую черту в конце:
    new URL('http://DESKTOP-AB12:80/').origin == 'http://desktop-ab12'.
    Сравнение строк без приведения отвергало собственный GUI моста —
    имя машины в Windows заглавными, порт 80, --allow-origin с косой
    чертой (ревью PR #38).
    """
    u = urlsplit(origin.strip())
    scheme = (u.scheme or 'http').lower()
    hostname = (u.hostname or '').lower()      # urlsplit снимает [] у IPv6
    if ':' in hostname:
        hostname = f'[{hostname}]'
    port = u.port
    if port is None or (scheme, port) in (('http', 80), ('https', 443)):
        return f'{scheme}://{hostname}'
    return f'{scheme}://{hostname}:{port}'


def allowed_origins(host: str, http_port: int, extra=()) -> list:
    """Список допустимых значений Origin для WebSocket.

    Принимаются страницы, отданные нашим же HTTP-сервером: http://<хост>:<порт>.
    Для localhost — все три написания. Если сервер слушает все интерфейсы
    (0.0.0.0), добавляются имя машины и её адреса, чтобы открыть веб
    с телефона по адресу в сети. Свои адреса можно добавить ключом
    --allow-origin.

    None в списке разрешает клиентов без Origin. Браузер присылает Origin
    всегда, поэтому чужая страница этим путём не пройдёт; без Origin
    подключаются только программы на этой машине, а они могут подделать
    любой заголовок и так.
    """
    hosts = {'localhost', '127.0.0.1', '[::1]'}
    if host and host not in ('0.0.0.0', '::'):
        hosts.add(f'[{host}]' if ':' in host else host)
    else:
        try:
            name = socket.gethostname()
            hosts.add(name)
            for info in socket.getaddrinfo(name, None, socket.AF_INET):
                hosts.add(info[4][0])
        except OSError:
            pass
        try:
            # Пакет не отправляется: connect у UDP только выбирает интерфейс,
            # и getsockname возвращает адрес машины в сети.
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                s.connect(('10.255.255.255', 1))
                hosts.add(s.getsockname()[0])
        except OSError:
            pass
    origins = []
    for o in [f'http://{h}:{http_port}' for h in sorted(hosts)] + list(extra):
        n = normalize_origin(o)
        if o in extra and n != o:
            logging.getLogger("ev").warning(f"--allow-origin {o!r} is used as {n!r}")
        if n not in origins:
            origins.append(n)
    origins.append(None)
    return origins


def find_arduino_port() -> Optional[str]:
    """Найти Arduino Nano на COM/USB портах."""
    for p in serial.tools.list_ports.comports():
        desc = (p.description or "").lower()
        vid = p.vid or 0
        if vid in (0x1A86, 0x0403, 0x2341) or "ch340" in desc or "arduino" in desc:
            return p.device
    ports = list(serial.tools.list_ports.comports())
    return ports[0].device if ports else None

# ============================================================================
#  Точка входа
# ============================================================================

def main():
    parser = argparse.ArgumentParser(
        description="EV Controller WebSocket server (Serial ↔ WebSocket bridge)")
    parser.add_argument("--port", "-p", type=str, default=None,
                        help="Serial-порт (автопоиск если не указан)")
    # Скорость обязана совпадать с прошивкой: умолчание uart_baud_code
    # (firmware/cfg_board.h, ADR-0056). Плата со старой прошивкой говорит
    # на 250000 — тогда --baud 250000.
    parser.add_argument("--baud", "-b", type=int, default=UART_BAUD_DEFAULT,
                        help=f"Скорость Serial (по умолчанию {UART_BAUD_DEFAULT}, как в прошивке)")
    parser.add_argument("--ws-host", type=str, default="localhost",
                        help="Хост WebSocket-сервера")
    parser.add_argument("--ws-port", type=int, default=8765,
                        help="Порт WebSocket-сервера")
    parser.add_argument("--http-port", type=int, default=8000,
                        help="Порт HTTP-сервера (для статических файлов GUI)")
    parser.add_argument("--allow-origin", action="append", default=[],
                        metavar="URL",
                        help="Дополнительный допустимый Origin, например "
                             "http://192.168.4.2:8000 (можно повторять)")
    parser.add_argument("--log-dir", type=Path, default=None, metavar="DIR",
                        help="Писать каждый кадр телеметрии в CSV: в DIR новый "
                             "файл на каждый запуск (статистика обкатки, ADR-0043)")
    parser.add_argument("--verbose", "-v", action="store_true",
                        help="Подробный лог")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(levelname)s] %(message)s",
        datefmt="%H:%M:%S",
    )

    port = args.port or find_arduino_port()
    if not port:
        print("ERROR: Arduino не найден. Укажите --port явно.")
        sys.exit(1)

    telemetry_log = TelemetryLog(args.log_dir) if args.log_dir else None
    if telemetry_log:
        logging.getLogger("ev").info(f"Телеметрия пишется в {telemetry_log.path}")

    server = EVServer(port, args.baud, telemetry_log)
    try:
        asyncio.run(server.run(args.ws_host, args.ws_port, args.http_port,
                               args.allow_origin))
    except KeyboardInterrupt:
        print("\nServer stopped.")
    finally:
        if server.telemetry_log:
            server.telemetry_log.close()
            print(f"Телеметрия: {server.telemetry_log.rows} кадров в {server.telemetry_log.path}")


if __name__ == "__main__":
    main()
