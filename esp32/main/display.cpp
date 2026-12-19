/**
 * @file display.cpp
 * @brief Круглый дисплей: GC9A01 по SPI, LVGL 9, экраны по макету (ADR-0054)
 *
 * Что показать, решает ядро (esp32/core/dash, тесты на компьютере); здесь
 * только рисование. Своя задача с низким приоритетом на втором ядре:
 * связь с Nano, мост и WiFi её не ждут. Все вызовы LVGL — из этой задачи.
 *
 * Выводы — разъём радиомодуля (ADR-0054): SPI3 (VSPI) на своих выводах
 * IO_MUX, DC и RST — бывшие CE и RST радиомодуля. У модуля на 7 контактов
 * подсветка горит всегда.
 *
 * Помеха (провод рядом с моторами, разряд с пальца) может сбить регистры
 * панели: перевернуть картинку или погасить её. Раз в DISP_REFRESH_MS
 * регистры пишутся заново и экран перерисовывается целиком — сбой живёт
 * секунды, а не до выключения.
 */
#include "display.h"
#include "dash.h"
#include "ev_bridge.h"
#include "wifi_mgr.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_gc9a01.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "lvgl.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "display";

#define DISP_PIN_SCLK    18          /* CLK разъёма радиомодуля (IO_MUX VSPI) */
#define DISP_PIN_MOSI    23          /* MOSI */
#define DISP_PIN_CS      5           /* CS */
#define DISP_PIN_DC      22          /* CE радиомодуля */
#define DISP_PIN_RST     21          /* RST радиомодуля */
#define DISP_SPI_HOST    SPI3_HOST
/** 20 МГц: весь экран — 46 мс, цифры и дуга — 5–10 мс. Короткий провод
    держит и 40 МГц; длинный, рядом с моторами — понижать. */
#define DISP_SPI_HZ      (20 * 1000 * 1000)
#define DISP_W           240
#define DISP_H           240
#define DISP_BUF_LINES   24          /* два буфера по 24 строки: один уходит по DMA, в другой рисуем */
#define DISP_TASK_PRIO   2           /* ниже приёма UART (11), моста (10) и WiFi (3) */
#define DISP_TASK_CORE   1           /* WiFi — на ядре 0 */
#define DISP_FRAME_MS    33          /* ядро dash и LVGL — 30 раз в секунду */
#define DISP_REFRESH_MS  10000u      /* регистры панели заново и полный кадр */
#define DISP_BOOT_SWEEP_MS 1600u     /* заставка: дуга заполняется за это время */
#define DISP_STATS_MS    10000u      /* через столько после включения — память в консоль */

#define SCALE_X10        ((int32_t)DASH_SCALE_KMH * 10)
#define TICKS_MAX        24
#define CX               120
#define CY               120
#define R_ARC            107         /* середина дуги скорости */
#define W_ARC            10

extern "C" {
LV_FONT_DECLARE(ev_font_speed74)
LV_FONT_DECLARE(ev_font_frac36)
LV_FONT_DECLARE(ev_font_big46)
LV_FONT_DECLARE(ev_font_title22)
LV_FONT_DECLARE(ev_font_gear17)
LV_FONT_DECLARE(ev_font_chip14)
LV_FONT_DECLARE(ev_font_text14)
LV_FONT_DECLARE(ev_font_small12)
}

/* ---- Цвета макета ---- */
#define C_BG        0x000000
#define C_TRACK     0x1E232C
#define C_TICK      0x343C4A
#define C_TICK_MAJ  0x646C7A
#define C_TXT       0xF6F7F9
#define C_TXT2      0x969EAA
#define C_TXT3      0x464E5C
#define C_ON_PILL   0x0A0C10
#define C_TURN      0x22C55E
#define C_HEAD      0x60A5FA
#define C_PINK      0xFCA5A5

static lv_color_t col(uint32_t hex) { return lv_color_hex(hex); }

static uint32_t palette(uint8_t c)
{
    switch (c) {
    case DASH_COLOR_PARK:    return 0xE5E7EB;
    case DASH_COLOR_ECO:     return 0x34D399;
    case DASH_COLOR_NORMAL:  return 0x38BDF8;
    case DASH_COLOR_SPORT:   return 0xFB8C3C;
    case DASH_COLOR_REVERSE: return 0xFABE28;
    case DASH_COLOR_PARENT:  return 0x818CF8;
    case DASH_COLOR_READY:   return 0x22C55E;
    case DASH_COLOR_WARN:    return 0xFABE28;
    case DASH_COLOR_ALARM:   return 0xEF4444;
    default:                 return C_TXT3;
    }
}

/* ==================================================================== */
/*  Панель и LVGL                                                       */
/* ==================================================================== */

static esp_lcd_panel_handle_t s_panel;
static lv_display_t          *s_disp;

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/** Кусок кадра ушёл по DMA — LVGL может рисовать в этот буфер снова */
static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    (void)io;
    (void)e;
    lv_display_flush_ready((lv_display_t *)ctx);
    return false;
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)d;
    /* LVGL рисует RGB565 младшим байтом вперёд, панель ждёт старшим */
    lv_draw_sw_rgb565_swap(px, (uint32_t)(lv_area_get_width(a) * lv_area_get_height(a)));
    esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
}

/** Ориентация и цвета — в init и при каждом обновлении регистров */
static void panel_regs(void)
{
    esp_lcd_panel_invert_color(s_panel, true);       /* у GC9A01 цвета инвертированы */
    esp_lcd_panel_mirror(s_panel, true, false);
    esp_lcd_panel_disp_on_off(s_panel, true);
}

static bool panel_init(void)
{
    spi_bus_config_t bc;
    memset(&bc, 0, sizeof(bc));
    bc.sclk_io_num = DISP_PIN_SCLK;
    bc.mosi_io_num = DISP_PIN_MOSI;
    bc.miso_io_num = -1;
    bc.quadwp_io_num = -1;
    bc.quadhd_io_num = -1;
    bc.max_transfer_sz = DISP_W * DISP_BUF_LINES * 2;
    if (spi_bus_initialize(DISP_SPI_HOST, &bc, SPI_DMA_CH_AUTO) != ESP_OK) return false;

    size_t buf_bytes = (size_t)DISP_W * DISP_BUF_LINES * 2;
    void *b1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA);
    void *b2 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA);
    if (!b1 || !b2) return false;

    lv_init();
    lv_tick_set_cb(tick_ms);
    s_disp = lv_display_create(DISP_W, DISP_H);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_set_buffers(s_disp, b1, b2, (uint32_t)buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

    esp_lcd_panel_io_spi_config_t io;
    memset(&io, 0, sizeof(io));
    io.cs_gpio_num = (gpio_num_t)DISP_PIN_CS;
    io.dc_gpio_num = (gpio_num_t)DISP_PIN_DC;
    io.spi_mode = 0;
    io.pclk_hz = DISP_SPI_HZ;
    io.trans_queue_depth = 10;
    io.on_color_trans_done = on_trans_done;
    io.user_ctx = s_disp;
    io.lcd_cmd_bits = 8;
    io.lcd_param_bits = 8;
    esp_lcd_panel_io_handle_t io_h = NULL;
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)DISP_SPI_HOST, &io, &io_h) != ESP_OK) return false;

    esp_lcd_panel_dev_config_t pc;
    memset(&pc, 0, sizeof(pc));
    pc.reset_gpio_num = (gpio_num_t)DISP_PIN_RST;
    pc.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
    pc.bits_per_pixel = 16;
    if (esp_lcd_new_panel_gc9a01(io_h, &pc, &s_panel) != ESP_OK) return false;
    if (esp_lcd_panel_reset(s_panel) != ESP_OK) return false;
    if (esp_lcd_panel_init(s_panel) != ESP_OK) return false;
    panel_regs();
    return true;
}

/* ==================================================================== */
/*  Построение экранов                                                  */
/* ==================================================================== */

static struct {
    lv_obj_t *glow1, *glow2, *arc;           /* дуга скорости: два слоя свечения и сама дуга */
    lv_obj_t *ticks[TICKS_MAX];
    int       nticks;
    lv_obj_t *end0, *end1;                   /* «0» и верх шкалы */
    lv_obj_t *gear_pill, *gear[4];
    lv_obj_t *chip, *chip_lbl;
    lv_obj_t *arrow_l, *arrow_r;             /* контейнеры стрелок */
    lv_obj_t *c_speed, *spd_int, *spd_frac, *units;
    lv_obj_t *c_icons, *icon_head, *icon_phone;
    lv_obj_t *c_park, *park_peak, *park_wifi, *park_ip;
    lv_obj_t *c_inter, *c_estop, *c_lock;
    lv_obj_t *c_nolink, *nolink_line;
    lv_obj_t *c_other, *other_line;
    lv_obj_t *c_boot;
} ui;

static lv_point_precise_t s_tick_pts[TICKS_MAX][2];

static void show(lv_obj_t *o, bool on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/** Верх строки, чтобы базовая линия шрифта легла на baseline */
static int32_t top_of(const lv_font_t *f, int32_t baseline)
{
    return baseline - f->line_height + f->base_line;
}

static lv_obj_t *mk_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *mk_screen_box(lv_obj_t *parent) { return mk_box(parent, 0, 0, DISP_W, DISP_H); }

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, col(color), 0);
    lv_label_set_text(l, text);
    return l;
}

/** Надпись по центру x = cx, базовая линия — baseline */
static lv_obj_t *mk_center(lv_obj_t *parent, const lv_font_t *f, uint32_t color, const char *text,
                           int32_t baseline, int32_t width = 220, int32_t cx = CX)
{
    lv_obj_t *l = mk_label(parent, f, color, text);
    lv_obj_set_width(l, width);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(l, cx - width / 2, top_of(f, baseline));
    return l;
}

static lv_obj_t *mk_line(lv_obj_t *parent, const lv_point_precise_t *pts, uint32_t n, int32_t w, uint32_t color)
{
    lv_obj_t *l = lv_line_create(parent);
    lv_obj_remove_style_all(l);
    lv_line_set_points(l, pts, n);
    lv_obj_set_style_line_width(l, w, 0);
    lv_obj_set_style_line_color(l, col(color), 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_pos(l, 0, 0);
    return l;
}

static lv_obj_t *mk_rect(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius,
                         uint32_t fill, int32_t border = 0, uint32_t border_color = 0)
{
    lv_obj_t *o = mk_box(parent, x, y, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    if (border) {
        lv_obj_set_style_border_width(o, border, 0);
        lv_obj_set_style_border_color(o, col(border_color), 0);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    } else {
        lv_obj_set_style_bg_color(o, col(fill), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    return o;
}

/** Дуга-значок: центр (cx, cy), радиус до внешнего края r, углы как у LVGL */
static lv_obj_t *mk_icon_arc(lv_obj_t *parent, int32_t cx, int32_t cy, int32_t r, int32_t w,
                             int32_t a1, int32_t a2, uint32_t color, bool rounded = true)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(a, cx - r, cy - r);
    lv_obj_set_size(a, 2 * r, 2 * r);
    lv_arc_set_rotation(a, 0);
    lv_arc_set_bg_angles(a, a1, a2);
    lv_arc_set_value(a, lv_arc_get_min_value(a));
    lv_obj_set_style_arc_width(a, w, LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, col(color), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, rounded, LV_PART_MAIN);
    return a;
}

/** Кольцо шкалы: середина на радиусе rc, толщина w, свой угол поворота */
static lv_obj_t *mk_gauge_arc(lv_obj_t *parent, int32_t rc, int32_t w)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    int32_t size = 2 * rc + w;
    lv_obj_set_pos(a, CX - size / 2, CY - size / 2);
    lv_obj_set_size(a, size, size);
    lv_arc_set_rotation(a, 135);
    lv_arc_set_bg_angles(a, 0, 270);
    lv_arc_set_range(a, 0, SCALE_X10);
    lv_arc_set_value(a, 0);
    lv_obj_set_style_arc_width(a, w, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    return a;
}

static void polar(int32_t r, float deg, lv_point_precise_t *p)
{
    float a = deg * 3.14159265f / 180.0f;
    p->x = (lv_value_precise_t)lroundf((float)CX + (float)r * cosf(a));
    p->y = (lv_value_precise_t)lroundf((float)CY + (float)r * sinf(a));
}

static float value_angle(int32_t kmh) { return 135.0f + 270.0f * (float)kmh / (float)DASH_SCALE_KMH; }

/* ---- Значки: координаты — центр значка ---- */

static lv_obj_t *mk_arrow(lv_obj_t *parent, bool left)
{
    static const lv_point_precise_t L_SHAFT[] = { { 56, 100 }, { 38, 100 } };
    static const lv_point_precise_t L_HEAD[]  = { { 45, 92 }, { 37, 100 }, { 45, 108 } };
    static const lv_point_precise_t R_SHAFT[] = { { 184, 100 }, { 202, 100 } };
    static const lv_point_precise_t R_HEAD[]  = { { 195, 92 }, { 203, 100 }, { 195, 108 } };
    lv_obj_t *c = mk_screen_box(parent);
    mk_line(c, left ? L_SHAFT : R_SHAFT, 2, 5, C_TURN);
    mk_line(c, left ? L_HEAD : R_HEAD, 3, 5, C_TURN);
    return c;
}

/** Фара: полукруг справа, три луча слева. Контейнер 26×16 */
static lv_obj_t *mk_icon_head(lv_obj_t *parent)
{
    static const lv_point_precise_t RAY[3][2] = {
        { { 2, 3 }, { 8, 3 } }, { { 2, 8 }, { 8, 8 } }, { { 2, 13 }, { 8 , 13 } } };
    lv_obj_t *c = mk_box(parent, 0, 0, 26, 16);
    mk_icon_arc(c, 15, 8, 8, 8, 270, 90, C_HEAD, false);
    mk_rect(c, 13, 0, 4, 16, 1, C_HEAD);
    for (int i = 0; i < 3; i++) mk_line(c, RAY[i], 2, 2, C_HEAD);
    return c;
}

/** Телефон: корпус и волна связи. Контейнер 26×22 */
static lv_obj_t *mk_icon_phone(lv_obj_t *parent)
{
    lv_obj_t *c = mk_box(parent, 0, 0, 26, 22);
    mk_rect(c, 6, 5, 11, 16, 3, 0, 2, C_TXT2);
    mk_icon_arc(c, 18, 6, 6, 2, 280, 350, C_TXT2);
    mk_icon_arc(c, 18, 6, 3, 2, 280, 350, C_TXT2);
    return c;
}

/** WiFi: три дуги и точка. Контейнер 26×16 */
static lv_obj_t *mk_icon_wifi(lv_obj_t *parent)
{
    lv_obj_t *c = mk_box(parent, 0, 0, 26, 16);
    for (int r = 4; r <= 12; r += 4) mk_icon_arc(c, 13, 15, r, 2, 225, 315, C_TXT2);
    mk_rect(c, 11, 12, 4, 4, LV_RADIUS_CIRCLE, C_TXT2);
    return c;
}

/** Замок: дужка, корпус, скважина. Центр (cx, cy) */
static void mk_icon_lock(lv_obj_t *parent, int32_t cx, int32_t cy, uint32_t color)
{
    static lv_point_precise_t legs[2][2];
    lv_obj_t *c = mk_box(parent, cx - 16, cy - 23, 32, 44);
    mk_icon_arc(c, 16, 11, 10, 4, 180, 360, color, false);
    legs[0][0].x = 8;  legs[0][0].y = 11; legs[0][1].x = 8;  legs[0][1].y = 20;
    legs[1][0].x = 24; legs[1][0].y = 11; legs[1][1].x = 24; legs[1][1].y = 20;
    lv_obj_t *l0 = mk_line(c, legs[0], 2, 4, color);
    lv_obj_t *l1 = mk_line(c, legs[1], 2, 4, color);
    lv_obj_set_style_line_rounded(l0, false, 0);
    lv_obj_set_style_line_rounded(l1, false, 0);
    mk_rect(c, 0, 18, 32, 25, 6, color);
    mk_rect(c, 13, 25, 6, 6, LV_RADIUS_CIRCLE, C_BG);
    mk_rect(c, 15, 28, 2, 7, 1, C_BG);
}

/** Педаль газа и стрелка вверх: «отпусти» */
static void mk_icon_pedal(lv_obj_t *parent, uint32_t color)
{
    static const lv_point_precise_t GROOVE[4][2] = {
        { { 103, 98 }, { 113, 98 } }, { { 103, 104 }, { 113, 104 } },
        { { 103, 110 }, { 113, 110 } }, { { 103, 116 }, { 113, 116 } } };
    static const lv_point_precise_t UP_SHAFT[] = { { 136, 117 }, { 136, 94 } };
    static const lv_point_precise_t UP_HEAD[]  = { { 128, 100 }, { 136, 91 }, { 144, 100 } };
    mk_rect(parent, 96, 89, 24, 34, 6, 0, 3, color);
    for (int i = 0; i < 4; i++) mk_line(parent, GROOVE[i], 2, 2, color);
    mk_line(parent, UP_SHAFT, 2, 5, color);
    mk_line(parent, UP_HEAD, 3, 5, color);
}

static void build_gauge(lv_obj_t *scr)
{
    ui.glow1 = mk_gauge_arc(scr, R_ARC, 22);
    ui.glow2 = mk_gauge_arc(scr, R_ARC, 16);
    lv_obj_set_style_arc_opa(ui.glow1, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(ui.glow2, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(ui.glow1, 38, LV_PART_INDICATOR);     /* 15 % */
    lv_obj_set_style_arc_opa(ui.glow2, 64, LV_PART_INDICATOR);     /* 25 % */

    ui.arc = mk_gauge_arc(scr, R_ARC, W_ARC);
    lv_obj_set_style_arc_color(ui.arc, col(C_TRACK), LV_PART_MAIN);
    /* Белая точка на конце дуги — ручка дуги LVGL: 10 − 2·2 = 6 пикселей */
    lv_obj_set_style_bg_color(ui.arc, col(C_TXT), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(ui.arc, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(ui.arc, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(ui.arc, -2, LV_PART_KNOB);

    /* Риски: шаг 1, 5 или 10 км/ч — чтобы их было не больше двадцати; длинные — у концов */
    int32_t step = DASH_SCALE_KMH <= 20 ? 1 : DASH_SCALE_KMH <= 60 ? 5 : 10;
    ui.nticks = 0;
    for (int32_t v = 0; v <= (int32_t)DASH_SCALE_KMH && ui.nticks < TICKS_MAX - 1; v += step) {
        bool major = (v == 0);
        polar(major ? 91 : 94, value_angle(v), &s_tick_pts[ui.nticks][0]);
        polar(98, value_angle(v), &s_tick_pts[ui.nticks][1]);
        ui.ticks[ui.nticks] = mk_line(scr, s_tick_pts[ui.nticks], 2, major ? 2 : 1, major ? C_TICK_MAJ : C_TICK);
        ui.nticks++;
    }
    if (DASH_SCALE_KMH % step) {                 /* верх шкалы не кратен шагу — своя риска */
        polar(91, value_angle(DASH_SCALE_KMH), &s_tick_pts[ui.nticks][0]);
        polar(98, value_angle(DASH_SCALE_KMH), &s_tick_pts[ui.nticks][1]);
        ui.ticks[ui.nticks] = mk_line(scr, s_tick_pts[ui.nticks], 2, 2, C_TICK_MAJ);
        ui.nticks++;
    } else {
        lv_obj_set_style_line_width(ui.ticks[ui.nticks - 1], 2, 0);
        lv_obj_set_style_line_color(ui.ticks[ui.nticks - 1], col(C_TICK_MAJ), 0);
    }

    char top[8];
    snprintf(top, sizeof(top), "%u", (unsigned)DASH_SCALE_KMH);
    lv_point_precise_t p;
    polar(82, value_angle(0), &p);
    ui.end0 = mk_center(scr, &ev_font_small12, C_TXT2, "0", (int32_t)p.y + 5, 30, (int32_t)p.x);
    polar(82, value_angle(DASH_SCALE_KMH), &p);
    ui.end1 = mk_center(scr, &ev_font_small12, C_TXT2, top, (int32_t)p.y + 5, 30, (int32_t)p.x);
}

static void build_gear(lv_obj_t *scr)
{
    static const char *const G[4] = { "P", "R", "1", "2" };
    ui.gear_pill = mk_rect(scr, 0, 40, 24, 24, 7, C_TXT3);
    for (int i = 0; i < 4; i++) {
        int32_t x = CX + (2 * i - 3) * 14;       /* 78, 106, 134, 162 */
        ui.gear[i] = mk_center(scr, &ev_font_gear17, C_TXT3, G[i], 58, 24, x);
    }
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, col(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    build_gauge(scr);
    build_gear(scr);

    /* Скорость: и на экране «нет связи» — там тире */
    ui.c_speed = mk_screen_box(scr);
    ui.spd_int = mk_label(ui.c_speed, &ev_font_speed74, C_TXT, "");
    ui.spd_frac = mk_label(ui.c_speed, &ev_font_frac36, C_TXT2, "");
    ui.units = mk_center(ui.c_speed, &ev_font_text14, C_TXT2, "км/ч", 166);

    /* Нижний ряд езды: фара, телефон */
    ui.c_icons = mk_screen_box(scr);
    ui.icon_head = mk_icon_head(ui.c_icons);
    ui.icon_phone = mk_icon_phone(ui.c_icons);

    /* Стоянка */
    ui.c_park = mk_screen_box(scr);
    mk_center(ui.c_park, &ev_font_title22, C_TXT, "Стоянка", 124);
    ui.park_peak = mk_center(ui.c_park, &ev_font_text14, C_TXT2, "", 148);
    ui.park_wifi = mk_icon_wifi(ui.c_park);
    ui.park_ip = mk_label(ui.c_park, &ev_font_text14, C_TXT2, "");

    /* Газ нажат, пока старт заблокирован */
    ui.c_inter = mk_screen_box(scr);
    mk_icon_pedal(ui.c_inter, palette(DASH_COLOR_WARN));
    mk_center(ui.c_inter, &ev_font_title22, C_TXT, "Отпусти газ", 154);
    mk_center(ui.c_inter, &ev_font_text14, C_TXT2, "и нажми снова", 174);

    /* E-STOP */
    ui.c_estop = mk_screen_box(scr);
    {
        lv_obj_t *g = lv_arc_create(ui.c_estop);
        lv_obj_t *r = lv_arc_create(ui.c_estop);
        lv_obj_t *rings[2] = { g, r };
        const int32_t widths[2] = { 26, 12 };
        for (int i = 0; i < 2; i++) {
            lv_obj_t *a = rings[i];
            lv_obj_remove_style_all(a);
            lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
            int32_t size = 2 * 108 + widths[i];
            lv_obj_set_pos(a, CX - size / 2, CY - size / 2);
            lv_obj_set_size(a, size, size);
            lv_arc_set_bg_angles(a, 0, 360);
            lv_obj_set_style_arc_width(a, widths[i], LV_PART_MAIN);
            lv_obj_set_style_arc_color(a, col(palette(DASH_COLOR_ALARM)), LV_PART_MAIN);
            lv_obj_set_style_arc_opa(a, i == 0 ? 56 : LV_OPA_COVER, LV_PART_MAIN);
        }
        lv_obj_t *dot = mk_rect(ui.c_estop, CX - 20, 50, 40, 40, LV_RADIUS_CIRCLE, palette(DASH_COLOR_ALARM));
        lv_obj_t *ex = mk_label(dot, &ev_font_title22, C_TXT, "!");
        lv_obj_center(ex);
        mk_center(ui.c_estop, &ev_font_big46, C_TXT, "СТОП", 140);
        mk_center(ui.c_estop, &ev_font_text14, C_PINK, "аварийная остановка", 162);
        mk_center(ui.c_estop, &ev_font_text14, C_TXT2, "снять — в приложении", 184);
    }

    /* Запуск не разрешён */
    ui.c_lock = mk_screen_box(scr);
    mk_icon_lock(ui.c_lock, CX, 70, palette(DASH_COLOR_PARENT));
    mk_center(ui.c_lock, &ev_font_title22, C_TXT, "Запуск", 130);
    mk_center(ui.c_lock, &ev_font_title22, C_TXT, "заблокирован", 154);
    mk_center(ui.c_lock, &ev_font_text14, C_TXT2, "PIN — в приложении", 178);

    /* Nano молчит */
    ui.c_nolink = mk_screen_box(scr);
    ui.nolink_line = mk_center(ui.c_nolink, &ev_font_text14, C_TXT2, "", 216, 180);

    /* Другая версия протокола */
    ui.c_other = mk_screen_box(scr);
    mk_center(ui.c_other, &ev_font_title22, C_TXT, "Другая", 120);
    mk_center(ui.c_other, &ev_font_title22, C_TXT, "версия", 144);
    ui.other_line = mk_center(ui.c_other, &ev_font_text14, C_TXT2, "", 170);

    /* Заставка */
    ui.c_boot = mk_screen_box(scr);
    mk_center(ui.c_boot, &ev_font_big46, C_TXT, "EV", 138);
    mk_center(ui.c_boot, &ev_font_text14, C_TXT2, "запуск…", 164);
    mk_center(ui.c_boot, &ev_font_text14, C_TXT3, "ищу Nano", 214);

    /* Плашка и стрелки — поверх экранов */
    ui.chip = mk_rect(scr, 0, 0, 60, 24, 12, C_TXT3);
    ui.chip_lbl = mk_label(ui.chip, &ev_font_chip14, C_TXT, "");
    lv_obj_set_style_text_letter_space(ui.chip_lbl, 1, 0);
    lv_obj_center(ui.chip_lbl);
    ui.arrow_l = mk_arrow(scr, true);
    ui.arrow_r = mk_arrow(scr, false);
}

/* ==================================================================== */
/*  Обновление                                                          */
/* ==================================================================== */

static dash_view_t s_shown;
static bool        s_first = true;
static int32_t     s_arc_val = -1;

static bool on_screen(uint8_t s, uint8_t a, uint8_t b = 0xFF, uint8_t c = 0xFF, uint8_t d = 0xFF)
{
    return s == a || s == b || s == c || s == d;
}

static void set_screen(uint8_t s, uint8_t accent)
{
    bool dim = on_screen(s, DASH_SCREEN_PARK, DASH_SCREEN_NO_LINK, DASH_SCREEN_START_LOCK, DASH_SCREEN_OTHER_VERSION);
    bool ticks = !on_screen(s, DASH_SCREEN_BOOT, DASH_SCREEN_ESTOP);
    show(ui.arc, s != DASH_SCREEN_ESTOP);
    show(ui.glow1, s != DASH_SCREEN_ESTOP);
    show(ui.glow2, s != DASH_SCREEN_ESTOP);
    for (int i = 0; i < ui.nticks; i++) {
        show(ui.ticks[i], ticks);
        bool major = (i == 0 || i == ui.nticks - 1);
        lv_obj_set_style_line_color(ui.ticks[i], col(dim ? C_TXT3 : major ? C_TICK_MAJ : C_TICK), 0);
    }
    bool ends = on_screen(s, DASH_SCREEN_DRIVE, DASH_SCREEN_PARK);
    show(ui.end0, ends);
    show(ui.end1, ends);
    lv_obj_set_style_text_color(ui.end0, col(dim ? C_TXT3 : C_TXT2), 0);
    lv_obj_set_style_text_color(ui.end1, col(dim ? C_TXT3 : C_TXT2), 0);

    bool gear = on_screen(s, DASH_SCREEN_DRIVE, DASH_SCREEN_PARK, DASH_SCREEN_INTERLOCK, DASH_SCREEN_NO_LINK);
    for (int i = 0; i < 4; i++) show(ui.gear[i], gear);
    if (!gear) show(ui.gear_pill, false);

    show(ui.c_speed, on_screen(s, DASH_SCREEN_DRIVE, DASH_SCREEN_NO_LINK));
    lv_obj_set_style_text_color(ui.units, col(s == DASH_SCREEN_NO_LINK ? C_TXT3 : C_TXT2), 0);
    show(ui.c_icons, s == DASH_SCREEN_DRIVE);
    show(ui.c_park, s == DASH_SCREEN_PARK);
    show(ui.c_inter, s == DASH_SCREEN_INTERLOCK);
    show(ui.c_estop, s == DASH_SCREEN_ESTOP);
    show(ui.c_lock, s == DASH_SCREEN_START_LOCK);
    show(ui.c_nolink, s == DASH_SCREEN_NO_LINK);
    show(ui.c_other, s == DASH_SCREEN_OTHER_VERSION);
    show(ui.c_boot, s == DASH_SCREEN_BOOT);

    /* Дуга: на заставке — голубая бегущая, иначе цвета режима */
    uint32_t c = (s == DASH_SCREEN_BOOT) ? palette(DASH_COLOR_NORMAL) : palette(accent);
    lv_obj_set_style_arc_color(ui.arc, col(c), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ui.glow1, col(c), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ui.glow2, col(c), LV_PART_INDICATOR);
}

static void set_gear(char g, uint8_t accent, uint8_t screen)
{
    static const char G[4] = { 'P', 'R', '1', '2' };
    bool gear_row = on_screen(screen, DASH_SCREEN_DRIVE, DASH_SCREEN_PARK, DASH_SCREEN_INTERLOCK, DASH_SCREEN_NO_LINK);
    int active = -1;
    for (int i = 0; i < 4; i++) if (G[i] == g) active = i;
    for (int i = 0; i < 4; i++)
        lv_obj_set_style_text_color(ui.gear[i], col(i == active ? C_ON_PILL : C_TXT3), 0);
    if (active < 0 || !gear_row) {
        show(ui.gear_pill, false);
        return;
    }
    lv_obj_set_style_bg_color(ui.gear_pill, col(palette(accent)), 0);
    lv_obj_set_x(ui.gear_pill, CX + (2 * active - 3) * 14 - 12);
    show(ui.gear_pill, true);
}

static void set_speed(const dash_view_t *v)
{
    lv_label_set_text(ui.spd_int, v->speed_int);
    lv_label_set_text(ui.spd_frac, v->speed_frac);
    lv_obj_set_style_text_color(ui.spd_int, col(v->speed_known ? C_TXT : C_TXT3), 0);
    lv_obj_update_layout(ui.spd_int);
    int32_t wi = lv_obj_get_width(ui.spd_int);
    int32_t wf = v->speed_frac[0] ? lv_obj_get_width(ui.spd_frac) : 0;
    int32_t x0 = CX - (wi + wf) / 2;
    lv_obj_set_pos(ui.spd_int, x0, top_of(&ev_font_speed74, 146));
    lv_obj_set_pos(ui.spd_frac, x0 + wi, top_of(&ev_font_frac36, 146));
}

static void set_arc_value(int32_t val, bool knob)
{
    if (val != s_arc_val) {
        lv_arc_set_value(ui.arc, val);
        lv_arc_set_value(ui.glow1, val);
        lv_arc_set_value(ui.glow2, val);
        s_arc_val = val;
    }
    lv_obj_set_style_bg_opa(ui.arc, knob && val > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_KNOB);
}

static int32_t chip_y(uint8_t s)
{
    switch (s) {
    case DASH_SCREEN_PARK:          return 184;
    case DASH_SCREEN_INTERLOCK:     return 200;
    case DASH_SCREEN_OTHER_VERSION: return 204;
    default:                        return 188;
    }
}

static void set_chip(const char *text, uint8_t color, int32_t cy)
{
    if (!text[0]) {
        show(ui.chip, false);
        return;
    }
    lv_color_t c = col(palette(color));
    lv_label_set_text(ui.chip_lbl, text);
    lv_obj_set_style_text_color(ui.chip_lbl, c, 0);
    lv_obj_set_style_bg_color(ui.chip, lv_color_mix(c, col(C_BG), 46), 0);   /* 18 % цвета на чёрном */
    lv_obj_update_layout(ui.chip_lbl);
    int32_t w = lv_obj_get_width(ui.chip_lbl) + 20;
    lv_obj_set_size(ui.chip, w, 24);
    lv_obj_set_pos(ui.chip, CX - w / 2, cy - 12);
    show(ui.chip, true);
}

static void set_icons(uint8_t head, uint8_t phone)
{
    lv_obj_t *on[2];
    int n = 0;
    show(ui.icon_head, head);
    show(ui.icon_phone, phone);
    if (head) on[n++] = ui.icon_head;
    if (phone) on[n++] = ui.icon_phone;
    for (int i = 0; i < n; i++) {
        int32_t x = CX + (2 * i - (n - 1)) * 15;
        lv_obj_set_pos(on[i], x - 13, 214 - lv_obj_get_height(on[i]) / 2);
    }
}

static void set_park(const dash_view_t *v)
{
    lv_label_set_text(ui.park_peak, v->peak);
    lv_label_set_text(ui.park_ip, v->line);
    show(ui.park_wifi, v->wifi);
    show(ui.park_ip, v->line[0] != 0);
    lv_obj_update_layout(ui.park_ip);
    int32_t w = lv_obj_get_width(ui.park_ip);
    int32_t total = (v->wifi ? 30 : 0) + w;
    int32_t x0 = CX - total / 2;
    lv_obj_set_pos(ui.park_wifi, x0, 202);
    lv_obj_set_pos(ui.park_ip, x0 + (v->wifi ? 30 : 0), top_of(&ev_font_text14, 216));
}

static void apply(const dash_view_t *v, uint32_t now)
{
    bool scr = s_first || v->screen != s_shown.screen;
    if (scr || v->accent != s_shown.accent) set_screen(v->screen, v->accent);
    if (scr || v->gear != s_shown.gear || v->accent != s_shown.accent) set_gear(v->gear, v->accent, v->screen);
    if (scr || v->speed_known != s_shown.speed_known || strcmp(v->speed_int, s_shown.speed_int) ||
        strcmp(v->speed_frac, s_shown.speed_frac))
        set_speed(v);
    if (v->screen == DASH_SCREEN_BOOT) {
        set_arc_value((int32_t)((now % DISP_BOOT_SWEEP_MS) * (uint32_t)SCALE_X10 / DISP_BOOT_SWEEP_MS), false);
    } else {
        int32_t val = v->speed_x10 > SCALE_X10 ? SCALE_X10 : (int32_t)v->speed_x10;
        set_arc_value(val, v->screen == DASH_SCREEN_DRIVE);
    }
    if (scr || v->chip_color != s_shown.chip_color || strcmp(v->chip, s_shown.chip))
        set_chip(v->chip, v->chip_color, chip_y(v->screen));
    if (scr || v->turn_left != s_shown.turn_left) show(ui.arrow_l, v->turn_left);
    if (scr || v->turn_right != s_shown.turn_right) show(ui.arrow_r, v->turn_right);
    if (scr || v->head != s_shown.head || v->phone != s_shown.phone) set_icons(v->head, v->phone);
    if (v->screen == DASH_SCREEN_PARK &&
        (scr || v->wifi != s_shown.wifi || strcmp(v->peak, s_shown.peak) || strcmp(v->line, s_shown.line)))
        set_park(v);
    if (v->screen == DASH_SCREEN_NO_LINK && (scr || strcmp(v->line, s_shown.line)))
        lv_label_set_text(ui.nolink_line, v->line);
    if (v->screen == DASH_SCREEN_OTHER_VERSION && (scr || strcmp(v->line, s_shown.line)))
        lv_label_set_text(ui.other_line, v->line);
    s_shown = *v;
    s_first = false;
}

static void display_task(void *arg)
{
    (void)arg;
    if (!panel_init()) {
        ESP_LOGE(TAG, "Дисплей не запустился: SPI, память или панель. Машина работает без него");
        vTaskDelete(NULL);
        return;
    }
    build_ui();
    ESP_LOGI(TAG, "Дисплей GC9A01: SPI %d МГц, шкала до %u км/ч", DISP_SPI_HZ / 1000000, (unsigned)DASH_SCALE_KMH);

    dash_t dash;
    uint32_t t0 = tick_ms();
    dash_init(&dash, t0);
    uint32_t refreshed = t0;
    bool stats = false;
    for (;;) {
        dash_input_t in;
        ev_bridge_dash(&in);
        in.wifi = (uint8_t)wifi_mgr_addr(in.ip, sizeof(in.ip));
        uint32_t now = tick_ms();
        dash_view_t v;
        dash_update(&dash, &in, now, &v);
        apply(&v, now);
        if ((uint32_t)(now - refreshed) >= DISP_REFRESH_MS) {
            refreshed = now;
            panel_regs();
            lv_obj_invalidate(lv_screen_active());
        }
        lv_timer_handler();
        if (!stats && (uint32_t)(now - t0) >= DISP_STATS_MS) {
            stats = true;
            ESP_LOGI(TAG, "ОЗУ свободно %u байт, наименьшее с включения %u; запас стека дисплея %u байт",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
        vTaskDelay(pdMS_TO_TICKS(DISP_FRAME_MS));
    }
}

void display_start(void)
{
    xTaskCreatePinnedToCore(display_task, "display", 8192, NULL, DISP_TASK_PRIO, NULL, DISP_TASK_CORE);
}
