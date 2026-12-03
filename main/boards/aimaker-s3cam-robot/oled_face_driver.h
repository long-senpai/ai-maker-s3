#pragma once
// Mat kieu OLED (robot aimaker 128x64) tren man mau: ve bang oled_face (1 bit) o 80x64,
// phong 2 lan len 160x128, to mau + glow mem. Logic chon cam xuc / chop / liec / nhep mieng /
// nhac / dong ho lay nguyen tu FaceDisplay::Tick cua board aimaker-s3-webmic.

#include <esp_random.h>
#include <esp_timer.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include "application.h"
#include "oled_face.h"
#include "weather.h"

class OledFaceDriver {
public:
    static constexpr int kStyles = 4;   // block, cartoon, kitty, pixel
    static const char* StyleName(int i) {
        static const char* n[] = {"oled_block", "oled_cartoon", "oled_kitty", "oled_pixel"};
        return (i >= 0 && i < kStyles) ? n[i] : "oled_cartoon";
    }

    void OnEmotion(const char* name) {
        last_emotion_ = static_cast<int>(oface::MoodFromName(name));
        last_emotion_ms_ = NowMs();
    }
    void Preview(const char* name, int ms) {
        preview_talking_ = std::string(name) == "speaking";
        preview_mood_ = static_cast<int>(preview_talking_ ? oface::Mood::Neutral : oface::MoodFromName(name));
        preview_until_ms_ = NowMs() + ms;
    }
    void SetMusic(bool playing) {
        music_ = playing;
        music_level_ = 0;
    }
    void SetMusicLevel(float level) { music_level_ = level; }
    bool clock_shown() const { return clock_shown_; }
    // Hang thoi tiet tren man dong ho (toa do khung ve, nhan voi scale() ra diem man) de CarDisplay
    // dat ten khu vuc (phong tieng Viet cua LVGL) ngay sau nhiet do
    int scale() const { return scale_; }
    int canvas_w() const { return cw_; }
    int canvas_h() const { return ch_; }
    bool weather_row(int* x_end, int* y, int* row_w) const {
        if (wx_end_ < 0) return false;
        *x_end = wx_end_; *y = wy_; *row_w = wrow_w_;
        return true;
    }
    // Man hinh cho co hinh nen: chi ve dong ho + thoi tiet (chu trang, vien toi) de len out (da co hinh nen).
    // false neu chua co gio that.
    bool RenderClockOverlay(uint16_t* out, int w, int h) {
        time_t epoch = time(nullptr);
        if (epoch < 1700000000) return false;
        scale_ = (w > 2 * kMaxCw || h > 2 * kMaxCh) ? 3 : 2;
        const int cw = std::clamp(w / scale_, 16, kMaxCw), ch = std::clamp(h / scale_, 16, kMaxCh);
        if (cw != cw_ || ch != ch_) {
            cw_ = cw; ch_ = ch;
            canvas_ = oface::Canvas(cw_, ch_);
        }
        canvas_.Clear();
        wx_end_ = -1;
        struct tm tm_now;
        localtime_r(&epoch, &tm_now);
        DrawClockSmall(tm_now, (NowMs() / 1000) % 2 == 0);
        ComputeGlow();
        const auto& px = canvas_.pixels();
        const int ox = (w - cw_ * scale_) / 2, oy = (h - ch_ * scale_) / 2;
        for (int y = 0; y < h; y++) {
            const int cy = std::clamp((y - oy) / scale_, 0, ch_ - 1);
            for (int x = 0; x < w; x++) {
                const int idx = cy * cw_ + std::clamp((x - ox) / scale_, 0, cw_ - 1);
                uint16_t& o = out[y * w + x];
                if (px[idx]) {
                    o = 0xFFFF;
                } else if (glow_[idx]) {   // vien toi quanh chu: doc duoc tren moi hinh nen
                    const float k = 1.0f - std::min(0.8f, glow_[idx] * 0.14f);
                    o = uint16_t((int(((o >> 11) & 31) * k) << 11) | (int(((o >> 5) & 63) * k) << 5) | int((o & 31) * k));
                }
            }
        }
        lit_mid_ = 0xFFFF;
        return true;
    }

    void SetWeatherExtra(int canvas_px) { weather_extra_ = canvas_px; }   // cho trong ben phai de can giua ca hang
    uint16_t lit_color() const { return lit_mid_; }

    // rgb565 w x h (vd 160x128, 128x128). style 0..3, color theo face::kColor*, rainbow dung hue theo x.
    // size: 0 nho, 1 vua, 2 to (giong cai dat co mat cua cac kieu mat mau)
    void Render(uint16_t* out, int w, int h, int style, int color, int size = 2) {
        using oface::Mood;
        const int64_t now = NowMs();
        const DeviceState state = Application::GetInstance().GetDeviceState();

        // ---- chon cam xuc (giong FaceDisplay::Tick)
        const bool speaking = state == kDeviceStateSpeaking;
        if (speaking && !was_speaking_) {
            speak_start_ms_ = now;
            session_mood_ = (now - last_emotion_ms_ < 2500) ? static_cast<Mood>(last_emotion_.load()) : Mood::Neutral;
        }
        if (speaking && last_emotion_ms_ >= speak_start_ms_) session_mood_ = static_cast<Mood>(last_emotion_.load());
        if (!speaking && was_speaking_) speak_end_ms_ = now;
        was_speaking_ = speaking;
        if (state != kDeviceStateListening) listen_start_ms_ = 0;
        else if (listen_start_ms_ == 0) listen_start_ms_ = now;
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
            mood = Mood::Listening;
        } else if (state == kDeviceStateConnecting) {
            mood = Mood::Thinking;
        } else if (idle && music_) {
            mood = Mood::Happy;
            idle_since_ms_ = now;
        } else if (now - speak_end_ms_ < kMoodLingerMs) {
            mood = session_mood_;
        } else if (static_cast<Mood>(last_emotion_.load()) == Mood::Sleepy) {
            mood = Mood::Sleepy;
        }

        wx_end_ = -1;
        time_t epoch = time(nullptr);
        const bool clock = idle && !music_ && epoch > 1700000000 && now >= preview_until_ms_ &&
                           now - idle_since_ms_ > kClockAfterMs;
        clock_shown_ = clock;
        UpdateAnim(now, clock ? Mood::Sleepy : mood);

        // ---- ve 1 bit o nua do phan giai
        // Phong 2x (man <= 160 px), 3x cho man 240x240 (1.54"): khung ve toi da 80x80
        scale_ = (w > 2 * kMaxCw || h > 2 * kMaxCh) ? 3 : 2;
        const int cw = std::clamp(w / scale_, 16, kMaxCw), ch = std::clamp(h / scale_, 16, kMaxCh);
        if (cw != cw_ || ch != ch_) {
            cw_ = cw; ch_ = ch;
            canvas_ = oface::Canvas(cw_, ch_);
        }
        canvas_.Clear();
        // Mat OLED thiet ke cho khung ngang ~80x62: giu ti le do (man vuong khong bi 2 mat de nhau),
        // roi thu nho theo co mat, dat giua khung.
        static const float kScale[] = {0.72f, 0.86f, 1.0f};
        const float k = kScale[std::clamp(size, 0, 2)];
        float aw = std::min(float(cw_), (ch_ - 2) * 1.29f), ah = aw / 1.29f;
        aw *= k; ah *= k;
        const oface::Rect area{(cw_ - aw) / 2, (ch_ - ah) / 2, aw, ah};
        const auto st = static_cast<oface::Style>(style < 0 || style >= kStyles ? 1 : style);
        if (clock) {
            struct tm tm_now;
            localtime_r(&epoch, &tm_now);
            DrawClockSmall(tm_now, (now / 1000) % 2 == 0);
        } else if (idle && music_ && now >= preview_until_ms_) {
            float target = music_level_.load();
            music_smooth_ += (target - music_smooth_) * (target > music_smooth_ ? 0.7f : 0.25f);
            float bands[5];
            for (int i = 0; i < 5; i++) {
                float wobble = 0.55f + 0.45f * std::sin(anim_.t * 0.011f * (i + 1) + i * 1.3f);
                bands[i] = std::clamp(music_smooth_ * wobble * 1.3f, 0.0f, 1.0f);
            }
            oface::DrawMusic(canvas_, st, area, anim_, music_smooth_, bands);
        } else {
            // Giat mat nhu robot trong video: khi noi (va khi gian) mat nhay coc giua cac dang
            // (hip / mo to / nhich len xuong), doi ngay khong chuyen muot.
            oface::Rect a = area;
            oface::Anim an = anim_;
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
                if (tw_slit_) an.blink = std::max(an.blink, 0.72f);   // hip thanh mot khe
            }
            oface::DrawFace(canvas_, st, mood, talking, a, an);
        }

        Colorize(out, w, h, color, mood, now);
    }

private:
    // Khung ve = nua man (phong 2x): 80x64 cho 1.8" ngang, 64x64 cho 1.44", 64x80 cho 1.8" doc
    static constexpr int kMaxCw = 80, kMaxCh = 80;
    int cw_ = 80, ch_ = 64;
    int scale_ = 2;
    int wx_end_ = -1, wy_ = 0, wrow_w_ = 0, weather_extra_ = 0;
    uint16_t lit_mid_ = 0xFFFF;
    static constexpr int kMoodLingerMs = 2500;
    static constexpr int64_t kClockAfterMs = 60000;   // ranh 1 phut thi hien dong ho

    oface::Canvas canvas_{80, 64};
    oface::Anim anim_;
    std::atomic<int> last_emotion_{0};
    std::atomic<int64_t> last_emotion_ms_{0};
    std::atomic<int> preview_mood_{0};
    std::atomic<bool> preview_talking_{false};
    std::atomic<int64_t> preview_until_ms_{0};
    std::atomic<bool> music_{false};
    std::atomic<bool> clock_shown_{false};
    std::atomic<float> music_level_{0};
    float music_smooth_ = 0;
    oface::Mood session_mood_ = oface::Mood::Neutral;
    bool was_speaking_ = false, was_idle_ = false;
    int64_t speak_start_ms_ = 0, speak_end_ms_ = -100000, idle_since_ms_ = 0, listen_start_ms_ = 0;
    int64_t last_tick_ms_ = 0, next_blink_ms_ = 0, blink_at_ms_ = -1000, next_look_ms_ = 0;
    float target_gx_ = 0, target_gy_ = 0;
    int64_t next_twitch_ms_ = 0;
    float tw_sy_ = 1, tw_sx_ = 1, tw_dy_ = 0;
    bool tw_slit_ = false;
    uint8_t glow_[kMaxCw * kMaxCh];

    // Dong ho cua OLED (chu x4) danh cho khung 128 diem; khung 80x64 o day can chu x2
    void DrawClockSmall(const struct tm& t, bool colon) {
        static const char* kDays[] = {"CN", "T2", "T3", "T4", "T5", "T6", "T7"};
        const int oy = std::max(0, (ch_ - 64) / 2);   // khung cao hon 64 (man 240): can giua theo chieu doc
        char date[16];
        snprintf(date, sizeof(date), "%s %02d/%02d", kDays[t.tm_wday % 7], t.tm_mday, t.tm_mon + 1);
        canvas_.DrawText(date, (cw_ - oface::Canvas::TextWidth(date, 1)) / 2, oy + 6, 1);
        char hm[8];
        snprintf(hm, sizeof(hm), "%02d%c%02d", t.tm_hour, colon ? ':' : ' ', t.tm_min);
        canvas_.DrawText(hm, (cw_ - oface::Canvas::TextWidth(hm, 2, 1)) / 2, oy + 18, 2, 1);
        // Thoi tiet (bieu tuong + nhiet do); chua co du lieu thi mat ngai ngu nhu cu
        const weather::Data w = weather::Service::Get().data();
        if (w.ok) {
            char tc[8];
            snprintf(tc, sizeof(tc), "%d^C", int(std::lround(w.temp)));
            const int tw = oface::Canvas::TextWidth(tc, 1), iw = 11, gap = 3;
            wrow_w_ = iw + gap + tw;
            const int x0 = std::max(0, (cw_ - (wrow_w_ + weather_extra_)) / 2), y0 = oy + 44;
            wx_end_ = x0 + wrow_w_;
            wy_ = y0;
            DrawWeatherIcon(weather::IconOf(w.code), x0 + iw / 2.0f, y0 + iw / 2.0f, w.day);
            canvas_.DrawText(tc, x0 + iw + gap, y0 + 2, 1);
        } else {
            float cx = cw_ / 2.0f;
            canvas_.FillRoundRect(cx - 14, oy + 46, 10, 3, 1.5f);
            canvas_.FillRoundRect(cx + 4, oy + 46, 10, 3, 1.5f);
        }
    }

    // Bieu tuong thoi tiet ~11x11 diem (1 bit) tam (cx, cy)
    void DrawCloud(float cx, float cy) {
        canvas_.FillEllipse(cx - 2.2f, cy + 0.8f, 3.0f, 2.6f);
        canvas_.FillEllipse(cx + 1.6f, cy - 0.6f, 3.4f, 3.2f);
        canvas_.FillRoundRect(cx - 5.2f, cy + 0.8f, 10.6f, 3.4f, 1.6f);
    }
    void DrawSun(float cx, float cy, float r) {
        canvas_.FillEllipse(cx, cy, r, r);
        for (int i = 0; i < 8; i++) {
            float a = i * 0.7854f, c = std::cos(a), s = std::sin(a);
            float l[4] = {cx + c * (r + 1.3f), cy + s * (r + 1.3f), cx + c * (r + 2.6f), cy + s * (r + 2.6f)};
            canvas_.StrokeLine(l, 2, 1.0f);
        }
    }
    void DrawWeatherIcon(int icon, float cx, float cy, bool day) {
        switch (icon) {
            case weather::kClear:
                if (day) {
                    DrawSun(cx, cy, 2.6f);
                } else {   // trang khuyet
                    canvas_.FillEllipse(cx, cy, 4.2f, 4.2f);
                    canvas_.FillEllipse(cx + 2.2f, cy - 1.6f, 3.6f, 3.6f, false);
                }
                break;
            case weather::kPartly:
                if (day) DrawSun(cx - 2.0f, cy - 2.0f, 1.9f);
                else canvas_.FillEllipse(cx - 2.0f, cy - 2.4f, 2.4f, 2.4f);
                canvas_.FillEllipse(cx + 1.0f, cy + 1.6f, 4.6f, 3.6f, false);   // vien den tach mat troi / may
                DrawCloud(cx + 1.0f, cy + 1.6f);
                break;
            case weather::kCloud:
                DrawCloud(cx, cy);
                break;
            case weather::kFog:
                for (int i = 0; i < 3; i++) canvas_.FillRect(cx - 5 + (i % 2), cy - 3 + i * 3, 10 - (i % 2), 1.4f);
                break;
            case weather::kRain:
            case weather::kStorm:
                DrawCloud(cx, cy - 2.0f);
                if (icon == weather::kRain) {
                    for (int i = 0; i < 3; i++) {
                        float l[4] = {cx - 3 + i * 3.0f, cy + 3.2f, cx - 4 + i * 3.0f, cy + 5.4f};
                        canvas_.StrokeLine(l, 2, 1.0f);
                    }
                } else {   // tia set
                    const float z[] = {cx + 0.5f, cy + 1.6f, cx - 1.8f, cy + 4.2f, cx + 0.2f, cy + 4.2f,
                                       cx - 1.0f, cy + 6.4f, cx + 2.4f, cy + 3.4f, cx + 0.4f, cy + 3.4f};
                    canvas_.FillPolygon(z, 6);
                }
                break;
        }
    }

    static int64_t NowMs() { return esp_timer_get_time() / 1000; }
    static float RandomUnit() { return (esp_random() & 0xFFFF) / 65535.0f; }

    void UpdateAnim(int64_t now, oface::Mood mood) {
        using oface::Mood;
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
        } else if (mood == Mood::Thinking) {
            target_gx_ = .85f; target_gy_ = -.9f;
        } else if (mood == Mood::Sad) {
            target_gx_ = 0; target_gy_ = .7f;
        } else if (mood == Mood::Confused) {
            target_gx_ = -.4f; target_gy_ = -.2f;
        } else {
            target_gx_ = 0; target_gy_ = 0;
        }
        float k = std::min(1.0f, dt / 90.0f);
        anim_.gx += (target_gx_ - anim_.gx) * k;
        anim_.gy += (target_gy_ - anim_.gy) * k;
        float t = float(now);
        anim_.level = std::fabs(std::sin(t * .009f) * std::sin(t * .0031f + 1));
        anim_.speak = std::fabs(std::sin(t * .018f)) * (.55f + .45f * std::sin(t * .0041f));
    }

    // Mau co ban (r,g,b 0..1) theo cai dat mau mat; cam xuc dac biet giu mau rieng
    static void BaseColor(int color, oface::Mood mood, float hue_x, float t, float* r, float* g, float* b) {
        static const float kPal[][3] = {{0.43f, 0.66f, 1.00f}, {0.30f, 0.88f, 1.00f}, {0.30f, 0.50f, 1.00f},
                                        {0.25f, 1.00f, 0.40f}, {1.00f, 0.35f, 0.75f}, {0.70f, 0.40f, 1.00f},
                                        {1.00f, 0.25f, 0.22f}, {1.00f, 0.55f, 0.15f}, {1.00f, 0.90f, 0.25f},
                                        {0.95f, 0.97f, 1.00f}};
        if (color == 10) {   // cau vong
            float hh = hue_x * 0.8f + t * 0.00012f;
            hh = (hh - std::floor(hh)) * 6;
            float f = hh - std::floor(hh);
            switch (int(hh)) {
            case 0: *r = 1; *g = f; *b = 0.2f; break;
            case 1: *r = 1 - f; *g = 1; *b = 0.2f; break;
            case 2: *r = 0.2f; *g = 1; *b = f; break;
            case 3: *r = 0.2f; *g = 1 - f; *b = 1; break;
            case 4: *r = f; *g = 0.2f; *b = 1; break;
            default: *r = 1; *g = 0.2f; *b = 1 - f; break;
            }
        } else {
            const float* p = kPal[(color >= 0 && color < 10) ? color : 0];
            *r = p[0]; *g = p[1]; *b = p[2];
        }
        if (mood == oface::Mood::Love) { *r = 1.0f; *g = 0.38f; *b = 0.70f; }
        if (mood == oface::Mood::Angry) { *r = 1.0f; *g = 0.28f; *b = 0.22f; }
    }

    void ComputeGlow() {
        const auto& px = canvas_.pixels();
        for (int y = 0; y < ch_; y++) {
            for (int x = 0; x < cw_; x++) {
                int n = 0;
                for (int dy = -1; dy <= 1; dy++) {
                    int yy = y + dy;
                    if (yy < 0 || yy >= ch_) continue;
                    for (int dx = -1; dx <= 1; dx++) {
                        int xx = x + dx;
                        if (xx >= 0 && xx < cw_ && px[yy * cw_ + xx]) n++;
                    }
                }
                glow_[y * cw_ + x] = uint8_t(n);
            }
        }
    }

    void Colorize(uint16_t* out, int w, int h, int color, oface::Mood mood, int64_t now, int jx = 0, int jy = 0) {
        const auto& px = canvas_.pixels();
        ComputeGlow();   // Glow: dem diem sang trong o 3x3 (nua do phan giai) -> 0..9
        // Bang mau theo cot (cau vong doi theo x), roi phong 2x
        for (int x = 0; x < w; x++) {
            float r, g, b;
            BaseColor(color, mood, x / float(w), float(now), &r, &g, &b);
            uint16_t lit = Pack(r, g, b, 1.0f);
            if (x == w / 2) lit_mid_ = lit;
            uint16_t halo[10];
            for (int i = 0; i < 10; i++) halo[i] = Pack(r, g, b, i * 0.045f);
            const int sx = x - jx;
            const bool xin = sx >= 0 && sx < w;
            const int ox = (w - cw_ * scale_) / 2, oy = (h - ch_ * scale_) / 2;   // can giua neu le
            const int cx = std::clamp((sx - ox) / scale_, 0, cw_ - 1);
            for (int y = 0; y < h; y++) {
                const int sy = y - jy;
                if (!xin || sy < 0 || sy >= h) { out[y * w + x] = 0; continue; }
                const int cy = std::clamp((sy - oy) / scale_, 0, ch_ - 1);
                const int idx = cy * cw_ + cx;
                out[y * w + x] = px[idx] ? lit : halo[glow_[idx]];
            }
        }
    }

    static uint16_t Pack(float r, float g, float b, float k) {
        auto c = [](float v) { return v < 0 ? 0.0f : (v > 1 ? 1.0f : v); };
        int R = int(c(r * k) * 31 + 0.5f), G = int(c(g * k) * 63 + 0.5f), B = int(c(b * k) * 31 + 0.5f);
        return uint16_t((R << 11) | (G << 5) | B);
    }
};
