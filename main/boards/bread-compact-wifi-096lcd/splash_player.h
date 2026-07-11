#pragma once

#include <esp_lcd_panel_ops.h>
#include <cstdint>

namespace moss_splash {

// 在 emote-assets.bin 中查找指定 EAF 动画并播放一次
// panel: ST7789 panel handle (必须已经初始化)
// panel_io: panel_io handle (用于 gfx_emote flush io callback, 这里未使用)
// asset_name: EAF 名称 (例如 "1111.eaf")
// 阻塞调用 - 整个动画播完后返回 (最后一帧保留在屏幕上)
void play_splash(esp_lcd_panel_handle_t panel, const char* asset_name);

}  // namespace moss_splash
