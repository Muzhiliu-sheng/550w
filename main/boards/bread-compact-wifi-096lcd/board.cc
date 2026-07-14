#include "wifi_board.h"
#include "board.h"
#include "audio/codecs/box_audio_codec.h"
#include "display/lcd_display.h"
#include "display/display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "i2c_device.h"
#include "assets/lang_config.h"
#include "backlight.h"
#include "splash_player.h"
#include "moss_splash.h"
#include "moss_spi_lcd_display.h"

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_io_spi.h>
#include <esp_lcd_st7735.h>
#include <driver/spi_common.h>
#include <driver/i2c_master.h>
#include <wifi_station.h>

#define TAG "BreadCompactWifi096LcdBoard"


// ---------------------------------------------------------------------------
// ST7735 vendor init 序列
//
// waveshare 的 esp_lcd_st7735.c 默认 init 序列不完整 (没有列/行偏移 + 默认
// INVON 在大多数 0.96 寸 ST7735S module 上会让颜色反相). 我们在 panel init
// 之后补一组针对 80x160 横屏的偏移 + INVON, 然后通过 esp_lcd_panel_set_gap
// 把这两个偏移交给 panel driver, 这样后续 draw_bitmap 坐标就是 panel 逻辑
// 坐标 (0..W-1, 0..H-1), 物理 RAM 偏移由 panel 内部加上.
//
// 默认 offset 是 (col_offset2, row_offset2) = (26, 1) (即 Arduino_GFX 那一组
// 26, 1, 26, 1 中的最后一个), 与多数 0.96 寸 ST7735S 模组匹配; 如果你的屏
// 显示有偏移, 在 config.h 覆盖 DISPLAY_OFFSET_X / DISPLAY_OFFSET_Y.
// ---------------------------------------------------------------------------
static void send_st7735_vendor_init(esp_lcd_panel_io_handle_t io) {
    // INVON: 多数 0.96 寸 ST7735S module 默认是反相的 (类似 ST7789)
    esp_lcd_panel_io_tx_param(io, ST7735_INVON, NULL, 0);
    ESP_LOGI(TAG, "ST7735 vendor init (INVON) sent");
}


class BreadCompactWifi096LcdBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Button boot_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    Display* display_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeSpi() {
        ESP_LOGI(TAG, "Initialize SPI bus");
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SPI_SCK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(DISPLAY_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeSt7735Display() {
        ESP_LOGI(TAG, "Install ST7735 LCD panel IO");

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 0;  // ST7735 通常使用 SPI 模式 0
        io_config.pclk_hz = 40 * 1000 * 1000;  // 40 MHz
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(DISPLAY_SPI_HOST, &io_config, &panel_io_));

        ESP_LOGI(TAG, "Install ST7735 LCD panel driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        // 0.96 寸 ST7735S module 通常是 BGR 顺序, 若红色显示成蓝色改成 RGB.
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7735(panel_io_, &panel_config, &panel_));

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));

        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize LCD panel");
            display_ = new NoDisplay();
            return;
        }

        // waveshare 默认 init 是 INVOFF, 0.96 寸 ST7735S 大多需要 INVON 才能正常显示.
        send_st7735_vendor_init(panel_io_);

        // 屏幕方向: 横屏 (ROTATION=1), 物理 80x160 通过 swap_xy + mirror 旋转成 160x80.
        // splash_player 数据层做 X 方向 2x 拉伸 (src 80x80 -> dst 160x80), 不做任何旋转/镜像.
        //
        // ST7735 的 col_offset/row_offset 通过 esp_lcd_panel_set_gap 注入, panel driver
        // 内部会在 CASET/RASET 起点加上这个偏移 (draw_bitmap(x, y, ...) 实际写入
        // RAM (x+gap_x, y+gap_y)). 不同厂家屏幕需要微调, 见 config.h.
        esp_lcd_panel_invert_color(panel_, true);
        esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_set_gap(panel_, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y);
        ESP_LOGI(TAG, "Panel: invert=true swap_xy=%d mirror_x=%d mirror_y=%d offset=(%d,%d)",
                 (int)DISPLAY_SWAP_XY, (int)DISPLAY_MIRROR_X, (int)DISPLAY_MIRROR_Y,
                 (int)DISPLAY_OFFSET_X, (int)DISPLAY_OFFSET_Y);

        ESP_LOGI(TAG, "Turning display on");
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        // 播放一次性开机画面 (保留最后一帧, 此时屏幕已被 splash 占满)
        // 然后交给 LVGL 接管: 它会创建 canvas 把 splash 动画作为底层图像显示 + 弹窗在上面叠加.
        moss_splash::play_splash(panel_,
                                 moss_splash::emote_assets_bin,
                                 moss_splash::emote_assets_bin_size(),
                                 "start.eaf");

        display_ = new MossSpiLcdDisplay(panel_io_, panel_,
                                         DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                         DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
                                         DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y,
                                         DISPLAY_SWAP_XY);
        // MossSpiLcdDisplay 构造内部会:
        //   1) lv_init + lvgl_port + 创建 canvas (canvas 背景 = splash 循环画的 PSRAM framebuffer)
        //   2) 启 splash loop task (画到 bg_buf, 完成后置 dirty 标志)
        //   3) 注册 LVGL timer 把 dirty 同步给 LVGL invalidate
        // 4) 第一条 status 文字显示在 canvas 之上, sticky (永远不消失, 状态变化时仅换文字)
        display_->SetStatus(Lang::Strings::INITIALIZING);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        });

        volume_up_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_up_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(100);
            GetDisplay()->ShowNotification(Lang::Strings::MAX_VOLUME);
        });

        volume_down_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_down_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED);
        });
    }

public:
    BreadCompactWifi096LcdBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        InitializeI2c();
        InitializeSpi();
        InitializeSt7735Display();
        InitializeButtons();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            GPIO_NUM_NC,
            AUDIO_CODEC_ES8311_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        // 初始化背光亮度
        backlight.SetBrightness(75);
        return &backlight;
    }
};

DECLARE_BOARD(BreadCompactWifi096LcdBoard);