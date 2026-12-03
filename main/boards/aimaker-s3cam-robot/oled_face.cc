#include "oled_face.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace oface {

namespace {

constexpr float kPi = 3.14159265f;

struct NameMood {
    const char* name;
    Mood mood;
};

// Server emotions (xiaozhi sends one of these with each reply) and our own ids.
constexpr NameMood kNames[] = {
    {"neutral", Mood::Neutral},     {"relaxed", Mood::Neutral},     {"listening", Mood::Listening},
    {"thinking", Mood::Thinking},   {"happy", Mood::Happy},         {"confident", Mood::Happy},
    {"cool", Mood::Happy},          {"delicious", Mood::Happy},     {"winking", Mood::Happy},
    {"laughing", Mood::Laughing},   {"funny", Mood::Laughing},      {"silly", Mood::Laughing},
    {"sad", Mood::Sad},             {"crying", Mood::Sad},          {"surprised", Mood::Surprised},
    {"shocked", Mood::Surprised},   {"angry", Mood::Angry},         {"loving", Mood::Love},
    {"love", Mood::Love},           {"kissy", Mood::Love},          {"confused", Mood::Confused},
    {"embarrassed", Mood::Confused}, {"sleepy", Mood::Sleepy},
};

constexpr const char* kMoodIds[] = {"neutral", "listening", "thinking", "happy",   "laughing", "sad",
                                    "surprised", "angry",   "love",     "confused", "sleepy"};
constexpr const char* kStyleIds[] = {"block", "cartoon", "kitty", "pixel"};

struct Glyph {
    char ch;
    uint8_t rows[7];
};

constexpr Glyph kGlyphs[] = {
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}}, {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}}, {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}}, {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}}, {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}}, {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {':', {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}}, {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}}, {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}}, {'z', {0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}}, {'?', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04}},
    {'!', {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}}, {' ', {0, 0, 0, 0, 0, 0, 0}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}}, {'^', {0x0C, 0x12, 0x12, 0x0C, 0x00, 0x00, 0x00}},   // ^ = do (thoi tiet)
};

const Glyph* FindGlyph(char ch) {
    for (const auto& g : kGlyphs) {
        if (g.ch == ch) return &g;
    }
    return nullptr;
}

float DistToSegment(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / len2 : 0;
    t = std::clamp(t, 0.0f, 1.0f);
    float cx = ax + t * dx - px, cy = ay + t * dy - py;
    return std::sqrt(cx * cx + cy * cy);
}

struct Box {
    int x0, y0, x1, y1;
};

Box Clip(const Canvas& c, float x0, float y0, float x1, float y1) {
    return {std::max(0, (int)std::floor(x0)), std::max(0, (int)std::floor(y0)),
            std::min(c.width() - 1, (int)std::ceil(x1)), std::min(c.height() - 1, (int)std::ceil(y1))};
}

}  // namespace

Mood MoodFromName(const char* name) {
    if (name == nullptr) return Mood::Neutral;
    for (const auto& n : kNames) {
        if (std::strcmp(n.name, name) == 0) return n.mood;
    }
    return Mood::Neutral;
}

const char* MoodName(Mood mood) {
    auto i = static_cast<size_t>(mood);
    return i < sizeof(kMoodIds) / sizeof(kMoodIds[0]) ? kMoodIds[i] : "neutral";
}

const char* StyleName(Style style) {
    auto i = static_cast<size_t>(style);
    return i < 4 ? kStyleIds[i] : "block";
}

bool StyleFromName(const char* name, Style* out) {
    for (int i = 0; i < 4; i++) {
        if (name != nullptr && std::strcmp(name, kStyleIds[i]) == 0) {
            *out = static_cast<Style>(i);
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- primitives

void Canvas::FillRect(float x, float y, float w, float h, bool on) {
    Box b = Clip(*this, x, y, x + w, y + h);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float cx = px + .5f, cy = py + .5f;
            if (cx >= x && cx < x + w && cy >= y && cy < y + h) Set(px, py, on);
        }
}

void Canvas::FillRoundRect(float x, float y, float w, float h, float r, bool on) {
    r = std::max(0.0f, std::min({r, w / 2, h / 2}));
    Box b = Clip(*this, x, y, x + w, y + h);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float cx = px + .5f, cy = py + .5f;
            if (cx < x || cx >= x + w || cy < y || cy >= y + h) continue;
            float qx = std::max({x + r - cx, cx - (x + w - r), 0.0f});
            float qy = std::max({y + r - cy, cy - (y + h - r), 0.0f});
            if (qx * qx + qy * qy <= r * r) Set(px, py, on);
        }
}

void Canvas::FillEllipse(float cx, float cy, float rx, float ry, bool on) {
    rx = std::max(rx, .5f);
    ry = std::max(ry, .5f);
    Box b = Clip(*this, cx - rx, cy - ry, cx + rx, cy + ry);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float dx = (px + .5f - cx) / rx, dy = (py + .5f - cy) / ry;
            if (dx * dx + dy * dy <= 1) Set(px, py, on);
        }
}

void Canvas::FillPolygon(const float* xy, int n, bool on) {
    float x0 = xy[0], x1 = xy[0], y0 = xy[1], y1 = xy[1];
    for (int i = 1; i < n; i++) {
        x0 = std::min(x0, xy[2 * i]);
        x1 = std::max(x1, xy[2 * i]);
        y0 = std::min(y0, xy[2 * i + 1]);
        y1 = std::max(y1, xy[2 * i + 1]);
    }
    Box b = Clip(*this, x0, y0, x1, y1);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float cx = px + .5f, cy = py + .5f;
            bool inside = false;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                float xi = xy[2 * i], yi = xy[2 * i + 1], xj = xy[2 * j], yj = xy[2 * j + 1];
                if ((yi > cy) != (yj > cy) && cx < (xj - xi) * (cy - yi) / (yj - yi) + xi) inside = !inside;
            }
            if (inside) Set(px, py, on);
        }
}

void Canvas::FillLowerHalfDisc(float cx, float cy, float r, bool on) {
    Box b = Clip(*this, cx - r, cy, cx + r, cy + r);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float dx = px + .5f - cx, dy = py + .5f - cy;
            if (dy >= 0 && dx * dx + dy * dy <= r * r) Set(px, py, on);
        }
}

void Canvas::FillHeart(float cx, float cy, float s, bool on) {
    // Implicit heart (x^2 + y^2 - 1)^3 - x^2 y^3 <= 0, lobes on top.
    float k = s * .95f, oy = cy - s * .2f;
    Box b = Clip(*this, cx - k * 1.2f, oy - k * 1.3f, cx + k * 1.2f, oy + k * 1.1f);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float u = (px + .5f - cx) / k, v = -(py + .5f - oy) / k;
            float q = u * u + v * v - 1;
            if (q * q * q - u * u * v * v * v <= 0) Set(px, py, on);
        }
}

void Canvas::StrokeLine(const float* xy, int n, float width, bool on) {
    float hw = width / 2;
    for (int i = 0; i + 1 < n; i++) {
        float ax = xy[2 * i], ay = xy[2 * i + 1], bx = xy[2 * i + 2], by = xy[2 * i + 3];
        Box b = Clip(*this, std::min(ax, bx) - hw, std::min(ay, by) - hw, std::max(ax, bx) + hw,
                     std::max(ay, by) + hw);
        for (int py = b.y0; py <= b.y1; py++)
            for (int px = b.x0; px <= b.x1; px++)
                if (DistToSegment(px + .5f, py + .5f, ax, ay, bx, by) <= hw) Set(px, py, on);
    }
}

void Canvas::StrokeArc(float cx, float cy, float r, float a0, float a1, float width, bool on) {
    float hw = width / 2;
    float span = a1 - a0;
    bool full = span >= 2 * kPi - 1e-3f;
    auto norm = [](float a) {
        a = std::fmod(a, 2 * kPi);
        return a < 0 ? a + 2 * kPi : a;
    };
    float start = norm(a0);
    Box b = Clip(*this, cx - r - hw, cy - r - hw, cx + r + hw, cy + r + hw);
    for (int py = b.y0; py <= b.y1; py++)
        for (int px = b.x0; px <= b.x1; px++) {
            float dx = px + .5f - cx, dy = py + .5f - cy;
            float d = std::sqrt(dx * dx + dy * dy);
            if (std::fabs(d - r) > hw) continue;
            if (!full && norm(std::atan2(dy, dx) - start) > span) continue;
            Set(px, py, on);
        }
    if (!full) {  // round caps
        float ends[2] = {a0, a1};
        for (float e : ends) {
            float ex = cx + r * std::cos(e), ey = cy + r * std::sin(e);
            float pt[4] = {ex, ey, ex, ey};
            StrokeLine(pt, 2, width, on);
        }
    }
}

void Canvas::DrawText(const char* text, int x, int y, int scale, int spacing) {
    for (const char* p = text; *p; p++) {
        const Glyph* g = FindGlyph(*p);
        if (g != nullptr) {
            for (int row = 0; row < 7; row++)
                for (int col = 0; col < 5; col++)
                    if (g->rows[row] & (0x10 >> col))
                        for (int dy = 0; dy < scale; dy++)
                            for (int dx = 0; dx < scale; dx++) Set(x + col * scale + dx, y + row * scale + dy, true);
        }
        x += 5 * scale + spacing * scale;
    }
}

int Canvas::TextWidth(const char* text, int scale, int spacing) {
    int n = (int)std::strlen(text);
    return n == 0 ? 0 : n * 5 * scale + (n - 1) * spacing * scale;
}

// ---------------------------------------------------------------- faces

namespace {

void Extras(Canvas& c, const Rect& R, Mood m, const Anim& a) {
    float t = (float)a.t;
    if (m == Mood::Thinking) {
        int lit = (int)(a.t / 300) % 4;
        for (int i = 0; i < 3; i++)
            if (lit > i) c.FillEllipse(R.x + R.w - 18 + i * 6, R.y + 7, 1.6f, 1.6f);
    }
    if (m == Mood::Sleepy) {
        float p = std::fmod(t / 1400.0f, 1.0f);
        c.DrawText("z", (int)(R.x + R.w - 24 + p * 6), (int)std::max(R.y, R.y + R.h * .55f - p * 16 - 7), 1);
        c.DrawText("Z", (int)(R.x + R.w - 15 + p * 3), (int)std::max(R.y, R.y + R.h * .35f - p * 10 - 10), 2);
    }
    if (m == Mood::Confused) c.DrawText("?", (int)(R.x + R.w - 13), (int)(R.y + 3 + std::sin(t * .006f) * 2), 2);
    if (m == Mood::Surprised) c.DrawText("!", (int)(R.x + R.w - 11), (int)(R.y + 3), 2);
}

void EyeBlock(Canvas& c, float x, float y, float w, float h, int side, Mood m, const Anim& a) {
    h = std::max(3.0f, h * (1 - a.blink));
    c.FillRoundRect(x - w / 2, y - h / 2, w, h, std::min(w, h) * .32f);
    float top = y - h / 2, xin = x - side * w / 2, xout = x + side * w / 2, pad = 3;
    if (m == Mood::Angry) {
        float p[8] = {xout + side * pad, top - pad, xin - side * pad, top - pad,
                      xin - side * pad,  top + h * .48f, xout + side * pad, top - h * .02f};
        c.FillPolygon(p, 4, false);
    }
    if (m == Mood::Sad) {
        float p[8] = {xin - side * pad,  top - pad,      xout + side * pad, top - pad,
                      xout + side * pad, top + h * .42f, xin - side * pad,  top - h * .02f};
        c.FillPolygon(p, 4, false);
    }
    if (m == Mood::Happy || m == Mood::Laughing)
        c.FillEllipse(x, y + h * (m == Mood::Laughing ? .5f : .6f), w * .85f, h * .62f, false);
    if (m == Mood::Thinking) c.FillRect(x - w, y + h * .22f, w * 2, h, false);
}

void StyleBlock(Canvas& c, const Rect& R, Mood m, bool talking, const Anim& a, bool extras) {
    float cx = R.x + R.w / 2, cy = R.y + R.h / 2, t = (float)a.t;
    float eh = R.h * .68f, ew = std::min(eh * .72f, R.w * .23f), gap = R.w * .19f, dy = 0, sc = 1;
    if (m == Mood::Listening) sc = 1.06f + a.level * .1f;
    if (talking) dy = -a.speak * 3 * (R.h / 64.0f);
    if (m == Mood::Laughing) dy += std::sin(t * .03f) * 2 * (R.h / 64.0f);
    if (m == Mood::Surprised) {
        sc = 1.12f;
        // Khung hep (man mau, ti le 1.29) thi eh * .8 lam 2 mat dinh lien: giu khe giua >= 8% be ngang
        ew = std::min(eh * .8f, (2 * gap - R.w * .08f) / sc);
    }
    if (m == Mood::Sad) eh *= .85f;
    float ox = a.gx * R.w * .07f, oy = a.gy * R.h * .1f;
    if (m == Mood::Sleepy) {
        float lh = std::max(1.0f, R.h * .07f);
        for (int s : {-1, 1}) c.FillRoundRect(cx + s * gap - ew / 2, cy + eh * .18f, ew, lh, lh / 2);
    } else if (m == Mood::Love) {
        float p = 1 + .08f * std::sin(t * .012f);
        for (int s : {-1, 1}) c.FillHeart(cx + s * gap + ox, cy + R.h * .06f + dy, ew * .62f * p);
    } else {
        for (int s : {-1, 1}) {
            float h = eh * sc, w = ew * sc, yy = cy + oy + dy;
            if (m == Mood::Confused && s == -1) {
                h *= .62f;
                yy += R.h * .05f;
            }
            EyeBlock(c, cx + s * gap + ox, yy, w, h, s, m, a);
        }
    }
    if (extras) Extras(c, R, m, a);
}

// Style B (cartoon) and C (kitty) share the mood logic, eyes differ.
void StyleFace(Canvas& c, const Rect& R, Mood m, bool talking, const Anim& a, bool big) {
    float cx = R.x + R.w / 2, cy = R.y + R.h / 2, t = (float)a.t;
    bool compact = R.h < 50;
    float er = big ? R.h * (compact ? .19f : .2f) : R.h * .13f;
    float gap = R.w * (big ? .18f : .15f);
    float ey = cy - R.h * (big ? .1f : .06f), my = cy + R.h * (big ? .3f : .22f);
    float ox = a.gx, oy = a.gy;

    for (int s : {-1, 1}) {
        float x = cx + s * gap, y = ey;
        if (m == Mood::Love) {
            // tim rong ~2.3 lan size: gioi han theo khoang cach 2 mat de khong chong len nhau
            c.FillHeart(x, y + 2, std::min(er * (big ? 1.05f : 1.6f), gap * .78f) * (1 + .08f * std::sin(t * .012f)));
        } else if (m == Mood::Happy || (m == Mood::Laughing && !big)) {
            c.StrokeArc(x, y + er * .5f, er * (big ? .8f : 1.0f), kPi * 1.15f, kPi * 1.85f, big ? 2.5f : 2);
        } else if (m == Mood::Laughing) {
            float p[6] = {x - s * er * .7f, y - er * .55f, x + s * er * .5f, y, x - s * er * .7f, y + er * .55f};
            c.StrokeLine(p, 3, 2.5f);
        } else if (m == Mood::Sleepy) {
            c.StrokeArc(x, y - er * .2f, er * .75f, kPi * .15f, kPi * .85f, 2);
        } else {
            float scl = m == Mood::Surprised ? 1.2f : m == Mood::Listening ? 1.05f + a.level * .08f : 1;
            float ry = er * scl * (1 - a.blink);
            if (m == Mood::Confused && s == 1) ry *= .75f;
            if (big) {
                if (ry < 2) {
                    float p[4] = {x - er, y, x + er, y};
                    c.StrokeLine(p, 2, 2);
                } else {
                    c.FillEllipse(x, y, std::min(er * scl, gap * .86f), ry);   // ngang: khong cham mat ben kia
                    float pr = er * (m == Mood::Surprised ? .32f : .5f);
                    float px = x + ox * er * .4f, py = y + oy * std::min(ry, er) * .4f;
                    c.FillEllipse(px, py, pr, std::min(pr, ry * .8f), false);
                    if (ry > 5) c.FillEllipse(px - pr * .35f, py - pr * .35f, 1.4f, 1.4f);
                }
            } else {
                c.FillEllipse(x + ox * 2, y + oy * 2, er * .55f * scl, std::max(1.0f, ry));
            }
        }
        // brows
        if (big) {
            float by = y - er * 1.35f;
            if (m == Mood::Angry) {
                float p[4] = {x + s * er * 1.0f, by - 3, x - s * er * .4f, by + 3};
                c.StrokeLine(p, 2, 2);
            }
            if (m == Mood::Sad) {
                float p[4] = {x - s * er * .9f, by - 3, x + s * er * .6f, by + 2};
                c.StrokeLine(p, 2, 2);
            }
            if (m == Mood::Confused && s == -1) {
                float p[4] = {x - er * .8f, by - 4, x + er * .6f, by - 6};
                c.StrokeLine(p, 2, 2);
            }
        } else {
            if (m == Mood::Angry) {
                float p[4] = {x + s * 7, y - 9, x - s * 2, y - 5};
                c.StrokeLine(p, 2, 2);
            }
            if (m != Mood::Angry && m != Mood::Sleepy)
                for (int i = 0; i < 3; i++) {
                    float p[4] = {x + s * 9 + i * 3 - 4, y + 9, x + s * 9 + i * 3 - 6, y + 12};
                    c.StrokeLine(p, 2, 1);
                }
        }
    }

    // mouth
    float mw = big ? R.w * .09f : R.w * .05f;
    float mx = cx, myy = my + (m == Mood::Laughing ? std::sin(t * .03f) * 1.5f : 0);
    if (talking && m != Mood::Laughing) {
        float h = 1.5f + a.speak * (big ? 7 : 5);
        c.FillEllipse(mx, myy, mw * .8f, h / 2 + .5f);
        if (big && h > 4) c.FillEllipse(mx, myy + 1, mw * .5f, h / 2 - 1.5f, false);
    } else {
        switch (m) {
            case Mood::Happy:
            case Mood::Love:
                c.FillLowerHalfDisc(mx, myy - mw * .35f, mw);
                break;
            case Mood::Laughing:
                c.FillLowerHalfDisc(mx, myy - mw * .45f, mw * 1.25f);
                if (big) c.FillEllipse(mx, myy + mw * .45f, mw * .55f, mw * .3f, false);
                break;
            case Mood::Sad:
                c.StrokeArc(mx, myy + mw * .9f, mw * .9f, kPi * 1.2f, kPi * 1.8f, 2);
                break;
            case Mood::Surprised:
                c.StrokeArc(mx, myy, mw * .45f, 0, 2 * kPi, 2);
                break;
            case Mood::Listening:
                c.StrokeArc(mx, myy, mw * .3f + a.level * 1.5f, 0, 2 * kPi, 1.5f);
                break;
            case Mood::Angry: {
                float p[4] = {mx - mw * .7f, myy + 1, mx + mw * .7f, myy - 1};
                c.StrokeLine(p, 2, 2);
                break;
            }
            case Mood::Thinking: {
                float p[4] = {mx - mw * .5f, myy + 1, mx + mw * .6f, myy - 2};
                c.StrokeLine(p, 2, 2);
                break;
            }
            case Mood::Confused: {
                float p[8] = {mx - mw * .8f, myy, mx - mw * .3f, myy - 2, mx + mw * .2f, myy + 1, mx + mw * .8f, myy - 1};
                c.StrokeLine(p, 4, 2);
                break;
            }
            case Mood::Sleepy:
                c.StrokeArc(mx, myy, mw * .25f, 0, 2 * kPi, 1.5f);
                break;
            default:
                c.StrokeArc(mx, myy - mw * .6f, mw * .75f, kPi * .2f, kPi * .8f, 2);
        }
    }
    Extras(c, R, m, a);
}

void StylePixel(Canvas& c, const Rect& R, Mood m, bool talking, const Anim& a) {
    int sw = (int)std::ceil(R.w / 4), sh = (int)std::ceil(R.h / 4);
    Canvas small(sw, sh);
    StyleBlock(small, Rect{0, 0, R.w / 4, R.h / 4}, m, talking, a, false);
    for (int y = 0; y < sh; y++)
        for (int x = 0; x < sw; x++)
            if (small.Get(x, y)) c.FillRect(R.x + x * 4, R.y + y * 4, 4, 4);
    Extras(c, R, m, a);
}

}  // namespace

void DrawFace(Canvas& c, Style style, Mood mood, bool talking, const Rect& area, const Anim& a) {
    switch (style) {
        case Style::Cartoon:
            StyleFace(c, area, mood, talking, a, true);
            break;
        case Style::Kitty:
            StyleFace(c, area, mood, talking, a, false);
            break;
        case Style::Pixel:
            StylePixel(c, area, mood, talking, a);
            break;
        default:
            StyleBlock(c, area, mood, talking, a, true);
    }
}

void DrawClock(Canvas& c, int hour, int minute, bool colon, int weekday, int day, int month, const Anim& a) {
    static const char* kDays[] = {"CN", "T2", "T3", "T4", "T5", "T6", "T7"};
    char date[16];
    snprintf(date, sizeof(date), "%s %02d/%02d", kDays[weekday % 7], day, month);
    c.DrawText(date, c.width() - Canvas::TextWidth(date, 1) - 1, 1, 1);

    char time[8];
    snprintf(time, sizeof(time), "%02d%c%02d", hour, colon ? ':' : ' ', minute);
    int w = Canvas::TextWidth(time, 4, 1);
    c.DrawText(time, (c.width() - w) / 2, 14, 4, 1);

    // Small sleepy eyes so the clock still feels like the assistant.
    float cx = c.width() / 2.0f;
    c.FillRoundRect(cx - 15, 55, 10, 3, 1.5f);
    c.FillRoundRect(cx + 5, 55, 10, 3, 1.5f);
    (void)a;
}

namespace {

// An eighth note: filled head, stem and a small flag.
void DrawNote(Canvas& c, float x, float y, float s) {
    c.FillEllipse(x, y, 2.6f * s, 2.0f * s);
    const float stem[] = {x + 2.2f * s, y, x + 2.2f * s, y - 8 * s};
    c.StrokeLine(stem, 2, 1.2f * s);
    const float flag[] = {x + 2.2f * s, y - 8 * s, x + 5.0f * s, y - 5.5f * s};
    c.StrokeLine(flag, 2, 1.2f * s);
}

}  // namespace

void DrawMusic(Canvas& c, Style style, const Rect& area, const Anim& a, float level, const float* bands) {
    const float t = static_cast<float>(a.t);
    level = std::clamp(level, 0.0f, 1.0f);

    // Face: smiling, swaying side to side, bobbing down on loud beats.
    const float side = 22;  // room for the meter and the notes
    float sway = std::sin(t * 0.0035f) * 3;
    float bob = level * 4 - 1;
    Rect face{area.x + side + sway, area.y + bob, area.w - 2 * side, area.h};
    Anim fa = a;
    fa.blink = 0;
    fa.gx = 0;
    fa.gy = 0;
    DrawFace(c, style, Mood::Happy, false, face, fa);

    // Level meter on the left, bars grow from the bottom.
    const float bottom = area.y + area.h - 2;
    const float max_h = std::min(area.h - 6, 30.0f);
    for (int i = 0; i < 5; i++) {
        float h = 2 + std::clamp(bands[i], 0.0f, 1.0f) * (max_h - 2);
        c.FillRect(area.x + 2 + i * 4, bottom - h, 3, h);
    }

    // Two notes rising on the right, each on its own 2.4 s loop.
    for (int i = 0; i < 2; i++) {
        float p = std::fmod(t / 2400.0f + i * 0.5f, 1.0f);
        float x = area.x + area.w - 15 + std::sin((p + i) * 6.28f) * 3;
        float y = bottom - 2 - p * (area.h - 14);
        if (p < 0.85f) DrawNote(c, x, y, i == 0 ? 1.0f : 0.8f);
    }
}

}  // namespace oface
