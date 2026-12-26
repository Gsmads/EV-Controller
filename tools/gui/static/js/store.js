/**
 * store.js — централизованное реактивное состояние
 *
 * Виджеты подписываются (subscribe) на интересующие их части состояния.
 * При обновлении из транспорта (телеметрии) подписчики получают callback.
 *
 * Принцип расширения: добавилось поле в телеметрии — оно автоматически
 * появится в store. Виджеты, использующие старые поля, не сломаются.
 */
export class Store {
  constructor(initial = {}) {
    this._state = {
      // Подключение
      connection: { connected: false, port: '', error: null },

      // Телеметрия (значения по умолчанию для пустого UI)
      telemetry: {
        gasPhysical: 0,
        gasUart: 0,
        gasEffective: 0,
        brakePhysical: 0,
        brakeUart: 0,
        brakeEffective: 0,
        targetPwm: 0,
        currentPwm: 0,
        pwmFreqHz: 0,
        speedRpmL: 0,
        speedRpmR: 0,
        speedKmhX10: 0,
        currentMaL: null,      // мА со знаком; null — «нет данных» (ADR-0043)
        currentMaR: null,
        currentAtLeastL: false, // был замер за краем канала: ток не меньше
        currentAtLeastR: false,
        driveMode: 0,
        faults: 0,
        uptimeMs: 0,
        // до первого кадра — «неизвестно», а не правдоподобный ноль
        fresh: false,          // кадр свежий: app.js, TELEMETRY_STALE_MS
        protoMajor: null,
        safetyState: null,
        lever: 6,              // входы не прочитаны
        peer: 0,
        remote: false,
        wheelStateL: 0,        // нет данных
        wheelStateR: 0,
        pcaLink: 0,            // не настраивали
        panelInputs: 0xFF,
        resetCause: null,
        settingsSource: null,
        settingsRepairedCount: 0,
        settingsRepairedOffset: null,
        rxBadFrames: 0,
        txDropped: 0,
        lateSteps: 0,
        pcaFaults: 0,
        pulsesL: 0,
        pulsesR: 0,
        longestStepMs: 0,
        steerForceRaw: null,   // отсчёты HX711; null — нет данных (ADR-0053)
        steerPosAdc: null,     // АЦП положения руля; null — нет в кадре
      },

      // Кто держит управление машиной через мост (ADR-0041): you — эта
      // вкладка, held — какая-то вкладка. Сообщает мост.
      control: { you: false, held: false },

      // Настройки приняты Nano, но не сохранены в EEPROM (вкладка «Настройки»)
      settingsUnsaved: false,

      // Локальное UI-состояние (не из контроллера)
      ui: {
        gaugeMode: 'speed',  // 'speed' или 'pwm' — что показывать в центре
      },

      // Логи (debug-сообщения от контроллера)
      logLines: [],

      // Статистика связи
      stats: { tx: 0, rx: 0, latency: 0, crcErr: 0 },

      ...initial,
    };
    this._subscribers = new Set();
  }

  /** Получить текущее состояние (read-only) */
  get() { return this._state; }

  /** Удобный шорткат для срезов */
  getTelemetry() { return this._state.telemetry; }
  getConnection() { return this._state.connection; }
  getUi() { return this._state.ui; }

  /**
   * Обновить часть состояния (deep merge для секций).
   * Вызывает всех подписчиков.
   */
  update(patch) {
    for (const key of Object.keys(patch)) {
      if (typeof patch[key] === 'object' && patch[key] !== null && !Array.isArray(patch[key])) {
        this._state[key] = { ...this._state[key], ...patch[key] };
      } else {
        this._state[key] = patch[key];
      }
    }
    this._notify();
  }

  /**
   * Подписаться на изменения.
   * @param {Function} callback (state) => void
   * @returns функция отписки
   */
  subscribe(callback) {
    this._subscribers.add(callback);
    return () => this._subscribers.delete(callback);
  }

  /** Добавить лог-строку (с ограничением буфера) */
  appendLog(line) {
    this._state.logLines = [...this._state.logLines.slice(-99), line];
    this._notify();
  }

  _notify() {
    for (const cb of this._subscribers) {
      try { cb(this._state); }
      catch (e) { console.error('Subscriber error:', e); }
    }
  }
}
