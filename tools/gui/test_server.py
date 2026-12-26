#!/usr/bin/env python3
"""Тест моста без железа: python3 tools/gui/test_server.py

Проверяется рассылка вкладкам в server.py. Вместо pyserial и websockets —
заглушки, поэтому ставить ничего не нужно. Вкладка-заглушка умеет зависнуть:
данные не забирает, её буфер растёт, а send() не кончается — как у настоящей
библиотеки.
"""

import asyncio
import json
import os
import sys
import types


class Tab:
    """Вкладка браузера, открытая на мосте."""

    remote_address = ('вкладка', 0)

    def __init__(self, hung=False):
        self.hung = hung
        self.got = []
        self.waiting = 0            # байтов в буфере
        self.dropped = False
        self.transport = self       # у библиотеки буфер и обрыв — у transport

    async def send(self, data):
        if self.hung:
            await asyncio.Event().wait()
        self.got.append(json.loads(data))

    def get_write_buffer_size(self):
        return self.waiting

    def abort(self):
        self.dropped = True


class Port:
    """Порт Nano: что мост туда записал."""

    def __init__(self):
        self.sent = []

    def write(self, packet):
        self.sent.append(packet)


def library_broadcast(tabs, data):
    """websockets.broadcast(): кладёт данные в буфер каждой вкладки и не ждёт."""
    for tab in tabs:
        if tab.hung:
            tab.waiting += len(data)
        else:
            tab.got.append(json.loads(data))


def load_bridge():
    """server.py с заглушками вместо библиотек."""
    names = ('serial', 'serial.tools', 'serial.tools.list_ports', 'websockets', 'websockets.server')
    mods = {name: types.ModuleType(name) for name in names}
    mods['serial'].Serial = mods['serial'].SerialException = OSError
    mods['serial'].tools = mods['serial.tools']
    mods['serial.tools'].list_ports = mods['serial.tools.list_ports']
    mods['websockets'].broadcast = library_broadcast
    mods['websockets.server'].WebSocketServerProtocol = Tab
    sys.modules.update(mods)
    sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
    sys.dont_write_bytecode = True
    import server
    return server


async def in_time(coro):
    """Кончилось ли за четверть секунды: зависшую вкладку мост ждал секунды."""
    try:
        await asyncio.wait_for(coro, 0.25)
        return True
    except asyncio.TimeoutError:
        return False


async def run(bridge):
    results = []

    def check(what, ok):
        results.append(ok)
        if not ok:
            print('  FAIL: ' + what)

    def opened():
        srv = bridge.EVServer('нет', 100000)
        srv.log.disabled = True
        srv.ser = Port()
        healthy, hung = Tab(), Tab(hung=True)
        srv.clients = {healthy, hung}
        return srv, healthy, hung

    # Телеметрию и ответы Nano рассылает цикл чтения порта: пока он ждёт
    # одну вкладку, не получает никто (AUDIT W-24)
    srv, healthy, hung = opened()
    check('телеметрия не ждёт зависшую вкладку', await in_time(srv.broadcast({'type': 'telemetry'})))
    check('здоровая вкладка телеметрию получила', healthy.got == [{'type': 'telemetry'}])
    check('вкладка, которая отстала чуть-чуть, остаётся', not hung.dropped)

    # Сама библиотека зависшую вкладку может и не отключить: с полным
    # буфером её ping ждёт места в нём же
    frame = {'type': 'telemetry', 'x': 'x' * 1000}
    sent = 0
    while not hung.dropped and sent < 3000 and await in_time(srv.broadcast(frame)):
        sent += 1
    check('зависшую вкладку мост отключает, и её буфер не растёт без конца', hung.dropped)
    check('не раньше, чем через 3 с телеметрии', sent >= 30)
    check('здоровая вкладка остаётся и получает всё', not healthy.dropped and len(healthy.got) == sent + 1)

    # Команды одной вкладки идут по очереди: пока не закончилась первая,
    # следующая, E-STOP тоже, не читается
    srv, healthy, hung = opened()
    check('«Взять управление» не ждёт зависшую вкладку',
          await in_time(srv.handle_client_message(healthy, {'cmd': 'takeControl'})))
    check('кто управляет, здоровая вкладка узнала',
          healthy.got == [{'type': 'control', 'you': True, 'held': True}])

    srv, healthy, hung = opened()
    check('первый газ не ждёт зависшую вкладку',
          await in_time(srv.handle_client_message(healthy, {'cmd': 'setGasVirtual', 'value': 100})))
    check('газ ушёл в Nano', len(srv.ser.sent) == 1)

    # Управляющую вкладку закрыли — остальные узнают об этом сразу
    srv, healthy, hung = opened()
    check('освобождение управления не ждёт зависшую вкладку', await in_time(srv.broadcast_control()))
    check('что управление свободно, здоровая вкладка узнала',
          healthy.got == [{'type': 'control', 'you': False, 'held': False}])

    print('Results: %d passed, %d failed' % (sum(results), len(results) - sum(results)))
    return all(results)


if __name__ == '__main__':
    sys.exit(0 if asyncio.run(run(load_bridge())) else 1)
