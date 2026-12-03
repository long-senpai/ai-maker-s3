#pragma once
// Robot face renderer: 11 eye styles x 11 expressions, drawn procedurally (SDF) into an
// RGB565 buffer. Pure C++ (no ESP-IDF), so the same code runs in the PC preview harness.
//
// Each eye is evaluated in a local frame: u = horizontal, + toward the face centre (mirrored
// for the left eye), v = vertical, + down. An expression is a set of generic modifiers
// (open, lid slant/drop, happy cut, scale, glyph) applied on top of the style's shape SDF,
// so every style gets every expression for free.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>

#pragma GCC push_options
#pragma GCC optimize("O2")

namespace face {

enum Style {
    kClassic, kRoundEye, kPixel, kDotMatrix, kScanHud, kDualLine,
    kCyberpunk, kMecha, kGoggles, kAnime, kMatrix, kStyleCount
};
enum Expr {
    kNeutral, kHappy, kSad, kAngry, kSurprised, kLove, kSleepy, kWink,
    kThinking, kConfused, kWarning, kExprCount
};

inline const char* StyleName(int s) {
    static const char* n[] = {"classic", "round_eye", "pixel", "dot_matrix", "scan_hud", "dual_line",
                              "cyberpunk", "mecha", "goggles", "anime", "matrix"};
    return (s >= 0 && s < kStyleCount) ? n[s] : "classic";
}
inline int StyleFromName(const char* name) {
    for (int i = 0; i < kStyleCount; i++)
        if (strcmp(name, StyleName(i)) == 0) return i;
    return -1;
}
inline const char* ExprName(int e) {
    static const char* n[] = {"neutral", "happy", "sad", "angry", "surprised", "love", "sleepy",
                              "wink", "thinking", "confused", "warning"};
    return (e >= 0 && e < kExprCount) ? n[e] : "neutral";
}
// xiaozhi emotion names -> expression
inline Expr ExprFromEmotion(const char* e) {
    static const struct { const char* name; Expr x; } map[] = {
        {"happy", kHappy}, {"laughing", kHappy}, {"funny", kHappy}, {"relaxed", kHappy},
        {"delicious", kHappy}, {"confident", kHappy}, {"cool", kHappy}, {"silly", kHappy},
        {"sad", kSad}, {"crying", kSad}, {"embarrassed", kSad},
        {"angry", kAngry}, {"surprised", kSurprised}, {"shocked", kSurprised},
        {"loving", kLove}, {"kissy", kLove}, {"sleepy", kSleepy}, {"winking", kWink},
        {"thinking", kThinking}, {"confused", kConfused}, {"warning", kWarning},
    };
    for (auto& m : map)
        if (strcmp(e, m.name) == 0) return m.x;
    return kNeutral;
}

// Mau mat: 0 = theo kieu mat, 1..9 mau co dinh, 10 = cau vong (chuyen mau theo thoi gian)
enum { kColorAuto = 0, kColorRainbow = 10, kColorCount = 11 };
inline const char* ColorName(int c) {
    static const char* n[] = {"auto", "cyan", "blue", "green", "pink", "purple", "red", "orange", "yellow",
                              "white", "rainbow"};
    return (c >= 0 && c < kColorCount) ? n[c] : "auto";
}
inline int ColorFromName(const char* name) {
    for (int i = 0; i < kColorCount; i++)
        if (strcmp(name, ColorName(i)) == 0) return i;
    return -1;
}

// Co mat: 0 nho (goc), 1 vua, 2 to. Moi kieu tu gioi han de khong tran mep man.
enum { kSizeCount = 3 };
inline const char* SizeName(int z) {
    static const char* n[] = {"small", "medium", "large"};
    return (z >= 0 && z < kSizeCount) ? n[z] : "small";
}
inline int SizeFromName(const char* name) {
    for (int i = 0; i < kSizeCount; i++)
        if (strcmp(name, SizeName(i)) == 0) return i;
    return -1;
}

struct State {
    int style = kClassic;
    int color = kColorAuto;
    int size = 0;
    int expr = kNeutral;
    float t = 0;               // seconds
    float blink = 0;           // 0 open .. 1 closed
    float gaze_x = 0, gaze_y = 0;  // -1..1
    bool speaking = false, listening = false;
};

// Idle life: blinking, wandering gaze. Call Update(dt) each frame, then copy into State.
class Animator {
public:
    void Update(float dt, int expr) {
        t_ += dt;
        if (t_ >= next_blink_) { blink_start_ = t_; next_blink_ = t_ + 2.5f + Rand() * 3.0f; }
        float bt = (t_ - blink_start_) / 0.16f;
        blink_ = (bt >= 0 && bt < 1) ? 1 - fabsf(bt * 2 - 1) : 0;
        if (expr == kSleepy) blink_ = 0;
        if (t_ >= next_gaze_) {
            tx_ = (Rand() * 2 - 1) * 0.7f; ty_ = (Rand() * 2 - 1) * 0.4f;
            if (Rand() < 0.35f) tx_ = ty_ = 0;
            next_gaze_ = t_ + 1.5f + Rand() * 2.5f;
        }
        float k = 1 - expf(-dt * 10);
        gx_ += (tx_ - gx_) * k; gy_ += (ty_ - gy_) * k;
    }
    void Apply(State& s) const {
        s.t = t_; s.blink = blink_;
        s.gaze_x = gx_; s.gaze_y = gy_;
        if (s.expr == kThinking) { s.gaze_x = 0.75f; s.gaze_y = -0.7f; }
        if (s.listening) { s.gaze_x *= 0.3f; s.gaze_y *= 0.3f; }
    }
private:
    float t_ = 0, blink_ = 0, blink_start_ = -1, next_blink_ = 2, next_gaze_ = 1;
    float gx_ = 0, gy_ = 0, tx_ = 0, ty_ = 0;
    uint32_t seed_ = 12345;
    float Rand() { seed_ = seed_ * 1664525u + 1013904223u; return (seed_ >> 8) / 16777216.0f; }
};

// ------------------------------------------------------------------ internals
namespace detail {

struct Col { float r, g, b; };
inline Col operator*(Col c, float k) { return {c.r * k, c.g * k, c.b * k}; }
inline Col operator+(Col a, Col b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
inline Col Mix(Col a, Col b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

constexpr Col kCyan = {0.30f, 0.88f, 1.00f};
constexpr Col kPink = {1.00f, 0.32f, 0.85f};
constexpr Col kGreen = {0.20f, 1.00f, 0.35f};
constexpr Col kRed = {1.00f, 0.25f, 0.20f};
constexpr Col kLoveC = {1.00f, 0.38f, 0.70f};
constexpr Col kWhite = {1, 1, 1};

// e^x cho x <= 0 (Schraudolph, sai so vai %): du cho glow, nhanh hon expf nhieu lan
inline float FastExp(float x) {
    if (x < -15.0f) return 0.0f;
    union { float f; int32_t i; } v;
    v.i = int32_t(12102203.0f * x + 1064866805.0f);
    return v.f;
}
inline float Clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
inline float Cover(float d) { return Clamp01(0.5f - d); }        // AA coverage from SDF (px)
inline float Len(float x, float y) { return sqrtf(x * x + y * y); }
inline uint32_t Hash(uint32_t x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16; return x; }

inline float SdRoundBox(float x, float y, float bx, float by, float r) {
    float qx = fabsf(x) - bx + r, qy = fabsf(y) - by + r;
    return Len(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - r;
}
inline float SdEllipse(float x, float y, float rx, float ry) {  // approximate, fine for AA
    float k0 = Len(x / rx, y / ry), k1 = Len(x / (rx * rx), y / (ry * ry));
    return k1 < 1e-6f ? -std::min(rx, ry) : k0 * (k0 - 1) / k1;
}
inline float SdSegment(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = Clamp01((pax * bax + pay * bay) / (bax * bax + bay * bay + 1e-6f));
    return Len(pax - bax * h, pay - bay * h);
}
// Convex/concave polygon (IQ), points in order
inline float SdPoly(float px, float py, const float* p, int n) {
    float d = (px - p[0]) * (px - p[0]) + (py - p[1]) * (py - p[1]);
    float s = 1;
    for (int i = 0, j = n - 1; i < n; j = i, i++) {
        float ex = p[2 * j] - p[2 * i], ey = p[2 * j + 1] - p[2 * i + 1];
        float wx = px - p[2 * i], wy = py - p[2 * i + 1];
        float h = Clamp01((wx * ex + wy * ey) / (ex * ex + ey * ey));
        float bx = wx - ex * h, by = wy - ey * h;
        d = std::min(d, bx * bx + by * by);
        bool c1 = py >= p[2 * i + 1], c2 = py < p[2 * j + 1], c3 = ex * wy > ey * wx;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) s = -s;
    }
    return s * sqrtf(d);
}
inline float SdHeart(float x, float y, float size) {  // centred, tip down
    float px = fabsf(x) / size, py = (size * 0.55f - y) / size;
    float d;
    if (py + px > 1.0f) { d = Len(px - 0.25f, py - 0.75f) - 0.35355339f; }
    else {
        float m = 0.5f * std::max(px + py, 0.f);
        d = sqrtf(std::min(px * px + (py - 1) * (py - 1), (px - m) * (px - m) + (py - m) * (py - m)));
        d = (px - py) > 0 ? d : -d;
    }
    return d * size;
}

// Per-eye expression modifiers
struct EyeMod {
    float open = 1, drop = 0, slant = 0, happy = 0, scale = 1;
    int glyph = 0;   // 0 normal, 1 heart, 2 closed (flat), 3 wink ^ (thin), 4 sleep u, 5 happy ^ (thick)
    float pupil = 1;
};

inline void Modifiers(int expr, bool left, float blink, EyeMod& m) {
    switch (expr) {
    case kHappy: m.glyph = 5; break;
    case kSad: m.drop = 0.28f; m.slant = -0.55f; break;
    case kAngry: m.drop = 0.30f; m.slant = 0.65f; break;
    case kSurprised: m.scale = 1.15f; m.pupil = 0.6f; break;
    case kLove: m.glyph = 1; break;
    case kSleepy: m.glyph = 4; break;
    case kWink: if (!left) m.glyph = 3; break;
    case kThinking: if (!left) m.drop = 0.3f; break;
    case kConfused: if (left) m.scale = 1.1f; else { m.drop = 0.38f; m.slant = 0.25f; } break;
    default: break;
    }
    if (m.glyph == 0 || m.glyph == 1) {
        m.open *= 1 - blink;
        if (m.open < 0.18f) m.glyph = 2;
    }
}

// Natural eye silhouette per style (px, local frame)
inline float ShapeSdf(int style, float u, float v) {
    switch (style) {
    case kClassic: return SdRoundBox(u, v, 11, 21, 11);
    case kRoundEye: return Len(u, v) - 21;
    case kPixel: return SdRoundBox(u, v, 13, 20, 5);
    case kDotMatrix: return Len(u, v) - 20;
    case kScanHud: return Len(u, v) - 22;
    case kDualLine: { static const float p[] = {-24, -1, 22, -9, 22, -3, -22, 5}; return SdPoly(u, v, p, 4); }
    case kCyberpunk: { static const float p[] = {-23, -8, 20, 1, 17, 9, -19, 1}; return SdPoly(u, v, p, 4); }
    case kMecha: { static const float p[] = {-22, -9, 12, -6, 22, 7, -14, 8}; return SdPoly(u, v, p, 4); }
    case kGoggles: return SdRoundBox(u, v, 26, 15, 10);
    case kAnime: return SdEllipse(u, v, 19, 22);
    case kMatrix: return SdRoundBox(u, v, 12, 20, 2);
    }
    return 1e3f;
}
inline float HalfHeight(int style) {
    switch (style) {
    case kDualLine: return 9; case kCyberpunk: return 9; case kMecha: return 9;
    case kGoggles: return 15; default: return 21;
    }
}

// Shape with expression applied (blink squash, lids, happy cut, heart, closed lines)
inline float MaskSdf(int style, const EyeMod& m, float u, float v) {
    float hh = HalfHeight(style);
    if (m.glyph == 1) return SdHeart(u, v, hh < 12 ? 26 : 36);
    if (m.glyph == 3 || m.glyph == 5) {   // ^ arc (IQ sdArc), opening downward
        float ra = 15, rb = m.glyph == 5 ? (hh < 12 ? 3.0f : 4.2f) : 2.6f;
        float px = fabsf(u), py = -(v - 7);           // y up, arc centred on +y
        const float sn = 0.88f, cs = 0.47f;            // aperture ~62 deg
        float d = (cs * px > sn * py) ? Len(px - sn * ra, py - cs * ra) : fabsf(Len(px, py) - ra);
        return d - rb;
    }
    if (m.glyph >= 2) {   // closed eye: a stroke (flat blink, or sleep u)
        float w = 17, k = (m.glyph == 4) ? -0.03f : 0.0f;
        float uu = std::max(-w, std::min(w, u));
        float cy = k * uu * uu + (m.glyph == 4 ? 4 : 0);
        return Len(u - uu, (v - cy) / sqrtf(1 + 4 * k * k * uu * uu)) - 2.6f;
    }
    float d = ShapeSdf(style, u, v / std::max(m.open, 0.05f)) * std::max(m.open, 0.35f);
    if (m.drop > 0 || m.slant != 0) {
        float top = -hh * (1 - 2 * m.drop) + m.slant * hh * 0.9f * (u / 20.0f);
        d = std::max(d, top - v);
    }
    if (m.happy > 0) {
        float cyc = hh * (1.55f - 0.75f * m.happy), r = hh * 1.15f;
        d = std::max(d, r - Len(u, v - cyc));
    }
    return d;
}

// Additive emission for one eye at local (u, v)
inline Col EyeColor(int style, const EyeMod& m, float u, float v, float gx, float gy, float t, Col base) {
    float d = MaskSdf(style, m, u, v);
    Col out = {0, 0, 0};
    // Xa hinh mat (ngoai vung glow ~12 px): khong co gi de ve. Phan lon man hinh roi vao day.
    if (d > 12.0f) return out;
    auto glow = [&](float dd, float strength, float fall) {
        if (dd > 0) out = out + base * (strength * FastExp(-dd / fall));
    };
    bool outline_style = (style == kRoundEye || style == kScanHud || style == kGoggles || style == kAnime);
    bool closed = m.glyph >= 2, heart = m.glyph == 1;

    switch (outline_style && !closed && !heart ? style : (style == kPixel || style == kMatrix || style == kDotMatrix ? style : kClassic)) {
    case kDotMatrix: {
        const float s = 4.2f;
        float cu = roundf(u / s) * s, cv = roundf(v / s) * s;
        float md = MaskSdf(style, m, cu, cv);
        if (md <= 0.5f) {
            float dd = Len(u - cu, v - cv) - 1.6f;
            out = out + base * Cover(dd);
            glow(dd, 0.35f, 1.2f);
        }
        glow(d, 0.12f, 4.0f);
        break;
    }
    case kPixel: case kMatrix: {
        const float s = 5.0f;
        float cu = floorf(u / s) * s + s * 0.5f, cv = floorf(v / s) * s + s * 0.5f;
        float md = MaskSdf(style, m, cu, cv);
        if (md <= 0.8f) {
            float dd = std::max(fabsf(u - cu), fabsf(v - cv)) - 1.9f;
            float shade = 0.85f + 0.15f * (Hash(uint32_t(cu * 7 + cv * 131 + 999)) & 1);
            out = out + base * (Cover(dd) * shade);
        }
        glow(d, 0.18f, 3.5f);
        break;
    }
    case kRoundEye: {
        float ring = fabsf(d + 1.6f) - 1.6f;
        out = out + base * Cover(ring);
        glow(ring, 0.45f, 2.5f);
        if (d <= 0) {
            float px = gx * 7, py = gy * 6, pr = 8.5f * m.pupil;
            float pd = Len(u - px, v / std::max(m.open, 0.05f) - py) - pr;
            out = out + base * Cover(pd);
            float hd = Len(u - px + 3.5f * m.pupil, v - py + 3.5f * m.pupil) - 2.4f * m.pupil;
            out = out + kWhite * (0.9f * Cover(hd));
        }
        break;
    }
    case kScanHud: {
        float ring = fabsf(d + 1.0f) - 1.0f;
        float ang = atan2f(v, u) + t * 1.2f;
        float gap = fabsf(sinf(ang * 2)) > 0.22f ? 1.f : 0.f;       // 4 rotating gaps
        out = out + base * (Cover(ring) * gap);
        glow(ring, 0.30f * gap, 2.5f);
        if (d <= 0) {
            float r = Len(u - gx * 4, v - gy * 4);
            float a2 = atan2f(v, u) - t * 2.0f;
            float inner = fabsf(r - 11) - 0.9f;
            float dash = sinf(a2 * 6) > 0 ? 1.f : 0.f;
            out = out + base * (0.8f * Cover(inner) * dash);
            float dot = r - 2.8f;
            out = out + base * Cover(dot);
            glow(dot, 0.5f, 2.0f);
            float ax = fabsf(u - gx * 4), ay = fabsf(v - gy * 4);   // crosshair ticks
            float tick = std::min(std::max(ax - 0.6f, fabsf(ay - 15.5f) - 2.5f),
                                  std::max(ay - 0.6f, fabsf(ax - 15.5f) - 2.5f));
            out = out + base * Cover(tick);
        }
        break;
    }
    case kGoggles: {
        float ring = fabsf(d + 1.8f) - 1.8f;
        out = out + base * Cover(ring);
        glow(ring, 0.45f, 3.0f);
        if (d <= -2) {   // two reflection slashes, follow gaze slightly
            float ox = gx * 4, oy = gy * 2;
            float s1 = SdSegment(u - ox, v - oy, -12, 6, -2, -6) - 2.0f;
            float s2 = SdSegment(u - ox, v - oy, -4, 6, 6, -6) - 2.0f;
            out = out + base * (0.85f * Cover(std::min(s1, s2)));
        }
        break;
    }
    case kAnime: {
        float vo = v / std::max(m.open, 0.05f);
        if (d <= 0) {
            float px = gx * 4, py = gy * 3;
            float iris = SdEllipse(u - px, vo - py, 13 * m.pupil + 1, 15 * m.pupil + 1);
            float grad = Clamp01((vo - py + 15) / 30);
            Col ic = Mix(Col{0.05f, 0.25f, 0.45f}, base, 0.35f + 0.65f * grad);
            out = out + ic * Cover(iris);
            float pup = SdEllipse(u - px, vo - py + 1, 5.5f * m.pupil, 7 * m.pupil);
            out = out * (1 - 0.75f * Cover(pup));
            float h1 = Len(u - px + 5, vo - py + 7) - 4.0f;
            float h2 = Len(u - px - 5, vo - py - 6) - 1.8f;
            out = out + kWhite * Cover(std::min(h1, h2));
        }
        float ring = fabsf(d + 1.2f) - 1.2f;
        out = out + base * (0.8f * Cover(ring));
        // lashes: thicker upper edge + flick at the outer corner
        if (v < 2) {
            float lash = fabsf(d + 2.2f) - 2.2f;
            out = out + base * Cover(lash);
        }
        float flick = SdSegment(u, v / std::max(m.open, 0.3f), -18, -12, -25, -18) - 1.5f;
        if (m.open > 0.5f && m.happy == 0) out = out + base * Cover(flick);
        glow(d, 0.25f, 3.0f);
        break;
    }
    default: {   // solid: classic, dual line, cyberpunk, mecha, and closed/heart for outline styles
        float shade = 0.85f + 0.15f * Clamp01(0.5f - v / 30.0f);
        out = out + base * (Cover(d) * shade);
        glow(d, 0.55f, 3.2f);
        break;
    }
    }
    return out;
}

inline Col StyleColor(int style) {
    switch (style) {
    case kCyberpunk: return kPink;
    case kMatrix: return kGreen;
    case kMecha: return {0.45f, 0.95f, 1.0f};
    default: return kCyan;
    }
}

// Static/animated decoration behind the eyes
inline Col Decor(int style, float x, float y, int w, int h, float t) {
    Col c = {0, 0, 0};
    auto line = [&](float ax, float ay, float bx, float by, Col col, float k) {
        float d = SdSegment(x, y, ax, ay, bx, by) - 0.6f;
        if (d < 2) c = c + col * (k * Cover(d) + 0.08f * k * FastExp(-std::max(d, 0.f)));
    };
    float W = float(w), H = float(h);
    if (style == kMatrix) {
        int col = int(x) / 5;
        if (int(x) % 5 >= 1 && int(x) % 5 <= 3) {
            uint32_t hs = Hash(col * 7919u + 17);
            float speed = 18 + (hs % 30), off = float(hs % 200);
            float head = fmodf(t * speed + off, H + 60) - 20;
            float dist = head - y;
            if (dist >= 0 && dist < 40) {
                bool glyph = (Hash(col * 131u + uint32_t(y / 5) * 7u + uint32_t(t * 4) * (dist < 5)) & 3) != 0;
                if (glyph) c = c + kGreen * ((dist < 4 ? 0.55f : 0.28f * (1 - dist / 40)));
            }
        }
    } else if (style == kCyberpunk) {
        Col k = {0.2f, 0.7f, 0.9f};
        line(4, 34, 14, 22, k, 0.45f); line(14, 22, 42, 22, k, 0.45f);
        line(W - 4, 34, W - 14, 22, k, 0.45f); line(W - 14, 22, W - 42, 22, k, 0.45f);
        line(8, H - 12, 18, H - 22, k, 0.45f); line(18, H - 22, 34, H - 22, k, 0.45f);
        line(W - 8, H - 12, W - 18, H - 22, k, 0.45f); line(W - 18, H - 22, W - 34, H - 22, k, 0.45f);
    } else if (style == kMecha) {
        Col k = {0.3f, 0.75f, 0.9f};
        line(W / 2 - 22, 14, W / 2, 30, k, 0.4f); line(W / 2, 30, W / 2 + 22, 14, k, 0.4f);
        line(W / 2, 30, W / 2, 46, k, 0.4f);
        line(0, 46, 14, 46, k, 0.4f); line(14, 46, 22, 38, k, 0.4f);
        line(W, 46, W - 14, 46, k, 0.4f); line(W - 14, 46, W - 22, 38, k, 0.4f);
        line(6, H - 10, 26, H - 24, k, 0.4f); line(W - 6, H - 10, W - 26, H - 24, k, 0.4f);
    } else if (style == kGoggles) {
        Col k = kCyan;
        line(W / 2 - 12, 68, W / 2 + 12, 68, k, 0.8f);     // bridge
        line(2, 68, 8, 68, k, 0.6f); line(W - 2, 68, W - 8, 68, k, 0.6f);  // strap stubs
    } else if (style == kScanHud) {
        Col k = {0.2f, 0.6f, 0.8f};
        line(4, 22, 4, 32, k, 0.4f); line(4, 22, 14, 22, k, 0.4f);
        line(W - 4, 22, W - 4, 32, k, 0.4f); line(W - 4, 22, W - 14, 22, k, 0.4f);
        line(4, H - 6, 4, H - 16, k, 0.4f); line(4, H - 6, 14, H - 6, k, 0.4f);
        line(W - 4, H - 6, W - 4, H - 16, k, 0.4f); line(W - 4, H - 6, W - 14, H - 6, k, 0.4f);
    }
    return c;
}

inline uint16_t Pack(Col c) {
    int r = int(Clamp01(c.r) * 31 + 0.5f), g = int(Clamp01(c.g) * 63 + 0.5f), b = int(Clamp01(c.b) * 31 + 0.5f);
    return uint16_t((r << 11) | (g << 5) | b);
}

}  // namespace detail

// Render a full frame (w x h, RGB565 native). Eyes are centred at (w/2 +- 36, cy).
inline void Render(uint16_t* buf, int w, int h, const State& s) {
    using namespace detail;
    // Nua be rong mat (ke ca glow/chi tiet) cua tung kieu: gioi han phong to de mat khong tran mep
    static const float kHalfW[kStyleCount] = {13, 23, 17, 22, 24, 26, 25, 24, 28, 26, 16};
    static const float kSizeScale[kSizeCount] = {1.0f, 1.3f, 1.6f};
    const float hw = kHalfW[s.style >= 0 && s.style < kStyleCount ? s.style : 0];
    // Khoang cach 2 mat chi gian 60% so voi co mat: ex = 36 * (1 + 0.6 (zoom - 1))
    // Mep ngoai: w/2 - ex - hw*zoom >= 3  =>  zoom <= (w/2 - 3 - 14.4) / (21.6 + hw)
    const float zmax = std::max(1.0f, (w * 0.5f - 17.4f) / (21.6f + hw));
    const float zoom = std::min(kSizeScale[s.size >= 0 && s.size < kSizeCount ? s.size : 0], zmax);
    const float cy = h * 0.53f, ex = 36 * (1 + 0.6f * (zoom - 1));
    static const Col kPalette[] = {{0, 0, 0},           {0.30f, 0.88f, 1.00f}, {0.30f, 0.50f, 1.00f},
                                   {0.25f, 1.00f, 0.40f}, {1.00f, 0.35f, 0.75f}, {0.70f, 0.40f, 1.00f},
                                   {1.00f, 0.25f, 0.22f}, {1.00f, 0.55f, 0.15f}, {1.00f, 0.90f, 0.25f},
                                   {0.95f, 0.97f, 1.00f}};
    auto hue = [](float hh) -> Col {   // hh 0..1 -> saturated colour
        hh = (hh - floorf(hh)) * 6;
        float f = hh - floorf(hh);
        switch (int(hh)) {
        case 0: return {1, f, 0.2f};
        case 1: return {1 - f, 1, 0.2f};
        case 2: return {0.2f, 1, f};
        case 3: return {0.2f, 1 - f, 1};
        case 4: return {f, 0.2f, 1};
        default: return {1, 0.2f, 1 - f};
        }
    };
    float bright = 1.0f, scale = 1.0f + 0.015f * sinf(s.t * 2.0f);
    if (s.speaking) { float p = 0.5f + 0.5f * sinf(s.t * 14); bright = 0.85f + 0.3f * p; scale += 0.03f * p; }
    if (s.listening) { bright = 1.1f; scale += 0.04f; }
    if (s.expr == kHappy) scale += 0.02f * fabsf(sinf(s.t * 6));
    float shake = s.expr == kWarning ? sinf(s.t * 40) * 1.5f : 0;
    // Mau tung cot (cau vong chay ngang man hinh); cam xuc dac biet giu mau rieng
    Col col_base[256];
    const int wn = std::min(w, 256);
    for (int x = 0; x < wn; x++) {
        Col b = s.color == kColorRainbow ? hue(x / float(w) * 0.8f + s.t * 0.12f)
              : (s.color > kColorAuto && s.color < kColorRainbow) ? kPalette[s.color]
              : StyleColor(s.style);
        if (s.expr == kLove) b = kLoveC;
        if (s.expr == kAngry) b = Mix(b, kRed, 0.85f);
        if (s.expr == kWarning) b = Mix(b, Col{1.0f, 0.45f, 0.1f}, 0.8f);
        col_base[x] = b * bright;
    }
    const bool has_decor = s.style == kMatrix || s.style == kCyberpunk || s.style == kMecha ||
                           s.style == kGoggles || s.style == kScanHud;
    bool moves_whole = !(s.style == kRoundEye || s.style == kAnime || s.style == kScanHud || s.style == kGoggles);
    float gx = s.gaze_x, gy = s.gaze_y;
    float ox = (moves_whole ? gx * 5 : gx * 1.5f) * zoom, oy = (moves_whole ? gy * 4 : gy) * zoom;

    EyeMod ml, mr;
    Modifiers(s.expr, true, s.blink, ml);
    Modifiers(s.expr, false, s.blink, mr);
    ml.scale *= scale * zoom; mr.scale *= scale * zoom;
    const float box_x = 44 * zoom, box_y = 40 * zoom;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const Col base = col_base[std::min(x, wn - 1)];
            Col c = has_decor ? Decor(s.style, float(x), float(y), w, h, s.t) : Col{0, 0, 0};
            for (int e = 0; e < 2; e++) {
                bool left = e == 0;
                float cx = w * 0.5f + (left ? -ex : ex) + ox + shake;
                float lx = x + 0.5f - cx, ly = y + 0.5f - (cy + oy);
                if (fabsf(lx) > box_x || fabsf(ly) > box_y) continue;
                const EyeMod& m = left ? ml : mr;
                float u = (left ? lx : -lx) / m.scale, v = ly / m.scale;
                float lgx = left ? gx : -gx;    // gaze in mirrored frame
                c = c + EyeColor(s.style, m, u, v, lgx, gy, s.t, base);
            }
            if (s.expr == kSleepy) {   // floating z's
                float zt = fmodf(s.t * 0.6f, 1.0f);
                float zx = w * 0.5f + 52 + zt * 10, zy = cy - 26 - zt * 18, zs = 4 + zt * 2;
                float d = std::min({SdSegment(x, y, zx - zs, zy - zs, zx + zs, zy - zs),
                                    SdSegment(x, y, zx + zs, zy - zs, zx - zs, zy + zs),
                                    SdSegment(x, y, zx - zs, zy + zs, zx + zs, zy + zs)}) - 0.8f;
                c = c + base * ((1 - zt) * Cover(d));
            }
            buf[y * w + x] = Pack(c);
        }
    }
}

}  // namespace face

#pragma GCC pop_options
