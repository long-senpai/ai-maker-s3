// Robot V2 ban OLED 1.3" (CONFIG_AIMAKER_ROBOT_OLED13): mat robot ve bang Oled13Face (giong robot V1),
// boc lai voi dung cac ham ma board dang goi tren CarDisplay (web, nhac, chat, cu dong, QR)
// de phan con lai cua board khong phai doi.
#pragma once

#include <sdkconfig.h>
#if CONFIG_AIMAKER_ROBOT_OLED13

#include "oled13_face.h"
#include "face_engine.h"
#include "oled_face_driver.h"
#include "application.h"

#include <esp_timer.h>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

class Oled13CarDisplay : public Oled13Face {
public:
    struct ChatLine { bool user; std::string text; };

    Oled13CarDisplay(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel)
        : Oled13Face(io, panel, 128, 64, true, true) {
        // Cam xuc cua cau tra loi -> robot cu dong (ma cam xuc cua face_engine ma CarMotor hieu)
        SetMoodListener([this](oface::Mood m) {
            last_expr_ = ToExpr(m);
            if (on_expression_ && last_expr_ != face::kNeutral) on_expression_(last_expr_);
        });
        SetChatListener([this](const char* role, const char* content) {
            std::lock_guard<std::mutex> lock(chat_mutex_);
            chat_.push_back({strcmp(role, "user") == 0, content});
            while (chat_.size() > 40) chat_.pop_front();
            chat_ver_++;
        });
        // Lac nhe khi dang noi (CarDisplay goi moi khung hinh; o day 5 lan/giay)
        esp_timer_create_args_t a = {};
        a.callback = [](void* arg) { static_cast<Oled13CarDisplay*>(arg)->SpeakTick(); };
        a.arg = this;
        a.name = "oled_speak";
        esp_timer_create(&a, &speak_timer_);
        esp_timer_start_periodic(speak_timer_, 200 * 1000);
    }

    using Oled13Face::CopyFrame;   // giu ca ban goc (128x64 1 bit) ben canh ban RGB565 cho web
    using Oled13Face::ShowQr;

    // ---- cung ten ham voi CarDisplay ----
    void AttachOled(i2c_master_bus_handle_t) {}   // OLED 1.3" la man chinh, khong co OLED 0.91" phu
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
    void PreviewExpression(const char* name, int ms = 3500) {
        const bool talking = strcmp(name, "speaking") == 0;
        PreviewMood(talking ? oface::Mood::Neutral : oface::MoodFromName(name), talking, ms);
    }
    // Khung hinh cho trang web (RGB565): OLED 128x64 -> chu xanh tren nen den
    bool CopyFrame(std::vector<uint16_t>* out, int* w, int* h) {
        std::vector<uint8_t> px;
        bool inv = false;
        Oled13Face::CopyFrame(&px, &inv);
        if (px.size() < 128 * 64) return false;
        out->resize(128 * 64);
        for (size_t i = 0; i < out->size(); i++) (*out)[i] = ((px[i] != 0) != inv) ? 0x6D7F : 0x0000;
        *w = 128;
        *h = 64;
        return true;
    }
    void SetMusicInfo(const std::string&, const std::string&, const std::string&, int, int, int, bool) {}
    void SetExpressionCallback(std::function<void(int)> cb) { on_expression_ = std::move(cb); }
    void SetSpeakingTick(std::function<void(int)> cb) { on_speaking_tick_ = std::move(cb); }
    void ShowQr(const std::string& text, int duration_ms = 60000) {
        qr_until_ms_ = esp_timer_get_time() / 1000 + duration_ms;
        Oled13Face::ShowQr(text, "", duration_ms);
    }
    void HideQr() {
        qr_until_ms_ = 0;
        Oled13Face::HideQr();
    }
    bool QrShown() const { return esp_timer_get_time() / 1000 < qr_until_ms_; }

    // Kieu mat: so thu tu chung voi CarDisplay (sau cac kieu SDF la 4 kieu OLED). OLED chi ve duoc 4 kieu nay.
    int GetFaceStyle() { return face::kStyleCount + int(GetConfig().style); }
    void SetFaceStyle(int style) {
        int s = style - face::kStyleCount;
        if (s < 0 || s >= OledFaceDriver::kStyles) s = 1;   // kieu SDF mau -> hoat hinh
        Config c = GetConfig();
        c.style = oface::Style(s);
        SetConfig(c);
    }
    int GetFaceColor() const { return 0; }   // OLED trang den
    void SetFaceColor(int) {}
    int GetFaceSize() const { return 2; }
    void SetFaceSize(int) {}
    bool GetStatusBar() { return GetConfig().status_line; }
    void SetStatusBar(bool show) {
        Config c = GetConfig();
        c.status_line = show;
        SetConfig(c);
    }

private:
    std::function<void(int)> on_expression_, on_speaking_tick_;
    std::mutex chat_mutex_;
    std::deque<ChatLine> chat_;
    int chat_ver_ = 0;
    int64_t qr_until_ms_ = 0;
    esp_timer_handle_t speak_timer_ = nullptr;
    std::atomic<int> last_expr_{face::kNeutral};

    void SpeakTick() {
        if (on_speaking_tick_ && Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking)
            on_speaking_tick_(last_expr_);
    }
    static int ToExpr(oface::Mood m) {
        switch (m) {
            case oface::Mood::Happy: case oface::Mood::Laughing: return face::kHappy;
            case oface::Mood::Sad: return face::kSad;
            case oface::Mood::Angry: return face::kAngry;
            case oface::Mood::Surprised: return face::kSurprised;
            case oface::Mood::Love: return face::kLove;
            case oface::Mood::Sleepy: return face::kSleepy;
            case oface::Mood::Thinking: return face::kThinking;
            case oface::Mood::Confused: return face::kConfused;
            default: return face::kNeutral;
        }
    }
};

#endif  // CONFIG_AIMAKER_ROBOT_OLED13
