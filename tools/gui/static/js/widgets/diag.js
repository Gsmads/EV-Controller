/**
 * diag.js — диагностика из телеметрии v5 (протокол 5.0.0)
 *
 * Всё, что раньше было видно только изнутри прошивки: состояние
 * супервизора целиком, рычаг, связь, колёса, PCA9535, причина сброса,
 * источник настроек и счётчики потерь. Строка с бедой подсвечивается.
 *
 * Импульсы колёс — для HARDWARE_BRINGUP П-6: «Отметить», провернуть
 * колесо ровно на оборот, прочитать прирост. Счётчик в прошивке идёт
 * по модулю 65536, разность считается так же.
 */
import {
  SAFETY_STATE_NAMES, LEVER_NAMES, PEER_NAMES, WHEEL_STATE_NAMES,
  PCA_LINK_NAMES, SETTINGS_SOURCE_NAMES, describeResetCause, isAlarmingReset,
  PROTO_VERSION_MAJOR,
} from '../protocol.js';

const ROWS = [
  ['proto',    'Протокол'],
  ['safety',   'Супервизор'],
  ['outputs',  'Выходы'],
  ['dir',      'Направление'],
  ['lever',    'Рычаг'],
  ['peer',     'Пульт'],
  ['wheels',   'Колёса Л / П'],
  ['pulses',   'Импульсы Л / П'],
  ['current',  'Ток моторов Л / П'],
  ['pca',      'PCA9535'],
  ['reset',    'Причина сброса'],
  ['settings', 'Источник настроек'],
  ['line',     'Линия Nano'],
  ['loop',     'Такт управления'],
];

const name = (table, v) => (v === null || v === undefined) ? '—' : (table[v] ?? `? ${v}`);

/**
 * Ток за период кадра (ADR-0043). «Нет данных» — словами: ноль датчика не
 * замерен или вне окна. За краем канала — не значение, а оценка: в плюс
 * «≥», в минус «≤», настоящий ток по модулю не меньше.
 */
export function formatCurrent(ma, atLeast) {
  if (ma === null || ma === undefined) return 'нет данных';
  // До сотых ампера; −0,004 А — это «0,00», а не «−0,00»
  const a = (Math.round(ma / 10) / 100).toFixed(2).replace('.', ',').replace('-', '−');
  if (!atLeast) return `${a} А`;
  return `${ma < 0 ? '≤' : '≥'} ${a} А`;
}

export class DiagWidget {
  constructor(container, store) {
    this.container = container;
    this.store = store;
    this.mark = null;            // отметка импульсов {l, r}
    this.lastUptime = null;      // перезапуск Nano обнуляет счётчики импульсов
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
    this.render();
  }

  _build() {
    this.container.innerHTML = ROWS.map(([key, label]) => `
      <div class="stat-row" data-row="${key}">
        <span class="key">${label}</span><span class="val" data-val="${key}">—</span>
      </div>
    `).join('') + `
      <div class="stat-row">
        <span class="key">П-6: прирост от отметки</span>
        <span class="val"><span data-delta>—</span>
          <button class="tab" data-mark title="Запомнить нынешние импульсы">Отметить</button></span>
      </div>
    `;
    this.$val = {};
    this.$row = {};
    for (const [key] of ROWS) {
      this.$val[key] = this.container.querySelector(`[data-val="${key}"]`);
      this.$row[key] = this.container.querySelector(`[data-row="${key}"]`);
    }
    this.$delta = this.container.querySelector('[data-delta]');
    this.container.querySelector('[data-mark]').addEventListener('click', () => {
      const t = this.store.getTelemetry();
      this.mark = { l: t.pulsesL, r: t.pulsesR };
      this.render();
    });
  }

  _set(key, text, bad = false) {
    this.$val[key].textContent = text;
    this.$val[key].style.color = bad ? 'var(--accent-danger)' : '';
  }

  render() {
    const t = this.store.getTelemetry();
    // Отказ моста (например, прошивка другой версии протокола) виден здесь:
    // без этой строки веб просто стоял бы без телеметрии, не объясняя почему
    const err = this.store.getConnection().error;
    if (!t.fresh) {
      for (const [key] of ROWS) this._set(key, '—');
      this._set('proto', err || 'нет свежей телеметрии', true);
      this.$delta.textContent = '— ';
      return;
    }

    // Nano перезапустился: счётчики импульсов начались с нуля, и разность
    // с прежней отметкой дала бы около 65000
    if (this.lastUptime !== null && t.uptimeMs < this.lastUptime) this.mark = null;
    this.lastUptime = t.uptimeMs;

    if (err) this._set('proto', err, true);
    else this._set('proto', `${t.protoMajor}.x`, t.protoMajor !== PROTO_VERSION_MAJOR);
    this._set('safety', name(SAFETY_STATE_NAMES, t.safetyState) +
              (t.standstill ? ' · стоянка' : ' · не стоянка'), t.safetyState === 2);
    this._set('outputs', (t.outputsOn ? 'драйверы разрешены' : 'драйверы в STOP') +
              (t.motorPower ? ' · реле моторов вкл' : ' · реле моторов выкл'));
    this._set('dir', (t.reverse ? 'назад' : 'вперёд') + (t.dirHold ? ' · пауза смены' : ''));
    this._set('lever', name(LEVER_NAMES, t.lever), t.lever >= 4);
    this._set('peer', name(PEER_NAMES, t.peer) + (t.remote ? ' · телефон подключён' : ''),
              t.peer === 2);
    this._set('wheels', `${name(WHEEL_STATE_NAMES, t.wheelStateL)} / ${name(WHEEL_STATE_NAMES, t.wheelStateR)}`);
    this._set('pulses', `${t.pulsesL} / ${t.pulsesR}`);
    this._set('current',
              `${formatCurrent(t.currentMaL, t.currentAtLeastL)} / ` +
              `${formatCurrent(t.currentMaR, t.currentAtLeastR)}`,
              t.currentAtLeastL || t.currentAtLeastR);
    this._set('pca', `${name(PCA_LINK_NAMES, t.pcaLink)} · отказов ${t.pcaFaults}`,
              t.pcaLink === 2 || t.pcaFaults > 0);
    this._set('reset', t.resetCause === null ? '—' : describeResetCause(t.resetCause),
              isAlarmingReset(t.resetCause));

    let settings = name(SETTINGS_SOURCE_NAMES, t.settingsSource);
    if (t.settingsRepairedCount > 0) {
      const more = t.settingsRepairedCount >= 15 ? '+' : '';
      settings += ` · заменено умолчаниями полей: ${t.settingsRepairedCount}${more}, ` +
                  `первое — смещение ${t.settingsRepairedOffset}`;
    }
    if (t.saving) settings += ' · идёт запись в EEPROM';
    this._set('settings', settings,
              [3, 4, 5].includes(t.settingsSource) || t.settingsRepairedCount > 0);

    this._set('line', `битых кадров ${t.rxBadFrames} · не отправлено ${t.txDropped}`,
              t.rxBadFrames > 0 || t.txDropped > 0);
    const longest = t.longestStepMs >= 255 ? '≥255' : String(t.longestStepMs);
    this._set('loop', `опозданий ${t.lateSteps} · самый длинный ${longest} мс`, t.lateSteps > 0);

    if (this.mark) {
      const dl = (t.pulsesL - this.mark.l + 65536) % 65536;
      const dr = (t.pulsesR - this.mark.r + 65536) % 65536;
      this.$delta.textContent = `${dl} / ${dr} `;
    } else {
      this.$delta.textContent = '— ';
    }
  }

  destroy() { this._unsubscribe?.(); }
}
