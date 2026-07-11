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

// splash 模式下面这几个宏由 board.cc 的 panel API 直接控制面板的 MADCTL 寄存器:
//   DISPLAY_SWAP_XY: 是否 swap_xy (MADCTL bit3, 0x10) + RGB/BGR (bit3 也管控 RGB/BGR 的 endian, 与 swap_xy 联动)
//   DISPLAY_MIRROR_X: 是否水平镜像 (MADCTL bit5, 0x20)
//   DISPLAY_MIRROR_Y: 是否垂直镜像 (MADCTL bit6, 0x80)
//
// splash_player.cc 当前只做 Y 方向 2x 拉伸 (src 80x80 拉伸到 80x160), 不做任何旋转/镜像.
// 所有旋转/镜像都通过 panel API 控制.
//
// 调试矩阵 (按用户描述"向右旋转 90度 + 镜像方向对"目标给的候选):
//   配置 1: (swap=false, mirror_x=false, mirror_y=false) MADCTL=0x00   原图原方向
//   配置 2: (swap=false, mirror_x=true,  mirror_y=false) MADCTL=0x20   仅水平镜像
//   配置 3: (swap=false, mirror_x=false, mirror_y=true)  MADCTL=0x80   仅垂直镜像
//   配置 4: (swap=false, mirror_x=true,  mirror_y=true)  MADCTL=0xA0   水平 + 垂直镜像 = 180 度
//   配置 5: (swap=true,  mirror_x=true,  mirror_y=false) MADCTL=0x30   顺时针 90度 (右旋 90度)
//   配置 6: (swap=true,  mirror_x=false, mirror_y=true)  MADCTL=0x90   逆时针 90度 (左旋 90度)
//   配置 7: (swap=true,  mirror_x=true,  mirror_y=true)  MADCTL=0xB0   顺时针 90度 + 水平+垂直 = 270 度
//   配置 8: (swap=true,  mirror_x=false, mirror_y=false) MADCTL=0x10   逆时针 90度 + 水平镜像
//
// 默认配置 5 (顺时针 90度 = 右旋 90度), 是用户期望的方向.
// 若仍然颠倒, 按顺时针旋转/镜像规则微调.
#define DISPLAY_SWAP_XY   true
#define DISPLAY_MIRROR_X  true
#define DISPLAY_MIRROR_Y  false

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
// 这里给一组 (X, Y) 偏移默认值用于在 panel RAM 中对齐屏幕可视区.
// 0.96 寸 ST7789 panel 物理 GRAM 是 132x162, 屏幕可视区起点 (colstart, rowstart)
// 由 module 硬件决定, 常见值:
//   colstart 常见值: 24 / 26 / 40 / 52
//   rowstart 常见值: 0 / 1 / 2
// 通过 esp_lcd_panel_set_gap 设置这两个值, panel driver 内部会把 CASET/RASET
// 起点加上这个偏移 (draw_bitmap(x, y, ...) 实际写入 RAM (x+gap_x, y+gap_y)).
//
// 偏移方向:
//   - 增大 OFFSET_X: 画面向左偏 (屏幕右边没铺满)
//   - 减小 OFFSET_X: 画面向右偏 (屏幕左边没铺满)
//   - 增大 OFFSET_Y: 画面向上偏 (屏幕底部没铺满)
//   - 减小 OFFSET_Y: 画面向下偏 (屏幕顶部没铺满)
//
// 默认值 (26, 0) 是常见的中间候选. 若发现任何方向有偏, 按上述规则微调.
#define DISPLAY_OFFSET_X_DEFAULT  26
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
