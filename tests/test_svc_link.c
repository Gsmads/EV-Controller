/**
 * @file test_svc_link.c
 * @brief Потеря связи с пультом и уход телефона (ADR-0006)
 *
 * Время, настройки и EEPROM — моки. Проверяется решение сервиса:
 * какие действия он возвращает на такт.
 *
 * Компиляция: см. tests/Makefile
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../firmware/svc_link.h"
#include "../firmware/cfg_settings.h"

static int pass = 0, fail = 0;
#define ASSERT_EQ(a, b, msg) do { if ((a)==(b)) pass++; else { printf("  FAIL: %s (exp=%d got=%d)\n", msg, (int)(a), (int)(b)); fail++; } } while(0)

static uint32_t now_ms;
uint32_t hal_system_millis(void) { return now_ms; }

static uint8_t nvm[1024];
void hal_nvm_read(uint16_t a, uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(b, nvm + a, l); }
void hal_nvm_write(uint16_t a, const uint8_t *b, uint16_t l) { if (a + l <= sizeof(nvm)) memcpy(nvm + a, b, l); }
uint8_t hal_nvm_read_byte(uint16_t a) { return a < sizeof(nvm) ? nvm[a] : 0xFF; }
void hal_nvm_write_byte(uint16_t a, uint8_t d) { if (a < sizeof(nvm)) nvm[a] = d; }
uint8_t hal_nvm_ready(void) { return 1; }

static void fresh(void) {
    memset(nvm, 0xFF, sizeof(nvm));
    cfg_settings_init();            /* умолчания: таймаут 500, ECO и RELEASE */
    now_ms = 1000;
    svc_link_init();
}

/** n тактов по 10 мс; ИЛИ всех действий */
static uint8_t run(int n) {
    uint8_t acts = 0;
    for (int i = 0; i < n; i++) { now_ms += 10; acts |= svc_link_update(); }
    return acts;
}

/** n тактов по 10 мс с LINK_STATUS каждые 200 мс */
static uint8_t run_with_peer(int n, uint8_t flags) {
    uint8_t acts = 0;
    for (int i = 0; i < n; i++) {
        now_ms += 10;
        if (i % 20 == 0) { svc_link_frame(); svc_link_status(flags); }
        acts |= svc_link_update();
    }
    return acts;
}

void test_no_peer_no_policy(void) {
    printf("--- test_no_peer_no_policy ---\n");
    /* Машина без ESP32: пульт не выходил на связь — политики не действуют,
       сколько бы ни длилась тишина. Кадры моста без LINK_STATUS — тоже. */
    fresh();
    ASSERT_EQ(0, run(1000), "10 с тишины без пульта — никаких действий");
    ASSERT_EQ(LINK_PEER_NEVER, svc_link_peer(), "пульт не выходил на связь");
    svc_link_frame();
    ASSERT_EQ(0, run(100), "кадр без LINK_STATUS пульт не объявляет");
}

void test_peer_lost_limits_to_eco(void) {
    printf("--- test_peer_lost_limits_to_eco ---\n");
    fresh();
    ASSERT_EQ(0, run_with_peer(100, 0), "пульт на связи — действий нет");
    ASSERT_EQ(LINK_PEER_ALIVE, svc_link_peer(), "пульт на связи");
    /* Пульт замолчал. Последний кадр пришёл на такте 80 из 100, то есть
       за 190 мс до конца; ещё 300 мс — 490 мс тишины, связь жива; ещё
       20 мс — 510 мс, больше 500: потеряна. */
    ASSERT_EQ(0, run(30), "490 мс тишины — ещё на связи");
    ASSERT_EQ(LINK_ACT_LIMIT_ECO, run(2), "510 мс — только Eco (умолчание)");
    ASSERT_EQ(LINK_PEER_LOST, svc_link_peer(), "связь потеряна");
    ASSERT_EQ(LINK_ACT_LIMIT_ECO, run(100), "ограничение держится, пока связи нет");
    /* Пульт вернулся */
    svc_link_frame();
    ASSERT_EQ(0, run(1), "кадр пришёл — ограничение снято");
    ASSERT_EQ(LINK_PEER_ALIVE, svc_link_peer(), "снова на связи");
}

void test_remote_lost_releases_once(void) {
    printf("--- test_remote_lost_releases_once ---\n");
    fresh();
    ASSERT_EQ(0, run_with_peer(50, LINK_STATUS_REMOTE), "телефон подключён — действий нет");
    ASSERT_EQ(1, svc_link_remote(), "телефон подключён");
    /* Телефон отключился: виртуальные педали снимаются сразу, не дожидаясь
       сторожа педали, — и один раз, на переходе: дальше ESP32 может слать
       свои команды. */
    svc_link_frame(); svc_link_status(0);
    ASSERT_EQ(LINK_ACT_RELEASE_VIRTUAL, svc_link_update(), "отключился — снять педали");
    ASSERT_EQ(0, run_with_peer(50, 0), "дальше — ничего: событие однократное");
    ASSERT_EQ(0, svc_link_remote(), "телефона нет");
}

void test_policies_configurable(void) {
    printf("--- test_policies_configurable ---\n");
    fresh();
    uint8_t v = LINK_POLICY_STOP;
    cfg_settings_set_field((uint16_t)offsetof(settings_t, link_lost_policy), &v, 1);
    v = LINK_POLICY_IGNORE;
    cfg_settings_set_field((uint16_t)offsetof(settings_t, remote_lost_policy), &v, 1);

    run_with_peer(50, LINK_STATUS_REMOTE);
    svc_link_frame(); svc_link_status(0);
    ASSERT_EQ(0, svc_link_update(), "IGNORE: уход телефона ничего не делает");

    ASSERT_EQ(LINK_ACT_HOLD_STOP, run(60) & LINK_ACT_HOLD_STOP, "STOP: пульт молчит — стоять");
    ASSERT_EQ(LINK_ACT_HOLD_STOP, run(1), "и держать, пока молчит");
    svc_link_frame();
    ASSERT_EQ(0, run(1), "пульт вернулся — стоять больше не надо");

    v = LINK_POLICY_RELEASE_VIRTUAL;
    cfg_settings_set_field((uint16_t)offsetof(settings_t, link_lost_policy), &v, 1);
    ASSERT_EQ(LINK_ACT_RELEASE_VIRTUAL, run(60), "RELEASE: на переходе в «потеряна» — снять педали");
    ASSERT_EQ(0, run(60), "и только один раз");
}

void test_millis_wrap(void) {
    printf("--- test_millis_wrap ---\n");
    fresh();
    now_ms = 0xFFFFFF00UL;          /* за 256 мс до переполнения */
    svc_link_init();
    run_with_peer(40, 0);           /* через переполнение */
    ASSERT_EQ(LINK_PEER_ALIVE, svc_link_peer(), "переполнение millis — связь жива");
    /* Последний кадр — на такте 20 из 40: до конца 190 мс; ещё 300 мс —
       490 мс тишины, не потеря; ещё 20 мс — 510, потеря. */
    ASSERT_EQ(0, run(30), "490 мс тишины через переполнение — не потеря");
    ASSERT_EQ(LINK_ACT_LIMIT_ECO, run(2), "510 мс — потеря и через переполнение");
}

int main(void) {
    printf("=========================================\n");
    printf("  svc_link Unit Tests\n");
    printf("=========================================\n\n");
    test_no_peer_no_policy();
    test_peer_lost_limits_to_eco();
    test_remote_lost_releases_once();
    test_policies_configurable();
    test_millis_wrap();
    printf("\n=========================================\n");
    printf("  Results: %d passed, %d failed\n", pass, fail);
    printf("=========================================\n");
    return fail > 0 ? 1 : 0;
}
