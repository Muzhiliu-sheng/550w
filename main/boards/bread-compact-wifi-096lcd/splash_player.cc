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
// 坐标系是 panel 物理 RAM 坐标 (0..DISPLAY_WIDTH-1, 0..DISPLAY_HEIGHT-1).
// 我们不动 panel 的 swap_xy / mirror, 只在数据层面调整方向.
static void draw_rgb565(esp_lcd_panel_handle_t panel, int x, int y, int w, int h, const uint16_t* data) {
    for (int row = 0; row < h; row++) {
        esp_lcd_panel_draw_bitmap(panel, x, y + row, x + w, y + row + 1, data + row * w);
    }
}

// 把 EAF 帧 src (frame_w x frame_h, 这里 80x80) 顺时针旋转 90 度 + Y 拉伸 (每行复制 2 次)
// 渲染为 dst (dst_w x dst_h, 这里 80x160).
//
// 顺时针 90 度公式 (src 80x80 看作原图, 观察者视角"右旋"):
//   src (sx, sy) -> dst (H-1-sy, sx)   (H = frame_h, dst 旋转后尺寸 HxW, 这里 80x80)
// 反推 (dst -> src): dst(rx, ry) = src(H-1-ry, rx)
//
// Y 拉伸 2x: ry -> ry/2  (80 行 -> 160 行)
// 合并:
//   dst(y_dst, x_dst) = src(frame_h - 1 - x_dst, y_dst / 2)
//
// 验证 (顺时针 90度 后, src 顶部出现在屏幕右侧):
//   dst(y_dst=0,   x_dst=0)   = src(79, 0)   (src 顶行右端) -> 屏幕左上角
//   dst(y_dst=0,   x_dst=79)  = src(0,  0)   (src 顶行左端) -> 屏幕右上角
//   dst(y_dst=159, x_dst=0)   = src(79, 79)  (src 底行右端) -> 屏幕左下角
//   dst(y_dst=159, x_dst=79)  = src(0,  79)  (src 底行左端) -> 屏幕右下角
//
// 即 src 顶行沿 dst 顶行 (sx=79 -> dst x=0 顺时针转到左边, sx=0 -> dst x=79 到右边),
// 整体感觉是 src 顶 → 屏幕右, src 底 → 屏幕左, 即视觉上的"右旋 90度".
static void build_rotated_and_stretched(
    const uint16_t* src,
    int frame_w, int frame_h,
    uint16_t* dst,
    int dst_w, int dst_h) {
    for (int y_dst = 0; y_dst < dst_h; y_dst++) {
        int sy = y_dst / 2;
        for (int x_dst = 0; x_dst < dst_w; x_dst++) {
            int sx = frame_h - 1 - x_dst;
            dst[y_dst * dst_w + x_dst] = src[sy * frame_w + sx];
        }
    }
}

// 用黑色 (0x0000 RGB565) 填满整个 panel.
static void fill_black(esp_lcd_panel_handle_t panel, int panel_w, int panel_h) {
    static const uint16_t BLACK = 0x0000;
    std::vector<uint16_t> buf(panel_w, BLACK);
    for (int y = 0; y < panel_h; y++) {
        esp_lcd_panel_draw_bitmap(panel, 0, y, panel_w, y + 1, buf.data());
    }
}

void play_splash(esp_lcd_panel_handle_t panel, const char* asset_name) {
    if (panel == nullptr) {
        ESP_LOGE(TAG, "Invalid panel");
        return;
    }

    // board.cc 已经把 panel 配置为 (mirror=false, swap=false, invert=true).
    // 我们只负责把 EAF 数据旋转 + 拉伸到位, panel 直接 1:1 写入 ST7789 RAM.

    AssetInfo asset;
    if (!find_asset(asset_name, asset)) {
        ESP_LOGE(TAG, "Asset '%s' not found in emote-assets.bin", asset_name);
        return;
    }
    ESP_LOGI(TAG, "Found asset '%s', size=%u bytes", asset_name, asset.size);

    // eaf_init 解析 EAF 文件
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

    // 获取第一帧 header 拿到 width/height
    eaf_header_t first_hdr;
    if (eaf_get_frame_info(parser, 0, &first_hdr) != EAF_FORMAT_VALID) {
        ESP_LOGE(TAG, "Failed to read first frame header");
        eaf_deinit(parser);
        return;
    }
    const int frame_w = first_hdr.width;
    const int frame_h = first_hdr.height;
    const int frame_buf_size = frame_w * frame_h * sizeof(uint16_t);
    ESP_LOGI(TAG, "Frame size: %dx%d, buffer: %d bytes", frame_w, frame_h, frame_buf_size);

    // 分配 frame 解码缓冲 (用 PSRAM)
    uint16_t* frame_buf = (uint16_t*)heap_caps_malloc(frame_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame_buf) {
        frame_buf = (uint16_t*)malloc(frame_buf_size);
    }
    if (!frame_buf) {
        ESP_LOGE(TAG, "Failed to allocate frame buffer");
        eaf_deinit(parser);
        eaf_free_header(&first_hdr);
        return;
    }

    // 用 panel 物理尺寸 (short side x long side). 即使 swap_xy=1, panel 的 draw_bitmap
    // 接口的 x/y 仍然是 (0..W-1, 0..H-1), panel 内部会处理 swap/mirror.
    const int panel_w = DISPLAY_WIDTH;   // 80
    const int panel_h = DISPLAY_HEIGHT;  // 160

    // 分配 output buffer (旋转+拉伸后的全屏缓冲 80x160)
    const int out_buf_size = panel_w * panel_h * sizeof(uint16_t);
    uint16_t* out_buf = (uint16_t*)heap_caps_malloc(out_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out_buf) {
        out_buf = (uint16_t*)malloc(out_buf_size);
    }
    if (!out_buf) {
        ESP_LOGE(TAG, "Failed to allocate output buffer");
        free(frame_buf);
        eaf_deinit(parser);
        eaf_free_header(&first_hdr);
        return;
    }

    // 用 30 fps 播放 (可改)
    const int fps = 30;
    const int frame_delay_ms = 1000 / fps;

    ESP_LOGI(TAG, "Playing %d frames at %d fps (%d ms total)",
             total_frames, fps, total_frames * frame_delay_ms);

    int64_t t_start = esp_timer_get_time();

    for (int i = 0; i < total_frames; i++) {
        std::memset(frame_buf, 0, frame_buf_size);
        esp_err_t dr = eaf_frame_decode(parser, i, (uint8_t*)frame_buf, frame_buf_size, true);
        if (dr != ESP_OK) {
            ESP_LOGW(TAG, "Failed to decode frame %d", i);
            continue;
        }

        // 垂直拉伸 (Y 方向 2x), 填满整个 80x160 panel. 旋转/镜像交给 panel MADCTL.
        build_rotated_and_stretched(frame_buf, frame_w, frame_h,
                                    out_buf, panel_w, panel_h);
        draw_rgb565(panel, 0, 0, panel_w, panel_h, out_buf);

        // 等到下一帧
        int64_t t_now = esp_timer_get_time();
        int64_t total_elapsed_ms = (t_now - t_start) / 1000;
        int64_t expected_ms = (int64_t)(i + 1) * frame_delay_ms;
        if (total_elapsed_ms < expected_ms) {
            vTaskDelay(pdMS_TO_TICKS(expected_ms - total_elapsed_ms));
        }
    }

    ESP_LOGI(TAG, "Splash played %d frames in %lld ms, now blacking out",
             total_frames,
             (long long)((esp_timer_get_time() - t_start) / 1000));

    // 播放完成后黑屏 (用户要求)
    fill_black(panel, panel_w, panel_h);

    // 释放
    free(out_buf);
    free(frame_buf);
    eaf_free_header(&first_hdr);
    eaf_deinit(parser);
}

}  // namespace moss_splash
