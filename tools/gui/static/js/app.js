/**
 * app.js — точка входа: собирает виджеты, подключает транспорт к store
 */
import { Transport } from './transport.js';
import { Protocol, describeNack, saveStartToken } from './protocol.js';
import { Store }     from './store.js';

import { HeaderWidget }       from './widgets/header.js';
import { GaugeWidget }        from './widgets/gauge.js';
import { BatteryWidget }      from './widgets/battery.js';
import { ChartsWidget }       from './widgets/charts.js';
import { PedalSliderWidget }  from './widgets/pedals.js';
import { ModesWidget }        from './widgets/modes.js';
import { EStopWidget }        from './widgets/estop.js';
import { BenchWidget }        from './widgets/bench.js';
import { DiagWidget }         from './widgets/diag.js';
import { SettingsWidget }     from './widgets/settings.js';
import {
  SourceIndicatorWidget,
  ExternalInputsWidget,
  LightsWidget,
  CommStatsWidget,
} from './widgets/panels.js';

const WS_URL = `ws://${location.hostname || 'localhost'}:8765`;

// ============== Core ==============

const store     = new Store();
const transport = new Transport(WS_URL);
const protocol  = new Protocol(transport);

// ============== Transport → Store ==============

// Свежесть телеметрии: кадр не старше TELEMETRY_STALE_MS, связь с мостом
// есть, мост не сообщает об ошибке. Иначе последний кадр — история, и
// виджеты v4 показывают «—», а не прежнее состояние как живое (ревью v4).
const TELEMETRY_STALE_MS = 1000;
let lastTelemetryAt = 0;
const markStale = () => {
  if (store.getTelemetry().fresh) store.update({ telemetry: { fresh: false } });
};
setInterval(() => {
  if (Date.now() - lastTelemetryAt > TELEMETRY_STALE_MS) markStale();
}, 250);

transport.addEventListener('connection', (e) => {
  store.update({ connection: { connected: e.detail.connected } });
  if (!e.detail.connected) markStale();
  // Доверенное устройство разрешает запуск само при подключении (ADR-0048)
  if (e.detail.connected) protocol.hello();
});

transport.addEventListener('message', (e) => {
  const msg = e.detail;
  switch (msg.type) {
    case 'telemetry':
      // Все поля телеметрии записываем в store
      lastTelemetryAt = Date.now();
      store.update({ telemetry: { ...msg, fresh: true } });
      break;
    case 'status':
      store.update({
        connection: { connected: msg.state === 'connected', port: msg.port,
                      baud: msg.baud, error: msg.error }
      });
      if (msg.state !== 'connected' || msg.error) markStale();
      break;
    case 'log':
      store.appendLog(msg.message);
      break;
    case 'ack':
      // тихо
      break;
    case 'nack': {
      const text = describeNack(msg.cmd, msg.err);
      store.appendLog(`[NACK] ${text}`);
      // Последний отказ виден виджетам: кнопка, получившая отказ, обязана
      // показать его, а не делать вид, что команда выполнена.
      store.update({ ui: { lastNack: { cmd: msg.cmd, err: msg.err, text, at: Date.now() } } });
      break;
    }
    case 'pong':
      store.appendLog('[PONG]');
      break;
    case 'token':
      // ESP32 запомнила это устройство после верного PIN (ADR-0048)
      saveStartToken(msg.token);
      store.appendLog('[ESP32] это устройство запомнено как доверенное: дальше запуск разрешается без PIN');
      break;
    case 'control':
      store.update({ control: { you: !!msg.you, held: !!msg.held } });
      break;
  }
});

transport.connect();

// ============== Widgets ==============

const widgets = [];

/**
 * Создать виджет так, чтобы его сбой не утащил остальные. Раньше Chart.js,
 * не загрузившийся без интернета, бросал исключение, и всё, что шло ниже,
 * включая E-STOP, не создавалось (AUDIT W-7).
 */
function mount(name, region, create) {
  const container = document.querySelector(`[data-region="${region}"]`);
  try {
    const w = create(container);
    widgets.push(w);
    return w;
  } catch (e) {
    console.error(`Виджет ${name} не создан:`, e);
    if (container) container.textContent = `${name}: недоступно (${e.message})`;
    return null;
  }
}

// E-STOP — первым и без зависимостей.
const estop = mount('E-STOP', 'estop',
  (c) => new EStopWidget(c, protocol, transport, store));

mount('Header',  'header',  (c) => new HeaderWidget(c, store, protocol));
mount('Sources', 'source',  (c) => new SourceIndicatorWidget(c, store));
mount('Inputs',  'inputs',  (c) => new ExternalInputsWidget(c, store));
mount('Lights',  'lights',  (c) => new LightsWidget(c, protocol, transport));
mount('Comm',    'comm',    (c) => new CommStatsWidget(c, store));
mount('Diag',    'diag',    (c) => new DiagWidget(c, store));
mount('Settings', 'settings', (c) => new SettingsWidget(c, store, protocol, transport));
mount('Battery', 'battery', (c) => new BatteryWidget(c, store));
mount('Gauge',   'gauge',   (c) => new GaugeWidget(c, store, protocol));

const pedalGas = mount('Gas', 'pedal-gas', (c) => new PedalSliderWidget({
  container: c, protocol, store, kind: 'gas'
}));
const pedalBrake = mount('Brake', 'pedal-brake', (c) => new PedalSliderWidget({
  container: c, protocol, store, kind: 'brake'
}));
estop?.attachPedals([pedalGas, pedalBrake].filter(Boolean));

mount('Modes',  'modes',  (c) => new ModesWidget(c, store, protocol));
mount('Bench',  'bench',  (c) => new BenchWidget(c, store, protocol));

// Графики — последними: они единственные зависят от внешней библиотеки.
mount('Charts', 'charts', (c) => new ChartsWidget(c, store));

console.log('EV Control Room initialized. Widgets:', widgets.length);
