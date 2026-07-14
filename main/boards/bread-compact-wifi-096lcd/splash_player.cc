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

static const char* TAG = "SplashPlayer";

namespace moss_splash {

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

// 5x7 bitmap font (ASCII 0x20..0x5F). 每字符 5 字节 (5 wide x 7 tall).
// MSB (左) is bit 7. 我们 0 点亮. 输入 c 应在 [0x20, 0x5F].
static const uint8_t kFont5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x26,0x16,0x08,0x34,0x32}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // '''
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x08,0x2A,0x1C,0x2A,0x08}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x00,0x08,0x14,0x22,0x41}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x41,0x22,0x14,0x08,0x00}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x01,0x01}, // 'F'
    {0x3E,0x41,0x41,0x51,0x32}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x04,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x7F,0x20,0x10,0x20,0x7F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x03,0x04,0x78,0x04,0x03}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
};

static const int kFontW = 5;
static const int kFontH = 7;

static void draw_char_glyph(uint16_t* dst, int dst_w, int dst_h,
                            int x_left, int y_top, char c, uint16_t color) {
    if (c < 0x20 || c > 0x5F) return;
    const uint8_t* g = kFont5x7[c - 0x20];
    for (int col = 0; col < kFontW; col++) {
        uint8_t bits = g[col];
        for (int row = 0; row < kFontH; row++) {
            if (bits & 0x01) {
                int px = x_left + col;
                int py = y_top + row;
                if (px >= 0 && px < dst_w && py >= 0 && py < dst_h) {
                    dst[py * dst_w + px] = color;
                }
            }
            bits >>= 1;
        }
    }
}

// 居中画字符串. 返回总像素宽. 多字节 UTF-8 用 '?' 代替.
static int draw_text_centered(uint16_t* dst, int dst_w, int dst_h,
                              int y_top, const char* s, uint16_t color) {
    int n = 0;
    const unsigned char* p = (const unsigned char*)s;
    while (*p && n < 64) {
        if (*p < 0x80) {
            n += 1;
            p++;
        } else {
            n += 1;
            if ((*p & 0xE0) == 0xC0) p += 2;
            else if ((*p & 0xF0) == 0xE0) p += 3;
            else if ((*p & 0xF8) == 0xF0) p += 4;
            else p++;
        }
    }
    const int char_w = kFontW + 1;
    int total_w = n * char_w - 1;
    if (total_w < 0) total_w = 0;

    int x = (dst_w - total_w) / 2;
    if (x < 0) x = 0;

    p = (const unsigned char*)s;
    while (*p) {
        char c;
        if (*p < 0x80) {
            c = (char)*p;
            p++;
        } else {
            c = '?';
            if ((*p & 0xE0) == 0xC0) p += 2;
            else if ((*p & 0xF0) == 0xE0) p += 3;
            else if ((*p & 0xF8) == 0xF0) p += 4;
            else p++;
        }
        draw_char_glyph(dst, dst_w, dst_h, x, y_top, c, color);
        x += char_w;
    }
    return total_w;
}

static void copy_dialog_snapshot(const DialogState* src, DialogState* dst) {
    if (src == nullptr) {
        dst->active = false;
        dst->title[0] = '\0';
        dst->color = 0xFFFF;
        return;
    }
    // 跨 task 读 snapshot, 用临界区防止撕裂.
    portENTER_CRITICAL(&s_dialog_spinlock);
    dst->active = src->active;
    dst->color  = src->color;
    std::memcpy(dst->title, src->title, sizeof(dst->title));
    portEXIT_CRITICAL(&s_dialog_spinlock);
}

// 跨 task 安全写入 (持有临界区 - 在两个可能的并发 writer 之间互斥).
void set_dialog_state(DialogState* state, bool active, const char* title, uint16_t color) {
    if (state == nullptr) return;
    portENTER_CRITICAL(&s_dialog_spinlock);
    state->active = active;
    state->color  = color;
    state->title[0] = '\0';
    if (title != nullptr) {
        size_t i = 0;
        for (; i < sizeof(state->title) - 1 && title[i] != '\0'; i++) {
            state->title[i] = title[i];
        }
        state->title[i] = '\0';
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
            if (cfg.dialog_state_ptr != nullptr) {
                copy_dialog_snapshot(cfg.dialog_state_ptr, &dialog_snap);
                if (dialog_snap.active && dialog_snap.title[0] != '\0') {
                    // 居中, baseline y 接近屏幕底部. font 7 px 高, y_top 指向顶.
                    const int y_top = (panel_h - kFontH - 4);  // 文字顶端
                    const int underline_y = (y_top + kFontH + 1);  // 下划线 y
                    int text_w = draw_text_centered(cfg.out_buf, panel_w, panel_h,
                                                    y_top, dialog_snap.title, dialog_snap.color);
                    // underline: 紧贴 baseline 下 1 px 的水平线
                    int underline_x0 = (panel_w - text_w) / 2;
                    int underline_x1 = underline_x0 + text_w;
                    if (underline_x0 < 0) underline_x0 = 0;
                    if (underline_x1 > panel_w) underline_x1 = panel_w;
                    if (underline_y >= 0 && underline_y < panel_h) {
                        for (int x = underline_x0; x < underline_x1; x++) {
                            cfg.out_buf[underline_y * panel_w + x] = dialog_snap.color;
                        }
                    }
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

}  // namespace moss_splash