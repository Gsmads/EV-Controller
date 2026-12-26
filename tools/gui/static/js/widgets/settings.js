/**
 * settings.js — вкладка настроек, построенная из реестра прошивки (ADR-0042)
 *
 * Веб не знает раскладку settings_t: поля читаются командой GET_PARAM по
 * номеру, и каждый ответ несёт имя, тип, флаги, границы и текущее значение.
 * Новая настройка в прошивке появляется здесь без правки веба. Подписи
 * и названия групп ниже — необязательный словарь: поле без подписи
 * показывается под своим именем из settings_t.
 *
 * «Применить» — SET_PARAM по смещению из ответа; после ответа контроллера
 * поле перечитывается, и показывается то, что действительно в ОЗУ. Живёт оно
 * до выключения питания: в EEPROM значение попадает только по «Сохранить
 * в EEPROM». Пока это не сделано, об этом говорят строка под полем, полоса
 * сверху и метка на вкладке «Настройки» (AUDIT W-17): прежнее «записано,
 * действует сразу» читалось как «сохранено».
 *
 * О каждом поле известно три числа: в ОЗУ Nano (params), в её EEPROM (saved)
 * и введённое человеком (edits). Всё, что говорит страница, — их сравнение:
 * «не сохранено» значит «в ОЗУ не то, что в EEPROM», кто бы это ни записал.
 * Первое чтение принимается за содержимое EEPROM: спросить её нельзя.
 * «Сохранить в EEPROM» сначала применяет введённое, показав его списком.
 *
 * Поле с флагом «не используется» прошивка не читает (ADR-0044): оно
 * показывается серым и без кнопки записи — запись получила бы NACK
 * «не реализовано», а машина бы не изменилась.
 *
 * Прочитанные настройки входов din_* (ADR-0057) вкладка отдаёт в store
 * (store.din): по ним панель «Входы панели» подписывает положения рычага
 * и решает, какой уровень значит «включён».
 */
import {
  DRIVE_MODE_NAMES, NACK_ERROR_NAMES, SETTINGS_SOURCE_NAMES, describeNack,
  PANEL_INPUTS, DIN_NONE, dinInputName,
} from '../protocol.js';

const CMD_SET_PARAM = 0x10, CMD_SAVE = 0x11, CMD_RESET = 0x12;
const FLAG_READONLY = 0x01, FLAG_ALLOW_FF = 0x02, FLAG_STOP_ONLY = 0x08, FLAG_UNUSED = 0x10;
const TYPE_SIZE = { 0: 1, 1: 2, 2: 2 };          // param_type_t: U8, U16, I16
const ERR_NOT_CONTROLLER = 0xF1;                 // отказ моста: управляет другая вкладка
const STARTED_ON_DEFAULTS = [0, 3, 4, 5];        // settings_source_t: в EEPROM годных настроек не было
const REPLY_TIMEOUT_MS = 600;
// Ответ на запись потерян — поле перечитывается: приняла ли его Nano,
// видно по значению. Без срока одна потеря запирала все следующие записи
const WRITE_TIMEOUT_MS = 1500;
// Полная перезапись EEPROM — до 2,3 с (ADR-0034), ответ приходит в конце.
// Дольше — ответ потерян, и делать вид, что всё ещё сохраняется, нельзя
const SAVE_TIMEOUT_MS = 6000;
// Поле могло смениться, а нового значения ещё не видели. Что оно скажет о EEPROM:
const IN_RAM = 'ram';                            // ничего: сменилось от записи или сброса, в EEPROM прежнее
const IN_BOTH = 'both';                          // в EEPROM то же: после этого сохранили
const UNKNOWN = 'unknown';                       // был обрыв или перезапуск, см. _compare
const EDITED_NOTE = 'введено, но не применено';
const UNSAVED_NOTE = 'принято, но не сохранено: после выключения питания вернётся прежнее';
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
        'как «между позициями» и через 0,3 с даёт P. После изменения проверьте каждое ' +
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
const DIN_WARNING = 'Входы рычага: перепутанный вход — это R вместо «1», прошивка такое не распознает. ' +
                    'После этого поднимите колёса и проверьте каждое положение рычага на панели ' +
                    '«Входы панели» и в «Диагностике».';

/** Битовые маски по входам: флажок на каждый разведённый вход (ADR-0057) */
const MASK_FIELDS = { din_active_high: PANEL_INPUTS.filter((d) => d.conn) };

const baseName = (name) => name.includes('.') ? name.slice(name.indexOf('.') + 1) : name;
const isDin = (p) => baseName(p.name).startsWith('din_');
const isPad = (p) => baseName(p.name).startsWith('_');           // выравнивание структуры
/** Введённое — число; пустое поле — не ноль */
const num = (raw) => (raw === '' ? NaN : Number(raw));

/**
 * Чем введённое не годится; null — годится. Проверять надо здесь: мост
 * режет число до размера поля, и 300 в однобайтовом поле дошло бы до Nano
 * как 44 — и она бы его приняла.
 */
function badValue(p, raw) {
  const value = num(raw);
  if (!Number.isInteger(value)) return 'нужно целое число';
  if (value === 255 && (p.flags & FLAG_ALLOW_FF)) return null;   // «общая», «не назначен»
  return value < p.min || value > p.max ? `допустимо от ${p.min} до ${p.max}` : null;
}

/** Какие входы маски включаются единицей */
function maskText(bits, value) {
  const high = bits.filter(({ bit }) => (value >> bit) & 1).map(({ name }) => name);
  return high.length ? `единицей: ${high.join(', ')}` : 'все — нулём';
}

/** Значение словами, как в списке выбора; нет словаря — число */
function valueText(field, value) {
  if (MASK_FIELDS[field]) return maskText(MASK_FIELDS[field], value);
  const opts = OPTIONS[field];
  const list = Array.isArray(opts) ? opts : Object.entries(opts ?? {});
  return list.find(([v]) => parseInt(v, 10) === value)?.[1] ?? String(value);
}
/** Значение вне словаря показывается как есть — числом */
function ensureOption(select, value) {
  if ([...select.options].some(o => parseInt(o.value, 10) === value)) return;
  const o = document.createElement('option');
  o.value = String(value); o.textContent = String(value);
  select.appendChild(o);
}
/** Чем поле отличается от другого, кроме значения: по нему видна смена прошивки */
const describe = (p) => [p.id, p.name, p.offset, p.ptype, p.flags, p.min, p.max].join();
const groupOf = (p) => (p.id >> 8) === 0x01
  ? `Профиль · ${p.name.split('.')[0]}`
  : (GROUP_TITLES[p.id >> 8] ?? `Группа 0x${(p.id >> 8).toString(16).padStart(2, '0')}`);

export class SettingsWidget {
  constructor(container, store, protocol, transport) {
    this.container = container;
    this.store = store;
    this.protocol = protocol;
    // Поля: номер → что известно
    this.params = new Map();      // ответ RSP_PARAM, value — в ОЗУ Nano
    this.saved = new Map();       // значение в EEPROM
    this.edits = new Map();       // строка: введено, но не применено
    this.lost = new Map();        // { value, saved }: сменилось без нас, вот прежнее
    this.unseen = new Map();      // могло смениться, нового значения не видели: IN_RAM, IN_BOTH, UNKNOWN
    // Чтение
    this.count = null;            // сколько полей в прошивке; null — ещё не ответила
    this.got = new Set();         // какие поля ответили в этом чтении
    this.waiting = null;          // { index, tries, timer } — ждём ответ на GET_PARAM
    this.wantRead = false;        // чтение ждёт связи с Nano
    this.stale = false;           // прочитанное могло устареть, вкладка не открыта
    this.fieldCount = null;       // сколько полей было в прошлый раз (сменилась прошивка?)
    this.readWhy = null;          // чем кончить чтение вместо «прочитано»
    this.lastUptime = null;
    // Запись
    this.pendingWrite = null;     // { index, value, timer } — ждём ответ на SET_PARAM
    this.unconfirmed = null;      // { index, value } — ответа не было, поле перечитывается
    this.batch = null;            // { queue, refused, progress } — «Сохранить» применяет введённое
    this.saving = null;           // срок ответа на SAVE_SETTINGS
    this.resetting = null;        // срок ответа на RESET_DEFAULTS
    this.foreign = null;          // { left, timer }: сколько записей другой вкладки ещё не видно
    // Страница
    this.rows = new Map();        // номер поля → { row, input, note }
    this.boxes = new Map();       // заголовок группы → её рамка
    this.rowNote = new Map();     // номер поля → текст под ним (отказ, «сохранено»)
    this.status = 'не прочитано';
    this._build();
    transport.addEventListener('message', (e) => this._onMessage(e.detail));
    // Первое открытие вкладки — прочитать всё; устарело, пока была закрыта, — тоже
    window.addEventListener('view', (e) => {
      if (e.detail === 'settings' && (this.reading() || this.stale) && !this.waiting) this.readAll();
    });
    // Связь появилась, а чтение её ждало, — читаем; пропала посреди чтения —
    // ждём снова, а не копим «нет ответа»
    this.linked = store.getConnection().connected;
    store.subscribe(() => {
      this._watchRestart(store.getTelemetry());
      const linked = store.getConnection().connected;
      if (linked === this.linked) return;
      this.linked = linked;
      if (this.foreign || this.resetting) this._allUnseen(IN_RAM);
      else this._notSeen(UNKNOWN);
      // Пока связи не было, Nano могли выключить: прочитанное раньше уже
      // может быть неправдой, поэтому перечитываем и его
      if (linked && this.wantRead) this.readAll();
      else if (linked && (this.params.size || this._visible())) this._reread();
      else if (!linked && this.waiting) {
        clearTimeout(this.waiting.timer);
        this.waiting = null;
        this.wantRead = true;
        this.status = NO_LINK_TEXT;
        this._render();
      }
    });
  }

  _build() {
    this.container.innerHTML = `
      <div class="settings-bar" data-bar>
        <button class="tab" data-act="read">Перечитать</button>
        <button class="tab" data-act="save">Сохранить в EEPROM</button>
        <button class="tab" data-act="reset">Сброс к заводским</button>
        <span class="settings-unsaved" data-unsaved></span>
        <span class="settings-status" data-status></span>
      </div>
      <div class="settings-groups" data-groups></div>`;
    this.$bar = this.container.querySelector('[data-bar]');
    this.$save = this.container.querySelector('[data-act="save"]');
    this.$unsaved = this.container.querySelector('[data-unsaved]');
    this.$status = this.container.querySelector('[data-status]');
    this.$groups = this.container.querySelector('[data-groups]');
    this.container.querySelector('[data-act="read"]').addEventListener('click', () => {
      this.lost.clear();
      this.edits.clear();                    // показать то, что в Nano
      this.readAll();
    });
    this.$save.addEventListener('click', () => this._save());
    this.container.querySelector('[data-act="reset"]').addEventListener('click', () => this._reset());
    this.$groups.addEventListener('click', (e) => {
      const btn = e.target.closest('[data-write]');
      if (btn) this._write(parseInt(btn.dataset.write, 10));
      else if (e.target.closest('[data-save]')) this._save();
    });
    this.$groups.addEventListener('input', (e) => {
      const el = e.target.closest('[data-input]');
      if (el) this._edit(parseInt(el.dataset.input, 10), el.value);
    });
  }

  /**
   * Прочитать все поля заново: по одному, следующее — после ответа. Список
   * при этом остаётся на месте: перечитывание бывает и само (связь, перезапуск
   * Nano), и пустеть под рукой ему нельзя.
   */
  readAll() {
    // Начатая запись не теряется молча: дошла ли она, покажет чтение
    if (this.pendingWrite) {
      clearTimeout(this.pendingWrite.timer);
      this.unconfirmed = this.pendingWrite;
      this.pendingWrite = null;
    }
    if (this.foreign) {                      // что записала другая вкладка, покажет это чтение
      this._forgetForeign();
      this._allUnseen(IN_RAM);
    }
    this.batch = null;
    this.got.clear();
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
    this.stale = false;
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
        this.batch = null;
        // Судьбу записи покажет следующее чтение — unconfirmed остаётся
        if (this.unconfirmed) {
          this.rowNote.set(this.unconfirmed.index, 'Nano не ответила: приняла ли значение — неизвестно');
        }
        this.status = `нет ответа на поле ${index}: Nano не слышит команды — ` +
                      'смотрите строку «Пульт» в блоке «Диагностика»';
        this._render();
      }
    }, REPLY_TIMEOUT_MS);
    this.waiting = { index, tries, timer };
    this.protocol.getParam(index);
  }

  _onMessage(msg) {
    if (msg.type === 'param') this._onParam(msg);
    else if (msg.type === 'ack' || msg.type === 'nack') this._onReply(msg);
  }

  /** Значение поля в ОЗУ. Ответы мост рассылает всем: этот мог быть и не нам */
  _onParam(msg) {
    const i = msg.index, old = this.params.get(i), asked = i === this.waiting?.index;
    const foreign = this.foreign !== null;
    if (foreign && !asked && --this.foreign.left === 0) this._forgetForeign();
    if (!old && !asked) return;              // до этого поля наше чтение ещё дойдёт
    if (this.fieldCount !== null &&
        (this.fieldCount !== msg.count || (old && describe(old) !== describe(msg)))) {
      this._otherFirmware();
      return;
    }
    const readingAll = this.reading();
    const mine = this.unconfirmed?.index === i ? this.unconfirmed : null;
    // Пока не видно, что записала другая вкладка, сменившееся считается её записью
    const unseen = foreign && this.unseen.has(i) ? IN_RAM : this.unseen.get(i);
    this.unseen.delete(i);
    const ours = mine?.value === msg.value;  // дошла наша запись: она не сохранена
    this.fieldCount = this.count = msg.count;
    this.params.set(i, msg);
    if (!old || (unseen === IN_BOTH && !ours)) this.saved.set(i, msg.value);
    else if (unseen === UNKNOWN && !ours) this._compare(msg, old.value);
    if (old && old.value !== msg.value) {    // «сохранено» было про другое значение
      this.rowNote.delete(i);
      if (!this._busy()) this.status = '';
    }
    if (asked) this.got.add(i);
    if (isDin(msg)) this.store.update({ din: { [baseName(msg.name)]: msg.value } });
    if (num(this.edits.get(i)) === msg.value) this.edits.delete(i);
    if (mine) {
      this.unconfirmed = null;
      this._written(i, mine.value, mine.value === msg.value ? null : 'Nano не ответила, значение прежнее — повторите');
    }
    if (asked) {
      clearTimeout(this.waiting.timer);
      this.waiting = null;
      if (this.reading()) this._request(this._nextMissing());
    }
    // Одно поле, перечитанное после записи, итог сохранения не затирает
    if (this.reading()) this.status = `читаю… ${this.got.size} из ${this.count}`;
    else if (readingAll) this.status = this._readDone();
    this._render();
  }

  /** Все поля могли смениться, новых значений ещё не видели; отмеченные раньше остаются как есть */
  _notSeen(how) {
    for (const i of this.params.keys()) if (!this.unseen.has(i)) this.unseen.set(i, how);
  }
  _allUnseen(how) { this.unseen.clear(); this._notSeen(how); }

  /**
   * Поле прочитано после обрыва связи или перезапуска. Сменилось — запомнить,
   * что было. Кто сменил и сохранил ли, неизвестно, поэтому сохранённое прежде
   * считается сохранённым и теперь, как при первом чтении. Без обрыва гадать
   * не надо: все ответы на виду, и другое значение в ОЗУ — несохранённое.
   */
  _compare(p, was) {
    const i = p.index, kept = was === this.saved.get(i);
    if (this.lost.get(i)?.value === p.value) this.lost.delete(i);        // всё-таки уцелело
    else if (p.value !== was && !this.lost.has(i) && this._matters(p)) this.lost.set(i, { value: was, saved: kept });
    if (kept) this.saved.set(i, p.value);
  }

  /** Под прежними номерами теперь другие поля: начать с чистого листа */
  _otherFirmware() {
    for (const m of [this.params, this.saved, this.edits, this.lost, this.unseen, this.rows, this.boxes]) m.clear();
    this.$groups.innerHTML = '';
    this.fieldCount = null;
    this.readAll();
    this.unconfirmed = null;
  }

  reading() { return this.count === null || this.got.size < this.count; }
  _nextMissing() { let i = 0; while (this.got.has(i)) i++; return i; }
  _visible() { return document.body.dataset.view === 'settings'; }

  /** Поле на что-то влияет: не выравнивание и не «не используется» */
  _matters(p) { return !isPad(p) && !(p.flags & FLAG_UNUSED); }
  _isUnsaved(p) { return this._matters(p) && p.value !== this.saved.get(p.index); }
  /** В ОЗУ не то, что в EEPROM: после выключения питания вернётся прежнее */
  _unsaved() { return [...this.params.values()].filter((p) => this._isUnsaved(p)); }

  _onReply(msg) {
    const text = msg.type === 'nack' ? describeNack(msg.cmd, msg.err) : null;
    if (msg.cmd === CMD_SET_PARAM && this.pendingWrite) {
      const { index, value, timer } = this.pendingWrite;
      clearTimeout(timer);
      this.pendingWrite = null;
      this._request(index);                  // показать то, что действительно в ОЗУ
      this._written(index, value, text);
    } else if (msg.cmd === CMD_SET_PARAM) {
      if (!text) this._foreignWrite();
    } else if (msg.cmd === CMD_SAVE) {
      if (!this.saving && (text || !this.params.size)) return;   // ответ не нам
      clearTimeout(this.saving);
      this.saving = null;
      if (text) { this._notSaved(text); return; }
      for (const p of this._unsaved()) this.rowNote.set(p.index, 'сохранено в EEPROM');
      for (const p of this.params.values()) this.saved.set(p.index, p.value);
      for (const [i, how] of this.unseen) if (how === IN_RAM) this.unseen.set(i, IN_BOTH);
      // Чтение идёт или оборвалось — в полосе об этом, и затирать это нельзя
      if (!this.reading()) this.status = 'сохранено в EEPROM: переживёт выключение питания';
      if (this.foreign) {                    // записанное другой вкладкой сохранено, а что — не видели
        this._forgetForeign();
        this._notSeen(IN_BOTH);
        this._reread();
      }
      this._render();
    } else if (msg.cmd === CMD_RESET) this._onReset(text);
  }

  /**
   * Другая вкладка записала поле. Какое, в ответе не сказано — это покажет её
   * перечитывание, его ответ виден и здесь. Не пришёл — перечитать самим.
   */
  _foreignWrite() {
    const left = (this.foreign?.left ?? 0) + 1;
    clearTimeout(this.foreign?.timer);
    this.foreign = { left, timer: setTimeout(() => this._reread(), WRITE_TIMEOUT_MS) };
  }

  _forgetForeign() { clearTimeout(this.foreign?.timer); this.foreign = null; }

  /** «Сброс к заводским» */
  _reset() {
    const refuse = this._cannotWrite() ?? this._busyWith();
    if (refuse) { this.status = `Сброс не выполнен: ${refuse}`; this._renderStatus(); return; }
    if (!confirm('Сбросить все настройки к заводским? Калибровка педалей тоже сбросится. ' +
                 'В EEPROM это попадёт только после «Сохранить в EEPROM».')) return;
    this.resetting = setTimeout(() => {
      this.readWhy = 'Nano не ответила на сброс: в полях то, что в ней сейчас';
      this._onReset(null);
    }, WRITE_TIMEOUT_MS);
    this.status = 'сбрасываю…';
    this.protocol.resetDefaults();
    this._render();
  }

  /** В ОЗУ заводские значения (refusal — причина отказа): прочитать их */
  _onReset(refusal) {
    const mine = this.resetting !== null;
    clearTimeout(this.resetting);
    this.resetting = null;
    if (refusal) {
      if (mine) { this.status = `Отказ: ${refusal}`; this._render(); }
      return;
    }
    if (mine) { this.edits.clear(); this.lost.clear(); }         // чужой сброс введённое здесь не трогает
    this._allUnseen(IN_RAM);
    if (this.params.size) this.readAll();
  }

  /** Человек правит поле: запомнить введённое, ответы Nano его не сотрут */
  _edit(index, raw) {
    if (num(raw) === this.params.get(index).value) this.edits.delete(index);
    else this.edits.set(index, raw);
    this.rowNote.delete(index);
    if (!this._busy()) this.status = '';     // «сохранено» — уже не про то, что в полях
    this._renderStatus();
    this._mark(index);
  }

  /**
   * Почему запись сейчас не дойдёт до Nano; null — дойдёт. Чужой вкладке
   * отказывает мост (ADR-0041), но на частые отказы он молчит: у второго
   * поля подряд вышло бы «Nano не ответила», а дело не в ней.
   */
  _cannotWrite() {
    if (!this.store.getConnection().connected) return 'нет связи с Nano';
    const { you, held } = this.store.get().control;
    return held && !you ? NACK_ERROR_NAMES[ERR_NOT_CONTROLLER] : null;
  }

  /** Чем вкладка занята; null — свободна */
  _busyWith() {
    if (this.saving) return 'идёт сохранение, нажмите после него';
    if (this.resetting) return 'идёт сброс, нажмите после него';
    if (this.batch || this.pendingWrite || (this.unconfirmed && this.waiting)) return 'применяется другое поле, нажмите ещё раз';
    if (!this.reading()) return null;
    return this.waiting ? 'поля перечитываются, нажмите ещё раз' : 'поля не прочитаны, нажмите «Перечитать»';
  }
  _busy() { return this._busyWith() !== null; }

  /** «Применить» у одного поля */
  _write(index) {
    const p = this.params.get(index), raw = this.rows.get(index).input.value;
    const refuse = this._cannotWrite() ?? this._busyWith() ?? badValue(p, raw);
    if (refuse) { this.rowNote.set(index, refuse); this._render(); return; }
    if (isDin(p) && !confirm(`${DIN_WARNING} Применить?`)) return;
    this._send(index, num(raw));
  }

  /** Отправить запись; ответ разберёт _onReply, а молчание — перечитывание */
  _send(index, value) {
    const p = this.params.get(index);
    const timer = setTimeout(() => {
      this.unconfirmed = { index, value };
      this.pendingWrite = null;
      this._request(index);
    }, WRITE_TIMEOUT_MS);
    this.pendingWrite = { index, value, timer };
    if (this.unconfirmed?.index === index) this.unconfirmed = null;   // спрашиваем заново
    this.rowNote.set(index, 'применяю…');
    this.protocol.setParam(p.offset, value, TYPE_SIZE[p.ptype] ?? 2);
    this._render();
  }

  /** Судьба записи известна: refusal — причина отказа, null — принято */
  _written(index, value, refusal) {
    if (refusal) this.rowNote.set(index, `Отказ: ${refusal}`);
    else {
      this.rowNote.delete(index);            // про несохранённое скажет _fillNote
      this.lost.delete(index);
      this.unseen.delete(index);
      this.params.set(index, { ...this.params.get(index), value });
      if (num(this.edits.get(index)) === value) this.edits.delete(index);
      if (!this.saving && !this.reading()) this.status = '';
    }
    if (!this.batch) return;
    if (refusal) this.batch.refused.push(index);
    else this.batch.progress = true;
    this._batchStep();
  }

  /**
   * «Сохранить в EEPROM». Человек ждёт, что сохранится то, что он видит в
   * полях, а SAVE пишет то, что в ОЗУ Nano. Поэтому введённое, но не
   * применённое, сначала применяется — после списка «было → стало».
   */
  _save() {
    if (this._busy()) return;
    const refuse = this._cannotWrite();
    if (refuse) { this._notSaved(refuse); return; }
    const params = [...this.edits.keys()].sort((a, b) => a - b).map((i) => this.params.get(i));
    const bad = params.filter((p) => badValue(p, this.edits.get(p.index)));
    if (bad.length) {
      for (const p of bad) this.rowNote.set(p.index, badValue(p, this.edits.get(p.index)));
      this._notSaved('под полем написано, что исправить');
      return;
    }
    if (!params.length) { this._sendSave(); return; }
    const lines = params.map((p) => {
      const f = baseName(p.name);
      return `• ${groupOf(p)} — ${LABELS[f] ?? p.name}: ${valueText(f, p.value)} → ` +
             valueText(f, num(this.edits.get(p.index)));
    });
    if (!confirm(`Введено, но не применено:\n${lines.join('\n')}\n\n` +
                 (params.some(isDin) ? `${DIN_WARNING}\n\n` : '') +
                 'Применить и сохранить в EEPROM?')) return;
    this.batch = { queue: params.map((p) => p.index), refused: [], progress: false };
    this._batchStep();
  }

  /**
   * Следующее введённое поле; кончились — сохранить. Поля связаны (отпущенная
   * педаль ниже нажатой), поэтому отвергнутое пробуется ещё раз, если за
   * проход приняли хотя бы одно другое.
   */
  _batchStep() {
    const b = this.batch;
    const refuse = this._cannotWrite();      // связь или управление пропали посреди пакета
    if (refuse) { this.batch = null; this._notSaved(refuse); return; }
    if (!b.queue.length && b.refused.length && b.progress) {
      b.queue = b.refused; b.refused = []; b.progress = false;
    }
    while (b.queue.length) {
      const index = b.queue.shift();
      const raw = this.edits.get(index);     // за это время его могли и поправить
      if (raw === undefined || badValue(this.params.get(index), raw)) continue;
      this._send(index, num(raw));
      return;
    }
    this.batch = null;
    if (b.refused.length) this._notSaved(`не принято полей: ${b.refused.length}, причина — под полем`);
    else this._sendSave();
  }

  _sendSave() {
    this.saving = setTimeout(() => {
      this.saving = null;
      this._notSaved('Nano не ответила на сохранение, повторите');
    }, SAVE_TIMEOUT_MS);
    this.status = 'сохраняю в EEPROM… не выключайте питание';
    this.protocol.saveSettings();
    this._render();
  }

  /** Сохранение не состоялось: поля остаются несохранёнными, причина — в полосе */
  _notSaved(why) {
    this.status = `НЕ сохранено — ${why}`;
    this._render();
  }

  /**
   * Счётчик uptime пошёл заново — Nano перезапустилась, и в ОЗУ снова то, что
   * в EEPROM: несохранённое пропало. Что там на самом деле, покажет чтение.
   */
  _watchRestart(t) {
    if (!t.fresh) return;
    const restarted = this.lastUptime !== null && t.uptimeMs < this.lastUptime;
    this.lastUptime = t.uptimeMs;
    if (!restarted || (!this.params.size && !this.waiting && !this.wantRead)) return;
    if (this.batch || this.saving) this.readWhy = 'сохранение прервано: Nano перезапустилась';
    clearTimeout(this.saving);
    clearTimeout(this.resetting);
    this.saving = this.resetting = null;
    for (const p of this._unsaved()) {
      this.lost.set(p.index, { value: p.value, saved: false });
      this.params.set(p.index, { ...p, value: this.saved.get(p.index) });
    }
    this._forgetForeign();
    this._allUnseen(UNKNOWN);
    this._reread();
  }

  /**
   * Перечитать, если вкладка на экране или есть что терять; иначе — при
   * открытии: сотня запросов по линии незаметно для человека ни к чему.
   */
  _reread() {
    if (this._visible() || this._unsaved().length || this.pendingWrite || this.batch) this.readAll();
    else { this.stale = true; this._render(); }
  }

  /** Все поля прочитаны: что сказать в полосе */
  _readDone() {
    const parts = [this.readWhy ?? `прочитано ${this.got.size} полей`];
    this.readWhy = null;
    const gone = [...this.lost.values()].filter((l) => !l.saved).length;
    if (gone) parts.push(`несохранённое пропало: полей — ${gone}`);
    if (this.lost.size > gone) parts.push(`сменилось не с этой страницы: полей — ${this.lost.size - gone}`);
    const { fresh, settingsSource } = this.store.getTelemetry();
    if (fresh && STARTED_ON_DEFAULTS.includes(settingsSource)) parts.push(SETTINGS_SOURCE_NAMES[settingsSource]);
    return parts.join(' · ');
  }

  _renderStatus() {
    const parts = [];
    const fields = this._unsaved().length;
    if (this.edits.size) parts.push(`Введено, но не применено полей: ${this.edits.size}`);
    if (fields) parts.push(`Не сохранено полей: ${fields} — после выключения питания вернётся прежнее`);
    const unsaved = parts.length > 0;
    this.$bar.classList.toggle('unsaved', unsaved);
    this.$unsaved.textContent = parts.join(' · ');
    this.$save.disabled = this._busy();
    this.$status.textContent = this.status;
    // Метка на вкладке «Настройки» видна и с панели
    if (this.store.get().settingsUnsaved !== unsaved) this.store.update({ settingsUnsaved: unsaved });
  }

  /** Строка под полем: что со значением, а у несохранённого — и кнопка */
  _fillNote(el, index) {
    const p = this.params.get(index), lost = this.lost.get(index);
    const was = lost && `было «${valueText(baseName(p.name), lost.value)}»`;
    const note = this.rowNote.get(index)
      ?? (this.edits.has(index) ? (lost ? `${EDITED_NOTE}; ${was}` : EDITED_NOTE)
        : !lost ? undefined
        : lost.saved ? `сменилось не с этой страницы: ${was}`
        : `изменение пропало: ${was}, но в EEPROM его не сохранили`);
    const unsaved = note === undefined && this._isUnsaved(p);
    el.textContent = note ?? (unsaved ? `${UNSAVED_NOTE} ` : '');
    if (!unsaved) return;
    const btn = document.createElement('button');
    btn.className = 'tab';
    btn.textContent = 'Сохранить в EEPROM';
    btn.dataset.save = '';
    btn.disabled = this._busy();
    el.appendChild(btn);
  }

  /**
   * Показать то, что известно. Строка создаётся один раз и дальше обновляется
   * на месте: курсор, прокрутка и нажатие, начатое на кнопке, целы, когда бы
   * ни пришёл ответ.
   */
  _render() {
    this._renderStatus();
    for (const p of [...this.params.values()].sort((a, b) => a.index - b.index)) {
      if (isPad(p)) continue;
      if (!this.rows.has(p.index)) this._groupBox(p).appendChild(this._row(p));
      this._refreshRow(p);
    }
  }

  /** Рамка группы; для первой её строки — создать, с заголовком и пояснением */
  _groupBox(p) {
    const title = groupOf(p), gid = p.id >> 8;
    if (this.boxes.has(title)) return this.boxes.get(title);
    const box = document.createElement('section');
    box.className = 'settings-group';
    const h = document.createElement('h3');
    h.className = 'section-title';
    h.textContent = title;
    box.appendChild(h);
    if (gid !== 0x01 && GROUP_HINTS[gid]) {
      const hint = document.createElement('p');
      hint.className = 'group-hint';
      hint.textContent = GROUP_HINTS[gid];
      box.appendChild(hint);
    }
    this.boxes.set(title, box);
    this.$groups.appendChild(box);
    return box;
  }

  /** Ступень значения: рамка у введённого и строка под полем */
  _mark(index) {
    const { row, note } = this.rows.get(index);
    row.classList.toggle('edited', this.edits.has(index));
    this._fillNote(note, index);
  }

  /** Введённое не трогается, остальное показывает то, что в Nano */
  _refreshRow(p) {
    this._mark(p.index);
    const { input } = this.rows.get(p.index);
    if (this.edits.has(p.index) || input.value === String(p.value)) return;
    if (input.tagName === 'SELECT') ensureOption(input, p.value);
    input.value = String(p.value);
    input.dispatchEvent(new Event('refresh'));               // флажки маски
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
      input.value = String(p.value);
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
      ensureOption(input, p.value);
      input.value = String(p.value);
    } else {
      input = document.createElement('input');
      input.type = 'number'; input.min = p.min; input.max = p.max; input.step = 1;
      input.value = String(p.value);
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
      btn.className = 'tab'; btn.textContent = 'Применить'; btn.dataset.write = p.index;
      row.appendChild(btn);
    }
    const note = document.createElement('span');
    note.className = 'note'; note.dataset.note = p.index;
    row.appendChild(note);
    if (mask) row.appendChild(mask);
    this.rows.set(p.index, { row, input, note });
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
    const summary = () => { cell.lastChild.textContent = maskText(bits, parseInt(input.value, 10)); };
    const isOn = (bit) => ((parseInt(input.value, 10) >> bit) & 1) === 1;
    for (const { bit } of bits) {
      const label = document.createElement('label');
      const box1 = document.createElement('input');
      box1.type = 'checkbox';
      box1.checked = isOn(bit);
      box1.disabled = ro;
      box1.addEventListener('change', () => {
        let v = parseInt(input.value, 10) & ~shown;
        for (const cb of box.querySelectorAll('input[type="checkbox"]')) {
          if (cb.checked) v |= 1 << parseInt(cb.dataset.bit, 10);
        }
        input.value = String(v & 0xFF);
        summary();
        this._edit(p.index, input.value);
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
    // Значение обновили на месте (_refreshRow) — флажки за ним
    input.addEventListener('refresh', () => {
      for (const cb of box.querySelectorAll('input[type="checkbox"]')) {
        cb.checked = isOn(parseInt(cb.dataset.bit, 10));
      }
      summary();
    });
    summary();
    return box;
  }

  destroy() {
    clearTimeout(this.waiting?.timer);
    clearTimeout(this.pendingWrite?.timer);
    clearTimeout(this.saving);
    clearTimeout(this.resetting);
    clearTimeout(this.foreign?.timer);
  }
}
