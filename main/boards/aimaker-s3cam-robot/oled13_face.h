// OLED display that shows an animated face instead of the stock emoji layout.
// The face follows the device state (listening, thinking, speaking) and the
// emotion the xiaozhi server attaches to each reply. While the board is
// configuring WiFi, activating or upgrading, the stock layout comes back so
// those instructions stay readable.
#pragma once

#include <sdkconfig.h>

#include "display/oled_display.h"
#include "oled_face.h"
#include "oled13_ui.h"
#include "device_state.h"

#include <atomic>
#include <functional>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class Oled13Face : public OledDisplay, public FaceUi {
public:
    using Config = FaceConfig;

    Oled13Face(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height,
                bool mirror_x, bool mirror_y);

    void SetupUI() override;
    bool SetEmotion(const char* emotion) override;
    void SetChatMessage(const char* role, const char* content) override;

    Config GetConfig() override;
    // Applies and stores the settings in NVS.
    void SetConfig(const Config& config) override;
    // Shows one mood for a few seconds (used by the settings page).
    void PreviewMood(oface::Mood mood, bool talking = false, int duration_ms = 4000) override;
    // Full-screen page with version, IP and the phone microphone address.
    void ShowInfo(const std::string& ip, int duration_ms = 15000) override;
    // Full-screen QR code (hint: a few characters shown left of it), for duration_ms or until
    // HideQr(). While WiFi is being configured the screen shows its own
    // QR codes (join the hotspot, then open the setup page) instead.
    void ShowQr(const std::string& payload, const std::string& hint = "", int duration_ms = 60000) override;
    void HideQr() override { qr_until_ms_ = 0; }
    // Music mode: dancing face, level meter, notes and the song title
    // scrolling at the bottom. The idle clock waits while a song plays.
    void SetMusic(bool playing, const std::string& title) override;
    // Loudness of the song being played, 0..1 (any task).
    void SetMusicLevel(float level) override { music_level_ = level; }
    // The face as last sent to the screen: 128x64, one byte per pixel
    // (non-zero = lit before inversion). *inverted: Config::invert.
    void CopyFrame(std::vector<uint8_t>* pixels, bool* inverted) override;
    // Goi khi cau tra loi doi cam xuc (khong goi cho neutral): robot cu dong theo.
    void SetMoodListener(std::function<void(oface::Mood)> listener) override { mood_listener_ = std::move(listener); }
    // Called with every chat line ("user" heard, "assistant" reply).
    void SetChatListener(std::function<void(const char* role, const char* content)> listener) override {
        chat_listener_ = std::move(listener);
    }
    // Battery percent for the corner indicator, -1 = no battery sensing.
    void SetBattery(int percent) override { battery_ = percent; }

private:
    static void TimerCallback(lv_timer_t* timer);
    void Tick();
    void UpdateAnim(int64_t now, oface::Mood mood);
    void PushFrame();
    void DrawMusicFrame(int64_t now, const Config& cfg, const oface::Rect& area);
    void ApplyBrightness(int brightness);
    void ApplyFlip(bool flip);
    void OutlineFrame();
    void DrawIndicators(int64_t now);
    void LoadConfig();
    bool UpdateQr(int64_t now, DeviceState state);
    void DrawQr(const std::string& payload);

    esp_lcd_panel_io_handle_t io_;
    esp_lcd_panel_handle_t panel_handle_;
    std::atomic<bool> invert_{false};
    std::atomic<int> battery_{-1};
    std::function<void(const char*, const char*)> chat_listener_;
    int rssi_ = 0;              // last WiFi signal read, 0 = not connected
    int64_t rssi_read_ms_ = 0;
    bool mirror_x_, mirror_y_;
    std::mutex config_mutex_;
    Config config_;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* canvas_ = nullptr;
    lv_obj_t* subtitle_label_ = nullptr;
    lv_obj_t* info_box_ = nullptr;
    lv_obj_t* info_title_ = nullptr;
    lv_obj_t* qr_box_ = nullptr;
    lv_obj_t* qr_canvas_ = nullptr;
    lv_obj_t* qr_hint_ = nullptr;
    uint16_t* qr_buf_ = nullptr;
    std::string qr_shown_;  // payload on screen, timer task only
    lv_timer_t* timer_ = nullptr;
    uint16_t* canvas_buf_ = nullptr;

    oface::Canvas frame_;
    std::vector<uint8_t> shown_;  // guarded by shown_mutex_
    std::mutex shown_mutex_;
    bool force_push_ = true;

    // Written from other tasks.
    std::atomic<int> last_emotion_{0};
    std::atomic<int64_t> last_emotion_ms_{0};
    std::atomic<bool> user_spoke_{false};
    std::atomic<int> preview_mood_{0};
    std::atomic<bool> preview_talking_{false};
    std::atomic<int64_t> preview_until_ms_{0};
    std::atomic<int64_t> info_until_ms_{0};
    std::atomic<int64_t> qr_until_ms_{0};
    std::mutex qr_mutex_;
    std::string qr_payload_, qr_hint_text_;  // guarded by qr_mutex_
    std::atomic<bool> has_subtitle_{false};
    std::atomic<bool> music_{false};
    std::atomic<float> music_level_{0};
    std::mutex music_mutex_;
    std::string music_title_;
    bool music_title_dirty_ = false;  // guarded by music_mutex_
    float music_smooth_ = 0;          // timer task only
    bool music_shown_ = false;        // timer task only

    // Timer task only.
    oface::Anim anim_;
    int64_t last_tick_ms_ = 0;
    int64_t blink_at_ms_ = -1000;
    int64_t next_blink_ms_ = 1500;
    int64_t next_look_ms_ = 0;
    float target_gx_ = 0, target_gy_ = 0;
    bool was_speaking_ = false;
    int64_t speak_start_ms_ = 0;
    int64_t speak_end_ms_ = -100000;
    oface::Mood session_mood_ = oface::Mood::Neutral;
    std::function<void(oface::Mood)> mood_listener_;
    int64_t next_twitch_ms_ = 0;
    float tw_sy_ = 1, tw_sx_ = 1, tw_dy_ = 0;
    bool tw_slit_ = false;
    int64_t idle_since_ms_ = 0;
    bool was_idle_ = false;
};
