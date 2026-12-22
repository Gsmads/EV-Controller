/**
 * settings.js — вкладка настроек, построенная из реестра прошивки (ADR-0042)
 *
 * Веб не знает раскладку settings_t: поля читаются командой GET_PARAM по
 * номеру, и каждый ответ несёт имя, тип, флаги, границы и текущее значение.
 * Новая настройка в прошивке появляется здесь без правки веба. Подписи
 * и названия групп ниже — необязательный словарь: поле без подписи
 * показывается под своим именем из settings_t.
 *
 * Запись — SET_PARAM по смещению из ответа; после ответа контроллера поле
 * перечитывается, и показывается то, что действительно в ОЗУ. Записанное
 * действует сразу, но в EEPROM попадает только по «Сохранить».
 *
 * Поле с флагом «не используется» прошивка не читает (ADR-0044): оно
 * показывается серым и без кнопки записи — запись получила бы NACK
 * «не реализовано», а машина бы не изменилась.
 *
 * Прочитанные настройки входов din_* (ADR-0057) вкладка отдаёт в store
 * (store.din): по ним панель «Входы панели» подписывает положения рычага
 * и решает, какой уровень значит «включён».
 */
import { DRIVE_MODE_NAMES, describeNack, PANEL_INPUTS, DIN_NONE, dinInputName } from '../protocol.js';

const CMD_SET_PARAM = 0x10, CMD_SAVE = 0x11, CMD_RESET = 0x12;
const FLAG_READONLY = 0x01, FLAG_ALLOW_FF = 0x02, FLAG_STOP_ONLY = 0x08, FLAG_UNUSED = 0x10;
const TYPE_SIZE = { 0: 1, 1: 2, 2: 2 };          // param_type_t: U8, U16, I16
const REPLY_TIMEOUT_MS = 600;
// Настройки живут в Nano: без связи с ней читать не у кого (ESP32 и мост
// только пересылают запрос). Раньше вкладка всё равно спрашивала и через
// секунды писала «нет ответа на поле 0» — непонятно почему.
const NO_LINK_TEXT = 'нет связи с Nano: настройки хранятся в ней — прочитаю, как только связь появится';
const RETRIES = 3;

/** Группа по старшему байту id; у профилей — по режиму из имени */
const GROUP_TITLES = {
  0x02: 'Педали', 0x03: 'Руль (PID)', 0x04: 'Ток: пороги и канал датчика', 0x05: 'Таймауты связи',
  0x06: 'Дифференциал', 0x07: 'Мотор', 0x08: 'Комбинаторы педалей',
  0x09: 'Порт UART', 0x0A: 'Каналы АЦП', 0x0B: 'Колесо и датчик скорости',
  0x0C: 'Связь с пультом и запуск (ADR-0006, ADR-0048)', 0x0D: 'Рычаг режимов (ADR-0040, ADR-0057)',
};

/** Пояснение под заголовком группы */
const GROUP_HINTS = {
  0x0D: 'Положению рычага назначается вход DI1–DI6 — так же, как каналы АЦП. Входы и ' +
        'полярность меняются только на стоянке. Все входы рычага — одной полярности: два ' +
        'положения на одном входе, разная полярность или ни одного входа — машина стоит ' +
        'в P, а рычаг показывает «входы настроены неверно». Положение без входа читается ' +
        'как «между позициями» и через 0,3 с даёт P. После записи проверьте каждое ' +
        'положение на панели «Входы панели». Из коробки и после сброса входы не назначены: ' +
        'машина стоит в P, пока их не назначить и не сохранить в EEPROM.',
};

/** Подписи по имени поля; у профилей — по имени без режима */
const LABELS = {
  max_pwm: 'Потолок ШИМ, 0–1023', accel_rate: 'Темп разгона, ед/с (0 — не разгоняется)',
  decel_rate: 'Темп спада при отпущенном газе, ед/с', brake_rate_min: 'Темп лёгкого тормоза, ед/с',
  brake_rate_max: 'Темп полного тормоза, ед/с', pwm_freq_hz: 'Частота ШИМ, Гц',
  pwm_resolution: 'Разрешение ШИМ, бит', direction: 'Направление (задаёт рычаг)',
  pedal_curve: 'Кривая педали (255 — общая)',
  pedal_gas_min: 'Газ: АЦП отпущенной педали', pedal_gas_max: 'Газ: АЦП педали в полу',
  pedal_brake_min: 'Тормоз: АЦП отпущенной педали', pedal_brake_max: 'Тормоз: АЦП педали в полу',
  pedal_gas_deadzone: 'Газ: мёртвая зона, %', pedal_brake_deadzone: 'Тормоз: мёртвая зона, %',
  pedal_gas_curve: 'Газ: кривая', pedal_brake_curve: 'Тормоз: кривая',
  pedal_ema_alpha: 'Фильтр педалей (больше — быстрее)',
  eps_kp: 'Kp ×100', eps_ki: 'Ki ×100', eps_kd: 'Kd ×100', eps_center: 'Центр руля, АЦП',
  current_limit_soft_ma: 'Мягкий предел, мА', current_limit_hard_ma: 'Аварийный предел, мА',
  current_limit_time_ms: 'Время до аварийного отключения, мс',
  current_mv_per_a_x10: 'Датчик: чувствительность, 0,1 мВ/А (ACS712-20A — 1000)',
  current_zero_mv: 'Датчик: ноль по паспорту, мВ',
  current_zero_window_mv: 'Окно нуля: дальше — «нет данных», ±мВ',
  current_min_mv: 'Край канала снизу, мВ',
  current_max_mv: 'Край канала сверху (насыщение ОУ), мВ',
  adc_ref_mv: 'Опора АЦП — напряжение 5V платы, мВ',
  uart_timeout_ms: 'Пульт молчит дольше — связь потеряна, мс',
  uart_pedal_timeout_ms: 'Сторож педали из UART, мс',
  diff_enabled: 'Включён', diff_gain: 'Усиление',
  motor_deadzone: 'Пол ШИМ (трогание с места)', motor_fwd_dir_high: 'Полярность DIR «вперёд»',
  gas_combinator: 'Газ: педаль и UART', brake_combinator: 'Тормоз: педаль и UART',
  uart_baud_code: 'Скорость порта', uart_tx_policy: 'Переполнение передачи',
  uart_baud_probation_ms: 'Испытательный период скорости, мс',
  adc_ch_pedal_gas: 'Газ', adc_ch_pedal_brake: 'Тормоз', adc_ch_current_right: 'Ток правого',
  adc_ch_current_left: 'Ток левого', adc_ch_steering_pos: 'Положение руля',
  encoder_pulses_per_rev: 'Импульсов на оборот колеса', wheel_diameter_mm: 'Диаметр колеса, мм',
  encoder_min_period_us: 'Фильтр помех датчика скорости, мкс (0 — выключен)',
  link_lost_policy: 'Пульт (ESP32) замолчал', remote_lost_policy: 'Телефон отключился от пульта',
  start_lock: 'После включения ждать разрешения пульта (без ESP32 машина не поедет)',
  lever_f1_profile: 'Позиция «1»: профиль', lever_f2_profile: 'Позиция «2»: профиль',
  din_lever_p: 'Позиция P: вход', din_lever_r: 'Позиция R: вход',
  din_lever_f1: 'Позиция «1»: вход', din_lever_f2: 'Позиция «2»: вход',
  din_active_high: 'Полярность входов',
};

/** Значения перечислений по имени поля (номера — из заголовков прошивки) */
const LINK_POLICIES = { 0: 'ничего', 1: 'снять педали из веба', 2: 'только Eco', 3: 'стоять' };
const COMBINERS = { 0: 'больший из двух', 1: 'сумма', 2: 'UART главнее', 3: 'только педаль', 4: 'только UART' };
const CURVES = { 0: 'линейная', 1: 'квадратичная', 2: 'S-образная', 255: 'общая' };
// Входы порта 1 для din_lever_* (ADR-0057). Список, а не словарь: порядок
// нужен свой — сначала DI1–DI6, потом неразведённые биты, последним
// «не назначен», а словарь с числовыми ключами JS сортирует по числу
const DIN_CHOICES = [
  ...PANEL_INPUTS.map(({ bit }) => [bit, dinInputName(bit)]),
  [DIN_NONE, 'не назначен'],
];
const OPTIONS = {
  din_lever_p: DIN_CHOICES, din_lever_r: DIN_CHOICES, din_lever_f1: DIN_CHOICES, din_lever_f2: DIN_CHOICES,
  lever_f1_profile: DRIVE_MODE_NAMES, lever_f2_profile: DRIVE_MODE_NAMES,
  link_lost_policy: LINK_POLICIES, remote_lost_policy: LINK_POLICIES,
  gas_combinator: COMBINERS, brake_combinator: COMBINERS,
  pedal_gas_curve: CURVES, pedal_brake_curve: CURVES, pedal_curve: CURVES,
  uart_tx_policy: { 0: 'выбросить кадр', 1: 'ждать места' },
  uart_baud_code: { 0: '9600', 1: '19200', 2: '38400', 3: '57600', 4: '115200', 5: '250000', 6: '500000', 7: '100000' },
  motor_fwd_dir_high: { 0: 'низкий', 1: 'высокий' }, diff_enabled: { 0: 'нет', 1: 'да' },
  start_lock: { 0: 'нет', 1: 'да' },
};

/** Входы рычага (ADR-0057): перепутанный вход — это R вместо «1», и прошивка
    такую ошибку распознать не может. Поэтому перед записью — напоминание */
const DIN_CONFIRM = 'Входы рычага: перепутанный вход — это R вместо «1», прошивка такое не распознает. ' +
                    'После записи поднимите колёса и проверьте каждое положение рычага на панели ' +
                    '«Входы панели» и в «Диагностике». Записать?';

/** Битовые маски по входам: флажок на каждый разведённый вход (ADR-0057) */
const MASK_FIELDS = { din_active_high: PANEL_INPUTS.filter((d) => d.conn) };

const baseName = (name) => name.includes('.') ? name.slice(name.indexOf('.') + 1) : name;
const groupOf = (p) => (p.id >> 8) === 0x01
  ? `Профиль · ${p.name.split('.')[0]}`
  : (GROUP_TITLES[p.id >> 8] ?? `Группа 0x${(p.id >> 8).toString(16).padStart(2, '0')}`);

export class SettingsWidget {
  constructor(container, store, protocol, transport) {
    this.container = container;
    this.store = store;
    this.protocol = protocol;
    this.params = new Map();      // index → ответ RSP_PARAM
    this.count = null;
    this.waiting = null;          // { index, tries, timer } — ждём ответ на GET_PARAM
    this.pendingWrite = null;     // { index } — ждём ответ на SET_PARAM
    this.rowNote = new Map();     // index → текст под полем (отказ, «записано»)
    this.dirty = false;           // есть записанное, но не сохранённое в EEPROM
    this.status = 'не прочитано';
    this.wantRead = false;        // чтение ждёт связи с Nano
    this._build();
    transport.addEventListener('message', (e) => this._onMessage(e.detail));
    // Первое открытие вкладки — прочитать всё
    window.addEventListener('view', (e) => {
      if (e.detail === 'settings' && this.count === null && !this.waiting) this.readAll();
    });
    // Связь появилась, а чтение её ждало, — читаем; пропала посреди чтения —
    // ждём снова, а не копим «нет ответа»
    this.linked = store.getConnection().connected;
    store.subscribe(() => {
      const linked = store.getConnection().connected;
      if (linked === this.linked) return;
      this.linked = linked;
      if (linked && this.wantRead) this.readAll();
      else if (!linked && this.waiting) {
        clearTimeout(this.waiting.timer);
        this.waiting = null;
        this.wantRead = true;
        this.status = NO_LINK_TEXT;
        this._renderStatus();
      }
    });
  }

  _build() {
    this.container.innerHTML = `
      <div class="settings-bar">
        <button class="tab" data-act="read">Перечитать</button>
        <button class="tab" data-act="save">Сохранить в EEPROM</button>
        <button class="tab" data-act="reset">Сброс к заводским</button>
        <span class="settings-status" data-status></span>
      </div>
      <div class="settings-groups" data-groups></div>`;
    this.$status = this.container.querySelector('[data-status]');
    this.$groups = this.container.querySelector('[data-groups]');
    this.container.querySelector('[data-act="read"]').addEventListener('click', () => this.readAll());
    this.container.querySelector('[data-act="save"]').addEventListener('click', () => {
      this.status = 'сохраняю в EEPROM…'; this._renderStatus();
      this.protocol.saveSettings();
    });
    this.container.querySelector('[data-act="reset"]').addEventListener('click', () => {
      if (!confirm('Сбросить все настройки к заводским? Калибровка педалей тоже сбросится. ' +
                   'В EEPROM это попадёт только после «Сохранить».')) return;
      this.protocol.resetDefaults();
    });
    this.$groups.addEventListener('click', (e) => {
      const btn = e.target.closest('[data-write]');
      if (btn) this._write(parseInt(btn.dataset.write, 10));
    });
  }

  /** Прочитать все поля заново: по одному, следующее — после ответа */
  readAll() {
    this.params.clear();
    this.count = null;
    this.rowNote.clear();
    this.store.update({ din: null });     // прежние значения могли быть с другой платы
    if (!this.store.getConnection().connected) {
      this.wantRead = true;
      this.status = NO_LINK_TEXT;
      this._render();
      return;
    }
    this.wantRead = false;
    this.status = 'читаю…';
    this._request(0);
    this._render();
  }

  _request(index, tries = 0) {
    clearTimeout(this.waiting?.timer);
    const timer = setTimeout(() => {
      if (tries + 1 < RETRIES) this._request(index, tries + 1);
      else {
        // Связь с Nano есть (телеметрия идёт), а на запрос она молчит: команды
        // до неё не доходят. Строка «Пульт» в «Диагностике» это подтвердит
        this.waiting = null;
        this.status = `нет ответа на поле ${index}: Nano не слышит команды — ` +
                      'смотрите строку «Пульт» в блоке «Диагностика»';
        this._renderStatus();
      }
    }, REPLY_TIMEOUT_MS);
    this.waiting = { index, tries, timer };
    this.protocol.getParam(index);
  }

  _onMessage(msg) {
    if (msg.type === 'param') {
      this.params.set(msg.index, msg);
      this.count = msg.count;
      const field = baseName(msg.name);
      if (field.startsWith('din_')) this.store.update({ din: { [field]: msg.value } });
      if (this.waiting && msg.index === this.waiting.index) {
        clearTimeout(this.waiting.timer);
        this.waiting = null;
        if (this.reading()) this._request(this._nextMissing());
      }
      this.status = this.reading() ? `читаю… ${this.params.size} из ${this.count}`
                                   : `прочитано ${this.params.size} полей`;
      this._render();
      return;
    }
    if (msg.type === 'ack' || msg.type === 'nack') this._onReply(msg);
  }

  reading() { return this.count === null || this.params.size < this.count; }
  _nextMissing() { let i = 0; while (this.params.has(i)) i++; return i; }

  _onReply(msg) {
    const text = msg.type === 'nack' ? describeNack(msg.cmd, msg.err) : null;
    if (msg.cmd === CMD_SET_PARAM && this.pendingWrite) {
      const { index } = this.pendingWrite;
      this.pendingWrite = null;
      this.rowNote.set(index, text ? `Отказ: ${text}` : 'записано, действует сразу');
      if (!text) this.dirty = true;
      this._request(index);                  // показать то, что действительно в ОЗУ
    } else if (msg.cmd === CMD_SAVE) {
      if (!text) this.dirty = false;
      this.status = text ? `Отказ: ${text}` : 'сохранено в EEPROM';
      this._renderStatus();
    } else if (msg.cmd === CMD_RESET) {
      if (text) { this.status = `Отказ: ${text}`; this._renderStatus(); }
      else { this.dirty = true; this.readAll(); }
    }
  }

  _write(index) {
    const p = this.params.get(index);
    if (!p || this.pendingWrite) return;
    const input = this.$groups.querySelector(`[data-input="${index}"]`);
    const value = parseInt(input.value, 10);
    if (Number.isNaN(value)) return;
    if (baseName(p.name).startsWith('din_') && !confirm(DIN_CONFIRM)) return;
    this.pendingWrite = { index };
    this.rowNote.set(index, 'записываю…');
    this.protocol.setParam(p.offset, value, TYPE_SIZE[p.ptype] ?? 2);
    this._render();
  }

  _renderStatus() {
    this.$status.textContent = this.status + (this.dirty ? ' · есть несохранённые изменения' : '');
  }

  _render() {
    this._renderStatus();
    // Ввод, который человек сейчас правит, не перерисовывается
    const ae = document.activeElement;
    const focused = ae?.dataset?.input ?? ae?.dataset?.inputPart;
    const groups = new Map();
    for (const p of [...this.params.values()].sort((a, b) => a.index - b.index)) {
      if (baseName(p.name).startsWith('_')) continue;          // выравнивание структуры
      const g = groupOf(p);
      if (!groups.has(g)) groups.set(g, []);
      groups.get(g).push(p);
    }
    if (focused !== undefined && this.$groups.childElementCount) {
      // Обновить только подписи, не трогая поле под курсором
      for (const p of this.params.values()) {
        const note = this.$groups.querySelector(`[data-note="${p.index}"]`);
        if (note) note.textContent = this.rowNote.get(p.index) ?? '';
      }
      return;
    }
    this.$groups.innerHTML = '';
    for (const [title, list] of groups) {
      const box = document.createElement('section');
      box.className = 'settings-group';
      const h = document.createElement('h3');
      h.className = 'section-title';
      h.textContent = title;
      box.appendChild(h);
      const gid = list[0].id >> 8;
      if (gid !== 0x01 && GROUP_HINTS[gid]) {
        const hint = document.createElement('p');
        hint.className = 'group-hint';
        hint.textContent = GROUP_HINTS[gid];
        box.appendChild(hint);
      }
      for (const p of list) box.appendChild(this._row(p));
      this.$groups.appendChild(box);
    }
  }

  _row(p) {
    const row = document.createElement('div');
    const unused = (p.flags & FLAG_UNUSED) !== 0;
    row.className = unused ? 'settings-row unused' : 'settings-row';
    const ro = (p.flags & FLAG_READONLY) !== 0 || unused;
    const label = document.createElement('span');
    label.className = 'key';
    label.textContent = LABELS[baseName(p.name)] ?? p.name;
    label.title = `${p.name} · id 0x${p.id.toString(16).padStart(4, '0')} · смещение ${p.offset}` +
                  ` · ${p.min}…${p.max}` +
                  (unused ? ' · прошивка это поле пока не читает: функции ещё нет' : '');
    row.appendChild(label);

    let input, cell, mask;
    const opts = OPTIONS[baseName(p.name)];
    const bits = MASK_FIELDS[baseName(p.name)];
    if (bits) {
      // Маска: число пишется из скрытого поля, флажки его пересчитывают
      input = document.createElement('input');
      input.type = 'hidden';
      input.value = p.value;
      cell = document.createElement('span');
      cell.className = 'mask-summary';
      cell.appendChild(input);
      cell.appendChild(document.createTextNode(''));
      mask = this._maskBox(p, bits, input, cell, ro);
    } else if (opts) {
      input = document.createElement('select');
      for (const [v, text] of (Array.isArray(opts) ? opts : Object.entries(opts))) {
        const n = parseInt(v, 10);
        const allowFF = (p.flags & FLAG_ALLOW_FF) !== 0 && n === 255;   // «общая кривая»
        if ((n < p.min || n > p.max) && !allowFF) continue;
        const o = document.createElement('option');
        o.value = String(n); o.textContent = text;
        input.appendChild(o);
      }
      if (![...input.options].some(o => parseInt(o.value, 10) === p.value)) {
        const o = document.createElement('option');               // значение вне словаря — как есть
        o.value = String(p.value); o.textContent = String(p.value);
        input.appendChild(o);
      }
      input.value = String(p.value);
    } else {
      input = document.createElement('input');
      input.type = 'number'; input.min = p.min; input.max = p.max; input.step = 1;
      input.value = p.value;
    }
    input.dataset.input = p.index;
    input.disabled = ro;
    row.appendChild(cell ?? input);

    const tags = document.createElement('span');
    tags.className = 'tags';
    tags.textContent = unused ? 'не используется'
      : ro ? 'только чтение' : (p.flags & FLAG_STOP_ONLY) ? 'на стоянке' : '';
    row.appendChild(tags);

    if (!ro) {
      const btn = document.createElement('button');
      btn.className = 'tab'; btn.textContent = 'Записать'; btn.dataset.write = p.index;
      row.appendChild(btn);
    }
    const note = document.createElement('span');
    note.className = 'note'; note.dataset.note = p.index;
    note.textContent = this.rowNote.get(p.index) ?? '';
    row.appendChild(note);
    if (mask) row.appendChild(mask);
    return row;
  }

  /**
   * Флажки маски по входам. Отмеченный вход включается единицей, остальные —
   * нулём (замыканием на минус). Биты без флажка (неразведённые входы)
   * сохраняются как прочитаны.
   */
  _maskBox(p, bits, input, cell, ro) {
    const box = document.createElement('div');
    box.className = 'mask';
    const shown = bits.reduce((m, { bit }) => m | (1 << bit), 0);
    const summary = () => {
      const v = parseInt(input.value, 10);
      const high = bits.filter(({ bit }) => (v >> bit) & 1).map(({ name }) => name);
      cell.lastChild.textContent = high.length ? `единицей: ${high.join(', ')}` : 'все — нулём';
    };
    for (const { bit } of bits) {
      const label = document.createElement('label');
      const box1 = document.createElement('input');
      box1.type = 'checkbox';
      box1.checked = ((p.value >> bit) & 1) === 1;
      box1.disabled = ro;
      box1.dataset.inputPart = p.index;
      box1.addEventListener('change', () => {
        let v = parseInt(input.value, 10) & ~shown;
        for (const cb of box.querySelectorAll('input[type="checkbox"]')) {
          if (cb.checked) v |= 1 << parseInt(cb.dataset.bit, 10);
        }
        input.value = String(v & 0xFF);
        summary();
      });
      box1.dataset.bit = bit;
      label.appendChild(box1);
      label.appendChild(document.createTextNode(` ${dinInputName(bit)}`));
      box.appendChild(label);
    }
    const legend = document.createElement('span');
    legend.className = 'mask-legend';
    legend.textContent = 'отмеченный вход включается единицей, остальные — нулём (замкнут на минус — включён)';
    box.appendChild(legend);
    summary();
    return box;
  }

  destroy() { clearTimeout(this.waiting?.timer); }
}
