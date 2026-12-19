/**
 * drive.js — страница вождения с телефона (решение владельца 11.12.2026)
 *
 * Джойстик, E-STOP с разрешением запуска, предел газа, скорость, рычаг и
 * кто управляет. Связь, протокол и состояние — те же, что у полного пульта
 * (core.js); стрелки клавиатуры работают и здесь.
 */
import { createCore } from './core.js';
import { EStopWidget } from './widgets/estop.js';
import { JoystickWidget } from './widgets/joystick.js';
import { KeyboardDrive, GAS_CAPS, loadGasCap, saveGasCap } from './drive_input.js';
import { LEVER_NAMES, speedKnown } from './protocol.js';

const { store, transport, protocol } = createCore();
const region = (name) => document.querySelector(`[data-region="${name}"]`);

// E-STOP — первым и без зависимостей (AUDIT W-7)
try {
  new EStopWidget(region('estop'), protocol, transport, store);
} catch (e) {
  region('estop').textContent = 'E-STOP: недоступно (' + e.message + ')';
}
new KeyboardDrive({ protocol, onEstop: () => document.querySelector('[data-estop]')?.click() });
new JoystickWidget(region('joystick'), protocol, store);

// Предел газа: свой у браузера, общий для джойстика и клавиатуры
const cap = region('cap');
cap.innerHTML = '<span>предел газа</span>' +
  GAS_CAPS.map((v) => `<button data-cap="${v}">${v}%</button>`).join('');
const renderCap = () => cap.querySelectorAll('[data-cap]').forEach((b) =>
  b.classList.toggle('on', Number(b.dataset.cap) === loadGasCap()));
cap.querySelectorAll('[data-cap]').forEach((b) => b.addEventListener('click', () => {
  saveGasCap(Number(b.dataset.cap));
  renderCap();
}));
renderCap();

// Строка состояния: связь, кто управляет, рычаг, скорость
const top = region('drive-status');
top.innerHTML = `
  <span class="drive-conn" data-conn>нет связи</span>
  <span data-ctl></span>
  <button class="drive-take" data-take hidden>Взять управление</button>
  <span class="drive-lever" data-lever>—</span>
  <span class="drive-speed mono"><b data-speed>—</b> км/ч</span>
`;
const $ = (s) => top.querySelector(s);
$('[data-take]').addEventListener('click', () => protocol.takeControl());

function render() {
  const s = store.get();
  const t = s.telemetry;
  const live = s.connection.connected && !s.connection.error;
  $('[data-conn]').textContent = live ? 'на связи' : (s.connection.error ? 'ошибка связи' : 'нет связи');
  $('[data-conn]').classList.toggle('ok', live);
  const you = s.control.you, held = s.control.held;
  $('[data-ctl]').textContent = you ? 'управляете вы' : held ? 'управляет другая вкладка' : 'управление свободно';
  $('[data-take]').hidden = you || !held;
  $('[data-lever]').textContent = t.fresh ? (LEVER_NAMES[t.lever] ?? '?') : '—';
  $('[data-lever]').classList.toggle('reverse', t.fresh && t.lever === 1);
  $('[data-speed]').textContent = speedKnown(t) ? (t.speedKmhX10 / 10).toFixed(1) : '—';   // AUDIT W-13
}
store.subscribe(render);
render();
