#include "moss_dialog.h"

#include <cstring>
#include <esp_log.h>

#define TAG "MossDialog"

lv_color_t MossDialog::ColorAmber()    { return lv_color_hex(0xFFB000); }
lv_color_t MossDialog::ColorAmberDim() { return lv_color_hex(0xB07000); }
lv_color_t MossDialog::ColorRed()      { return lv_color_hex(0xFF3030); }
lv_color_t MossDialog::ColorGreen()    { return lv_color_hex(0x4CD37D); }

MossDialog::MossDialog() {
    esp_timer_create_args_t timer_args = {
        .callback = &MossDialog::AutoHideCb,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "moss_dialog_timer",
        .skip_unhandled_events = false,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &auto_hide_timer_));
}

MossDialog::~MossDialog() {
    if (auto_hide_timer_ != nullptr) {
        esp_timer_stop(auto_hide_timer_);
        esp_timer_delete(auto_hide_timer_);
    }
    if (overlay_ != nullptr) {
        lv_obj_delete(overlay_);
        overlay_ = nullptr;
    }
}

void MossDialog::RebuildUi() {
    if (overlay_ != nullptr) {
        lv_obj_delete(overlay_);
        overlay_ = nullptr;
        title_label_ = nullptr;
        body_label_ = nullptr;
        sub_label_ = nullptr;
        underline_ = nullptr;
    }

    lv_obj_t* screen = lv_screen_active();

    // overlay: 透明容器, 不画任何背景 (让 splash 动画作为底色)
    overlay_ = lv_obj_create(screen);
    lv_obj_set_size(overlay_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(overlay_, 0, 0);
    lv_obj_set_style_bg_opa(overlay_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(overlay_, 0, 0);
    lv_obj_set_style_pad_all(overlay_, 0, 0);
    lv_obj_clear_flag(overlay_, LV_OBJ_FLAG_SCROLLABLE);

    // 下划线: 152 x 1, 居中在 y=46 (屏幕中部偏下, 给标题/正文让出上半部)
    underline_ = lv_obj_create(overlay_);
    lv_obj_set_size(underline_, 152, 1);
    lv_obj_align(underline_, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_style_bg_color(underline_, ColorAmber(), 0);
    lv_obj_set_style_bg_opa(underline_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(underline_, 0, 0);
    lv_obj_set_style_pad_all(underline_, 0, 0);
    lv_obj_clear_flag(underline_, LV_OBJ_FLAG_SCROLLABLE);

    // 主标题行: 屏幕正中 (y=-8), 居中对齐, 12px 琥珀色
    title_label_ = lv_label_create(overlay_);
    lv_label_set_text(title_label_, "");
    lv_obj_set_width(title_label_, LV_PCT(95));
    lv_obj_set_style_text_color(title_label_, ColorAmber(), 0);
    lv_obj_set_style_text_align(title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(title_label_, LV_FONT_DEFAULT, 0);
    lv_obj_align(title_label_, LV_ALIGN_CENTER, 0, -8);
    lv_label_set_long_mode(title_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);

    // 副标题行: y=8 (下划线下方), 居中, 11px 暗琥珀
    sub_label_ = lv_label_create(overlay_);
    lv_label_set_text(sub_label_, "");
    lv_obj_set_width(sub_label_, LV_PCT(95));
    lv_obj_set_style_text_color(sub_label_, ColorAmberDim(), 0);
    lv_obj_set_style_text_align(sub_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(sub_label_, LV_FONT_DEFAULT, 0);
    lv_obj_align(sub_label_, LV_ALIGN_CENTER, 0, 22);

    // body 行 (原本用作长内容, 终端风里复用为第三行可选)
    body_label_ = lv_label_create(overlay_);
    lv_label_set_text(body_label_, "");
    lv_obj_set_width(body_label_, LV_PCT(95));
    lv_obj_set_style_text_color(body_label_, ColorAmberDim(), 0);
    lv_obj_set_style_text_align(body_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(body_label_, LV_FONT_DEFAULT, 0);
    lv_obj_align(body_label_, LV_ALIGN_CENTER, 0, 36);
}

void MossDialog::Show(Type type, const char* title, const char* body, int duration_ms) {
    if (overlay_ == nullptr) {
        RebuildUi();
    }

    current_type_ = type;

    lv_color_t main_color = ColorAmber();
    lv_color_t sub_color  = ColorAmberDim();
    switch (type) {
        case Type::Info:
            main_color = ColorAmber();
            sub_color  = ColorAmberDim();
            break;
        case Type::Warning:
            main_color = ColorAmber();
            sub_color  = ColorAmberDim();
            break;
        case Type::Alert:
            main_color = ColorRed();
            sub_color  = ColorRed();
            break;
        case Type::Success:
            main_color = ColorGreen();
            sub_color  = ColorGreen();
            break;
        default:
            main_color = ColorAmber();
            sub_color  = ColorAmberDim();
            break;
    }

    lv_obj_set_style_text_color(title_label_, main_color, 0);
    lv_obj_set_style_bg_color(underline_, main_color, 0);
    lv_obj_set_style_text_color(sub_label_, sub_color, 0);
    lv_obj_set_style_text_color(body_label_, sub_color, 0);

    // 标题是主文案 (Lang::Strings 文本)
    lv_label_set_text(title_label_, title != nullptr ? title : "");

    // body 留作副标题 (终端风下可空); 如果非空, 显示在 sub_label
    if (body != nullptr && body[0] != '\0' && (body != title)) {
        lv_label_set_text(sub_label_, body);
        lv_obj_clear_flag(sub_label_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(sub_label_, "");
        lv_obj_add_flag(sub_label_, LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(body_label_, "");

    esp_timer_stop(auto_hide_timer_);
    if (duration_ms > 0) {
        ESP_ERROR_CHECK(esp_timer_start_once(auto_hide_timer_, duration_ms * 1000));
    }

    ESP_LOGD(TAG, "Show type=%d title='%s' dur=%d", (int)type, title ? title : "", duration_ms);
}

void MossDialog::Hide() {
    if (overlay_ == nullptr) {
        return;
    }
    esp_timer_stop(auto_hide_timer_);
    // 直接删除 + 清空指针 (避免 fade 回调里的 double-delete)
    lv_obj_delete(overlay_);
    overlay_ = nullptr;
    title_label_ = nullptr;
    body_label_ = nullptr;
    sub_label_ = nullptr;
    underline_ = nullptr;
}

void MossDialog::AutoHideCb(void* arg) {
    // ESP_TIMER_TASK 不能直接调 LVGL. 只置标志, MossSpiLcdDisplay 在 LVGL 锁内处理.
    MossDialog* self = static_cast<MossDialog*>(arg);
    if (self == nullptr) {
        return;
    }
    esp_timer_stop(self->auto_hide_timer_);
}