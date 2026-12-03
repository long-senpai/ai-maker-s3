#pragma once
// TFT chinh: mat robot ve bang code (face_engine.h, 11 kieu mat), khong dung emoji.
// OLED 0.91" (SSD1306 128x32, I2C): dong 1 trang thai, dong 2 cau hoi thoai (chay chu).
// Ca hai man dung chung mot LVGL task (lvgl_port) nen chung DisplayLockGuard.

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lvgl_port.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>
#include <driver/i2c_master.h>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "assets/lang_config.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "settings.h"
#include "face_engine.h"
#include "oled_face_driver.h"
#include "music_screen.h"
#include "wallpaper.h"
#include "dashboard.h"
#include "lunar.h"
#include "robot_mood.h"
#include "weather.h"
#include "application.h"
#include "board.h"
#include "audio/audio_codec.h"
#include "wifi_manager.h"
#include <src/libs/qrcode/qrcodegen.h>

class CarDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    // Goi sau khi da co bus I2C rieng (khong dung chung bus camera: OV5640 cung o 0x3C)
    void AttachOled(i2c_master_bus_handle_t bus) {
        esp_lcd_panel_io_i2c_config_t io_config = {};
        io_config.dev_addr = 0x3C;
        io_config.scl_speed_hz = 400 * 1000;
        io_config.control_phase_bytes = 1;
        io_config.dc_bit_offset = 6;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        if (i2c_master_probe(bus, 0x3C, 50) != ESP_OK) {
            ESP_LOGW(kTag, "OLED 0.91\" not found at 0x3C - text stays on the TFT");
            return;
        }
        if (esp_lcd_new_panel_io_i2c(bus, &io_config, &oled_io_) != ESP_OK) {
            ESP_LOGW(kTag, "OLED: panel IO failed");
            return;
        }
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.bits_per_pixel = 1;
        esp_lcd_panel_ssd1306_config_t ssd1306_config = {.height = kOledH};
        panel_config.vendor_config = &ssd1306_config;
        if (esp_lcd_new_panel_ssd1306(oled_io_, &panel_config, &oled_panel_) != ESP_OK ||
            esp_lcd_panel_reset(oled_panel_) != ESP_OK ||
            esp_lcd_panel_init(oled_panel_) != ESP_OK) {
            ESP_LOGW(kTag, "OLED: init failed");
            return;
        }
        esp_lcd_panel_disp_on_off(oled_panel_, true);

        lvgl_port_display_cfg_t cfg = {};
        cfg.io_handle = oled_io_;
        cfg.panel_handle = oled_panel_;
        cfg.buffer_size = kOledW * kOledH;
        cfg.hres = kOledW;
        cfg.vres = kOledH;
        cfg.monochrome = true;
        cfg.rotation.mirror_x = true;   // OLED lat nguoc thi doi 2 dong nay thanh false
        cfg.rotation.mirror_y = true;
        cfg.flags.buff_dma = 1;

        DisplayLockGuard lock(this);
        oled_ = lvgl_port_add_disp(&cfg);
        if (oled_ == nullptr) {
            ESP_LOGW(kTag, "OLED: lvgl_port_add_disp failed");
            return;
        }
        ESP_LOGI(kTag, "OLED 0.91\" ready");
    }

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        SetupFace();
        if (oled_ == nullptr) return;
        SetHideSubtitle(true);  // chu chuyen sang OLED, TFT chi con mat

        DisplayLockGuard lock(this);
        lv_obj_t* scr = lv_display_get_screen_active(oled_);
        lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

        oled_status_ = lv_label_create(scr);
        lv_obj_set_width(oled_status_, kOledW);
        lv_obj_align(oled_status_, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_label_set_long_mode(oled_status_, LV_LABEL_LONG_CLIP);

        oled_text_ = lv_label_create(scr);
        lv_obj_set_width(oled_text_, kOledW);
        lv_obj_align(oled_text_, LV_ALIGN_TOP_LEFT, 0, kOledH / 2);
        lv_label_set_long_mode(oled_text_, LV_LABEL_LONG_SCROLL_CIRCULAR);

        for (auto* l : {oled_status_, oled_text_}) {
            lv_obj_set_style_text_color(l, lv_color_white(), 0);
            lv_label_set_text(l, "");
        }
        // Cot song "dang nghe" (gia lap) o dong 2, an khi khong nghe
        for (int i = 0; i < kBars; i++) {
            lv_obj_t* b = lv_obj_create(scr);
            lv_obj_remove_style_all(b);
            lv_obj_set_style_bg_color(b, lv_color_white(), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_size(b, 5, 2);
            lv_obj_set_pos(b, 4 + i * 7, kOledH - 2);
            lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
            oled_bars_[i] = b;
        }
        ApplyOledFont();
    }

    // Mat ve bang code thay cho emoji
    bool SetEmotion(const char* emotion) override {
        if (emotion == nullptr) return false;
        oled_face_.OnEmotion(emotion);
        int expr = face::ExprFromEmotion(emotion);
        bool changed;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            changed = expr != real_expr_;
            real_expr_ = expr;
        }
        if (changed && expr != face::kNeutral && on_expression_) on_expression_(expr);
        return true;
    }

    // Anh/GIF lam mat: px = frames khung RGB565 width_ x height_ (PSRAM, CarDisplay giu va tu giai phong).
    // frames = 0: bo anh, ve lai mat. Tra ve false neu kich thuoc sai (px van duoc giai phong).
    bool SetImageFace(uint16_t* px, size_t bytes, int frames, int delay_ms, const int* expr_map = nullptr,
                      int listen_frame = -1) {
        const size_t need = size_t(width_) * height_ * sizeof(uint16_t) * std::max(frames, 0);
        if (frames > 0 && (px == nullptr || bytes != need)) {
            heap_caps_free(px);
            return false;
        }
        uint16_t* old = nullptr;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            old = img_px_;
            img_px_ = frames > 0 ? px : nullptr;
            img_frames_ = frames > 0 ? frames : 0;
            img_ms_ = std::clamp(delay_ms, 20, 5000);
            img_t0_ms_ = esp_timer_get_time() / 1000;
            for (int e = 0; e < face::kExprCount; e++)
                img_map_[e] = (expr_map && expr_map[e] >= 0 && expr_map[e] < frames) ? expr_map[e] : -1;
            if (!expr_map) img_map_[0] = -1;
            img_listen_ = (listen_frame >= 0 && listen_frame < frames) ? listen_frame : -1;
        }
        heap_caps_free(old);
        if (frames <= 0) heap_caps_free(px);
        return true;
    }
    int width() const { return width_; }
    int height() const { return height_; }

    void SetStatus(const char* status) override {
        SpiLcdDisplay::SetStatus(status);
        if (status == nullptr) return;
        ESP_LOGI(kTag, "status: %s", status);   // de doi chieu voi man hinh khi khach bao "dung lau"
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            face_.listening = strcmp(status, Lang::Strings::LISTENING) == 0;
            status_speaking_ = strcmp(status, Lang::Strings::SPEAKING) == 0;
        }
        if (oled_status_ != nullptr) {
            DisplayLockGuard lock(this);
            ApplyOledFont();
            lv_label_set_text(oled_status_, status);
        }
    }

    void SetChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::SetChatMessage(role, content);
        if (role != nullptr && content != nullptr && content[0] != '\0') {
            if (strcmp(role, "user") == 0) AddChat(true, content);
            else if (strcmp(role, "assistant") == 0) AddChat(false, content);
        }
        if (oled_text_ == nullptr || content == nullptr) return;
        DisplayLockGuard lock(this);
        ApplyOledFont();
        lv_label_set_text(oled_text_, content);
    }

    void ClearChatMessages() override {
        SpiLcdDisplay::ClearChatMessages();
        if (oled_text_ == nullptr) return;
        DisplayLockGuard lock(this);
        lv_label_set_text(oled_text_, "");
    }

    // Anh camera hien de len mat; xong thi an lai o emoji (mat nam o lop duoi)
    void SetPreviewImage(std::unique_ptr<LvglImage> image) override {
        bool clear = image == nullptr;
        SpiLcdDisplay::SetPreviewImage(std::move(image));
        if (clear && emoji_box_ != nullptr) {
            DisplayLockGuard lock(this);
            lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // Khoa theme toi (lenh "doi giao dien sang" se khong lam trang man)
    void SetTheme(Theme* theme) override {
        Theme* dark = LvglThemeManager::GetInstance().GetTheme("dark");
        SpiLcdDisplay::SetTheme(dark != nullptr ? dark : theme);
    }

    // Assets co the bat lai phu de tren TFT; khi co OLED thi luon an
    void SetHideSubtitle(bool hide) override {
        SpiLcdDisplay::SetHideSubtitle(oled_ != nullptr ? true : hide);
    }

    // ---- cho trang web ----
    struct ChatLine { bool user; std::string text; };
    int ChatVersion() {
        std::lock_guard<std::mutex> lock(chat_mutex_);
        return chat_ver_;
    }
    std::vector<ChatLine> GetChat(int* ver) {
        std::lock_guard<std::mutex> lock(chat_mutex_);
        *ver = chat_ver_;
        return std::vector<ChatLine>(chat_.begin(), chat_.end());
    }
    void ClearChat() {
        std::lock_guard<std::mutex> lock(chat_mutex_);
        chat_.clear();
        chat_ver_++;
    }
    // Thu mot cam xuc trong vai giay ("speaking" = thu hieu ung dang noi)
    void PreviewExpression(const char* name, int ms = 3500) {
        oled_face_.Preview(name, ms);
        std::lock_guard<std::mutex> lock(face_mutex_);
        preview_speaking_ = strcmp(name, "speaking") == 0;
        preview_expr_ = preview_speaking_ ? face::kNeutral : face::ExprFromEmotion(name);
        preview_until_us_ = esp_timer_get_time() + int64_t(ms) * 1000;
    }
    // Khung hinh mat hien tai (RGB565, width x height)
    bool CopyFrame(std::vector<uint16_t>* out, int* w, int* h) {
        if (face_buf_ == nullptr) return false;
        DisplayLockGuard lock(this);
        out->assign(face_buf_, face_buf_ + size_t(width_) * height_);
        *w = width_;
        *h = height_;
        return true;
    }

    // Nhac dang phat: mat nhun theo nhip, ten bai hien tren OLED (hoac thong bao tren TFT)
    void SetMusic(bool playing, const std::string& title) {
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            music_playing_ = playing;
        }
        oled_face_.SetMusic(playing);
        if (playing && oled_status_ != nullptr) {
            DisplayLockGuard lock(this);
            {
                ApplyOledFont();
                lv_label_set_text(oled_status_, "♪ Đang phát nhạc");
                lv_label_set_text(oled_text_, title.c_str());
            }
        }
    }

    // Bao cho board biet cam xuc moi (de robot cu dong theo) va khi dang noi (moi khung hinh)
    void SetExpressionCallback(std::function<void(int)> cb) { on_expression_ = std::move(cb); }
    void SetSpeakingTick(std::function<void(int)> cb) { on_speaking_tick_ = std::move(cb); }

    void SetMusicLevel(float level) {
        oled_face_.SetMusicLevel(level);
        music_level_ = level;
    }

    // Thong tin bai dang phat cho man hinh phat nhac (goi khi bai bat dau)
    void SetMusicInfo(const std::string& song, const std::string& artist, const std::string& source, int position,
                      int count, int duration_s, bool live) {
        std::lock_guard<std::mutex> lock(face_mutex_);
        mp_song_ = song;
        mp_artist_ = artist.empty() ? (live ? "Radio trực tiếp" : "") : artist;
        const bool wide = width_ >= 150;
        if (live) mp_top_ = source.empty() ? "Radio" : source;
        else if (count > 0) mp_top_ = (wide ? source + " · " : std::string()) + std::to_string(position) + "/" + std::to_string(count);
        else mp_top_ = source;
        mp_duration_ = duration_s;
        mp_live_ = live;
        mp_start_ms_ = esp_timer_get_time() / 1000;
        mp_dirty_ = true;
    }

    // Kieu mat: 0..face::kStyleCount-1 = mat ve SDF; tiep theo 4 kieu mat OLED (khoi, hoat hinh, meo, pixel)
    static int StyleCount() { return face::kStyleCount + OledFaceDriver::kStyles; }
    static const char* StyleNameOf(int i) {
        return i < face::kStyleCount ? face::StyleName(i) : OledFaceDriver::StyleName(i - face::kStyleCount);
    }
    static int StyleFromNameAll(const char* name) {
        for (int i = 0; i < StyleCount(); i++)
            if (strcmp(name, StyleNameOf(i)) == 0) return i;
        return -1;
    }

    // Ma QR (vd http://<ip> trang cai dat) thay cho mat trong duration_ms; HideQr() tat som
    void ShowQr(const std::string& text, int duration_ms = 60000) {
        {
            std::lock_guard<std::mutex> lock(qr_mutex_);
            qr_text_ = text;
        }
        qr_until_ms_ = esp_timer_get_time() / 1000 + duration_ms;
    }
    void HideQr() { qr_until_ms_ = 0; }
    bool QrShown() const { return esp_timer_get_time() / 1000 < qr_until_ms_; }

    // Man hinh cho (ranh 1 phut): 0 = dong ho don gian nhu cu, con lai = hinh nen + dong ho + thoi tiet
    int GetIdleBg() const { return idle_bg_; }
    void SetIdleBg(int k) {
        idle_bg_ = std::clamp(k, 0, wallpaper::Count() - 1);
        Settings("face", true).SetInt("idle_bg", idle_bg_);
    }
    void PreviewIdle(int ms) { idle_preview_until_ms_ = esp_timer_get_time() / 1000 + ms; }

    bool GetStatusBar() const { return show_status_bar_; }
    void SetStatusBar(bool show) {
        show_status_bar_ = show;
        Settings("face", true).SetBool("status", show);
    }

    int GetFaceStyle() const { return face_.style; }
    int GetFaceColor() const { return face_.color; }
    int GetFaceSize() const { return face_.size; }
    void SetFaceSize(int size) {
        if (size < 0 || size >= face::kSizeCount) return;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            face_.size = size;
        }
        Settings settings("face", true);
        settings.SetInt("size", size);
    }
    void SetFaceColor(int color) {
        if (color < 0 || color >= face::kColorCount) return;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            face_.color = color;
        }
        Settings settings("face", true);
        settings.SetInt("color", color);
    }
    void SetFaceStyle(int style) {
        if (style < 0 || style >= StyleCount()) return;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            face_.style = style;
        }
        Settings settings("face", true);
        settings.SetInt("style", style);
    }

private:
    static constexpr const char* kTag = "CarDisplay";
    static constexpr int kOledW = 128;
    static constexpr int kOledH = 32;
    static constexpr int kFaceFrameMs = 40;

    esp_lcd_panel_io_handle_t oled_io_ = nullptr;
    esp_lcd_panel_handle_t oled_panel_ = nullptr;
    lv_display_t* oled_ = nullptr;
    lv_obj_t* oled_status_ = nullptr;
    lv_obj_t* oled_text_ = nullptr;
    static constexpr int kBars = 16;
    lv_obj_t* oled_bars_[kBars] = {};
    bool bars_shown_ = false;

    // Cot song gia lap 0..1: nhap nho theo sin, moi cot lech pha
    static float BarLevel(int i, float t_ms) {
        float a = std::fabs(std::sin(t_ms * 0.011f + i * 0.73f) * std::sin(t_ms * 0.0047f + i * 1.9f));
        float b = 0.5f + 0.5f * std::sin(t_ms * 0.023f + i * 2.3f);
        return std::clamp(0.12f + 0.75f * a + 0.25f * b * a, 0.0f, 1.0f);
    }

    std::function<void(int)> on_expression_;
    std::function<void(int)> on_speaking_tick_;
    std::mutex face_mutex_;       // bao ve face_ va cac co ben duoi (khong dung khoa LVGL)
    face::State face_;
    bool status_speaking_ = false;
    int real_expr_ = face::kNeutral;
    bool music_playing_ = false;
    int preview_expr_ = face::kNeutral;
    bool preview_speaking_ = false;
    int64_t preview_until_us_ = 0;
    std::mutex chat_mutex_;
    std::deque<ChatLine> chat_;
    int chat_ver_ = 0;
    static constexpr size_t kChatLines = 40;

    // Cau tra loi den tung cau: noi vao bong bong cuoi cua robot
    void AddChat(bool user, const std::string& text) {
        static const std::string hint = Lang::Strings::WAKE_WORD_HINT;
        const std::string prefix = hint.substr(0, hint.find("%s"));
        if (!user && !prefix.empty() && text.rfind(prefix, 0) == 0) return;
        std::lock_guard<std::mutex> lock(chat_mutex_);
        if (!chat_.empty() && chat_.back().user == user) {
            if (user && chat_.back().text == text) return;
            if (!user) {
                chat_.back().text += " " + text;
                chat_ver_++;
                return;
            }
        }
        chat_.push_back({user, text});
        while (chat_.size() > kChatLines) chat_.pop_front();
        chat_ver_++;
    }
    face::Animator anim_;
    OledFaceDriver oled_face_;

    // ---- man hinh phat nhac (music_screen.h ve hinh, LVGL ve chu)
    music_ui::Renderer music_r_;
    music_ui::Layout mp_layout_;
    std::atomic<float> music_level_{0};
    std::string mp_song_, mp_artist_, mp_top_;   // face_mutex_
    int mp_duration_ = 0;
    bool mp_live_ = false, mp_dirty_ = false;
    int64_t mp_start_ms_ = 0;
    bool mp_shown_ = false;                      // chi task face
    int mp_last_sec_ = -1;
    std::atomic<int> mp_wifi_{3};
    lv_obj_t *mp_box_ = nullptr, *mp_top_l_ = nullptr, *mp_clock_l_ = nullptr, *mp_title_l_ = nullptr,
             *mp_artist_l_ = nullptr, *mp_t0_l_ = nullptr, *mp_t1_l_ = nullptr;

    lv_obj_t* MpLabel(lv_obj_t* parent, int x, int y, int w, uint32_t color, lv_label_long_mode_t mode) {
        lv_obj_t* l = lv_label_create(parent);
        lv_obj_set_pos(l, x, y);
        if (w > 0) lv_obj_set_width(l, w);
        lv_label_set_long_mode(l, mode);
        lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
        lv_label_set_text(l, "");
        return l;
    }
    void CreatePlayerUi(lv_obj_t* scr) {
        mp_layout_ = music_ui::MakeLayout(width_, height_);
        const auto& L = mp_layout_;
        mp_box_ = lv_obj_create(scr);
        lv_obj_remove_style_all(mp_box_);
        lv_obj_set_size(mp_box_, width_, height_);
        lv_obj_set_pos(mp_box_, 0, 0);
        lv_obj_remove_flag(mp_box_, LV_OBJ_FLAG_SCROLLABLE);
        mp_top_l_ = MpLabel(mp_box_, L.vol_x, -1, 40, 0xFFFFFF, LV_LABEL_LONG_CLIP);   // am luong
        mp_clock_l_ = MpLabel(mp_box_, width_ - 41, -1, 38, 0xFFFFFF, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(mp_clock_l_, LV_TEXT_ALIGN_RIGHT, 0);
        mp_title_l_ = MpLabel(mp_box_, L.text_x, L.title_y, L.text_w, 0xFFFFFF, LV_LABEL_LONG_SCROLL_CIRCULAR);
        mp_artist_l_ = MpLabel(mp_box_, L.text_x, L.artist_y, L.text_w, 0x9A9A9A, LV_LABEL_LONG_DOT);
        mp_t0_l_ = MpLabel(mp_box_, L.bar_x0 - 2, L.time_y, width_ / 2 - 4, 0xDCE1EB, LV_LABEL_LONG_CLIP);
        mp_t1_l_ = MpLabel(mp_box_, width_ / 2, L.time_y, L.bar_x1 + 2 - width_ / 2, 0xDCE1EB, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(mp_t1_l_, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_add_flag(mp_box_, LV_OBJ_FLAG_HIDDEN);
    }
    // Moi nhan chu chi 1 dong (DOT/CLIP can chieu cao co dinh, neu khong se xuong dong)
    void FixPlayerLabelHeights(const lv_font_t* font) {
        const int lh = lv_font_get_line_height(font);
        for (auto* l : {mp_top_l_, mp_clock_l_, mp_title_l_, mp_artist_l_, mp_t0_l_, mp_t1_l_}) lv_obj_set_height(l, lh);
    }
    static std::string Mmss(int s) {
        char b[12];
        snprintf(b, sizeof(b), "%02d:%02d", std::max(0, s) / 60 % 100, std::max(0, s) % 60);
        return b;
    }
    // Duoi khoa LVGL: bat/tat lop chu va cap nhat noi dung
    void UpdatePlayerUi(bool show, int64_t now_ms) {
        if (mp_box_ == nullptr) return;
        if (show != mp_shown_) {
            mp_shown_ = show;
            if (show) {
                auto theme = static_cast<LvglTheme*>(current_theme_);
                if (theme != nullptr && theme->text_font() != nullptr) {
                    lv_obj_set_style_text_font(mp_box_, theme->text_font()->font(), 0);
                    FixPlayerLabelHeights(theme->text_font()->font());
                }
                lv_obj_move_foreground(mp_box_);
                lv_obj_remove_flag(mp_box_, LV_OBJ_FLAG_HIDDEN);
                mp_last_sec_ = -1;
            } else {
                lv_obj_add_flag(mp_box_, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (!show) return;
        std::string song, artist, top;
        int dur;
        bool live, dirty;
        int64_t start;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            dirty = mp_dirty_;
            mp_dirty_ = false;
            song = mp_song_; artist = mp_artist_; top = mp_top_;
            dur = mp_duration_; live = mp_live_; start = mp_start_ms_;
        }
        if (dirty) {
            lv_label_set_text(mp_title_l_, song.c_str());
            lv_label_set_text(mp_artist_l_, artist.c_str());
            mp_last_sec_ = -1;
        }
        const int sec = int((now_ms - start) / 1000);
        if (sec != mp_last_sec_) {
            mp_last_sec_ = sec;
            time_t now = time(nullptr);
            struct tm tm_now;
            localtime_r(&now, &tm_now);
            char hm[8];
            snprintf(hm, sizeof(hm), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
            lv_label_set_text(mp_clock_l_, now > 1700000000 ? hm : "");
            auto* codec = Board::GetInstance().GetAudioCodec();
            lv_label_set_text(mp_top_l_, codec ? (std::to_string(codec->output_volume()) + "%").c_str() : "");
            auto& wifi = WifiManager::GetInstance();
            const int rssi = wifi.IsConnected() ? wifi.GetRssi() : -127;
            mp_wifi_ = rssi >= -55 ? 3 : rssi >= -67 ? 2 : rssi >= -80 ? 1 : 0;
            lv_label_set_text(mp_t0_l_, Mmss(dur > 0 ? std::min(sec, dur) : sec).c_str());
            lv_label_set_text(mp_t1_l_, live ? "LIVE" : dur > 0 ? Mmss(dur).c_str() : "--:--");
        }
    }
    std::atomic<bool> show_status_bar_{true};
    std::mutex qr_mutex_;
    std::string qr_text_;
    std::atomic<int64_t> qr_until_ms_{0};

    // Ma QR den tren nen trang, chua dong tren cho thanh trang thai (hien dia chi)
    bool DrawQr(uint16_t* buf) {
        static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
        static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
        std::string text;
        {
            std::lock_guard<std::mutex> lock(qr_mutex_);
            text = qr_text_;
        }
        // Chu hoa + so: ma QR nho hon (che do alphanumeric), o to hon tren man nho
        if (text.rfind("http://", 0) == 0 && text.find_first_not_of("0123456789.:/", 7) == std::string::npos)
            text.replace(0, 7, "HTTP://");
        if (text.empty() ||
            !qrcodegen_encodeText(text.c_str(), temp, qr, qrcodegen_Ecc_LOW, 1, 6, qrcodegen_Mask_AUTO, true))
            return false;
        const int size = qrcodegen_getSize(qr);
        const int top = 18;
        const int avail_h = height_ - top;
        const int scale = std::max(1, std::min(width_, avail_h) / (size + 4));
        const int code = size * scale, quiet = 2 * scale;
        const int ox = (width_ - code) / 2, oy = top + (avail_h - code) / 2;
        for (int i = 0; i < width_ * height_; i++) buf[i] = 0;
        for (int y = oy - quiet; y < oy + code + quiet; y++)
            for (int x = ox - quiet; x < ox + code + quiet; x++)
                if (x >= 0 && y >= 0 && x < width_ && y < height_) buf[y * width_ + x] = 0xFFFF;
        for (int my = 0; my < size; my++)
            for (int mx = 0; mx < size; mx++) {
                if (!qrcodegen_getModule(qr, mx, my)) continue;
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++) {
                        int y = oy + my * scale + dy, x = ox + mx * scale + dx;
                        if (x < width_ && y < height_) buf[y * width_ + x] = 0x0000;
                    }
            }
        return true;
    }

    lv_obj_t* face_canvas_ = nullptr;
    uint16_t* face_buf_ = nullptr;    // canvas (RAM trong), LVGL doc khi flush
    uint16_t* back_buf_ = nullptr;    // ve vao day trong task rieng, xong moi chep sang face_buf_
    bool face_idle_ = false;           // khung vua ve giong het khung truoc
    // Anh/GIF thay cho mat (chi trong RAM, khoi dong lai la ve mat cu)
    uint16_t* img_px_ = nullptr;
    int img_frames_ = 0, img_ms_ = 100;
    // Bo bieu cam: img_map_[expr] = khung cho tung bieu cam (-1 = chay lap nhu GIF), img_listen_ = khung khi dang nghe
    int img_map_[face::kExprCount] = {-1};
    int img_listen_ = -1;
    int64_t img_t0_ms_ = 0;
    int64_t face_last_us_ = 0;
    int64_t face_cost_us_ = 0;
    int face_frames_ = 0;

    void SetupFace() {
        Settings settings("face", false);
        const int kDefaultStyle = face::kStyleCount + 1;   // mat OLED "hoat hinh"
        int style = settings.GetInt("style", kDefaultStyle);
        face_.style = (style >= 0 && style < StyleCount()) ? style : kDefaultStyle;
        show_status_bar_ = settings.GetBool("status", true);
        // Man 1.54": mac dinh man cho "Bang tin"; man khac: dong ho don gian
        idle_bg_ = std::clamp(int(settings.GetInt("idle_bg", wallpaper::kHasDash ? wallpaper::DashKind() : 0)), 0,
                              wallpaper::Count() - 1);
        int color = settings.GetInt("color", face::kColorAuto);
        face_.color = (color >= 0 && color < face::kColorCount) ? color : face::kColorAuto;
        int size = settings.GetInt("size", 2);   // mac dinh mat to
        face_.size = (size >= 0 && size < face::kSizeCount) ? size : 2;

        size_t bytes = size_t(width_) * height_ * sizeof(uint16_t);
        // PSRAM: RAM trong khong du (40 KB); LcdDisplay da co bo dem DMA trung gian khi flush tu PSRAM
        face_buf_ = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (face_buf_ == nullptr) {
            face_buf_ = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
        if (face_buf_ == nullptr) {
            ESP_LOGE(kTag, "face buffer alloc failed");
            return;
        }
        memset(face_buf_, 0, bytes);

        DisplayLockGuard lock(this);
        lv_obj_t* scr = lv_screen_active();
        face_canvas_ = lv_canvas_create(scr);
        lv_canvas_set_buffer(face_canvas_, face_buf_, width_, height_, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(face_canvas_, 0, 0);
        // Ngay tren nen (container_), duoi emoji/anh camera/thanh trang thai
        lv_obj_move_to_index(face_canvas_, container_ != nullptr ? lv_obj_get_index(container_) + 1 : 0);
        if (emoji_box_ != nullptr) lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        CreatePlayerUi(scr);
        // Ten khu vuc thoi tiet tren man dong ho (phong tieng Viet co dau, khung ve 1 bit khong co)
        weather_label_ = lv_label_create(scr);
        lv_label_set_text(weather_label_, "");
        lv_obj_add_flag(weather_label_, LV_OBJ_FLAG_HIDDEN);

        back_buf_ = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (back_buf_ == nullptr) {
            ESP_LOGE(kTag, "face back buffer alloc failed");
            return;
        }
        face_last_us_ = esp_timer_get_time();
        // Ve mat o task rieng (uu tien thap) de LVGL va lenh tu trang web khong phai cho.
        // Khong ghim nhan: LVGL, AFE, opus deu o nhan 1, nhan 0 thuong ranh > 90% (do bang "diag cpu")
        xTaskCreatePinnedToCoreWithCaps([](void* arg) { static_cast<CarDisplay*>(arg)->FaceLoop(); }, "face",
                                        8192, this, 1, nullptr, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_LOGI(kTag, "Face engine ready, style %s", StyleNameOf(face_.style));
    }

    void FaceLoop() {
        TickType_t last = xTaskGetTickCount();
        while (true) {
            FaceTick();
            // ~25 khung/giay; khung vua roi khong doi gi (mat dung yen) thi ~12 khung/giay.
            // Ve cham thi van nghi >= 10 ms de task IDLE (watchdog) va task khac chay
            const TickType_t frame = pdMS_TO_TICKS(face_idle_ ? kFaceFrameMs * 2 : kFaceFrameMs);
            if (xTaskGetTickCount() - last + pdMS_TO_TICKS(10) < frame) {
                vTaskDelayUntil(&last, frame);
            } else {
                vTaskDelay(pdMS_TO_TICKS(10) > 0 ? pdMS_TO_TICKS(10) : 1);
                last = xTaskGetTickCount();
            }
        }
    }

    // Chay trong task "face": ve vao back_buf_, roi chep sang canvas duoi khoa LVGL (vai ms)
    void FaceTick() {
        int64_t now = esp_timer_get_time();
        float dt = (now - face_last_us_) / 1e6f;
        face_last_us_ = now;
        face::State st;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            bool previewing = now < preview_until_us_;
            face_.expr = previewing ? preview_expr_ : real_expr_;
            face_.speaking = status_speaking_ || (previewing && preview_speaking_) ||
                             (music_playing_ && !face_.listening);
            st = face_;
        }
        if (status_speaking_ && on_speaking_tick_) on_speaking_tick_(real_expr_);
        // Dang phat nhac va robot ranh: man hinh phat nhac thay cho mat
        const int64_t now_ms = now / 1000;
        const bool player = st.style >= 0 && music_playing_ && now >= preview_until_us_ &&
                            Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
        float mp_progress = -1;
        if (player) {
            std::lock_guard<std::mutex> lock(face_mutex_);
            if (!mp_live_) mp_progress = mp_duration_ > 0 ? float(now_ms - mp_start_ms_) / (mp_duration_ * 1000.0f) : 0;
        }
        // Man hinh cho co hinh nen: robot ranh (khong nghe/noi/nhac) qua 1 phut, hoac dang xem thu
        bool saver_drawn = false, dash_drawn = false;
        {
            const bool idle = Application::GetInstance().GetDeviceState() == kDeviceStateIdle && !music_playing_ &&
                              now >= preview_until_us_;
            if (!idle) idle_since_ms_ = now_ms;
            const bool saver = idle_bg_ > 0 && !player && now_ms >= qr_until_ms_ &&
                               ((idle && now_ms - idle_since_ms_ > 60000) || now_ms < idle_preview_until_ms_);
            if (saver && wallpaper::IsDash(idle_bg_)) {
                saver_drawn = dash_drawn = RenderDash(back_buf_);
            } else if (saver) {
                wall_.Render(back_buf_, width_, height_, idle_bg_, now_ms);
                oled_face_.RenderClockOverlay(back_buf_, width_, height_);
                saver_drawn = true;
            }
        }
        bool img_drawn = false;
        {
            std::lock_guard<std::mutex> lock(face_mutex_);
            if (img_frames_ > 0 && !player && !saver_drawn) {
                const size_t fpx = size_t(width_) * height_;
                int f;
                if (img_map_[0] < 0) {
                    f = int(((now_ms - img_t0_ms_) / img_ms_) % img_frames_);   // GIF: chay lap
                } else {   // bo bieu cam: chon khung theo cam xuc / trang thai
                    int e = std::clamp(int(st.expr), 0, face::kExprCount - 1);
                    f = (st.listening && img_listen_ >= 0) ? img_listen_ : (img_map_[e] >= 0 ? img_map_[e] : img_map_[0]);
                }
                const uint16_t* src = img_px_ + fpx * f;
                // Dang noi: nhun nhe len xuong 2 px cho co hon
                const int dy = st.speaking ? int(std::lround(2.0f * std::sin(now_ms * 0.025f))) : 0;
                if (dy == 0) {
                    memcpy(back_buf_, src, fpx * sizeof(uint16_t));
                } else {
                    for (int y = 0; y < height_; y++) {
                        int sy = std::clamp(y - dy, 0, height_ - 1);
                        memcpy(back_buf_ + size_t(y) * width_, src + size_t(sy) * width_, size_t(width_) * sizeof(uint16_t));
                    }
                }
                img_drawn = true;
            }
        }
        if (now_ms < qr_until_ms_ && DrawQr(back_buf_)) {
            // ma QR thay cho mat (ke ca khi dang hien anh)
        } else if (saver_drawn) {
            // hinh nen + dong ho da ve o tren
        } else if (img_drawn) {
            // anh/GIF da chep vao back_buf_ o tren
        } else if (player) {
            music_r_.Render(back_buf_, mp_layout_, music_level_.load(), now_ms, mp_progress, mp_wifi_.load());
        } else if (st.style >= face::kStyleCount) {
            oled_face_.Render(back_buf_, width_, height_, st.style - face::kStyleCount, st.color, st.size);
        } else {
            anim_.Update(dt, st.expr);
            anim_.Apply(st);
            face::Render(back_buf_, width_, height_, st);
        }
        const float t_ms = now / 1000.0f;   // cot song "dang nghe" chi hien tren OLED 0.91" phu
        // Chi chep va bao LVGL ve lai vung thay doi so voi khung truoc: mat dung yen thi LVGL
        // khong phai ve lai ca man va khong day 40 KB qua SPI moi khung (truoc day chiem ~45% nhan 1).
        // Chi task nay ghi face_buf_, nen so sanh ngoai khoa duoc.
        const int W = width_, H = height_;
        int dy0 = -1, dy1 = -1, dx0 = W, dx1 = -1;
        for (int y = 0; y < H; y++) {
            const uint16_t* a = back_buf_ + size_t(y) * W;
            const uint16_t* b = face_buf_ + size_t(y) * W;
            if (memcmp(a, b, size_t(W) * sizeof(uint16_t)) == 0) continue;
            if (dy0 < 0) dy0 = y;
            dy1 = y;
            int l = 0;
            while (l < W && a[l] == b[l]) l++;
            int r = W - 1;
            while (r > l && a[r] == b[r]) r--;
            dx0 = std::min(dx0, l);
            dx1 = std::max(dx1, r);
        }
        face_idle_ = dy0 < 0;
        {
            DisplayLockGuard lock(this);
            if (dy0 >= 0) {
                for (int y = dy0; y <= dy1; y++)
                    memcpy(face_buf_ + size_t(y) * W + dx0, back_buf_ + size_t(y) * W + dx0,
                           size_t(dx1 - dx0 + 1) * sizeof(uint16_t));
                lv_area_t c;
                lv_obj_get_coords(face_canvas_, &c);
                lv_area_t d = {lv_coord_t(c.x1 + dx0), lv_coord_t(c.y1 + dy0), lv_coord_t(c.x1 + dx1), lv_coord_t(c.y1 + dy1)};
                lv_obj_invalidate_area(face_canvas_, &d);
            }
            // OLED phu: dang nghe thi dong 2 la cot song thay cho chu
            if (oled_bars_[0] != nullptr) {
                bool show = st.listening;
                if (show != bars_shown_) {
                    bars_shown_ = show;
                    for (auto* b : oled_bars_) {
                        if (show) lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
                        else lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
                    }
                    if (oled_text_ != nullptr) {
                        if (show) lv_obj_add_flag(oled_text_, LV_OBJ_FLAG_HIDDEN);
                        else lv_obj_remove_flag(oled_text_, LV_OBJ_FLAG_HIDDEN);
                    }
                }
                if (show) {
                    for (int i = 0; i < kBars; i++) {
                        int bh = std::max(2, int(BarLevel(i, t_ms) * 14));
                        lv_obj_set_size(oled_bars_[i], 5, bh);
                        lv_obj_set_y(oled_bars_[i], kOledH - 1 - bh);
                    }
                }
            }
            // Thanh trang thai cua xiaozhi (WiFi, pin, gio/chu trang thai): an khi dang hien dong ho
            // hoac khi nguoi dung tat; thong bao (vd dia chi trang quan ly) van hien.
            UpdatePlayerUi(player, now_ms);
            UpdateWeatherLabel((st.style >= face::kStyleCount || saver_drawn) && !player && !dash_drawn);
            bool clock = (st.style >= face::kStyleCount && oled_face_.clock_shown()) || player || saver_drawn;
            bool notify = notification_label_ != nullptr && !lv_obj_has_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
            bool show_top = show_status_bar_ && !clock;
            bool show_status = show_top || notify;
            if (top_bar_ != nullptr && show_top == lv_obj_has_flag(top_bar_, LV_OBJ_FLAG_HIDDEN)) {
                if (show_top) lv_obj_remove_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            if (status_bar_ != nullptr && show_status == lv_obj_has_flag(status_bar_, LV_OBJ_FLAG_HIDDEN)) {
                if (show_status) lv_obj_remove_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
            }
        }

        face_cost_us_ += esp_timer_get_time() - now;
        if (++face_frames_ == 100) {
            ESP_LOGI(kTag, "face render avg %d ms/frame", int(face_cost_us_ / 100 / 1000));
            face_frames_ = 0;
            face_cost_us_ = 0;
        }
    }

    // ---- Man cho "Bang tin" (man 1.54"): ve lai vao dash_cache_ chi khi noi dung doi (moi giay)
    dash::Renderer* dash_ = nullptr;
    uint16_t* dash_cache_ = nullptr;
    dash::Info dash_last_;
    bool dash_cached_ = false;
    time_t dash_epoch_ = 0;
    int dash_lunar_key_ = 0;
    lunar::Date dash_lunar_;
    int dash_tet_ = 0;

    bool RenderDash(uint16_t* out) {
        if (!wallpaper::kHasDash || !((width_ == 240 && height_ == 240) || (width_ == 160 && height_ == 128))) return false;
        const size_t npx = size_t(width_) * height_;
        if (dash_ == nullptr) {
#if ROBOT_TFT240
            extern const uint8_t kDashStart[] asm("_binary_dash_bin_start");
            extern const uint8_t kDashEnd[] asm("_binary_dash_bin_end");
            dash_ = new dash::Renderer(kDashStart, size_t(kDashEnd - kDashStart));
#elif !ROBOT_TFT144 && !CONFIG_AIMAKER_ROBOT_OLED13
            extern const uint8_t kDashStart[] asm("_binary_dash160_bin_start");
            extern const uint8_t kDashEnd[] asm("_binary_dash160_bin_end");
            dash_ = new dash::Renderer(kDashStart, size_t(kDashEnd - kDashStart));
#endif
            dash_cache_ = static_cast<uint16_t*>(heap_caps_malloc(npx * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (dash_ == nullptr || !dash_->ok() || dash_cache_ == nullptr) return false;
        const time_t epoch = time(nullptr);
        if (!dash_cached_ || epoch != dash_epoch_) {   // gom so lieu 1 lan/giay
            dash_epoch_ = epoch;
            dash::Info in;
            struct tm t;
            localtime_r(&epoch, &t);
            in.time_ok = epoch > 1700000000;
            if (in.time_ok) {
                in.hh = t.tm_hour; in.mm = t.tm_min; in.ss = t.tm_sec;
                in.wday = t.tm_wday; in.day = t.tm_mday; in.month = t.tm_mon + 1;
                const int key = (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
                if (key != dash_lunar_key_) {   // lich am: tinh lai khi sang ngay moi
                    dash_lunar_key_ = key;
                    dash_lunar_ = lunar::FromSolar(t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
                    dash_tet_ = lunar::DaysToTet(t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
                }
                in.lday = dash_lunar_.day; in.lmonth = dash_lunar_.month; in.lleap = dash_lunar_.leap;
                in.tet_days = dash_tet_;
            }
            auto& wifi = WifiManager::GetInstance();
            const int rssi = wifi.IsConnected() ? wifi.GetRssi() : -127;
            in.wifi = rssi >= -55 ? 3 : rssi >= -67 ? 2 : rssi >= -80 ? 1 : 0;
            auto& ws = weather::Service::Get();
            const weather::Data wd = ws.data();
            in.weather_ok = wd.ok;
            if (wd.ok) {
                in.is_day = wd.day;
                in.icon = weather::IconOf(wd.code);
                in.temp = int(std::lround(wd.temp));
                in.rain_pct = wd.rain[0];
                std::string d = weather::CodeText(wd.code);
                // Viet hoa chu dau (chu thuong tieng Viet: viet hoa bang bang nho)
                static const char* kLo[] = {"t", "í", "n", "s", "m", "c", "k"};
                static const char* kUp[] = {"T", "Í", "N", "S", "M", "C", "K"};
                for (int i = 0; i < 7; i++)
                    if (d.rfind(kLo[i], 0) == 0) { d = kUp[i] + d.substr(strlen(kLo[i])); break; }
                snprintf(in.wdesc, sizeof(in.wdesc), "%s", d.c_str());
            }
            const auto& city = ws.city_info();
            snprintf(in.city, sizeof(in.city), "%s", city.name);
            snprintf(in.city_short, sizeof(in.city_short), "%s", weather::ShortName(city).c_str());
            auto& mood = RobotMood::Get();
            in.mood = mood.kind();
            in.mood_pct = mood.bar_pct();
            in.bond = mood.level();
            if (!dash_cached_ || memcmp(&in, &dash_last_, sizeof(in)) != 0) {
                dash_->Render(dash_cache_, width_, height_, in);
                dash_last_ = in;
                dash_cached_ = true;
            }
        }
        memcpy(out, dash_cache_, npx * 2);
        return true;
    }

    // Font chu co the doi khi assets nap xong, nen lay lai tu theme moi lan
    wallpaper::Painter wall_;
    std::atomic<int> idle_bg_{0};
    std::atomic<int64_t> idle_preview_until_ms_{0};
    int64_t idle_since_ms_ = 0;
    lv_obj_t* weather_label_ = nullptr;
    std::string weather_city_shown_;
    int weather_lw_ = 0, weather_lh_ = 0;
    uint16_t weather_color_ = 0;

    // Goi trong khoa man hinh, sau khi oled_face_ ve xong khung nay
    void UpdateWeatherLabel(bool oled_style) {
        if (weather_label_ == nullptr) return;
        int xe = 0, wy = 0, roww = 0;
        if (!oled_style || !oled_face_.weather_row(&xe, &wy, &roww)) {
            if (!lv_obj_has_flag(weather_label_, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(weather_label_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        const int sc = oled_face_.scale(), cw = oled_face_.canvas_w(), ch = oled_face_.canvas_h();
        const int ox = (width_ - cw * sc) / 2, oy = (height_ - ch * sc) / 2;
        const int gap = 3;
        const auto& city = weather::Service::Get().city_info();
        if (weather_city_shown_ != city.id) {   // doi thanh pho: chon ten day du hay ten ngan cho vua 1 hang
            auto theme = static_cast<LvglTheme*>(current_theme_);
            if (theme == nullptr || theme->text_font() == nullptr) return;
            const lv_font_t* font = theme->text_font()->font();
            lv_obj_set_style_text_font(weather_label_, font, 0);
            std::string text = city.name;
            lv_point_t sz;
            lv_text_get_size(&sz, text.c_str(), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (roww + gap + (sz.x + sc - 1) / sc > cw - 2) {
                text = weather::ShortName(city);
                lv_text_get_size(&sz, text.c_str(), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            }
            lv_label_set_text(weather_label_, text.c_str());
            weather_lw_ = sz.x;
            weather_lh_ = sz.y;
            weather_city_shown_ = city.id;
        }
        const int lwc = (weather_lw_ + sc - 1) / sc;
        const bool inline_fit = roww + gap + lwc <= cw - 2;   // vua 1 hang: bieu tuong, nhiet do, ten
        oled_face_.SetWeatherExtra(inline_fit ? gap + lwc : 0);
        int x, y;
        if (inline_fit) {
            x = ox + (xe + gap) * sc;
            y = oy + (wy + 2) * sc + (7 * sc - weather_lh_) / 2;   // giua chieu cao chu nhiet do
        } else {   // khong vua: xuong dong ngay duoi, can giua
            x = (width_ - weather_lw_) / 2;
            y = oy + (wy + 12) * sc;   // vua khit man 128 px (1.44")
        }
        if (lv_obj_get_x(weather_label_) != x || lv_obj_get_y(weather_label_) != y) lv_obj_set_pos(weather_label_, x, y);
        const uint16_t c = oled_face_.lit_color();
        if (c != weather_color_) {
            weather_color_ = c;
            lv_obj_set_style_text_color(weather_label_,
                lv_color_make(uint8_t((c >> 11) << 3), uint8_t(((c >> 5) & 63) << 2), uint8_t((c & 31) << 3)), 0);
        }
        if (lv_obj_has_flag(weather_label_, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(weather_label_, LV_OBJ_FLAG_HIDDEN);
    }

    void ApplyOledFont() {
        auto theme = static_cast<LvglTheme*>(current_theme_);
        if (theme == nullptr || theme->text_font() == nullptr) return;
        const lv_font_t* font = theme->text_font()->font();
        lv_obj_set_style_text_font(oled_status_, font, 0);
        lv_obj_set_style_text_font(oled_text_, font, 0);
    }
};
