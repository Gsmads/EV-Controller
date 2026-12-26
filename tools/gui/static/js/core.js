/**
 * core.js — транспорт, протокол и состояние пульта
 *
 * Одинаково для всех страниц пульта: полного (index.html) и страницы
 * вождения с телефона (drive.html). Сообщения моста или ESP32 раскладываются
 * в store; виджеты подписываются на store или слушают транспорт сами.
 */
import { Transport } from './transport.js';
import { Protocol, describeNack, saveStartToken } from './protocol.js';
import { Store } from './store.js';

export const WS_URL = `ws://${location.hostname || 'localhost'}:8765`;

// Свежесть телеметрии: кадр не старше TELEMETRY_STALE_MS, связь с мостом
// есть, мост не сообщает об ошибке. Иначе последний кадр — история, и
// виджеты показывают «—», а не прежнее состояние как живое (ревью v4).
const TELEMETRY_STALE_MS = 1000;

export function createCore() {
  // Все файлы страницы дошли: следующая неполная загрузка снова имеет пять попыток (AUDIT W-21)
  try { sessionStorage.removeItem('evReload'); } catch (e) { /* хранилище закрыто */ }

  const store     = new Store();
  const transport = new Transport(WS_URL);
  const protocol  = new Protocol(transport);

  let lastTelemetryAt = 0;
  const markStale = () => {
    if (store.getTelemetry().fresh) store.update({ telemetry: { fresh: false } });
  };
  setInterval(() => {
    if (Date.now() - lastTelemetryAt > TELEMETRY_STALE_MS) markStale();
  }, 250);

  transport.addEventListener('connection', (e) => {
    if (e.detail.connected) {
      // Открытое соединение — ещё не связь: её подтверждает первый же ответ
      // (status или телеметрия). Молчащая плата иначе выглядела бы живой, а
      // E-STOP с этой страницы до неё не доходил (AUDIT W-20).
      // Доверенное устройство разрешает запуск само при подключении (ADR-0048)
      protocol.hello();
    } else {
      store.update({ connection: { connected: false } });
      markStale();
    }
  });

  transport.addEventListener('message', (e) => {
    const msg = e.detail;
    switch (msg.type) {
      case 'telemetry':
        lastTelemetryAt = Date.now();
        store.update({ connection: { connected: true }, telemetry: { ...msg, fresh: true } });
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
      case 'control':
        store.update({ control: { you: !!msg.you, held: !!msg.held } });
        break;
      case 'token':
        // ESP32 запомнила это устройство после верного PIN (ADR-0048)
        saveStartToken(msg.token);
        store.appendLog('[ESP32] это устройство запомнено как доверенное: дальше запуск разрешается без PIN');
        break;
    }
  });

  transport.connect();
  return { store, transport, protocol };
}
