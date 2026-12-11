/**
 * steer.js — датчики руля (ADR-0053): усилие HX711 и положение
 *
 * Только показ: машина по этим числам ничего не решает. Усилие — отсчёты
 * HX711 как есть (в кадре шагом 256): ноль и масштаб не применяются, пока
 * датчик не выбран (1 или 10 кг). «Ноль» запоминает нынешний отсчёт, и
 * дальше видно, насколько руль нагружен от него; график — последние 10 с,
 * от нуля, если он задан. Ноль хранится в этом браузере (localStorage).
 * Положение — АЦП канала положения, 0–1023 (в кадре шагом 4).
 *
 * null у усилия — HX711 молчит или поля нет в кадре; null у положения —
 * только второе: прошивка Nano старше 5.3.0.
 */

const HISTORY = 100;                 // 10 с при телеметрии 10 Гц
const TARE_KEY = 'evSteerTare';
const SCALE_EDGE = 32767 * 256;      // край шкалы HX711 в кадре

function loadTare() {
  try {
    const v = localStorage.getItem(TARE_KEY);
    if (v === null) return null;
    const n = Number(v);
    return Number.isFinite(n) ? n : null;
  } catch {
    return null;
  }
}

function saveTare(v) {
  try {
    if (v === null) localStorage.removeItem(TARE_KEY);
    else localStorage.setItem(TARE_KEY, String(v));
  } catch {
    // приватное окно: ноль живёт до перезагрузки вкладки
  }
}

/** Число с пробелами между разрядами и настоящим минусом */
function fmt(n) {
  const s = Math.abs(n).toString().replace(/\B(?=(\d{3})+(?!\d))/g, ' ');
  return (n < 0 ? '−' : '') + s;
}

export class SteeringWidget {
  constructor(container, store) {
    this.container = container;
    this.store = store;
    this.tare = loadTare();
    this.history = [];               // сырые отсчёты; null — нет данных
    this.lastUptime = null;
    this._build();
    this._unsubscribe = store.subscribe(() => this.render());
    this.render();
  }

  _build() {
    this.container.innerHTML = `
      <div class="stat-row"><span class="key">Усилие, HX711</span>
        <span class="val" data-force>—</span></div>
      <div class="stat-row"><span class="key">От нуля</span>
        <span class="val" data-delta>—</span></div>
      <div class="steer-tare">
        <button class="tab" data-tare title="Запомнить нынешний отсчёт как ноль">Запомнить ноль</button>
        <button class="tab" data-untare title="Забыть ноль: показывать сырые отсчёты">Забыть</button>
      </div>
      <canvas class="steer-spark" data-spark height="48"
              aria-label="Усилие на руле за последние 10 секунд"></canvas>
      <div class="stat-row"><span class="key">Положение, АЦП</span>
        <span class="val" data-pos>—</span></div>
      <div class="steer-bar"><div class="steer-bar-fill" data-posbar></div></div>
      <div class="steer-note" data-note></div>
    `;
    this.$force = this.container.querySelector('[data-force]');
    this.$delta = this.container.querySelector('[data-delta]');
    this.$tare = this.container.querySelector('[data-tare]');
    this.$untare = this.container.querySelector('[data-untare]');
    this.$spark = this.container.querySelector('[data-spark]');
    this.$pos = this.container.querySelector('[data-pos]');
    this.$posbar = this.container.querySelector('[data-posbar]');
    this.$note = this.container.querySelector('[data-note]');

    this.$tare.addEventListener('click', () => {
      const t = this.store.getTelemetry();
      if (!t.fresh || t.steerForceRaw == null) return;
      this.tare = t.steerForceRaw;
      saveTare(this.tare);
      this.render();
    });
    this.$untare.addEventListener('click', () => {
      this.tare = null;
      saveTare(null);
      this.render();
    });
  }

  _set(el, text, bad = false) {
    el.textContent = text;
    el.style.color = bad ? 'var(--accent-danger)' : '';
  }

  render() {
    const t = this.store.getTelemetry();

    // Новый кадр — в историю: store зовёт подписчиков и на другие события
    if (t.fresh && t.uptimeMs !== this.lastUptime) {
      this.lastUptime = t.uptimeMs;
      this.history.push(t.steerForceRaw ?? null);
      if (this.history.length > HISTORY) this.history.shift();
    }

    const force = t.fresh ? (t.steerForceRaw ?? null) : null;
    const pos = t.fresh ? (t.steerPosAdc ?? null) : null;
    this.$tare.disabled = force === null;
    this.$untare.disabled = this.tare === null;

    let note = 'Только измерение: машина по этим числам ничего не решает (ADR-0053).';
    if (!t.fresh) {
      this._set(this.$force, '—');
      this._set(this.$delta, '—');
      this._set(this.$pos, '—');
      note = 'Нет свежей телеметрии.';
    } else if (pos === null) {
      this._set(this.$force, 'нет в кадре', true);
      this._set(this.$delta, '—');
      this._set(this.$pos, 'нет в кадре', true);
      note = 'Прошивка Nano старше 5.3.0: датчиков руля в телеметрии нет — обновите прошивку.';
    } else {
      if (force === null) {
        this._set(this.$force, 'нет данных', true);
        this._set(this.$delta, '—');
        note = 'HX711 не отвечает: модуль не подключён, без питания или DOUT замкнут ' +
               '(DOUT — D5, SCK — D12).';
      } else {
        const edge = Math.abs(force) >= SCALE_EDGE;
        this._set(this.$force, fmt(force), edge);
        this._set(this.$delta, this.tare === null ? 'ноль не задан' : fmt(force - this.tare));
        if (edge) note = 'Край шкалы HX711: вход перегружен — проверьте провода тензодатчика.';
      }
      this._set(this.$pos, `${pos} / 1023`);
    }
    this.$note.textContent = note;
    this.$posbar.style.width = pos === null ? '0%' : `${(pos / 1023) * 100}%`;
    this._draw();
  }

  /** График за 10 с: от нуля, если он есть, иначе сырые; масштаб — по размаху */
  _draw() {
    const c = this.$spark;
    const w = c.clientWidth || 280;
    const h = c.clientHeight || 48;
    const dpr = window.devicePixelRatio || 1;
    if (c.width !== Math.round(w * dpr)) c.width = Math.round(w * dpr);
    if (c.height !== Math.round(h * dpr)) c.height = Math.round(h * dpr);
    const g = c.getContext('2d');
    if (!g) return;
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, h);

    const base = this.tare ?? 0;
    const vals = this.history.map((v) => (v === null ? null : v - base));
    const known = vals.filter((v) => v !== null);
    const css = getComputedStyle(this.container);
    if (this.tare !== null) {
      g.strokeStyle = css.getPropertyValue('--border-strong').trim() || '#444';
      g.beginPath(); g.moveTo(0, h / 2); g.lineTo(w, h / 2); g.stroke();
    }
    if (known.length === 0) return;

    let lo, hi;
    if (this.tare !== null) {
      const m = Math.max(256, ...known.map(Math.abs));
      lo = -m; hi = m;
    } else {
      lo = Math.min(...known); hi = Math.max(...known);
      if (hi - lo < 512) { const mid = (hi + lo) / 2; lo = mid - 256; hi = mid + 256; }
    }
    const x = (i) => (i / (HISTORY - 1)) * (w - 2) + 1;
    const y = (v) => h - 2 - ((v - lo) / (hi - lo)) * (h - 4);

    g.strokeStyle = css.getPropertyValue('--accent-current').trim() || '#f5a623';
    g.lineWidth = 1.5;
    g.beginPath();
    let pen = false;
    const offset = HISTORY - vals.length;
    vals.forEach((v, i) => {
      if (v === null) { pen = false; return; }
      if (pen) g.lineTo(x(i + offset), y(v));
      else { g.moveTo(x(i + offset), y(v)); pen = true; }
    });
    g.stroke();
  }

  destroy() { this._unsubscribe?.(); }
}
