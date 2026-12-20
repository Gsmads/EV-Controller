/**
 * @file cfg_params.cpp
 * @brief Таблицы реестра параметров
 *
 * Обоснование границ — в шапке cfg_params.h. Смещения берутся через
 * offsetof, а не переписываются числами: поле, переехавшее внутри
 * структуры, не может рассинхронизироваться с таблицей.
 */
#include "cfg_params.h"
#include "cfg_board.h"
#include "util_rom.h"
#include "svc_pedals.h"   /* PEDAL_COMBINE_COUNT */

#include <stddef.h>       /* offsetof */

#define S(field)  ((uint16_t)offsetof(settings_t, field))
#define P(field)  ((uint16_t)offsetof(drive_profile_t, field))

/* Поле, которое прошивка не читает (ADR-0044, AUDIT W-10): запись
   отвергается NACK «не реализовано». Флаг снимается той же правкой, что
   начинает читать поле; совпадение с кодом проверяет CI-сторож
   tools/ci/check_unused_params.py. */
#define UNUSED     PARAM_FLAG_UNUSED

/* Только на стоянке (ADR-0035 §6): поля, смена которых действует сразу
   и опасна, пока машина ещё катится после записи. Любая запись взводит
   блокировку старта (ADR-0030), и газ перестаёт действовать, но спад
   ШИМ длится до 3 с — и всё это время новое значение уже работает.
   Потолок, темпы, пол мотора, геометрия колеса и таймауты пишутся и на
   ходу: в спаде ШИМ они ничего опасного не меняют. Скорость и политика
   UART применяются только при старте. */
#define STOP_ONLY  PARAM_FLAG_REQUIRES_STOP

/* Границы, вытекающие из устройства системы. */
#define ADC_RAW_MAX        1023   /* АЦП десятибитный */
#define PWM_MAX            1023   /* ШИМ десятибитный */
#define CURVE_MAX          2      /* pedal_curve_t: linear, quadratic, s-curve */
#define PERCENT_MAX        100
#define CURRENT_MAX_MA     20000  /* ACS712-20A меряет до 20 А */
/* Частота ШИМ. Вход скорости ZS-X11H по паспорту — 50 Гц…20 кГц
   (docs/datasheets/zs-x11h-v2, стр. 1, 8, 9). Таймер svc_motor_init
   настраивает в Phase-Correct с делителем 1: f = F_CPU / (2 × TOP), а TOP
   не больше 65535, поэтому ниже F_CPU / 131070 = 122,07 Гц частота не идёт —
   запрошенные 50 Гц молча стали бы 122. Граница — пересечение паспорта
   и достижимого. Сменится делитель — сменится и нижняя граница. */
#define PWM_FREQ_MIN_HZ    ((BOARD_CLOCK_HZ + 2UL * 65535UL - 1UL) / (2UL * 65535UL))
#define PWM_FREQ_MAX_HZ    20000

/* ---- Обещания отклика (ADR-0035) ----
   Темпы рампы — единицы ШИМ (0…1023) в секунду. Обещание задаёт время
   прохода всей шкалы при любых настройках; граница темпа считается из него,
   а не выбирается. Время на машине: рампа спадает от текущего ШИМ, который
   не выше 1023, значит обещание держится с любой точки. */
#define RELEASE_PROMISE_MS      3000  /* отпущенный газ: 1023 → 0 не дольше */
#define LIGHT_BRAKE_PROMISE_MS  3500  /* нижний край кривой тормоза; само обещание
                                         лёгкого тормоза с ADR-0038 держит decel_rate:
                                         тормоз не слабее наката, 3,0 с */
#define FULL_BRAKE_PROMISE_MS   1000  /* E-STOP и тормоз 1023 из веба: не дольше;
                                         педалью — до 1,2 с с фильтром (ADR-0035) */
#define ACCEL_PROMISE_MS        500   /* разгон 0 → 1023 не быстрее */

/* Наименьший темп, укладывающийся в обещание (округление вверх),
   и наибольший, не быстрее обещания (округление вниз). */
#define RATE_FLOOR(ms)  ((uint16_t)(((uint32_t)PWM_MAX * 1000UL + (ms) - 1UL) / (ms)))
#define RATE_CEIL(ms)   ((uint16_t)(((uint32_t)PWM_MAX * 1000UL) / (ms)))

/* Фильтр педали: скачок виден на 90 % не позже чем через 250 мс (25 тактов
   при 100 Гц). Экспоненциальный фильтр доходит до 90 % за
   n = ln 0,1 / ln(1 − α/256) тактов: α = 23 → 24,46, то есть 25 тактов;
   α = 22 → 25,5, то есть 26. Число не вычисляется препроцессором, поэтому
   стоит литералом; эталон на целочисленной формуле — test_util_math.c. */
#define PEDAL_EMA_ALPHA_MIN     23

/* Сторож виртуальной педали. Клиент повторяет удерживаемую команду раз
   в 100 мс (PROTOCOL.md): сторож короче двух повторов роняет педаль между
   кадрами, и родительский тормоз мигает. Сверху — обещание: веб,
   замолчавший с газом, ведёт машину не дольше секунды. */
#define PEDAL_REPEAT_MS         100
/* Пульт (ESP32) шлёт LINK_STATUS раз в 200 мс (ESP32_CONTRACT §3); мост
   по USB пока не шлёт (ADR-0006) */
#define LINK_STATUS_PERIOD_MS   200
#define LINK_LOST_DETECT_MAX_MS 2000
#define PEDAL_TIMEOUT_MIN_MS    (2 * PEDAL_REPEAT_MS)
#define PEDAL_TIMEOUT_MAX_MS    1000

/* ====================================================================
 *  Поля профиля режима. Описаны один раз на все девять профилей.
 * ==================================================================== */

/* Запись таблицы в постоянной памяти: описание и имя поля. Имя — тот же
   идентификатор, что в settings_t (#field в макросах ниже): разойтись
   с полем оно не может. Веб строит вкладку настроек из этих имён
   (решение владельца 09.12.2026, развилка 7). Строка длиннее массива —
   ошибка сборки, а не обрезанное имя. */
#define FIELD_NAME_LEN 23
typedef struct {
    param_desc_t d;
    char         name[FIELD_NAME_LEN];
} param_rom_t;

static const param_rom_t UTIL_ROM profile_params[] = {
    /* { id, смещение в drive_profile_t, тип, флаги, min, max }, имя */
    /* Связь: не ниже motor_deadzone, если не ноль (cfg_params_check_relations). */
    { { 0x0101, P(max_pwm),        PARAM_U16, PARAM_FLAG_NONE,     0, PWM_MAX }, "max_pwm" },
    /* Разгон: ноль — «режим не разгоняется». В отличие от нулевого спада
       это безопасно, машина просто не едет; им держатся профили без
       движения, даже если их потолок поднимут (ревью PR #39). Верх —
       обещание без рывка: полная шкала не быстрее 0,5 с (2046). */
    { { 0x0102, P(accel_rate),     PARAM_U16, PARAM_FLAG_NONE,
                                 0, RATE_CEIL(ACCEL_PROMISE_MS) }, "accel_rate" },
    /* Замедление и тормоз: низ — обещания отклика (341, 293, 1023), верх —
       предел типа. Быстрый спад ШИМ на ZS-X11H — накат; тормозит ли
       драйвер мотор при нулевой команде, покажут замеры M1 и M2, и тогда
       верх может понадобиться. Связь: brake_rate_min не выше brake_rate_max. */
    { { 0x0103, P(decel_rate),     PARAM_U16, PARAM_FLAG_TYPE_MAX,
                                 RATE_FLOOR(RELEASE_PROMISE_MS), 65535 }, "decel_rate" },
    { { 0x0104, P(brake_rate_min), PARAM_U16, PARAM_FLAG_TYPE_MAX,
                                 RATE_FLOOR(LIGHT_BRAKE_PROMISE_MS), 65535 }, "brake_rate_min" },
    { { 0x0105, P(brake_rate_max), PARAM_U16, PARAM_FLAG_TYPE_MAX,
                                 RATE_FLOOR(FULL_BRAKE_PROMISE_MS), 65535 }, "brake_rate_max" },
    /* Таймер перенастраивается только при нулевом ШИМ (ТЗ §6.1), смена
       направления на ходу — реверс под нагрузкой: только на стоянке. */
    { { 0x0106, P(pwm_freq_hz),    PARAM_U16, STOP_ONLY,
                                 PWM_FREQ_MIN_HZ, PWM_FREQ_MAX_HZ }, "pwm_freq_hz" },
    { { 0x0107, P(pwm_resolution), PARAM_U8,  STOP_ONLY,           9, 10 }, "pwm_resolution" },
    /* Направление задаёт рычаг (ADR-0040). Поле, которое пишется, но не
       действует, было бы молчаливой заглушкой — хуже того, опасной: Eco
       с direction = 1 поехал бы назад, если бы кто-то начал его читать. */
    { { 0x0108, P(direction),      PARAM_U8,  PARAM_FLAG_READONLY, 0, 1 }, "direction" },
    /* 0xFF означает «брать общую кривую», поэтому допустимо сверх диапазона.
       Кривую профиля не читает никто (T-7): svc_pedals берёт общую. */
    { { 0x0109, P(pedal_curve),    PARAM_U8,  STOP_ONLY | PARAM_FLAG_ALLOW_FF | UNUSED,
                                 0, CURVE_MAX }, "pedal_curve" },
    { { 0x010A, P(_pad),           PARAM_U8,  PARAM_FLAG_READONLY, 0, 0 }, "_pad" },
};

#define PROFILE_PARAM_COUNT ((uint8_t)(sizeof(profile_params) / sizeof(profile_params[0])))

/* ====================================================================
 *  Одиночные поля settings_t
 * ==================================================================== */

static const param_rom_t UTIL_ROM scalar_params[] = {
    /* --- Чтение педалей: калибровка, мёртвая зона, кривая, фильтр.
       Только на стоянке: после записи ШИМ спадает до 3 с, и всё это
       время тормоз читался бы по-новому. Калибровка: сырые значения АЦП;
       связь — min ниже max, иначе педаль читается нулём при любом
       нажатии --- */
    { { 0x0201, S(pedal_gas_min),         PARAM_U16, STOP_ONLY, 0, ADC_RAW_MAX }, "pedal_gas_min" },
    { { 0x0202, S(pedal_gas_max),         PARAM_U16, STOP_ONLY, 0, ADC_RAW_MAX }, "pedal_gas_max" },
    { { 0x0203, S(pedal_brake_min),       PARAM_U16, STOP_ONLY, 0, ADC_RAW_MAX }, "pedal_brake_min" },
    { { 0x0204, S(pedal_brake_max),       PARAM_U16, STOP_ONLY, 0, ADC_RAW_MAX }, "pedal_brake_max" },
    { { 0x0205, S(pedal_gas_deadzone),    PARAM_U8,  STOP_ONLY, 0, PERCENT_MAX }, "pedal_gas_deadzone" },
    { { 0x0206, S(pedal_brake_deadzone),  PARAM_U8,  STOP_ONLY, 0, PERCENT_MAX }, "pedal_brake_deadzone" },
    { { 0x0207, S(pedal_gas_curve),       PARAM_U8,  STOP_ONLY, 0, CURVE_MAX }, "pedal_gas_curve" },
    { { 0x0208, S(pedal_brake_curve),     PARAM_U8,  STOP_ONLY, 0, CURVE_MAX }, "pedal_brake_curve" },
    /* Коэффициент ноль останавливает фильтр: значение никогда не обновится,
       то есть педаль замрёт в последнем прочитанном состоянии. Малый
       коэффициент — почти то же: при alpha = 1 ШИМ после отпускания газа
       спадал 9,6 с. Низ — обещание отклика педали (250 мс до 90 %). */
    { { 0x0209, S(pedal_ema_alpha),       PARAM_U8,  STOP_ONLY,
                                        PEDAL_EMA_ALPHA_MIN, 255 }, "pedal_ema_alpha" },
    { { 0x020A, S(_pad1),                 PARAM_U8,  PARAM_FLAG_READONLY, 0, 0 }, "_pad1" },

    /* --- PID руля. Физической границы нет до замеров на железе.
       Усилителя руля ещё нет: поля не читает никто --- */
    { { 0x0301, S(eps_kp),      PARAM_I16, PARAM_FLAG_TYPE_MAX | UNUSED, -32768, 32767 }, "eps_kp" },
    { { 0x0302, S(eps_ki),      PARAM_I16, PARAM_FLAG_TYPE_MAX | UNUSED, -32768, 32767 }, "eps_ki" },
    { { 0x0303, S(eps_kd),      PARAM_I16, PARAM_FLAG_TYPE_MAX | UNUSED, -32768, 32767 }, "eps_kd" },
    { { 0x0304, S(eps_center),  PARAM_U16, UNUSED,                       0, ADC_RAW_MAX }, "eps_center" },

    /* --- Защита по току: предел задаёт датчик. Защиты ещё нет: ток только
       измеряется (ADR-0043), пороги не читает никто --- */
    { { 0x0401, S(current_limit_soft_ma), PARAM_U16, UNUSED, 0, CURRENT_MAX_MA }, "current_limit_soft_ma" },
    { { 0x0402, S(current_limit_hard_ma), PARAM_U16, UNUSED, 0, CURRENT_MAX_MA }, "current_limit_hard_ma" },
    { { 0x0403, S(current_limit_time_ms), PARAM_U16, PARAM_FLAG_TYPE_MAX | UNUSED, 0, 65535 }, "current_limit_time_ms" },

    /* --- Канал тока (ADR-0045): свойства платы, подбираются на машине.
       Только замер — на ходу писать можно. Чувствительность ноль — деление
       на ноль; сверху — предел типа: у датчиков на малые токи она бывает
       и 400 мВ/А. Напряжения — в пределах опоры АЦП. Связь: край снизу <
       ноль < край сверху, иначе замеренный ноль лежит за краем канала --- */
    { { 0x0404, S(current_mv_per_a_x10),   PARAM_U16, PARAM_FLAG_TYPE_MAX, 1, 65535 }, "current_mv_per_a_x10" },
    { { 0x0405, S(current_zero_mv),        PARAM_U16, PARAM_FLAG_NONE, 0, ADC_REF_MAX_MV }, "current_zero_mv" },
    { { 0x0406, S(current_zero_window_mv), PARAM_U16, PARAM_FLAG_NONE, 0, ADC_REF_MAX_MV }, "current_zero_window_mv" },
    { { 0x0407, S(current_min_mv),         PARAM_U16, PARAM_FLAG_NONE, 0, ADC_REF_MAX_MV }, "current_min_mv" },
    { { 0x0408, S(current_max_mv),         PARAM_U16, PARAM_FLAG_NONE, 0, ADC_REF_MAX_MV }, "current_max_mv" },

    /* --- Таймауты связи. uart_timeout_ms — сколько молчит пульт, прежде
       чем связь считается потерянной (ADR-0006). Пульт шлёт LINK_STATUS
       раз в 200 мс: короче двух периодов — ложные потери; сверху —
       обещание: отказ пульта замечен не позже 2 с --- */
    { { 0x0501, S(uart_timeout_ms),       PARAM_U16, PARAM_FLAG_NONE,
                                        2 * LINK_STATUS_PERIOD_MS, LINK_LOST_DETECT_MAX_MS }, "uart_timeout_ms" },
    { { 0x0502, S(uart_pedal_timeout_ms), PARAM_U16, PARAM_FLAG_NONE,
                                        PEDAL_TIMEOUT_MIN_MS, PEDAL_TIMEOUT_MAX_MS }, "uart_pedal_timeout_ms" },

    /* --- Электронный дифференциал: ещё нет, поля не читает никто --- */
    { { 0x0601, S(diff_enabled), PARAM_U8, UNUSED, 0, 1 }, "diff_enabled" },
    { { 0x0602, S(diff_gain),    PARAM_U8, UNUSED, 0, PERCENT_MAX }, "diff_gain" },

    /* --- Мотор. Связь: пол не выше потолка ни одного режима с движением --- */
    { { 0x0701, S(motor_deadzone), PARAM_U8, PARAM_FLAG_NONE, 0, 255 }, "motor_deadzone" },
    /* Полярность DIR «вперёд» по колёсам: два бита (ADR-0028). На ходу
       её смена — реверс под газом, поэтому только на стоянке. До прозвонки
       раскладки 595 (A-2) — только 0: см. BOARD_595_LAYOUT_CONFIRMED. */
    { { 0x0702, S(motor_fwd_dir_high), PARAM_U8, STOP_ONLY,
      0, BOARD_595_LAYOUT_CONFIRMED ? 3 : 0 }, "motor_fwd_dir_high" },

    /* --- Комбинаторы педалей (ADR-0004). Решают, чья педаль действует:
       смена на ходу может отнять у родителя удерживаемый тормоз. Тормоз
       в машине — только MAX (BOARD_BRAKE_COMBINATOR_ANY): иначе одна
       сторона ослабляет тормоз другой. Газ — любой: газ, отнятый у
       ребёнка, машину не разгонит --- */
    { { 0x0801, S(gas_combinator),   PARAM_U8, STOP_ONLY, 0, PEDAL_COMBINE_COUNT - 1 }, "gas_combinator" },
    { { 0x0802, S(brake_combinator), PARAM_U8, STOP_ONLY, 0,
      BOARD_BRAKE_COMBINATOR_ANY ? PEDAL_COMBINE_COUNT - 1 : PEDAL_COMBINE_MAX }, "brake_combinator" },

    /* --- UART (ADR-0016, ADR-0019) --- */
    { { 0x0901, S(uart_baud_code),  PARAM_U8, PARAM_FLAG_NONE, 0, UART_BAUD_CODE_COUNT - 1 }, "uart_baud_code" },
    { { 0x0902, S(uart_tx_policy),  PARAM_U8, PARAM_FLAG_NONE, 0, 1 }, "uart_tx_policy" },
    /* Границы испытательного периода названы в самом ADR-0019. Смены
       скорости с откатом ещё нет: период не читает никто. */
    { { 0x0903, S(uart_baud_probation_ms), PARAM_U16, UNUSED, 2000, 60000 }, "uart_baud_probation_ms" },

    /* --- Карта каналов АЦП (ADR-0009, ADR-0020). Смена канала на ходу
       запрещена тем же ADR-0009 --- */
    { { 0x0A01, S(adc_ch_pedal_gas),     PARAM_U8, STOP_ONLY, 0, ADC_CHANNEL_COUNT - 1 }, "adc_ch_pedal_gas" },
    { { 0x0A02, S(adc_ch_pedal_brake),   PARAM_U8, STOP_ONLY, 0, ADC_CHANNEL_COUNT - 1 }, "adc_ch_pedal_brake" },
    { { 0x0A03, S(adc_ch_current_right), PARAM_U8, STOP_ONLY, 0, ADC_CHANNEL_COUNT - 1 }, "adc_ch_current_right" },
    { { 0x0A04, S(adc_ch_current_left),  PARAM_U8, STOP_ONLY, 0, ADC_CHANNEL_COUNT - 1 }, "adc_ch_current_left" },
    { { 0x0A05, S(adc_ch_steering_pos),  PARAM_U8, STOP_ONLY, 0, ADC_CHANNEL_COUNT - 1 }, "adc_ch_steering_pos" },
    /* Опора АЦП — напряжение AVCC, а AVCC соединена с VCC. ATmega328P на
       16 МГц работает при VCC 4,5…5,5 В (даташит, «Speed Grades»): за этими
       пределами опора — не та плата. Действует сразу и только на замер тока
       (ADR-0045): писать можно и на ходу. */
    { { 0x0A06, S(adc_ref_mv), PARAM_U16, PARAM_FLAG_NONE, ADC_REF_MIN_MV, ADC_REF_MAX_MV }, "adc_ref_mv" },

    /* --- Геометрия колеса и энкодера (ADR-0023) ---
       Нижняя граница 1: ноль импульсов на оборот — деление на ноль, нулевой
       диаметр — машина, которая едет и всегда показывает ноль. Верхние
       границы выведены в cfg_board.h из разрядности расчёта, а не выбраны
       по вкусу; физического смысла в них нет, и они сузятся после замеров
       на машине. */
    { { 0x0B01, S(encoder_pulses_per_rev), PARAM_U16, PARAM_FLAG_TYPE_MAX, 1, ENCODER_PPR_MAX }, "encoder_pulses_per_rev" },
    { { 0x0B02, S(wheel_diameter_mm),      PARAM_U16, PARAM_FLAG_TYPE_MAX, 1, WHEEL_DIAMETER_MM_MAX }, "wheel_diameter_mm" },
    /* Фильтр дребезга (ADR-0045): 0 — выключен. Сверху — предел типа,
       65,5 мс: он меньше половины порога остановки, поэтому фильтр может
       занизить скорость, но не превратит едущее колесо в стоящее —
       принятый интервал не длиннее порога плюс период. Сузится после
       замеров помех на машине. На ходу можно: машиной он не управляет. */
    { { 0x0B03, S(encoder_min_period_us),  PARAM_U16, PARAM_FLAG_TYPE_MAX, 0, 65535 }, "encoder_min_period_us" },

    /* --- Потеря связи (v6), ADR-0006 --- */
    { { 0x0C01, S(link_lost_policy),   PARAM_U8, PARAM_FLAG_NONE, 0, LINK_POLICY_COUNT - 1 }, "link_lost_policy" },
    { { 0x0C02, S(remote_lost_policy), PARAM_U8, PARAM_FLAG_NONE, 0, LINK_POLICY_COUNT - 1 }, "remote_lost_policy" },
    /* Разрешение запуска (v10), ADR-0048: действует при следующем
       включении, поэтому на ходу можно — машину сейчас оно не трогает */
    { { 0x0C03, S(start_lock),         PARAM_U8, PARAM_FLAG_NONE, 0, 1 }, "start_lock" },

    /* --- Рычаг (v7), ADR-0040: только профили «вперёд». На ходу можно —
       это как переключить позицию рычага --- */
    { { 0x0D01, S(lever_f1_profile), PARAM_U8, PARAM_FLAG_NONE, DRIVE_MODE_ECO, DRIVE_MODE_SPORT }, "lever_f1_profile" },
    { { 0x0D02, S(lever_f2_profile), PARAM_U8, PARAM_FLAG_NONE, DRIVE_MODE_ECO, DRIVE_MODE_SPORT }, "lever_f2_profile" },
    /* Входы рычага и их полярность (v12), ADR-0057. Номер — бит порта 1
       PCA9535, 0xFF — положение не назначено. Связку (два положения на
       одном входе, разная полярность) здесь не проверяем: поля меняются по
       одному и в любом порядке, а промежуточная связка неизбежно бывает
       неверной. Её проверяет svc_mode при каждом чтении и держит рычаг в P
       (LEVER_CONFIG). Менять — только на стоянке: на ходу перестановка
       входов — то же, что дёрнуть рычаг. */
    { { 0x0D03, S(din_lever_p),  PARAM_U8, STOP_ONLY | PARAM_FLAG_ALLOW_FF, 0, DIN_COUNT - 1 }, "din_lever_p" },
    { { 0x0D04, S(din_lever_r),  PARAM_U8, STOP_ONLY | PARAM_FLAG_ALLOW_FF, 0, DIN_COUNT - 1 }, "din_lever_r" },
    { { 0x0D05, S(din_lever_f1), PARAM_U8, STOP_ONLY | PARAM_FLAG_ALLOW_FF, 0, DIN_COUNT - 1 }, "din_lever_f1" },
    { { 0x0D06, S(din_lever_f2), PARAM_U8, STOP_ONLY | PARAM_FLAG_ALLOW_FF, 0, DIN_COUNT - 1 }, "din_lever_f2" },
    /* Бит N = 1 — вход N включён единицей. Маска на все восемь входов,
       поэтому любое значение байта допустимо. */
    { { 0x0D07, S(din_active_high), PARAM_U8, STOP_ONLY, 0, 255 }, "din_active_high" },
};

#define SCALAR_PARAM_COUNT ((uint8_t)(sizeof(scalar_params) / sizeof(scalar_params[0])))

/* ==================================================================== */

static void load(const param_desc_t *src, param_desc_t *out)
{
    util_rom_read_block(out, src, (uint8_t)sizeof(param_desc_t));
}

/** Размер поля по типу. */
static uint8_t type_size(uint8_t type)
{
    return (type == PARAM_U8) ? 1 : 2;
}

uint8_t cfg_params_count(void)
{
    return (uint8_t)(SCALAR_PARAM_COUNT + PROFILE_PARAM_COUNT);
}

uint8_t cfg_params_get(uint8_t index, param_desc_t *out)
{
    if (index < SCALAR_PARAM_COUNT) {
        load(&scalar_params[index].d, out);
        return 1;
    }
    index = (uint8_t)(index - SCALAR_PARAM_COUNT);
    if (index < PROFILE_PARAM_COUNT) {
        load(&profile_params[index].d, out);
        return 1;
    }
    return 0;
}

uint8_t cfg_params_find_by_id(uint16_t id, param_desc_t *out)
{
    for (uint8_t i = 0; i < cfg_params_count(); i++) {
        param_desc_t d;
        (void)cfg_params_get(i, &d);
        if (d.id == id) {
            *out = d;
            return 1;
        }
    }
    return 0;
}

uint8_t cfg_params_find_by_offset(uint16_t offset, param_desc_t *out)
{
    const uint16_t profiles_at   = S(profiles);
    const uint16_t profile_size  = (uint16_t)sizeof(drive_profile_t);
    const uint16_t profiles_end  = (uint16_t)(profiles_at + profile_size * DRIVE_MODE_COUNT);

    if (offset >= profiles_at && offset < profiles_end) {
        uint16_t rel   = (uint16_t)(offset - profiles_at);
        uint16_t field = (uint16_t)(rel % profile_size);
        for (uint8_t i = 0; i < PROFILE_PARAM_COUNT; i++) {
            param_desc_t d;
            load(&profile_params[i].d, &d);
            if (d.offset == field) {
                /* Наружу отдаётся смещение в settings_t, а не в профиле:
                   вызывающий работает с одной системой координат. */
                d.offset = offset;
                *out = d;
                return 1;
            }
        }
        return 0;
    }

    for (uint8_t i = 0; i < SCALAR_PARAM_COUNT; i++) {
        param_desc_t d;
        load(&scalar_params[i].d, &d);
        if (d.offset == offset) {
            *out = d;
            return 1;
        }
    }
    return 0;
}

uint8_t cfg_params_decode(const param_desc_t *d, const void *data,
                          uint8_t size, int32_t *out)
{
    if (size != type_size(d->type)) {
        return PARAM_SIZE_MISMATCH;
    }
    const uint8_t *p = (const uint8_t *)data;
    if (d->type == PARAM_U8) {
        *out = (int32_t)p[0];
    } else {
        uint16_t raw = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
        *out = (d->type == PARAM_I16) ? (int32_t)(int16_t)raw : (int32_t)raw;
    }
    return PARAM_OK;
}

uint8_t cfg_params_check(const param_desc_t *d, int32_t value)
{
    if (d->flags & PARAM_FLAG_READONLY) {
        return PARAM_READONLY;
    }
    if ((d->flags & PARAM_FLAG_ALLOW_FF) && value == 0xFF) {
        return PARAM_OK;
    }
    if (value < d->min || value > d->max) {
        return PARAM_OUT_OF_RANGE;
    }
    return PARAM_OK;
}

/* ====================================================================
 *  Связи полей и проверка образа целиком (ADR-0035)
 * ==================================================================== */

uint8_t cfg_params_check_relations(const settings_t *s)
{
    /* min не ниже max: util_map_u16 отдаёт 0 при любом нажатии. Для газа
       это мёртвая педаль, для тормоза — тормоз, которого нет. */
    if (s->pedal_gas_min   >= s->pedal_gas_max)   return PARAM_RELATION;
    if (s->pedal_brake_min >= s->pedal_brake_max) return PARAM_RELATION;

    for (uint8_t m = 0; m < DRIVE_MODE_COUNT; m++) {
        const drive_profile_t *p = &s->profiles[m];
        /* Сильнее нажатие — не слабее тормоз. При min > max формула темпа
           к тому же расходится между AVR и компьютером (T-8). */
        if (p->brake_rate_min > p->brake_rate_max) return PARAM_RELATION;
        /* Пол мотора не выше потолка режима: иначе Eco, ограниченный
           родителем до 100, едет на 255. Режим с потолком 0 не едет вовсе,
           пол к нему не относится. */
        if (p->max_pwm > 0 && s->motor_deadzone > p->max_pwm) return PARAM_RELATION;
    }

    /* Канал тока (ADR-0045): ноль датчика внутри линейного участка. Иначе
       замеренный на стоянке ноль сам лежит за краем канала, и каждый кадр
       был бы оценкой «не меньше» вокруг нуля. */
    if (!(s->current_min_mv < s->current_zero_mv && s->current_zero_mv < s->current_max_mv))
        return PARAM_RELATION;

    /* Карта каналов: два сигнала на одном входе (ADR-0009). */
    if (cfg_settings_validate_adc(s) != ADC_MAP_OK) return PARAM_RELATION;

    return PARAM_OK;
}

uint16_t cfg_params_field_count(void)
{
    return (uint16_t)(SCALAR_PARAM_COUNT + (uint16_t)PROFILE_PARAM_COUNT * DRIVE_MODE_COUNT);
}

uint8_t cfg_params_field(uint16_t index, param_desc_t *out)
{
    if (index < SCALAR_PARAM_COUNT) {
        load(&scalar_params[index].d, out);
        return 1;
    }
    index = (uint16_t)(index - SCALAR_PARAM_COUNT);
    if (index >= (uint16_t)PROFILE_PARAM_COUNT * DRIVE_MODE_COUNT) {
        return 0;
    }
    uint8_t mode  = (uint8_t)(index / PROFILE_PARAM_COUNT);
    uint8_t field = (uint8_t)(index % PROFILE_PARAM_COUNT);
    load(&profile_params[field].d, out);
    out->offset = (uint16_t)(S(profiles) + (uint16_t)mode * sizeof(drive_profile_t)
                             + out->offset);
    return 1;
}

uint8_t cfg_params_size(const param_desc_t *d)
{
    return type_size(d->type);
}

/* Имена профилей в порядке drive_mode_id_t: «eco.decel_rate» */
static const char UTIL_ROM mode_names[DRIVE_MODE_COUNT][10] = {
    "locked", "neutral", "handbrake", "eco", "normal",
    "sport", "reverse", "parent", "failsafe"
};
static_assert(DRIVE_MODE_COUNT == 9 && DRIVE_MODE_ECO == 3 && DRIVE_MODE_FAILSAFE == 8,
              "mode_names — в порядке drive_mode_id_t");

uint8_t cfg_params_field_name(uint16_t index, char *buf, uint8_t size)
{
    char    field[FIELD_NAME_LEN];
    char    mode[10];
    uint8_t mode_len = 0;

    if (index < SCALAR_PARAM_COUNT) {
        util_rom_read_block(field, scalar_params[index].name, FIELD_NAME_LEN);
    } else {
        index = (uint16_t)(index - SCALAR_PARAM_COUNT);
        if (index >= (uint16_t)PROFILE_PARAM_COUNT * DRIVE_MODE_COUNT) return 0;
        util_rom_read_block(mode, mode_names[index / PROFILE_PARAM_COUNT], sizeof(mode));
        util_rom_read_block(field, profile_params[index % PROFILE_PARAM_COUNT].name,
                            FIELD_NAME_LEN);
        while (mode_len < sizeof(mode) && mode[mode_len]) mode_len++;
    }
    uint8_t field_len = 0;
    while (field_len < FIELD_NAME_LEN && field[field_len]) field_len++;

    uint8_t total = (uint8_t)(mode_len + (mode_len ? 1 : 0) + field_len);
    if (total > CFG_PARAMS_NAME_MAX || total + 1u > size) return 0;   /* не обрезаем */

    uint8_t n = 0;
    for (uint8_t i = 0; i < mode_len; i++) buf[n++] = mode[i];
    if (mode_len) buf[n++] = '.';
    for (uint8_t i = 0; i < field_len; i++) buf[n++] = field[i];
    buf[n] = '\0';
    return n;
}
