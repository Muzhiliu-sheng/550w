#pragma once

#include <driver/gpio.h>
#include <driver/ledc.h>
#include <freertos/FreeRTOS.h>

enum EyeMotorState {
    EYE_MOTOR_STATE_STOPPED,
    EYE_MOTOR_STATE_FORWARD,
    EYE_MOTOR_STATE_BACKWARD
};

class EyeMotorDevice {
private:
    static constexpr gpio_num_t INA_PIN = GPIO_NUM_8;   // 正转控制引脚
    static constexpr gpio_num_t INB_PIN = GPIO_NUM_9;   // 反转控制引脚
    
    static constexpr ledc_timer_t LEDC_TIMER = LEDC_TIMER_1;
    static constexpr ledc_mode_t LEDC_MODE = LEDC_LOW_SPEED_MODE;
    static constexpr ledc_channel_t LEDC_CHANNEL_A = LEDC_CHANNEL_0;
    static constexpr ledc_channel_t LEDC_CHANNEL_B = LEDC_CHANNEL_1;
    static constexpr ledc_timer_bit_t LEDC_DUTY_RES = LEDC_TIMER_8_BIT;
    static constexpr uint32_t LEDC_FREQUENCY = 1000;
    
    static constexpr uint32_t MAX_DUTY = (1 << LEDC_DUTY_RES) - 1; // 255
    
    EyeMotorState state_;
    
    void InitializeGpio();

public:
    EyeMotorDevice();
    ~EyeMotorDevice();
    
    // 禁用拷贝构造和赋值
    EyeMotorDevice(const EyeMotorDevice&) = delete;
    EyeMotorDevice& operator=(const EyeMotorDevice&) = delete;
    
    // 电机控制
    bool StartForward();    // 默认开启正转
    bool StartBackward();   // 反转
    bool Stop();            // 停止
    
    // 状态查询
    EyeMotorState GetState() const { return state_; }
    bool IsRunning() const { return state_ != EYE_MOTOR_STATE_STOPPED; }
    
    // 获取单例实例
    static EyeMotorDevice& GetInstance();
};
