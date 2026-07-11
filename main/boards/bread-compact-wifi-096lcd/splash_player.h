#pragma once

#include <esp_lcd_panel_ops.h>
#include <cstdint>

namespace moss_splash {

// 在指定的 MMAP bin (base, size) 中查找 EAF 动画并播放一次
// panel: ST7735 panel handle (必须已经初始化)
// base, size: 嵌入的 MMAP bin 起始与长度 (例如 emote_code_bin / emote_code_bin_length)
// asset_name: EAF 名称 (例如 "code_scroll.eaf")
// 阻塞调用 - 整个动画播完后返回 (最后一帧保留在屏幕上)
void play_splash(esp_lcd_panel_handle_t panel,
                 const uint8_t* bin_base, size_t bin_size,
                 const char* asset_name);

// 无限循环播放 (例如 code_scroll). 在独立 FreeRTOS task 中运行, 函数立即返回.
// 任务会一直循环绘制, 直到 stop_loop() 被调用.
void start_loop_task(esp_lcd_panel_handle_t panel,
                     const uint8_t* bin_base, size_t bin_size,
                     const char* asset_name);

// 请求停止 loop 任务 (仅置标志, 任务会在当前帧结束后退出).
void stop_loop();

}  // namespace moss_splash