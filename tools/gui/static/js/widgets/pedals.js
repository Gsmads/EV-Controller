/**
 * pedals.js — слайдеры виртуальных педалей (UART-override)
 *
 * Ключевое поведение: при отпускании ползунка он плавно возвращается к нулю
 * в течение DECAY_MS, отправляя команды на контроллер по пути.
 * Это даёт ощущение настоящей педали и не создаёт рывков мотора.
 *
 * Команды отправляются не чаще THROTTLE_MS, в том числе при возврате к нулю.
 * Раньше возврат слал команду на каждом кадре анимации; на мониторе 144 Гц
 * два ползунка переполняли кольцо приёма контроллера (AUDIT S-14).
 *
 * Пока человек держит ползунок, значение повторяется раз в KEEPALIVE_MS.
 * Сторож svc_pedals сбрасывает виртуальную педаль, если команды не приходят
 * uart_pedal_timeout_ms (200 мс), — и раньше удерживаемый, но неподвижный
 * ползунок терял педаль через 200 мс (AUDIT W-6). Отпустил ползунок —
 * повтор прекращается, педаль плавно возвращается к нулю.
 */

const DECAY_MS     = 300;  // длительность плавного возврата к 0
const THROTTLE_MS  = 50;   // отправлять команду не чаще
const KEEPALIVE_MS = 100;  // повтор удерживаемого значения (вдвое чаще сторожа)

export class PedalSliderWidget {
  /**
   * @param {Object} options
   * @param {HTMLElement} options.container  Корневой элемент со слайдером
   * @param {Object}      options.protocol   Protocol instance
   * @param {Object}      options.store      Store instance
   * @param {String}      options.kind       'gas' или 'brake'
   */
  constructor({ container, protocol, store, kind }) {
    this.container = container;
    this.protocol = protocol;
    this.store = store;
    this.kind = kind;
    this.lastSendMs = 0;
    this.decayHandle = null;
    this.held = false;          // указатель нажат на ползунке
    this.keepaliveTimer = null;
    this._build();
    this._wireEvents();
    this._unsubscribe = store.subscribe(() => this.renderTelemetry());
  }

  _build() {
    const label = this.kind.toUpperCase();
    this.container.innerHTML = `
      <div class="slider-row ${this.kind}">
        <span class="slider-label">${label}</span>
        <div class="slider">
          <div class="slider-track">
            <div class="slider-fill" data-fill></div>
            <div class="slider-thumb" data-thumb></div>
          </div>
          <input type="range" min="0" max="1023" value="0" data-input>
        </div>
        <div class="slider-value">
          <span data-value class="mono">0000</span>
          <span class="max">/1023</span>
        </div>
      </div>
      <div class="slider-sources mono" data-sources>
        <span class="src-tag physical">PHYS <span data-phys>0</span></span>
        <span class="src-tag uart">UART <span data-uart>0</span></span>
        <span class="src-tag effective">EFF <span data-eff>0</span></span>
      </div>
    `;
    this.$input = this.container.querySelector('[data-input]');
    this.$fill  = this.container.querySelector('[data-fill]');
    this.$thumb = this.container.querySelector('[data-thumb]');
    this.$value = this.container.querySelector('[data-value]');
    this.$phys  = this.container.querySelector('[data-phys]');
    this.$uart  = this.container.querySelector('[data-uart]');
    this.$eff   = this.container.querySelector('[data-eff]');
  }

  _wireEvents() {
    this.$input.addEventListener('input', () => {
      this._cancelDecay();
      const v = parseInt(this.$input.value);
      this._setLocal(v);
      this._sendThrottled(v);
    });

    // Держит ли человек ползунок. Отпускание ловится на window: палец или
    // мышь могли уйти с элемента, а педаль всё равно обязана вернуться.
    this.$input.addEventListener('pointerdown', () => {
      this.held = true;
      this._startKeepalive();
      const release = () => {
        window.removeEventListener('pointerup', release);
        window.removeEventListener('pointercancel', release);
        this.held = false;
        this._stopKeepalive();
        this._startDecay();
      };
      window.addEventListener('pointerup', release);
      window.addEventListener('pointercancel', release);
    });

    // Значение, выставленное с клавиатуры, никто не держит: оно тоже
    // возвращается к нулю, иначе интерфейс показывал бы педаль, которую
    // сторож контроллера уже сбросил.
    this.$input.addEventListener('keyup', () => {
      if (!this.held) this._startDecay();
    });
  }

  _startKeepalive() {
    this._stopKeepalive();
    this.keepaliveTimer = setInterval(() => {
      const v = parseInt(this.$input.value);
      if (this.held && v > 0) this._send(v);
    }, KEEPALIVE_MS);
  }

  _stopKeepalive() {
    if (this.keepaliveTimer) {
      clearInterval(this.keepaliveTimer);
      this.keepaliveTimer = null;
    }
  }

  /**
   * Плавное возвращение к нулю с отправкой команд по пути.
   * После завершения отправляется releaseControl как финализатор.
   */
  _startDecay() {
    const start = parseInt(this.$input.value);
    if (start === 0) return;

    this._cancelDecay();
    const startTime = performance.now();

    const step = () => {
      const elapsed = performance.now() - startTime;
      const t = Math.min(1, elapsed / DECAY_MS);
      // Ease-out квадратичная
      const ease = 1 - (1 - t) * (1 - t);
      const v = Math.round(start * (1 - ease));

      this._setLocal(v);
      this._sendThrottled(v);        // не чаще THROTTLE_MS

      if (t < 1) {
        this.decayHandle = requestAnimationFrame(step);
      } else {
        this.decayHandle = null;
        // Финальный 0
        this._setLocal(0);
        this._send(0);
      }
    };
    this.decayHandle = requestAnimationFrame(step);
  }

  _cancelDecay() {
    if (this.decayHandle) {
      cancelAnimationFrame(this.decayHandle);
      this.decayHandle = null;
    }
  }

  _setLocal(v) {
    this.$input.value = v;
    const pct = (v / 1023) * 100;
    this.$fill.style.width = pct + '%';
    this.$thumb.style.left = pct + '%';
    this.$value.textContent = String(v).padStart(4, '0');
  }

  _sendThrottled(v) {
    const now = performance.now();
    if ((now - this.lastSendMs) < THROTTLE_MS) return;
    this._send(v);
  }

  _send(v) {
    this.lastSendMs = performance.now();
    if (this.kind === 'gas')   this.protocol.setGasVirtual(v);
    if (this.kind === 'brake') this.protocol.setBrakeVirtual(v);
  }

  /** Обновить индикаторы physical/uart/effective из телеметрии */
  renderTelemetry() {
    const t = this.store.getTelemetry();
    if (this.kind === 'gas') {
      this.$phys.textContent = t.gasPhysical;
      this.$uart.textContent = t.gasUart;
      this.$eff.textContent  = t.gasEffective;
    } else {
      this.$phys.textContent = t.brakePhysical;
      this.$uart.textContent = t.brakeUart;
      this.$eff.textContent  = t.brakeEffective;
    }
  }

  destroy() {
    this._cancelDecay();
    this._stopKeepalive();
    this._unsubscribe?.();
  }
}
