/**
 * joystick.js — джойстик на экране телефона (решение владельца 11.12.2026)
 *
 * Вверх — газ пропорционально отклонению, до предела газа; вниз — тормоз
 * пропорционально; влево-вправо — пока ничего: руль с мотором появится,
 * когда у руля будет датчик положения. Отпустили палец — ручка в центр,
 * газ и тормоз сразу ноль. Правила повтора — drive_input.js.
 */
import { axisToPedals, loadGasCap, PedalSender } from '../drive_input.js';
import { LEVER_NAMES } from '../protocol.js';

export class JoystickWidget {
  constructor(container, protocol, store) {
    this.container = container;
    this.store = store;
    this.sender = new PedalSender(protocol);
    this.pointerId = null;
    this._build();
    this._wire();
    this._unsubscribe = store.subscribe(() => this._renderLever());
    this._renderLever();
  }

  _build() {
    this.container.innerHTML = `
      <div class="joy-pad" data-pad>
        <div class="joy-zone joy-gas">ГАЗ</div>
        <div class="joy-zone joy-brake">ТОРМОЗ</div>
        <div class="joy-knob" data-knob></div>
      </div>
      <div class="joy-info mono">
        <span>газ <b data-gas>0</b></span>
        <span>тормоз <b data-brake>0</b></span>
        <span data-lever>рычаг —</span>
      </div>
    `;
    this.$pad = this.container.querySelector('[data-pad]');
    this.$knob = this.container.querySelector('[data-knob]');
    this.$gas = this.container.querySelector('[data-gas]');
    this.$brake = this.container.querySelector('[data-brake]');
    this.$lever = this.container.querySelector('[data-lever]');
  }

  _wire() {
    this.$pad.addEventListener('pointerdown', (e) => {
      if (e.button !== 0 || this.pointerId !== null) return;   // основная кнопка или палец, один
      this.pointerId = e.pointerId;
      try { this.$pad.setPointerCapture(e.pointerId); } catch (_) { /* без захвата */ }
      this._move(e);
    });
    this.$pad.addEventListener('pointermove', (e) => {
      if (e.pointerId !== this.pointerId) return;
      // Кнопка отпущена там, где страница не слышит, — отпускание
      if (e.pointerType === 'mouse' && (e.buttons & 1) === 0) { this._release(); return; }
      this._move(e);
    });
    const release = (e) => { if (e.pointerId === this.pointerId) this._release(); };
    this.$pad.addEventListener('pointerup', release);
    this.$pad.addEventListener('pointercancel', release);
    this.$pad.addEventListener('lostpointercapture', release);
    window.addEventListener('blur', () => this._release());
    document.addEventListener('visibilitychange', () => {
      if (document.visibilityState !== 'visible') this._release();
    });
  }

  _move(e) {
    const r = this.$pad.getBoundingClientRect();
    const radius = r.width / 2;
    let dx = e.clientX - (r.left + radius);
    let dy = e.clientY - (r.top + r.height / 2);
    const d = Math.hypot(dx, dy);
    if (d > radius) { dx = dx * radius / d; dy = dy * radius / d; }
    this.$knob.style.transform = `translate(${dx}px, ${dy}px)`;
    const p = axisToPedals(-dy / radius, loadGasCap());
    this.sender.set(p.gas, p.brake);
    this._show(p.gas, p.brake);
  }

  _release() {
    this.pointerId = null;
    this.$knob.style.transform = 'translate(0px, 0px)';
    this.sender.zero();
    this._show(0, 0);
  }

  _show(gas, brake) {
    this.$gas.textContent = String(gas);
    this.$brake.textContent = String(brake);
  }

  _renderLever() {
    const t = this.store.getTelemetry();
    const name = t.fresh ? (LEVER_NAMES[t.lever] ?? '?') : '—';
    this.$lever.textContent = `рычаг ${name}` + (t.fresh && t.lever === 1 ? ' — газ везёт НАЗАД' : '');
    this.$lever.classList.toggle('joy-reverse', t.fresh && t.lever === 1);
  }

  destroy() { this._release(); this._unsubscribe?.(); }
}
