// Man hinh cho kieu "Bang tin" (chi man 1.54" 240x240): gio to + giay, ngay, WiFi, kha nang mua,
// 4 o: thoi tiet, khu vuc, lich am (+ dem nguoc Tet), tam trang robot.
// Tai nguyen ve san trong dashboard/dash.bin (pack_dash.py). Khong phu thuoc ESP-IDF
// (dich duoc tren may tinh de xem thu: dashboard/host_test.cc).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace dash {

enum Mood { kHappy = 0, kOk, kSad, kSleepy, kMoodCount };

// Moi thu can ve; ve lai chi khi khac khung truoc (so sanh ca khoi bang memcmp)
struct Info {
    bool time_ok;
    int8_t hh, mm, ss, wday, day, month;   // wday 0 = Chu nhat
    int8_t wifi;                           // 0..3 vach
    bool weather_ok, is_day;
    int8_t icon;                           // weather::Icon
    int8_t temp, rain_pct;                 // rain_pct < 0: khong hien
    char wdesc[24];                        // "Ít mây"
    char city[40], city_short[20];
    int8_t lday, lmonth;
    bool lleap;
    int16_t tet_days;
    int8_t mood, mood_pct, bond;
    Info() { memset(this, 0, sizeof(*this)); }
};

class Renderer {
public:
    explicit Renderer(const uint8_t* blob, size_t size) : blob_(blob), size_(size) {
        ok_ = size_ >= 8 && memcmp(blob_, "DSH1", 4) == 0;
        R11_ = FindFont("R11"); R10_ = FindFont("R10"); B14_ = FindFont("B14"); B16_ = FindFont("B16");
        B18_ = FindFont("B18"); B11_ = FindFont("B11"); SEC_ = FindFont("SEC");
        R9_ = FindFont("R9"); B12_ = FindFont("B12"); B13_ = FindFont("B13");
        if (const uint8_t* m = Find("bigm")) { memcpy(&big_asc_, m, 2); memcpy(&big_desc_, m + 2, 2); }
    }
    bool ok() const { return ok_; }

    // Ve ca man vao out (RGB565 dang so nguyen, nhu canvas LVGL). Ho tro 240x240 (1.54") va 160x128 (1.8")
    void Render(uint16_t* out, int w, int h, const Info& in) {
        w_ = w; h_ = h; out_ = out;
        if (ok_ && w == 160 && h == 128) { Render160(in); return; }
        if (!ok_ || w != 240 || h != 240) { memset(out, 0, size_t(w) * h * 2); return; }
        DrawBg();
        // --- thanh tren
        char buf[48];
        DrawSprite(Find(in.wifi >= 3 ? "wifi3" : in.wifi == 2 ? "wifi2" : in.wifi == 1 ? "wifi1" : "wifi0"), 0, 0);
        if (in.time_ok) {
            static const char* kWd[] = {"Chủ nhật", "Thứ Hai", "Thứ Ba", "Thứ Tư", "Thứ Năm", "Thứ Sáu", "Thứ Bảy"};
            snprintf(buf, sizeof(buf), "%s %02d/%02d", kWd[std::clamp<int>(in.wday, 0, 6)], in.day, in.month);
            DrawTextC(B14_, 120, 12, buf, Rgb(200, 210, 235));
        }
        if (in.weather_ok && in.rain_pct >= 0) {
            DrawSprite(Find("umb"), 0, 0);
            snprintf(buf, sizeof(buf), "%d%%", in.rain_pct);
            DrawText(B11_, 213, 9, buf, Rgb(170, 205, 255));
        }
        // --- dong ho
        if (in.time_ok) snprintf(buf, sizeof(buf), "%02d:%02d", in.hh, in.mm);
        else snprintf(buf, sizeof(buf), "--:--");
        int cw = BigWidth(buf);
        int x = 104 - cw / 2, base = 70 + (big_asc_ - big_desc_) / 2;
        for (const char* p = buf; *p; p++) x += DrawBig(*p, x, base);
        if (in.time_ok) {
            snprintf(buf, sizeof(buf), "%02d", in.ss);
            DrawTextBase(SEC_, std::max(x + 4, 196), 88, buf, Rgb(255, 205, 40));
        }
        // --- o thoi tiet
        static const char* kIcon[] = {"w_clear", "w_partly", "w_cloud", "w_rain", "w_storm", "w_fog"};
        const char* icon = in.weather_ok ? kIcon[std::clamp<int>(in.icon, 0, 5)] : "w_cloud";
        if (in.weather_ok && !in.is_day && in.icon == 0) icon = "w_night";
        if (in.weather_ok && !in.is_day && in.icon == 1) icon = "w_pnight";
        DrawSprite(Find(icon), 0, 0);
        DrawText(R11_, 56, 124, in.weather_ok ? in.wdesc : "Thời tiết", Rgb(150, 165, 205));
        if (in.weather_ok) snprintf(buf, sizeof(buf), "%d°C", in.temp);
        else snprintf(buf, sizeof(buf), "--°C");
        DrawText(B18_, 56, 139, buf, 0xFFFF);
        // --- o khu vuc: ten day du, khong vua thi chu nho hon, roi ten ngan
        DrawSprite(Find("pin"), 0, 0);
        FitText(164, 139, 228 - 164, in.city, in.city_short, 0xFFFF);
        // --- o lich am
        DrawSprite(Find("cal"), 0, 0);
        if (in.lday > 0) {
            snprintf(buf, sizeof(buf), "%d", in.lday);
            DrawTextC(B11_, 31, 200 + 4 - Asc(B11_) / 2 - 1, buf, Rgb(40, 40, 50));
            snprintf(buf, sizeof(buf), "%d/%d%s", in.lday, in.lmonth, in.lleap ? "N" : "");
            DrawText(B16_, 56, 193, buf, Rgb(255, 120, 120));
            if (in.lmonth == 1 && in.lday <= 3 && !in.lleap) snprintf(buf, sizeof(buf), "Mùng %d Tết", in.lday);
            else if (in.lday == 15) snprintf(buf, sizeof(buf), "Hôm nay rằm");
            else if (in.lday == 1) snprintf(buf, sizeof(buf), "Mùng 1");
            else snprintf(buf, sizeof(buf), "Tết %d ngày", in.tet_days);
            DrawText(R10_, 56, 213, buf, Rgb(255, 200, 120));
        } else {
            DrawText(B16_, 56, 193, "--/--", Rgb(255, 120, 120));
        }
        // --- o tam trang
        static const char* kFace[] = {"f_happy", "f_ok", "f_sad", "f_sleepy"};
        static const char* kText[] = {"Vui vẻ", "Bình yên", "Nhớ bạn", "Buồn ngủ"};
        static const uint16_t kCol[] = {Rgb(255, 205, 60), Rgb(120, 220, 160), Rgb(140, 180, 255), Rgb(190, 160, 255)};
        const int m = std::clamp<int>(in.mood, 0, kMoodCount - 1);
        DrawSprite(Find(kFace[m]), 0, 0);
        DrawText(B14_, 159, 194, kText[m], kCol[m]);
        FillRound(159, 215, 41, 5, Rgb(45, 55, 95));
        int fw = std::clamp(41 * in.mood_pct / 100, 0, 41);
        if (fw >= 3) FillRound(159, 215, fw, 5, kCol[m]);
        DrawSprite(Find("heart"), 0, 0);
        snprintf(buf, sizeof(buf), "%d", std::max<int>(1, in.bond));
        DrawTextBase(B11_, 218, 221, buf, Rgb(255, 110, 150));
    }

private:
    static constexpr const char* kWeatherIcon[] = {"w_clear", "w_partly", "w_cloud", "w_rain", "w_storm", "w_fog"};
    static constexpr const char* kFaceName[] = {"f_happy", "f_ok", "f_sad", "f_sleepy"};
    static constexpr const char* kMoodText[] = {"Vui vẻ", "Bình yên", "Nhớ bạn", "Buồn ngủ"};

    static const char* WeatherIcon(const Info& in) {
        if (!in.weather_ok) return "w_cloud";
        if (!in.is_day && in.icon == 0) return "w_night";
        if (!in.is_day && in.icon == 1) return "w_pnight";
        return kWeatherIcon[std::clamp<int>(in.icon, 0, 5)];
    }

    // Chon font lon nhat (trong danh sach) ma chu vua maxw; khong vua thi thu chu thay the
    int FitDraw(const uint8_t* const* fonts, int nf, int x, int top, int maxw, const char* a, const char* b, uint16_t c) {
        const char* texts[2] = {a, (b && *b) ? b : a};
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < nf; i++)
                if (TextWidth(fonts[i], texts[k]) <= maxw || (k == 1 && i == nf - 1)) {
                    // can day chu theo duong chan cua font dau tien de cac o thang hang
                    DrawTextBase(fonts[i], x, top + Asc(fonts[0]), texts[k], c);
                    return i;
                }
        return -1;
    }

    // ---- Man 1.8" 160x128: dong tren, gio, 4 o nho (bieu tuong + 2 dong)
    void Render160(const Info& in) {
        DrawBg();
        char buf[48], alt[48];
        DrawSprite(Find(in.wifi >= 3 ? "wifi3" : in.wifi == 2 ? "wifi2" : in.wifi == 1 ? "wifi1" : "wifi0"), 0, 0);
        if (in.time_ok) {
            static const char* kWd[] = {"CN", "Thứ Hai", "Thứ Ba", "Thứ Tư", "Thứ Năm", "Thứ Sáu", "Thứ Bảy"};
            snprintf(buf, sizeof(buf), "%s %02d/%02d", kWd[std::clamp<int>(in.wday, 0, 6)], in.day, in.month);
            DrawTextC(B11_, 74, 1, buf, Rgb(200, 210, 235));
        }
        if (in.weather_ok && in.rain_pct >= 0) {
            DrawSprite(Find("umb"), 0, 0);
            snprintf(buf, sizeof(buf), "%d%%", in.rain_pct);
            DrawText(B11_, 136, 1, buf, Rgb(170, 205, 255));
        }
        // gio
        if (in.time_ok) snprintf(buf, sizeof(buf), "%02d:%02d", in.hh, in.mm);
        else snprintf(buf, sizeof(buf), "--:--");
        int x = 70 - BigWidth(buf) / 2, base = 37 + (big_asc_ - big_desc_) / 2;
        for (const char* p = buf; *p; p++) x += DrawBig(*p, x, base);
        if (in.time_ok) {
            snprintf(buf, sizeof(buf), "%02d", in.ss);
            DrawTextBase(SEC_, x + 3, base, buf, Rgb(255, 205, 40));
        }
        const int cx[4] = {3, 81, 3, 81}, cy[4] = {62, 62, 95, 95};
        const int tx = 21, tw = 76 - 21 - 2;
        const uint8_t* big[3] = {B13_, B12_, B11_};
        const uint8_t* sub[2] = {R10_, R9_};
        const uint16_t kLab = Rgb(150, 165, 205);
        // thoi tiet
        DrawSprite(Find(WeatherIcon(in)), 0, 0);
        if (in.weather_ok) snprintf(buf, sizeof(buf), "%d°C", in.temp);
        else snprintf(buf, sizeof(buf), "--°C");
        FitDraw(big, 3, cx[0] + tx, cy[0] + 2, tw, buf, nullptr, 0xFFFF);
        FitDraw(sub, 2, cx[0] + tx, cy[0] + 17, tw, in.weather_ok ? in.wdesc : "Thời tiết", nullptr, kLab);
        // khu vuc
        DrawSprite(Find("pin"), 0, 0);
        FitDraw(big, 3, cx[1] + tx, cy[1] + 2, tw, in.city, in.city_short, 0xFFFF);
        FitDraw(sub, 2, cx[1] + tx, cy[1] + 17, tw, "Khu vực", nullptr, kLab);
        // lich am
        DrawSprite(Find("cal"), 0, 0);
        if (in.lday > 0) {
            snprintf(buf, sizeof(buf), "%d/%d%s", in.lday, in.lmonth, in.lleap ? "N" : "");
            FitDraw(big, 3, cx[2] + tx, cy[2] + 2, tw, buf, nullptr, Rgb(255, 120, 120));
            if (in.lmonth == 1 && in.lday <= 3 && !in.lleap) snprintf(buf, sizeof(buf), "Mùng %d Tết", in.lday);
            else if (in.lday == 15) snprintf(buf, sizeof(buf), "Hôm nay rằm");
            else if (in.lday == 1) snprintf(buf, sizeof(buf), "Mùng 1");
            else snprintf(buf, sizeof(buf), "Tết %d ngày", in.tet_days);
            snprintf(alt, sizeof(alt), "Tết: %d", in.tet_days);
            FitDraw(sub, 2, cx[2] + tx, cy[2] + 17, tw, buf, alt, Rgb(255, 200, 120));
        } else {
            FitDraw(big, 3, cx[2] + tx, cy[2] + 2, tw, "--/--", nullptr, Rgb(255, 120, 120));
            FitDraw(sub, 2, cx[2] + tx, cy[2] + 17, tw, "Âm lịch", nullptr, kLab);
        }
        // tam trang
        const int m = std::clamp<int>(in.mood, 0, kMoodCount - 1);
        const uint16_t kMoodCol[] = {Rgb(255, 205, 60), Rgb(120, 220, 160), Rgb(140, 180, 255), Rgb(190, 160, 255)};
        DrawSprite(Find(kFaceName[m]), 0, 0);
        FitDraw(big, 3, cx[3] + tx, cy[3] + 2, tw, kMoodText[m], nullptr, kMoodCol[m]);
        FillRound(cx[3] + tx, cy[3] + 21, 34, 4, Rgb(45, 55, 95));
        int fw = std::clamp(34 * in.mood_pct / 100, 0, 34);
        if (fw >= 3) FillRound(cx[3] + tx, cy[3] + 21, fw, 4, kMoodCol[m]);
        DrawSprite(Find("heart"), 0, 0);
        snprintf(buf, sizeof(buf), "%d", std::max<int>(1, in.bond));
        DrawTextBase(B11_, cx[3] + 68, cy[3] + 27, buf, Rgb(255, 110, 150));
    }

    const uint8_t* blob_;
    size_t size_;
    bool ok_ = false;
    int w_ = 0, h_ = 0;
    uint16_t* out_ = nullptr;
    int16_t big_asc_ = 0, big_desc_ = 0;
    const uint8_t *R11_ = nullptr, *R10_ = nullptr, *B14_ = nullptr, *B16_ = nullptr, *B18_ = nullptr,
                  *B11_ = nullptr, *SEC_ = nullptr, *R9_ = nullptr, *B12_ = nullptr, *B13_ = nullptr;

    static constexpr uint16_t Rgb(int r, int g, int b) { return uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }

    template <typename T>
    static T Rd(const uint8_t* p) { T v; memcpy(&v, p, sizeof(T)); return v; }

    const uint8_t* Find(const char* name) const {
        if (!ok_) return nullptr;
        uint32_t n = Rd<uint32_t>(blob_ + 4);
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t* e = blob_ + 8 + 24 * i;
            if (strncmp(reinterpret_cast<const char*>(e), name, 16) == 0) {
                uint32_t off = Rd<uint32_t>(e + 16), sz = Rd<uint32_t>(e + 20);
                return off + sz <= size_ ? blob_ + off : nullptr;
            }
        }
        return nullptr;
    }
    const uint8_t* FindFont(const char* name) const { return Find(name); }

    inline void Blend(int x, int y, uint16_t c, int a) {
        if (a <= 0 || x < 0 || y < 0 || x >= w_ || y >= h_) return;
        uint16_t& d = out_[y * w_ + x];
        if (a >= 255) { d = c; return; }
        const int r = (((c >> 11) & 31) * a + ((d >> 11) & 31) * (255 - a) + 127) / 255;
        const int g = (((c >> 5) & 63) * a + ((d >> 5) & 63) * (255 - a) + 127) / 255;
        const int b = ((c & 31) * a + (d & 31) * (255 - a) + 127) / 255;
        d = uint16_t((r << 11) | (g << 5) | b);
    }

    void DrawBg() {
        const uint8_t* p = Find("bg");
        size_t i = 0, n = size_t(w_) * h_;
        if (p == nullptr) { memset(out_, 0, n * 2); return; }
        while (i < n) {
            uint16_t cnt = Rd<uint16_t>(p), col = Rd<uint16_t>(p + 2);
            p += 4;
            for (int k = 0; k < cnt && i < n; k++) out_[i++] = col;
        }
    }

    // Sprite: w,h,ox,oy,adv,pad; mau w*h u16; alpha w*h u8. Ve tai (ox+dx, oy+dy)
    int DrawSprite(const uint8_t* s, int dx, int dy) {
        if (s == nullptr) return 0;
        const int w = Rd<uint16_t>(s), h = Rd<uint16_t>(s + 2), ox = Rd<int16_t>(s + 4), oy = Rd<int16_t>(s + 6);
        const uint8_t* col = s + 12;
        const uint8_t* al = col + size_t(w) * h * 2;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const int i = y * w + x;
                Blend(ox + dx + x, oy + dy + y, Rd<uint16_t>(col + 2 * i), al[i]);
            }
        return Rd<uint16_t>(s + 8);
    }

    const uint8_t* BigSprite(char c) const {
        char n[8] = "big0";
        n[3] = c == ':' ? 'c' : c;
        return (c == ':' || (c >= '0' && c <= '9')) ? Find(n) : nullptr;
    }
    int BigWidth(const char* s) const {
        int w = 0;
        for (; *s; s++) {
            if (*s == '-') { w += Rd<uint16_t>(BigSprite('0') + 8); continue; }
            const uint8_t* g = BigSprite(*s);
            if (g) w += Rd<uint16_t>(g + 8);
        }
        return w;
    }
    int DrawBig(char c, int x, int base) {
        if (c == '-') {   // chua co gio: gach ngang
            const uint8_t* z = BigSprite('0');
            const int adv = z ? Rd<uint16_t>(z + 8) : 30;
            for (int y = base - 26; y < base - 19; y++)
                for (int k = x + 6; k < x + adv - 6; k++) Blend(k, y, Rgb(140, 160, 210), 255);
            return adv;
        }
        return DrawSprite(BigSprite(c), x, base);
    }

    // ---- font: hdr i16 asc, desc; u16 n; n x 16 byte {u32 cp; i8 x0,y0; u8 w,h,adv,pad; u16 pad; u32 off}; bitmap A4
    static int Asc(const uint8_t* f) { return f ? Rd<int16_t>(f) : 0; }
    static uint32_t NextCp(const char*& s) {
        const uint8_t* u = reinterpret_cast<const uint8_t*>(s);
        uint32_t c = u[0];
        int n = 0;
        if (c < 0x80) n = 0;
        else if ((c & 0xE0) == 0xC0) { c &= 0x1F; n = 1; }
        else if ((c & 0xF0) == 0xE0) { c &= 0x0F; n = 2; }
        else { c &= 0x07; n = 3; }
        s++;
        for (int i = 0; i < n && (*s & 0xC0) == 0x80; i++) c = (c << 6) | (*s++ & 0x3F);
        return c;
    }
    static const uint8_t* Glyph(const uint8_t* f, uint32_t cp) {
        if (f == nullptr) return nullptr;
        int lo = 0, hi = Rd<uint16_t>(f + 4) - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            const uint8_t* g = f + 6 + 16 * mid;
            uint32_t c = Rd<uint32_t>(g);
            if (c == cp) return g;
            if (c < cp) lo = mid + 1; else hi = mid - 1;
        }
        return nullptr;
    }
    static int TextWidth(const uint8_t* f, const char* s) {
        int w = 0;
        while (*s) {
            const uint8_t* g = Glyph(f, NextCp(s));
            w += g ? g[8] : (f ? 4 : 0);
        }
        return w;
    }
    // Ve theo duong chan chu (baseline)
    int DrawTextBase(const uint8_t* f, int x, int base, const char* s, uint16_t c) {
        if (f == nullptr) return x;
        const int n = Rd<uint16_t>(f + 4);
        const uint8_t* bits = f + 6 + 16 * n;
        while (*s) {
            const uint8_t* g = Glyph(f, NextCp(s));
            if (g == nullptr) { x += 4; continue; }
            const int x0 = int8_t(g[4]), y0 = int8_t(g[5]), gw = g[6], gh = g[7];
            const uint8_t* b = bits + Rd<uint32_t>(g + 12);
            for (int i = 0; i < gw * gh; i++) {
                int a = (b[i >> 1] >> ((i & 1) * 4)) & 15;
                if (a) Blend(x + x0 + i % gw, base + y0 + i / gw, c, a * 17);
            }
            x += g[8];
        }
        return x;
    }
    // Ve theo dinh chu (nhu PIL anchor "lt")
    int DrawText(const uint8_t* f, int x, int top, const char* s, uint16_t c) { return DrawTextBase(f, x, top + Asc(f), s, c); }
    void DrawTextC(const uint8_t* f, int cx, int top, const char* s, uint16_t c) { DrawText(f, cx - TextWidth(f, s) / 2, top, s, c); }

    // Chu to (18), khong vua thi 14, roi ten ngan
    void FitText(int x, int top, int maxw, const char* full, const char* shrt, uint16_t c) {
        const uint8_t* fonts[2] = {B18_, B14_};
        const char* names[2] = {full, (shrt && *shrt) ? shrt : full};
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < 2; i++)
                if (TextWidth(fonts[i], names[k]) <= maxw || (k == 1 && i == 1)) {
                    DrawText(fonts[i], x, top + (i == 0 ? 0 : 2), names[k], c);
                    return;
                }
    }

    void FillRound(int x, int y, int w, int h, uint16_t c) {
        const float rad = h / 2.0f;
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++) {
                float px = xx + 0.5f, py = yy + 0.5f, dx = 0;
                if (px < rad) dx = rad - px; else if (px > w - rad) dx = px - (w - rad);
                float dy = py - rad, d = dx * dx + dy * dy;
                int a = d <= (rad - 0.5f) * (rad - 0.5f) ? 255 : d >= (rad + 0.5f) * (rad + 0.5f) ? 0 : 128;
                Blend(x + xx, y + yy, c, a);
            }
    }
};

}  // namespace dash
