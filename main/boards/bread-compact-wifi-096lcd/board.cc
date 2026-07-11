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

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_io_spi.h>
#include <esp_lcd_panel_st7789.h>
#include <driver/spi_common.h>
#include <driver/i2c_master.h>
#include <wifi_station.h>

#define TAG "BreadCompactWifi096LcdBoard"


// ---------------------------------------------------------------------------
// ST7789 vendor init 序列
//
// ESP-IDF 自带的 esp_lcd_panel_st7789.c 只发 SLPOUT + MADCTL + COLMOD + RAMCTRL,
// 不包含 power control / gamma 校正. 0.96 寸 ST7789 module (GFX ST7789v2 driver
// 兼容) 在这些序列缺失时会出现:
//   - 整体偏白 (默认 SLPOUT 后底色偏浅)
//   - 灰阶断层 / 偏蓝紫 (没有 PVGAM/NVGAM)
//   - 启动后残影 (power sequence 异常)
//
// 下面这组参数与 Adafruit / Waveshare / 中景园 0.96寸 80x160 ST7789 module
// 的出厂默认一致 (GAMMA = G2.2, power control A = 0xA4A1).
// ---------------------------------------------------------------------------
static const uint8_t ST7789_PVGAM_14[14] = {
    0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F,
    0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23
};
static const uint8_t ST7789_NVGAM_14[14] = {
    0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2B, 0x3F,
    0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23
};

static void send_st7789_vendor_init(esp_lcd_panel_io_handle_t io) {
    const uint8_t pwctrl_a[] = { 0xA4, 0xA1 };  // Power control A
    const uint8_t pwctrl_b[] = { 0x84, 0x12 };  // Power control B
    const uint8_t pwctrl_c[] = { 0x02 };        // Power control C
    esp_lcd_panel_io_tx_param(io, 0xCB, pwctrl_a, sizeof(pwctrl_a));
    esp_lcd_panel_io_tx_param(io, 0xCF, pwctrl_b, sizeof(pwctrl_b));
    esp_lcd_panel_io_tx_param(io, 0xED, pwctrl_c, sizeof(pwctrl_c));

    const uint8_t dtca[] = { 0x97, 0x10, 0x80 };  // Driver timing control A
    const uint8_t dtcb[] = { 0x8A, 0x01, 0x00 };  // Driver timing control B
    esp_lcd_panel_io_tx_param(io, 0xE8, dtca, sizeof(dtca));
    esp_lcd_panel_io_tx_param(io, 0xEA, dtcb, sizeof(dtcb));

    const uint8_t pwrseq[] = { 0x00, 0x13, 0x1B, 0x33 };  // Power on/off sequence
    esp_lcd_panel_io_tx_param(io, 0xD0, pwrseq, sizeof(pwrseq));

    esp_lcd_panel_io_tx_param(io, 0xE0, ST7789_PVGAM_14, sizeof(ST7789_PVGAM_14));
    esp_lcd_panel_io_tx_param(io, 0xE1, ST7789_NVGAM_14, sizeof(ST7789_NVGAM_14));

    ESP_LOGI(TAG, "ST7789 vendor init (gamma/power) sent");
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

    void InitializeSt7789Display() {
        ESP_LOGI(TAG, "Install ST7789 LCD panel IO");

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 3;  // ST7789 通常使用 SPI 模式 3
        io_config.pclk_hz = 40 * 1000 * 1000;  // 40 MHz
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(DISPLAY_SPI_HOST, &io_config, &panel_io_));

        ESP_LOGI(TAG, "Install ST7789 LCD panel driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        // 0.96 寸 ST7789 module 通常是 BGR 顺序, 若红色显示成蓝色改成 RGB.
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io_, &panel_config, &panel_));

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));

        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize LCD panel");
            display_ = new NoDisplay();
            return;
        }

        // ESP-IDF 默认 init 不发 vendor-specific 序列 (power / gamma), 这里补齐.
        send_st7789_vendor_init(panel_io_);

        // 0.96 寸 80x160 panel 物理 GRAM 是 132x162, 有效显示窗口起点因厂家而异.
        // 通过 esp_lcd_panel_set_gap 设置 x_gap/y_gap, panel driver 内部会把
        // CASET/RASET 起点加上这个偏移 (draw_bitmap(x, y, ...) 实际写入
        // RAM (x+x_gap, y+y_gap)).
        // DISPLAY_OFFSET_X/Y 默认 (40, 0); 不同厂家屏幕需要微调, 见 config.h.
        //
        // ST7789 0.96 寸默认 INVOFF (白底色差), 需要 invon 才能正常显示.
        // 屏幕方向: 整体方向通过 swap_xy + mirror 控制, splash_player 数据层
        //           做了逆时针 90 度旋转 + Y 方向 2x 拉伸.
        // 当前配置 splash 后用 NoDisplay, panel 方向不会被 SpiLcdDisplay 再次修改.
        esp_lcd_panel_invert_color(panel_, true);
        esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_set_gap(panel_, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y);
        ESP_LOGI(TAG, "Panel: invert=true swap_xy=%d mirror_x=%d mirror_y=%d offset=(%d,%d)",
                 (int)DISPLAY_SWAP_XY, (int)DISPLAY_MIRROR_X, (int)DISPLAY_MIRROR_Y,
                 (int)DISPLAY_OFFSET_X, (int)DISPLAY_OFFSET_Y);

        ESP_LOGI(TAG, "Turning display on");
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        // 播放启动画面 (从嵌入的 emote-assets.bin 中加载 EAF 动画, 播放一次后黑屏)
        moss_splash::play_splash(panel_, "start.eaf");

        // 不创建 SpiLcdDisplay (避免 LVGL 默认启动界面覆盖启动画面)
        display_ = new NoDisplay();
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
        InitializeSt7789Display();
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