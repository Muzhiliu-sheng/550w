#include "splash_player.h"
#include "moss_splash.h"
#include "config.h"
#include "eaf_iface.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstring>
#include <cstdlib>
#include <algorithm>

#include <lvgl.h>

static const char* TAG = "SplashPlayer";

// 中文字体 (font_puhui_basic_14_1, 14px, 1bpp, MSB-first, 含 CJK, 来自 78__xiaozhi-fonts).
// 必须在全局命名空间声明, 因为 font_puhui_basic_14_1 定义在全局命名空间.
LV_FONT_DECLARE(font_puhui_basic_14_1);
static const lv_font_t* s_font = &font_puhui_basic_14_1;

namespace moss_splash {

// ============ 科技终端弹窗渲染 (含 ASCII 文字) ============

// 前向声明
static int draw_text(uint16_t* dst, int dst_w, int dst_h,
                     int x_left, int y_baseline,
                     const char* s, uint16_t color);

//
// 设计: 完全去掉对 font_puhui_basic_14_1 / lvgl font decoder 的依赖.
// 之前尝试的 packed-bit LSB/MSB 解码在中文路径反复烧都没解决字内镜像问题.
//
// 此版本弹窗里只画:
//   - 不透明黑色背景 (整块)
//   - 白色外边框 (1px) + 暗白色内框 (1px)
//   - 4 个角的 3x3 角括号 (科技终端风格)
//   - 右上角 3x3 状态指示灯 (颜色由 color 参数驱动, 表示 info/warn/error)
//   - 一个 4 像素高度的标题分隔带 (白点描边), 提示"这是有内容的弹窗"
//
// 没有文字, 也就没有镜像/乱码问题. 调用方 (moss_spi_lcd_display.cc 的 SetStatus)
// 的 title/body 字段保留兼容 (state 里的字段不删), 但这里不画.
//
static void draw_dialog_box(uint16_t* dst, int dst_w, int dst_h,
                            int box_x, int box_y, int box_w, int box_h,
                            uint16_t color,
                            const char* title, const char* body) {
    (void)title;
    (void)body;

    // 颜色常量 (RGB565 LE 值, panel 是 BE; rgb565_to_be 内部 swap).
    static constexpr uint16_t kBg     = 0x0000;  // 纯黑 (不透明)
    static constexpr uint16_t kFrame  = 0xFFFF;  // 纯白外框
    static constexpr uint16_t kInner  = 0x632C;  // 暗灰内框 (~30% 白)
    static constexpr uint16_t kCorner = 0xFFFF;  // 角括号白色

    // ---- 1. 不透明黑色背景 ----
    for (int row = 0; row < box_h; row++) {
        int dy = box_y + row;
        if (dy < 0 || dy >= dst_h) continue;
        int x0 = box_x < 0 ? 0 : box_x;
        int x1 = box_x + box_w;
        if (x1 > dst_w) x1 = dst_w;
        if (x1 <= x0) continue;
        std::memset(dst + dy * dst_w + x0, 0, (size_t)(x1 - x0) * sizeof(uint16_t));
    }
    (void)kBg;

    auto hline = [&](int x0, int x1, int y) {
        if (y < 0 || y >= dst_h) return;
        if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
        if (x0 < 0) x0 = 0;
        if (x1 >= dst_w) x1 = dst_w - 1;
        uint16_t be = (uint16_t)((x0 & 1) ? 0x0000 : 0x0000); // dummy; real write below
        (void)be;
    };

    auto plot = [&](int x, int y, uint16_t c) {
        if (x < 0 || x >= dst_w || y < 0 || y >= dst_h) return;
        // RGB565 LE -> panel 大端: swap bytes
        dst[y * dst_w + x] = (uint16_t)((c >> 8) | (c << 8));
    };

    auto hline_real = [&](int x0, int x1, int y, uint16_t c) {
        if (y < 0 || y >= dst_h) return;
        if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
        if (x0 < 0) x0 = 0;
        if (x1 >= dst_w) x1 = dst_w - 1;
        for (int x = x0; x <= x1; x++) plot(x, y, c);
    };

    auto vline_real = [&](int x, int y0, int y1, uint16_t c) {
        if (x < 0 || x >= dst_w) return;
        if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
        if (y0 < 0) y0 = 0;
        if (y1 >= dst_h) y1 = dst_h - 1;
        for (int y = y0; y <= y1; y++) plot(x, y, c);
    };

    auto corner = [&](int x, int y, int which) {
        switch (which) {
            case 0: // 左上 ┌
                hline_real(x, x + 2, y,     kCorner);
                vline_real(x, y, y + 2, kCorner);
                break;
            case 1: // 右上 ┐
                hline_real(x - 2, x, y,     kCorner);
                vline_real(x, y, y + 2, kCorner);
                break;
            case 2: // 左下 └
                hline_real(x, x + 2, y,     kCorner);
                vline_real(x, y - 2, y, kCorner);
                break;
            case 3: // 右下 ┘
                hline_real(x - 2, x, y,     kCorner);
                vline_real(x, y - 2, y, kCorner);
                break;
        }
    };

    // ---- 2. 外框 + 内框 ----
    hline_real(box_x,             box_x + box_w - 1, box_y,             kFrame);
    hline_real(box_x,             box_x + box_w - 1, box_y + box_h - 1, kFrame);
    vline_real(box_x,             box_y, box_y + box_h - 1, kFrame);
    vline_real(box_x + box_w - 1, box_y, box_y + box_h - 1, kFrame);

    hline_real(box_x + 1, box_x + box_w - 2, box_y + 1,         kInner);
    hline_real(box_x + 1, box_x + box_w - 2, box_y + box_h - 2, kInner);
    vline_real(box_x + 1,         box_y + 1, box_y + box_h - 2, kInner);
    vline_real(box_x + box_w - 2, box_y + 1, box_y + box_h - 2, kInner);

    // ---- 3. 四角 3x3 角括号 ----
    corner(box_x + 1,         box_y + 1,         0);
    corner(box_x + box_w - 2, box_y + 1,         1);
    corner(box_x + 1,         box_y + box_h - 2, 2);
    corner(box_x + box_w - 2, box_y + box_h - 2, 3);

    // ---- 4. 右上角 3x3 状态指示灯 (用传入的 color) ----
    int dot_x = box_x + box_w - 6;
    int dot_y = box_y + 4;
    for (int dy = 0; dy < 3; dy++) {
        for (int dx = 0; dx < 3; dx++) {
            plot(dot_x + dx, dot_y + dy, color);
        }
    }

    // ---- 5. 标题下沿装饰 (去掉, 保持干净) ----

    // ---- 7. 标题文字 (ASCII + CJK) ----
    if (title != nullptr && title[0] != '\0') {
        // title baseline: 让 ASCII 5x7 字符顶部在 box_y + 4
        int title_baseline = box_y + 11;  // 5x7 顶部 = baseline - 6
        draw_text(dst, dst_w, dst_h, box_x + 4, title_baseline, title, kFrame);
    }

    // ---- 8. 正文文字 (ASCII + CJK) ----
    if (body != nullptr && body[0] != '\0') {
        // body baseline: ASCII 5x7 字符底部离 box 下边 4 像素 (7px 高, 顶部 baseline-6)
        int body_baseline = box_y + box_h - 5;
        draw_text(dst, dst_w, dst_h, box_x + 4, body_baseline, body, kInner);
    }
}

// ============ 5x7 ASCII 文字子系统 ============
//
// 自包含 5x7 ASCII 点阵字体 (来自经典 "5x7 dot matrix font", 公开领域).
// 不依赖 lvgl / font_puhui / packed-bit 解码假设.
//
// 字符顺序按 ASCII 32..127 排列, 每字符 5 bytes (1 byte/列, 每列 7 bits).
// 每字节的低 7 位代表一列 (bit0 = 顶部, bit6 = 底部). 也就是说 bit 顺序是
// "top-to-bottom", 与"left-to-right"解字形方向无关 - 直接按视觉坐标写.
//
// 只支持 ASCII 32..127. 不支持中文 (再撞 font_puhui 的镜像坑).
// 不可渲染字符 (含多字节 UTF-8) 显示为 '?'.
static const uint8_t kAscii5x7[96][5] = {
    // 32 ' '
    {0x00,0x00,0x00,0x00,0x00},
    // 33 '!'
    {0x00,0x00,0x5F,0x00,0x00},
    // 34 '"'
    {0x00,0x07,0x00,0x07,0x00},
    // 35 '#'
    {0x14,0x7F,0x14,0x7F,0x14},
    // 36 '$'
    {0x24,0x2A,0x7F,0x2A,0x12},
    // 37 '%'
    {0x23,0x13,0x08,0x64,0x62},
    // 38 '&'
    {0x36,0x49,0x55,0x22,0x50},
    // 39 '''
    {0x00,0x05,0x03,0x00,0x00},
    // 40 '('
    {0x00,0x1C,0x22,0x41,0x00},
    // 41 ')'
    {0x00,0x41,0x22,0x1C,0x00},
    // 42 '*'
    {0x08,0x2A,0x1C,0x2A,0x08},
    // 43 '+'
    {0x08,0x08,0x3E,0x08,0x08},
    // 44 ','
    {0x00,0x50,0x30,0x00,0x00},
    // 45 '-'
    {0x08,0x08,0x08,0x08,0x08},
    // 46 '.'
    {0x00,0x60,0x60,0x00,0x00},
    // 47 '/'
    {0x20,0x10,0x08,0x04,0x02},
    // 48 '0'
    {0x3E,0x51,0x49,0x45,0x3E},
    // 49 '1'
    {0x00,0x42,0x7F,0x40,0x00},
    // 50 '2'
    {0x42,0x61,0x51,0x49,0x46},
    // 51 '3'
    {0x21,0x41,0x45,0x4B,0x31},
    // 52 '4'
    {0x18,0x14,0x12,0x7F,0x10},
    // 53 '5'
    {0x27,0x45,0x45,0x45,0x39},
    // 54 '6'
    {0x3C,0x4A,0x49,0x49,0x30},
    // 55 '7'
    {0x01,0x71,0x09,0x05,0x03},
    // 56 '8'
    {0x36,0x49,0x49,0x49,0x36},
    // 57 '9'
    {0x06,0x49,0x49,0x29,0x1E},
    // 58 ':'
    {0x00,0x36,0x36,0x00,0x00},
    // 59 ';'
    {0x00,0x56,0x36,0x00,0x00},
    // 60 '<'
    {0x00,0x08,0x14,0x22,0x41},
    // 61 '='
    {0x14,0x14,0x14,0x14,0x14},
    // 62 '>'
    {0x41,0x22,0x14,0x08,0x00},
    // 63 '?'
    {0x02,0x01,0x51,0x09,0x06},
    // 64 '@'
    {0x32,0x49,0x79,0x41,0x3E},
    // 65 'A'
    {0x7E,0x11,0x11,0x11,0x7E},
    // 66 'B'
    {0x7F,0x49,0x49,0x49,0x36},
    // 67 'C'
    {0x3E,0x41,0x41,0x41,0x22},
    // 68 'D'
    {0x7F,0x41,0x41,0x22,0x1C},
    // 69 'E'
    {0x7F,0x49,0x49,0x49,0x41},
    // 70 'F'
    {0x7E,0x09,0x09,0x01,0x02},
    // 71 'G'
    {0x3E,0x41,0x41,0x51,0x32},
    // 72 'H'
    {0x7F,0x08,0x08,0x08,0x7F},
    // 73 'I'
    {0x00,0x41,0x7F,0x41,0x00},
    // 74 'J'
    {0x20,0x40,0x41,0x3F,0x01},
    // 75 'K'
    {0x7F,0x08,0x14,0x22,0x41},
    // 76 'L'
    {0x7F,0x40,0x40,0x40,0x40},
    // 77 'M'
    {0x7F,0x02,0x04,0x02,0x7F},
    // 78 'N'
    {0x7F,0x04,0x08,0x10,0x7F},
    // 79 'O'
    {0x3E,0x41,0x41,0x41,0x3E},
    // 80 'P'
    {0x7F,0x09,0x09,0x09,0x06},
    // 81 'Q'
    {0x3E,0x41,0x51,0x21,0x5E},
    // 82 'R'
    {0x7F,0x09,0x19,0x29,0x46},
    // 83 'S'
    {0x46,0x49,0x49,0x49,0x31},
    // 84 'T'
    {0x01,0x01,0x7F,0x01,0x01},
    // 85 'U'
    {0x3F,0x40,0x40,0x40,0x3F},
    // 86 'V'
    {0x1F,0x20,0x40,0x20,0x1F},
    // 87 'W'
    {0x3F,0x40,0x38,0x40,0x3F},
    // 88 'X'
    {0x63,0x14,0x08,0x14,0x63},
    // 89 'Y'
    {0x07,0x08,0x70,0x08,0x07},
    // 90 'Z'
    {0x61,0x51,0x49,0x45,0x43},
    // 91 '['
    {0x00,0x00,0x7F,0x41,0x41},
    // 92 '\\'
    {0x02,0x04,0x08,0x10,0x20},
    // 93 ']'
    {0x41,0x41,0x7F,0x00,0x00},
    // 94 '^'
    {0x04,0x02,0x01,0x02,0x04},
    // 95 '_'
    {0x40,0x40,0x40,0x40,0x40},
    // 96 '`'
    {0x00,0x01,0x02,0x04,0x00},
    // 97 'a'
    {0x20,0x54,0x54,0x54,0x78},
    // 98 'b'
    {0x7F,0x48,0x44,0x44,0x38},
    // 99 'c'
    {0x38,0x44,0x44,0x44,0x20},
    // 100 'd'
    {0x38,0x44,0x44,0x48,0x7F},
    // 101 'e'
    {0x38,0x54,0x54,0x54,0x18},
    // 102 'f'
    {0x08,0x7E,0x09,0x01,0x02},
    // 103 'g'
    {0x08,0x14,0x54,0x54,0x3C},
    // 104 'h'
    {0x7F,0x08,0x04,0x04,0x78},
    // 105 'i'
    {0x00,0x44,0x7D,0x40,0x00},
    // 106 'j'
    {0x20,0x40,0x44,0x3D,0x00},
    // 107 'k'
    {0x00,0x7F,0x10,0x28,0x44},
    // 108 'l'
    {0x00,0x41,0x7F,0x40,0x00},
    // 109 'm'
    {0x7C,0x04,0x18,0x04,0x78},
    // 110 'n'
    {0x7C,0x08,0x04,0x04,0x78},
    // 111 'o'
    {0x38,0x44,0x44,0x44,0x38},
    // 112 'p'
    {0x7C,0x14,0x14,0x14,0x08},
    // 113 'q'
    {0x08,0x14,0x14,0x18,0x7C},
    // 114 'r'
    {0x7C,0x08,0x04,0x04,0x08},
    // 115 's'
    {0x48,0x54,0x54,0x54,0x20},
    // 116 't'
    {0x04,0x3F,0x44,0x40,0x20},
    // 117 'u'
    {0x3C,0x40,0x40,0x20,0x7C},
    // 118 'v'
    {0x1C,0x20,0x40,0x20,0x1C},
    // 119 'w'
    {0x3C,0x40,0x30,0x40,0x3C},
    // 120 'x'
    {0x44,0x28,0x10,0x28,0x44},
    // 121 'y'
    {0x0C,0x50,0x50,0x50,0x3C},
    // 122 'z'
    {0x44,0x64,0x54,0x4C,0x44},
    // 123 '{'
    {0x00,0x08,0x36,0x41,0x00},
    // 124 '|'
    {0x00,0x00,0x7F,0x00,0x00},
    // 125 '}'
    {0x00,0x41,0x36,0x08,0x00},
    // 126 '~'
    {0x08,0x04,0x08,0x10,0x08},
    // 127 DEL
    {0x00,0x00,0x00,0x00,0x00},
};

// 字符宽度 (含 1px 列间距).
static constexpr int kAsciiCharW = 6;     // 5 列 + 1 列间距
static constexpr int kAsciiCharH = 7;

// UTF-8 解码: 输入字节索引 i, 返回 unicode codepoint 并推进 i.
// 出错或字符串结束返回 0.
static uint32_t utf8_next(const char* s, int* io) {
    unsigned char c = (unsigned char)s[*io];
    if (c == 0) return 0;
    if (c < 0x80) {
        (*io) += 1;
        return c;
    }
    uint32_t cp = 0;
    int extra = 0;
    if      ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
    else {
        // 非法 leading byte: 跳 1 字节
        (*io) += 1;
        return 0xFFFD;
    }
    (*io) += 1;
    for (int k = 0; k < extra; k++) {
        unsigned char cc = (unsigned char)s[*io];
        if ((cc & 0xC0) != 0x80) return 0xFFFD;
        cp = (cp << 6) | (cc & 0x3F);
        (*io) += 1;
    }
    return cp;
}

// 直接通过 dsc->gid.index 找 packed bitmap, 完全绕开 wrapper (后者会清 req_raw_bitmap=0).
// 我们直接读 (lv_font_t*)->dsc 拿到的 lv_font_fmt_txt_dsc_t 然后查表.
static const uint8_t* get_packed_bitmap(const lv_font_glyph_dsc_t* g_dsc) {
    if (g_dsc == nullptr) return nullptr;
    const lv_font_t* font = g_dsc->resolved_font;
    if (font == nullptr) return nullptr;
    const lv_font_fmt_txt_dsc_t* fdsc = (const lv_font_fmt_txt_dsc_t*)font->dsc;
    if (fdsc == nullptr) return nullptr;
    uint32_t gid = g_dsc->gid.index;
    if (gid == 0) return nullptr;  // lvgl convention
    const lv_font_fmt_txt_glyph_dsc_t* g = &fdsc->glyph_dsc[gid];
    return &fdsc->glyph_bitmap[g->bitmap_index];
}

// 画单个 CJK/汉字 glyph (来自 font_puhui_basic_14_1).
// font_puhui 的 plain 1-bpp 数据 layout 是 **bit-packed contiguous** (逐 glyph
// 连续 bit-stream, 行间无 byte 对齐):
//   bit_offset = row * box_w + col
//   byte_idx   = bit_offset / 8
//   bit_in_byte = 7 - (bit_offset % 8)         (MSB-first within byte)
// glyph 总 bit 数 = box_w * box_h, 总 byte 数 = ceil(box_w * box_h / 8) = stride==0 时的 storage size.
//
// y_baseline: glyph baseline 的 y 坐标. ofs_y 由 glyph_dsc 提供.
static void draw_cjk_glyph(uint16_t* dst, int dst_w, int dst_h,
                           int x_left, int y_baseline,
                           const lv_font_glyph_dsc_t* g_dsc, uint16_t color) {
    if (g_dsc == nullptr || g_dsc->box_w <= 0 || g_dsc->box_h <= 0) return;

    const uint8_t* packed = get_packed_bitmap(g_dsc);
    if (packed == nullptr) return;

    uint16_t be = (uint16_t)((color >> 8) | (color << 8));
    int y_top = y_baseline + g_dsc->ofs_y;
    int x_off = x_left + g_dsc->ofs_x;
    int total_bits = (int)g_dsc->box_w * (int)g_dsc->box_h;

    for (int row = 0; row < (int)g_dsc->box_h; row++) {
        int dy = y_top + row;
        if (dy < 0 || dy >= dst_h) continue;
        for (int col = 0; col < (int)g_dsc->box_w; col++) {
            int dx = x_off + col;
            if (dx < 0 || dx >= dst_w) continue;
            int bit_offset = row * (int)g_dsc->box_w + col;
            if (bit_offset >= total_bits) continue;
            // bit-packed: byte = bit_offset / 8, bit = 7 - (bit_offset % 8)
            uint8_t bit = (packed[bit_offset >> 3] >> (7 - (bit_offset & 7))) & 1;
            if (bit == 0) continue;
            dst[dy * dst_w + dx] = be;
        }
    }
}

// 画单个 ASCII 字符 (含 column-spacing).
static void draw_ascii_char(uint16_t* dst, int dst_w, int dst_h,
                            int x_left, int y_top,
                            unsigned char c, uint16_t color) {
    if (c < 32 || c > 127) return;
    const uint8_t* glyph = kAscii5x7[c - 32];
    uint16_t be = (uint16_t)((color >> 8) | (color << 8));
    for (int col = 0; col < 5; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; row++) {
            if ((bits & (1u << row)) == 0) continue;
            int px = x_left + col;
            int py = y_top + row;
            if (px < 0 || px >= dst_w || py < 0 || py >= dst_h) continue;
            dst[py * dst_w + px] = be;
        }
    }
}

// 画一行 UTF-8 文字 (ASCII + 中文):
//   - ASCII 0..127           -> 5x7 内置表 (7px 高, fast path)
//   - CJK >=128 (utf-8 中日韩) -> font_puhui_basic_14_1 (MSB-first packed bit)
// 每个字符在它自己的 baseline 上画. 5x7 字符 baseline = y_top + 6,
// CJK 字符 baseline = y_baseline.
//
// x_left: 最左字符的 x 坐标.
// y_baseline: 文字公共 baseline (CJK 用). 5x7 字符顶部 = y_baseline - 6.
// 返回字符串实际占用的 x 宽度.
static int draw_text(uint16_t* dst, int dst_w, int dst_h,
                     int x_left, int y_baseline,
                     const char* s, uint16_t color) {
    if (s == nullptr) return 0;
    int x = x_left;
    int i = 0;
    while (s[i] != '\0') {
        uint32_t cp = utf8_next(s, &i);
        if (cp == 0) break;
        if (cp < 128) {
            // ASCII: 用 5x7 表, 字符顶部 = y_baseline - 6
            int y_top = y_baseline - 6;
            draw_ascii_char(dst, dst_w, dst_h, x, y_top, (unsigned char)cp, color);
            x += kAsciiCharW;
        } else {
            // CJK / 非 ASCII: 通过 lvgl font 查 packed bitmap
            lv_font_glyph_dsc_t g_dsc;
            if (lv_font_get_glyph_dsc(s_font, &g_dsc, cp, 0)) {
                draw_cjk_glyph(dst, dst_w, dst_h, x, y_baseline, &g_dsc, color);
                // dsc.adv_w 是像素 (lvgl 已从 fixed-point >>8)
                int adv = (int)g_dsc.adv_w;
                if (adv <= 0) adv = 14;  // fallback
                x += adv;
            } else {
                // 字形缺失: 用 '?' 占位
                int y_top = y_baseline - 6;
                draw_ascii_char(dst, dst_w, dst_h, x, y_top, '?', color);
                x += kAsciiCharW;
                if (cp == 0xFFFD) {
                    // skip remaining continuation bytes (already consumed)
                }
            }
        }
    }
    return x - x_left;
}

// 根据 priority 确定是否弹窗 (kPriorityState=1 以下的静默状态不弹)
static bool should_show_dialog(uint8_t priority) {
    return priority >= kPriorityInfo;
}

// 计算弹窗位置和尺寸 (居中于屏幕)
static void calc_dialog_box(int dst_w, int dst_h,
                           int* out_x, int* out_y, int* out_w, int* out_h) {
    static constexpr int kDialogBoxMarginX = 4;
    static constexpr int kDialogBoxH = 36;
    int w = dst_w - 2 * kDialogBoxMarginX;
    int h = kDialogBoxH;
    int x = kDialogBoxMarginX;
    int y = (dst_h - h) / 2;
    *out_x = x;
    *out_y = y;
    *out_w = w;
    *out_h = h;
}

// 同步保护 DialogState 跨 task 复制 (写者调 Set 改 state, 读者 splash task 每帧 copy).
static portMUX_TYPE s_dialog_spinlock = portMUX_INITIALIZER_UNLOCKED;

// 把 EAF 帧 src (frame_w x frame_h) 居中绘制到 dst (dst_w x dst_h),
// 不做任何缩放 / 旋转 / 镜像. 屏幕方向完全由 panel 的 swap_xy / mirror (MADCTL) 控制.
//
// src 比 dst 小或相等时居中绘制, 周围填 0 (黑色);
// src 比 dst 大时按左上角对齐并裁剪.
static void build_centered(
    const uint16_t* src,
    int frame_w, int frame_h,
    uint16_t* dst,
    int dst_w, int dst_h) {
    std::memset(dst, 0, (size_t)dst_w * dst_h * sizeof(uint16_t));

    int x_off = (dst_w - frame_w) / 2;
    int y_off = (dst_h - frame_h) / 2;
    if (x_off < 0) x_off = 0;
    if (y_off < 0) y_off = 0;

    const int copy_w = (frame_w < (dst_w - x_off)) ? frame_w : (dst_w - x_off);
    const int copy_h = (frame_h < (dst_h - y_off)) ? frame_h : (dst_h - y_off);

    for (int y = 0; y < copy_h; y++) {
        const uint16_t* src_row = src + y * frame_w;
        uint16_t* dst_row = dst + (y + y_off) * dst_w + x_off;
        std::memcpy(dst_row, src_row, (size_t)copy_w * sizeof(uint16_t));
    }
}

static void copy_dialog_snapshot(const DialogState* src, DialogState* dst) {
    if (src == nullptr) {
        dst->active = false;
        dst->priority = 0;
        dst->title[0] = '\0';
        dst->body[0]  = '\0';
        dst->color = 0xFFFF;
        return;
    }
    portENTER_CRITICAL(&s_dialog_spinlock);
    dst->active = src->active;
    dst->priority = src->priority;
    dst->color  = src->color;
    std::memcpy(dst->title, src->title, sizeof(dst->title));
    std::memcpy(dst->body,  src->body,  sizeof(dst->body));
    portEXIT_CRITICAL(&s_dialog_spinlock);
}

// 跨 task 安全写入 (持有临界区 - 在两个可能的并发 writer 之间互斥).
// 3 参数版本: body 为空 (默认单行弹窗).
void set_dialog_state(DialogState* state, bool active, const char* title, uint16_t color) {
    set_dialog_state(state, active, title, color, nullptr);
}

// 4 参数版本: 显式指定优先级
void set_dialog_state(DialogState* state, bool active, const char* title, uint16_t color, uint8_t priority) {
    if (state == nullptr) return;
    portENTER_CRITICAL(&s_dialog_spinlock);
    if (state->active && priority < state->priority) {
        portEXIT_CRITICAL(&s_dialog_spinlock);
        return;
    }
    state->active = active;
    state->color  = color;
    state->priority = priority;
    state->title[0] = '\0';
    if (title != nullptr) {
        size_t i = 0;
        for (; i < sizeof(state->title) - 1 && title[i] != '\0'; i++) {
            state->title[i] = title[i];
        }
        state->title[i] = '\0';
    }
    state->body[0] = '\0';
    portEXIT_CRITICAL(&s_dialog_spinlock);
}

// 5 参数版本: title + body 两行弹窗.
void set_dialog_state(DialogState* state, bool active, const char* title, uint16_t color, const char* body) {
    if (state == nullptr) return;
    portENTER_CRITICAL(&s_dialog_spinlock);
    state->active = active;
    state->color  = color;
    state->priority = kPriorityInfo;
    state->title[0] = '\0';
    if (title != nullptr) {
        size_t i = 0;
        for (; i < sizeof(state->title) - 1 && title[i] != '\0'; i++) {
            state->title[i] = title[i];
        }
        state->title[i] = '\0';
    }
    state->body[0] = '\0';
    if (body != nullptr) {
        size_t i = 0;
        for (; i < sizeof(state->body) - 1 && body[i] != '\0'; i++) {
            state->body[i] = body[i];
        }
        state->body[i] = '\0';
    }
    portEXIT_CRITICAL(&s_dialog_spinlock);
}

// 6 参数版本: priority + body (优先级保护 + 两行弹窗).
void set_dialog_state(DialogState* state, bool active, const char* title, uint16_t color, uint8_t priority, const char* body) {
    if (state == nullptr) return;
    portENTER_CRITICAL(&s_dialog_spinlock);
    if (state->active && priority < state->priority) {
        portEXIT_CRITICAL(&s_dialog_spinlock);
        return;
    }
    state->active = active;
    state->color  = color;
    state->priority = priority;
    state->title[0] = '\0';
    if (title != nullptr) {
        size_t i = 0;
        for (; i < sizeof(state->title) - 1 && title[i] != '\0'; i++) {
            state->title[i] = title[i];
        }
        state->title[i] = '\0';
    }
    state->body[0] = '\0';
    if (body != nullptr) {
        size_t i = 0;
        for (; i < sizeof(state->body) - 1 && body[i] != '\0'; i++) {
            state->body[i] = body[i];
        }
        state->body[i] = '\0';
    }
    portEXIT_CRITICAL(&s_dialog_spinlock);
}

// loop 任务的上下文. 由 start_loop_task 填充, 在 task 函数中读取.
struct LoopCtx {
    LoopConfig cfg;
    const uint8_t* bin_base;
    size_t bin_size;
    const char* asset_name;
};

static volatile bool s_loop_stop_requested = false;
static TaskHandle_t   s_loop_task = nullptr;

static void loop_task_main(void* arg) {
    LoopCtx* ctx = static_cast<LoopCtx*>(arg);
    LoopConfig cfg = ctx->cfg;
    const uint8_t* bin_base = ctx->bin_base;
    size_t bin_size = ctx->bin_size;
    const char* asset_name = ctx->asset_name;
    delete ctx;

    if (cfg.panel == nullptr || cfg.out_buf == nullptr) {
        ESP_LOGE(TAG, "Loop task: invalid cfg (panel or out_buf null)");
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    AssetInfo asset;
    if (!find_asset_in_bin(bin_base, bin_size, asset_name, asset)) {
        ESP_LOGE(TAG, "Asset '%s' not found in MMAP bin (%zu bytes)",
                 asset_name, bin_size);
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    ESP_LOGI(TAG, "Loop task: found asset '%s', size=%u bytes", asset_name, asset.size);

    eaf_format_handle_t parser = nullptr;
    esp_err_t ret = eaf_init(asset.data, asset.size, &parser);
    if (ret != ESP_OK || parser == nullptr) {
        ESP_LOGE(TAG, "Loop task: eaf_init failed: %s", esp_err_to_name(ret));
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    int total_frames = eaf_get_total_frames(parser);
    if (total_frames <= 0) {
        ESP_LOGE(TAG, "Loop task: no frames");
        eaf_deinit(parser);
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    eaf_header_t first_hdr;
    if (eaf_get_frame_info(parser, 0, &first_hdr) != EAF_FORMAT_VALID) {
        ESP_LOGE(TAG, "Loop task: failed to read first frame header");
        eaf_deinit(parser);
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    const int frame_w = first_hdr.width;
    const int frame_h = first_hdr.height;
    const int frame_buf_size = frame_w * frame_h * sizeof(uint16_t) + 1024;

    uint16_t* frame_buf = (uint16_t*)heap_caps_malloc(frame_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame_buf) frame_buf = (uint16_t*)malloc(frame_buf_size);
    if (!frame_buf) {
        ESP_LOGE(TAG, "Loop task: failed to alloc frame_buf");
        eaf_deinit(parser);
        eaf_free_header(&first_hdr);
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    const int panel_w = cfg.panel_w;
    const int panel_h = cfg.panel_h;
    const int out_buf_size = panel_w * panel_h * sizeof(uint16_t);

    const int fps = 30;
    const int frame_delay_ms = 1000 / fps;
    ESP_LOGI(TAG, "Loop task: %d frames at %d fps on %dx%d panel (dialog_state=%p) [NO-TEXT MODE]",
             total_frames, fps, panel_w, panel_h, (void*)cfg.dialog_state_ptr);

    DialogState dialog_snap{};
    while (!s_loop_stop_requested) {
        int64_t t_start = esp_timer_get_time();
        for (int i = 0; i < total_frames; i++) {
            if (s_loop_stop_requested) break;

            std::memset(frame_buf, 0, frame_buf_size);
            esp_err_t dr = eaf_frame_decode(parser, i, (uint8_t*)frame_buf, frame_buf_size, true);
            if (dr != ESP_OK) {
                ESP_LOGW(TAG, "Loop task: failed to decode frame %d", i);
                continue;
            }

            // 1) 把 EAF 帧居中画到 out_buf (整屏).
            build_centered(frame_buf, frame_w, frame_h, cfg.out_buf, panel_w, panel_h);

            // 2) 在 out_buf 上叠 dialog 框 (无文字, 只有框 + 角括号 + 状态点).
            if (cfg.dialog_state_ptr != nullptr) {
                copy_dialog_snapshot(cfg.dialog_state_ptr, &dialog_snap);
                if (dialog_snap.active && dialog_snap.title[0] != '\0'
                    && should_show_dialog(dialog_snap.priority)) {
                    int bx, by, bw, bh;
                    calc_dialog_box(panel_w, panel_h, &bx, &by, &bw, &bh);
                    draw_dialog_box(cfg.out_buf, panel_w, panel_h,
                                   bx, by, bw, bh,
                                   dialog_snap.color,
                                   dialog_snap.title,
                                   dialog_snap.body[0] ? dialog_snap.body : nullptr);
                }
            }

            // 3) 整屏 flush 到 panel.
            esp_lcd_panel_draw_bitmap(cfg.panel, 0, 0, panel_w, panel_h, cfg.out_buf);

            (void)out_buf_size;
            int64_t t_now = esp_timer_get_time();
            int64_t total_elapsed_ms = (t_now - t_start) / 1000;
            int64_t expected_ms = (int64_t)(i + 1) * frame_delay_ms;
            if (total_elapsed_ms < expected_ms) {
                vTaskDelay(pdMS_TO_TICKS(expected_ms - total_elapsed_ms));
            }
        }
    }

    free(frame_buf);
    eaf_free_header(&first_hdr);
    eaf_deinit(parser);
    s_loop_task = nullptr;
    vTaskDelete(nullptr);
}

void play_splash(esp_lcd_panel_handle_t panel,
                 const uint8_t* bin_base, size_t bin_size,
                 const char* asset_name) {
    if (panel == nullptr) {
        ESP_LOGE(TAG, "Invalid panel");
        return;
    }

    AssetInfo asset;
    if (!find_asset_in_bin(bin_base, bin_size, asset_name, asset)) {
        ESP_LOGE(TAG, "Asset '%s' not found in MMAP bin (%zu bytes)",
                 asset_name, bin_size);
        return;
    }
    ESP_LOGI(TAG, "Found asset '%s', size=%u bytes", asset_name, asset.size);

    eaf_format_handle_t parser = nullptr;
    esp_err_t ret = eaf_init(asset.data, asset.size, &parser);
    if (ret != ESP_OK || parser == nullptr) {
        ESP_LOGE(TAG, "eaf_init failed: %s", esp_err_to_name(ret));
        return;
    }

    int total_frames = eaf_get_total_frames(parser);
    ESP_LOGI(TAG, "EAF: %d frames", total_frames);
    if (total_frames <= 0) {
        eaf_deinit(parser);
        return;
    }

    eaf_header_t first_hdr;
    if (eaf_get_frame_info(parser, 0, &first_hdr) != EAF_FORMAT_VALID) {
        ESP_LOGE(TAG, "Failed to read first frame header");
        eaf_deinit(parser);
        return;
    }
    const int frame_w = first_hdr.width;
    const int frame_h = first_hdr.height;
    const int frame_buf_size = frame_w * frame_h * sizeof(uint16_t) + 1024;

    uint16_t* frame_buf = (uint16_t*)heap_caps_malloc(frame_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame_buf) frame_buf = (uint16_t*)malloc(frame_buf_size);
    if (!frame_buf) {
        ESP_LOGE(TAG, "Failed to allocate frame buffer");
        eaf_deinit(parser);
        eaf_free_header(&first_hdr);
        return;
    }

    const int panel_w = DISPLAY_WIDTH;
    const int panel_h = DISPLAY_HEIGHT;
    const int out_buf_size = panel_w * panel_h * sizeof(uint16_t);
    uint16_t* out_buf = (uint16_t*)heap_caps_malloc(out_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out_buf) out_buf = (uint16_t*)malloc(out_buf_size);
    if (!out_buf) {
        ESP_LOGE(TAG, "Failed to allocate output buffer");
        free(frame_buf);
        eaf_deinit(parser);
        eaf_free_header(&first_hdr);
        return;
    }

    const int fps = 30;
    const int frame_delay_ms = 1000 / fps;

    ESP_LOGI(TAG, "Playing %d frames at %d fps (%d ms) on %dx%d panel [NO-TEXT MODE]",
             total_frames, fps, total_frames * frame_delay_ms, panel_w, panel_h);

    int64_t t_start = esp_timer_get_time();
    for (int i = 0; i < total_frames; i++) {
        std::memset(frame_buf, 0, frame_buf_size);
        esp_err_t dr = eaf_frame_decode(parser, i, (uint8_t*)frame_buf, frame_buf_size, true);
        if (dr != ESP_OK) {
            ESP_LOGW(TAG, "Failed to decode frame %d", i);
            continue;
        }
        build_centered(frame_buf, frame_w, frame_h, out_buf, panel_w, panel_h);
        esp_lcd_panel_draw_bitmap(panel, 0, 0, panel_w, panel_h, out_buf);

        int64_t t_now = esp_timer_get_time();
        int64_t total_elapsed_ms = (t_now - t_start) / 1000;
        int64_t expected_ms = (int64_t)(i + 1) * frame_delay_ms;
        if (total_elapsed_ms < expected_ms) {
            vTaskDelay(pdMS_TO_TICKS(expected_ms - total_elapsed_ms));
        }
    }
    printf("SplashPlayer: asset '%s' done\n", asset_name);

    free(out_buf);
    free(frame_buf);
    eaf_free_header(&first_hdr);
    eaf_deinit(parser);
}

void start_loop_task(const LoopConfig& cfg,
                     const uint8_t* bin_base, size_t bin_size,
                     const char* asset_name) {
    if (s_loop_task != nullptr) {
        ESP_LOGW(TAG, "Loop task already running, not starting a new one");
        return;
    }
    s_loop_stop_requested = false;
    LoopCtx* ctx = new LoopCtx{cfg, bin_base, bin_size, asset_name};
    BaseType_t ok = xTaskCreate(loop_task_main, "splash_loop",
                                4096, ctx, 5, &s_loop_task);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create loop task");
        delete ctx;
        s_loop_task = nullptr;
    }
}

void stop_loop() {
    s_loop_stop_requested = true;
}

void dismiss_dialog(DialogState* state) {
    if (state == nullptr) return;
    portENTER_CRITICAL(&s_dialog_spinlock);
    state->active = false;
    state->title[0] = '\0';
    state->body[0] = '\0';
    state->priority = 0;
    portEXIT_CRITICAL(&s_dialog_spinlock);
}

}  // namespace moss_splash
