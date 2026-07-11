#include "splash_player.h"
#include "moss_splash.h"
#include "config.h"
#include "eaf_iface.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstring>
#include <vector>

static const char* TAG = "SplashPlayer";

namespace moss_splash {

// 在屏幕上画一帧 RGB565 像素数据 (x, y 决定位置).
// 坐标系是 panel 逻辑坐标 (0..DISPLAY_WIDTH-1, 0..DISPLAY_HEIGHT-1).
// panel driver 已经在内部加了 col/row offset (set_gap), 旋转/镜像由 panel MADCTL 完成.
static void draw_rgb565(esp_lcd_panel_handle_t panel, int x, int y, int w, int h, const uint16_t* data) {
    esp_lcd_panel_draw_bitmap(panel, x, y, x + w, y + h, data);
}

// 把 EAF 帧 src (frame_w x frame_h) 居中绘制到 panel 逻辑尺寸 (dst_w x dst_h,
// 这里是 160x80 横屏), 不做任何缩放 / 旋转 / 镜像.
// 屏幕方向完全由 panel 的 swap_xy / mirror (MADCTL) 控制.
//
// src 比 dst 小或相等时居中绘制, 周围填 0 (黑色);
// src 比 dst 大时按左上角对齐并裁剪, 多余部分忽略.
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

// loop 任务的上下文. 由 start_loop_task 填充, 在 task 函数中读取.
struct LoopCtx {
    esp_lcd_panel_handle_t panel;
    const uint8_t* bin_base;
    size_t bin_size;
    const char* asset_name;
};

static volatile bool s_loop_stop_requested = false;
static TaskHandle_t   s_loop_task = nullptr;

static void loop_task_main(void* arg) {
    LoopCtx* ctx = static_cast<LoopCtx*>(arg);
    esp_lcd_panel_handle_t panel = ctx->panel;
    const uint8_t* bin_base = ctx->bin_base;
    size_t bin_size = ctx->bin_size;
    const char* asset_name = ctx->asset_name;
    delete ctx;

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

    const int panel_w = DISPLAY_WIDTH;
    const int panel_h = DISPLAY_HEIGHT;
    const int out_buf_size = panel_w * panel_h * sizeof(uint16_t);
    uint16_t* out_buf = (uint16_t*)heap_caps_malloc(out_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out_buf) out_buf = (uint16_t*)malloc(out_buf_size);
    if (!out_buf) {
        ESP_LOGE(TAG, "Loop task: failed to alloc out_buf");
        free(frame_buf);
        eaf_deinit(parser);
        eaf_free_header(&first_hdr);
        s_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    const int fps = 30;
    const int frame_delay_ms = 1000 / fps;
    ESP_LOGI(TAG, "Loop task: %d frames at %d fps", total_frames, fps);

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
            build_centered(frame_buf, frame_w, frame_h, out_buf, panel_w, panel_h);
            draw_rgb565(panel, 0, 0, panel_w, panel_h, out_buf);

            int64_t t_now = esp_timer_get_time();
            int64_t total_elapsed_ms = (t_now - t_start) / 1000;
            int64_t expected_ms = (int64_t)(i + 1) * frame_delay_ms;
            if (total_elapsed_ms < expected_ms) {
                vTaskDelay(pdMS_TO_TICKS(expected_ms - total_elapsed_ms));
            }
        }
    }

    free(out_buf);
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
        draw_rgb565(panel, 0, 0, panel_w, panel_h, out_buf);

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

void start_loop_task(esp_lcd_panel_handle_t panel,
                     const uint8_t* bin_base, size_t bin_size,
                     const char* asset_name) {
    if (s_loop_task != nullptr) {
        ESP_LOGW(TAG, "Loop task already running, not starting a new one");
        return;
    }
    s_loop_stop_requested = false;
    LoopCtx* ctx = new LoopCtx{panel, bin_base, bin_size, asset_name};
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