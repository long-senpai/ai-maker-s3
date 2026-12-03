#pragma once
// Giao dien "mu robot" cho man 3.5" ST77922 (320x480 doc).
//  - Nen: anh mu robot (art/bg.bin), khi ngu doi sang art/bg_sleep.bin.
//  - Mat: eye_render.h ve cong len vung kinh (canvas 192x168), chia 2 nhan CPU.
//  - Duoi dau: cot song am (nghe/noi), 3 cham (suy nghi), the trang thai, 1 dong phu de.
//  - Trang tri: tia sang (vui), dau ! (ngac nhien), tim (yeu), Zzz (ngu).
//  - Cham man hinh: bat/tat tro chuyen.

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lvgl_port.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/idf_additions.h>
#include <lvgl.h>
#include <cmath>
#include <cstring>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>

#include "application.h"
#include "assets/lang_config.h"
#include "config.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "eye_render.h"

#define ROBOT_ART(name)                                                   \
    extern const uint8_t _binary_##name##_bin_start[] asm("_binary_" #name "_bin_start"); \
    extern const uint8_t _binary_##name##_bin_end[] asm("_binary_" #name "_bin_end");
ROBOT_ART(bg)
ROBOT_ART(bg_sleep)
ROBOT_ART(deco_heart)
ROBOT_ART(deco_sparkle)
ROBOT_ART(deco_exclaim)
ROBOT_ART(deco_zzz)

class RobotDisplay : public LcdDisplay {
public:
    RobotDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height)
        : LcdDisplay(panel_io, panel, width, height) {
        LvglInit();
    }

    void SetupUI() override {
        if (setup_ui_called_) return;
        LcdDisplay::SetupUI();
        auto* dark = LvglThemeManager::GetInstance().GetTheme("dark");
        if (dark != nullptr) LcdDisplay::SetTheme(dark);
        LcdDisplay::SetHideSubtitle(true);   // phu de dung label rieng
        BuildUi();
        StartTasks();
    }

    void SetTheme(Theme* theme) override {
        LcdDisplay::SetTheme(theme);
        DisplayLockGuard lock(this);
        RestyleBase();
    }

    bool SetEmotion(const char* emotion) override {
        if (emotion == nullptr) return false;
        std::lock_guard<std::mutex> l(mutex_);
        emotion_ = EmotionToMode(emotion);
        return true;
    }

    void SetStatus(const char* status) override {
        if (status == nullptr) return;
        Kind k = kOther;
        if (strcmp(status, Lang::Strings::LISTENING) == 0) k = kListen;
        else if (strcmp(status, Lang::Strings::SPEAKING) == 0) k = kSpeak;
        else if (strcmp(status, Lang::Strings::CONNECTING) == 0) k = kConnect;
        else if (strcmp(status, Lang::Strings::STANDBY) == 0) k = kStandby;
        {
            std::lock_guard<std::mutex> l(mutex_);
            if (k != kOther) {
                if (k != kind_) {
                    if (k == kListen) thinking_ = false;
                    if (k != kSpeak) emotion_ = -1;
                    idle_since_us_ = esp_timer_get_time();
                }
                kind_ = k;
            } else if (kind_ != kStandby) {
                kind_ = kOther;   // thong bao khac (kich hoat, cap nhat...): mat binh thuong
            }
        }
        // Thanh tren chi hien gio / thong bao; trang thai hoi thoai nam o the duoi dau
        if (k == kListen || k == kSpeak || k == kConnect) return;
        LcdDisplay::SetStatus(status);
    }

    void SetChatMessage(const char* role, const char* content) override {
        if (content == nullptr) return;
        {
            std::lock_guard<std::mutex> l(mutex_);
            if (role != nullptr && strcmp(role, "user") == 0 && content[0] != '\0' && kind_ == kListen)
                thinking_ = true;   // da nghe xong cau hoi, cho AI tra loi
        }
        DisplayLockGuard lock(this);
        if (subtitle_ == nullptr) return;
        bool user = role != nullptr && strcmp(role, "user") == 0;
        lv_obj_set_style_text_color(subtitle_, lv_color_hex(user ? 0x7FA8BC : 0xD8F6FF), 0);
        lv_label_set_text(subtitle_, content);
    }
    void ClearChatMessages() override {
        DisplayLockGuard lock(this);
        if (subtitle_ != nullptr) lv_label_set_text(subtitle_, "");
    }

    // ---- Bai hoc: dieu khien robot tu ben ngoai (goi tu task LVGL hoac task khac)
    // Ep bieu cam mat trong ms mili giay (mode = eyes::Mode)
    void SetMood(int mode, int ms) {
        std::lock_guard<std::mutex> l(mutex_);
        mood_mode_ = mode;
        mood_until_us_ = esp_timer_get_time() + int64_t(ms) * 1000;
    }
    // Che do bai hoc: robot dich len tren, an thanh trang thai/phu de, vung duoi danh cho bai hoc
    void SetLessonLayout(bool on) {
        DisplayLockGuard lock(this);
        lesson_ = on;
        y_off_ = on ? kLessonShift : 0;
        if (bg_img_ != nullptr) lv_obj_set_y(bg_img_, y_off_);
        if (canvas_ != nullptr) lv_obj_set_y(canvas_, kCanvasY + y_off_);
        for (lv_obj_t* o : {top_bar_, status_bar_, subtitle_, pill_, lesson_btn_}) {
            if (o != nullptr) Show(o, !on && o != pill_ && o != lesson_btn_);
        }
        std::lock_guard<std::mutex> l(mutex_);
        idle_since_us_ = esp_timer_get_time();
    }
    // Nut "Hoc tieng Anh" tren man hinh cho
    void OnLessonButton(std::function<void()> cb) { on_lesson_btn_ = std::move(cb); }

private:
    static constexpr const char* kTag = "RobotUI";
    static constexpr int kLessonShift = -64;
    static constexpr int kCanvasX = 64, kCanvasY = 120, kCanvasW = 192, kCanvasH = 168;
    static constexpr float kEyeX = 95, kEyeY = 69;            // tam 2 mat trong canvas (anh thuong)
    static constexpr float kSleepEyeX = 103, kSleepEyeY = 97; // anh ngu (dau guc xuong)
    static constexpr int kWaveY = 382, kPillY = 412, kSubY = 452;
    static constexpr int kBars = 17;
    static constexpr int kFrameMs = 33;
    static constexpr int64_t kSleepAfterUs = 120LL * 1000000;

    enum Kind { kStandby, kListen, kSpeak, kConnect, kOther };

    std::mutex mutex_;
    Kind kind_ = kOther;
    int emotion_ = -1;
    bool thinking_ = false;
    int64_t idle_since_us_ = 0;
    int mood_mode_ = -1;
    int64_t mood_until_us_ = 0;
    bool lesson_ = false;
    bool standby_ = false;
    int y_off_ = 0;
    lv_obj_t* lesson_btn_ = nullptr;
    std::function<void()> on_lesson_btn_;

    // UI
    lv_image_dsc_t bg_dsc_[2] = {}, deco_dsc_[4] = {};
    const uint16_t* bg_px_[2] = {};
    lv_obj_t* bg_img_ = nullptr;
    lv_obj_t* canvas_ = nullptr;
    lv_obj_t* deco_[4] = {};
    lv_obj_t* bars_[kBars] = {};
    lv_obj_t* dots_[3] = {};
    lv_obj_t* pill_ = nullptr;
    lv_obj_t* pill_label_ = nullptr;
    lv_obj_t* subtitle_ = nullptr;
    enum { kDecoHeart, kDecoSparkle, kDecoExclaim, kDecoZzz };

    // Ve mat
    uint16_t* crop_ = nullptr;     // vung nen duoi canvas
    uint16_t* back_ = nullptr;     // ve xong moi chep sang canvas
    uint16_t* canvas_buf_ = nullptr;
    eyes::Params frame_;
    eyes::Prep prep_;
    std::atomic<int> next_row_{0};
    float frame_cx_ = kEyeX, frame_cy_ = kEyeY;
    SemaphoreHandle_t half_go_ = nullptr, half_done_ = nullptr;
    int shown_bg_ = -1, shown_mode_ = -1;
    int64_t mode_since_us_ = 0, start_us_ = 0;
    float blink_ = 0, next_blink_ = 3, blink_t0_ = -1, gaze_ = 0, gaze_target_ = 0, next_gaze_ = 2;
    std::string pill_text_;
    int64_t stat_us_ = 0, stat_cost_ = 0, stat_render_ = 0;
    int stat_n_ = 0;

    // ---------------------------------------------------------------- LVGL / panel
    static void RounderCb(lv_event_t* e) {   // ST77922: vung ve phai thang hang 4 pixel
        lv_area_t* area = (lv_area_t*)lv_event_get_param(e);
        area->x1 = (area->x1 >> 2) << 2;
        area->x2 = ((area->x2 >> 2) << 2) + 3;
    }

    void LvglInit() {
        lv_init();
        lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
        port_cfg.task_priority = 1;
        port_cfg.task_affinity = 1;
        lvgl_port_init(&port_cfg);

        lvgl_port_display_cfg_t cfg = {};
        cfg.io_handle = panel_io_;
        cfg.panel_handle = panel_;
        cfg.buffer_size = static_cast<uint32_t>(DISPLAY_BUFFER_SIZE);
        cfg.double_buffer = false;   // RAM trong danh cho WiFi/TLS/wake word
        cfg.hres = static_cast<uint32_t>(DISPLAY_WIDTH);
        cfg.vres = static_cast<uint32_t>(DISPLAY_HEIGHT);
        cfg.monochrome = false;
        cfg.rotation.swap_xy = DISPLAY_SWAP_XY;
        cfg.rotation.mirror_x = DISPLAY_MIRROR_X;
        cfg.rotation.mirror_y = DISPLAY_MIRROR_Y;
        cfg.color_format = LV_COLOR_FORMAT_RGB565;
        cfg.flags.buff_dma = 1;
        cfg.flags.swap_bytes = 1;
        display_ = lvgl_port_add_disp(&cfg);
        if (display_ != nullptr) {
            lv_display_add_event_cb(display_, RounderCb, LV_EVENT_INVALIDATE_AREA, nullptr);
        }
    }

    // ---------------------------------------------------------------- art
    static void* CopyToPsram(const uint8_t* src, size_t n) {
        void* p = heap_caps_aligned_alloc(4, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p != nullptr) memcpy(p, src, n);
        return p;
    }

    bool LoadBg(int i, const uint8_t* start, const uint8_t* end) {
        const size_t n = size_t(width_) * height_ * 2;
        if (size_t(end - start) < n) return false;
        auto* px = static_cast<uint16_t*>(CopyToPsram(start, n));
        if (px == nullptr) return false;
        bg_px_[i] = px;
        lv_image_dsc_t& d = bg_dsc_[i];
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_RGB565;
        d.header.w = width_;
        d.header.h = height_;
        d.header.stride = width_ * 2;
        d.data_size = n;
        d.data = reinterpret_cast<const uint8_t*>(px);
        return true;
    }

    bool LoadDeco(int i, const uint8_t* start, const uint8_t* end) {
        if (end - start < 4) return false;
        uint16_t w = start[0] | (start[1] << 8), h = start[2] | (start[3] << 8);
        size_t n = size_t(w) * h * 4;
        if (size_t(end - start) < n + 4) return false;
        void* px = CopyToPsram(start + 4, n);
        if (px == nullptr) return false;
        lv_image_dsc_t& d = deco_dsc_[i];
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_ARGB8888;
        d.header.w = w;
        d.header.h = h;
        d.header.stride = w * 4;
        d.data_size = n;
        d.data = static_cast<const uint8_t*>(px);
        return true;
    }

    // ---------------------------------------------------------------- layout
    void RestyleBase() {
        lv_obj_t* scr = lv_screen_active();
        lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
        if (container_ != nullptr) {
            lv_obj_set_style_bg_color(container_, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(container_, LV_OPA_TRANSP, 0);
        }
        if (emoji_box_ != nullptr) lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        if (top_bar_ != nullptr) lv_obj_set_style_bg_opa(top_bar_, LV_OPA_TRANSP, 0);
        if (status_label_ != nullptr) lv_obj_set_style_text_color(status_label_, lv_color_white(), 0);
        // Ca man hinh nhan cham: bo co CLICKABLE cua cac lop phu
        for (lv_obj_t* o : {container_, top_bar_, status_bar_, bottom_bar_, emoji_box_}) {
            if (o != nullptr) lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
        }
    }

    lv_obj_t* MakeImage(lv_obj_t* parent, const lv_image_dsc_t* dsc) {
        lv_obj_t* img = lv_image_create(parent);
        lv_image_set_src(img, dsc);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        return img;
    }

    void BuildUi() {
        bool ok = LoadBg(0, _binary_bg_bin_start, _binary_bg_bin_end) &&
                  LoadBg(1, _binary_bg_sleep_bin_start, _binary_bg_sleep_bin_end) &&
                  LoadDeco(kDecoHeart, _binary_deco_heart_bin_start, _binary_deco_heart_bin_end) &&
                  LoadDeco(kDecoSparkle, _binary_deco_sparkle_bin_start, _binary_deco_sparkle_bin_end) &&
                  LoadDeco(kDecoExclaim, _binary_deco_exclaim_bin_start, _binary_deco_exclaim_bin_end) &&
                  LoadDeco(kDecoZzz, _binary_deco_zzz_bin_start, _binary_deco_zzz_bin_end);
        const size_t cbytes = size_t(kCanvasW) * kCanvasH * 2;
        crop_ = (uint16_t*)heap_caps_malloc(cbytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        back_ = (uint16_t*)heap_caps_malloc(cbytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        canvas_buf_ = (uint16_t*)heap_caps_malloc(cbytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!ok || crop_ == nullptr || back_ == nullptr || canvas_buf_ == nullptr) {
            ESP_LOGE(kTag, "art/buffer load failed");
            return;
        }

        DisplayLockGuard lock(this);
        RestyleBase();
        lv_obj_t* scr = lv_screen_active();
        const int base_index = container_ != nullptr ? lv_obj_get_index(container_) + 1 : 0;

        bg_img_ = MakeImage(scr, &bg_dsc_[0]);
        lv_obj_set_pos(bg_img_, 0, 0);
        lv_obj_move_to_index(bg_img_, base_index);

        canvas_ = lv_canvas_create(scr);
        lv_canvas_set_buffer(canvas_, canvas_buf_, kCanvasW, kCanvasH, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(canvas_, kCanvasX, kCanvasY);
        lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_move_to_index(canvas_, base_index + 1);
        SetBg(0);

        for (int i = 0; i < 4; i++) {
            deco_[i] = MakeImage(scr, &deco_dsc_[i]);
            lv_obj_add_flag(deco_[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_to_index(deco_[i], base_index + 2 + i);
        }

        // Cot song am
        for (int i = 0; i < kBars; i++) {
            lv_obj_t* b = lv_obj_create(scr);
            lv_obj_remove_style_all(b);
            lv_obj_set_style_bg_color(b, lv_color_hex(0x46E1FF), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(b, 2, 0);
            lv_obj_set_style_shadow_width(b, 8, 0);
            lv_obj_set_style_shadow_color(b, lv_color_hex(0x1FA8D8), 0);
            lv_obj_set_style_shadow_opa(b, LV_OPA_60, 0);
            lv_obj_set_size(b, 4, 4);
            lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
            bars_[i] = b;
        }
        // 3 cham suy nghi
        for (int i = 0; i < 3; i++) {
            lv_obj_t* d = lv_obj_create(scr);
            lv_obj_remove_style_all(d);
            lv_obj_set_style_bg_color(d, lv_color_hex(0x46E1FF), 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_size(d, 10, 10);
            lv_obj_set_pos(d, width_ / 2 - 25 + i * 20, kWaveY - 5);
            lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
            dots_[i] = d;
        }
        // The trang thai
        pill_ = lv_obj_create(scr);
        lv_obj_remove_style_all(pill_);
        lv_obj_set_size(pill_, LV_SIZE_CONTENT, 34);
        lv_obj_set_style_radius(pill_, 17, 0);
        lv_obj_set_style_bg_color(pill_, lv_color_hex(0x0A1620), 0);
        lv_obj_set_style_bg_opa(pill_, LV_OPA_80, 0);
        lv_obj_set_style_border_width(pill_, 1, 0);
        lv_obj_set_style_border_color(pill_, lv_color_hex(0x1C4658), 0);
        lv_obj_set_style_pad_hor(pill_, 18, 0);
        lv_obj_align(pill_, LV_ALIGN_TOP_MID, 0, kPillY);
        lv_obj_add_flag(pill_, LV_OBJ_FLAG_HIDDEN);
        pill_label_ = lv_label_create(pill_);
        lv_obj_set_style_text_color(pill_label_, lv_color_hex(0xDDF7FF), 0);
        lv_obj_center(pill_label_);
        // Phu de 1 dong chay chu
        subtitle_ = lv_label_create(scr);
        lv_obj_set_width(subtitle_, width_ - 32);
        lv_label_set_long_mode(subtitle_, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_align(subtitle_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(subtitle_, lv_color_hex(0xD8F6FF), 0);
        lv_label_set_text(subtitle_, "");
        lv_obj_align(subtitle_, LV_ALIGN_TOP_MID, 0, kSubY);

        // Thanh trang thai + thong bao nam tren cung
        if (top_bar_ != nullptr) lv_obj_move_foreground(top_bar_);
        if (status_bar_ != nullptr) lv_obj_move_foreground(status_bar_);
        if (low_battery_popup_ != nullptr) lv_obj_move_foreground(low_battery_popup_);

        // Nut vao bai hoc (chi hien khi robot ranh)
        lesson_btn_ = lv_obj_create(scr);
        lv_obj_remove_style_all(lesson_btn_);
        lv_obj_set_size(lesson_btn_, 172, 40);
        lv_obj_set_style_radius(lesson_btn_, 20, 0);
        lv_obj_set_style_bg_color(lesson_btn_, lv_color_hex(0x0E3A4C), 0);
        lv_obj_set_style_bg_opa(lesson_btn_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(lesson_btn_, 1, 0);
        lv_obj_set_style_border_color(lesson_btn_, lv_color_hex(0x46E1FF), 0);
        lv_obj_set_style_shadow_width(lesson_btn_, 14, 0);
        lv_obj_set_style_shadow_color(lesson_btn_, lv_color_hex(0x1FA8D8), 0);
        lv_obj_set_style_shadow_opa(lesson_btn_, LV_OPA_40, 0);
        lv_obj_align(lesson_btn_, LV_ALIGN_TOP_MID, 0, kPillY - 3);
        lv_obj_add_flag(lesson_btn_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t* lb = lv_label_create(lesson_btn_);
        lv_label_set_text(lb, "Học tiếng Anh");
        lv_obj_set_style_text_color(lb, lv_color_hex(0xDDF7FF), 0);
        lv_obj_center(lb);
        lv_obj_add_event_cb(lesson_btn_, [](lv_event_t* e) {
            auto* self = static_cast<RobotDisplay*>(lv_event_get_user_data(e));
            if (self->on_lesson_btn_) self->on_lesson_btn_();
        }, LV_EVENT_CLICKED, this);

        lv_obj_add_event_cb(scr, OnTap, LV_EVENT_CLICKED, this);
    }

    // Goi khi da giu khoa LVGL
    void SetBg(int i) {
        if (i == shown_bg_ || bg_px_[i] == nullptr) return;
        shown_bg_ = i;
        lv_image_set_src(bg_img_, &bg_dsc_[i]);
        for (int y = 0; y < kCanvasH; y++)
            memcpy(crop_ + y * kCanvasW, bg_px_[i] + (y + kCanvasY) * width_ + kCanvasX, kCanvasW * 2);
        memcpy(canvas_buf_, crop_, size_t(kCanvasW) * kCanvasH * 2);
        lv_obj_invalidate(canvas_);
    }

    static void OnTap(lv_event_t* e) {
        auto* self = static_cast<RobotDisplay*>(lv_event_get_user_data(e));
        if (self->lesson_) return;   // dang hoc: cham la thao tac bai hoc
        {
            std::lock_guard<std::mutex> l(self->mutex_);
            self->idle_since_us_ = esp_timer_get_time();   // danh thuc
        }
        Application::GetInstance().ToggleChatState();
    }

    static int EmotionToMode(const char* e) {
        static const struct { const char* name; int mode; } map[] = {
            {"happy", eyes::kHappy}, {"laughing", eyes::kHappy}, {"funny", eyes::kHappy},
            {"winking", eyes::kHappy}, {"cool", eyes::kHappy}, {"relaxed", eyes::kHappy},
            {"delicious", eyes::kHappy}, {"confident", eyes::kHappy}, {"silly", eyes::kHappy},
            {"loving", eyes::kLove}, {"kissy", eyes::kLove}, {"embarrassed", eyes::kLove},
            {"surprised", eyes::kSurprised}, {"shocked", eyes::kSurprised},
            {"sad", eyes::kSad}, {"crying", eyes::kSad},
            {"thinking", eyes::kThinking}, {"confused", eyes::kThinking}, {"angry", eyes::kThinking},
            {"sleepy", eyes::kSleep},
        };
        for (auto& m : map)
            if (strcmp(e, m.name) == 0) return m.mode;
        return -1;
    }

    // ---------------------------------------------------------------- frame loop
    void StartTasks() {
        if (canvas_ == nullptr) return;
        half_go_ = xSemaphoreCreateBinary();
        half_done_ = xSemaphoreCreateBinary();
        start_us_ = esp_timer_get_time();
        idle_since_us_ = start_us_;
        // Uu tien 0 (ngang IDLE): khong bao gio bo doi watchdog / am thanh / WiFi
        xTaskCreatePinnedToCoreWithCaps([](void* a) { static_cast<RobotDisplay*>(a)->HalfLoop(); },
                                        "eyes2", 4096, this, 0, nullptr, 0, MALLOC_CAP_SPIRAM);
        xTaskCreatePinnedToCoreWithCaps([](void* a) { static_cast<RobotDisplay*>(a)->FrameLoop(); },
                                        "eyes", 6144, this, 0, nullptr, 1, MALLOC_CAP_SPIRAM);
        ESP_LOGI(kTag, "Robot UI ready");
    }

    void HalfLoop() {
        while (true) {
            xSemaphoreTake(half_go_, portMAX_DELAY);
            RenderChunks();
            xSemaphoreGive(half_done_);
        }
    }

    // Ca 2 nhan lay tung cum hang cho toi khi het (nhan nao ranh lam nhieu hon)
    void RenderChunks() {
        constexpr int kChunk = 8;
        while (true) {
            int y = next_row_.fetch_add(kChunk);
            if (y >= kCanvasH) break;
            eyes::Render(crop_, back_, kCanvasW, kCanvasH, frame_, prep_, frame_cx_, frame_cy_, y,
                         std::min(y + kChunk, kCanvasH));
        }
    }

    void FrameLoop() {
        TickType_t last = xTaskGetTickCount();
        while (true) {
            Frame();
            if (xTaskGetTickCount() - last + pdMS_TO_TICKS(5) < pdMS_TO_TICKS(kFrameMs)) {
                vTaskDelayUntil(&last, pdMS_TO_TICKS(kFrameMs));
            } else {
                vTaskDelay(pdMS_TO_TICKS(5));
                last = xTaskGetTickCount();
            }
        }
    }

    float Rand() {
        static uint32_t s = 2463534242u;
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return (s >> 8) / 16777216.0f;
    }

    void Frame() {
        const int64_t now = esp_timer_get_time();
        const float t = (now - start_us_) / 1e6f;

        // Chon mode tu trang thai hoi thoai + cam xuc
        int mode;
        bool sleep_bg = false;
        const char* pill = nullptr;
        bool wave = false, dots = false;
        {
            std::lock_guard<std::mutex> l(mutex_);
            switch (kind_) {
            case kListen:
                if (thinking_) { mode = eyes::kThinking; pill = "Đang suy nghĩ ..."; dots = true; }
                else { mode = eyes::kListening; pill = "Đang nghe ..."; wave = true; }
                break;
            case kConnect:
                mode = eyes::kThinking; pill = "Đang kết nối ..."; dots = true;
                break;
            case kSpeak:
                mode = emotion_ >= 0 ? emotion_ : eyes::kSpeaking;
                pill = "Đang trả lời ..."; wave = true;
                break;
            case kStandby:
                sleep_bg = now - idle_since_us_ > kSleepAfterUs;
                mode = sleep_bg ? eyes::kSleep : eyes::kIdle;
                break;
            default:
                mode = eyes::kIdle;
                break;
            }
            if (lesson_) {   // dang hoc: khong ngu, khong the trang thai
                idle_since_us_ = now;
                sleep_bg = false;
                if (kind_ == kStandby) mode = eyes::kIdle;
            }
            if (now < mood_until_us_ && mood_mode_ >= 0) {
                mode = mood_mode_;
                sleep_bg = false;
            }
            standby_ = kind_ == kStandby;
        }
        if (mode != shown_mode_) { shown_mode_ = mode; mode_since_us_ = now; }

        // Chop mat + liec
        if (t >= next_blink_) { blink_t0_ = t; next_blink_ = t + 2.5f + Rand() * 3; }
        float bt = (t - blink_t0_) / 0.16f;
        blink_ = (bt >= 0 && bt < 1) ? 1 - fabsf(bt * 2 - 1) : 0;
        if (t >= next_gaze_) { gaze_target_ = Rand() < 0.4f ? 0 : (Rand() * 2 - 1) * 0.8f; next_gaze_ = t + 1.5f + Rand() * 2.5f; }
        gaze_ += (gaze_target_ - gaze_) * 0.15f;

        const float level = 0.55f + 0.45f * sinf(t * 3.1f) * sinf(t * 1.7f + 0.6f);
        frame_.mode = mode;
        frame_.t = t;
        frame_.since = (now - mode_since_us_) / 1e6f;
        frame_.level = (wave ? level : 0);
        frame_.blink = blink_;
        frame_.gaze = (mode == eyes::kIdle || mode == eyes::kSurprised || mode == eyes::kLove) ? gaze_ : 0;
        frame_cx_ = sleep_bg ? kSleepEyeX : kEyeX;
        frame_cy_ = sleep_bg ? kSleepEyeY : kEyeY;

        if (shown_bg_ != (sleep_bg ? 1 : 0)) {
            DisplayLockGuard lock(this);
            SetBg(sleep_bg ? 1 : 0);
        }

        eyes::Prepare(frame_, prep_);
        next_row_.store(0);
        xSemaphoreGive(half_go_);
        RenderChunks();
        xSemaphoreTake(half_done_, portMAX_DELAY);
        stat_render_ += esp_timer_get_time() - now;

        DisplayLockGuard lock(this);
        memcpy(canvas_buf_, back_, size_t(kCanvasW) * kCanvasH * 2);
        lv_obj_invalidate(canvas_);
        UpdateOverlays(mode, t, pill, wave, dots, level);

        stat_cost_ += esp_timer_get_time() - now;
        if (++stat_n_ >= 100) {
            ESP_LOGI(kTag, "%.1f fps, %lld ms/frame (ve mat %lld ms)", stat_n_ * 1e6f / (now - stat_us_),
                     stat_cost_ / stat_n_ / 1000, stat_render_ / stat_n_ / 1000);
            stat_us_ = now; stat_n_ = 0; stat_cost_ = 0; stat_render_ = 0;
        }
    }

    static void Show(lv_obj_t* o, bool show) {
        if (show == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
            if (show) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // Goi khi da giu khoa LVGL
    void UpdateOverlays(int mode, float t, const char* pill, bool wave, bool dots, float level) {
        // Trang tri: vi tri goc tren ben phai dau robot, nhun nhe
        const float bob = sinf(t * 3) * 3;
        Show(deco_[kDecoSparkle], mode == eyes::kHappy);
        Show(deco_[kDecoExclaim], mode == eyes::kSurprised);
        Show(deco_[kDecoHeart], mode == eyes::kLove);
        Show(deco_[kDecoZzz], mode == eyes::kSleep);
        if (mode == eyes::kHappy) lv_obj_set_pos(deco_[kDecoSparkle], 244, int(66 + bob) + y_off_);
        if (mode == eyes::kSurprised) lv_obj_set_pos(deco_[kDecoExclaim], 252, int(58 + bob * 0.5f) + y_off_);
        if (mode == eyes::kLove) lv_obj_set_pos(deco_[kDecoHeart], 246, int(62 + bob) + y_off_);
        if (mode == eyes::kSleep) {
            float z = fmodf(t * 0.5f, 1.0f);
            lv_obj_set_pos(deco_[kDecoZzz], int(216 + z * 6), int(70 - z * 14) + y_off_);
            lv_obj_set_style_image_opa(deco_[kDecoZzz], LV_OPA_COVER - lv_opa_t(z * z * 200), 0);
        }

        // Cot song am: cao o giua, thap hai ben
        for (int i = 0; i < kBars; i++) {
            Show(bars_[i], wave);
            if (!wave) continue;
            float c = 1 - fabsf(i - (kBars - 1) / 2.0f) / ((kBars - 1) / 2.0f);   // 0 mep .. 1 giua
            float env = 0.25f + 0.75f * c * c;
            float osc = 0.5f + 0.5f * sinf(t * (7 + (i % 5)) + i * 1.9f);
            int h = 4 + int(30 * env * osc * (0.4f + 0.6f * level));
            h &= ~1;
            lv_obj_set_size(bars_[i], 4, h);
            lv_obj_set_pos(bars_[i], width_ / 2 - (kBars * 7 - 3) / 2 + i * 7, kWaveY - h / 2);
        }
        // 3 cham chay
        for (int i = 0; i < 3; i++) {
            Show(dots_[i], dots);
            if (dots) {
                float k = 0.5f + 0.5f * sinf(t * 6 - i * 1.1f);
                lv_obj_set_style_bg_opa(dots_[i], lv_opa_t(70 + 185 * k), 0);
            }
        }
        // The trang thai / nut vao bai hoc
        Show(pill_, pill != nullptr && !lesson_);
        Show(lesson_btn_, pill == nullptr && standby_ && !lesson_ && mode != eyes::kSleep);
        if (pill != nullptr && pill_text_ != pill) {
            pill_text_ = pill;
            lv_label_set_text(pill_label_, pill);
        }
    }
};
