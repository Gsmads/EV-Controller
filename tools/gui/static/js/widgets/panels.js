/**
 * panels.js — статические виджеты левой колонки
 *
 * - SourceIndicator: показывает какие источники активны (physical/uart)
 * - ExternalInputs:  входы разъёмов панели (PCA9535, порт 1) из телеметрии
 * - Lights:          свет с ESP32: фара, поворотники, габариты, стоп, рычаг (ADR-0049)
 * - CommStats:       статистика связи
 */
import { PANEL_INPUTS, DIN_LEVER_FIELDS, DIN_DEFAULTS } from '../protocol.js';

const LEVER_CONFIG = 7;   // svc_mode.h: входы рычага настроены неверно (ADR-0057)

export class SourceIndicatorWidget {
  constructor(container, store) {
    this.container = container;
    this.store = store;
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
  }

  _build() {
    this.container.innerHTML = `
      <div class="source-indicator">
        <div class="source-row">
          <span class="source-label">GAS</span>
          <span class="source-tag" data-tag="gas-phys">PHYS</span>
          <span class="source-tag" data-tag="gas-uart">UART</span>
        </div>
        <div class="source-row">
          <span class="source-label">BRAKE</span>
          <span class="source-tag" data-tag="brake-phys">PHYS</span>
          <span class="source-tag" data-tag="brake-uart">UART</span>
        </div>
      </div>
    `;
  }

  render() {
    const t = this.store.getTelemetry();
    const tags = {
      'gas-phys':   t.gasPhysical > 0,
      'gas-uart':   t.gasUart > 0,
      'brake-phys': t.brakePhysical > 0,
      'brake-uart': t.brakeUart > 0,
    };
    for (const [key, active] of Object.entries(tags)) {
      const el = this.container.querySelector(`[data-tag="${key}"]`);
      if (el) el.classList.toggle('active', active);
    }
  }

  destroy() { this._unsubscribe?.(); }
}


/**
 * Входы разъёмов панели как их прочитал PCA9535 (телеметрия с v4). Раньше
 * здесь стояла заглушка с выдуманными «Ignition» и «Eco», которые всегда
 * горели (CLAUDE.md §7). Светодиод горит, когда вход включён. Что значит
 * «включён» и какое положение рычага на каком входе — настройки din_*
 * (ADR-0057): их отдаёт в store вкладка «Настройки». Пока она их не
 * прочитала, показаны умолчания прошивки (входы рычага не назначены, все
 * входы включаются нулём — замыканием на минус), и блок так и пишет. Цифра справа — уровень входа
 * как есть. Для П-7: повернуть рычаг и посмотреть, какой вход включился.
 */
export class ExternalInputsWidget {
  constructor(container, store) {
    this.container = container;
    this.store = store;
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
    this.render();
  }

  _build() {
    this.container.innerHTML = PANEL_INPUTS.map(({ bit, name, conn }) => `
      <div class="input-row" data-input="${bit}">
        <span class="led"></span><span class="din-name">${conn ? `${name} · ${conn}` : name}</span>
        <span class="din-fn" data-fn></span><span class="din-level" data-level></span>
      </div>
    `).join('') + '<div class="input-row note" data-inputs-note></div>';
    this.$note = this.container.querySelector('[data-inputs-note]');
  }

  /** Настройки din_*: прочитанные вкладкой «Настройки» или умолчания прошивки */
  _din() {
    const din = this.store.get().din;
    const known = !!din && Object.keys(DIN_DEFAULTS).every((k) => typeof din[k] === 'number');
    return { cfg: known ? din : DIN_DEFAULTS, known };
  }

  render() {
    const t = this.store.getTelemetry();
    // Данные свежие, только пока кадр свежий и последний обмен с PCA9535 удался
    const fresh = t.fresh && t.pcaLink === 1;
    const { cfg, known } = this._din();
    for (const { bit, conn } of PANEL_INPUTS) {
      const row = this.container.querySelector(`[data-input="${bit}"]`);
      const level = (t.panelInputs >> bit) & 1;
      const high = (cfg.din_active_high >> bit) & 1;
      const on = fresh && level === high;
      row.classList.toggle('active', on);
      row.querySelector('.led').classList.toggle('on', on);
      const fn = DIN_LEVER_FIELDS.filter(({ field }) => cfg[field] === bit).map(({ label }) => label);
      row.querySelector('[data-fn]').textContent = fn.length ? `рычаг ${fn.join(', ')}` : '';
      row.querySelector('[data-level]').textContent = fresh ? String(level) : '';
      row.title = `бит ${bit} порта 1 PCA9535` + (conn ? '' : ', на плате не разведён') +
                  ` · включён ${high ? 'единицей' : 'нулём (замкнут на минус)'}`;
    }
    const notes = [];
    if (!fresh) notes.push('нет данных: PCA9535 не отвечает или телеметрии нет');
    else if (t.lever === LEVER_CONFIG) {
      notes.push('входы рычага настроены неверно — машина в P: «Настройки», группа «Рычаг режимов»');
    }
    if (!known) notes.push('назначение и полярность — умолчания прошивки (входы рычага не назначены); свои покажутся, когда откроется вкладка «Настройки»');
    this.$note.textContent = notes.join(' · ');
  }

  destroy() { this._unsubscribe?.(); }
}


/**
 * Свет (ADR-0049): только с ESP32 — её состояние приходит сообщением
 * {type:'lights'}. Мост по USB света не знает, и пока такого сообщения не
 * было, кнопки выключены, а блок так и пишет. Кнопки — с телефона, рычаг
 * машины работает сам; главнее последнее действие.
 */
const HEAD_NAMES = { max: 'ДАЛЬН', low: 'БЛИЖН', blink: 'МИГ' };
const STOP_WHY = { none: '', brake: 'ТОРМОЗ', estop: 'E-STOP', unknown: 'НЕТ СВЯЗИ' };
const STALK_NAMES = ['вверх', 'вниз', 'от себя', 'на себя'];

export class LightsWidget {
  constructor(container, protocol, transport) {
    this.container = container;
    this.protocol = protocol;
    this.state = null;        // последнее {type:'lights'}; null — света нет или связи нет
    this.seen = false;        // хоть раз приходило: значит, это ESP32
    this._build();
    transport.addEventListener('message', (e) => {
      if (e.detail.type === 'lights') {
        this.state = e.detail;
        this.seen = true;
        this.render();
      }
    });
    transport.addEventListener('connection', (e) => {
      if (!e.detail.connected) { this.state = null; this.render(); }
    });
    this.render();
  }

  _build() {
    this.container.innerHTML = `
      <button class="light-cell" data-l="head"><div class="icon">◯</div><span>ФАРА</span><span class="state">—</span></button>
      <div class="light-cell light-modes">
        <button data-mode="low">БЛИЖН</button><button data-mode="max">ДАЛЬН</button><button data-mode="blink">МИГ</button>
      </div>
      <button class="light-cell" data-l="left"><div class="icon">◀</div><span>ЛЕВЫЙ</span><span class="state">—</span></button>
      <button class="light-cell" data-l="right"><div class="icon">▶</div><span>ПРАВЫЙ</span><span class="state">—</span></button>
      <button class="light-cell" data-l="hazard"><div class="icon">⚠</div><span>АВАРИЙКА</span><span class="state">—</span></button>
      <button class="light-cell" data-l="park"><div class="icon">◯</div><span>ГАБАРИТЫ</span><span class="state">—</span></button>
      <div class="light-cell" data-l="stop"><div class="icon">◯</div><span>СТОП</span><span class="state">—</span></div>
      <div class="light-cell" data-l="stalk"><div class="icon">⇅</div><span>РЫЧАГ</span><span class="state">—</span></div>
      <div class="lights-note" data-note></div>
    `;
    this.$ = (k) => this.container.querySelector(`[data-l="${k}"]`);
    this.$note = this.container.querySelector('[data-note]');
    this.$('head').addEventListener('click', () => this._send({ head: !(this.state && this.state.head) }));
    this.container.querySelectorAll('[data-mode]').forEach((b) =>
      b.addEventListener('click', () => this._send({ head: true, mode: b.dataset.mode })));
    for (const t of ['left', 'right', 'hazard']) {
      this.$(t).addEventListener('click', () => this._send({ turn: this.state && this.state.turn === t ? 'off' : t }));
    }
    this.$('park').addEventListener('click', () => this._send({ park: !(this.state && this.state.park) }));
  }

  _send(fields) {
    if (this.state) this.protocol.lights(fields);
  }

  _cell(key, on, text, cls) {
    const c = this.$(key);
    c.classList.toggle('on', !!on);
    if (cls) c.classList.toggle(cls, !!on);
    c.querySelector('.icon').textContent = key === 'left' ? '◀' : key === 'right' ? '▶' : key === 'hazard' ? '⚠'
                                         : key === 'stalk' ? '⇅' : (on ? '◉' : '◯');
    c.querySelector('.state').textContent = text;
  }

  render() {
    const s = this.state;
    const live = !!s;
    this.container.querySelectorAll('button').forEach((b) => { b.disabled = !live; });
    if (!live) {
      for (const k of ['head', 'left', 'right', 'hazard', 'park', 'stop', 'stalk']) this._cell(k, false, '—');
      this.container.querySelectorAll('[data-mode]').forEach((b) => b.classList.remove('on'));
      this.$note.textContent = this.seen ? 'нет связи с ESP32' : 'свет — только с ESP32 (ADR-0049)';
      return;
    }
    const headText = s.test ? 'ПОДБОР' : s.head ? (HEAD_NAMES[s.mode] || s.mode) + (s.busy ? '…' : '') : 'ВЫКЛ';
    this._cell('head', s.head || s.test, headText);
    this.container.querySelectorAll('[data-mode]').forEach((b) => b.classList.toggle('on', s.head && s.mode === b.dataset.mode));
    this._cell('left', s.turn === 'left', s.turn === 'left' ? 'ВКЛ' : 'ВЫКЛ', 'turn-on');
    this._cell('right', s.turn === 'right', s.turn === 'right' ? 'ВКЛ' : 'ВЫКЛ', 'turn-on');
    this._cell('hazard', s.turn === 'hazard', s.turn === 'hazard' ? 'ВКЛ' : 'ВЫКЛ', 'turn-on');
    this._cell('park', s.parkLit, s.parkLit ? (s.park ? 'ВКЛ' : 'С ФАРОЙ') : 'ВЫКЛ');
    this._cell('stop', s.stop, s.stop ? STOP_WHY[s.stopWhy] || 'ГОРИТ' : 'ВЫКЛ', 'brake-on');
    const pos = !s.stalkKnown ? (s.inputsOk ? '…' : 'НЕТ ВХОДОВ')
              : s.stalkError ? 'ОШИБКА'
              : STALK_NAMES.filter((_, i) => (s.stalk >> i) & 1).join(' ') || 'середина';
    this._cell('stalk', s.stalkKnown && s.stalk, pos);
    this.$note.innerHTML = '';
    const a = document.createElement('a');
    a.href = '/lights.html';
    a.textContent = 'настройка света →';
    this.$note.append(a);
  }

  destroy() {}
}


export class CommStatsWidget {
  constructor(container, store) {
    this.container = container;
    this.store = store;
    this.rxCount = 0;
    this.lastRxSec = Math.floor(Date.now() / 1000);
    this.rxRate = 0;

    this._build();
    this._unsubscribe = store.subscribe((s) => {
      // Считаем приёмы для оценки rate
      this.rxCount++;
      const sec = Math.floor(Date.now() / 1000);
      if (sec !== this.lastRxSec) {
        this.rxRate = this.rxCount;
        this.rxCount = 0;
        this.lastRxSec = sec;
      }
      this.render();
    });
  }

  _build() {
    this.container.innerHTML = `
      <div class="stat-row"><span class="key">RX rate</span><span class="val" data-rx>0 / s</span></div>
      <div class="stat-row"><span class="key">CRC errors</span><span class="val" data-crc>0</span></div>
      <div class="stat-row"><span class="key">Connection</span><span class="val" data-conn>—</span></div>
      <div class="stat-row"><span class="key">Baud</span><span class="val" data-baud>—</span></div>
    `;
    this.$baud = this.container.querySelector('[data-baud]');
    this.$rx = this.container.querySelector('[data-rx]');
    this.$crc = this.container.querySelector('[data-crc]');
    this.$conn = this.container.querySelector('[data-conn]');
  }

  render() {
    const s = this.store.get();
    this.$rx.textContent = `${this.rxRate} / s`;
    this.$crc.textContent = s.stats.crcErr;
    this.$conn.textContent = s.connection.connected ? 'online' : 'offline';
    this.$conn.style.color = s.connection.connected ? 'var(--accent-success)' : 'var(--accent-danger)';
    // Скорость сообщает мост; константа в разметке когда-то показывала 9600
    // при прошивке на 250000 (AUDIT W-5)
    this.$baud.textContent = s.connection.baud ?? '—';
  }

  destroy() { this._unsubscribe?.(); }
}
