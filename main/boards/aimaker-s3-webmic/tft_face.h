#pragma once
// Kit AI Maker S3: man mau TFT 1.8" ST7735 (dung khi khong co OLED hoac chon "tft" trong cai dat "disp").
// Cung API voi FaceDisplay (board goi y het), cung cai dat NVS "face", cung bo ve mat (face_renderer):
// mat ve 1 bit o 80x64, phong 2x len 160x128, to mau + glow, trong task rieng (stack PSRAM).
// Them: thong tin (ShowInfo) va ma QR (ShowQr) ve bang LVGL de len mat.

#include <esp_heap_caps.h>
#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "application.h"
#include "board.h"
#include "backlight.h"
#include "config.h"
#include "display/lcd_display.h"
#include "face_ui.h"
#include "face_renderer.h"
#include "settings.h"
#include <src/libs/qrcode/qrcodegen.h>

class TftFace : public SpiLcdDisplay, public FaceUi {
public:
    using Config = FaceConfig;

    TftFace(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel, int w, int h, int ox, int oy, bool mx,
            bool my, bool swap)
        : SpiLcdDisplay(io, panel, w, h, ox, oy, mx, my, swap), panel_handle_(panel), mirror_x_(mx), mirror_y_(my),
          kCw(w / 2), kCh(h / 2), canvas_(w / 2, h / 2), shown_(size_t(w / 2) * (h / 2), 0),
          glow_(size_t(w / 2) * (h / 2), 0) {
        LoadConfig();
        if (config_.flip) ApplyFlip(true);
    }

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        size_t bytes = size_t(width_) * height_ * 2;
        face_buf_ = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        back_buf_ = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (face_buf_ == nullptr || back_buf_ == nullptr) {
            ESP_LOGE(kTag, "face buffer alloc failed");
            return;
        }
        memset(face_buf_, 0, bytes);
        {
            DisplayLockGuard lock(this);
            lv_obj_t* scr = lv_screen_active();
            canvas_obj_ = lv_canvas_create(scr);
            lv_canvas_set_buffer(canvas_obj_, face_buf_, width_, height_, LV_COLOR_FORMAT_RGB565);
            lv_obj_set_pos(canvas_obj_, 0, 0);
            lv_obj_move_to_index(canvas_obj_, container_ != nullptr ? lv_obj_get_index(container_) + 1 : 0);
            if (emoji_box_ != nullptr) lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);

            // Hop thong tin (giu BOOT lau)
            info_box_ = lv_obj_create(scr);
            lv_obj_set_size(info_box_, width_ - 16, LV_SIZE_CONTENT);
            lv_obj_center(info_box_);
            lv_obj_set_style_bg_color(info_box_, lv_color_hex(0x151E30), 0);
            lv_obj_set_style_border_color(info_box_, lv_color_hex(0x6E9BFF), 0);
            lv_obj_set_style_radius(info_box_, 8, 0);
            info_label_ = lv_label_create(info_box_);
            lv_obj_set_width(info_label_, lv_pct(100));
            lv_obj_set_style_text_color(info_label_, lv_color_white(), 0);
            lv_label_set_long_mode(info_label_, LV_LABEL_LONG_WRAP);
            lv_obj_add_flag(info_box_, LV_OBJ_FLAG_HIDDEN);

            // Ma QR ve thang vao khung hinh (DrawQr); dong goi y o duoi
            qr_hint_ = lv_label_create(scr);
            lv_obj_set_style_text_color(qr_hint_, lv_color_white(), 0);
            lv_obj_align(qr_hint_, LV_ALIGN_BOTTOM_MID, 0, -1);
            lv_label_set_text(qr_hint_, "");
            lv_obj_add_flag(qr_hint_, LV_OBJ_FLAG_HIDDEN);
        }
        ApplyBars();
        xTaskCreatePinnedToCoreWithCaps([](void* a) { static_cast<TftFace*>(a)->Loop(); }, "face", 8192, this, 1,
                                        nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_LOGI(kTag, "TFT face ready, style %s", face::StyleName(GetConfig().style));
    }

    bool SetEmotion(const char* emotion) override {
        if (emotion == nullptr) return false;
        face::Mood mood = face::MoodFromName(emotion);
        bool changed = int(mood) != last_emotion_.load();
        last_emotion_ = int(mood);
        last_emotion_ms_ = NowMs();
        if (changed && mood_listener_) mood_listener_(mood);
        return true;
    }

    void SetChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::SetChatMessage(role, content);
        if (role != nullptr && content != nullptr && content[0] != '\0' && chat_listener_ &&
            (strcmp(role, "user") == 0 || strcmp(role, "assistant") == 0)) {
            chat_listener_(role, content);
        }
    }

    // Phu de chi hien khi bat trong cai dat
    void SetHideSubtitle(bool hide) override { SpiLcdDisplay::SetHideSubtitle(hide || !GetConfig().subtitle); }

    // ---- API giong FaceDisplay
    Config GetConfig() override {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return config_;
    }
    void SetConfig(const Config& in) override {
        Config c = in;
        c.clock_after_s = std::clamp(c.clock_after_s, 10, 3600);
        c.brightness = std::clamp(c.brightness, 1, 100);
        bool flip_changed;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            flip_changed = config_.flip != c.flip;
            config_ = c;
        }
        Settings s("face", true);
        s.SetInt("style", int(c.style));
        s.SetBool("status", c.status_line);
        s.SetBool("subtitle", c.subtitle);
        s.SetBool("clock", c.clock);
        s.SetInt("clock_after", c.clock_after_s);
        s.SetInt("bright", c.brightness);
        s.SetBool("talk_anim", c.talk_anim);
        s.SetBool("flip", c.flip);
        s.SetBool("outline", c.outline);
        s.SetBool("invert", c.invert);
        s.SetBool("indicators", c.indicators);
        s.SetInt("cmode", c.color_mode);
        s.SetInt("rgb", int(c.rgb));
        ApplyBrightness(c.brightness);
        if (flip_changed) ApplyFlip(c.flip);
        SpiLcdDisplay::SetHideSubtitle(!c.subtitle);
        ApplyBars();
        idle_since_ms_ = NowMs();
    }
    void PreviewMood(face::Mood mood, bool talking = false, int duration_ms = 4000) override {
        preview_mood_ = int(mood);
        preview_talking_ = talking;
        preview_until_ms_ = NowMs() + duration_ms;
    }
    void ShowInfo(const std::string& ip, int duration_ms = 15000) override {
        if (info_label_ == nullptr) return;
        DisplayLockGuard lock(this);
        std::string t = std::string(PRODUCT_NAME " v" PRODUCT_VERSION "\nIP ") + (ip.empty() ? "chưa có WiFi" : ip) +
                        "\naimaker.local";
        lv_label_set_text(info_label_, t.c_str());
        lv_obj_remove_flag(info_box_, LV_OBJ_FLAG_HIDDEN);
        info_until_ms_ = NowMs() + duration_ms;
    }
    void ShowQr(const std::string& payload, const std::string& hint = "", int duration_ms = 60000) override {
        {
            std::lock_guard<std::mutex> lock(qr_mutex_);
            qr_payload_ = payload;
        }
        if (qr_hint_ != nullptr) {
            DisplayLockGuard lock(this);
            lv_label_set_text(qr_hint_, hint.empty() ? payload.c_str() : hint.c_str());
        }
        qr_until_ms_ = NowMs() + duration_ms;
    }
    void HideQr() override { qr_until_ms_ = 0; }
    void SetMusic(bool playing, const std::string& title) override {
        music_ = playing;
        music_level_ = 0;
        if (playing && !title.empty()) ShowNotification("♪ " + title, 5000);
    }
    void SetMusicLevel(float level) override { music_level_ = level; }
    // Khung mat 128x64, 1 byte/diem (cho trang web): lay tu khung 80x64
    void CopyFrame(std::vector<uint8_t>* pixels, bool* inverted) override {
        std::lock_guard<std::mutex> lock(shown_mutex_);
        pixels->assign(128 * 64, 0);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 128; x++) (*pixels)[y * 128 + x] = shown_[(y * kCh / 64) * kCw + x * kCw / 128];
        *inverted = false;
    }
    void SetChatListener(std::function<void(const char*, const char*)> l) override { chat_listener_ = std::move(l); }
    void SetMoodListener(std::function<void(face::Mood)> l) override { mood_listener_ = std::move(l); }
    void SetBattery(int percent) override { battery_ = percent; }

private:
    static constexpr const char* kTag = "TftFace";
    static constexpr int kFrameMs = 40, kMoodLingerMs = 2500;

    esp_lcd_panel_handle_t panel_handle_;
    bool mirror_x_, mirror_y_;
    const int kCw, kCh;   // khung ve 1 bit = nua do phan giai man (phong 2x)
    std::mutex config_mutex_, shown_mutex_;
    Config config_;
    uint16_t* face_buf_ = nullptr;
    uint16_t* back_buf_ = nullptr;
    lv_obj_t* canvas_obj_ = nullptr;
    lv_obj_t *info_box_ = nullptr, *info_label_ = nullptr, *qr_hint_ = nullptr;
    std::mutex qr_mutex_;
    std::string qr_payload_;

    // Ma QR den tren nen trang, giua man
    bool DrawQr() {
        static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
        static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
        std::string text;
        {
            std::lock_guard<std::mutex> lock(qr_mutex_);
            text = qr_payload_;
        }
        if (text.rfind("http://", 0) == 0 && text.find_first_not_of("0123456789.:/", 7) == std::string::npos)
            text.replace(0, 7, "HTTP://");
        if (text.empty() ||
            !qrcodegen_encodeText(text.c_str(), temp, qr, qrcodegen_Ecc_LOW, 1, 6, qrcodegen_Mask_AUTO, true))
            return false;
        const int size = qrcodegen_getSize(qr);
        const int avail = height_ - 18;   // chua cho dong goi y
        const int scale = std::max(1, avail / (size + 4));
        const int code = size * scale, quiet = 2 * scale;
        const int ox = (width_ - code) / 2, oy = (avail - code) / 2;
        for (int i = 0; i < width_ * height_; i++) back_buf_[i] = 0;
        for (int y = oy - quiet; y < oy + code + quiet; y++)
            for (int x = ox - quiet; x < ox + code + quiet; x++)
                if (x >= 0 && y >= 0 && x < width_ && y < height_) back_buf_[y * width_ + x] = 0xFFFF;
        for (int my = 0; my < size; my++)
            for (int mx = 0; mx < size; mx++) {
                if (!qrcodegen_getModule(qr, mx, my)) continue;
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++)
                        back_buf_[(oy + my * scale + dy) * width_ + ox + mx * scale + dx] = 0x0000;
            }
        return true;
    }
    face::Canvas canvas_;
    face::Anim anim_;
    std::vector<uint8_t> shown_;
    std::vector<uint8_t> glow_;
    std::vector<uint16_t> col_lit_, col_halo_, col_inv_;
    float cur_r_ = 0.43f, cur_g_ = 0.66f, cur_b_ = 1.0f;
    std::function<void(const char*, const char*)> chat_listener_;
    std::function<void(face::Mood)> mood_listener_;
    std::atomic<int> last_emotion_{0}, preview_mood_{0}, battery_{-1};
    std::atomic<int64_t> last_emotion_ms_{0}, preview_until_ms_{0}, info_until_ms_{0}, qr_until_ms_{0};
    std::atomic<bool> preview_talking_{false}, music_{false};
    std::atomic<float> music_level_{0};
    float music_smooth_ = 0;
    face::Mood session_mood_ = face::Mood::Neutral;
    bool was_speaking_ = false, was_idle_ = false, bars_clock_ = false;
    int64_t speak_start_ms_ = 0, speak_end_ms_ = -100000, idle_since_ms_ = 0;
    int64_t last_tick_ms_ = 0, next_blink_ms_ = 0, blink_at_ms_ = -1000, next_look_ms_ = 0, next_twitch_ms_ = 0;
    float target_gx_ = 0, target_gy_ = 0, tw_sy_ = 1, tw_sx_ = 1, tw_dy_ = 0;
    bool tw_slit_ = false;

    static int64_t NowMs() { return esp_timer_get_time() / 1000; }
    static float RandomUnit() { return (esp_random() & 0xFFFF) / 65535.0f; }

    void LoadConfig() {
        Settings s("face", false);
        Config c;
        int style = s.GetInt("style", int(c.style));
        if (style >= 0 && style < int(face::Style::Count)) c.style = face::Style(style);
        c.status_line = s.GetBool("status", c.status_line);
        c.subtitle = s.GetBool("subtitle", c.subtitle);
        c.clock = s.GetBool("clock", c.clock);
        c.clock_after_s = std::clamp(int(s.GetInt("clock_after", c.clock_after_s)), 10, 3600);
        c.brightness = std::clamp(int(s.GetInt("bright", c.brightness)), 1, 100);
        c.talk_anim = s.GetBool("talk_anim", c.talk_anim);
        c.flip = s.GetBool("flip", c.flip);
        c.outline = s.GetBool("outline", c.outline);
        c.invert = s.GetBool("invert", c.invert);
        c.indicators = s.GetBool("indicators", c.indicators);
        c.color_mode = std::clamp(int(s.GetInt("cmode", c.color_mode)), 0, 2);
        c.rgb = uint32_t(s.GetInt("rgb", int(c.rgb))) & 0xFFFFFF;
        config_ = c;
    }
    void ApplyBrightness(int b) {
        if (auto* bl = Board::GetInstance().GetBacklight()) bl->SetBrightness(b);
    }
    void ApplyFlip(bool flip) {
        if (rot_ >= 0) { ApplyRotation(); return; }
        if (panel_handle_ != nullptr) esp_lcd_panel_mirror(panel_handle_, flip ? !mirror_x_ : mirror_x_, flip ? !mirror_y_ : mirror_y_);
    }

public:
    // Man vuong (1.44"): xoay 4 huong 90 do, moi huong co do lech rieng (bang xoay ST7735:
    // 0 MX|MY, 1 MY|MV, 2 khong, 3 MX|MV). "Lat 180" cong them 2 huong.
    void EnableRotation(const int gaps[4][2], int rot) {
        for (int i = 0; i < 4; i++) { gaps_[i][0] = gaps[i][0]; gaps_[i][1] = gaps[i][1]; }
        rot_ = ((rot % 4) + 4) % 4;
        ApplyRotation();
    }
    int rotation() const { return rot_; }
    void SetRotation(int rot) {
        if (rot_ < 0) return;
        rot_ = ((rot % 4) + 4) % 4;
        DisplayLockGuard lock(this);
        ApplyRotation();
        lv_obj_invalidate(lv_screen_active());
    }

private:
    int rot_ = -1;
    int gaps_[4][2] = {};
    void ApplyRotation() {
        static const bool kTab[4][3] = {{false, true, true}, {true, false, true}, {false, false, false}, {true, true, false}};
        if (panel_handle_ == nullptr || rot_ < 0) return;
        const int r = (rot_ + (GetConfig().flip ? 2 : 0)) % 4;
        esp_lcd_panel_swap_xy(panel_handle_, kTab[r][0]);
        esp_lcd_panel_mirror(panel_handle_, kTab[r][1], kTab[r][2]);
        esp_lcd_panel_set_gap(panel_handle_, gaps_[r][0], gaps_[r][1]);
    }
    // Thanh tren (WiFi/pin) theo "indicators", dong trang thai theo "status_line"; an het khi hien dong ho
    void ApplyBars() {
        Config c = GetConfig();
        DisplayLockGuard lock(this);
        bool notify = notification_label_ != nullptr && !lv_obj_has_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
        bool top = c.indicators && !bars_clock_;
        bool status = (c.status_line && !bars_clock_) || notify;
        if (top_bar_ != nullptr) { if (top) lv_obj_remove_flag(top_bar_, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN); }
        if (status_bar_ != nullptr) { if (status) lv_obj_remove_flag(status_bar_, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN); }
    }

    void Loop() {
        TickType_t last = xTaskGetTickCount();
        while (true) {
            Tick();
            if (xTaskGetTickCount() - last + pdMS_TO_TICKS(10) < pdMS_TO_TICKS(kFrameMs)) {
                vTaskDelayUntil(&last, pdMS_TO_TICKS(kFrameMs));
            } else {
                vTaskDelay(pdMS_TO_TICKS(10) > 0 ? pdMS_TO_TICKS(10) : 1);
                last = xTaskGetTickCount();
            }
        }
    }

    void Tick() {
        using face::Mood;
        const int64_t now = NowMs();
        const DeviceState state = Application::GetInstance().GetDeviceState();
        const Config cfg = GetConfig();

        const bool speaking = state == kDeviceStateSpeaking;
        if (speaking && !was_speaking_) {
            speak_start_ms_ = now;
            session_mood_ = (now - last_emotion_ms_ < 2500) ? Mood(last_emotion_.load()) : Mood::Neutral;
        }
        if (speaking && last_emotion_ms_ >= speak_start_ms_) session_mood_ = Mood(last_emotion_.load());
        if (!speaking && was_speaking_) speak_end_ms_ = now;
        was_speaking_ = speaking;
        if (session_mood_ == Mood::Sleepy || session_mood_ == Mood::Listening) session_mood_ = Mood::Neutral;
        const bool idle = state == kDeviceStateIdle;
        if (idle && !was_idle_) idle_since_ms_ = now;
        was_idle_ = idle;

        Mood mood = Mood::Neutral;
        bool talking = false;
        if (now < preview_until_ms_) {
            mood = Mood(preview_mood_.load());
            talking = preview_talking_;
            idle_since_ms_ = now;
        } else if (speaking) {
            mood = session_mood_;
            talking = cfg.talk_anim;
        } else if (state == kDeviceStateListening) {
            mood = Mood::Listening;
        } else if (state == kDeviceStateConnecting) {
            mood = Mood::Thinking;
        } else if (idle && music_) {
            mood = Mood::Happy;
            idle_since_ms_ = now;
        } else if (now - speak_end_ms_ < kMoodLingerMs) {
            mood = session_mood_;
        } else if (Mood(last_emotion_.load()) == Mood::Sleepy) {
            mood = Mood::Sleepy;
        }

        time_t epoch = time(nullptr);
        const bool clock = cfg.clock && idle && !music_ && epoch > 1700000000 && now >= preview_until_ms_ &&
                           now - idle_since_ms_ > cfg.clock_after_s * 1000LL;
        if (clock != bars_clock_) {
            bars_clock_ = clock;
            ApplyBars();
        }
        UpdateAnim(now, clock ? Mood::Sleepy : mood);

        canvas_.Clear();
        // Mat ve cho khung ngang ~80x62: man vuong giu ti le do (2 mat khong de nhau), dat giua
        const float aw = std::min(float(kCw), (kCh - 2) * 1.29f), ah = aw / 1.29f;
        const face::Rect area{(kCw - aw) / 2, (kCh - ah) / 2, aw, ah};
        if (clock) {
            struct tm t;
            localtime_r(&epoch, &t);
            static const char* kDays[] = {"CN", "T2", "T3", "T4", "T5", "T6", "T7"};
            char date[16], hm[8];
            snprintf(date, sizeof(date), "%s %02d/%02d", kDays[t.tm_wday % 7], t.tm_mday, t.tm_mon + 1);
            snprintf(hm, sizeof(hm), "%02d%c%02d", t.tm_hour, (now / 1000) % 2 ? ' ' : ':', t.tm_min);
            // Bo cuc goc cho khung cao 64; man 240x240 (khung 120) phong k lan, dat giua theo chieu doc
            const int k = std::max(1, kCh / 60), y0 = (kCh - 64 * k) / 2;
            canvas_.DrawText(date, (kCw - face::Canvas::TextWidth(date, k)) / 2, y0 + 8 * k, k);
            canvas_.DrawText(hm, (kCw - face::Canvas::TextWidth(hm, 2 * k, 1)) / 2, y0 + 22 * k, 2 * k, 1);
            canvas_.FillRoundRect(kCw / 2.0f - 14 * k, y0 + 48 * k, 10 * k, 3 * k, 1.5f * k);
            canvas_.FillRoundRect(kCw / 2.0f + 4 * k, y0 + 48 * k, 10 * k, 3 * k, 1.5f * k);
        } else if (idle && music_ && now >= preview_until_ms_) {
            float target = music_level_.load();
            music_smooth_ += (target - music_smooth_) * (target > music_smooth_ ? 0.7f : 0.25f);
            float bands[5];
            for (int i = 0; i < 5; i++) {
                float wob = 0.55f + 0.45f * std::sin(anim_.t * 0.011f * (i + 1) + i * 1.3f);
                bands[i] = std::clamp(music_smooth_ * wob * 1.3f, 0.0f, 1.0f);
            }
            face::DrawMusic(canvas_, cfg.style, area, anim_, music_smooth_, bands);
        } else {
            // Mat giat khi noi / gian (nhay coc giua cac dang)
            face::Rect a = area;
            face::Anim an = anim_;
            const bool angry = mood == Mood::Angry;
            if (talking || angry) {
                if (now >= next_twitch_ms_) {
                    const float k = angry ? 1.0f : 0.6f;
                    tw_sy_ = 1.0f - k * (0.10f + RandomUnit() * 0.38f) + (RandomUnit() < 0.3f ? k * 0.12f : 0);
                    tw_sx_ = 1.0f + k * (RandomUnit() * 0.16f - 0.06f);
                    tw_dy_ = k * (RandomUnit() * 6 - 3.5f);
                    tw_slit_ = RandomUnit() < (angry ? 0.18f : 0.1f);
                    next_twitch_ms_ = now + (talking ? 90 + int64_t(RandomUnit() * 130) : 250 + int64_t(RandomUnit() * 350));
                }
                a.h = area.h * tw_sy_;
                a.w = area.w * tw_sx_;
                a.x = area.x + (area.w - a.w) / 2;
                a.y = area.y + (area.h - a.h) / 2 + tw_dy_;
                if (tw_slit_) an.blink = std::max(an.blink, 0.72f);
            }
            face::DrawFace(canvas_, cfg.style, mood, talking, a, an);
        }
        {
            std::lock_guard<std::mutex> lock(shown_mutex_);
            shown_ = canvas_.pixels();
        }
        const bool qr_on = now < qr_until_ms_ && DrawQr();
        if (!qr_on) Colorize(cfg, mood);
        {
            DisplayLockGuard lock(this);
            memcpy(face_buf_, back_buf_, size_t(width_) * height_ * 2);
            lv_obj_invalidate(canvas_obj_);
            if (info_box_ != nullptr && now > info_until_ms_ && !lv_obj_has_flag(info_box_, LV_OBJ_FLAG_HIDDEN))
                lv_obj_add_flag(info_box_, LV_OBJ_FLAG_HIDDEN);
            if (qr_hint_ != nullptr && qr_on == lv_obj_has_flag(qr_hint_, LV_OBJ_FLAG_HIDDEN)) {
                if (qr_on) lv_obj_remove_flag(qr_hint_, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(qr_hint_, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    void UpdateAnim(int64_t now, face::Mood mood) {
        using face::Mood;
        float dt = float(now - last_tick_ms_);
        last_tick_ms_ = now;
        anim_.t = uint32_t(now);
        if (mood != Mood::Sleepy && now > next_blink_ms_) {
            blink_at_ms_ = now;
            next_blink_ms_ = now + 2200 + int64_t(RandomUnit() * 3000);
        }
        float bp = (now - blink_at_ms_) / 160.0f;
        anim_.blink = (bp >= 0 && bp <= 1) ? 1 - std::fabs(bp * 2 - 1) : 0;
        if (mood == Mood::Neutral || mood == Mood::Happy || mood == Mood::Love) {
            if (now > next_look_ms_) {
                target_gx_ = RandomUnit() < .35f ? 0 : RandomUnit() * 2 - 1;
                target_gy_ = (RandomUnit() * 2 - 1) * .5f;
                next_look_ms_ = now + 1200 + int64_t(RandomUnit() * 2200);
            }
        } else if (mood == Mood::Thinking) { target_gx_ = .85f; target_gy_ = -.9f; }
        else if (mood == Mood::Sad) { target_gx_ = 0; target_gy_ = .7f; }
        else if (mood == Mood::Confused) { target_gx_ = -.4f; target_gy_ = -.2f; }
        else { target_gx_ = 0; target_gy_ = 0; }
        float k = std::min(1.0f, dt / 90.0f);
        anim_.gx += (target_gx_ - anim_.gx) * k;
        anim_.gy += (target_gy_ - anim_.gy) * k;
        float t = float(now);
        anim_.level = std::fabs(std::sin(t * .009f) * std::sin(t * .0031f + 1));
        anim_.speak = std::fabs(std::sin(t * .018f)) * (.55f + .45f * std::sin(t * .0041f));
    }

    static uint16_t Pack(float r, float g, float b, float k) {
        auto c = [](float v) { return v < 0 ? 0.0f : (v > 1 ? 1.0f : v); };
        int R = int(c(r * k) * 31 + .5f), G = int(c(g * k) * 63 + .5f), B = int(c(b * k) * 31 + .5f);
        return uint16_t((R << 11) | (G << 5) | B);
    }

    // Mau theo cam xuc (che do color_mode 0)
    static void MoodColor(face::Mood mood, float* r, float* g, float* b) {
        using face::Mood;
        float c[3] = {0.43f, 0.66f, 1.0f};   // binh thuong: xanh cua kit
        switch (mood) {
            case Mood::Happy: case Mood::Laughing: c[0] = 1.0f; c[1] = 0.80f; c[2] = 0.27f; break;   // vang
            case Mood::Love: c[0] = 1.0f; c[1] = 0.38f; c[2] = 0.70f; break;                          // hong
            case Mood::Angry: c[0] = 1.0f; c[1] = 0.28f; c[2] = 0.22f; break;                         // do
            case Mood::Sad: c[0] = 0.35f; c[1] = 0.47f; c[2] = 0.80f; break;                          // xanh xam
            case Mood::Thinking: c[0] = 0.67f; c[1] = 0.47f; c[2] = 1.0f; break;                      // tim
            case Mood::Surprised: c[0] = 0.30f; c[1] = 0.90f; c[2] = 1.0f; break;                     // xanh ngoc
            case Mood::Confused: c[0] = 1.0f; c[1] = 0.60f; c[2] = 0.25f; break;                      // cam
            case Mood::Listening: c[0] = 0.30f; c[1] = 1.0f; c[2] = 0.75f; break;                     // xanh la ngoc
            default: break;
        }
        *r = c[0]; *g = c[1]; *b = c[2];
    }
    static void Hue(float h, float* r, float* g, float* b) {
        h = h - std::floor(h);
        auto ch = [h](float o) { float v = std::fabs(std::fmod(h * 6 + o, 6.0f) - 3) - 1; return std::clamp(v, 0.0f, 1.0f); };
        *r = 0.25f + 0.75f * ch(0); *g = 0.25f + 0.75f * ch(4); *b = 0.25f + 0.75f * ch(2);
    }

    // 1 bit -> RGB565: mau theo cai dat (cam xuc / co dinh / cau vong), glow 3x3, dao mau / chi vien
    void Colorize(const Config& cfg, face::Mood mood) {
        float r, g, b;
        if (cfg.color_mode == 1) {
            r = ((cfg.rgb >> 16) & 0xFF) / 255.0f; g = ((cfg.rgb >> 8) & 0xFF) / 255.0f; b = (cfg.rgb & 0xFF) / 255.0f;
        } else {
            MoodColor(mood, &r, &g, &b);
        }
        // chuyen mau mem (khoang 0.3 s) thay vi doi phat
        cur_r_ += (r - cur_r_) * 0.25f; cur_g_ += (g - cur_g_) * 0.25f; cur_b_ += (b - cur_b_) * 0.25f;
        r = cur_r_; g = cur_g_; b = cur_b_;
        // Bang mau tung cot khung ve (cau vong chay ngang, cac che do khac cung 1 mau)
        if (int(col_lit_.size()) != kCw) { col_lit_.assign(kCw, 0); col_halo_.assign(size_t(kCw) * 10, 0); col_inv_.assign(kCw, 0); }
        const float t = NowMs() * 0.00012f;
        for (int x = 0; x < kCw; x++) {
            float cr = r, cg = g, cb = b;
            if (cfg.color_mode == 2) Hue(t + 0.8f * x / kCw, &cr, &cg, &cb);
            if (x > 0 && cfg.color_mode != 2) {
                col_lit_[x] = col_lit_[0]; col_inv_[x] = col_inv_[0];
                std::copy_n(&col_halo_[0], 10, &col_halo_[size_t(x) * 10]);
                continue;
            }
            col_lit_[x] = Pack(cr, cg, cb, 1);
            col_inv_[x] = Pack(cr, cg, cb, 0.85f);
            for (int i = 0; i < 10; i++) col_halo_[size_t(x) * 10 + i] = Pack(cr, cg, cb, i * 0.045f);
        }
        const auto& px = canvas_.pixels();
        auto lit_at = [&](int x, int y) { return x >= 0 && y >= 0 && x < kCw && y < kCh && px[y * kCw + x]; };
        for (int y = 0; y < kCh; y++)
            for (int x = 0; x < kCw; x++) {
                int n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) n += lit_at(x + dx, y + dy);
                glow_[y * kCw + x] = uint8_t(n);
            }
        const uint16_t dark = 0;
        for (int y = 0; y < height_; y++) {
            const int cy = std::min(y / 2, kCh - 1);
            uint16_t* row = back_buf_ + size_t(y) * width_;
            for (int x = 0; x < width_; x++) {
                const int cx = std::min(x / 2, kCw - 1);
                const int idx = cy * kCw + cx;
                bool on = px[idx];
                if (cfg.outline && on && glow_[idx] == 9) on = false;   // chi giu vien
                uint16_t v = on ? col_lit_[cx] : col_halo_[size_t(cx) * 10 + glow_[idx]];
                if (cfg.invert) v = on ? dark : col_inv_[cx];
                row[x] = v;
            }
        }
    }
};
