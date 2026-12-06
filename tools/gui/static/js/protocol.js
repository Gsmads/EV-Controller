/**
 * protocol.js — высокоуровневые команды контроллеру
 *
 * Виджеты вызывают protocol.setGasVirtual(500) и не задумываются о JSON,
 * именах команд, нумерации байтов и т.д. При смене транспорта или формата
 * протокола меняется только этот файл.
 */

export class Protocol {
  constructor(transport) {
    this.transport = transport;
  }

  // ====== Управление педалями (UART-override) ======

  setGasVirtual(value) {
    this.transport.send({ cmd: 'setGasVirtual', value: Math.max(0, Math.min(1023, value)) });
  }

  setBrakeVirtual(value) {
    this.transport.send({ cmd: 'setBrakeVirtual', value: Math.max(0, Math.min(1023, value)) });
  }

  releaseControl() {
    this.transport.send({ cmd: 'releaseControl' });
  }

  /** @returns {boolean} false — мост недоступен, команда не ушла */
  emergencyStop() {
    return this.transport.send({ cmd: 'emergencyStop' });
  }

  /** Снять защёлку E-STOP. Контроллер откажет, если газ нажат (ADR-0029). */
  releaseEstop() {
    return this.transport.send({ cmd: 'releaseEstop' });
  }

  /**
   * Режим стенда: биты 595 вручную, только под E-STOP на стоянке (ADR-0028).
   * @param {number|null} bits  байт Q7..Q0; null — выключить режим
   */
  benchOutputs(bits) {
    return this.transport.send(bits === null ? { cmd: 'benchOutputs' }
                                             : { cmd: 'benchOutputs', bits: bits & 0xFF });
  }

  // ====== Режимы вождения ======

  setMode(modeId) {
    this.transport.send({ cmd: 'setMode', mode: modeId });
  }

  // ====== Настройки EEPROM ======

  setParam(offset, value, size = 2) {
    this.transport.send({ cmd: 'setParam', offset, value, size });
  }

  saveSettings() {
    this.transport.send({ cmd: 'saveSettings' });
  }

  resetDefaults() {
    this.transport.send({ cmd: 'resetDefaults' });
  }

  resetOdometer() {
    this.transport.send({ cmd: 'resetOdometer' });
  }

  // ====== Диагностика ======

  ping() {
    this.transport.send({ cmd: 'ping' });
  }

  requestTelemetry() {
    this.transport.send({ cmd: 'getTelemetry' });
  }

  setTelemetryRate(hz) {
    this.transport.send({ cmd: 'setTelemRate', hz: Math.max(0, Math.min(50, hz)) });
  }
}

// Идентификаторы режимов вождения (из cfg_settings.h drive_mode_id_t)
export const DRIVE_MODE = {
  LOCKED:    0,
  NEUTRAL:   1,
  HANDBRAKE: 2,
  ECO:       3,
  NORMAL:    4,
  SPORT:     5,
  REVERSE:   6,
  PARENT:    7,
  FAILSAFE:  8,
};

export const DRIVE_MODE_NAMES = {
  0: 'LOCKED',
  1: 'NEUTRAL',
  2: 'HANDBRAKE',
  3: 'ECO',
  4: 'NORMAL',
  5: 'SPORT',
  6: 'REVERSE',
  7: 'PARENT',
  8: 'FAILSAFE',
};

// Коды ошибок NACK (app_protocol.h). Отказ показывается человеку как есть:
// «не реализовано» — это ответ контроллера, а не сбой веба (CLAUDE.md §7).
export const NACK_ERROR_NAMES = {
  0x01: 'неизвестная команда',
  0x02: 'неверные данные команды',
  0x03: 'неверный режим',
  0x04: 'значение вне допустимых границ',
  0x05: 'не реализовано в прошивке',
  0x06: 'только на стоянке (без датчиков скорости — через 10 с после остановки)',
  0x07: 'газ нажат — сначала отпустите',
  0x08: 'только под защёлкнутым E-STOP',
};

// Биты поля faults телеметрии (app_protocol.h)
export const FAULT_BITS = [
  { bit: 0x0001, name: 'E-STOP' },
  { bit: 0x0002, name: 'ОТПУСТИТЕ ГАЗ' },
  { bit: 0x0004, name: 'СТЕНД' },
  { bit: 0x0008, name: 'ПУЛЬТ МОЛЧИТ' },
];

// Имена команд для сообщений об отказе (app_protocol.h)
export const COMMAND_NAMES = {
  0x01: 'виртуальный газ',
  0x02: 'виртуальный тормоз',
  0x03: 'смена режима',
  0x04: 'E-STOP',
  0x05: 'возврат педалям',
  0x06: 'снятие E-STOP',
  0x07: 'состояние пульта',
  0x30: 'режим стенда',
  0x10: 'запись параметра',
  0x11: 'сохранение настроек',
  0x12: 'сброс к заводским',
  0x13: 'сброс одометра',
  0x20: 'запрос телеметрии',
  0x21: 'частота телеметрии',
  0xFE: 'ping',
};

/** Человекочитаемый текст отказа: «смена режима: не реализовано в прошивке». */
export function describeNack(cmd, err) {
  const c = COMMAND_NAMES[cmd] ?? `команда 0x${cmd.toString(16)}`;
  const e = NACK_ERROR_NAMES[err] ?? `ошибка 0x${err.toString(16)}`;
  return `${c}: ${e}`;
}
