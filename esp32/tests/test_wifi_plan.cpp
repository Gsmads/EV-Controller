/**
 * @file test_wifi_plan.cpp
 * @brief Когда машина ищет домашнюю сеть (ADR-0058)
 *
 * Оболочка здесь — функция run(): такт 200 мс, как у задачи WiFi. Роутер
 * отвечает так, как задано в тесте. Коды причин — из esp_wifi_types_generic.h
 * ESP-IDF 5.5.3. В конце — случайные последовательности против модели
 * драйвера: что он делает с командами не вовремя, взято из его исходников.
 */
#include <stdio.h>
#include <string.h>
#include "wifi_plan.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a) == (b)) pass++; else { \
    printf("  FAIL: %s (exp=%ld got=%ld)\n", msg, (long)(a), (long)(b)); fail++; } } while (0)
#define ASSERT_STR(exp, got, msg) do { if (strcmp((exp), (got)) == 0) pass++; else { \
    printf("  FAIL: %s (exp=\"%s\" got=\"%s\")\n", msg, (exp), (got)); fail++; } } while (0)

enum { AUTH_LEAVE = 3, ASSOC_LEAVE = 8, HANDSHAKE_4WAY = 15, STA_LEAVING = 36, BEACON_TIMEOUT = 200,
       NO_AP_FOUND = 201, AUTH_FAIL = 202, HANDSHAKE_TIMEOUT = 204, NO_AP_SECURITY = 210, NO_AP_AUTHMODE = 211 };

static wifi_plan_t P;
static wifi_plan_in_t IN;
static uint32_t now;
static int connects, disconnects;      /* сколько раз велено за последний run() */
static int order[64], order_n;         /* к каким сетям, по порядку */
static uint32_t search_ms;             /* сколько за последний run() шла попытка */

static wifi_action_t tick(uint32_t t) { return wifi_plan_tick(&P, t, &IN); }
static void fresh(uint8_t nets) {
    now = 100000; order_n = 0;
    memset(&IN, 0, sizeof(IN));
    wifi_plan_init(&P, nets, now);
}
/** Такты в течение ms; answer — код, которым кончается каждая попытка через 2 с; 0 — роутер молчит */
static void run(uint32_t ms, uint8_t answer) {
    connects = disconnects = 0; search_ms = 0;
    uint32_t end = now + ms, answer_at = 0;
    int waiting = 0;
    while ((int32_t)(end - now) > 0) {
        now += 200;
        if (waiting) search_ms += 200;
        if (waiting && answer && (int32_t)(now - answer_at) >= 0) { waiting = 0; wifi_plan_lost(&P, answer, now); }
        switch (tick(now)) {
        case WIFI_DO_CONNECT:
            connects++;
            if (order_n < 64) order[order_n++] = P.idx;
            waiting = 1; answer_at = now + 2000;
            break;
        case WIFI_DO_DISCONNECT: disconnects++; waiting = 0; break;
        default: break;
        }
    }
}
/** До ближайшего «подключиться» */
static void until_connect(void) { while (tick(now) != WIFI_DO_CONNECT) now += 200; }
/** Подключиться: до первой попытки и сразу адрес от роутера */
static void online(void) {
    until_connect();
    wifi_plan_joined(&P);
    now += 2800;
    wifi_plan_got_ip(&P, WIFI_IP_OK, now);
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
    ASSERT_EQ(WIFI_DO_CONNECT, tick(now), "после включения — сразу");
    ASSERT_EQ(WIFI_PLAN_CONNECTING, P.state, "подключается");
    ASSERT_EQ(WIFI_DO_NOTHING, tick(now + 200), "второй раз не велит");
    wifi_plan_joined(&P);
    wifi_plan_got_ip(&P, WIFI_IP_OK, now + 1000);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "в сети");
    ASSERT_EQ(WIFI_FAIL_NONE, P.fail[0], "причины неудачи нет");
    now += 1000;
    IN.linked = 1;
    run(600000, NO_AP_FOUND);
    ASSERT_EQ(0, connects + disconnects, "в сети — ничего не делать");
}

void test_tries_and_pauses(void) {
    printf("--- test_tries_and_pauses ---\n");
    fresh(2);
    run(10000, HANDSHAKE_TIMEOUT);
    ASSERT_EQ(4, connects, "роутер сорвал вход — по две попытки у каждой сети");
    ASSERT_EQ(0, order[0], "сначала первая сеть");
    ASSERT_EQ(0, order[1], "она же ещё раз");
    ASSERT_EQ(1, order[2], "потом вторая");
    ASSERT_EQ(1, order[3], "она же ещё раз");
    ASSERT_EQ(0, disconnects, "роутер сам кончил попытку — отключаться не от чего");
    fresh(2);
    run(6000, NO_AP_FOUND);
    ASSERT_EQ(2, connects, "сеть не видна — вторая попытка ни к чему, дальше следующая");
    ASSERT_EQ(1, order[1], "следующая");
    ASSERT_EQ(WIFI_FAIL_NOT_FOUND, P.fail[0], "причина — сеть не видна");
    ASSERT_EQ(NO_AP_FOUND, P.reason[1], "и код драйвера");

    static const uint32_t PAUSE[] = { 2000, 4000, 8000, 16000, 32000, 60000, 60000 };
    fresh(1);
    for (unsigned i = 0; i < sizeof(PAUSE) / sizeof(PAUSE[0]); i++) {
        ASSERT_EQ(WIFI_DO_CONNECT, tick(now), "в срок — ищет");
        now += 2000;
        wifi_plan_lost(&P, NO_AP_FOUND, now);
        ASSERT_EQ(PAUSE[i], P.pause_ms, "пауза между кругами");
        ASSERT_EQ(WIFI_DO_NOTHING, tick(now + P.pause_ms - 1), "раньше срока не ищет");
        now += P.pause_ms;
    }
}

void test_silent_router(void) {
    printf("--- test_silent_router ---\n");
    fresh(1);
    ASSERT_EQ(WIFI_DO_CONNECT, tick(now), "попытка");
    ASSERT_EQ(WIFI_DO_NOTHING, tick(now + WIFI_PLAN_TRY_MS - 1), "ждём ответа");
    ASSERT_EQ(WIFI_DO_DISCONNECT, tick(now + WIFI_PLAN_TRY_MS), "молчит — отключиться");
    ASSERT_EQ(WIFI_FAIL_REFUSED, P.fail[0], "роутер не ответил");
    ASSERT_EQ(0, P.reason[0], "кода нет");
    now += WIFI_PLAN_TRY_MS;
    wifi_plan_lost(&P, ASSOC_LEAVE, now + 50);          /* эхо нашего же отключения */
    ASSERT_EQ(1, P.tries, "эхо — не вторая неудача");
    ASSERT_EQ(WIFI_DO_NOTHING, tick(now + WIFI_PLAN_SETTLE_MS - 1), "отключение успевает закончиться");
    ASSERT_EQ(WIFI_DO_CONNECT, tick(now + WIFI_PLAN_SETTLE_MS), "вторая попытка");
    now += WIFI_PLAN_SETTLE_MS;
    /* Эхо опоздало: у драйвера оно 8, 3 или 36 — смотря что он делал */
    static const uint8_t ECHO[] = { ASSOC_LEAVE, AUTH_LEAVE, STA_LEAVING };
    for (unsigned i = 0; i < sizeof(ECHO); i++) {
        wifi_plan_lost(&P, ECHO[i], now + 100);
        ASSERT_EQ(WIFI_PLAN_CONNECTING, P.state, "опоздавшее эхо новую попытку не срывает");
    }
    wifi_plan_joined(&P);
    ASSERT_EQ(WIFI_DO_DISCONNECT, tick(now + WIFI_PLAN_TRY_MS), "роутер принял, но адреса нет — отключиться");
    ASSERT_EQ(WIFI_FAIL_NO_ADDRESS, P.fail[0], "причина — роутер не дал адрес");

    fresh(1);
    tick(now);
    wifi_plan_lost(&P, 0, now);
    ASSERT_EQ(WIFI_PLAN_PAUSE, P.state, "драйвер попытку не начал — это неудача сразу");
}

/* Роутер не отвечает на вход: неверный пароль или слабый сигнал. Поиск — 4,5 с
   (11 каналов по 120 мс, три по 360, между ними 14 раз по 150 на своём), вход —
   до секунды, и ещё 10 с драйвер ждёт роутера («start 10s connect timer for 4
   way handshake», libnet80211 5.5.3). Почему не вышло, знает только он */
void test_slow_handshake(void) {
    printf("--- test_slow_handshake ---\n");
    fresh(1);
    until_connect();
    int early = 0;
    for (uint32_t t0 = now; now - t0 < 15500u; now += 100) early += tick(now) != WIFI_DO_NOTHING;
    ASSERT_EQ(0, early, "сдаётся драйвер, а не мы");
    wifi_plan_lost(&P, HANDSHAKE_TIMEOUT, now);
    ASSERT_EQ(WIFI_FAIL_HANDSHAKE, P.fail[0], "и причина — его, а не «роутер не ответил»");
}

void test_pult_on_the_move(void) {
    printf("--- test_pult_on_the_move ---\n");
    /* Домашней сети нет, пульт открыт через точку доступа, машина едет */
    fresh(1);
    IN.pults = 1; IN.moving = 1;
    run(600000, NO_AP_FOUND);
    ASSERT_EQ(0, connects, "на ходу при пульте на точке доступа не ищем: E-STOP не запаздывает");
    ASSERT_EQ(WIFI_PLAN_HELD, P.state, "и это видно в состоянии");
    IN.moving = 0;
    run(4000, 0);
    ASSERT_EQ(0, connects, "притормозила — ещё не остановилась");
    run(1400, 0);
    ASSERT_EQ(1, connects, "стоит — ищем");
    IN.moving = 1;
    now += 200;
    ASSERT_EQ(WIFI_DO_DISCONNECT, tick(now), "поехала — начатый поиск оборвать");
    ASSERT_EQ(WIFI_FAIL_NONE, P.fail[0], "оборванный поиск — не неудача сети");

    /* Роутер уже принял: по каналам радио больше не ходит, досмотреть до адреса */
    fresh(1);
    until_connect();
    wifi_plan_joined(&P);
    IN.pults = 1; IN.moving = 1;
    ASSERT_EQ(WIFI_DO_NOTHING, tick(now + 200), "роутер принял — не рвать");
    wifi_plan_got_ip(&P, WIFI_IP_OK, now + 900);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "в сети");

    /* Сеть сменили посреди поиска и сразу поехали */
    fresh(1);
    until_connect();
    wifi_plan_set_nets(&P, 1, now);
    IN.pults = 1; IN.moving = 1;
    ASSERT_EQ(WIFI_DO_DISCONNECT, tick(now + 200), "поиск прежней сети оборвать сразу, не через секунду");

    /* Десять минут «10 с едем, 2 с стоим» */
    fresh(1);
    IN.pults = 1;
    uint32_t moving_search = 0;
    int total = 0;
    for (int i = 0; i < 50; i++) {
        IN.moving = 1; run(10000, 0); moving_search += search_ms; total += connects;
        IN.moving = 0; run(2000, 0); total += connects;
    }
    ASSERT_EQ(0, total, "короткие остановки поиск не запускают");
    ASSERT_EQ(0, moving_search, "и на ходу он не идёт");
    /* То же с остановками по 8 с: не чаще, чем велят паузы */
    total = 0; moving_search = 0;
    for (int i = 0; i < 33; i++) {
        IN.moving = 1; run(10000, 0); moving_search += search_ms; total += connects;
        IN.moving = 0; run(8000, 0); total += connects;
    }
    ASSERT_EQ(1, total <= 12, "остановки не сбрасывают растущую паузу");
    ASSERT_EQ(1, moving_search <= 200u * 12u, "после трогания поиск живёт не дольше такта");
}

void test_pult_left(void) {
    printf("--- test_pult_left ---\n");
    fresh(1);
    IN.pults = 1; IN.moving = 1;
    run(2000, 0);
    IN.pults = 0;                                       /* телефон переподключается к точке доступа */
    run(WIFI_PLAN_PULT_MS - 1000, 0);
    ASSERT_EQ(0, connects, "пульт пропал на ходу — эфир для него свободен");
    run(2000, 0);
    ASSERT_EQ(1, connects, "не вернулся — ищем и на ходу");

    /* Забытый планшет на точке доступа — без пульта, его здесь нет вовсе */
    fresh(1);
    IN.moving = 1;
    online();
    wifi_plan_lost(&P, BEACON_TIMEOUT, now);
    run(400, 0);
    ASSERT_EQ(1, connects, "домашняя сеть пропала на ходу — вернуть сразу: там пульт с E-STOP");
}

void test_standing_with_pult(void) {
    printf("--- test_standing_with_pult ---\n");
    fresh(1);
    IN.pults = 1;
    run(120000, NO_AP_FOUND);
    ASSERT_EQ(1, connects >= 5 && connects <= 7, "на стоянке ищем и при пульте на точке доступа, но всё реже");
    ASSERT_EQ(1, search_ms <= 14000u, "поиск — малая часть времени");
}

void test_lost_and_back(void) {
    printf("--- test_lost_and_back ---\n");
    fresh(3);
    until_connect(); now += 2800;
    wifi_plan_lost(&P, NO_AP_FOUND, now);               /* первая сеть не видна, работает вторая */
    online();
    ASSERT_EQ(1, P.idx, "подключились ко второй");
    ASSERT_EQ(0, P.lost, "обрывов не было");
    now += 100000;
    wifi_plan_lost(&P, BEACON_TIMEOUT, now);
    ASSERT_EQ(1, P.lost, "обрыв посчитан");
    ASSERT_EQ(WIFI_FAIL_SIGNAL, P.fail[1], "причина — роутер пропал");
    order_n = 0;
    run(8000, NO_AP_FOUND);
    ASSERT_EQ(3, order_n, "круг — все три сети");
    ASSERT_EQ(1, order[0], "первой — та, где были");
    ASSERT_EQ(2, order[1], "потом следующая");
    ASSERT_EQ(0, order[2], "и первая из списка");
    until_connect();
    ASSERT_EQ(1, P.idx, "новый круг — снова с неё");
    now += 2800;
    wifi_plan_got_ip(&P, WIFI_IP_OK, now);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "вернулись");
    ASSERT_EQ(WIFI_FAIL_NONE, P.fail[1], "причина снята");
    ASSERT_EQ(1, P.lost, "счёт обрывов остаётся");
}

void test_person_retry(void) {
    printf("--- test_person_retry ---\n");
    fresh(1);
    run(60000, NO_AP_FOUND);
    until_connect(); now += 2800;
    wifi_plan_lost(&P, NO_AP_FOUND, now);
    ASSERT_EQ(1, P.pause_ms >= 16000u, "пауза успела вырасти");
    wifi_plan_retry(&P, now);
    run(400, 0);
    ASSERT_EQ(1, connects, "«Подключиться сейчас» — паузу не ждёт");
    wifi_plan_retry(&P, now);
    run(2000, 0);
    ASSERT_EQ(0, connects + disconnects, "уже ищет — кнопка ничего не рвёт");
    wifi_plan_got_ip(&P, WIFI_IP_OK, now);
    IN.linked = 1;
    wifi_plan_retry(&P, now);
    run(2000, 0);
    ASSERT_EQ(0, connects + disconnects, "уже в сети — тоже");
}

void test_reason_per_network(void) {
    printf("--- test_reason_per_network ---\n");
    fresh(2);
    wifi_plan_set_nets(&P, 2, now);                     /* дома ввели неверный пароль, вторая сеть — дача */
    for (int i = 0; i < 3; i++) {
        until_connect();
        now += 2800;
        wifi_plan_lost(&P, P.idx == 0 ? HANDSHAKE_4WAY : NO_AP_FOUND, now);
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
    ASSERT_EQ(WIFI_DO_NOTHING, tick(now + WIFI_PLAN_LEAVE_MS - 1), "странице — получить ответ");
    ASSERT_EQ(WIFI_DO_DISCONNECT, tick(now + WIFI_PLAN_LEAVE_MS), "потом — отключиться");
    now += WIFI_PLAN_LEAVE_MS;
    wifi_plan_lost(&P, ASSOC_LEAVE, now);
    ASSERT_EQ(0, P.lost, "своё отключение — не обрыв");
    order_n = 0;
    run(400, 0);
    ASSERT_EQ(1, connects, "новая сеть");
    ASSERT_EQ(0, order[0], "она первая в списке");
    now += 2800;
    wifi_plan_got_ip(&P, WIFI_IP_OK, now);

    /* Двойное нажатие: второй запрос приходит, пока ждём отключения */
    wifi_plan_set_nets(&P, 2, now);
    wifi_plan_set_nets(&P, 2, now + 200);
    run(3000, 0);
    ASSERT_EQ(1, disconnects, "двойное «Сохранить» — отключиться не забыла");
    ASSERT_EQ(1, connects, "и подключается заново");
    now += 2800;
    wifi_plan_got_ip(&P, WIFI_IP_OK, now);
    wifi_plan_set_nets(&P, 1, now);
    wifi_plan_set_nets(&P, 0, now + 300);
    run(3000, 0);
    ASSERT_EQ(1, disconnects, "«Сохранить» и сразу «Забыть все сети» — отключиться");
    ASSERT_EQ(0, connects, "и больше не искать");
    ASSERT_EQ(WIFI_PLAN_NONE, P.state, "сетей нет");

    fresh(1);
    tick(now);
    wifi_plan_set_nets(&P, 1, now);
    run(3000, 0);
    ASSERT_EQ(1, disconnects, "список сменили посреди попытки — прежняя прервана");
    ASSERT_EQ(1, connects, "и начата новая");
}

void test_driver_disagrees(void) {
    printf("--- test_driver_disagrees ---\n");
    /* Роутер и репитер с одним именем: на «отключиться» драйвер молча идёт ко второму */
    fresh(1);
    tick(now);
    wifi_plan_set_nets(&P, 0, now);
    run(1400, 0);
    ASSERT_EQ(1, disconnects, "велено отключиться");
    IN.linked = 1;
    run(400, 0);
    ASSERT_EQ(1, disconnects, "драйвер всё-таки в сети — отключить ещё раз");
    IN.linked = 0;
    run(5000, 0);
    ASSERT_EQ(0, connects + disconnects, "отключился — больше ничего");

    fresh(2);
    tick(now); now += 2800;
    wifi_plan_got_ip(&P, WIFI_IP_OTHER_NET, now);       /* адрес от прежней сети */
    ASSERT_EQ(WIFI_DO_DISCONNECT, tick(now), "адрес от другой сети — отключиться");
    IN.linked = 1;
    ASSERT_EQ(WIFI_DO_NOTHING, tick(now + 200), "отключение идёт — не торопить");
    IN.linked = 0;
    now += 400;
    ASSERT_EQ(WIFI_DO_CONNECT, tick(now), "и снова к нужной");
    ASSERT_EQ(0, P.idx, "к той же, что просили");
    ASSERT_EQ(0, P.tries, "это не её неудача");
}

void test_same_subnet(void) {
    printf("--- test_same_subnet ---\n");
    fresh(1);
    tick(now); now += 2800;
    wifi_plan_got_ip(&P, WIFI_IP_SAME_SUBNET, now);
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
    /* Телефон на точке доступа узнаётся по своему адресу: адрес машины не
       подходит, на точке доступа она отзывается и на домашний */
    ASSERT_EQ(1, wifi_on_ap(IP(192, 168, 4, 2), AP, M24), "телефон 192.168.4.2 — на точке доступа машины");
    ASSERT_EQ(0, wifi_on_ap(IP(192, 168, 31, 40), AP, M24), "телефон 192.168.31.40 — в домашней сети");
    ASSERT_EQ(0, wifi_on_ap(IP(192, 168, 4, 2), 0, 0), "точка доступа ещё без адреса — не на ней");
}

/* Кнопка «Выключить точку доступа» (ADR-0058, п. 8): выключена она, только пока
   машина стоит и сама в домашней сети. Иначе включается: с неё E-STOP */
void test_ap_button(void) {
    printf("--- test_ap_button ---\n");
    fresh(2);
    wifi_plan_ap(&P, 0);
    tick(now);
    ASSERT_EQ(0, P.ap_off, "домашней сети ещё нет — точка доступа остаётся");
    online();
    IN.linked = 1;
    tick(now);
    ASSERT_EQ(0, P.ap_off, "и в сети сама не выключается");
    wifi_plan_ap(&P, 0);
    run(600000, 0);
    ASSERT_EQ(1, P.ap_off, "выключили — выключена, пока ничего не случилось");
    ASSERT_EQ(0, connects + disconnects, "домашней связи это не касается");
    wifi_plan_got_ip(&P, WIFI_IP_OK, now);
    tick(now);
    ASSERT_EQ(1, P.ap_off, "роутер продлил адрес — по-прежнему выключена");
    wifi_plan_ap(&P, 1);
    tick(now);
    ASSERT_EQ(0, P.ap_off, "включили кнопкой");

    wifi_plan_ap(&P, 0); tick(now);
    IN.moving = 1; tick(now);
    ASSERT_EQ(0, P.ap_off, "машина поехала — точка доступа включается на том же такте");
    wifi_plan_ap(&P, 0); tick(now);
    ASSERT_EQ(0, P.ap_off, "на ходу не выключается");
    IN.moving = 0; run(60000, 0);
    ASSERT_EQ(0, P.ap_off, "остановилась — сама снова не выключается");

    wifi_plan_ap(&P, 0); tick(now);
    ASSERT_EQ(1, P.ap_off, "стоит в сети — выключается снова");
    IN.linked = 0;
    wifi_plan_lost(&P, BEACON_TIMEOUT, now); tick(now);
    ASSERT_EQ(0, P.ap_off, "домашняя сеть пропала — включается на том же такте");
    run(2000, 0);
    wifi_plan_joined(&P); wifi_plan_got_ip(&P, WIFI_IP_OK, now); IN.linked = 1; run(60000, 0);
    ASSERT_EQ(WIFI_PLAN_ONLINE, P.state, "снова в сети");
    ASSERT_EQ(0, P.ap_off, "а точка доступа остаётся включённой");

    wifi_plan_ap(&P, 0); tick(now);
    IN.linked = 0; tick(now);
    ASSERT_EQ(0, P.ap_off, "связи с роутером нет, а событие об этом потерялось — включается всё равно");
    IN.linked = 1;

    wifi_plan_ap(&P, 0); tick(now);
    wifi_plan_set_nets(&P, 2, now); tick(now);
    ASSERT_EQ(0, P.ap_off, "сеть сменили — включается до того, как прежняя отключится");
    ASSERT_EQ(WIFI_PLAN_LEAVING, P.state, "прежняя ещё не отключена");

    fresh(1); online(); IN.linked = 1;
    wifi_plan_ap(&P, 0); tick(now);
    wifi_plan_got_ip(&P, WIFI_IP_SAME_SUBNET, now); tick(now);
    ASSERT_EQ(0, P.ap_off, "роутер сменил адреса на такие же, как у точки доступа, — включается");
}

/* Почему сейчас не выключить: это же видит человек на странице вместо кнопки */
void test_ap_keep(void) {
    printf("--- test_ap_keep ---\n");
    ASSERT_STR("", wifi_ap_keep_text(WIFI_PLAN_ONLINE, 0, 0), "в домашней сети и страница открыта оттуда — можно");
    for (int st = 0; st <= WIFI_PLAN_STOPPED; st++)
        ASSERT_EQ(st != WIFI_PLAN_ONLINE, wifi_ap_keep_text((uint8_t)st, 0, 0)[0] != 0, "без домашней сети — нельзя");
    ASSERT_EQ(1, wifi_ap_keep_text(WIFI_PLAN_ONLINE, 1, 0)[0] != 0, "страница открыта с самой точки доступа — нельзя");
    ASSERT_EQ(1, wifi_ap_keep_text(WIFI_PLAN_ONLINE, 0, 1)[0] != 0, "на ней открыт чей-то пульт — нельзя: с него E-STOP");
    ASSERT_EQ(1, strcmp(wifi_ap_keep_text(WIFI_PLAN_ONLINE, 1, 1), wifi_ap_keep_text(WIFI_PLAN_ONLINE, 0, 1)) != 0,
              "страница с точки доступа — сначала о ней: пульт может быть и её собственный");
    ASSERT_STR(wifi_ap_keep_text(WIFI_PLAN_PAUSE, 0, 0), wifi_ap_keep_text(WIFI_PLAN_PAUSE, 1, 3), "а без домашней сети — сначала о сети");
}

void test_reasons(void) {
    printf("--- test_reasons ---\n");
    static const struct { uint8_t reason, fail; } R[] = {
        { NO_AP_FOUND, WIFI_FAIL_NOT_FOUND }, { 212, WIFI_FAIL_NOT_FOUND },
        { NO_AP_SECURITY, WIFI_FAIL_SECURITY }, { NO_AP_AUTHMODE, WIFI_FAIL_SECURITY },
        { HANDSHAKE_4WAY, WIFI_FAIL_PASSWORD }, { AUTH_FAIL, WIFI_FAIL_PASSWORD },
        { HANDSHAKE_TIMEOUT, WIFI_FAIL_HANDSHAKE }, { BEACON_TIMEOUT, WIFI_FAIL_SIGNAL },
        { 2, WIFI_FAIL_REFUSED }, { 5, WIFI_FAIL_REFUSED }, { 205, WIFI_FAIL_REFUSED }, { 0, WIFI_FAIL_REFUSED } };
    for (unsigned i = 0; i < sizeof(R) / sizeof(R[0]); i++)
        ASSERT_EQ(R[i].fail, wifi_fail_of(R[i].reason), "код драйвера → причина");
    ASSERT_STR("", wifi_fail_text(WIFI_FAIL_NONE), "нет причины — нет текста");
    for (int f = 1; f < WIFI_FAIL_COUNT; f++)
        ASSERT_EQ(1, wifi_fail_text((uint8_t)f)[0] != 0, "у каждой причины есть слова");
    ASSERT_STR("", wifi_fail_text(99), "чужое число не роняет");
}

/* ---- Случайные последовательности против модели драйвера ---- */

/* Модель: esp_wifi_connect() в сети — «принято» и ничего; esp_wifi_disconnect()
   посреди входа при втором роутере с тем же именем — молча к нему; эхо
   отключения — 36 при поиске, 3 при входе, 8 в сети (libnet80211 5.5.3) */
enum { D_IDLE = 0, D_SCAN, D_AUTH, D_CONN, D_ONLINE };
static struct { int st, cfg, net, twins, ev, ev_arg; uint32_t next, ev_at; } D;
static struct { int visible, good, twin; } AIR[5];     /* good: 0 — роутер отказал, 1 — пустил, 2 — молчит */
static int saved[WIFI_PLAN_NETS_MAX], saved_n;
static uint32_t seed;

static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
static void d_event(int type, int arg) { D.ev = type; D.ev_arg = arg; D.ev_at = now + 5 + rnd(40); }
static void d_disconnect(void) {
    int echo = D.st == D_SCAN ? STA_LEAVING : D.st == D_AUTH ? AUTH_LEAVE : ASSOC_LEAVE;
    if (D.st == D_IDLE) return;
    if (D.st == D_AUTH && D.twins) { D.twins = 0; D.next = now + 300; return; }
    D.st = D_IDLE;
    d_event(3, echo);
}
static int d_connect(int idx) {
    if (idx >= saved_n || D.st == D_SCAN || D.st == D_AUTH) return 0;
    D.cfg = saved[idx];
    if (D.st == D_IDLE) { D.st = D_SCAN; D.net = D.cfg; D.twins = AIR[D.net].twin; D.next = now + 4500; }
    return 1;
}
static void d_step(void) {
    if (D.st == D_IDLE || (int32_t)(now - D.next) < 0) return;
    if (D.st == D_SCAN) { if (AIR[D.net].visible) { D.st = D_AUTH; D.next = now + (AIR[D.net].good != 2 ? 200 : 10000); } else { D.st = D_IDLE; d_event(3, NO_AP_FOUND); } }
    else if (D.st == D_AUTH) { if (AIR[D.net].good == 1) { D.st = D_CONN; D.next = now + 600; d_event(1, 0); }
                               else { D.st = D_IDLE; d_event(3, AIR[D.net].good ? HANDSHAKE_TIMEOUT : HANDSHAKE_4WAY); } }
    else if (D.st == D_CONN) { D.st = D_ONLINE; d_event(2, 0); }
    else if (!AIR[D.net].visible) { D.st = D_IDLE; d_event(3, BEACON_TIMEOUT); }
}
static int ap_lost;                     /* точка доступа была выключена, когда её быть обязана */
static uint32_t busy_while_driving;     /* сколько подряд шёл поиск на ходу при пульте на точке доступа */
static uint32_t worst_busy;
static uint32_t ap_offs;                /* сколько тактов она была выключена: проверка не пустая */
static uint32_t tick_at;                /* следующий виток задачи: 200 мс после прошлого или по событию */

static void live(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 20) {
        now += 20;
        d_step();
        int act = (int32_t)(now - tick_at) >= 0;
        if (D.ev && (int32_t)(now - D.ev_at) >= 0) {
            int type = D.ev, arg = D.ev_arg;
            D.ev = 0; act = 1;
            if (type == 1) wifi_plan_joined(&P);
            else if (type == 2) wifi_plan_got_ip(&P, P.idx < saved_n && D.net == saved[P.idx] ? WIFI_IP_OK : WIFI_IP_OTHER_NET, now);
            else wifi_plan_lost(&P, (uint8_t)arg, now);
        }
        if (act) {
            tick_at = now + 200;
            IN.linked = D.st >= D_CONN;
            wifi_action_t a = tick(now);
            if (P.ap_off && (D.st < D_CONN || IN.moving || P.state != WIFI_PLAN_ONLINE)) ap_lost++;
            if (P.ap_off) ap_offs++;
            if (a == WIFI_DO_DISCONNECT) d_disconnect();
            else if (a == WIFI_DO_CONNECT && !d_connect(P.idx)) { d_disconnect(); wifi_plan_lost(&P, 0, now); }
        }
        busy_while_driving = (D.st == D_SCAN && IN.pults && IN.moving) ? busy_while_driving + 20 : 0;
        if (busy_while_driving > worst_busy) worst_busy = busy_while_driving;
    }
}

void test_random_against_driver(void) {
    static const int GOOD[] = { 1, 1, 1, 1, 0, 2 };
    printf("--- test_random_against_driver ---\n");
    int wrong = 0;
    uint32_t bad_seed = 0;
    worst_busy = ap_offs = 0;
    ap_lost = 0;
    for (uint32_t s = 1; s <= 4000; s++) {
        seed = s * 7919u;
        memset(&D, 0, sizeof(D));
        for (int i = 0; i < 5; i++) { AIR[i].visible = rnd(3) != 0; AIR[i].good = GOOD[rnd(6)]; AIR[i].twin = rnd(3) == 0; }
        saved_n = (int)rnd(4);
        for (int i = 0; i < saved_n; i++) saved[i] = i;
        fresh((uint8_t)saved_n);
        if (rnd(2)) { now = 0u - rnd(400000); wifi_plan_init(&P, (uint8_t)saved_n, now); }   /* счётчик пройдёт через ноль */
        busy_while_driving = 0;
        tick_at = now + rnd(10) * 20;
        for (int a = 0, n = 3 + (int)rnd(12); a < n; a++) {
            switch (rnd(10)) {
            case 0: case 1: {                           /* сохранить сеть: она — первой */
                int id = (int)rnd(5), list[WIFI_PLAN_NETS_MAX], k = 0;
                list[k++] = id;
                for (int i = 0; i < saved_n && k < WIFI_PLAN_NETS_MAX; i++) if (saved[i] != id) list[k++] = saved[i];
                memcpy(saved, list, sizeof(saved)); saved_n = k;
                wifi_plan_set_nets(&P, (uint8_t)k, now);
                break;
            }
            case 2: saved_n = 0; wifi_plan_set_nets(&P, 0, now); break;
            case 3: wifi_plan_retry(&P, now); break;
            case 4: IN.pults = (uint8_t)rnd(3); break;
            case 5: IN.moving = (uint8_t)rnd(2); break;
            case 6: case 7: wifi_plan_ap(&P, (uint8_t)(rnd(4) == 0)); break;
            default: { int id = (int)rnd(5); AIR[id].visible = (int)rnd(2); AIR[id].good = GOOD[rnd(6)]; break; }
            }
            static const uint32_t STEP[] = { 60, 200, 600, 1500, 4000, 9000, 20000, 90000 };
            live(STEP[rnd(8)]);
        }
        /* Покой: машина стоит, все сети видны и пускают — машина обязана быть в своей сети */
        IN.moving = 0;
        for (int i = 0; i < 5; i++) AIR[i].visible = AIR[i].good = 1;
        live(120000);
        int ok = saved_n == 0 ? (P.state == WIFI_PLAN_NONE && D.st == D_IDLE)
                              : (P.state == WIFI_PLAN_ONLINE && D.st == D_ONLINE && D.net == saved[P.idx]);
        if (!ok) { wrong++; if (!bad_seed) bad_seed = s; }
    }
    ASSERT_EQ(0, wrong, "после любых событий план и драйвер сходятся, и машина в сети");
    if (wrong) printf("  первый такой — номер %u\n", (unsigned)bad_seed);
    ASSERT_EQ(1, worst_busy <= 220u, "на ходу при пульте на точке доступа поиск живёт не дольше такта");
    ASSERT_EQ(0, ap_lost, "точка доступа не выключена ни на ходу, ни без домашней сети");
    ASSERT_EQ(1, ap_offs > 1000u, "и выключенной она бывала: проверка не пустая");
    printf("  4000 последовательностей; дольше всего поиск на ходу — %u мс; точка доступа выключена %u тактов\n",
           (unsigned)worst_busy, (unsigned)ap_offs);
}

int main(void) {
    printf("=== test_wifi_plan ===\n");
    test_no_networks();
    test_first_connect();
    test_tries_and_pauses();
    test_silent_router();
    test_slow_handshake();
    test_pult_on_the_move();
    test_pult_left();
    test_standing_with_pult();
    test_lost_and_back();
    test_person_retry();
    test_reason_per_network();
    test_change_while_online();
    test_driver_disagrees();
    test_same_subnet();
    test_ap_button();
    test_ap_keep();
    test_reasons();
    test_random_against_driver();
    printf("\n  Results: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
