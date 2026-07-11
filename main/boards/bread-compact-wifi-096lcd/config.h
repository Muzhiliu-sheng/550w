#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_INPUT_REFERENCE    true

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_38
#define AUDIO_I2S_GPIO_WS GPIO_NUM_13
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_14
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_12
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_45

#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_1
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_2
#define AUDIO_CODEC_ES8311_ADDR  ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR  0x82

#define BUILTIN_LED_GPIO        GPIO_NUM_48
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_40
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_39

// SPI LCD 0.96寸彩屏引脚配置 (ST7789)
// MOSI - GPIO41
// SCK  - GPIO42
// CS   - GPIO47
// DC   - GPIO39
// RST  - GPIO40
// BL   - GPIO21 (背光控制)
#define DISPLAY_SPI_HOST           SPI2_HOST
#define DISPLAY_SPI_MOSI_PIN       GPIO_NUM_41
#define DISPLAY_SPI_SCK_PIN        GPIO_NUM_42
#define DISPLAY_SPI_CS_PIN         GPIO_NUM_47
#define DISPLAY_DC_PIN             GPIO_NUM_39
#define DISPLAY_RST_PIN            GPIO_NUM_40
#define DISPLAY_BL_PIN             GPIO_NUM_21

// 0.96寸彩屏分辨率 (ST7789 0.96寸)
#define DISPLAY_WIDTH   80
#define DISPLAY_HEIGHT  160

// splash 模式不应用 panel swap_xy / mirror, 这里宏保留用于参考.
// 这些宏通过 board.cc 控制 panel 的 MADCTL 寄存器, splash_player 数据层不做旋转,
// 仅把 80x80 EAF 帧垂直拉伸 (每行复制 2 次) 填到 80x160 panel.
// 推荐先用 config.h 中的 DISPLAY_SWAP_XY/MIRROR_X/MIRROR_Y 调试屏幕方向.
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_SWAP_XY false

// ST7789 RGB/BGR 顺序: 大多数 0.96寸 ST7789 module 是 BGR. 若红色显示成蓝色, 改成 RGB.
#ifndef DISPLAY_RGB_ORDER
#define DISPLAY_RGB_ORDER  LCD_RGB_ELEMENT_ORDER_BGR
#endif

// 0.96寸 ST7789 panel GRAM 是 132x162, 有效显示区域起点因厂家而异:
//   colstart = 24 / 26 / 40 / 52 都是常见值
//   rowstart = 0 / 1 / 2 都是常见值
// 这两个值告诉 splash_player 在画之前把 panel 的 draw_bitmap 起点平移
// (panel driver 内部会在 CASET/RASET 加 gap).
//
// 这里给一个推荐默认值 (40, 0) 对应较常见的 0.96寸 ST7789 竖屏 80x160 module
// (GRAM 132, 132-80=52 但实际有效 colstart 因 module 而异, 40 是常见中间值).
// 如果发现屏幕左侧/上侧有几像素花屏/未铺满, 调大这两个值;
// 如果右侧/下侧没铺满, 调小.
// 常见候选: 24, 26, 40, 52.
#define DISPLAY_OFFSET_X_DEFAULT  40
#define DISPLAY_OFFSET_Y_DEFAULT  0

// 若需要微调 colstart/rowstart, 直接覆盖下列宏即可.
#ifndef DISPLAY_OFFSET_X
#define DISPLAY_OFFSET_X  DISPLAY_OFFSET_X_DEFAULT
#endif
#ifndef DISPLAY_OFFSET_Y
#define DISPLAY_OFFSET_Y  DISPLAY_OFFSET_Y_DEFAULT
#endif

#define DISPLAY_BACKLIGHT_PIN     GPIO_NUM_21
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false


#endif // _BOARD_CONFIG_H_
