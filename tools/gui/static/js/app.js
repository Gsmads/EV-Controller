/**
 * app.js — точка входа: собирает виджеты, подключает транспорт к store
 */
import { createCore } from './core.js';
import { KeyboardDrive } from './drive_input.js';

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
import { SteeringWidget }     from './widgets/steer.js';
import {
  SourceIndicatorWidget,
  ExternalInputsWidget,
  LightsWidget,
  CommStatsWidget,
} from './widgets/panels.js';

// ============== Core ==============
// Транспорт, протокол и раскладка сообщений в store — общие со страницей
// вождения (core.js)

const { store, transport, protocol } = createCore();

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

// Стрелки клавиатуры — газ и тормоз, пробел — E-STOP (решение владельца
// 11.12.2026). Пробел нажимает ту же кнопку: тот же повтор до подтверждения.
new KeyboardDrive({ protocol, onEstop: () => document.querySelector('[data-estop]')?.click() });

mount('Header',  'header',  (c) => new HeaderWidget(c, store, protocol));
mount('Sources', 'source',  (c) => new SourceIndicatorWidget(c, store));
mount('Inputs',  'inputs',  (c) => new ExternalInputsWidget(c, store));
mount('Lights',  'lights',  (c) => new LightsWidget(c, protocol, transport));
mount('Comm',    'comm',    (c) => new CommStatsWidget(c, store));
mount('Steer',   'steer',   (c) => new SteeringWidget(c, store));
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
