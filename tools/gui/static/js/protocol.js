/**
 * protocol.js — высокоуровневые команды контроллеру
 *
 * Виджеты вызывают protocol.setGasVirtual(500) и не задумываются о JSON,
 * именах команд, нумерации байтов и т.д. При смене транспорта или формата
 * протокола меняется только этот файл.
 */

// Метка доверенного устройства (ADR-0048): ESP32 выдаёт её после верного
// PIN с галочкой «запомнить». Хранится в браузере; у каждого адреса машины
// своя (192.168.4.1 точки доступа и адрес в домашней сети — разные).
const START_TOKEN_KEY = 'evStartToken';

export function loadStartToken() {
  try { return localStorage.getItem(START_TOKEN_KEY) || ''; } catch (e) { return ''; }
}

export function saveStartToken(token) {
  try { localStorage.setItem(START_TOKEN_KEY, token); } catch (e) { /* хранилище закрыто — без метки */ }
}

/**
 * Подпись устройства для списка доверенных на странице /wifi: система и
 * браузер, латиницей — ESP32 оставляет в подписи только ASCII.
 */
export function deviceLabel() {
  const ua = (typeof navigator !== 'undefined' && navigator.userAgent) || '';
  const os = /Android/.test(ua) ? 'Android' : /iPhone|iPad|iPod/.test(ua) ? 'iOS'
           : /Windows/.test(ua) ? 'Windows' : /Mac OS X/.test(ua) ? 'macOS'
           : /Linux/.test(ua) ? 'Linux' : 'Device';
  const br = /Edg\//.test(ua) ? 'Edge' : /OPR\//.test(ua) ? 'Opera' : /Firefox\//.test(ua) ? 'Firefox'
           : /Chrome\//.test(ua) ? 'Chrome' : /Safari\//.test(ua) ? 'Safari' : '';
  return `${os} ${br}`.trim();
}

export class Protocol {
  constructor(transport) {
    this.transport = transport;
  }

  /**
   * Сразу после подключения: доверенное устройство разрешает запуск само
   * (ADR-0048). Мост по USB приветствие молча пропускает.
   */
  hello() {
    const token = loadStartToken();
    return token ? this.transport.send({ cmd: 'hello', token }) : false;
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

  /**
   * Взять управление у другой вкладки (ADR-0041). Мост выполняет это сам,
   * на Nano ничего не уходит. Свободное управление берёт и первая же
   * команда управления.
   */
  takeControl() {
    return this.transport.send({ cmd: 'takeControl' });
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
   * Разрешить запуск (ADR-0048). С моста по USB — сразу; ESP32 сначала
   * проверяет метку доверенного устройства или PIN. Без них — отказ 0xF2,
   * и виджет спрашивает PIN.
   * @param {string} pin       4–6 цифр или пусто
   * @param {boolean} remember запомнить это устройство как доверенное
   */
  unlock(pin = '', remember = false) {
    const m = { cmd: 'unlock' };
    const token = loadStartToken();
    if (token) m.token = token;
    if (pin) {
      m.pin = pin;
      m.remember = !!remember;
      if (remember) m.label = deviceLabel();
    }
    return this.transport.send(m);
  }

  /**
   * Свет (ADR-0049): только ESP32. Поля — любые из head (true/false),
   * mode ('max' | 'low' | 'blink'), turn ('off' | 'left' | 'right' |
   * 'hazard'), park (true/false). Ответ — новое состояние {type:'lights'}.
   */
  lights(fields) {
    return this.transport.send({ cmd: 'lights', ...fields });
  }

  /** Запретить запуск (ADR-0048): только на стоянке, на ходу — отказ 0x06 */
  lock() {
    return this.transport.send({ cmd: 'lock' });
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

  /** Прочитать поле реестра настроек по номеру (ADR-0042): ответ — 'param' */
  getParam(index) {
    return this.transport.send({ cmd: 'getParam', index });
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

// Состояние колеса в телеметрии (speed_state_t, svc_speed.h): 0 — данных не
// было, 1 — стоит, 2 — едет. У колеса без данных Nano шлёт скорость 0 —
// «стоим или датчика нет, различить нельзя».
export const WHEEL_NO_DATA = 0;

/** Колесо 'L' или 'R' давало измерения, и кадр свежий */
export function wheelKnown(t, side) {
  return !!t.fresh && (side === 'L' ? t.wheelStateL : t.wheelStateR) !== WHEEL_NO_DATA;
}

/** Скорость известна: кадр свежий и хоть одно колесо давало измерения.
    Иначе показывать «—», а не ноль (CLAUDE.md §7, AUDIT W-13) */
export function speedKnown(t) {
  return wheelKnown(t, 'L') || wheelKnown(t, 'R');
}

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
  0x06: 'только на стоянке (без датчиков скорости — через 10 с после включения или остановки)',
  0x07: 'газ нажат — сначала отпустите',
  0x08: 'только под защёлкнутым E-STOP',
  // 0xF0 и выше — отказы моста, а не прошивки
  0xF1: 'управляет другая вкладка — нажмите «Взять управление» вверху',
  // Разрешение запуска на ESP32 (ADR-0048)
  0xF2: 'нужен PIN-код',
  0xF3: 'PIN-код неверный',
  0xF4: 'много неверных PIN подряд — подождите минуту',
  0xF5: 'PIN-код на ESP32 не задан',
  0x09: 'EEPROM не приняла запись (износ ячейки): новые значения не сохранены, действуют до выключения; после перезапуска — прежние настройки или умолчания (см. «Настройки» в диагностике)',
};

// Биты поля faults телеметрии (app_protocol.h)
export const FAULT_BITS = [
  { bit: 0x0001, name: 'E-STOP' },
  { bit: 0x0002, name: 'ОТПУСТИТЕ ГАЗ' },
  { bit: 0x0004, name: 'СТЕНД' },
  { bit: 0x0008, name: 'ПУЛЬТ МОЛЧИТ' },
];

// ---- Телеметрия v5 (протокол 5.0.0): подписи к числам, которые мост
// раскладывает из битовых полей кадра. Номера — из app_protocol.h и
// перечислений сервисов; в прошивке они закреплены static_assert. ----

/** Старшая версия протокола, которую понимает этот веб */
export const PROTO_VERSION_MAJOR = 5;

/** Супервизор (svc_safety.h safety_state_t) */
export const SAFETY_STATE_NAMES = {
  0: 'LOCKED — ждём отпускания газа', 1: 'DRIVE', 2: 'E-STOP',
  3: 'ЗАПУСК НЕ РАЗРЕШЁН — нужно разрешение пульта (ADR-0048)',
};

/** Рычаг (svc_mode.h lever_pos_t) */
export const LEVER_NAMES = {
  0: 'P', 1: 'R', 2: '1', 3: '2',
  4: 'между позициями', 5: 'замкнуто несколько — ошибка монтажа', 6: 'входы не прочитаны',
  7: 'входы рычага настроены неверно — машина в P',
};

/** Пульт: ESP32 или мост (svc_link.h link_peer_t) */
export const PEER_NAMES = { 0: 'не объявлялся', 1: 'на связи', 2: 'замолчал' };

/** Колесо (svc_speed.h speed_state_t) */
export const WHEEL_STATE_NAMES = { 0: 'нет данных', 1: 'стоит', 2: 'едет' };

/** Связь с PCA9535 (drv_pca9535.h pca9535_link_t) */
export const PCA_LINK_NAMES = { 0: 'не настраивали', 1: 'отвечает', 2: 'отказ обмена' };

/**
 * Откуда взяты настройки (cfg_settings.h settings_source_t). Источник
 * определяется при старте Nano, и удачный SAVE его не меняет — поэтому
 * «при старте»: без этих слов строка после сохранения утверждала бы, что
 * в EEPROM по-прежнему пусто.
 */
export const SETTINGS_SOURCE_NAMES = {
  0: 'умолчания: при старте EEPROM была пуста',
  1: 'из EEPROM',
  2: 'из EEPROM прежней версии',
  3: 'умолчания: при старте CRC не сошлась, блок повреждён',
  4: 'умолчания: при старте блок в EEPROM новее прошивки',
  5: 'умолчания: при старте нарушена связь полей',
  6: 'умолчания: сброс командой',
};

/** Причина последнего сброса (hal_system.h HAL_RESET_*) */
export const RESET_CAUSE_BITS = [
  { bit: 0x01, name: 'подача питания' },
  { bit: 0x02, name: 'вывод RESET (кнопка, DTR)' },
  { bit: 0x04, name: 'провал питания (BOD)' },
  { bit: 0x08, name: 'watchdog' },
];
export const RESET_RAM_KEPT = 0x10;
const RESET_POWER_ON = 0x01, RESET_BROWN_OUT = 0x04, RESET_WATCHDOG = 0x08;

/**
 * Сброс, на который стоит обратить внимание: watchdog или провал питания
 * без подачи питания. При включении с BOD флаг провала обычно встаёт
 * вместе с флагом подачи — напряжение проходит порог BOD на подъёме, это
 * часть включения, а не провал (ревью телеметрии v4).
 */
export function isAlarmingReset(bits) {
  if (bits === null || bits === undefined) return false;
  return (bits & RESET_WATCHDOG) !== 0 ||
         ((bits & RESET_BROWN_OUT) !== 0 && (bits & RESET_POWER_ON) === 0);
}

/** Человекочитаемая причина сброса */
export function describeResetCause(bits) {
  // Провал питания вместе с подачей — часть включения (см. isAlarmingReset)
  const shown = (bits & RESET_POWER_ON) ? (bits & ~RESET_BROWN_OUT) : bits;
  const names = RESET_CAUSE_BITS.filter(r => shown & r.bit).map(r => r.name);
  const kept = (bits & RESET_RAM_KEPT) !== 0;
  if (names.length === 0) {
    // Флаги очистил загрузчик (optiboot) или сброса не было — переход
    // на нулевой адрес. Отличить помогает только уцелевшее ОЗУ.
    return kept ? 'без аппаратной причины (ОЗУ цело): сбой программы или загрузчик стёр флаги'
                : 'подача питания (флаги стёрты загрузчиком)';
  }
  return names.join(' + ') + (kept ? ', ОЗУ цело' : '');
}

/**
 * Входы порта 1 PCA9535 на плате Nano (лист IN_OUT, cfg_board.h). Нумерация
 * DI — владельца (22.12.2026), по выводам PCA9535 от 20 к 15: DI1 — вывод 20
 * (INPUT0_4, H11), DI2 — 19 (INPUT0_5, H13), DI3 — 18 (INPUT0_6, H14), все
 * три через инверторы DD2; DI4 — 17 (INPUT0_1, H7), DI5 — 16 (INPUT0_2, H8),
 * DI6 — 15 (INPUT0_3, H9), через DD1. Вход, замкнутый на минус, читается
 * как 0. Биты 0 и 1 на плате не разведены. Номер в настройках din_*
 * (ADR-0057) — это bit.
 */
export const PANEL_INPUTS = [
  { bit: 7, name: 'DI1', conn: 'H11' },
  { bit: 6, name: 'DI2', conn: 'H13' },
  { bit: 5, name: 'DI3', conn: 'H14' },
  { bit: 4, name: 'DI4', conn: 'H7' },
  { bit: 3, name: 'DI5', conn: 'H8' },
  { bit: 2, name: 'DI6', conn: 'H9' },
  { bit: 0, name: 'IO1_0', conn: null },
  { bit: 1, name: 'IO1_1', conn: null },
];

/** «Положение не назначено» в настройках din_lever_* (cfg_board.h DIN_NONE) */
export const DIN_NONE = 255;

/** Положения рычага в настройках din_lever_* и их подписи */
export const DIN_LEVER_FIELDS = [
  { field: 'din_lever_p', label: 'P' },
  { field: 'din_lever_r', label: 'R' },
  { field: 'din_lever_f1', label: '1' },
  { field: 'din_lever_f2', label: '2' },
];

/**
 * Умолчания прошивки (cfg_settings.cpp, ADR-0057): входы рычага не назначены
 * (машина в P с кодом 7, пока их не назначат), все входы включаются нулём
 */
export const DIN_DEFAULTS = {
  din_lever_p: DIN_NONE, din_lever_r: DIN_NONE, din_lever_f1: DIN_NONE, din_lever_f2: DIN_NONE,
  din_active_high: 0,
};

/** «DI1 · H7» по номеру входа; неразведённый — «IO1_0 (не разведён)» */
export function dinInputName(bit) {
  const d = PANEL_INPUTS.find((x) => x.bit === bit);
  if (!d) return `вход ${bit}`;
  return d.conn ? `${d.name} · ${d.conn}` : `${d.name} (не разведён)`;
}

// Имена команд для сообщений об отказе (app_protocol.h)
export const COMMAND_NAMES = {
  0x01: 'виртуальный газ',
  0x02: 'виртуальный тормоз',
  0x03: 'смена режима',
  0x04: 'E-STOP',
  0x05: 'возврат педалям',
  0x06: 'снятие E-STOP',
  0x07: 'состояние пульта',
  0x08: 'разрешение запуска',
  0x09: 'запрет запуска',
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
