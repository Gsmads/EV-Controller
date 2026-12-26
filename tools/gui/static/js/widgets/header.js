/**
 * header.js — верхняя строка статуса (порт, uptime, PWM-частота, ошибки)
 */
import { FAULT_BITS } from '../protocol.js';

export class HeaderWidget {
  constructor(container, store, protocol) {
    this.container = container;
    this.store = store;
    this.protocol = protocol;
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
  }

  _build() {
    this.container.innerHTML = `
      <div class="brand">
        <div class="brand-mark"></div>
        EV CONTROL ROOM
      </div>
      <nav class="tabs">
        <button class="tab active" data-view="dashboard">Панель</button>
        <button class="tab" data-view="settings">Настройки</button>
      </nav>
      <nav class="tabs esp-links" data-esp-links hidden>
        <a class="tab" href="/wifi" title="Сети WiFi, пароль точки доступа, PIN и доверенные устройства">WiFi и PIN</a>
        <a class="tab" href="/lights" title="Входы и реле света, подбор фонаря">Свет</a>
        <a class="tab" href="/update" title="Обновление прошивки ESP32 по WiFi">Обновление</a>
      </nav>
      <div class="status-cluster">
        <span class="status-port">
          <span class="status-dot" data-conn-dot></span>
          <span class="label">PORT</span>
          <span class="value mono" data-port>—</span>
        </span>
        <span><span class="label">UPTIME</span><span class="value mono" data-uptime>00:00:00</span></span>
        <span><span class="label">PWM</span><span class="value mono" data-freq>— Hz</span></span>
        <span class="control-badge" data-control>
          <span class="label">УПРАВЛЕНИЕ</span><span class="value" data-control-text>—</span>
          <button class="tab" data-take-control hidden>Взять управление</button>
        </span>
        <span class="faults-badge" data-faults>FAULTS · <span class="mono" data-faults-count>нет</span></span>
      </div>
    `;
    this.$dot       = this.container.querySelector('[data-conn-dot]');
    this.$port      = this.container.querySelector('[data-port]');
    this.$uptime    = this.container.querySelector('[data-uptime]');
    this.$freq      = this.container.querySelector('[data-freq]');
    this.$faults    = this.container.querySelector('[data-faults]');
    this.$faultsCnt = this.container.querySelector('[data-faults-count]');
    this.$control   = this.container.querySelector('[data-control]');
    this.$controlTx = this.container.querySelector('[data-control-text]');
    this.$take      = this.container.querySelector('[data-take-control]');
    this.$settings  = this.container.querySelector('[data-view="settings"]');
    this.$take.addEventListener('click', () => this.protocol?.takeControl());
    this._probeEsp32();
    // Вкладки: панель управления и настройки. E-STOP и педали внизу
    // видны на обеих (ADR-0042).
    this.container.querySelectorAll('[data-view]').forEach(btn => {
      btn.addEventListener('click', () => {
        const view = btn.dataset.view;
        document.body.dataset.view = view;
        this.container.querySelectorAll('[data-view]').forEach(b =>
          b.classList.toggle('active', b === btn));
        window.dispatchEvent(new CustomEvent('view', { detail: view }));
      });
    });
  }

  /**
   * Страницы самой ESP32 (WiFi и PIN, свет, обновление) есть только у неё:
   * мост на компьютере их не раздаёт. Есть ли они, говорит /api/wifi — у
   * ESP32 это JSON, у моста 404. Без этих ссылок до страниц ESP32 можно было
   * добраться, только зная адрес (проверка на столе 19.12.2026).
   */
  _probeEsp32() {
    const links = this.container.querySelector('[data-esp-links]');
    fetch('/api/wifi', { cache: 'no-store' })
      .then(r => { links.hidden = !(r.ok && (r.headers.get('content-type') || '').includes('json')); })
      .catch(() => { links.hidden = true; });
  }

  /**
   * Кто управляет машиной (ADR-0041). Педали, стенд, снятие E-STOP и запись
   * настроек принимаются только от одной вкладки; E-STOP — от любой.
   */
  _renderControl(s) {
    const { you, held } = s.control;
    const text = !s.connection.connected ? '—'
               : you  ? 'эта вкладка'
               : held ? 'другая вкладка'
               :        'свободно';
    this.$controlTx.textContent = text;
    this.$control.classList.toggle('mine', s.connection.connected && you);
    this.$control.classList.toggle('other', s.connection.connected && held && !you);
    this.$take.hidden = !(s.connection.connected && held && !you);
  }

  render() {
    const s = this.store.get();
    const c = s.connection;
    const t = s.telemetry;

    // Настройки, которые пропадут при выключении питания, видны и с панели
    this.$settings.classList.toggle('unsaved', s.settingsUnsaved);
    this.$settings.title = s.settingsUnsaved ? 'Есть настройки, не сохранённые в EEPROM' : '';

    this.$dot.classList.toggle('disconnected', !c.connected);
    this._renderControl(s);
    this.$port.textContent = c.port || '—';

    const secs = Math.floor(t.uptimeMs / 1000);
    const h = String(Math.floor(secs / 3600)).padStart(2, '0');
    const m = String(Math.floor(secs / 60) % 60).padStart(2, '0');
    const sec = String(secs % 60).padStart(2, '0');
    this.$uptime.textContent = `${h}:${m}:${sec}`;

    this.$freq.textContent = t.pwmFreqHz ? `${t.pwmFreqHz} Hz` : '— Hz';

    // Нет свежей телеметрии — неизвестно, а не «нет ошибок»
    if (!t.fresh) {
      this.$faultsCnt.textContent = '—';
      this.$faults.classList.remove('has-faults');
      return;
    }

    // Имена активных битов, а не их число: «E-STOP» понятнее, чем «1»
    const names = FAULT_BITS.filter(f => t.faults & f.bit).map(f => f.name);
    const known = FAULT_BITS.reduce((m, f) => m | f.bit, 0);
    if (t.faults & ~known) names.push(`0x${(t.faults & ~known).toString(16)}`);
    this.$faultsCnt.textContent = names.length ? names.join(' · ') : 'нет';
    this.$faults.classList.toggle('has-faults', names.length > 0);
  }

  destroy() { this._unsubscribe?.(); }
}
