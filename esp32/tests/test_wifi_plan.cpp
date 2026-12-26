/**
 * @file test_wifi_plan.cpp
 * @brief Когда машина ищет домашнюю сеть (ADR-0058)
 *
 * Оболочка здесь — функция run(): такт 200 мс, как у задачи WiFi. Роутер
 * отвечает так, как задано в тесте. Коды причин — из esp_wifi_types_generic.h
 * ESP-IDF 5.5.3.
 */
#include <stdio.h>
#include <string.h>
#include "wifi_plan.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)
#define ASSERT_STR(exp, got, msg) do { if (strcmp((exp), (got)) == 0) pass++; else { \
    printf("  FAIL: %s (exp=\"%s\" got=\"%s\")\n", msg, (exp), (got)); fail++; } } while (0)

enum { ASSOC_LEAVE = 8, HANDSHAKE_4WAY = 15, BEACON_TIMEOUT = 200, NO_AP_FOUND = 201,
       AUTH_FAIL = 202, HANDSHAKE_TIMEOUT = 204, NO_AP_SECURITY = 210, NO_AP_AUTHMODE = 211 };

static wifi_plan_t P;
static uint32_t now;
static uint8_t  phones, moving;
static int connects, disconnects;      /* сколько раз велено за последний run() */
static int order[32], order_n;         /* к каким сетям, по порядку */
static uint32_t first_at;              /* когда велено подключиться в первый раз */

static void fresh(uint8_t nets) {
    now = 1000; phones = moving = 0; order_n = 0;
    wifi_plan_init(&P, nets, now);
}
/** Такты в течение ms; answer — код, которым кончается каждая попытка через 2 с; 0 — роутер молчит */
static void run(uint32_t ms, uint8_t answer) {
    connects = disconnects = 0; first_at = 0;
    uint32_t end = now + ms, answer_at = 0;
    int waiting = 0;
    while ((int32_t)(end - now) > 0) {
        now += 200;
        if (waiting && answer && (int32_t)(now - answer_at) >= 0) { waiting = 0; wifi_plan_lost(&P, answer, now); }
        switch (wifi_plan_tick(&P, now, phones, moving)) {
        case WIFI_DO_CONNECT:
            connects++;
            if (!first_at) first_at = now;
            if (order_n < 32) order[order_n++] = P.idx;
            waiting = 1; answer_at = now + 2000;
            break;
        case WIFI_DO_DISCONNECT: disconnects++; waiting = 0; break;
        default: break;
        }
    }
}
/** До первого «подключиться» и сразу адрес от роутера */
static void online(void) {
    while (wifi_plan_tick(&P, now, phones, moving) != WIFI_DO_CONNECT) now += 200;
    wifi_plan_joined(&P);
    now += 800;
    wifi_plan_got_ip(&P, 0, now);
}

void test_no_networks(void) {
    printf("--- test_no_networks ---\n");
    fresh(0);
    run(120000, NO_AP_FOUND);
    ASSERT_EQ(0, connects, "сетей нет — искать нечего");
    ASSERT_EQ(WIFI_PLAN_NONE, P.state, "состояние — сетей нет");
}

void test_first_connect(void) {
    printf("--- test_first_connect ---\n");
    fresh(1);
    ASSERT_EQ(WIFI_DO_CONNECT, wifi_plan_tick(&P, now, 0, moving), "после включения — сразу");
    ASSERT_EQ(WIFI_PLAN_CONNECTING, P.state, "подключается");
    ASSERT_EQ(WIFI_DO_NOTHING, wifi_plan_tick(&P, now + 200, 0, moving), "второй раз не велит");
    wifi_plan_joined(&P);
    wifi_plan_got_ip(&P, 0, now + 1000);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "в сети");
    ASSERT_EQ(WIFI_FAIL_NONE, P.fail[0], "причины неудачи нет");
    now += 1000;
    run(600000, NO_AP_FOUND);
    ASSERT_EQ(0, connects + disconnects, "в сети — ничего не делать");
}

void test_tries_and_pauses(void) {
    printf("--- test_tries_and_pauses ---\n");
    fresh(2);
    run(12000, NO_AP_FOUND);
    ASSERT_EQ(4, connects, "круг: две попытки у каждой из двух сетей");
    ASSERT_EQ(0, order[0], "сначала первая сеть");
    ASSERT_EQ(0, order[1], "она же ещё раз");
    ASSERT_EQ(1, order[2], "потом вторая");
    ASSERT_EQ(1, order[3], "она же ещё раз");
    ASSERT_EQ(0, disconnects, "роутер сам кончил попытку — отключаться не от чего");
    ASSERT_EQ(WIFI_FAIL_NOT_FOUND, P.fail[0], "причина — сеть не видна");
    ASSERT_EQ(NO_AP_FOUND, P.reason[1], "и код драйвера");

    /* Паузы между кругами: 5, 10, 20, 40, 60, 60 с */
    static const uint32_t PAUSE[] = { 5000, 10000, 20000, 40000, 60000, 60000 };
    fresh(1);
    for (unsigned i = 0; i < sizeof(PAUSE) / sizeof(PAUSE[0]); i++) {
        for (int k = 0; k < WIFI_PLAN_TRIES; k++) {
            ASSERT_EQ(WIFI_DO_CONNECT, wifi_plan_tick(&P, now, 0, moving), "в срок — ищет");
            now += 2000;
            wifi_plan_lost(&P, NO_AP_FOUND, now);
            ASSERT_EQ(k + 1 < WIFI_PLAN_TRIES ? WIFI_PLAN_SETTLE_MS : PAUSE[i], P.pause_ms, "пауза");
            ASSERT_EQ(WIFI_DO_NOTHING, wifi_plan_tick(&P, now + P.pause_ms - 1, 0, moving), "раньше срока не ищет");
            now += P.pause_ms;
        }
    }
}

void test_silent_router(void) {
    printf("--- test_silent_router ---\n");
    fresh(1);
    ASSERT_EQ(WIFI_DO_CONNECT, wifi_plan_tick(&P, now, 0, moving), "попытка");
    ASSERT_EQ(WIFI_DO_NOTHING, wifi_plan_tick(&P, now + WIFI_PLAN_TRY_MS - 1, 0, moving), "ждём ответа");
    ASSERT_EQ(WIFI_DO_DISCONNECT, wifi_plan_tick(&P, now + WIFI_PLAN_TRY_MS, 0, moving), "молчит — отключиться");
    ASSERT_EQ(WIFI_FAIL_REFUSED, P.fail[0], "роутер не ответил");
    ASSERT_EQ(0, P.reason[0], "кода нет");
    now += WIFI_PLAN_TRY_MS;
    wifi_plan_lost(&P, ASSOC_LEAVE, now + 50);          /* эхо нашего же отключения */
    ASSERT_EQ(1, P.tries, "эхо — не вторая неудача");
    ASSERT_EQ(WIFI_DO_NOTHING, wifi_plan_tick(&P, now + WIFI_PLAN_SETTLE_MS - 1, 0, moving), "отключение успевает закончиться");
    ASSERT_EQ(WIFI_DO_CONNECT, wifi_plan_tick(&P, now + WIFI_PLAN_SETTLE_MS, 0, moving), "вторая попытка");
    now += WIFI_PLAN_SETTLE_MS;
    wifi_plan_lost(&P, ASSOC_LEAVE, now + 100);         /* эхо опоздало */
    ASSERT_EQ(WIFI_PLAN_CONNECTING, P.state, "опоздавшее эхо новую попытку не срывает");

    /* Роутер принял, но адреса не дал */
    wifi_plan_joined(&P);
    ASSERT_EQ(WIFI_DO_DISCONNECT, wifi_plan_tick(&P, now + WIFI_PLAN_TRY_MS, 0, moving), "адреса нет — отключиться");
    ASSERT_EQ(WIFI_FAIL_NO_ADDRESS, P.fail[0], "причина — роутер не дал адрес");
}

void test_phone_on_own_ap(void) {
    printf("--- test_phone_on_own_ap ---\n");
    fresh(1);
    ASSERT_EQ(WIFI_DO_CONNECT, wifi_plan_tick(&P, now, 0, moving), "первая попытка — сразу");
    phones = 1;                                         /* телефон подключился, пока она шла */
    wifi_plan_lost(&P, NO_AP_FOUND, now + 2000);
    now += 2000;
    run(600000, NO_AP_FOUND);
    ASSERT_EQ(0, connects, "телефон на точке доступа — сеть не ищем: E-STOP не должен замирать");
    ASSERT_EQ(WIFI_PLAN_HELD, P.state, "и это видно в состоянии");
    phones = 0;
    run(400, 0);
    ASSERT_EQ(1, connects, "телефон ушёл — ищем");

    /* Связь с домашней сетью пропала, а телефон — на точке доступа */
    fresh(1);
    online();
    phones = 2;
    run(5000, 0);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "телефон на точке доступа домашней сети не мешает");
    wifi_plan_lost(&P, BEACON_TIMEOUT, now);
    run(60000, NO_AP_FOUND);
    ASSERT_EQ(0, connects, "и после обрыва не ищем, пока он там");
    ASSERT_EQ(WIFI_PLAN_HELD, P.state, "поиск отложен");
}

void test_lost_and_back(void) {
    printf("--- test_lost_and_back ---\n");
    fresh(3);
    /* Первая сеть не видна, работает вторая */
    ASSERT_EQ(WIFI_DO_CONNECT, wifi_plan_tick(&P, now, 0, moving), "первая");
    wifi_plan_lost(&P, NO_AP_FOUND, now); now += 400;
    wifi_plan_tick(&P, now, 0, moving);
    wifi_plan_lost(&P, NO_AP_FOUND, now); now += 400;
    online();
    ASSERT_EQ(1, P.idx, "подключились ко второй");
    ASSERT_EQ(0, P.lost, "обрывов не было");
    now += 100000;
    wifi_plan_lost(&P, BEACON_TIMEOUT, now);
    ASSERT_EQ(1, P.lost, "обрыв посчитан");
    ASSERT_EQ(WIFI_FAIL_SIGNAL, P.fail[1], "причина — роутер пропал");
    order_n = 0;
    run(400, 0);
    ASSERT_EQ(1, connects, "сразу снова");
    ASSERT_EQ(1, order[0], "к той же сети");
    wifi_plan_got_ip(&P, 0, now);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "вернулись");
    ASSERT_EQ(WIFI_FAIL_NONE, P.fail[1], "причина снята");
    ASSERT_EQ(1, P.lost, "счёт обрывов остаётся");
}

void test_last_good_first(void) {
    printf("--- test_last_good_first ---\n");
    fresh(3);
    for (int i = 0; i < 2; i++) {                       /* первая сеть не видна */
        while (wifi_plan_tick(&P, now, 0, 0) != WIFI_DO_CONNECT) now += 200;
        wifi_plan_lost(&P, NO_AP_FOUND, now);
    }
    online();
    ASSERT_EQ(1, P.idx, "в сети — вторая");
    wifi_plan_lost(&P, BEACON_TIMEOUT, now);
    order_n = 0;
    run(16000, NO_AP_FOUND);
    ASSERT_EQ(6, order_n, "круг — все три сети");
    ASSERT_EQ(1, order[0], "первой — та, где были");
    ASSERT_EQ(2, order[2], "потом следующая");
    ASSERT_EQ(0, order[4], "и первая из списка");

    /* Поиск прервал телефон на точке доступа; ушёл — снова с той, где были */
    fresh(2);
    online();
    wifi_plan_lost(&P, BEACON_TIMEOUT, now);
    order_n = 0;
    run(6000, NO_AP_FOUND);
    ASSERT_EQ(1, order[order_n - 1], "дошли до второй сети");
    phones = 1;
    run(30000, NO_AP_FOUND);
    ASSERT_EQ(WIFI_PLAN_HELD, P.state, "поиск отложен");
    phones = 0; order_n = 0;
    run(400, 0);
    ASSERT_EQ(1, connects, "телефон ушёл — ищем");
    ASSERT_EQ(0, order[0], "с последней удачной сети, а не с места остановки");
}

void test_person_asked(void) {
    printf("--- test_person_asked ---\n");
    /* Сеть сохраняют со страницы, открытой через точку доступа: телефон — на ней */
    fresh(0);
    phones = 1;
    run(10000, 0);
    wifi_plan_set_nets(&P, 1, now);
    run(400, 0);
    ASSERT_EQ(1, connects, "человек попросил — телефон не помеха");
    wifi_plan_lost(&P, HANDSHAKE_4WAY, now);
    ASSERT_EQ(WIFI_FAIL_PASSWORD, P.fail[0], "неверный пароль назван");
    run(400, 0);
    ASSERT_EQ(1, connects, "вторая попытка — тоже");
    wifi_plan_lost(&P, HANDSHAKE_TIMEOUT, now);
    run(300000, 0);
    ASSERT_EQ(0, connects, "круг кончился — дальше ждём, пока телефон уйдёт");
    ASSERT_EQ(WIFI_FAIL_PASSWORD, P.fail[0], "причина остаётся на странице");
    wifi_plan_retry(&P, now);
    run(400, 0);
    ASSERT_EQ(1, connects, "«Подключиться сейчас»");
    wifi_plan_got_ip(&P, 0, now);
    wifi_plan_retry(&P, now);
    run(2000, 0);
    ASSERT_EQ(0, connects + disconnects, "уже в сети — кнопка ничего не рвёт");

    /* Нажали, пока шла обычная попытка, и на точке доступа телефон */
    fresh(1);
    wifi_plan_tick(&P, now, 0, moving);
    phones = 1;
    wifi_plan_retry(&P, now);
    wifi_plan_lost(&P, NO_AP_FOUND, now + 1500);
    now += 1500;
    run(400, 0);
    ASSERT_EQ(1, connects, "вторая попытка идёт: её попросил человек");

    /* Нажали на стоянке и поехали */
    wifi_plan_lost(&P, NO_AP_FOUND, now);
    wifi_plan_retry(&P, now);
    moving = 1;
    run(60000, NO_AP_FOUND);
    ASSERT_EQ(0, connects, "на ходу с телефоном на точке доступа не ищем и по просьбе");
    moving = 0;
    run(400, 0);
    ASSERT_EQ(1, connects, "остановились — просьба в силе");
    fresh(1);
    moving = 1;
    run(400, 0);
    ASSERT_EQ(1, connects, "без телефона на точке доступа ехать поиску не мешает");
}

void test_reason_per_network(void) {
    printf("--- test_reason_per_network ---\n");
    fresh(2);
    phones = 1;
    wifi_plan_set_nets(&P, 2, now);                     /* дома ввели неверный пароль, вторая сеть — дача */
    for (int i = 0; i < 4; i++) {
        while (wifi_plan_tick(&P, now, phones, moving) != WIFI_DO_CONNECT) now += 200;
        wifi_plan_lost(&P, P.idx == 0 ? HANDSHAKE_4WAY : NO_AP_FOUND, now + 2000);
        now += 2000;
    }
    ASSERT_EQ(0, P.idx, "круг кончился — на странице снова первая сеть");
    ASSERT_EQ(WIFI_FAIL_PASSWORD, P.fail[0], "у неё — неверный пароль");
    ASSERT_EQ(HANDSHAKE_4WAY, P.reason[0], "и его код");
    ASSERT_EQ(WIFI_FAIL_NOT_FOUND, P.fail[1], "а не видна — вторая");
    wifi_plan_set_nets(&P, 3, now);
    ASSERT_EQ(WIFI_FAIL_NONE, P.fail[0] + P.fail[1], "список сменили — прежние причины не про эти сети");
    wifi_plan_init(&P, 200, now);
    ASSERT_EQ(WIFI_PLAN_NETS_MAX, P.nets, "больше сетей, чем мест, не бывает");
}

void test_change_while_online(void) {
    printf("--- test_change_while_online ---\n");
    fresh(1);
    online();
    wifi_plan_set_nets(&P, 2, now);
    ASSERT_EQ(WIFI_DO_NOTHING, wifi_plan_tick(&P, now + WIFI_PLAN_LEAVE_MS - 1, 0, moving), "странице — получить ответ");
    ASSERT_EQ(WIFI_DO_DISCONNECT, wifi_plan_tick(&P, now + WIFI_PLAN_LEAVE_MS, 0, moving), "потом — отключиться");
    now += WIFI_PLAN_LEAVE_MS;
    wifi_plan_lost(&P, ASSOC_LEAVE, now);
    ASSERT_EQ(0, P.lost, "своё отключение — не обрыв");
    order_n = 0;
    run(400, 0);
    ASSERT_EQ(1, connects, "новая сеть");
    ASSERT_EQ(0, order[0], "она первая в списке");
    wifi_plan_got_ip(&P, 0, now);

    wifi_plan_set_nets(&P, 0, now);
    run(3000, 0);
    ASSERT_EQ(1, disconnects, "«Забыть все сети» — отключиться");
    ASSERT_EQ(0, connects, "и больше не искать");
    ASSERT_EQ(WIFI_PLAN_NONE, P.state, "сетей нет");

    /* Список сменили посреди попытки */
    fresh(1);
    wifi_plan_tick(&P, now, 0, moving);
    wifi_plan_set_nets(&P, 1, now);
    run(3000, 0);
    ASSERT_EQ(1, disconnects, "прежняя попытка прервана");
    ASSERT_EQ(1, connects, "и начата новая");
}

void test_same_subnet(void) {
    printf("--- test_same_subnet ---\n");
    fresh(1);
    wifi_plan_tick(&P, now, 0, moving);
    wifi_plan_got_ip(&P, 1, now);
    run(600000, 0);
    ASSERT_EQ(1, disconnects, "адреса те же, что у точки доступа, — отключиться");
    ASSERT_EQ(0, connects, "и не пробовать снова: ответ не изменится");
    ASSERT_EQ(WIFI_PLAN_STOPPED, P.state, "остановлено");
    ASSERT_EQ(WIFI_FAIL_SAME_SUBNET, P.fail[0], "причина названа");
    wifi_plan_retry(&P, now);
    run(400, 0);
    ASSERT_EQ(1, connects, "человек попросил — пробуем: роутер могли перенастроить");

    /* Адреса — как в lwIP: первый байт адреса — младший */
    #define IP(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
    const uint32_t M24 = IP(255, 255, 255, 0), M16 = IP(255, 255, 0, 0), AP = IP(192, 168, 4, 1);
    ASSERT_EQ(1, wifi_same_subnet(IP(192, 168, 4, 57), M24, AP, M24), "192.168.4.x — те же адреса");
    ASSERT_EQ(0, wifi_same_subnet(IP(192, 168, 31, 247), M24, AP, M24), "192.168.31.x — другие");
    ASSERT_EQ(1, wifi_same_subnet(IP(192, 168, 31, 247), M16, AP, M24), "широкая маска накрывает точку доступа");
    ASSERT_EQ(0, wifi_same_subnet(IP(10, 0, 4, 1), M24, AP, M24), "10.0.4.x — другие");
}

void test_reasons(void) {
    printf("--- test_reasons ---\n");
    static const struct { uint8_t reason, fail; } R[] = {
        { NO_AP_FOUND, WIFI_FAIL_NOT_FOUND }, { 212, WIFI_FAIL_NOT_FOUND },
        { NO_AP_SECURITY, WIFI_FAIL_SECURITY }, { NO_AP_AUTHMODE, WIFI_FAIL_SECURITY },
        { HANDSHAKE_4WAY, WIFI_FAIL_PASSWORD }, { HANDSHAKE_TIMEOUT, WIFI_FAIL_PASSWORD },
        { AUTH_FAIL, WIFI_FAIL_PASSWORD }, { BEACON_TIMEOUT, WIFI_FAIL_SIGNAL },
        { 2, WIFI_FAIL_REFUSED }, { 5, WIFI_FAIL_REFUSED }, { 205, WIFI_FAIL_REFUSED }, { 0, WIFI_FAIL_REFUSED } };
    for (unsigned i = 0; i < sizeof(R) / sizeof(R[0]); i++)
        ASSERT_EQ(R[i].fail, wifi_fail_of(R[i].reason), "код драйвера → причина");
    ASSERT_STR("", wifi_fail_text(WIFI_FAIL_NONE), "нет причины — нет текста");
    for (int f = WIFI_FAIL_NOT_FOUND; f <= WIFI_FAIL_SAME_SUBNET; f++)
        ASSERT_EQ(1, wifi_fail_text((uint8_t)f)[0] != 0, "у каждой причины есть слова");
    ASSERT_STR("", wifi_fail_text(99), "чужое число не роняет");
}

void test_time_wrap(void) {
    printf("--- test_time_wrap ---\n");
    fresh(1);
    now = 0xFFFFFFFFu - 3000u;                          /* счётчик миллисекунд перейдёт через ноль */
    wifi_plan_init(&P, 1, now);
    run(11000, NO_AP_FOUND);
    ASSERT_EQ(3, connects, "две попытки, пауза 5 с и третья — счётчик через ноль не мешает");
}

int main(void) {
    printf("=== test_wifi_plan ===\n");
    test_no_networks();
    test_first_connect();
    test_tries_and_pauses();
    test_silent_router();
    test_phone_on_own_ap();
    test_lost_and_back();
    test_last_good_first();
    test_person_asked();
    test_reason_per_network();
    test_change_while_online();
    test_same_subnet();
    test_reasons();
    test_time_wrap();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
