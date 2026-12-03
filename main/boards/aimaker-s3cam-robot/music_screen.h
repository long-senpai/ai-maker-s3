#pragma once
// Man hinh phat nhac don gian cho man mau nho (160x128, 128x128): nen den, mot mau xanh ngoc.
// Thanh tren (WiFi, loa + am luong, gio) + vach xanh, o not nhac, ten bai + ca si, pho song,
// thanh tien do + thoi gian. Khong co nut (man khong cam ung).
// Chi ve hinh vao buffer RGB565; chu (ten bai, ca si, am luong, gio, thoi gian) do LVGL ve de co
// dau tieng Viet, dat theo Layout. Dung chung cho robot V2 (CarDisplay) va kit AI Maker S3.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace music_ui {

struct Layout {
    int w = 0, h = 0;
    int line_y = 16;                // vach xanh duoi thanh tren
    int vol_icon_x = 0, vol_x = 0;  // bieu tuong loa, chu am luong
    int icon_x = 0, icon_y = 0, icon = 0;   // o not nhac
    int text_x = 0, text_w = 0, title_y = 0, artist_y = 0;
    int bars_x0 = 0, bars_x1 = 0, bars_y0 = 0, bars_y1 = 0;
    int prog_y = 0, bar_x0 = 0, bar_x1 = 0;
    int time_y = 0;                 // chu thoi gian duoi thanh: trai = da phat, phai = tong
};

inline Layout MakeLayout(int w, int h) {
    Layout L;
    L.w = w;
    L.h = h;
    L.vol_icon_x = w >= 150 ? w / 2 - 24 : 30;
    L.vol_x = L.vol_icon_x + 15;
    // Tren: not nhac + ten bai/ca si; giua: thanh tien do + thoi gian; duoi: pho song cau vong
    L.icon = 30;
    L.icon_x = 4;
    L.icon_y = L.line_y + 4;
    L.text_x = L.icon_x + L.icon + 5;
    L.text_w = w - L.text_x - 3;
    L.title_y = L.icon_y - 1;
    L.artist_y = L.icon_y + 15;
    L.bar_x0 = 6;
    L.bar_x1 = w - 7;
    L.prog_y = L.icon_y + L.icon + 6;
    L.time_y = L.prog_y + 3;
    L.bars_x0 = 4;
    L.bars_x1 = w - 5;
    L.bars_y0 = L.time_y + 18;
    L.bars_y1 = h - 4;
    return L;
}

class Renderer {
public:
    // progress: 0..1 cua bai, < 0 = phat truc tiep (radio). level: do lon 0..1. wifi: 0..3 vach.
    void Render(uint16_t* buf, const Layout& L, float level, int64_t now_ms, float progress, int wifi) {
        buf_ = buf;
        w_ = L.w;
        h_ = L.h;
        smooth_ += (level - smooth_) * (level > smooth_ ? 0.6f : 0.2f);
        if (int(static_.size()) != w_ * h_ || wifi != wifi_) {   // phan tinh: ve 1 lan
            wifi_ = wifi;
            static_.assign(size_t(w_) * h_, 0);
            uint16_t* out = buf_;
            buf_ = static_.data();
            DrawTopBar(L);
            DrawIcon(L);
            buf_ = out;
        }
        memcpy(buf_, static_.data(), static_.size() * sizeof(uint16_t));
        DrawBars(L, float(now_ms));
        DrawProgress(L, float(now_ms), progress);
    }

private:
    struct Rgb {
        float r, g, b;
    };
    static constexpr Rgb kCyan{0.0f, 0.88f, 1.0f};
    static constexpr Rgb kWhite{0.95f, 0.97f, 1.0f};
    static constexpr Rgb kTrack{0.22f, 0.24f, 0.30f};

    uint16_t* buf_ = nullptr;
    int w_ = 0, h_ = 0;
    int wifi_ = -1;
    std::vector<uint16_t> static_;
    float smooth_ = 0;
    float bands_[40] = {};
    float peaks_[40] = {};

    static uint16_t Pack(Rgb c) {
        auto q = [](float v, int m) { return int(std::clamp(v, 0.0f, 1.0f) * m + 0.5f); };
        return uint16_t((q(c.r, 31) << 11) | (q(c.g, 63) << 5) | q(c.b, 31));
    }
    static Rgb Unpack(uint16_t p) {
        return {((p >> 11) & 31) / 31.0f, ((p >> 5) & 63) / 63.0f, (p & 31) / 31.0f};
    }
    void Blend(int x, int y, Rgb c, float a) {
        if (x < 0 || y < 0 || x >= w_ || y >= h_ || a <= 0.004f) return;
        uint16_t& p = buf_[y * w_ + x];
        if (a >= 0.996f) { p = Pack(c); return; }
        Rgb o = Unpack(p);
        p = Pack({o.r + (c.r - o.r) * a, o.g + (c.g - o.g) * a, o.b + (c.b - o.b) * a});
    }
    void FillRect(int x0, int y0, int x1, int y1, Rgb c) {
        uint16_t v = Pack(c);
        for (int y = std::max(0, y0); y <= std::min(h_ - 1, y1); y++)
            for (int x = std::max(0, x0); x <= std::min(w_ - 1, x1); x++) buf_[y * w_ + x] = v;
    }
    void Disc(float cx, float cy, float r, Rgb c) {
        for (int y = int(cy - r - 1); y <= int(cy + r + 1); y++)
            for (int x = int(cx - r - 1); x <= int(cx + r + 1); x++) {
                float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy) - r;
                Blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
            }
    }
    void Line(float ax, float ay, float bx, float by, float th, Rgb c) {
        const float dx = bx - ax, dy = by - ay, len2 = std::max(dx * dx + dy * dy, 0.0001f);
        for (int y = int(std::min(ay, by) - th); y <= int(std::max(ay, by) + th); y++)
            for (int x = int(std::min(ax, bx) - th); x <= int(std::max(ax, bx) + th); x++) {
                float px = x + 0.5f - ax, py = y + 0.5f - ay;
                float k = std::clamp((px * dx + py * dy) / len2, 0.0f, 1.0f);
                float d = std::hypot(px - k * dx, py - k * dy) - th / 2;
                Blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
            }
    }
    // Cung tron quanh huong dir_deg (0 = len tren, 90 = sang phai), rong +-half_deg
    void Arc(float cx, float cy, float r, float half_deg, float dir_deg, float th, Rgb c) {
        const float dir = dir_deg * 3.14159f / 180, half = half_deg * 3.14159f / 180;
        for (int y = int(cy - r - th); y <= int(cy + r + th); y++)
            for (int x = int(cx - r - th); x <= int(cx + r + th); x++) {
                float px = x + 0.5f - cx, py = y + 0.5f - cy;
                float ang = std::atan2(px, -py) - dir;
                while (ang > 3.14159f) ang -= 6.28318f;
                while (ang < -3.14159f) ang += 6.28318f;
                if (std::fabs(ang) > half) continue;
                float d = std::fabs(std::hypot(px, py) - r) - th / 2;
                Blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
            }
    }
    void RoundRectOutline(float x0, float y0, float x1, float y1, float rad, float th, Rgb c) {
        for (int y = int(y0) - 2; y <= int(y1) + 2; y++)
            for (int x = int(x0) - 2; x <= int(x1) + 2; x++) {
                float px = x + 0.5f, py = y + 0.5f;
                float cx = std::clamp(px, x0 + rad, x1 - rad), cy = std::clamp(py, y0 + rad, y1 - rad);
                float d = std::fabs(std::hypot(px - cx, py - cy) - rad) - th / 2;
                Blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
            }
    }

    void DrawTopBar(const Layout& L) {
        // WiFi: cham + 3 cung; cung vuot muc song thi mo
        const float cx = 10, cy = 13;
        Disc(cx, cy - 0.5f, 1.4f, kWhite);
        for (int i = 0; i < 3; i++) Arc(cx, cy, 3.8f + i * 3.2f, 45, 0, 1.6f, i < wifi_ ? kWhite : kTrack);
        // Loa
        const float sx = L.vol_icon_x, sy = 7.5f;
        FillRect(int(sx), int(sy - 2), int(sx + 2), int(sy + 2), kWhite);
        Line(sx + 2.5f, sy - 1.5f, sx + 6, sy - 5, 1.6f, kWhite);
        Line(sx + 2.5f, sy + 1.5f, sx + 6, sy + 5, 1.6f, kWhite);
        Line(sx + 6, sy - 5, sx + 6, sy + 5, 1.6f, kWhite);
        Arc(sx + 7, sy, 3, 50, 90, 1.3f, kWhite);
        Arc(sx + 7, sy, 6, 50, 90, 1.3f, kWhite);
        // vach xanh
        FillRect(3, L.line_y, L.w - 4, L.line_y + 1, kCyan);
    }

    void DrawIcon(const Layout& L) {
        const float x0 = L.icon_x, y0 = L.icon_y, s = float(L.icon);
        RoundRectOutline(x0 + 1.5f, y0 + 1.5f, x0 + s - 1.5f, y0 + s - 1.5f, s * 0.2f, 2.6f, kCyan);
        // not nhac doi: 2 dau tron + 2 than + thanh noi
        const float u = s / 44.0f;
        const float r = 4.8f * u;
        const float ax = x0 + 15 * u, ay = y0 + 31 * u, bx = x0 + 29 * u, by = y0 + 28 * u;
        Disc(ax, ay, r, kCyan);
        Disc(bx, by, r, kCyan);
        Line(ax + r - 1.2f, ay, ax + r - 1.2f, y0 + 14 * u, 2.6f * u, kCyan);
        Line(bx + r - 1.2f, by, bx + r - 1.2f, y0 + 11 * u, 2.6f * u, kCyan);
        Line(ax + r - 1.2f, y0 + 14 * u, bx + r - 1.2f, y0 + 11 * u, 4.4f * u, kCyan);
    }

    // Mau cau vong theo vi tri cot: do -> cam -> vang -> xanh la -> xanh ngoc
    static Rgb Rainbow(float u) {
        static constexpr Rgb k[5] = {{1.0f, 0.15f, 0.25f}, {1.0f, 0.5f, 0.05f}, {1.0f, 0.9f, 0.1f}, {0.2f, 0.95f, 0.3f},
                                     {0.0f, 0.85f, 1.0f}};
        float x = std::clamp(u, 0.0f, 1.0f) * 4;
        int a = std::min(3, int(x));
        float t = x - a;
        return {k[a].r + (k[a + 1].r - k[a].r) * t, k[a].g + (k[a + 1].g - k[a].g) * t, k[a].b + (k[a + 1].b - k[a].b) * t};
    }

    // Pho song kieu den LED: cot chia o, mau cau vong theo cot, o tren sang hon; cham dinh roi cham
    void DrawBars(const Layout& L, float t) {
        const int bw = 4, gap = 2, seg = 3, sgap = 1;
        const int span = L.bars_x1 - L.bars_x0 + 1;
        const int n = std::min(40, (span + gap) / (bw + gap));
        const int x0 = L.bars_x0 + (span - (n * (bw + gap) - gap)) / 2;
        const int H = L.bars_y1 - L.bars_y0 + 1;
        const int nseg = (H + sgap) / (seg + sgap);
        for (int i = 0; i < n; i++) {
            float u = (i + 0.5f) / n;
            // tram manh ben trai, giam dan sang phai, kem dao dong rieng tung cot
            float shape = 1.0f - 0.55f * u + 0.18f * std::sin(u * 13.0f + 0.7f);
            float wob = 0.5f + 0.5f * std::fabs(std::sin(t * (0.006f + 0.0013f * (i % 5)) + i * 1.9f));
            float target = std::clamp(smooth_ * 1.6f * shape * (0.3f + 0.7f * wob), 0.0f, 1.0f);
            bands_[i] += (target - bands_[i]) * (target > bands_[i] ? 0.65f : 0.18f);
            peaks_[i] = std::max(peaks_[i] - 0.012f, bands_[i]);
            const Rgb c = Rainbow(u);
            const Rgb dim{c.r * 0.16f, c.g * 0.16f, c.b * 0.16f};
            const int lit = std::max(1, int(bands_[i] * nseg + 0.5f));
            const int x = x0 + i * (bw + gap);
            for (int k = 0; k < nseg; k++) {
                const int yb = L.bars_y1 - k * (seg + sgap);
                FillRect(x, yb - seg + 1, x + bw - 1, yb, k < lit ? c : dim);
            }
            const int pk = std::min(nseg - 1, int(peaks_[i] * nseg + 0.5f));
            if (pk >= lit) {
                const int yb = L.bars_y1 - pk * (seg + sgap);
                FillRect(x, yb - 1, x + bw - 1, yb, kWhite);
            }
        }
    }

    void DrawProgress(const Layout& L, float t, float progress) {
        const int y = L.prog_y, x0 = L.bar_x0, x1 = L.bar_x1;
        FillRect(x0, y - 1, x1, y + 1, kTrack);
        if (progress < 0) {   // radio: doan sang chay qua lai
            const int seg = (x1 - x0) / 4;
            const int pos = x0 + int((0.5f + 0.5f * std::sin(t * 0.0015f)) * (x1 - x0 - seg));
            FillRect(pos, y - 1, pos + seg, y + 1, kCyan);
            return;
        }
        const int xe = x0 + int((x1 - x0) * std::clamp(progress, 0.0f, 1.0f));
        FillRect(x0, y - 1, xe, y + 1, kCyan);
        Disc(xe + 0.5f, y + 0.5f, 3.4f, kWhite);
    }
};

}  // namespace music_ui
