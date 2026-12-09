/**
 * @file svc_current.cpp
 * @brief Измерение тока моторов (ADR-0043); параметры канала — настройки (ADR-0045)
 */
#include "svc_current.h"
#include "hal_adc.h"
#include "cfg_board.h"
#include "cfg_settings.h"

/* ====================================================================
 *  Пересчёт отсчётов в миллиамперы
 *
 *  Отсчёт = Vin · 1024 / опора (даташит ATmega328P, §24.7). Ноль хранится
 *  умноженным на 16 (сумма 16 замеров партии), поэтому и замер умножается
 *  на 16. Каждый замер становится напряжением от нуля с шагом 1/256 мВ:
 *    q = (отсчёт·16 − ноль·16) · опора_мВ / 64,
 *  а среднее за период при снятии — миллиамперами:
 *    мА = q / 256 · 1000 / (мВ/А) = q · 625 / (16 · чувствительность×10).
 *  Опора и чувствительность — настройки (ADR-0045). Деление на
 *  чувствительность одно на период, а не на каждый замер.
 *
 *  Пределы: |отсчёт·16 − ноль·16| ≤ 16368 и опора ≤ ADC_REF_MAX_MV, то
 *  есть произведение ≤ 9,0·10^7; q ≤ 1,41·10^6 и q · 625 ≤ 8,8·10^8; сумма
 *  255 замеров ≤ 3,6·10^8 — всё в int32.
 * ==================================================================== */

#define ZERO_SCALE  16u
#define Q_DIV       64L        /* 16384 / 64 = 256: шаг q — 1/256 мВ */
#define ADC_TOP     1023u      /* рельс десятибитного АЦП */
#define MA_MAX      32767L     /* −32768 занято меткой «нет данных» телеметрии */

static_assert(SVC_CURRENT_ZERO_BATCH == ZERO_SCALE + 2,
              "в партии 16 замеров в среднее и два крайних в отброс");
static_assert((long)ADC_TOP * ZERO_SCALE * ADC_REF_MAX_MV / Q_DIV * 625L < 2147483647L,
              "q · 625 не влезает в int32");
static_assert((long)ADC_TOP * ZERO_SCALE * ADC_REF_MAX_MV / Q_DIV * 255L < 2147483647L,
              "сумма q за 255 замеров не влезает в int32");

/** Ноль не замерен. Настоящий ноль ×16 не больше 1023 · 16 = 16368. */
#define ZERO_NONE 0xFFFFu

typedef struct {
    uint16_t zero16;          /**< ноль ×16; ZERO_NONE — не замерен */
    uint16_t batch_sum;       /**< партия нуля: сумма замеров */
    uint16_t batch_lo;        /**< партия нуля: самый маленький */
    uint16_t batch_hi;        /**< партия нуля: самый большой */
    int32_t  acc_q;           /**< период: сумма замеров, 1/256 мВ от нуля */
    uint8_t  n;               /**< период: замеров */
    uint8_t  edge;            /**< период: был замер за краем канала */
    current_reading_t last;   /**< прошлое показание */
} channel_t;

static channel_t ch[CURRENT_MOTOR_COUNT];
static uint8_t quiet_ticks;   /**< тактов тишины подряд, не больше паузы + партии */

/** Деление с округлением к ближайшему; половина — от нуля, чтобы знак не сдвигал. b > 0. */
static int32_t div_round(int32_t a, int32_t b)
{
    return (a >= 0) ? (a + b / 2) / b : (a - b / 2) / b;
}

/**
 * Замер за краем линейного участка канала или на рельсе АЦП.
 *
 * Края — те же, что в ADR-0043: верхний — первый отсчёт не ниже
 * max·1024/опора с отбросом дроби, нижний — последний не выше
 * min·1024/опора с округлением вверх. Отсчёт, в который попадает край,
 * уже за краем: так ошибка — в сторону оценки, а не значения. Без деления:
 *   c ≥ ⌊max·1024/опора⌋  ⇔  (c+1) · опора > max · 1024,
 *   c ≤ ⌈min·1024/опора⌉  ⇔  (c−1) · опора < min · 1024.
 * Рельсы 0 и 1023 — край при любых настройках: дальше АЦП не видит.
 */
static uint8_t beyond_edge(uint16_t c, const settings_t *s)
{
    if (c == 0 || c >= ADC_TOP) return 1;
    uint32_t ref = s->adc_ref_mv;
    if ((uint32_t)(c + 1u) * ref > (uint32_t)s->current_max_mv * 1024u) return 1;
    if ((uint32_t)(c - 1u) * ref < (uint32_t)s->current_min_mv * 1024u) return 1;
    return 0;
}

/** Ноль ×16 в окне паспортного нуля: границы — целые отсчёты внутри окна */
static uint8_t zero_in_window(uint16_t z16, const settings_t *s)
{
    uint32_t ref = s->adc_ref_mv;
    uint32_t lo_mv = (s->current_zero_mv > s->current_zero_window_mv)
                   ? (uint32_t)(s->current_zero_mv - s->current_zero_window_mv) : 0;
    uint32_t hi_mv = (uint32_t)s->current_zero_mv + s->current_zero_window_mv;
    uint32_t lo = (lo_mv * 1024u + ref - 1u) / ref;       /* вверх: внутри окна */
    uint32_t hi = (hi_mv * 1024u) / ref;                  /* вниз: внутри окна */
    if (hi > ADC_TOP) hi = ADC_TOP;
    return (z16 >= lo * ZERO_SCALE && z16 <= hi * ZERO_SCALE) ? 1 : 0;
}

/** Начать период заново */
static void period_reset(channel_t *c)
{
    c->acc_q = 0;
    c->n = 0;
    c->edge = 0;
}

void svc_current_init(void)
{
    for (uint8_t m = 0; m < CURRENT_MOTOR_COUNT; m++) {
        channel_t *c = &ch[m];
        c->zero16 = ZERO_NONE;
        c->batch_sum = 0;
        c->batch_lo = 0;
        c->batch_hi = 0;
        period_reset(c);
        c->last.ma = 0;
        c->last.state = CURRENT_NO_DATA;
    }
    quiet_ticks = 0;
}

void svc_current_update(uint8_t quiet)
{
    const settings_t *s = cfg_settings_get();
    /* Реестр держит опору в 4,5…5,5 В и чувствительность не ниже 1.
       Ноль здесь — только из испорченной памяти: тогда данных нет. */
    uint8_t settings_ok = (s->adc_ref_mv != 0 && s->current_mv_per_a_x10 != 0) ? 1 : 0;

    /* Тишина прервалась — партия начинается заново, с паузы */
    quiet_ticks = quiet ? (uint8_t)(quiet_ticks + 1) : 0;
    uint8_t in_batch = (quiet_ticks > SVC_CURRENT_SETTLE_TICKS) ? 1 : 0;
    uint8_t first    = (quiet_ticks == SVC_CURRENT_SETTLE_TICKS + 1) ? 1 : 0;
    uint8_t last     = (quiet_ticks == SVC_CURRENT_SETTLE_TICKS + SVC_CURRENT_ZERO_BATCH) ? 1 : 0;

    for (uint8_t m = 0; m < CURRENT_MOTOR_COUNT; m++) {
        channel_t *c = &ch[m];
        uint16_t v = hal_adc_read_signal(m == CURRENT_MOTOR_LEFT ? ANALOG_CURRENT_LEFT
                                                                 : ANALOG_CURRENT_RIGHT);

        if (in_batch) {
            if (first) {
                c->batch_sum = 0;
                c->batch_lo  = 0xFFFFu;
                c->batch_hi  = 0;
            }
            c->batch_sum = (uint16_t)(c->batch_sum + v);   /* 18 · 1023 < 65536 */
            if (v < c->batch_lo) c->batch_lo = v;
            if (v > c->batch_hi) c->batch_hi = v;
            if (last) {
                uint16_t z = (uint16_t)(c->batch_sum - c->batch_lo - c->batch_hi);
                if (settings_ok && zero_in_window(z, s)) {
                    c->zero16 = z;
                } else {
                    /* Датчика нет или он неисправен. Накопленное за период
                       считалось от прежнего нуля — оно тоже не данные. */
                    c->zero16 = ZERO_NONE;
                    period_reset(c);
                }
            }
        }

        if (settings_ok && c->zero16 != ZERO_NONE && c->n < 0xFFu) {
            /* Период дольше 2,55 с бывает, только если телеметрия не
               собирается; тогда среднее — по первым 255 замерам. */
            int32_t d16 = (int32_t)v * ZERO_SCALE - (int32_t)c->zero16;
            c->acc_q += div_round(d16 * (int32_t)s->adc_ref_mv, Q_DIV);
            c->n++;
            if (beyond_edge(v, s)) c->edge = 1;
        }
    }

    /* Партия добрана: пока тихо, следующая идёт сразу, без паузы */
    if (last) quiet_ticks = SVC_CURRENT_SETTLE_TICKS;
}

current_reading_t svc_current_take(current_motor_t motor)
{
    current_reading_t none = { 0, CURRENT_NO_DATA };
    if (motor >= CURRENT_MOTOR_COUNT) return none;
    channel_t *c = &ch[motor];
    const settings_t *s = cfg_settings_get();

    if (c->zero16 == ZERO_NONE || s->current_mv_per_a_x10 == 0) {
        c->last = none;
    } else if (c->n > 0) {
        int32_t q = div_round(c->acc_q, c->n);
        int32_t ma = div_round(q * 625L, 16L * (int32_t)s->current_mv_per_a_x10);
        uint8_t edge = c->edge;
        /* Не влезает в кадр — не значение, а оценка: «не меньше 32,767 А»
           честнее обрезанного правдоподобного числа */
        if (ma > MA_MAX)  { ma = MA_MAX;  edge = 1; }
        if (ma < -MA_MAX) { ma = -MA_MAX; edge = 1; }
        c->last.ma = (int16_t)ma;
        c->last.state = edge ? CURRENT_AT_LEAST : CURRENT_MEASURED;
    }
    /* Замеров не было, а ноль есть: прошлое показание остаётся правдой */
    period_reset(c);
    return c->last;
}
