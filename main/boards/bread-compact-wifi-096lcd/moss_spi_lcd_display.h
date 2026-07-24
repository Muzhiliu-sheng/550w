#ifndef MOSS_SPI_LCD_DISPLAY_H
#define MOSS_SPI_LCD_DISPLAY_H

#include "lcd_display.h"

#include <string>

// 096LCD 板子专用的 LcdDisplay 子类.
//
// 重要: 此类**不创建 LVGL display**, 完全由 splash task 独占 panel SPI 来绘制.
// 这样 splash 循环与"弹窗"绘制永远是同一帧同一次 SPI 写入, 不会出现花屏或撕裂.
//
// 弹窗 (terminal 风格: 单色文字 + 1px 下划线, sticky) 直接由 splash task 在每帧
// 完整画背景之后, 在屏幕底部画上去. 状态变化只需更新 s_dialog 变量, splash 在
// 下一帧自动应用.
class MossSpiLcdDisplay : public LcdDisplay {
public:
    MossSpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io,
                      esp_lcd_panel_handle_t panel,
                      int width, int height,
                      int offset_x, int offset_y,
                      bool mirror_x, bool mirror_y,
                      bool swap_xy);

    virtual ~MossSpiLcdDisplay() override;

    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void ShowNotification(const std::string& notification, int duration_ms = 3000) override;
    void ShowNotification(const char* title, const char* body, int duration_ms = 3000);
    void UpdateStatusBar(bool update_all = false) override;

    // 这些基类 (Display/LcdDisplay) 会调 LVGL, 我们没用 LVGL, 一律 override 成 no-op
    // 让 Application.cc 的 SetChatMessage / SetEmotion / SetPreviewImage 调用安全.
    void SetChatMessage(const char* role, const char* content) override;
    void SetEmotion(const char* emotion) override;
    void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    void SetTheme(Theme* theme) override;
    void SetPowerSaveMode(bool on) override;
    void SetScreenOn(bool on) override;
    bool IsScreenOn() const override { return screen_on_; }

    // 关闭当前弹窗 (用于 DismissAlert / 状态切换时清除弹窗)
    void DismissDialog();

private:
    esp_lcd_panel_handle_t panel_ = nullptr;
    uint16_t* splash_out_buf_ = nullptr;  // PSRAM 160x80x2 字节 (display 拥有)
    std::string current_status_;
    bool screen_on_ = true;

    void StartSplashLoop();
};

#endif  // MOSS_SPI_LCD_DISPLAY_H