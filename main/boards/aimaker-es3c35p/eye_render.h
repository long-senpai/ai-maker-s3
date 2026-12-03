#pragma once
// Mat phat sang trong kinh mu robot. C++ thuan (khong ESP-IDF) de chay thu tren PC.
// Ve cong (additive) len anh nen: out = bg + glow(mat), nen vien kinh/phan chieu van giu nguyen.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#pragma GCC push_options
#pragma GCC optimize("O2")

namespace eyes {

enum Mode { kIdle, kListening, kThinking, kSpeaking, kHappy, kSurprised, kSleep, kLove, kSad, kModeCount };

struct Params {
    int mode = kIdle;
    float t = 0;          // giay
    float since = 10;     // giay tu luc doi mode (hieu ung "nhay" mat)
    float level = 0;      // 0..1 do to am thanh (nghe / noi)
    float gaze = 0;       // -1..1 liec ngang
    float blink = 0;      // 0..1 (chi mode co mat mo)
};

namespace detail {
inline float Clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
inline float Len(float x, float y) { return sqrtf(x * x + y * y); }
inline float Seg(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = Clamp01((pax * bax + pay * bay) / (bax * bax + bay * bay + 1e-6f));
    return Len(pax - bax * h, pay - bay * h);
}
inline float Ellipse(float x, float y, float rx, float ry) {
    float k = Len(x / rx, y / ry);
    return (k - 1) * std::min(rx, ry);
}
// Cung tron ban kinh r quanh truc +y (y huong len), nua goc mo a
inline float Arc(float x, float y, float r, float a) {
    x = fabsf(x);
    float sx = sinf(a), cy = cosf(a);
    if (cy * x > sx * y) return Len(x - sx * r, y - cy * r);
    return fabsf(Len(x, y) - r);
}
inline float Heart(float x, float y) {   // y len tren, day tim o (0,0), cao ~1
    x = fabsf(x);
    if (y + x > 1) return Len(x - 0.25f, y - 0.75f) - 0.35355f;
    float a = Len(x, y - 1);
    float m = 0.5f * std::max(x + y, 0.0f);
    float b = Len(x - m, y - m);
    return std::min(a, b) * (x - y > 0 ? 1.0f : -1.0f);
}
inline float FastExp(float x) {   // e^-x, x >= 0
    x = 1 + x * (1.0f / 16);
    x *= x; x *= x; x *= x; x *= x;
    return 1 / x;
}
}  // namespace detail

// Gia tri tinh 1 lan moi frame (tranh sinf/cosf trong vong lap pixel)
struct Prep {
    float bar_h[2][4];   // chieu cao cot (mode nghe), [mat][cot]
    float heart_s;       // co tim
    float arc_s, arc_c;  // sin/cos nua goc cung
};

inline void Prepare(const Params& p, Prep& q) {
    for (int e = 0; e < 2; e++)
        for (int i = 0; i < 4; i++) {
            float ph = p.t * 7.0f + i * 1.7f + (e ? 2.3f : 0);
            q.bar_h[e][i] = 7 + (6 + 10 * p.level) * (0.5f + 0.5f * sinf(ph)) + (i == 1 || i == 2 ? 4 : 0);
        }
    q.heart_s = 25 * (1 + 0.07f * sinf(p.t * 7));
    q.arc_s = sinf(1.0f);
    q.arc_c = cosf(1.0f);
}

namespace detail {
inline float ArcSC(float x, float y, float r, float s, float c) {
    x = fabsf(x);
    if (c * x > s * y) return Len(x - s * r, y - c * r);
    return fabsf(Len(x, y) - r);
}
}  // namespace detail

// Khoang cach co dau toi hinh mat tai (x,y) trong khung cua mat (tam = 0,0, y xuong).
inline float EyeSdf(const Params& p, const Prep& q, float x, float y, bool left) {
    using namespace detail;
    float u = left ? x : -x;   // + = huong vao giua mat
    switch (p.mode) {
    case kListening: {
        float d = 1e9f;
        const float* hh = q.bar_h[left ? 0 : 1];
        for (int i = 0; i < 4; i++) {
            float bx = -10.5f + i * 7;
            if (fabsf(x - bx) > 12) continue;
            d = std::min(d, Seg(x, y, bx, -hh[i], bx, hh[i]) - 2.4f);
        }
        return d;
    }
    case kThinking:
    case kSad: {
        float slope = p.mode == kThinking ? 0.38f : -0.32f;   // thinking: mi xien vao giua
        float line = -3 + slope * u;
        float e = Ellipse(x, y - 2, 19, 12);
        return std::max(e, line - y);
    }
    case kHappy: {
        float d1 = Seg(u, y, -9, -11, 9, 0), d2 = Seg(u, y, 9, 0, -9, 11);
        return std::min(d1, d2) - 3.4f;
    }
    case kSurprised:
        return Ellipse(x, y, 11.5f, 17);
    case kSleep:
        return ArcSC(x, y + 9, 15, q.arc_s, q.arc_c) - 2.8f;      // "‿"
    case kLove: {
        float s = q.heart_s;
        return Heart(x / s, -(y - s * 0.55f) / s) * s;
    }
    case kIdle:
    case kSpeaking:
    default:
        return ArcSC(x, -(y - 9), 16, q.arc_s, q.arc_c) - 3.0f;   // "^"
    }
}

// Ve mat cong len bg (w x h, RGB565 native), ghi vao out. Chi hang y0..y1.
inline void Render(const uint16_t* bg, uint16_t* out, int w, int h, const Params& p, const Prep& q,
                   float cx, float cy, int y0 = 0, int y1 = -1) {
    using namespace detail;
    if (y1 < 0 || y1 > h) y1 = h;
    const float S = 1.3f, invS = 1 / S;         // co mat (hinh dinh nghia o S = 1)
    const float kEx = 40;                       // nua khoang cach 2 mat (don vi S = 1)
    const float kBox = 30, kGlow = 11;          // nua khung hinh mat + vien glow (don vi S = 1)
    float ox = p.gaze * 6, oy = 0, sy = 1, sx = 1;
    switch (p.mode) {
    case kIdle: oy = 1.5f * sinf(p.t * 1.8f); break;
    case kSpeaking: oy = -2.5f * fabsf(sinf(p.t * 9)) * (0.4f + p.level); break;
    case kHappy: oy = -3 * fabsf(sinf(p.t * 6)); break;
    case kSleep: oy = 2 * sinf(p.t * 1.2f); break;
    case kSurprised: sx = sy = 1 + 0.04f * sinf(p.t * 20) * FastExp(p.since * 4); break;
    default: break;
    }
    if (p.blink > 0 && (p.mode == kSurprised || p.mode == kLove)) sy *= 1 - 0.9f * p.blink;
    if (p.since < 0.18f) { float k = p.since / 0.18f; sy *= 0.15f + 0.85f * k * (2 - k); }
    const float isx = 1 / sx, isy = 1 / sy, smin = std::min(sx, sy) * S;

    const float br = (p.mode == kListening || p.mode == kSpeaking) ? 1.0f + 0.25f * p.level : 1.0f;
    const float cr = 0.27f * br, cg = 0.88f * br, cb = 1.0f * br;      // cyan
    const bool blush = p.mode == kHappy || p.mode == kLove;
    const bool mouth = p.mode == kSurprised;
    const float lim = kBox + kGlow;

    // Cot man hinh nam trong khung moi mat (bo qua phan con lai: chi chep nen)
    int ex0[2], ex1[2];
    for (int e = 0; e < 2; e++) {
        float c = cx + ((e ? kEx : -kEx) + ox) * S;
        ex0[e] = std::max(0, int(c - lim * S));
        ex1[e] = std::min(w, int(c + lim * S) + 1);
    }
    for (int y = y0; y < y1; y++) {
        const uint16_t* bgr = bg + y * w;
        uint16_t* o = out + y * w;
        memcpy(o, bgr, size_t(w) * 2);
        const float py = (y + 0.5f - cy) * invS - oy;
        if (fabsf(py) > lim + (mouth ? 30 : 0) + (blush ? 10 : 0)) continue;
        int xa = std::min(ex0[0], ex0[1]), xb = std::max(ex1[0], ex1[1]);
        for (int x = xa; x < xb; x++) {
            const float px = (x + 0.5f - cx) * invS - ox;
            float d = 1e9f;
            for (int e = 0; e < 2; e++) {
                if (x < ex0[e] || x >= ex1[e]) continue;
                const bool left = e == 0;
                float lx = (px - (left ? -kEx : kEx)) * isx, ly = py * isy;
                if (fabsf(ly) > lim) continue;
                d = std::min(d, EyeSdf(p, q, lx, ly, left) * smin);
            }
            if (mouth && fabsf(px) < 14 && fabsf(py - 30) < 16) d = std::min(d, Ellipse(px, py - 30, 5, 5.5f) * S);
            float pr = 0, pg = 0, pb = 0;
            if (d < 14) {
                float core = Clamp01(0.5f - d);
                float glow = d > 0 ? 0.55f * FastExp(d * 0.32f) : 0.55f;
                float a = core + glow * (1 - core);
                float hot = Clamp01(-d * 0.35f) * 0.45f;
                pr = a * cr + hot; pg = a * cg + hot * 0.5f; pb = a * cb;
            }
            if (blush && fabsf(py - 22) < 8) {
                float bd = 1e9f;
                for (int e = 0; e < 2; e++) {
                    float bx = px - (e ? kEx + 6 : -kEx - 6), by = py - 22;
                    if (fabsf(bx) > 10) continue;
                    bd = std::min({bd, Seg(bx, by, -5, 2, -2, -2), Seg(bx, by, 1, 2, 4, -2)});
                }
                bd *= S;
                float bc = Clamp01(1.6f - bd) * 0.8f + (bd < 8 ? 0.15f * FastExp(bd * 0.5f) : 0);
                pr += bc * 1.0f; pg += bc * 0.45f; pb += bc * 0.7f;
            }
            if (pr + pg + pb <= 0.004f) continue;
            uint16_t b = bgr[x];
            int r = (b >> 11) + int(pr * 31 + 0.5f);
            int g = ((b >> 5) & 63) + int(pg * 63 + 0.5f);
            int bl = (b & 31) + int(pb * 31 + 0.5f);
            o[x] = uint16_t((std::min(r, 31) << 11) | (std::min(g, 63) << 5) | std::min(bl, 31));
        }
    }
}

}  // namespace eyes

#pragma GCC pop_options
