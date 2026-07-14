#include "moss_spi_lcd_display.h"
#include "assets/lang_config.h"
#include "splash_player.h"
#include "moss_splash.h"

#include <cstring>
#include <cstdlib>
#include <esp_log.h>
#include <esp_err.h>
#include <esp_heap_caps.h>

#define TAG "MossSpiLcd"

namespace {
// splash task 读的 dialog state. 由 SetStatus/ShowNotification 更新.
// sticky: active=true 时, splash 每帧在屏幕底部画一次 title + underline.
// active=false 时, splash 只画 EAF 背景, 不画 dialog.
//
// 颜色:
static constexpr uint16_t kDialogColor = 0xFFE0;  // RGB565 amber (0xFFE0)
static constexpr uint16_t kAlertColor  = 0xF800;  // red
static constexpr uint16_t kWarnColor   = 0xFFE0;  // amber
static constexpr uint16_t kSuccessColor= 0x07E0;  // green

moss_splash::DialogState s_dialog{};

// 把 Lang::Strings 中的中文 / 任意 UTF-8 文本映射为 ASCII 短标签,
// 让 5x7 bitmap font 能画. 未在表中 -> 截断到首个非 ASCII 段并做 best-effort.
//
// 80 px 宽屏, 5px char + 1px gap = 6 px/char, 最多 ~13 字符.
const char* map_status_to_ascii(const char* s) {
    if (s == nullptr) return "";
    if (strcmp(s, Lang::Strings::INITIALIZING) == 0)                       return "BOOTING";
    if (strcmp(s, Lang::Strings::STANDBY) == 0)                            return "STANDBY";
    if (strcmp(s, Lang::Strings::CONNECTING) == 0)                         return "CONNECTING";
    if (strcmp(s, Lang::Strings::LISTENING) == 0)                          return "LISTENING";
    if (strcmp(s, Lang::Strings::SPEAKING) == 0)                           return "SPEAKING";
    if (strcmp(s, Lang::Strings::WIFI_CONFIG_MODE) == 0)                   return "WIFI SETUP";
    if (strcmp(s, Lang::Strings::ENTERING_WIFI_CONFIG_MODE) == 0)         return "WIFI SETUP";
    if (strcmp(s, Lang::Strings::SCANNING_WIFI) == 0)                      return "SCAN WIFI";
    if (strcmp(s, Lang::Strings::CONNECTED_TO) == 0)                       return "CONNECTED";
    if (strcmp(s, Lang::Strings::LOADING_PROTOCOL) == 0)                   return "LOGIN";
    if (strcmp(s, Lang::Strings::LOADING_ASSETS) == 0)                     return "LOADING";
    if (strcmp(s, Lang::Strings::PLEASE_WAIT) == 0)                        return "WAIT";
    if (strcmp(s, Lang::Strings::CHECKING_NEW_VERSION) == 0)               return "CHECK UPD";
    if (strcmp(s, Lang::Strings::NEW_VERSION) == 0)                        return "NEW VER";
    if (strcmp(s, Lang::Strings::ACTIVATION) == 0)                         return "ACTIVATE";
    if (strcmp(s, Lang::Strings::UPGRADING) == 0)                          return "UPGRADING";
    if (strcmp(s, Lang::Strings::UPGRADE_FAILED) == 0)                     return "UPGR FAIL";
    if (strcmp(s, Lang::Strings::OTA_UPGRADE) == 0)                        return "OTA";
    if (strcmp(s, Lang::Strings::BATTERY_LOW) == 0)                        return "BAT LOW";
    if (strcmp(s, Lang::Strings::BATTERY_CHARGING) == 0)                   return "CHARGING";
    if (strcmp(s, Lang::Strings::BATTERY_FULL) == 0)                       return "BAT FULL";
    if (strcmp(s, Lang::Strings::BATTERY_NEED_CHARGE) == 0)                return "CHARGE!";
    if (strcmp(s, Lang::Strings::MUTED) == 0)                              return "MUTED";
    if (strcmp(s, Lang::Strings::MAX_VOLUME) == 0)                         return "MAX VOL";
    if (strcmp(s, Lang::Strings::RTC_MODE_OFF) == 0)                       return "AEC OFF";
    if (strcmp(s, Lang::Strings::RTC_MODE_ON) == 0)                        return "AEC ON";
    if (strcmp(s, Lang::Strings::ERROR) == 0)                              return "ERROR";
    if (strcmp(s, Lang::Strings::WARNING) == 0)                            return "WARNING";
    if (strcmp(s, Lang::Strings::INFO) == 0)                               return "INFO";
    if (strcmp(s, Lang::Strings::PIN_ERROR) == 0)                          return "NO SIM";
    if (strcmp(s, Lang::Strings::REG_ERROR) == 0)                          return "NO NET";
    if (strcmp(s, Lang::Strings::SERVER_NOT_FOUND) == 0)                   return "NO SRV";
    if (strcmp(s, Lang::Strings::SERVER_NOT_CONNECTED) == 0)               return "SRV ERR";
    if (strcmp(s, Lang::Strings::SERVER_TIMEOUT) == 0)                     return "TIMEOUT";
    if (strcmp(s, Lang::Strings::SERVER_ERROR) == 0)                       return "SRV ERR";
    if (strcmp(s, Lang::Strings::DOWNLOAD_ASSETS_FAILED) == 0)             return "DL FAIL";
    if (strcmp(s, Lang::Strings::CHECK_NEW_VERSION_FAILED) == 0)           return "UPD ERR";
    if (strcmp(s, Lang::Strings::HELLO_MY_FRIEND) == 0)                    return "HELLO!";
    if (strcmp(s, Lang::Strings::REGISTERING_NETWORK) == 0)                return "REG NET";
    if (strcmp(s, Lang::Strings::DETECTING_MODULE) == 0)                   return "DETECT";
    if (strcmp(s, Lang::Strings::SWITCH_TO_4G_NETWORK) == 0)               return "-> 4G";
    if (strcmp(s, Lang::Strings::SWITCH_TO_WIFI_NETWORK) == 0)             return "-> WIFI";
    if (strcmp(s, Lang::Strings::CONNECTION_SUCCESSFUL) == 0)              return "CONNECTED";

    // 兜底: 提取字符串里所有 ASCII 字符拼起来, 防止误传任意 UTF-8 时不显示.
    static char fallback[moss_splash::DIALOG_TITLE_MAX + 1];
    int n = 0;
    for (const unsigned char* p = (const unsigned char*)s; *p && n < moss_splash::DIALOG_TITLE_MAX; p++) {
        if (*p >= 0x20 && *p < 0x7F) {
            fallback[n++] = (char)*p;
        } else if (*p >= 0x80) {
            // 跳过 UTF-8 多字节序列
            if ((*p & 0xE0) == 0xC0) p += 1;
            else if ((*p & 0xF0) == 0xE0) p += 2;
            else if ((*p & 0xF8) == 0xF0) p += 3;
        }
    }
    fallback[n] = '\0';
    if (n == 0) return "...";
    return fallback;
}

void classify_color(const char* s, uint16_t& color) {
    if (s == nullptr) return;
    if (strcmp(s, Lang::Strings::ERROR) == 0
        || strcmp(s, Lang::Strings::PIN_ERROR) == 0
        || strcmp(s, Lang::Strings::REG_ERROR) == 0
        || strcmp(s, Lang::Strings::UPGRADE_FAILED) == 0
        || strcmp(s, Lang::Strings::DOWNLOAD_ASSETS_FAILED) == 0
        || strcmp(s, Lang::Strings::SERVER_NOT_CONNECTED) == 0
        || strcmp(s, Lang::Strings::SERVER_ERROR) == 0
        || strcmp(s, Lang::Strings::SERVER_TIMEOUT) == 0
        || strcmp(s, Lang::Strings::SERVER_NOT_FOUND) == 0
        || strcmp(s, Lang::Strings::CHECK_NEW_VERSION_FAILED) == 0
        || strcmp(s, Lang::Strings::MUTED) == 0
        || strcmp(s, Lang::Strings::BATTERY_NEED_CHARGE) == 0) {
        color = kAlertColor;
    } else if (strcmp(s, Lang::Strings::WARNING) == 0
        || strcmp(s, Lang::Strings::BATTERY_LOW) == 0
        || strcmp(s, Lang::Strings::OTA_UPGRADE) == 0
        || strcmp(s, Lang::Strings::MAX_VOLUME) == 0) {
        color = kWarnColor;
    } else if (strcmp(s, Lang::Strings::BATTERY_FULL) == 0
        || strcmp(s, Lang::Strings::NEW_VERSION) == 0
        || strcmp(s, Lang::Strings::HELLO_MY_FRIEND) == 0) {
        color = kSuccessColor;
    } else {
        color = kDialogColor;
    }
}

}  // namespace

MossSpiLcdDisplay::MossSpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io,
                                     esp_lcd_panel_handle_t panel,
                                     int width, int height,
                                     int offset_x, int offset_y,
                                     bool mirror_x, bool mirror_y,
                                     bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {
    (void)offset_x; (void)offset_y; (void)mirror_x; (void)mirror_y; (void)swap_xy;
    panel_ = panel;

    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    // 启动一次性 splash (start.eaf), 它会直接画 panel.
    moss_splash::play_splash(panel_,
                             moss_splash::emote_assets_bin,
                             moss_splash::emote_assets_bin_size(),
                             "start.eaf");

    // PSRAM 分配 splash loop 用的 out_buf (160x80x2 bytes).
    const size_t buf_size = (size_t)width * height * sizeof(uint16_t);
    splash_out_buf_ = (uint16_t*)heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (splash_out_buf_ == nullptr) splash_out_buf_ = (uint16_t*)malloc(buf_size);
    if (splash_out_buf_ == nullptr) {
        ESP_LOGE(TAG, "Failed to alloc splash_out_buf (%zu bytes)", buf_size);
        return;
    }
    std::memset(splash_out_buf_, 0, buf_size);

    StartSplashLoop();

    ESP_LOGI(TAG, "MossSpiLcdDisplay ready (no LVGL, splash owns panel)");
}

MossSpiLcdDisplay::~MossSpiLcdDisplay() {
    moss_splash::stop_loop();
    if (splash_out_buf_ != nullptr) {
        free(splash_out_buf_);
        splash_out_buf_ = nullptr;
    }
    s_dialog.active = false;
}

void MossSpiLcdDisplay::StartSplashLoop() {
    if (panel_ == nullptr || splash_out_buf_ == nullptr) {
        ESP_LOGE(TAG, "StartSplashLoop skipped: panel or out_buf is null");
        return;
    }

    // 第一条 status = BOOTING (ASCII, splash 立刻能画).
    moss_splash::set_dialog_state(&s_dialog, true, "BOOTING", kWarnColor);

    moss_splash::LoopConfig cfg{};
    cfg.panel = panel_;
    cfg.out_buf = splash_out_buf_;
    cfg.panel_w = width_;
    cfg.panel_h = height_;
    cfg.dialog_state_ptr = &s_dialog;

    moss_splash::start_loop_task(cfg,
                                 moss_splash::emote_code_bin,
                                 moss_splash::emote_code_bin_size(),
                                 "code_scroll.eaf");
}

void MossSpiLcdDisplay::SetStatus(const char* status) {
    if (status == nullptr) return;
    current_status_ = status;
    const char* ascii_label = map_status_to_ascii(status);
    uint16_t color = kDialogColor;
    classify_color(status, color);
    moss_splash::set_dialog_state(&s_dialog, true, ascii_label, color);
}

void MossSpiLcdDisplay::ShowNotification(const char* notification, int duration_ms) {
    (void)duration_ms;  // sticky 时长忽略 (弹窗一直显示)
    SetStatus(notification);
}

void MossSpiLcdDisplay::ShowNotification(const std::string& notification, int duration_ms) {
    (void)duration_ms;
    SetStatus(notification.c_str());
}

void MossSpiLcdDisplay::UpdateStatusBar(bool update_all) {
    (void)update_all;
}

// 这些方法基类 (LcdDisplay) 会调 LVGL; 但我们完全不用 LVGL, 直接 no-op.
// 避免 Application / 其它调用方调它们时崩在 lvgl_port_lock 断言.
void MossSpiLcdDisplay::SetChatMessage(const char* role, const char* content) {
    (void)role; (void)content;
}

void MossSpiLcdDisplay::SetEmotion(const char* emotion) {
    (void)emotion;
}

void MossSpiLcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    (void)image;
}

void MossSpiLcdDisplay::SetTheme(Theme* theme) {
    (void)theme;
}

void MossSpiLcdDisplay::SetPowerSaveMode(bool on) {
    (void)on;
}