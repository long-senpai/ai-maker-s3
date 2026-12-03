// Mat robot tren OLED 1.3" SH1106 cho Robot V2 (ban build aimaker-s3cam-robot-oled13).
// Chep tu aimaker-s3-webmic/face_display.cc, doi namespace face -> oface (V2 da co face:: cua face_engine).
#include <sdkconfig.h>
#if CONFIG_AIMAKER_ROBOT_OLED13
#include "oled13_face.h"

#include "application.h"
#include "config.h"
#include "settings.h"
#include "wifi_manager.h"

#include <src/libs/qrcode/qrcodegen.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <cstring>
#include <ctime>

#define TAG "Oled13Face"

namespace {

constexpr int kWidth = 128;
constexpr int kHeight = 64;
constexpr int kStatusHeight = 16;
constexpr int kSubtitleHeight = 15;
constexpr int kFrameMs = 100;          // ~10 fps; a full I2C frame takes ~90 ms at 100 kHz
constexpr int kMoodLingerMs = 2500;    // keep the reply's mood a moment after speaking
constexpr uint16_t kPixelOn = 0x0000;  // the mono LVGL port lights black pixels
constexpr uint16_t kPixelOff = 0xFFFF;

int64_t NowMs() { return esp_timer_get_time() / 1000; }

float RandomUnit() { return (esp_random() & 0xFFFF) / 65535.0f; }

}  // namespace

Oled13Face::Oled13Face(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width,
                         int height, bool mirror_x, bool mirror_y)
    : OledDisplay(panel_io, panel, width, height, mirror_x, mirror_y), io_(panel_io), panel_handle_(panel), mirror_x_(mirror_x), mirror_y_(mirror_y),
      frame_(kWidth, kHeight) {
    LoadConfig();
    if (GetConfig().flip) ApplyFlip(true);
    invert_ = GetConfig().invert;
}

// 180 degrees = both mirrors swapped; the panel does it, LVGL is unaware.
void Oled13Face::ApplyFlip(bool flip) {
    if (panel_handle_ == nullptr) return;
    if (esp_lcd_panel_mirror(panel_handle_, flip ? !mirror_x_ : mirror_x_, flip ? !mirror_y_ : mirror_y_) != ESP_OK) {
        ESP_LOGW(TAG, "Failed to flip the screen");
    }
}

// WiFi bars and a battery in the top right corner, 7 px tall. The battery
// stays empty when nothing measures it.
void Oled13Face::DrawIndicators(int64_t now) {
    if (now - rssi_read_ms_ > 2000) {
        rssi_read_ms_ = now;
        auto& wifi = WifiManager::GetInstance();
        rssi_ = wifi.IsConnected() ? wifi.GetRssi() : 0;
    }
    const int battery = battery_;
    // From the right: battery 12 px, gap 4, WiFi 7 px.
    const int width = 7 + 4 + 12;
    int x = kWidth - width;
    for (int yy = 0; yy < 8; yy++) {  // clear a box so it reads over the face
        for (int xx = x - 2; xx < kWidth; xx++) frame_.Set(xx, yy, false);
    }
    // WiFi: four bars, lit by signal strength.
    int bars = rssi_ == 0 ? 0 : rssi_ >= -55 ? 4 : rssi_ >= -65 ? 3 : rssi_ >= -75 ? 2 : 1;
    for (int b = 0; b < 4; b++) {
        int h = 2 + b * 5 / 3;  // 2, 3, 5, 7
        for (int yy = 7 - h; yy < 7; yy++) {
            if (b < bars || yy == 6) frame_.Set(x + b * 2, yy, true);
        }
    }
    if (rssi_ == 0) {  // not connected: a small x over the bars
        for (int i = 0; i < 3; i++) {
            frame_.Set(x + 4 + i, i, true);
            frame_.Set(x + 6 - i, i, true);
        }
    }
    x += 7 + 4;
    // Battery: 11x7 outline, nub on the right, fill by percent.
    for (int xx = 0; xx < 11; xx++) {
        frame_.Set(x + xx, 0, true);
        frame_.Set(x + xx, 6, true);
    }
    for (int yy = 0; yy < 7; yy++) {
        frame_.Set(x, yy, true);
        frame_.Set(x + 10, yy, true);
    }
    frame_.Set(x + 11, 2, true);
    frame_.Set(x + 11, 3, true);
    frame_.Set(x + 11, 4, true);
    if (battery < 0) return;  // no battery sensing: empty outline
    int fill = (std::min(battery, 100) * 7 + 99) / 100;  // inner width 9, 1 px gap each side
    bool blink_off = battery <= 10 && (now / 500) % 2 == 0;  // nearly empty: blink
    if (!blink_off) {
        for (int xx = 0; xx < fill; xx++) {
            for (int yy = 2; yy < 5; yy++) frame_.Set(x + 2 + xx, yy, true);
        }
    }
}

// Keeps only the edge of every lit shape (2 px thick), so the eyes are drawn
// as white outlines with black inside.
void Oled13Face::OutlineFrame() {
    const std::vector<uint8_t> src = frame_.pixels();
    auto lit = [&](int x, int y) {
        return x < 0 || y < 0 || x >= kWidth || y >= kHeight ? false : src[y * kWidth + x] != 0;
    };
    constexpr int kEdge = 2;
    for (int y = 0; y < kHeight; y++) {
        for (int x = 0; x < kWidth; x++) {
            if (!src[y * kWidth + x]) continue;
            bool inside = true;
            for (int dy = -kEdge; dy <= kEdge && inside; dy++) {
                for (int dx = -kEdge; dx <= kEdge && inside; dx++) {
                    if (!lit(x + dx, y + dy)) inside = false;
                }
            }
            if (inside) frame_.Set(x, y, false);
        }
    }
}

void Oled13Face::LoadConfig() {
    Settings s("face", false);
    Config c;
    int style = s.GetInt("style", static_cast<int>(c.style));
    if (style >= 0 && style < static_cast<int>(oface::Style::Count)) c.style = static_cast<oface::Style>(style);
    c.status_line = s.GetBool("status", c.status_line);
    c.subtitle = s.GetBool("subtitle", c.subtitle);
    c.clock = s.GetBool("clock", c.clock);
    c.clock_after_s = std::clamp(static_cast<int>(s.GetInt("clock_after", c.clock_after_s)), 10, 3600);
    c.brightness = std::clamp(static_cast<int>(s.GetInt("bright", c.brightness)), 1, 100);
    c.talk_anim = s.GetBool("talk_anim", c.talk_anim);
    c.flip = s.GetBool("flip", c.flip);
    c.outline = s.GetBool("outline", c.outline);
    c.invert = s.GetBool("invert", c.invert);
    c.indicators = s.GetBool("indicators", c.indicators);
    std::lock_guard<std::mutex> lock(config_mutex_);
    config_ = c;
}

Oled13Face::Config Oled13Face::GetConfig() {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return config_;
}

void Oled13Face::SetConfig(const Config& in) {
    Config c = in;
    bool flip_changed;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        flip_changed = config_.flip != c.flip;
    }
    c.clock_after_s = std::clamp(c.clock_after_s, 10, 3600);
    c.brightness = std::clamp(c.brightness, 1, 100);
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        config_ = c;
    }
    {
        Settings s("face", true);
        s.SetInt("style", static_cast<int>(c.style));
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
    }
    invert_ = c.invert;
    DisplayLockGuard lock(this);
    ApplyBrightness(c.brightness);
    if (flip_changed) {
        ApplyFlip(c.flip);
        lv_obj_invalidate(lv_screen_active());  // redraw everything the new way round
    }
    idle_since_ms_ = NowMs();  // a settings change counts as activity
    force_push_ = true;
    ESP_LOGI(TAG, "Config: style=%s status=%d subtitle=%d clock=%d/%ds bright=%d talk_anim=%d",
             oface::StyleName(c.style), c.status_line, c.subtitle, c.clock, c.clock_after_s, c.brightness, c.talk_anim);
}

void Oled13Face::ApplyBrightness(int brightness) {
    // SSD1306 and SH1106 share the 0x81 contrast command.
    uint8_t value = static_cast<uint8_t>(std::clamp(brightness * 255 / 100, 1, 255));
    if (io_ != nullptr && esp_lcd_panel_io_tx_param(io_, 0x81, &value, 1) != ESP_OK) {
        ESP_LOGW(TAG, "Failed to set contrast");
    }
}

void Oled13Face::PreviewMood(oface::Mood mood, bool talking, int duration_ms) {
    preview_mood_ = static_cast<int>(mood);
    preview_talking_ = talking;
    preview_until_ms_ = NowMs() + duration_ms;
}

void Oled13Face::ShowInfo(const std::string& ip, int duration_ms) {
    DisplayLockGuard lock(this);
    if (info_title_ == nullptr) return;
    std::string text = std::string(PRODUCT_NAME " v" PRODUCT_VERSION "\nIP ") + (ip.empty() ? "chưa có WiFi" : ip) +
                       "\naimaker.local";
    lv_label_set_text(info_title_, text.c_str());
    info_until_ms_ = NowMs() + duration_ms;
}

void Oled13Face::ShowQr(const std::string& payload, const std::string& hint, int duration_ms) {
    {
        std::lock_guard<std::mutex> lock(qr_mutex_);
        qr_payload_ = payload;
        qr_hint_text_ = hint;
    }
    qr_until_ms_ = NowMs() + duration_ms;
}

namespace {

// Escapes \ ; , : " in a WIFI: QR field.
std::string QrEscape(const std::string& in) {
    std::string out;
    for (char c : in) {
        if (c == '\\' || c == ';' || c == ',' || c == ':' || c == '"') out += '\\';
        out += c;
    }
    return out;
}

}  // namespace

// Decides what QR code to show. Returns true while one covers the screen.
bool Oled13Face::UpdateQr(int64_t now, DeviceState state) {
    if (qr_box_ == nullptr) return false;
    std::string payload, hint;
    if (state == kDeviceStateWifiConfiguring) {
        // Step 1 joins the board's hotspot (the phone then usually opens the
        // setup page by itself); step 2 opens the page. Alternate every 8 s.
        auto& wifi = WifiManager::GetInstance();
        std::string ssid = wifi.GetApSsid();
        if ((now / 8000) % 2 == 0 && !ssid.empty()) {
            payload = "WIFI:T:nopass;S:" + QrEscape(ssid) + ";;";
            hint = "B1\nWiFi";
        } else {
            payload = wifi.GetApWebUrl();
            if (payload.empty()) payload = "http://192.168.4.1";
            hint = "B2\nCài\nđặt";
        }
    } else if (now < qr_until_ms_) {
        std::lock_guard<std::mutex> lock(qr_mutex_);
        payload = qr_payload_;
        hint = qr_hint_text_;
    }

    const bool visible = !lv_obj_has_flag(qr_box_, LV_OBJ_FLAG_HIDDEN);
    if (payload.empty()) {
        if (visible) {
            lv_obj_add_flag(qr_box_, LV_OBJ_FLAG_HIDDEN);
            qr_shown_.clear();
        }
        return false;
    }
    if (payload != qr_shown_) {
        DrawQr(payload);
        lv_label_set_text(qr_hint_, hint.c_str());
        qr_shown_ = payload;
    }
    if (!visible) {
        lv_obj_remove_flag(qr_box_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(qr_box_);
    }
    return true;
}

// Draws the code as large as the 64 px screen height allows, centred.
// Normally dark modules are unlit pixels on a lit square with a quiet zone,
// like a printed code. When dropping the quiet zone gives bigger modules
// (short links: 21 modules x 3 px), the code is drawn inverted instead, lit
// modules on the dark screen, which serves as the quiet zone.
void Oled13Face::DrawQr(const std::string& payload) {
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
    static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(6)];
    for (int i = 0; i < kWidth * kHeight; i++) qr_buf_[i] = kPixelOff;

    // "HTTP://1.2.3.4" fits the alphanumeric mode and a smaller code than
    // lowercase; the scheme is case-insensitive.
    std::string text = payload;
    if (text.rfind("http://", 0) == 0 && text.find_first_not_of("0123456789.:/", 7) == std::string::npos) {
        text.replace(0, 7, "HTTP://");
    }
    if (!qrcodegen_encodeText(text.c_str(), temp, qr, qrcodegen_Ecc_LOW, 1, 6, qrcodegen_Mask_AUTO, true)) {
        ESP_LOGW(TAG, "QR code too long: %s", text.c_str());
        lv_obj_invalidate(qr_canvas_);
        return;
    }
    const int size = qrcodegen_getSize(qr);
    const int normal_scale = kHeight / (size + 2);  // 1-module quiet zone
    const int inverted_scale = kHeight / size;
    const bool inverted = inverted_scale > normal_scale;
    const int scale = std::max(1, inverted ? inverted_scale : normal_scale);
    const int code = size * scale;
    const int ox = (kWidth - code) / 2;
    const int oy = (kHeight - code) / 2;
    if (!inverted) {
        const int quiet = std::min((kHeight - code) / 2, 2 * scale);
        for (int y = oy - quiet; y < oy + code + quiet; y++) {
            for (int x = ox - quiet; x < ox + code + quiet; x++) qr_buf_[y * kWidth + x] = kPixelOn;
        }
    }
    for (int my = 0; my < size; my++) {
        for (int mx = 0; mx < size; mx++) {
            if (!qrcodegen_getModule(qr, mx, my)) continue;
            for (int dy = 0; dy < scale; dy++) {
                for (int dx = 0; dx < scale; dx++) {
                    qr_buf_[(oy + my * scale + dy) * kWidth + ox + mx * scale + dx] = inverted ? kPixelOn : kPixelOff;
                }
            }
        }
    }
    ESP_LOGI(TAG, "QR %dx%d modules, %d px, %s", size, size, code, inverted ? "inverted" : "normal");
    lv_obj_invalidate(qr_canvas_);
}

bool Oled13Face::SetEmotion(const char* emotion) {
    bool ok = OledDisplay::SetEmotion(emotion);
    oface::Mood mood = oface::MoodFromName(emotion);
    bool changed = static_cast<int>(mood) != last_emotion_.load();
    last_emotion_ = static_cast<int>(mood);
    if (changed && mood_listener_) mood_listener_(mood);   // ca neutral, de robot biet het gian
    last_emotion_ms_ = NowMs();
    return ok;
}

void Oled13Face::SetChatMessage(const char* role, const char* content) {
    OledDisplay::SetChatMessage(role, content);
    if (role == nullptr) return;
    if (chat_listener_ && content != nullptr && content[0] != '\0' &&
        (std::strcmp(role, "user") == 0 || std::strcmp(role, "assistant") == 0)) {
        chat_listener_(role, content);
    }
    if (std::strcmp(role, "user") == 0 && content != nullptr && content[0] != '\0') {
        user_spoke_ = true;
    }
    if (std::strcmp(role, "assistant") == 0 || std::strcmp(role, "system") == 0) {
        DisplayLockGuard lock(this);
        if (subtitle_label_ != nullptr) {
            const char* text = (content != nullptr && std::strcmp(role, "assistant") == 0) ? content : "";
            lv_label_set_text(subtitle_label_, text);
            has_subtitle_ = text[0] != '\0';
        }
    }
}

void Oled13Face::SetupUI() {
    OledDisplay::SetupUI();
    DisplayLockGuard lock(this);
    if (root_ != nullptr || height_ != kHeight || width_ != kWidth) {
        return;
    }

    auto screen = lv_screen_active();
    root_ = lv_obj_create(screen);
    lv_obj_set_size(root_, kWidth, kHeight);
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_style_radius(root_, 0, 0);
    lv_obj_set_style_border_width(root_, 0, 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_style_bg_color(root_, lv_color_white(), 0);  // white = pixel off
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(root_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);

    canvas_buf_ = static_cast<uint16_t*>(
        heap_caps_malloc(kWidth * kHeight * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (canvas_buf_ == nullptr) {
        canvas_buf_ = static_cast<uint16_t*>(heap_caps_malloc(kWidth * kHeight * sizeof(uint16_t), MALLOC_CAP_8BIT));
    }
    for (int i = 0; i < kWidth * kHeight; i++) canvas_buf_[i] = kPixelOff;
    canvas_ = lv_canvas_create(root_);
    lv_canvas_set_buffer(canvas_, canvas_buf_, kWidth, kHeight, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(canvas_, 0, 0);

    subtitle_label_ = lv_label_create(root_);
    lv_obj_set_width(subtitle_label_, kWidth);
    lv_label_set_long_mode(subtitle_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(subtitle_label_, "");
    lv_obj_align(subtitle_label_, LV_ALIGN_BOTTOM_LEFT, 0, 1);
    lv_obj_add_flag(subtitle_label_, LV_OBJ_FLAG_HIDDEN);

    info_box_ = lv_obj_create(root_);
    lv_obj_set_size(info_box_, kWidth, kHeight);
    lv_obj_set_pos(info_box_, 0, 0);
    lv_obj_set_style_radius(info_box_, 0, 0);
    lv_obj_set_style_border_width(info_box_, 0, 0);
    lv_obj_set_style_pad_all(info_box_, 2, 0);
    lv_obj_set_style_bg_color(info_box_, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(info_box_, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(info_box_, LV_SCROLLBAR_MODE_OFF);
    info_title_ = lv_label_create(info_box_);
    lv_obj_set_width(info_title_, kWidth - 4);
    lv_label_set_long_mode(info_title_, LV_LABEL_LONG_CLIP);
    lv_label_set_text(info_title_, "");
    lv_obj_set_style_text_line_space(info_title_, 2, 0);
    lv_obj_add_flag(info_box_, LV_OBJ_FLAG_HIDDEN);

    // QR page: code on the left, hint on the right. A child of the screen,
    // not of root_, so it also covers the WiFi setup layout.
    qr_box_ = lv_obj_create(screen);
    lv_obj_set_size(qr_box_, kWidth, kHeight);
    lv_obj_set_pos(qr_box_, 0, 0);
    lv_obj_set_style_radius(qr_box_, 0, 0);
    lv_obj_set_style_border_width(qr_box_, 0, 0);
    lv_obj_set_style_pad_all(qr_box_, 0, 0);
    lv_obj_set_style_bg_color(qr_box_, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(qr_box_, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(qr_box_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(qr_box_, LV_OBJ_FLAG_SCROLLABLE);
    qr_buf_ = static_cast<uint16_t*>(
        heap_caps_malloc(kWidth * kHeight * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (qr_buf_ == nullptr) {
        qr_buf_ = static_cast<uint16_t*>(heap_caps_malloc(kWidth * kHeight * sizeof(uint16_t), MALLOC_CAP_8BIT));
    }
    for (int i = 0; i < kWidth * kHeight; i++) qr_buf_[i] = kPixelOff;
    qr_canvas_ = lv_canvas_create(qr_box_);
    lv_canvas_set_buffer(qr_canvas_, qr_buf_, kWidth, kHeight, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(qr_canvas_, 0, 0);
    // Short step label in the free strip left of the code ("B1", "B2").
    qr_hint_ = lv_label_create(qr_box_);
    lv_obj_set_width(qr_hint_, 30);
    lv_label_set_long_mode(qr_hint_, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(qr_hint_, 1, 0);
    lv_label_set_text(qr_hint_, "");
    lv_obj_add_flag(qr_box_, LV_OBJ_FLAG_HIDDEN);

    // The status bar is one line high: scroll long notifications (address + IP)
    // instead of wrapping them, and keep the bar above the face.
    if (notification_label_ != nullptr) {
        lv_label_set_long_mode(notification_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_width(notification_label_, kWidth);
        lv_obj_move_foreground(lv_obj_get_parent(notification_label_));
    }
    if (low_battery_popup_ != nullptr) {
        lv_obj_move_foreground(low_battery_popup_);
    }

    ApplyBrightness(GetConfig().brightness);
    last_tick_ms_ = NowMs();
    idle_since_ms_ = last_tick_ms_;
    timer_ = lv_timer_create(TimerCallback, kFrameMs, this);
}

void Oled13Face::TimerCallback(lv_timer_t* timer) {
    static_cast<Oled13Face*>(lv_timer_get_user_data(timer))->Tick();
}

void Oled13Face::UpdateAnim(int64_t now, oface::Mood mood) {
    float dt = static_cast<float>(now - last_tick_ms_);
    last_tick_ms_ = now;
    anim_.t = static_cast<uint32_t>(now);

    if (mood != oface::Mood::Sleepy && now > next_blink_ms_) {
        blink_at_ms_ = now;
        next_blink_ms_ = now + 2200 + static_cast<int64_t>(RandomUnit() * 3000);
    }
    float bp = (now - blink_at_ms_) / 200.0f;  // a blink spans two frames at 10 fps
    anim_.blink = (bp >= 0 && bp <= 1) ? 1 - std::fabs(bp * 2 - 1) : 0;

    using oface::Mood;
    if (mood == Mood::Neutral || mood == Mood::Happy || mood == Mood::Love) {
        if (now > next_look_ms_) {
            target_gx_ = RandomUnit() < .35f ? 0 : RandomUnit() * 2 - 1;
            target_gy_ = (RandomUnit() * 2 - 1) * .5f;
            next_look_ms_ = now + 1200 + static_cast<int64_t>(RandomUnit() * 2200);
        }
    } else if (mood == Mood::Thinking) {
        target_gx_ = .85f;
        target_gy_ = -.9f;
    } else if (mood == Mood::Sad) {
        target_gx_ = 0;
        target_gy_ = .7f;
    } else if (mood == Mood::Confused) {
        target_gx_ = -.4f;
        target_gy_ = -.2f;
    } else {
        target_gx_ = 0;
        target_gy_ = 0;
    }
    float k = std::min(1.0f, dt / 90.0f);
    anim_.gx += (target_gx_ - anim_.gx) * k;
    anim_.gy += (target_gy_ - anim_.gy) * k;
    float t = static_cast<float>(now);
    anim_.level = std::fabs(std::sin(t * .009f) * std::sin(t * .0031f + 1));
    anim_.speak = std::fabs(std::sin(t * .018f)) * (.55f + .45f * std::sin(t * .0041f));
}

void Oled13Face::SetMusic(bool playing, const std::string& title) {
    {
        std::lock_guard<std::mutex> lock(music_mutex_);
        music_title_ = title;
        music_title_dirty_ = true;
    }
    music_level_ = 0;
    music_ = playing;
}

void Oled13Face::Tick() {
    if (root_ == nullptr) return;
    const int64_t now = NowMs();
    const DeviceState state = Application::GetInstance().GetDeviceState();
    const bool face_state = state == kDeviceStateIdle || state == kDeviceStateConnecting ||
                            state == kDeviceStateListening || state == kDeviceStateSpeaking ||
                            state == kDeviceStateNotifying;
    lv_obj_t* status_bar = notification_label_ != nullptr ? lv_obj_get_parent(notification_label_) : nullptr;

    if (UpdateQr(now, state)) {
        force_push_ = true;  // redraw the face when the QR page goes away
        return;
    }
    if (!face_state) {
        // WiFi setup, activation code, upgrade: show the stock layout.
        if (!lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
        if (status_bar != nullptr) lv_obj_remove_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
        force_push_ = true;
        return;
    }
    if (lv_obj_has_flag(root_, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);

    const Config cfg = GetConfig();
    const bool notification = notification_label_ != nullptr && !lv_obj_has_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    // Info page (long press BOOT).
    const bool info = now < info_until_ms_;
    if (info != !lv_obj_has_flag(info_box_, LV_OBJ_FLAG_HIDDEN)) {
        if (info) {
            lv_obj_remove_flag(info_box_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(info_box_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // ---- decide mood
    using oface::Mood;
    const bool speaking = state == kDeviceStateSpeaking;
    if (speaking && !was_speaking_) {
        speak_start_ms_ = now;
        session_mood_ = (now - last_emotion_ms_ < 2500) ? static_cast<Mood>(last_emotion_.load()) : Mood::Neutral;
    }
    if (speaking && last_emotion_ms_ >= speak_start_ms_) session_mood_ = static_cast<Mood>(last_emotion_.load());
    if (!speaking && was_speaking_) speak_end_ms_ = now;
    was_speaking_ = speaking;
    if (state != kDeviceStateListening) user_spoke_ = false;
    if (session_mood_ == Mood::Sleepy || session_mood_ == Mood::Listening) session_mood_ = Mood::Neutral;

    const bool idle = state == kDeviceStateIdle;
    if (idle && !was_idle_) idle_since_ms_ = now;
    was_idle_ = idle;

    Mood mood = Mood::Neutral;
    bool talking = false;
    if (now < preview_until_ms_) {
        mood = static_cast<Mood>(preview_mood_.load());
        talking = preview_talking_;
        idle_since_ms_ = now;
    } else if (speaking) {
        mood = session_mood_;
        talking = true;
    } else if (state == kDeviceStateListening) {
        mood = user_spoke_ ? Mood::Thinking : Mood::Listening;
    } else if (state == kDeviceStateConnecting) {
        mood = Mood::Thinking;
    } else if (idle && music_) {
        mood = Mood::Happy;
        idle_since_ms_ = now;  // no clock while a song plays
    } else if (now - speak_end_ms_ < kMoodLingerMs) {
        mood = session_mood_;
    } else if (static_cast<Mood>(last_emotion_.load()) == Mood::Sleepy) {
        mood = Mood::Sleepy;  // power save mode
    }

    time_t epoch = time(nullptr);
    const bool clock = cfg.clock && idle && !info && !notification && epoch > 1700000000 &&
                       now >= preview_until_ms_ && now - idle_since_ms_ > cfg.clock_after_s * 1000LL;

    // Without talk animation the frame stays still while speaking, so the
    // display bus is quiet during audio playback.
    const bool frozen = speaking && !(now < preview_until_ms_) && !cfg.talk_anim;
    if (frozen) {
        talking = false;
        anim_.blink = 0;
    } else {
        UpdateAnim(now, clock ? Mood::Sleepy : mood);
    }

    // ---- layout
    const bool show_status = !clock && !info && (cfg.status_line || notification);
    if (status_bar != nullptr) {
        if (show_status && lv_obj_has_flag(status_bar, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
        if (!show_status && !lv_obj_has_flag(status_bar, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(status_bar, LV_OBJ_FLAG_HIDDEN);
    }
    const bool music = idle && music_ && !info && now >= preview_until_ms_;
    if (music) {
        std::lock_guard<std::mutex> lock(music_mutex_);
        if (music_title_dirty_ || !music_shown_) {
            lv_label_set_text(subtitle_label_, music_title_.c_str());
            music_title_dirty_ = false;
        }
    }
    music_shown_ = music;
    const bool show_subtitle = music || (!clock && !info && cfg.subtitle && has_subtitle_ &&
                                         (speaking || now - speak_end_ms_ < kMoodLingerMs));
    if (show_subtitle == lv_obj_has_flag(subtitle_label_, LV_OBJ_FLAG_HIDDEN)) {
        if (show_subtitle) {
            lv_obj_remove_flag(subtitle_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(subtitle_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (info) return;  // the info box covers the canvas

    frame_.Clear();
    if (clock) {
        struct tm tm_now;
        localtime_r(&epoch, &tm_now);
        oface::DrawClock(frame_, tm_now.tm_hour, tm_now.tm_min, (now / 1000) % 2 == 0, tm_now.tm_wday,
                        tm_now.tm_mday, tm_now.tm_mon + 1, anim_);
    } else {
        const bool indicators = cfg.indicators && !show_status;
        float top = show_status ? kStatusHeight : indicators ? 8 : 0;
        float bottom = show_subtitle ? kSubtitleHeight : 0;
        oface::Rect area{0, top, static_cast<float>(kWidth), kHeight - top - bottom};
        if (music) {
            DrawMusicFrame(now, cfg, area);
        } else {
            // Mat giat: khi noi (va khi gian) nhay coc giua cac dang (hip / mo to / nhich len xuong)
            oface::Rect a = area;
            oface::Anim an = anim_;
            const bool angry = mood == oface::Mood::Angry;
            if (talking || angry) {
                if (now >= next_twitch_ms_) {
                    const float k = angry ? 1.0f : 0.6f;
                    tw_sy_ = 1.0f - k * (0.10f + RandomUnit() * 0.38f) + (RandomUnit() < 0.3f ? k * 0.12f : 0);
                    tw_sx_ = 1.0f + k * (RandomUnit() * 0.16f - 0.06f);
                    tw_dy_ = k * (RandomUnit() * 6 - 3.5f) * (area.h / 48.0f);
                    tw_slit_ = RandomUnit() < (angry ? 0.18f : 0.1f);
                    next_twitch_ms_ = now + (talking ? 100 + int64_t(RandomUnit() * 130) : 250 + int64_t(RandomUnit() * 350));
                }
                a.h = area.h * tw_sy_;
                a.w = area.w * tw_sx_;
                a.x = area.x + (area.w - a.w) / 2;
                a.y = area.y + (area.h - a.h) / 2 + tw_dy_;
                if (tw_slit_) an.blink = std::max(an.blink, 0.72f);
            }
            oface::DrawFace(frame_, cfg.style, mood, talking, a, an);
        }
        if (cfg.outline) OutlineFrame();
        if (indicators) DrawIndicators(now);
    }
    PushFrame();
}

void Oled13Face::DrawMusicFrame(int64_t now, const Config& cfg, const oface::Rect& area) {
    // Fast attack, slow release, so the bars and the bob follow the beat.
    float target = music_level_.load();
    float k = target > music_smooth_ ? 0.7f : 0.25f;
    music_smooth_ += (target - music_smooth_) * k;
    float level = music_smooth_;
    oface::Anim a = anim_;
    if (!cfg.talk_anim) {
        // "Chuyển động khi nói" off: a still picture, no display traffic.
        level = 0.4f;
        a.t = 0;
    }
    float bands[5];
    float t = static_cast<float>(a.t);
    for (int i = 0; i < 5; i++) {
        float wobble = 0.55f + 0.45f * std::sin(t * 0.011f * (i + 1) + i * 1.3f);
        bands[i] = std::clamp(level * wobble * 1.3f, 0.0f, 1.0f);
    }
    oface::DrawMusic(frame_, cfg.style, area, a, level, bands);
}

void Oled13Face::CopyFrame(std::vector<uint8_t>* pixels, bool* inverted) {
    std::lock_guard<std::mutex> lock(shown_mutex_);
    *pixels = shown_;
    *inverted = invert_;
}

void Oled13Face::PushFrame() {
    const auto& px = frame_.pixels();
    if (!force_push_ && px == shown_) return;  // nothing moved: no I2C traffic
    const bool invert = invert_;
    for (int i = 0; i < kWidth * kHeight; i++) canvas_buf_[i] = (px[i] != 0) != invert ? kPixelOn : kPixelOff;
    {
        std::lock_guard<std::mutex> lock(shown_mutex_);
        shown_ = px;
    }
    force_push_ = false;
    lv_obj_invalidate(canvas_);
}

#endif  // CONFIG_AIMAKER_ROBOT_OLED13
