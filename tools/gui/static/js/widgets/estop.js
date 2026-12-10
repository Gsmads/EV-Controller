/**
 * estop.js — кнопка экстренной остановки и возврат управления педалям
 *
 * E-STOP повторяется, пока контроллер его не подтвердит: ACK на команду
 * 0x04 или защёлка в двух свежих пакетах телеметрии. Один кадр может
 * потеряться в линии (AUDIT S-14), а мост может переоткрывать порт
 * несколько секунд. Раньше повтор сдавался через 2 с и после возврата
 * связи E-STOP так и не доходил (ревью PR #38). Теперь повтор не
 * сдаётся: первые 2 с — раз в 100 мс, дальше раз в 500 мс, и сразу же —
 * при восстановлении связи. Кнопка показывает, дошла ли команда.
 *
 * Виджет не зависит ни от Chart.js, ни от других виджетов и создаётся
 * первым (AUDIT W-7): если что-то ниже не загрузится, E-STOP останется.
 */

const CMD_EMERGENCY_STOP = 0x04;
const CMD_ESTOP_RELEASE  = 0x06;
const CMD_UNLOCK         = 0x08;
const CMD_LOCK           = 0x09;
const SAFETY_START_LOCK  = 3;      // супервизор: запуск не разрешён (ADR-0048)
const FAULT_ESTOP = 0x0001;
const RETRY_FAST_MS = 100;   // первые FAST_TRIES повторов
const FAST_TRIES    = 20;    // 2 с
const RETRY_SLOW_MS = 500;   // дальше — пока не подтвердят
const TELEM_CONFIRM = 2;     // столько свежих пакетов с защёлкой = подтверждение
const NACK_SHOW_MS  = 4000;  // сколько держать на виду отказ снятия

export class EStopWidget {
  constructor(container, protocol, transport, store) {
    this.container = container;
    this.protocol = protocol;
    this.store = store;
    this.pedalWidgets = [];     // подключаются позже, см. attachPedals()
    this.retryTimer = null;
    this.pending = false;       // E-STOP нажат и ещё не подтверждён
    this.tries = 0;
    this.telemSeen = 0;         // свежих пакетов с защёлкой после нажатия
    this.lastUptime = null;
    this.unlatchAt = 0;         // когда человек последний раз нажал «Снять»
    this.lockAt = 0;            // когда последний раз нажали «Разрешить/Запретить запуск»
    this._build();
    transport.addEventListener('message', (e) => {
      const m = e.detail;
      if (m.type === 'ack' && m.cmd === CMD_EMERGENCY_STOP) this._confirmed('подтверждено контроллером');
      if (m.type === 'telemetry') this._onTelemetry(m);
      if (m.type === 'status' && m.state === 'connected' && this.pending) this._fire();
    });
    // Связь вернулась — неподтверждённый E-STOP уходит сразу, не дожидаясь
    // следующего повтора.
    transport.addEventListener('connection', (e) => {
      if (e.detail.connected && this.pending) this._fire();
    });
    // Защёлка видна из телеметрии: снять её можно только отдельной кнопкой
    // и только при отпущенном газе (ADR-0029). Контроллер откажет иначе,
    // и отказ показывается здесь же, под кнопкой: молча проигнорированное
    // нажатие выглядит как сломанный интерфейс (CLAUDE.md §7).
    this._unsubscribe = store?.subscribe(() => this._renderLatch());
  }

  /**
   * Защёлка в телеметрии — тоже подтверждение, если пакеты свежие: время
   * работы контроллера растёт. Один старый пакет, который мост повторяет
   * новому клиенту, подтверждением не считается.
   */
  _onTelemetry(t) {
    if (!this.pending) return;
    const fresh = this.lastUptime !== null && t.uptimeMs > this.lastUptime;
    this.lastUptime = t.uptimeMs;
    if ((t.faults & FAULT_ESTOP) && fresh) {
      if (++this.telemSeen >= TELEM_CONFIRM) this._confirmed('защёлка видна в телеметрии');
    } else {
      this.telemSeen = 0;
    }
  }

  _renderLatch() {
    const latched = (this.store.getTelemetry().faults & FAULT_ESTOP) !== 0;
    this.$unlatch.disabled = !latched;
    this.$unlatch.classList.toggle('latched', latched);
    // Отказ снятия держится на виду, иначе следующий пакет телеметрии
    // (10 Гц) тут же заменил бы его надписью «защёлкнут».
    const n = this.store.getUi()?.lastNack;
    const refused = n && n.cmd === CMD_ESTOP_RELEASE && n.at >= this.unlatchAt &&
                    (Date.now() - n.at) < NACK_SHOW_MS;
    if (latched && refused) this._status(`Отказ: ${n.text}`, 'failed');
    else if (latched && !this.pending) this._status('E-STOP защёлкнут', 'confirmed');
    if (!latched && this.wasLatched) this._status('E-STOP снят', 'pending');
    this.wasLatched = latched;

    // Разрешение запуска (ADR-0048): одна кнопка, надпись — по состоянию
    // супервизора из телеметрии, а не по тому, что нажимали.
    const startLocked = this.store.getTelemetry().safetyState === SAFETY_START_LOCK;
    this.$startLock.textContent = startLocked ? 'РАЗРЕШИТЬ ЗАПУСК' : 'ЗАПРЕТИТЬ ЗАПУСК';
    this.$startLock.classList.toggle('latched', startLocked);
    const lockRefused = n && (n.cmd === CMD_UNLOCK || n.cmd === CMD_LOCK) &&
                        n.at >= this.lockAt && (Date.now() - n.at) < NACK_SHOW_MS;
    if (!latched && lockRefused) this._status(`Отказ: ${n.text}`, 'failed');
    else if (!latched && startLocked && !this.pending) this._status('Запуск не разрешён', 'pending');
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
        <button class="btn-unlatch" data-startlock>ЗАПРЕТИТЬ ЗАПУСК</button>
      </div>
    `;
    this.$status = this.container.querySelector('[data-estop-status]');
    this.$unlatch = this.container.querySelector('[data-unlatch]');
    this.$unlatch.addEventListener('click', () => {
      // Человек снимает защёлку сам: недоставленный повтор не должен
      // защёлкнуть её снова сразу после снятия.
      this._stopRetry();
      this.pending = false;
      this.unlatchAt = Date.now();
      this.protocol.releaseEstop();
    });

    this.$startLock = this.container.querySelector('[data-startlock]');
    this.$startLock.addEventListener('click', () => {
      this.lockAt = Date.now();
      if (this.store.getTelemetry().safetyState === SAFETY_START_LOCK) this.protocol.unlock();
      else this.protocol.lock();
    });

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
    this.pending = true;
    this.tries = 0;
    this.telemSeen = 0;
    this.lastUptime = null;
    this._status('отправлено…', 'pending');
    this._fire();
  }

  /** Отправить E-STOP и запланировать следующий повтор */
  _fire() {
    if (!this.pending) return;
    this._stopRetry();
    const sent = this.protocol.emergencyStop();
    this.tries++;
    if (sent === false) {
      this._status('нет связи с мостом — повторяю', 'failed');
    } else if (this.tries > FAST_TRIES) {
      this._status('НЕТ ПОДТВЕРЖДЕНИЯ — повторяю', 'failed');
    }
    const delay = this.tries < FAST_TRIES ? RETRY_FAST_MS : RETRY_SLOW_MS;
    this.retryTimer = setTimeout(() => this._fire(), delay);
  }

  _confirmed(text) {
    if (!this.pending) return;        // ACK на чужое нажатие или запоздалый
    this.pending = false;
    this._stopRetry();
    this._status(text, 'confirmed');
  }

  _stopRetry() {
    if (this.retryTimer) {
      clearTimeout(this.retryTimer);
      this.retryTimer = null;
    }
  }

  _status(text, kind) {
    this.$status.textContent = text;
    this.$status.dataset.kind = kind;
  }

  destroy() { this.pending = false; this._stopRetry(); this._unsubscribe?.(); }
}
