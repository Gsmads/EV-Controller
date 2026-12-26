/**
 * @file wifi_plan.h
 * @brief Когда подключаться к домашней сети (ADR-0058)
 *
 * Своя точка доступа машины работает всегда: телефон подключается к ней
 * напрямую, что бы ни случилось с домашней сетью. Домашняя сеть — в
 * дополнение, и этот модуль решает, когда её искать:
 *   - после включения — сразу; сети по очереди, у каждой WIFI_PLAN_TRIES
 *     попытки: роутеры иногда срывают первое рукопожатие;
 *   - связь пропала — сразу снова к той же сети, потом все по кругу, и
 *     круг всегда начинается с неё; пауза между кругами растёт от 5 с до
 *     минуты;
 *   - к точке доступа машины кто-то подключён — новых попыток нет. Поиск
 *     сети уводит радио на другие каналы, и пульт с E-STOP на это время
 *     замирает. Исключение — круг, который попросил сам человек: сохранил
 *     сеть или нажал «Подключиться сейчас»; на ходу нет и его.
 *
 * Модуль не знает ни о WiFi, ни о часах: события и время даёт оболочка
 * (esp32/main/wifi_mgr). Тесты: esp32/tests/test_wifi_plan.cpp.
 */
#pragma once
#include <stdint.h>

#define WIFI_PLAN_NETS_MAX      4       /**< сохранённых сетей */
#define WIFI_PLAN_TRIES         2
#define WIFI_PLAN_TRY_MS        15000u  /**< ожидание адреса в одной попытке */
#define WIFI_PLAN_SETTLE_MS     300u    /**< после отключения, до новой попытки */
#define WIFI_PLAN_LEAVE_MS      1000u   /**< до отключения от сети: странице успеть получить ответ */
#define WIFI_PLAN_PAUSE_MIN_MS  5000u   /**< между кругами: 5, 10, 20, 40, 60 с… */
#define WIFI_PLAN_PAUSE_MAX_MS  60000u

typedef enum {
    WIFI_PLAN_NONE = 0,    /**< сетей не сохранено */
    WIFI_PLAN_CONNECTING,  /**< идёт попытка */
    WIFI_PLAN_ONLINE,      /**< адрес получен */
    WIFI_PLAN_PAUSE,       /**< до следующей попытки */
    WIFI_PLAN_HELD,        /**< пора пробовать, но к точке доступа кто-то подключён */
    WIFI_PLAN_LEAVING,     /**< сейчас отключимся от сети */
    WIFI_PLAN_STOPPED      /**< в этой сети работать нельзя: адреса те же, что у точки доступа */
} wifi_plan_state_t;

/** Почему с сетью не вышло в последний раз */
typedef enum {
    WIFI_FAIL_NONE = 0,
    WIFI_FAIL_NOT_FOUND,   /**< сеть не видна */
    WIFI_FAIL_PASSWORD,    /**< роутер не принял пароль */
    WIFI_FAIL_SECURITY,    /**< защита сети не подходит */
    WIFI_FAIL_NO_ADDRESS,  /**< роутер принял, но адреса не дал */
    WIFI_FAIL_REFUSED,     /**< роутер отказал или не ответил */
    WIFI_FAIL_SIGNAL,      /**< были в сети, роутер пропал из эфира */
    WIFI_FAIL_SAME_SUBNET  /**< адреса домашней сети совпали с точкой доступа машины */
} wifi_fail_t;

/** Что сделать оболочке */
typedef enum {
    WIFI_DO_NOTHING = 0,
    WIFI_DO_CONNECT,       /**< подключиться к сети номер idx */
    WIFI_DO_DISCONNECT
} wifi_action_t;

typedef struct {
    uint8_t  state;        /**< wifi_plan_state_t */
    uint8_t  nets;         /**< сколько сетей сохранено */
    uint8_t  idx;          /**< какая сеть: подключаемся или подключены */
    uint8_t  first;        /**< с какой сети начинается круг: последняя удачная */
    uint8_t  tries;        /**< неудачных попыток подряд у этой сети */
    uint8_t  joined;       /**< роутер принял, ждём адрес */
    uint8_t  asked;        /**< круг попросил человек: телефон на точке доступа не помеха */
    uint8_t  stop;         /**< после отключения больше не пробовать */
    uint8_t  fail[WIFI_PLAN_NETS_MAX];    /**< wifi_fail_t: последняя неудача каждой сети */
    uint8_t  reason[WIFI_PLAN_NETS_MAX];  /**< код драйвера у неё; 0 — кода нет */
    uint16_t lost;         /**< обрывов связи с включения */
    uint32_t since;        /**< когда началось состояние */
    uint32_t pause_ms;     /**< сколько ждать в WIFI_PLAN_PAUSE */
    uint32_t round_ms;     /**< пауза после последнего круга; 0 — круг первый */
} wifi_plan_t;

/**
 * @brief Начальное состояние после включения
 * @param nets Сколько сетей сохранено
 */
void wifi_plan_init(wifi_plan_t *p, uint8_t nets, uint32_t now_ms);

/**
 * @brief Что делать сейчас
 *
 * Частота вызова: 5 раз в секунду и после каждого события.
 *
 * @param phones Сколько устройств подключено к точке доступа машины
 * @param moving 1 — машина едет
 */
wifi_action_t wifi_plan_tick(wifi_plan_t *p, uint32_t now_ms, uint8_t phones, uint8_t moving);

/** @brief Роутер принял машину, адреса ещё нет */
void wifi_plan_joined(wifi_plan_t *p);

/**
 * @brief Роутер дал адрес
 * @param same_subnet 1 — адреса совпали с точкой доступа машины (wifi_same_subnet)
 */
void wifi_plan_got_ip(wifi_plan_t *p, uint8_t same_subnet, uint32_t now_ms);

/**
 * @brief Попытка сорвалась или связь пропала
 * @param reason Код драйвера (wifi_err_reason_t); 0 — попытка не началась
 */
void wifi_plan_lost(wifi_plan_t *p, uint8_t reason, uint32_t now_ms);

/** @brief Человек изменил список сетей: начать с первой в списке */
void wifi_plan_set_nets(wifi_plan_t *p, uint8_t nets, uint32_t now_ms);

/** @brief Человек нажал «Подключиться сейчас» */
void wifi_plan_retry(wifi_plan_t *p, uint32_t now_ms);

/** @brief Код драйвера WiFi → причина */
wifi_fail_t wifi_fail_of(uint8_t reason);

/** @brief Причина словами — для страницы /wifi и консоли; нет причины — пустая строка */
const char *wifi_fail_text(uint8_t fail);

/** @brief Пересекаются ли две сети: адреса и маски в любом, но одном порядке байт */
uint8_t wifi_same_subnet(uint32_t ip_a, uint32_t mask_a, uint32_t ip_b, uint32_t mask_b);
