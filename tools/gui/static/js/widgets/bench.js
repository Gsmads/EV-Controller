/**
 * bench.js — режим стенда: биты 74HC595 вручную (ADR-0028)
 *
 * Для прозвонки раскладки битов (HARDWARE_BRINGUP A-2, AUDIT H-6) и замера
 * M1: выставить STOP/BRAKE/DIR руками и посмотреть уровни на плате.
 * Контроллер принимает команду только под защёлкнутым E-STOP и на стоянке,
 * а первый же такт езды режим снимает. Подписи — раскладка по листу
 * Isol_IN_OUT (cfg_board.h); если права блок-схема, подписи неверны —
 * это и выясняет прозвонка.
 */

const FAULT_ESTOP = 0x0001;
const FAULT_BENCH = 0x0004;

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
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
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
      <div class="bench-warn">Снятый ~STOP 595 держит и через сброс MCU.
        На нынешней плате сброс — это полный газ (AUDIT H-1): колёса
        вывешены, мост во время замера не переподключать.</div>
    `;
    this.$boxes = [...this.container.querySelectorAll('[data-q]')];
    this.$apply = this.container.querySelector('[data-bench-apply]');
    this.$off = this.container.querySelector('[data-bench-off]');
    this.$hint = this.container.querySelector('[data-bench-hint]');
    this.$apply.addEventListener('click', () => {
      const bits = this.$boxes.reduce((m, el) => el.checked ? m | (1 << +el.dataset.q) : m, 0);
      this.protocol.benchOutputs(bits);
    });
    this.$off.addEventListener('click', () => this.protocol.benchOutputs(null));
  }

  render() {
    const f = this.store.getTelemetry().faults;
    const estop = (f & FAULT_ESTOP) !== 0;
    this.$apply.disabled = !estop;
    this.$hint.textContent = !estop ? 'Доступно только под E-STOP, на стоянке'
                           : (f & FAULT_BENCH) ? 'Стенд включён: биты на выходах 595'
                           : 'Стенд выключен';
  }

  destroy() { this._unsubscribe?.(); }
}
