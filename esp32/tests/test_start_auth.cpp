/**
 * @file test_start_auth.cpp
 * @brief Разрешение запуска на стороне ESP32 (ADR-0048)
 *
 * Состояния Nano в кадре: 0 — блокировка старта, 1 — едем, 2 — E-STOP,
 * 3 — запуск не разрешён (START_LOCK). Время работы Nano растёт от кадра
 * к кадру; сброс Nano — оно начинается заново.
 */
#include <stdio.h>
#include <string.h>
#include "start_auth.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)
#define ASSERT_STR(exp, got, msg) do { if (strcmp((exp), (got)) == 0) pass++; else { \
    printf("  FAIL: %s (exp=\"%s\" got=\"%s\")\n", msg, (exp), (got)); fail++; } } while (0)

enum { LOCKED = 0, DRIVE = 1, ESTOP = 2, START_LOCK = 3 };

static start_auth_t A;
static uint32_t now;
static uint32_t nano_up;

static void fresh(const char *pin) {
    auth_store_t s;
    memset(&s, 0, sizeof(s));
    if (pin) strcpy(s.pin, pin);
    start_auth_init(&A, &s, 0);
    now = 1000;
    nano_up = 5000;
}

/** Кадр телеметрии: Nano работает дальше */
static void frame(uint8_t state) { nano_up += 100; start_auth_on_telemetry(&A, state, nano_up); }
/** Nano сбросилась: время работы пошло заново */
static void nano_reset(uint8_t state) { nano_up = 50; start_auth_on_telemetry(&A, state, nano_up); }
/** Сколько UNLOCK уйдёт за ms миллисекунд (такт 10 мс) */
static int unlocks_over(int ms) {
    int n = 0;
    for (int t = 0; t < ms; t += 10) { now += 10; n += start_auth_tick(&A, now); }
    return n;
}

void test_pin(void) {
    printf("--- test_pin ---\n");
    fresh("4821");
    frame(START_LOCK);
    ASSERT_EQ(0, unlocks_over(1000), "без разрешения UNLOCK не уходит");
    ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "1111", now), "неверный PIN");
    ASSERT_EQ(0, start_auth_session(&A), "разрешения нет");
    ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "482", now), "префикс верного — тоже неверный");
    ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "48210", now), "длиннее — неверный");
    ASSERT_EQ(AUTH_OK, start_auth_pin(&A, "4821", now), "верный PIN");
    ASSERT_EQ(1, start_auth_session(&A), "разрешение есть");
    ASSERT_EQ(1, start_auth_tick(&A, now), "UNLOCK — сразу");
    ASSERT_EQ(0, start_auth_tick(&A, now + 100), "не чаще раза в 0,5 с");
    frame(START_LOCK);                          /* Nano ещё не обработала */
    ASSERT_EQ(1, start_auth_tick(&A, now + AUTH_UNLOCK_REPEAT_MS), "кадр всё ещё 3 — повтор");
    frame(LOCKED);                              /* разрешение принято */
    ASSERT_EQ(0, unlocks_over(2000), "Nano вышла из START_LOCK — повторов нет");
    ASSERT_EQ(1, start_auth_session(&A), "разрешение держится");
}

void test_no_pin_set(void) {
    printf("--- test_no_pin_set ---\n");
    fresh(NULL);
    ASSERT_EQ(AUTH_NO_PIN, start_auth_pin(&A, "", now), "PIN не задан — разрешить нечем");
    ASSERT_EQ(AUTH_NO_PIN, start_auth_pin(&A, "0000", now), "и любым PIN тоже");
    ASSERT_EQ(0, start_auth_session(&A), "разрешения нет");
}

void test_lockout(void) {
    printf("--- test_lockout ---\n");
    fresh("4821");
    for (int i = 0; i < AUTH_TRIES_MAX; i++)
        ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "0000", now), "неверный");
    ASSERT_EQ(AUTH_LOCKED_OUT, start_auth_pin(&A, "4821", now + 1000),
              "после пяти неверных — пауза, даже верный не принят");
    ASSERT_EQ(0, start_auth_session(&A), "разрешения нет");
    ASSERT_EQ(AUTH_LOCKED_OUT, start_auth_pin(&A, "4821", now + AUTH_LOCKOUT_MS - 1), "пауза ещё идёт");
    ASSERT_EQ(AUTH_OK, start_auth_pin(&A, "4821", now + AUTH_LOCKOUT_MS), "пауза кончилась — верный принят");

    fresh("4821");
    for (int i = 0; i < AUTH_TRIES_MAX - 1; i++) start_auth_pin(&A, "0000", now);
    ASSERT_EQ(AUTH_OK, start_auth_pin(&A, "4821", now), "четыре неверных, потом верный — принят");
    start_auth_on_lock_ack(&A);
    ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "0000", now), "счёт неверных начался заново");
    ASSERT_EQ(AUTH_OK, start_auth_pin(&A, "4821", now), "одна ошибка паузы не даёт");
}

void test_tokens(void) {
    printf("--- test_tokens ---\n");
    fresh("4821");
    uint8_t t1[AUTH_TOKEN_LEN], t2[AUTH_TOKEN_LEN];
    memset(t1, 0x11, sizeof(t1));
    memset(t2, 0x22, sizeof(t2));
    ASSERT_EQ(0, start_auth_token(&A, t1), "незнакомая метка — не доверенное");
    start_auth_add_token(&A, t1, "");
    ASSERT_EQ(1, A.dirty, "хранилище изменилось — записать во флеш");
    ASSERT_EQ(1, start_auth_token(&A, t1), "запомненная метка — доверенное");
    ASSERT_EQ(1, start_auth_session(&A), "доверенное устройство разрешает само");
    ASSERT_EQ(0, start_auth_token(&A, t2), "чужая метка — нет");

    /* Девятое устройство вытесняет самое старое */
    fresh("4821");
    uint8_t t[AUTH_TOKENS_MAX + 1][AUTH_TOKEN_LEN];
    for (int i = 0; i <= AUTH_TOKENS_MAX; i++) {
        memset(t[i], 0x30 + i, AUTH_TOKEN_LEN);
        start_auth_add_token(&A, t[i], "");
    }
    ASSERT_EQ(0, start_auth_token(&A, t[0]), "самая старая метка вытеснена");
    start_auth_init(&A, &A.store, 0);
    ASSERT_EQ(1, start_auth_token(&A, t[1]), "вторая осталась");
    start_auth_init(&A, &A.store, 0);
    ASSERT_EQ(1, start_auth_token(&A, t[AUTH_TOKENS_MAX]), "новая есть");
    start_auth_forget_tokens(&A);
    start_auth_init(&A, &A.store, 0);
    ASSERT_EQ(0, start_auth_token(&A, t[AUTH_TOKENS_MAX]), "забыть все — никого нет");
}

void test_set_pin(void) {
    printf("--- test_set_pin ---\n");
    fresh("4821");
    ASSERT_EQ(0, start_auth_set_pin(&A, "123"), "три цифры — мало");
    ASSERT_EQ(0, start_auth_set_pin(&A, "1234567"), "семь — много");
    ASSERT_EQ(0, start_auth_set_pin(&A, "12a4"), "только цифры");
    ASSERT_EQ(1, start_auth_set_pin(&A, "905531"), "шесть цифр");
    ASSERT_EQ(1, A.dirty, "записать во флеш");
    ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "4821", now), "старый больше не подходит");
    ASSERT_EQ(AUTH_OK, start_auth_pin(&A, "905531", now), "новый подходит");
}

void test_nano_reset_restores(void) {
    printf("--- test_nano_reset_restores ---\n");
    /* ADR-0048 п. 7: разрешение живёт, пока включена ESP32 */
    fresh("4821");
    frame(START_LOCK);
    start_auth_pin(&A, "4821", now);
    unlocks_over(10);
    frame(DRIVE);
    ASSERT_EQ(0, unlocks_over(1000), "едем — UNLOCK не нужен");
    nano_reset(START_LOCK);
    ASSERT_EQ(1, unlocks_over(10), "Nano сбросилась — UNLOCK сразу");
    frame(LOCKED);
    ASSERT_EQ(1, start_auth_session(&A), "разрешение продолжается");
}

void test_locked_from_elsewhere(void) {
    printf("--- test_locked_from_elsewhere ---\n");
    /* LOCK по USB с ноутбука: ESP32 его не видела, но телеметрия показала */
    fresh("4821");
    frame(START_LOCK);
    start_auth_pin(&A, "4821", now);
    unlocks_over(10);
    frame(DRIVE);
    frame(START_LOCK);                          /* без сброса Nano */
    ASSERT_EQ(0, unlocks_over(2000), "заблокировали не через ESP32 — разрешение не возвращается");
    ASSERT_EQ(0, start_auth_session(&A), "разрешение кончилось: машина главнее памяти ESP32");
    nano_reset(START_LOCK);
    ASSERT_EQ(0, unlocks_over(1000), "и после сброса Nano — тоже");

    fresh("4821");
    frame(START_LOCK);
    start_auth_pin(&A, "4821", now);
    unlocks_over(10);
    frame(DRIVE);
    start_auth_on_lock_ack(&A);                 /* LOCK из веба, Nano подтвердила */
    ASSERT_EQ(0, start_auth_session(&A), "разрешение кончилось");
    frame(START_LOCK);
    ASSERT_EQ(0, unlocks_over(1000), "UNLOCK не уходит");
}

void test_grace_after_power_off(void) {
    printf("--- test_grace_after_power_off ---\n");
    ASSERT_EQ(1, start_auth_grace(1, 1, 1, 100000, 100000 + 39 * 60, 40), "39 минут простоя — разрешение продолжается");
    ASSERT_EQ(1, start_auth_grace(1, 1, 1, 100000, 100000 + 40 * 60, 40), "ровно 40 — тоже");
    ASSERT_EQ(0, start_auth_grace(1, 1, 1, 100000, 100000 + 40 * 60 + 1, 40), "дольше 40 — заново");
    ASSERT_EQ(0, start_auth_grace(1, 1, 0, 100000, 100010, 40), "в прошлый раз запуск не был разрешён");
    ASSERT_EQ(0, start_auth_grace(0, 1, 1, 100000, 100010, 40), "часы стояли — время простоя неизвестно");
    ASSERT_EQ(0, start_auth_grace(1, 0, 1, 100000, 100010, 40), "запись испорчена");
    ASSERT_EQ(0, start_auth_grace(1, 1, 1, 100000, 99990, 40), "часы пошли назад — не верить");
    ASSERT_EQ(0, start_auth_grace(1, 1, 1, 100000, 100010, 0), "0 минут — прощения нет");

    /* Включение ESP32 в пределах прощения: первый же кадр Nano в START_LOCK —
       UNLOCK без PIN */
    auth_store_t s;
    memset(&s, 0, sizeof(s));
    strcpy(s.pin, "4821");
    start_auth_init(&A, &s, 1);
    now = 1000;
    nano_up = 300;
    start_auth_on_telemetry(&A, START_LOCK, nano_up);
    ASSERT_EQ(1, unlocks_over(10), "простой короткий — UNLOCK сам");
}

/* Смена PIN, забыть устройства, минуты прощения — по текущему PIN
   (страница /wifi). Проверка запуск не разрешает, неверные считаются
   вместе с неверными при разрешении: перебор через настройки не обходит
   паузу. */
void test_check_pin_for_settings(void) {
    printf("--- test_check_pin_for_settings ---\n");
    fresh("4821");
    frame(START_LOCK);
    ASSERT_EQ(AUTH_OK, start_auth_check_pin(&A, "4821", now), "верный PIN принят");
    ASSERT_EQ(0, start_auth_session(&A), "но запуск не разрешён");
    ASSERT_EQ(0, unlocks_over(1000), "UNLOCK не уходит");
    ASSERT_EQ(AUTH_WRONG, start_auth_check_pin(&A, "0000", now), "неверный");
    ASSERT_EQ(AUTH_WRONG, start_auth_check_pin(&A, NULL, now), "без PIN — неверный");

    fresh("4821");
    for (int i = 0; i < AUTH_TRIES_MAX - 1; i++) start_auth_check_pin(&A, "0000", now);
    ASSERT_EQ(AUTH_WRONG, start_auth_pin(&A, "1111", now), "пятый неверный — при разрешении");
    ASSERT_EQ(AUTH_LOCKED_OUT, start_auth_check_pin(&A, "4821", now + 1000), "пауза и для настроек");
    ASSERT_EQ(AUTH_OK, start_auth_check_pin(&A, "4821", now + AUTH_LOCKOUT_MS), "после паузы — снова");
    ASSERT_EQ(0, start_auth_session(&A), "запуск так и не разрешён");

    fresh(NULL);
    ASSERT_EQ(AUTH_NO_PIN, start_auth_check_pin(&A, "4821", now), "PIN не задан");
}

/* ADR-0048 п. 4: любую метку можно отозвать — значит, надо знать, какая
   чья. Подпись даёт браузер («Android Chrome»); в ней остаются только
   печатные ASCII без кавычек и обратной косой: страница /wifi выводит её
   в JSON как есть. */
void test_labels_and_revoke(void) {
    printf("--- test_labels_and_revoke ---\n");
    fresh("4821");
    uint8_t t1[AUTH_TOKEN_LEN], t2[AUTH_TOKEN_LEN], t3[AUTH_TOKEN_LEN];
    memset(t1, 0x11, sizeof(t1));
    memset(t2, 0x22, sizeof(t2));
    memset(t3, 0x33, sizeof(t3));
    start_auth_add_token(&A, t1, "Android Chrome");
    start_auth_add_token(&A, t2, "Win\"dows\\ \x01" "Fire\xd0\x9f" "fox");
    ASSERT_STR("Android Chrome", A.store.labels[0], "подпись сохранена");
    ASSERT_STR("Windows Firefox", A.store.labels[1], "кавычки, обратная косая, управляющие и не-ASCII выброшены");
    start_auth_add_token(&A, t3, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    ASSERT_STR("ABCDEFGHIJKLMNOPQRSTUVW", A.store.labels[2], "длинная обрезана до 23 знаков");

    A.dirty = 0;
    ASSERT_EQ(1, start_auth_revoke(&A, 0), "отозвать первую");
    ASSERT_EQ(1, A.dirty, "записать во флеш");
    ASSERT_EQ(0, start_auth_token(&A, t1), "отозванная больше не пропуск");
    ASSERT_EQ(1, start_auth_token(&A, t2), "остальные — пропуск");
    ASSERT_STR("", A.store.labels[0], "подпись стёрта");
    ASSERT_EQ(0, start_auth_revoke(&A, 0), "пустое место отозвать нельзя");
    ASSERT_EQ(0, start_auth_revoke(&A, AUTH_TOKENS_MAX), "за пределами — нельзя");
    start_auth_add_token(&A, t1, NULL);
    ASSERT_EQ(1, (A.store.used & 1u), "освободившееся место занято снова");
    ASSERT_STR("", A.store.labels[0], "без подписи — пусто");

    /* Девятая вытесняет самую старую — вместе с её подписью */
    fresh("4821");
    uint8_t t[AUTH_TOKENS_MAX + 1][AUTH_TOKEN_LEN];
    for (int i = 0; i < AUTH_TOKENS_MAX; i++) {
        memset(t[i], 0x40 + i, AUTH_TOKEN_LEN);
        start_auth_add_token(&A, t[i], "old");
    }
    memset(t[AUTH_TOKENS_MAX], 0x7F, AUTH_TOKEN_LEN);
    start_auth_add_token(&A, t[AUTH_TOKENS_MAX], "new");
    ASSERT_STR("new", A.store.labels[0], "подпись вытесненной заменена");
    start_auth_forget_tokens(&A);
    ASSERT_STR("", A.store.labels[1], "забыть все — подписи тоже");
}

/* «Запретить запуск» — явное действие человека. Доверенный телефон,
   переподключившись (погас экран, мигнул WiFi), не должен снимать запрет
   сам: метка при подключении (hello) после запрета не разрешает, только
   нажатие «Разрешить». После выключения ESP32 — снова как обычно. */
void test_hello_does_not_undo_lock(void) {
    printf("--- test_hello_does_not_undo_lock ---\n");
    uint8_t t1[AUTH_TOKEN_LEN];
    memset(t1, 0x11, sizeof(t1));

    /* Обычное включение: Nano в START_LOCK, доверенное устройство подключилось */
    fresh("4821");
    start_auth_add_token(&A, t1, "phone");
    frame(START_LOCK);
    frame(START_LOCK);
    ASSERT_EQ(1, start_auth_hello(&A, t1), "после включения метка разрешает при подключении");
    ASSERT_EQ(1, unlocks_over(10), "UNLOCK ушёл");
    frame(LOCKED);

    /* Запретили с пульта: Nano подтвердила LOCK */
    start_auth_on_lock_ack(&A);
    frame(START_LOCK);
    ASSERT_EQ(0, start_auth_hello(&A, t1), "переподключение после запрета — не разрешает");
    ASSERT_EQ(0, unlocks_over(1000), "UNLOCK не уходит");
    ASSERT_EQ(1, start_auth_token(&A, t1), "кнопка «Разрешить» с меткой — разрешает");
    ASSERT_EQ(1, unlocks_over(10), "UNLOCK ушёл");
    frame(LOCKED);
    start_auth_on_lock_ack(&A);
    frame(START_LOCK);
    ASSERT_EQ(AUTH_OK, start_auth_pin(&A, "4821", now), "и PIN — разрешает");
    frame(LOCKED);
    ASSERT_EQ(1, start_auth_hello(&A, t1), "после нового разрешения приветствие снова работает");

    /* Заблокировали мимо ESP32 (USB): то же самое */
    fresh("4821");
    start_auth_add_token(&A, t1, "phone");
    frame(START_LOCK);
    start_auth_hello(&A, t1);
    unlocks_over(10);
    frame(DRIVE);
    frame(START_LOCK);                          /* без сброса Nano */
    ASSERT_EQ(0, start_auth_hello(&A, t1), "заблокировали по USB — приветствие не разрешает");
    ASSERT_EQ(0, unlocks_over(1000), "UNLOCK не уходит");

    /* Новое включение ESP32 — запрет не помнится (ADR-0048 п. 7) */
    start_auth_init(&A, &A.store, 0);
    nano_reset(START_LOCK);
    ASSERT_EQ(1, start_auth_hello(&A, t1), "после включения ESP32 — снова само");
    ASSERT_EQ(0, start_auth_hello(&A, (const uint8_t *)"0123456789abcdef"), "чужая метка — нет");
}

int main(void) {
    test_pin();
    test_no_pin_set();
    test_lockout();
    test_tokens();
    test_set_pin();
    test_nano_reset_restores();
    test_locked_from_elsewhere();
    test_grace_after_power_off();
    test_check_pin_for_settings();
    test_labels_and_revoke();
    test_hello_does_not_undo_lock();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
