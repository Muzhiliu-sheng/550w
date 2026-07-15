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
#include "misc/lv_text_private.h"

static const char* TAG = "SplashPlayer";

// 中文字体 (font_puhui_basic_14_1, 含 CJK, 来自 78__xiaozhi-fonts).
// 必须在全局命名空间声明，因为 font_puhui_basic_14_1 定义在全局命名空间.
LV_FONT_DECLARE(font_puhui_basic_14_1);
static const lv_font_t* s_font = &font_puhui_basic_14_1;

namespace moss_splash {

// ============ 科技终端弹窗渲染 ============

// 前向声明 (draw_dialog_box 调 draw_text_centered)
static int draw_text_centered(uint16_t* dst, int dst_w, int dst_h,
                              int y_top, const char* s, uint16_t color);

// 弹窗布局常量 (基于 160x80 屏幕)
// 弹窗: 居中显示, 高度刚好容纳标题+分隔线+正文
static constexpr int kDialogBoxMarginX = 4;   // 水平边距
static constexpr int kDialogBoxH = 36;        // 弹窗总高度
static constexpr int kDialogTitleBarH = 14;    // 标题栏高度
static constexpr int kDialogTitleBaseline = 11; // title baseline 相对于 box_y
static constexpr int kDialogBodyBaseline = 25; // body baseline 相对于 box_y
static constexpr int kDialogSepLineY = 13;    // 分隔线 y 相对于 box_y
static constexpr int kDialogCornerSize = 3;

// 把 0-255 的 alpha 转换为 RGB565 中一个通道的权重因子 (0-32).
static inline uint8_t blend_channel(uint8_t fg, uint8_t bg, uint8_t alpha) {
    return (fg * alpha + bg * (255 - alpha) + 127) / 255;
}

// 在 dst 矩形的像素上叠加半透明前景色 (用于弹窗背景).
// dst_buf: 目标缓冲 (已经被 build_centered 填好)
// x/y: 矩形左上角; w/h: 矩形宽高
// fg_color: 前景 RGB565; alpha: 0-255 (0=透明, 255=不透明)
static void blend_rect(uint16_t* dst, int dst_w, int dst_h,
                       int x, int y, int w, int h,
                       uint16_t fg_color, uint8_t alpha) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w <= 0 || h <= 0 || x >= dst_w || y >= dst_h) return;
    if (x + w > dst_w) w = dst_w - x;
    if (y + h > dst_h) h = dst_h - y;

    // Expand RGB565 foreground to 8-bit
    uint8_t r_fg = ((fg_color >> 11) * 255 + 15) / 31;
    uint8_t g_fg = (((fg_color >> 5) & 0x3F) * 255 + 31) / 63;
    uint8_t b_fg = ((fg_color & 0x1F) * 255 + 15) / 31;

    for (int row = 0; row < h; row++) {
        int dy = y + row;
        if (dy < 0 || dy >= dst_h) continue;
        uint16_t* row_ptr = dst + dy * dst_w + x;
        for (int col = 0; col < w; col++) {
            uint16_t bg_color = row_ptr[col];
            // Expand RGB565 background to 8-bit
            uint8_t r_bg = ((bg_color >> 11) * 255 + 15) / 31;
            uint8_t g_bg = (((bg_color >> 5) & 0x3F) * 255 + 31) / 63;
            uint8_t b_bg = ((bg_color & 0x1F) * 255 + 15) / 31;
            uint8_t r = blend_channel(r_fg, r_bg, alpha);
            uint8_t g = blend_channel(g_fg, g_bg, alpha);
            uint8_t b = blend_channel(b_fg, b_bg, alpha);
            row_ptr[col] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
        }
    }
}

// 画单个像素 (用于边框、角括号)
static inline void plot_pixel(uint16_t* dst, int dst_w, int dst_h,
                              int x, int y, uint16_t color) {
    if (x < 0 || x >= dst_w || y < 0 || y >= dst_h) return;
    dst[y * dst_w + x] = color;
}

// 画水平线段
static void draw_hline(uint16_t* dst, int dst_w, int dst_h,
                       int x0, int x1, int y, uint16_t color) {
    if (y < 0 || y >= dst_h) return;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (x0 < 0) x0 = 0;
    if (x1 >= dst_w) x1 = dst_w - 1;
    for (int x = x0; x <= x1; x++) {
        dst[y * dst_w + x] = color;
    }
}

// 画垂直线段
static void draw_vline(uint16_t* dst, int dst_w, int dst_h,
                       int x, int y0, int y1, uint16_t color) {
    if (x < 0 || x >= dst_w) return;
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    if (y0 < 0) y0 = 0;
    if (y1 >= dst_h) y1 = dst_h - 1;
    for (int y = y0; y <= y1; y++) {
        dst[y * dst_w + x] = color;
    }
}

// 画角括号 "[  " 或 "  ]" 样式的角标
// corner: 0=左上, 1=右上, 2=左下, 3=右下
// style: 0=外括号 "[", 1=内括号 "|"
static void draw_corner(uint16_t* dst, int dst_w, int dst_h,
                        int x, int y, int corner, uint16_t color) {
    // 3x3 角标:
    // 左上:  ┌  (h+上, v+右)
    // 右上:  ┐  (h+, v+下)
    // 左下:  └  (h+右, v+上)
    // 右下:  ┘  (h+, v+上)
    switch (corner) {
        case 0: // 左上 ┌
            draw_hline(dst, dst_w, dst_h, x, x + 2, y,     color);
            draw_vline(dst, dst_w, dst_h, x,     y, y + 2, color);
            break;
        case 1: // 右上 ┐
            draw_hline(dst, dst_w, dst_h, x - 2, x, y,     color);
            draw_vline(dst, dst_w, dst_h, x,     y, y + 2, color);
            break;
        case 2: // 左下 └
            draw_hline(dst, dst_w, dst_h, x,     x + 2, y, color);
            draw_vline(dst, dst_w, dst_h, x,     y - 2, y, color);
            break;
        case 3: // 右下 ┘
            draw_hline(dst, dst_w, dst_h, x - 2, x, y,     color);
            draw_vline(dst, dst_w, dst_h, x,     y - 2, y, color);
            break;
    }
}

// 画单个点的发光效果 (科技感)
static void draw_glow_pixel(uint16_t* dst, int dst_w, int dst_h,
                            int x, int y, uint16_t color, int glow_size) {
    plot_pixel(dst, dst_w, dst_h, x, y, color);
    if (glow_size >= 1) {
        plot_pixel(dst, dst_w, dst_h, x - 1, y,     color);
        plot_pixel(dst, dst_w, dst_h, x + 1, y,     color);
        plot_pixel(dst, dst_w, dst_h, x,     y - 1, color);
        plot_pixel(dst, dst_w, dst_h, x,     y + 1, color);
    }
    if (glow_size >= 2) {
        plot_pixel(dst, dst_w, dst_h, x - 1, y - 1, color);
        plot_pixel(dst, dst_w, dst_h, x + 1, y - 1, color);
        plot_pixel(dst, dst_w, dst_h, x - 1, y + 1, color);
        plot_pixel(dst, dst_w, dst_h, x + 1, y + 1, color);
    }
}

// 画发光线段 (h 或 v)
static void draw_glow_hline(uint16_t* dst, int dst_w, int dst_h,
                             int x0, int x1, int y, uint16_t color) {
    if (y < 0 || y >= dst_h) return;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (x0 < 0) x0 = 0;
    if (x1 >= dst_w) x1 = dst_w - 1;
    for (int x = x0; x <= x1; x++) {
        plot_pixel(dst, dst_w, dst_h, x, y, color);
    }
}

static void draw_glow_vline(uint16_t* dst, int dst_w, int dst_h,
                             int x, int y0, int y1, uint16_t color) {
    if (x < 0 || x >= dst_w) return;
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    if (y0 < 0) y0 = 0;
    if (y1 >= dst_h) y1 = dst_h - 1;
    for (int y = y0; y <= y1; y++) {
        plot_pixel(dst, dst_w, dst_h, x, y, color);
    }
}

// 画整个弹窗 (科技终端风格).
// 背景: 半透明深色, 带发光边框 + 四角括号 + title/body 文字.
// box: 弹窗矩形 (居中于 dst)
// color: 主色调 (RGB565).
// title/body: 文字内容.
static void draw_dialog_box(uint16_t* dst, int dst_w, int dst_h,
                            int box_x, int box_y, int box_w, int box_h,
                            uint16_t color,
                            const char* title, const char* body) {
    // ---- 0. 颜色分解 ----
    // 从原始 RGB565 提取并 expand 到 8-bit (用于前景色)
    uint8_t r_c = (color >> 11) * 255 / 31;
    uint8_t g_c = ((color >> 5) & 0x3F) * 255 / 63;
    uint8_t b_c = (color & 0x1F) * 255 / 31;
    // dim_color: 直接右移 1 位 (从原始 16-bit)
    uint16_t dim_color = color >> 1;
    // inner_color: 按比例暗化 (~30%)
    uint16_t inner_color =
        (uint16_t)(((((color >> 11) * 5 / 16) & 0x1F) << 11)
                  | ((((color >> 5) & 0x3F) * 5 / 16) << 5)
                  | ((color & 0x1F) * 5 / 16));

    // ---- 1. 半透明背景 ----
    // 纯黑背景 + 顶部 title bar 稍亮的蓝黑色
    uint16_t bg_dark = 0x0510;   // 深邃黑
    uint16_t bg_title = 0x1830;  // 标题栏 (蓝黑)

    // 标题栏区域
    blend_rect(dst, dst_w, dst_h, box_x, box_y, box_w, kDialogTitleBarH, bg_title, 200);
    // 正文区域 (更暗)
    blend_rect(dst, dst_w, dst_h, box_x, box_y + kDialogTitleBarH,
                box_w, box_h - kDialogTitleBarH, bg_dark, 195);

    // ---- 2. 边框: 双层 ----
    // 外层: 主色发光线 (2px 宽模拟 glow)
    draw_hline(dst, dst_w, dst_h, box_x, box_x + box_w - 1, box_y,           color);
    draw_hline(dst, dst_w, dst_h, box_x, box_x + box_w - 1, box_y + box_h - 1, color);
    draw_vline(dst, dst_w, dst_h, box_x,           box_y, box_y + box_h - 1,   color);
    draw_vline(dst, dst_w, dst_h, box_x + box_w - 1, box_y, box_y + box_h - 1, color);
    // 第二圈 glow
    draw_hline(dst, dst_w, dst_h, box_x + 1, box_x + box_w - 2, box_y + 1,         inner_color);
    draw_hline(dst, dst_w, dst_h, box_x + 1, box_x + box_w - 2, box_y + box_h - 2, inner_color);
    draw_vline(dst, dst_w, dst_h, box_x + 1, box_y + 1, box_y + box_h - 2,         inner_color);
    draw_vline(dst, dst_w, dst_h, box_x + box_w - 2, box_y + 1, box_y + box_h - 2, inner_color);

    // ---- 3. 四角科技括号 ----
    draw_corner(dst, dst_w, dst_h, box_x + 1,           box_y + 1,           0, color);
    draw_corner(dst, dst_w, dst_h, box_x + box_w - 2,  box_y + 1,           1, color);
    draw_corner(dst, dst_w, dst_h, box_x + 1,           box_y + box_h - 2,  2, color);
    draw_corner(dst, dst_w, dst_h, box_x + box_w - 2,  box_y + box_h - 2,  3, color);

    // ---- 4. 标题栏分隔线 ----
    draw_hline(dst, dst_w, dst_h, box_x + 2, box_x + box_w - 3,
               box_y + kDialogSepLineY, inner_color);

    // 右侧状态指示灯 (右上角内部)
    int dot_x = box_x + box_w - 6;
    int dot_y = box_y + 4;
    blend_rect(dst, dst_w, dst_h, dot_x, dot_y, 3, 3, color, 240);

    // ---- 5. 标题文字 ----
    if (title != nullptr && title[0] != '\0') {
        int title_y = box_y + kDialogTitleBaseline;
        draw_text_centered(dst, dst_w, dst_h, title_y, title, color);
    }

    // ---- 6. 正文文字 ----
    if (body != nullptr && body[0] != '\0') {
        int body_y = box_y + kDialogBodyBaseline;
        draw_text_centered(dst, dst_w, dst_h, body_y, body, dim_color);
    }
}

// 根据 priority 确定是否弹窗 (kPriorityState=1 以下的静默状态不弹)
static bool should_show_dialog(uint8_t priority) {
    return priority >= kPriorityInfo;
}

// 计算弹窗位置和尺寸 (居中于屏幕)
static void calc_dialog_box(int dst_w, int dst_h,
                           int* out_x, int* out_y, int* out_w, int* out_h) {
    int w = dst_w - 2 * kDialogBoxMarginX;
    int h = kDialogBoxH;
    // 垂直居中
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

// 字体度量.
static const int kFontH = 18;  // font_puhui_basic_14_1 line_height

// 用 LVGL 字体 API 获取 raw packed bitmap (bpp=1) 然后自行解包.
// 这种方式避开了 lv_font_get_bitmap_fmt_txt 复杂的 draw_buf 输出逻辑.
// 注意: 必须用 lv_font_get_glyph_static_bitmap 而不是 lv_font_get_glyph_bitmap,
// 因为后者的 wrapper 会强制覆盖 req_raw_bitmap=1 并使用 nullptr draw_buf, 导致崩溃.
static void draw_glyph(uint16_t* dst, int dst_w, int dst_h,
                      int x_left, int y_top, const lv_font_glyph_dsc_t* g_dsc, uint16_t color) {
    if (g_dsc == nullptr || g_dsc->box_w <= 0 || g_dsc->box_h <= 0) {
        return;
    }

    // 通过 lv_font_get_glyph_static_bitmap 获取原始 packed 1-bpp bitmap.
    // 这个函数内部调用 font->get_glyph_bitmap 时保留 req_raw_bitmap=1,
    // LVGL 在 line 100 路径直接返回原始 packed bitmap 指针.
    lv_font_glyph_dsc_t dsc_local = *g_dsc;
    const uint8_t* packed = (const uint8_t*)lv_font_get_glyph_static_bitmap(&dsc_local);
    if (packed == nullptr) return;

    // 1-bpp packed: 每字节 8 像素 (MSB first). 每行按 g_dsc->stride 字节对齐.
    uint16_t src_stride_bytes = g_dsc->stride;  // 由 lv_font_get_glyph_dsc_fmt_txt 设置: LV_ROUND_UP(box_w, font_dsc.stride)
    if (src_stride_bytes == 0) src_stride_bytes = (g_dsc->box_w + 7) / 8;

    // RGB565 -> 8-bit expand
    uint8_t r_fg = ((color >> 11) * 255 + 15) / 31;
    uint8_t g_fg = (((color >> 5) & 0x3F) * 255 + 31) / 63;
    uint8_t b_fg = ((color & 0x1F) * 255 + 15) / 31;

    int drawn_pixels = 0;
    for (int row = 0; row < (int)g_dsc->box_h; row++) {
        int dy = y_top + g_dsc->ofs_y + row;
        if (dy < 0 || dy >= dst_h) continue;
        const uint8_t* packed_row = packed + row * src_stride_bytes;
        for (int col = 0; col < (int)g_dsc->box_w; col++) {
            int dx = x_left + g_dsc->ofs_x + col;
            if (dx < 0 || dx >= dst_w) continue;
            // 1-bpp 解码: MSB first
            uint8_t bit = (packed_row[col >> 3] >> (7 - (col & 7))) & 1;
            if (bit == 0) continue;  // 透明像素跳过

            // 1-bpp 全黑: alpha=255, 直接用前景色覆盖
            uint16_t bg_color = dst[dy * dst_w + dx];
            uint8_t r_bg = ((bg_color >> 11) * 255 + 15) / 31;
            uint8_t g_bg = (((bg_color >> 5) & 0x3F) * 255 + 31) / 63;
            uint8_t b_bg = ((bg_color & 0x1F) * 255 + 15) / 31;

            uint8_t r = (r_fg * 255 + r_bg * 0 + 127) / 255;
            uint8_t g = (g_fg * 255 + g_bg * 0 + 127) / 255;
            uint8_t b = (b_fg * 255 + b_bg * 0 + 127) / 255;
            dst[dy * dst_w + dx] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            drawn_pixels++;
        }
    }
}

// 计算字符串渲染后的总像素宽度 (用于居中).
// 使用 LVGL 标准 API lv_text_encoded_next 解析 UTF-8.
static int calc_text_width(const char* s) {
    if (s == nullptr || s[0] == '\0') return 0;
    int total_w = 0;
    uint32_t i = 0;
    while (s[i]) {
        uint32_t unicode = lv_text_encoded_next(s, &i);
        lv_font_glyph_dsc_t g_dsc;
        if (lv_font_get_glyph_dsc(s_font, &g_dsc, unicode, 0)) {
            total_w += g_dsc.adv_w;
        }
    }
    return total_w;
}

// 居中画一行文字 (支持 ASCII + UTF-8 中文).
// y_top: 文字 baseline 的 y 坐标.
// 返回文字总像素宽.
static int draw_text_centered(uint16_t* dst, int dst_w, int dst_h,
                              int y_top, const char* s, uint16_t color) {
    if (s == nullptr || s[0] == '\0') return 0;
    int total_w = calc_text_width(s);
    if (total_w <= 0) return 0;
    int x = (dst_w - total_w) / 2;
    if (x < 0) x = 0;

    uint32_t i = 0;
    while (s[i]) {
        uint32_t unicode = lv_text_encoded_next(s, &i);
        lv_font_glyph_dsc_t g_dsc;
        if (lv_font_get_glyph_dsc(s_font, &g_dsc, unicode, 0)) {
            draw_glyph(dst, dst_w, dst_h, x + g_dsc.ofs_x, y_top, &g_dsc, color);
            x += g_dsc.adv_w;
        }
    }
    return total_w;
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
    // 跨 task 读 snapshot, 用临界区防止撕裂.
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
    // 如果新状态的优先级不高于当前状态, 拒绝写入 (保持更高优先级的弹窗)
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
    ESP_LOGI(TAG, "Loop task: %d frames at %d fps on %dx%d panel (dialog_state=%p)",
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

            // 2) 在 out_buf 上叠 dialog 文字 (覆盖在背景之上).
            //    优先级 < kPriorityInfo 的静默状态不弹窗 (聆听说/待命等).
            if (cfg.dialog_state_ptr != nullptr) {
                copy_dialog_snapshot(cfg.dialog_state_ptr, &dialog_snap);
                ESP_LOGV(TAG, "Dialog snapshot: active=%d priority=%d title='%s' body='%s'",
                         dialog_snap.active, dialog_snap.priority,
                         dialog_snap.title, dialog_snap.body);
                if (dialog_snap.active && dialog_snap.title[0] != '\0'
                    && should_show_dialog(dialog_snap.priority)) {
                    int bx, by, bw, bh;
                    calc_dialog_box(panel_w, panel_h, &bx, &by, &bw, &bh);
                    ESP_LOGV(TAG, "Drawing dialog box at (%d,%d) %dx%d color=0x%04X title='%s' body='%s'",
                             bx, by, bw, bh, dialog_snap.color, dialog_snap.title,
                             dialog_snap.body[0] ? dialog_snap.body : "(null)");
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

    ESP_LOGI(TAG, "Playing %d frames at %d fps (%d ms) on %dx%d panel",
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