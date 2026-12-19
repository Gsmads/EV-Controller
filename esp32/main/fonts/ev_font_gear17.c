/*******************************************************************************
 * Size: 17 px
 * Bpp: 4
 * Opts: --bpp 4 --format lvgl --no-compress --lv-include lvgl.h --font Inter-Bold.otf --size 17 --symbols PR12 --lv-font-name ev_font_gear17 -o /home/user/EV-Controller/esp32/main/fonts/ev_font_gear17.c
 ******************************************************************************/

#ifdef LV_LVGL_H_INCLUDE_SIMPLE
#include "lvgl.h"
#else
#include "lvgl.h"
#endif

#ifndef EV_FONT_GEAR17
#define EV_FONT_GEAR17 1
#endif

#if EV_FONT_GEAR17

/*-----------------
 *    BITMAPS
 *----------------*/

/*Store the image of the glyphs*/
static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* U+0031 "1" */
    0x0, 0x4e, 0xff, 0x30, 0x8f, 0xff, 0xf3, 0x3f,
    0xfa, 0xff, 0x33, 0xd3, 0x4f, 0xf3, 0x10, 0x4,
    0xff, 0x30, 0x0, 0x4f, 0xf3, 0x0, 0x4, 0xff,
    0x30, 0x0, 0x4f, 0xf3, 0x0, 0x4, 0xff, 0x30,
    0x0, 0x4f, 0xf3, 0x0, 0x4, 0xff, 0x30, 0x0,
    0x4f, 0xf3, 0x0, 0x4, 0xff, 0x30,

    /* U+0032 "2" */
    0x0, 0x2a, 0xdf, 0xc7, 0x0, 0x2, 0xff, 0xff,
    0xff, 0xb0, 0xb, 0xfe, 0x54, 0xaf, 0xf5, 0xf,
    0xf7, 0x0, 0xe, 0xf8, 0x2, 0x20, 0x0, 0xf,
    0xf8, 0x0, 0x0, 0x0, 0x7f, 0xf2, 0x0, 0x0,
    0x4, 0xff, 0x80, 0x0, 0x0, 0x4f, 0xfa, 0x0,
    0x0, 0x5, 0xff, 0xa0, 0x0, 0x0, 0x5f, 0xfb,
    0x0, 0x0, 0x6, 0xff, 0xd3, 0x33, 0x32, 0xf,
    0xff, 0xff, 0xff, 0xfc, 0xf, 0xff, 0xff, 0xff,
    0xfc,

    /* U+0050 "P" */
    0xdf, 0xff, 0xfe, 0xb3, 0x0, 0xdf, 0xff, 0xff,
    0xff, 0x50, 0xdf, 0xb3, 0x47, 0xff, 0xe0, 0xdf,
    0xa0, 0x0, 0x7f, 0xf3, 0xdf, 0xa0, 0x0, 0x4f,
    0xf5, 0xdf, 0xa0, 0x0, 0x7f, 0xf3, 0xdf, 0xb2,
    0x36, 0xff, 0xe0, 0xdf, 0xff, 0xff, 0xff, 0x50,
    0xdf, 0xff, 0xfe, 0xb3, 0x0, 0xdf, 0xa0, 0x0,
    0x0, 0x0, 0xdf, 0xa0, 0x0, 0x0, 0x0, 0xdf,
    0xa0, 0x0, 0x0, 0x0, 0xdf, 0xa0, 0x0, 0x0,
    0x0,

    /* U+0052 "R" */
    0xdf, 0xff, 0xfe, 0xb4, 0x0, 0xdf, 0xff, 0xff,
    0xff, 0x70, 0xdf, 0xb3, 0x46, 0xef, 0xf1, 0xdf,
    0xa0, 0x0, 0x6f, 0xf4, 0xdf, 0xa0, 0x0, 0x5f,
    0xf5, 0xdf, 0xa0, 0x2, 0xcf, 0xf2, 0xdf, 0xff,
    0xff, 0xff, 0xa0, 0xdf, 0xff, 0xff, 0xf9, 0x0,
    0xdf, 0xb2, 0x5f, 0xf8, 0x0, 0xdf, 0xa0, 0xb,
    0xff, 0x10, 0xdf, 0xa0, 0x3, 0xff, 0x80, 0xdf,
    0xa0, 0x0, 0xbf, 0xf1, 0xdf, 0xa0, 0x0, 0x3f,
    0xf8
};


/*---------------------
 *  GLYPH DESCRIPTION
 *--------------------*/

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 117, .box_w = 7, .box_h = 13, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 46, .adv_w = 171, .box_w = 10, .box_h = 13, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 111, .adv_w = 176, .box_w = 10, .box_h = 13, .ofs_x = 1, .ofs_y = 0},
    {.bitmap_index = 176, .adv_w = 179, .box_w = 10, .box_h = 13, .ofs_x = 1, .ofs_y = 0}
};

/*---------------------
 *  CHARACTER MAPPING
 *--------------------*/

static const uint16_t unicode_list_0[] = {
    0x0, 0x1, 0x1f, 0x21
};

/*Collect the unicode lists and glyph_id offsets*/
static const lv_font_fmt_txt_cmap_t cmaps[] =
{
    {
        .range_start = 49, .range_length = 34, .glyph_id_start = 1,
        .unicode_list = unicode_list_0, .glyph_id_ofs_list = NULL, .list_length = 4, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
    }
};



/*--------------------
 *  ALL CUSTOM DATA
 *--------------------*/

#if LVGL_VERSION_MAJOR == 8
/*Store all the custom data of the font*/
static  lv_font_fmt_txt_glyph_cache_t cache;
#endif

#if LVGL_VERSION_MAJOR >= 8
static const lv_font_fmt_txt_dsc_t font_dsc = {
#else
static lv_font_fmt_txt_dsc_t font_dsc = {
#endif
    .glyph_bitmap = glyph_bitmap,
    .glyph_dsc = glyph_dsc,
    .cmaps = cmaps,
    .kern_dsc = NULL,
    .kern_scale = 0,
    .cmap_num = 1,
    .bpp = 4,
    .kern_classes = 0,
    .bitmap_format = 0,
#if LVGL_VERSION_MAJOR == 8
    .cache = &cache
#endif
};



/*-----------------
 *  PUBLIC FONT
 *----------------*/

/*Initialize a public general font descriptor*/
#if LVGL_VERSION_MAJOR >= 8
const lv_font_t ev_font_gear17 = {
#else
lv_font_t ev_font_gear17 = {
#endif
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,    /*Function pointer to get glyph's data*/
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,    /*Function pointer to get glyph's bitmap*/
    .line_height = 13,          /*The maximum line height required by the font*/
    .base_line = 0,             /*Baseline measured from the bottom of the line*/
#if !(LVGL_VERSION_MAJOR == 6 && LVGL_VERSION_MINOR == 0)
    .subpx = LV_FONT_SUBPX_NONE,
#endif
#if LV_VERSION_CHECK(7, 4, 0) || LVGL_VERSION_MAJOR >= 8
    .underline_position = -3,
    .underline_thickness = 2,
#endif
    .dsc = &font_dsc,          /*The custom font data. Will be accessed by `get_glyph_bitmap/dsc` */
#if LV_VERSION_CHECK(8, 2, 0) || LVGL_VERSION_MAJOR >= 9
    .fallback = NULL,
#endif
    .user_data = NULL,
};



#endif /*#if EV_FONT_GEAR17*/

