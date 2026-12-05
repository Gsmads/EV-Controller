/**
 * estop.js — кнопка экстренной остановки и возврат управления педалям
 *
 * E-STOP повторяется, пока контроллер не подтвердит его ACK: один кадр
 * может потеряться в линии (AUDIT S-14), а молча потерянный E-STOP хуже
 * любого другого. Кнопка показывает, дошла ли команда.
 *
 * Виджет не зависит ни от Chart.js, ни от других виджетов и создаётся
 * первым (AUDIT W-7): если что-то ниже не загрузится, E-STOP останется.
 */

const CMD_EMERGENCY_STOP = 0x04;
const FAULT_ESTOP = 0x0001;
const RETRY_MS  = 100;   // повтор, пока нет ACK
const MAX_TRIES = 20;    // 2 с; дальше — явное «нет подтверждения»

export class EStopWidget {
  constructor(container, protocol, transport, store) {
    this.container = container;
    this.protocol = protocol;
    this.store = store;
    this.pedalWidgets = [];     // подключаются позже, см. attachPedals()
    this.retryTimer = null;
    this.tries = 0;
    this._build();
    transport.addEventListener('message', (e) => {
      const m = e.detail;
      if (m.type === 'ack' && m.cmd === CMD_EMERGENCY_STOP) this._confirmed();
    });
    // Защёлка видна из телеметрии: снять её можно только отдельной кнопкой
    // и только при отпущенном газе (ADR-0029). Контроллер откажет иначе,
    // и отказ появится в журнале.
    this._unsubscribe = store?.subscribe(() => this._renderLatch());
  }

  _renderLatch() {
    const latched = (this.store.getTelemetry().faults & FAULT_ESTOP) !== 0;
    this.$unlatch.disabled = !latched;
    this.$unlatch.classList.toggle('latched', latched);
    if (latched && !this.retryTimer) this._status('E-STOP защёлкнут', 'confirmed');
    if (!latched && this.wasLatched) this._status('E-STOP снят', 'pending');
    this.wasLatched = latched;
  }

  /** Педали создаются после E-STOP; кнопка RELEASE сбрасывает их ползунки. */
  attachPedals(widgets) {
    this.pedalWidgets.push(...widgets);
  }

  _build() {
    this.container.innerHTML = `
      <button class="btn-release" data-release>RELEASE<br>TO PEDALS</button>
      <div class="estop-wrap">
        <button class="btn-estop" data-estop>
          <span class="estop-glow"></span>
          E·STOP
        </button>
        <div class="estop-status mono" data-estop-status></div>
        <button class="btn-unlatch" data-unlatch disabled>СНЯТЬ E-STOP</button>
      </div>
    `;
    this.$status = this.container.querySelector('[data-estop-status]');
    this.$unlatch = this.container.querySelector('[data-unlatch]');
    this.$unlatch.addEventListener('click', () => this.protocol.releaseEstop());

    this.container.querySelector('[data-release]').addEventListener('click', () => {
      this.protocol.releaseControl();
      for (const w of this.pedalWidgets) {
        w.$input.value = 0;
        w.$input.dispatchEvent(new Event('input'));
      }
    });

    this.container.querySelector('[data-estop]').addEventListener('click', () => this._press());
  }

  _press() {
    this._stopRetry();
    this.tries = 0;
    this._status('отправлено…', 'pending');
    const fire = () => {
      const sent = this.protocol.emergencyStop();
      this.tries++;
      if (sent === false) this._status('нет связи с мостом — повторяю', 'failed');
      if (this.tries >= MAX_TRIES) {
        this._stopRetry();
        this._status('НЕТ ПОДТВЕРЖДЕНИЯ', 'failed');
      }
    };
    fire();
    this.retryTimer = setInterval(fire, RETRY_MS);
  }

  _confirmed() {
    if (!this.retryTimer) return;     // ACK на чужое нажатие или запоздалый
    this._stopRetry();
    this._status('подтверждено контроллером', 'confirmed');
  }

  _stopRetry() {
    if (this.retryTimer) {
      clearInterval(this.retryTimer);
      this.retryTimer = null;
    }
  }

  _status(text, kind) {
    this.$status.textContent = text;
    this.$status.dataset.kind = kind;
  }

  destroy() { this._stopRetry(); this._unsubscribe?.(); }
}
