#pragma once

#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>

class ShiftRegister74HC595;

class LampPanelDevice {
private:
    // 共用流水灯的同一颗 74HC595，所以 SER/RCK/SCK 引脚必须一致
    static constexpr gpio_num_t SER_PIN  = GPIO_NUM_3;
    static constexpr gpio_num_t RCK_PIN  = GPIO_NUM_4;
    static constexpr gpio_num_t SCK_PIN  = GPIO_NUM_5;

    // 三颗灯在 74HC595 上的输出位
    static constexpr uint8_t PANEL_LED_1_BIT = 5;
    static constexpr uint8_t PANEL_LED_2_BIT = 6;
    static constexpr uint8_t BOTTOM_LED_BIT  = 7;

    bool panel_led_1_on_;
    bool panel_led_2_on_;
    bool bottom_led_on_;
    ShiftRegister74HC595* shift_register_;

    void InitializeShiftRegister();
    void ApplyOutputs();

public:
    LampPanelDevice();
    ~LampPanelDevice();

    // 禁用拷贝构造和赋值
    LampPanelDevice(const LampPanelDevice&) = delete;
    LampPanelDevice& operator=(const LampPanelDevice&) = delete;

    // 三盏灯全部熄灭
    bool TurnOffAll();

    // 仅亮两盏前面板灯（面板灯1 + 面板灯2）
    bool TurnOnPanelLeds();
    // 仅熄灭两盏前面板灯
    bool TurnOffPanelLeds();

    // 仅亮底灯
    bool TurnOnBottomLed();
    // 仅熄灭底灯
    bool TurnOffBottomLed();

    // 三盏灯全部点亮
    bool TurnOnAll();

    // 状态查询
    bool IsPanelLed1On()    const { return panel_led_1_on_; }
    bool IsPanelLed2On()    const { return panel_led_2_on_; }
    bool IsBottomLedOn()    const { return bottom_led_on_; }
    bool IsAnyLedOn()       const { return panel_led_1_on_ || panel_led_2_on_ || bottom_led_on_; }

    // 获取单例实例
    static LampPanelDevice& GetInstance();
};
