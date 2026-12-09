/**
 * @file svc_current.cpp
 * @brief Измерение тока моторов (ADR-0043)
 */
#include "svc_current.h"
#include "hal_adc.h"
#include "cfg_board.h"

/* ====================================================================
 *  Пересчёт отсчётов в миллиамперы
 *
 *  Отсчёт = Vin · 1024 / ADC_REF_MV. Ноль хранится умноженным на 16
 *  (сумма 16 замеров партии), поэтому и замер умножается на 16:
 *    мА = (отсчёт·16 − ноль·16) · MA_FULL / (1024·16),
 *  где MA_FULL — ток, который датчик показал бы на всю опору:
 *  5000 мВ / 100 мВ/А = 50 000 мА. Один отсчёт — 48,828 мА.
 * ==================================================================== */

#define ADC_STEPS   1024L
#define MA_FULL     (ADC_REF_MV * 1000L / CURRENT_SENSOR_MV_PER_A)
#define ZERO_SCALE  16u

static_assert((ADC_REF_MV * 1000L) % CURRENT_SENSOR_MV_PER_A == 0,
              "ток на всю опору должен быть целым числом мА");
static_assert(SVC_CURRENT_ZERO_BATCH == ZERO_SCALE + 2,
              "в партии 16 замеров в среднее и два крайних в отброс");
static_assert(1023L * ZERO_SCALE * MA_FULL < 2147483647L,
              "произведение в to_ma() не влезает в int32");

/* Края линейного участка в отсчётах. Округление — в сторону оценки:
   отсчёт, в который попадает край, уже за краем. */
#define SAT_HIGH  ((uint16_t)((CURRENT_CHANNEL_MAX_MV * ADC_STEPS) / ADC_REF_MV))
#define SAT_LOW   ((uint16_t)((CURRENT_CHANNEL_MIN_MV * ADC_STEPS + ADC_REF_MV - 1) / ADC_REF_MV))

/* Окно нуля в отсчётах ×16: границы — целые отсчёты внутри окна */
#define ZERO_LO16 ((uint16_t)(((CURRENT_SENSOR_ZERO_MV - CURRENT_ZERO_WINDOW_MV) * ADC_STEPS \
                               + ADC_REF_MV - 1) / ADC_REF_MV * ZERO_SCALE))
#define ZERO_HI16 ((uint16_t)(((CURRENT_SENSOR_ZERO_MV + CURRENT_ZERO_WINDOW_MV) * ADC_STEPS) \
                              / ADC_REF_MV * ZERO_SCALE))

/** Ноль не замерен. Настоящий ноль не меньше ZERO_LO16, поэтому 0 им не бывает. */
#define ZERO_NONE 0u

static_assert(ZERO_LO16 > ZERO_NONE, "метка «нуля нет» совпала бы с настоящим нулём");
static_assert(SAT_LOW < SAT_HIGH, "у канала нет линейного участка");
/* Самый большой ток по модулю — отсчёт 1023 при нижнем нуле и 0 при
   верхнем. Он должен влезать в int16 и не совпадать с меткой
   «нет данных» телеметрии (−32768). */
static_assert((1023L * ZERO_SCALE - ZERO_LO16) * MA_FULL / (ADC_STEPS * ZERO_SCALE) < 32767L &&
              (long)ZERO_HI16 * MA_FULL / (ADC_STEPS * ZERO_SCALE) < 32767L,
              "ток не влезает в int16");

typedef struct {
    uint16_t zero16;          /**< ноль ×16; ZERO_NONE — не замерен */
    uint16_t batch_sum;       /**< партия нуля: сумма замеров */
    uint16_t batch_lo;        /**< партия нуля: самый маленький */
    uint16_t batch_hi;        /**< партия нуля: самый большой */
    int32_t  acc_ma;          /**< период: сумма замеров, мА */
    uint8_t  n;               /**< период: замеров */
    uint8_t  edge;            /**< период: был замер за краем канала */
    current_reading_t last;   /**< прошлое показание */
} channel_t;

static channel_t ch[CURRENT_MOTOR_COUNT];
static uint8_t quiet_ticks;   /**< тактов тишины подряд, не больше паузы + партии */

/** Отсчёт в мА от нуля, к ближайшему; половина — от нуля, чтобы знак не сдвигал */
static int16_t to_ma(uint16_t v, uint16_t zero16)
{
    int32_t p = ((int32_t)v * ZERO_SCALE - (int32_t)zero16) * (int32_t)MA_FULL;
    const int32_t div = ADC_STEPS * ZERO_SCALE;
    p = (p >= 0) ? (p + div / 2) / div : (p - div / 2) / div;
    return (int16_t)p;
}

/** Начать период заново */
static void period_reset(channel_t *c)
{
    c->acc_ma = 0;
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
                if (z >= ZERO_LO16 && z <= ZERO_HI16) {
                    c->zero16 = z;
                } else {
                    /* Датчика нет или он неисправен. Накопленное за период
                       считалось от прежнего нуля — оно тоже не данные. */
                    c->zero16 = ZERO_NONE;
                    period_reset(c);
                }
            }
        }

        if (c->zero16 != ZERO_NONE && c->n < 0xFFu) {
            /* Период дольше 2,55 с бывает, только если телеметрия не
               собирается; тогда среднее — по первым 255 замерам. */
            c->acc_ma += to_ma(v, c->zero16);
            c->n++;
            if (v >= SAT_HIGH || v <= SAT_LOW) c->edge = 1;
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

    if (c->zero16 == ZERO_NONE) {
        c->last = none;
    } else if (c->n > 0) {
        int32_t a = c->acc_ma;
        int32_t half = c->n / 2;
        a = (a >= 0) ? (a + half) / c->n : (a - half) / c->n;
        c->last.ma = (int16_t)a;
        c->last.state = c->edge ? CURRENT_AT_LEAST : CURRENT_MEASURED;
    }
    /* Замеров не было, а ноль есть: прошлое показание остаётся правдой */
    period_reset(c);
    return c->last;
}
