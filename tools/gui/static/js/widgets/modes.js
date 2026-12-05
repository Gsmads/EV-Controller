/**
 * modes.js — кнопки выбора режима вождения
 *
 * Активная кнопка показывает режим из телеметрии, а не последний нажатый:
 * интерфейс показывает состояние контроллера, а не намерение (AUDIT §6).
 * Отказ контроллера (NACK) выводится под кнопками.
 */
import { DRIVE_MODE } from '../protocol.js';

const CMD_SET_MODE = 0x03;
const NACK_SHOW_MS = 4000;

const MODES = [
  { id: DRIVE_MODE.LOCKED,    label: 'LCK', name: 'LOCKED'    },
  { id: DRIVE_MODE.NEUTRAL,   label: 'NEU', name: 'NEUTRAL'   },
  { id: DRIVE_MODE.HANDBRAKE, label: 'HBR', name: 'HANDBRAKE' },
  { id: DRIVE_MODE.ECO,       label: 'ECO', name: 'ECO'       },
  { id: DRIVE_MODE.NORMAL,    label: 'NRM', name: 'NORMAL'    },
  { id: DRIVE_MODE.SPORT,     label: 'SPT', name: 'SPORT'     },
  { id: DRIVE_MODE.REVERSE,   label: 'REV', name: 'REVERSE'   },
  { id: DRIVE_MODE.PARENT,    label: 'PRT', name: 'PARENT'    },
];

export class ModesWidget {
  constructor(container, store, protocol) {
    this.container = container;
    this.store = store;
    this.protocol = protocol;
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
    this.render();
  }

  _build() {
    this.container.innerHTML = MODES.map(m => `
      <button class="mode-btn"
              data-mode-id="${m.id}" data-mode-name="${m.name}">
        ${m.label}
      </button>
    `).join('') + '<div class="mode-nack" data-mode-nack></div>';
    this.$nack = this.container.querySelector('[data-mode-nack]');

    this.container.addEventListener('click', (e) => {
      const btn = e.target.closest('.mode-btn');
      if (!btn) return;
      this.protocol.setMode(parseInt(btn.dataset.modeId));
    });
  }

  render() {
    const s = this.store.get();
    const mode = s.telemetry.driveMode;
    this.container.querySelectorAll('.mode-btn').forEach(b => {
      b.classList.toggle('active', parseInt(b.dataset.modeId) === mode);
    });
    const n = s.ui.lastNack;
    const fresh = n && n.cmd === CMD_SET_MODE && (Date.now() - n.at) < NACK_SHOW_MS;
    this.$nack.textContent = fresh ? `Отказ: ${n.text}` : '';
  }

  destroy() { this._unsubscribe?.(); }
}
