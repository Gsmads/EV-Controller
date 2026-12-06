/**
 * bench.js — режим стенда: биты 74HC595 вручную (ADR-0028)
 *
 * Для прозвонки раскладки битов (HARDWARE_BRINGUP A-2, AUDIT H-6) и замера
 * M1: выставить STOP/BRAKE/DIR руками и посмотреть уровни на плате.
 * Контроллер принимает команду только под защёлкнутым E-STOP и на стоянке,
 * а первый же такт езды режим снимает. Подписи — раскладка по листу
 * Isol_IN_OUT (cfg_board.h); если права блок-схема, подписи неверны —
 * это и выясняет прозвонка.
 *
 * Стенд — удерживаемая команда: виджет повторяет её раз в 100 мс, пока
 * вкладка видна, а контроллер без повтора гасит стенд через 0,3 с
 * (SVC_MOTOR_BENCH_TIMEOUT_MS). Снятый ~STOP не переживает закрытую
 * вкладку, упавший мост или забывчивость оператора.
 */

const FAULT_ESTOP = 0x0001;
const FAULT_BENCH = 0x0004;
const CMD_BENCH_OUTPUTS = 0x30;
const KEEPALIVE_MS = 100;

const BITS = [
  { q: 0, name: 'R_EN руля' },
  { q: 1, name: 'DIR прав.' },
  { q: 2, name: '~STOP прав.' },
  { q: 3, name: 'BRAKE прав.' },
  { q: 4, name: 'DIR лев.' },
  { q: 5, name: '~STOP лев.' },
  { q: 6, name: 'BRAKE лев.' },
  { q: 7, name: 'L_EN руля' },
];

export class BenchWidget {
  constructor(container, store, protocol) {
    this.container = container;
    this.store = store;
    this.protocol = protocol;
    this.bits = null;            // какие биты держим; null — стенд не нужен
    this.timer = null;
    this.note = '';              // почему стенд погашен
    this.nackSeen = store.getUi()?.lastNack?.at ?? 0;
    this._build();
    // Скрытую вкладку браузер будит раз в секунду: повтор всё равно
    // сорвётся, поэтому гасим стенд сами и говорим об этом.
    this._onVisibility = () => {
      if (document.visibilityState !== 'visible') this._stop('вкладка была скрыта — стенд погашен');
    };
    document.addEventListener('visibilitychange', this._onVisibility);
    this._unsubscribe = store.subscribe(() => this.render());
    this.render();
  }

  _start(bits) {
    this.bits = bits;
    this.note = '';
    clearInterval(this.timer);
    this.protocol.benchOutputs(bits);
    this.timer = setInterval(() => this.protocol.benchOutputs(this.bits), KEEPALIVE_MS);
    this.render();
  }

  _stop(note) {
    clearInterval(this.timer);
    this.timer = null;
    if (this.bits !== null) {
      this.bits = null;
      this.note = note || '';
    }
    this.render();
  }

  _build() {
    this.container.innerHTML = `
      <div class="bench-grid">
        ${BITS.map(b => `
          <label class="bench-bit"><input type="checkbox" data-q="${b.q}">
            <span class="mono">Q${b.q}</span> ${b.name}</label>`).join('')}
      </div>
      <div class="bench-actions">
        <button data-bench-apply>Выставить</button>
        <button data-bench-off>Выключить</button>
      </div>
      <div class="bench-hint" data-bench-hint></div>
      <div class="bench-warn">Стенд держится, пока эта вкладка открыта и видна:
        без повтора контроллер гасит его через 0,3 с. Но снятый ~STOP 595
        держит и через сброс MCU, а на нынешней плате сброс — полный газ
        (AUDIT H-1): колёса вывешены, мост во время замера не перезапускать,
        USB не выдёргивать, пока батарея подключена.</div>
    `;
    this.$boxes = [...this.container.querySelectorAll('[data-q]')];
    this.$apply = this.container.querySelector('[data-bench-apply]');
    this.$off = this.container.querySelector('[data-bench-off]');
    this.$hint = this.container.querySelector('[data-bench-hint]');
    this.$apply.addEventListener('click', () => {
      const bits = this.$boxes.reduce((m, el) => el.checked ? m | (1 << +el.dataset.q) : m, 0);
      this._start(bits);
    });
    this.$off.addEventListener('click', () => {
      this._stop('');
      this.protocol.benchOutputs(null);
    });
  }

  render() {
    const f = this.store.getTelemetry().faults;
    const estop = (f & FAULT_ESTOP) !== 0;

    // Отказ на команду стенда показываем и перестаём повторять: контроллер
    // объяснил, почему нет, а повтор ничего не изменит (CLAUDE.md §7).
    const n = this.store.getUi()?.lastNack;
    if (n && n.cmd === CMD_BENCH_OUTPUTS && n.at > this.nackSeen) {
      this.nackSeen = n.at;
      this._stop(`отказ: ${n.text}`);
      return;
    }
    if (!estop && this.bits !== null && this.wasEstop) {
      this.wasEstop = false;
      this._stop('E-STOP снят — стенд выключен');
      return;
    }
    this.wasEstop = estop;

    this.$apply.disabled = !estop;
    this.$off.disabled = this.bits === null && (f & FAULT_BENCH) === 0;
    this.$hint.textContent =
        !estop && this.bits === null ? (this.note || 'Доступно только под E-STOP, на стоянке')
      : this.bits !== null && (f & FAULT_BENCH) ? 'Стенд включён: биты на выходах 595, держится, пока вкладка видна'
      : this.bits !== null ? 'Включаю…'
      : (f & FAULT_BENCH) ? 'Стенд гаснет'
      : (this.note || 'Стенд выключен');
  }

  destroy() {
    this._stop('');
    document.removeEventListener('visibilitychange', this._onVisibility);
    this._unsubscribe?.();
  }
}
