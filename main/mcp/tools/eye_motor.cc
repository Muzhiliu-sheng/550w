#include "mcp_tools.h"
#include "device/eye_motor.h"
#include <esp_log.h>

#define TAG "EyeMotorTool"

namespace mcp_tools {

class EyeMotorTool : public McpTool {
private:
    EyeMotorDevice& eye_motor_device_;

public:
    static EyeMotorTool& GetInstance() {
        static EyeMotorTool instance;
        return instance;
    }
    EyeMotorTool() : McpTool("self.eye_motor.control", "控制eye_motor电机驱动模块，用于驱动电机正转、反转和停止"),
                    eye_motor_device_(EyeMotorDevice::GetInstance()) {
    }
    void Register() override;
};



void EyeMotorTool::Register() {
    McpServer::GetInstance().AddTool(
        name(),
        "EyeMotor电机驱动控制工具\n"
        "硬件说明：使用GPIO8(INA)和GPIO9(INB)控制L9110S双路H桥电机驱动芯片\n"
        "使用说明：\n"
        "- action='start_forward'：默认开启电机正转（每次启动时调用）\n"
        "- action='start_backward'：启动电机反转\n"
        "- action='stop'：停止电机转动\n"
        "- action='get_status'：获取电机当前状态信息\n"
        ,
        PropertyList({
            Property("action", kPropertyTypeString)
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            auto action = properties["action"].value<std::string>();
            if (action == "start_forward") {
                if (eye_motor_device_.StartForward()) {
                    return "电机已正转";
                } else {
                    return "启动电机正转失败";
                }
            } else if (action == "start_backward") {
                if (eye_motor_device_.StartBackward()) {
                    return "电机已反转";
                } else {
                    return "启动电机反转失败";
                }
            } else if (action == "stop") {
                if (eye_motor_device_.Stop()) {
                    return "电机已停止";
                } else {
                    return "停止电机失败";
                }
            } else if (action == "get_status") {
                std::string status = "EyeMotor电机状态:\n";
                status += "GPIO: INA=GPIO8, INB=GPIO9\n";
                status += "运行状态: " + std::string(eye_motor_device_.IsRunning() ? "运行中" : "已停止") + "\n";
                auto state = eye_motor_device_.GetState();
                if (state == EYE_MOTOR_STATE_FORWARD) {
                    status += "转动方向: 正转\n";
                } else if (state == EYE_MOTOR_STATE_BACKWARD) {
                    status += "转动方向: 反转\n";
                } else {
                    status += "转动方向: 静止\n";
                }
                return status;
            } else {    
                return "未知动作: " + action + "\n支持的动作: start_forward, start_backward, stop, get_status";
            }
        }
    );
}

} // namespace mcp_tools

static auto& g_eye_motor_tool_instance = mcp_tools::EyeMotorTool::GetInstance();
DECLARE_MCP_TOOL_INSTANCE(g_eye_motor_tool_instance);
