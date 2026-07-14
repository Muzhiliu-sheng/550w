#ifndef MOSS_DIALOG_H
#define MOSS_DIALOG_H

#include <lvgl.h>
#include <esp_timer.h>
#include <cstdint>

// 终端风弹窗 (retro CRT 风格)
//
// 设计目标: 160x80 ST7735S 屏幕. 没有卡片 / 没有装饰 / 没有遮罩.
// 弹窗就是几行琥珀色字符直接画在屏幕底层 (splash loop 在我们 Hide 后继续画).
//
// 布局 (160x80):
//   ┌────────────────────────────────────────┐
//   │                                        │  <- 上方留 6px
//   │  > 正在初始化...                       │  <- title 行 (12px, 琥珀色)
//   │  > INITIALIZING                        │  <- body 行 (12px, 灰色, 装饰) 可省
//   │                                        │
//   │  ────                                  │  <- 1px 琥珀色下划线, 全宽 152 (居中)
//   │                                        │
//   │  系统就绪后此弹窗自动消失                │  <- 额外 body 行 (可选, 默认空)
//   └────────────────────────────────────────┘
//
// 视觉:
//   - 屏幕背景完全透明, 让 splash loop 画的内容作为底色
//   - 文字色 #FFB000 (琥珀), 副文字色 #B07000 (暗琥珀)
//   - 字体 LV_FONT_DEFAULT, 居中对齐
//   - 行间距 2px

class MossDialog {
public:
    enum class Type : uint8_t {
        Info = 0,    // 文字色 #FFB000
        Warning,     // 文字色 #FFB000 + 加下划线 (与 Info 一致, 终端风只一个色)
        Alert,       // 文字色 #FF3030 (红)
        Success,     // 文字色 #4CD37D (绿)
        TypeMax,
    };

    MossDialog();
    ~MossDialog();

    MossDialog(const MossDialog&) = delete;
    MossDialog& operator=(const MossDialog&) = delete;

    // 显示弹窗. 同一时刻仅一个弹窗: 调用即替换现有内容.
    // duration_ms <= 0 表示不自动消失, 直到下一次 Show* 或 Hide().
    void Show(Type type, const char* title, const char* body, int duration_ms = 3000);
    void Hide();

    bool IsVisible() const { return overlay_ != nullptr; }

    // 颜色常量 (供外部 code 复用).
    static lv_color_t ColorAmber();       // #FFB000 - 主文字
    static lv_color_t ColorAmberDim();    // #B07000 - 副文字
    static lv_color_t ColorRed();         // #FF3030 - Alert
    static lv_color_t ColorGreen();       // #4CD37D - Success

private:
    static void AutoHideCb(void* arg);
    void RebuildUi();

    lv_obj_t* overlay_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* body_label_ = nullptr;
    lv_obj_t* sub_label_ = nullptr;
    lv_obj_t* underline_ = nullptr;
    esp_timer_handle_t auto_hide_timer_ = nullptr;
    Type current_type_ = Type::Info;
};

#endif  // MOSS_DIALOG_H