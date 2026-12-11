/**
 * drive_input.js — джойстик на экране и стрелки клавиатуры (решение владельца 11.12.2026)
 *
 * Это те же виртуальные педали, что ползунки: setGasVirtual и
 * setBrakeVirtual. Nano складывает виртуальный газ с ножным (берёт
 * большее), тормоз главнее газа, плавный разгон и ограничения режима
 * действуют. Направление задаёт рычаг машины P/R/1/2: в R «вперёд» везёт
 * назад.
 *
 * Правила — как у ползунков (контракт ESP32 §3.1, ревью PR #38):
 *   - команда повторяется раз в KEEPALIVE_MS, только пока удержание
 *     наблюдается: палец или кнопка на джойстике, клавиша нажата, вкладка
 *     видна и в фокусе;
 *   - отпустили, ушли со страницы, погас экран — газ и тормоз сразу ноль;
 *   - пропала связь — сторож виртуальной педали Nano снимает её через 200 мс.
 * Предел газа (по умолчанию 50 %) — свой у каждого браузера, общий для
 * джойстика и клавиатуры.
 */

export const KEEPALIVE_MS = 100;    // вдвое чаще сторожа педали Nano (200 мс)
const THROTTLE_MS = 50;             // между повторами — не чаще
export const GAS_CAPS = [25, 50, 75, 100];
const CAP_KEY = 'evDriveGasCap';
const DEAD = 0.1;                   // мёртвая зона джойстика: дрожь пальца в ноль

export function loadGasCap() {
  try {
    const v = parseInt(localStorage.getItem(CAP_KEY), 10);
    return GAS_CAPS.includes(v) ? v : 50;
  } catch (e) { return 50; }
}

export function saveGasCap(v) {
  try { localStorage.setItem(CAP_KEY, String(v)); } catch (e) { /* без памяти — по умолчанию */ }
}

/**
 * Отклонение по вертикали → педали
 * @param {number} y    −1…1, вверх — плюс
 * @param {number} cap  предел газа, %
 * @returns {{gas:number, brake:number}} 0–1023
 */
export function axisToPedals(y, cap) {
  const span = 1 - DEAD;
  if (y > DEAD) return { gas: Math.round(Math.min(1, (y - DEAD) / span) * cap / 100 * 1023), brake: 0 };
  if (y < -DEAD) return { gas: 0, brake: Math.round(Math.min(1, (-y - DEAD) / span) * 1023) };
  return { gas: 0, brake: 0 };
}

/**
 * Отправка пары педалей: сразу при перемене (не чаще THROTTLE_MS) и
 * повтором, пока hold() говорит «держат». Ноль уходит сразу и один раз.
 */
export class PedalSender {
  constructor(protocol) {
    this.protocol = protocol;
    this.gas = 0;
    this.brake = 0;
    this.lastSent = 0;
    this.timer = null;
  }

  set(gas, brake) {
    const changed = gas !== this.gas || brake !== this.brake;
    this.gas = gas;
    this.brake = brake;
    if (gas === 0 && brake === 0) { this.zero(); return; }
    if (!this.timer) this.timer = setInterval(() => this._tick(), KEEPALIVE_MS);
    if (changed && performance.now() - this.lastSent >= THROTTLE_MS) this._send();
  }

  /** Отпустили: оба в ноль, повтор прекращается */
  zero() {
    const was = this.timer !== null || this.gas !== 0 || this.brake !== 0;
    if (this.timer) { clearInterval(this.timer); this.timer = null; }
    this.gas = 0;
    this.brake = 0;
    if (was) this._send();
  }

  _tick() {
    // Страница без фокуса или скрытая не видит, держат ли — в ноль
    if (!document.hasFocus() || document.visibilityState !== 'visible') { this.zero(); return; }
    this._send();
  }

  _send() {
    this.lastSent = performance.now();
    this.protocol.setGasVirtual(this.gas);
    this.protocol.setBrakeVirtual(this.brake);
  }
}

/**
 * Клавиатура: ↑ — газ на пределе, ↓ — тормоз полностью (вместе — тормоз),
 * отпустили — ноль; пробел — E-STOP. В полях ввода клавиши не перехватываются.
 */
export class KeyboardDrive {
  constructor({ protocol, onEstop }) {
    this.sender = new PedalSender(protocol);
    this.up = false;
    this.down = false;
    this.onEstop = onEstop;
    window.addEventListener('keydown', (e) => this._key(e, true));
    window.addEventListener('keyup', (e) => this._key(e, false));
    window.addEventListener('blur', () => this._releaseAll());
    document.addEventListener('visibilitychange', () => {
      if (document.visibilityState !== 'visible') this._releaseAll();
    });
  }

  _typing(e) {
    const t = e.target;
    return t && (t.isContentEditable || ['INPUT', 'TEXTAREA', 'SELECT'].includes(t.tagName));
  }

  _key(e, isDown) {
    if (e.ctrlKey || e.metaKey || e.altKey || this._typing(e)) return;
    if (e.code === 'Space') {
      e.preventDefault();
      if (isDown && !e.repeat && this.onEstop) this.onEstop();
      return;
    }
    if (e.code !== 'ArrowUp' && e.code !== 'ArrowDown') return;
    e.preventDefault();                              // стрелки не листают страницу
    if (e.code === 'ArrowUp') this.up = isDown;
    else this.down = isDown;
    this._apply();
  }

  _apply() {
    if (this.down) this.sender.set(0, 1023);
    else if (this.up) this.sender.set(Math.round(loadGasCap() / 100 * 1023), 0);
    else this.sender.zero();
  }

  _releaseAll() {
    this.up = false;
    this.down = false;
    this.sender.zero();
  }
}
