#include "eye_motor.h"
#include <esp_log.h>

#define TAG "EyeMotorDevice"

EyeMotorDevice::EyeMotorDevice() : state_(EYE_MOTOR_STATE_STOPPED) {
    InitializeGpio();
}

EyeMotorDevice::~EyeMotorDevice() {
    Stop();
    vTaskDelay(pdMS_TO_TICKS(50));
}

void EyeMotorDevice::InitializeGpio() {
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << INA_PIN) | (1ULL << INB_PIN);
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io_conf);
    
    // 初始化时确保电机停止
    gpio_set_level(INA_PIN, 0);
    gpio_set_level(INB_PIN, 0);
    
    // 配置LEDC定时器
    ledc_timer_config_t ledc_timer = {};
    ledc_timer.speed_mode = LEDC_MODE;
    ledc_timer.timer_num = LEDC_TIMER;
    ledc_timer.duty_resolution = LEDC_DUTY_RES;
    ledc_timer.freq_hz = LEDC_FREQUENCY;
    ledc_timer.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));
    
    // 配置INA为PWM输出
    ledc_channel_config_t ledc_channel_a = {};
    ledc_channel_a.gpio_num = INA_PIN;
    ledc_channel_a.speed_mode = LEDC_MODE;
    ledc_channel_a.channel = LEDC_CHANNEL_A;
    ledc_channel_a.timer_sel = LEDC_TIMER;
    ledc_channel_a.duty = 0;
    ledc_channel_a.hpoint = 0;
    ESP_ERROR_CHECK(ledc_channel_config(&ledc_channel_a));
    
    // 配置INB为PWM输出
    ledc_channel_config_t ledc_channel_b = {};
    ledc_channel_b.gpio_num = INB_PIN;
    ledc_channel_b.speed_mode = LEDC_MODE;
    ledc_channel_b.channel = LEDC_CHANNEL_B;
    ledc_channel_b.timer_sel = LEDC_TIMER;
    ledc_channel_b.duty = 0;
    ledc_channel_b.hpoint = 0;
    ESP_ERROR_CHECK(ledc_channel_config(&ledc_channel_b));
    
    ESP_LOGI(TAG, "EyeMotor电机驱动初始化完成, INA=GPIO8, INB=GPIO9");
}

bool EyeMotorDevice::StartForward() {
    if (state_ == EYE_MOTOR_STATE_FORWARD) {
        return true;
    }
    
    // 如果正在反转，先停止
    if (state_ == EYE_MOTOR_STATE_BACKWARD) {
        ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_B, 0);
        ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_B);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    
    // 正转：INA输出PWM，INB低电平
    uint32_t duty = MAX_DUTY;
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_A, duty);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_A);
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_B, 0);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_B);
    
    state_ = EYE_MOTOR_STATE_FORWARD;
    ESP_LOGI(TAG, "电机正转启动");
    return true;
}

bool EyeMotorDevice::StartBackward() {
    if (state_ == EYE_MOTOR_STATE_BACKWARD) {
        return true;
    }
    
    // 如果正在正转，先停止
    if (state_ == EYE_MOTOR_STATE_FORWARD) {
        ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_A, 0);
        ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_A);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    
    // 反转：INB输出PWM，INA低电平
    uint32_t duty = MAX_DUTY;
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_A, 0);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_A);
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_B, duty);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_B);
    
    state_ = EYE_MOTOR_STATE_BACKWARD;
    ESP_LOGI(TAG, "电机反转启动");
    return true;
}

bool EyeMotorDevice::Stop() {
    if (state_ == EYE_MOTOR_STATE_STOPPED) {
        return true;
    }
    
    // 停止PWM输出
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_A, 0);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_A);
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_B, 0);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_B);
    
    // 确保GPIO也拉低
    gpio_set_level(INA_PIN, 0);
    gpio_set_level(INB_PIN, 0);
    
    state_ = EYE_MOTOR_STATE_STOPPED;
    ESP_LOGI(TAG, "电机已停止");
    return true;
}

EyeMotorDevice& EyeMotorDevice::GetInstance() {
    static EyeMotorDevice instance;
    return instance;
}
