// Draws the animated faces, the idle clock and small glyphs into a 1-bit
// pixel buffer. Pure C++ with no LVGL or ESP-IDF dependency, so it can be
// compiled on a PC to preview every frame.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace oface {

enum class Mood : uint8_t {
    Neutral,
    Listening,
    Thinking,
    Happy,
    Laughing,
    Sad,
    Surprised,
    Angry,
    Love,
    Confused,
    Sleepy,
    Count
};

enum class Style : uint8_t { Block = 0, Cartoon = 1, Kitty = 2, Pixel = 3, Count };

// Maps an emotion name sent by the xiaozhi server ("happy", "crying", ...) or
// one of our own mood ids ("listening", "thinking") to a mood.
Mood MoodFromName(const char* name);
const char* MoodName(Mood mood);
const char* StyleName(Style style);  // "block", "cartoon", "kitty", "pixel"
bool StyleFromName(const char* name, Style* out);

struct Rect {
    float x, y, w, h;
};

// Per-frame animation values shared by every style.
struct Anim {
    float blink = 0;  // 0 open .. 1 closed
    float gx = 0;     // gaze -1 (left) .. 1 (right)
    float gy = 0;     // gaze -1 (up) .. 1 (down)
    float level = 0;  // listening loudness 0..1
    float speak = 0;  // mouth opening while talking 0..1
    uint32_t t = 0;   // milliseconds
};

class Canvas {
public:
    Canvas(int w, int h) : w_(w), h_(h), px_(w * h, 0) {}
    int width() const { return w_; }
    int height() const { return h_; }
    const std::vector<uint8_t>& pixels() const { return px_; }
    bool Get(int x, int y) const { return x >= 0 && y >= 0 && x < w_ && y < h_ && px_[y * w_ + x]; }
    void Set(int x, int y, bool on) {
        if (x >= 0 && y >= 0 && x < w_ && y < h_) px_[y * w_ + x] = on;
    }
    void Clear() { std::fill(px_.begin(), px_.end(), 0); }

    // Shapes are hit-tested at pixel centres. `on` false erases.
    void FillRect(float x, float y, float w, float h, bool on = true);
    void FillRoundRect(float x, float y, float w, float h, float r, bool on = true);
    void FillEllipse(float cx, float cy, float rx, float ry, bool on = true);
    void FillPolygon(const float* xy, int n, bool on = true);
    void FillLowerHalfDisc(float cx, float cy, float r, bool on = true);
    void FillHeart(float cx, float cy, float s, bool on = true);
    void StrokeLine(const float* xy, int n, float width, bool on = true);
    // Angles in radians, 0 = +x, increasing clockwise (screen y points down).
    void StrokeArc(float cx, float cy, float r, float a0, float a1, float width, bool on = true);
    // 5x7 bitmap glyphs: digits, ':', '/', 'T', 'C', 'N', 'z', 'Z', '?', '!', ' ', '-', '^' (dau do).
    void DrawText(const char* text, int x, int y, int scale, int spacing = 1);
    static int TextWidth(const char* text, int scale, int spacing = 1);

private:
    int w_, h_;
    std::vector<uint8_t> px_;
};

// Draws a face filling `area`. `talking` adds the speaking motion on top of
// the mood (bouncing eyes, moving mouth).
void DrawFace(Canvas& c, Style style, Mood mood, bool talking, const Rect& area, const Anim& a);

// Idle clock: big HH:MM, weekday and date at the top, sleepy eyes below.
// weekday 0 = Sunday.
void DrawClock(Canvas& c, int hour, int minute, bool colon, int weekday, int day, int month,
               const Anim& a);

// Music mode: the face (eyes smiling, head bobbing with the beat), music notes
// floating up on the right and a small level meter on the left.
//   level: loudness of the song now, 0..1 (drives the bob and the meter)
//   bands: 5 meter bars, 0..1
void DrawMusic(Canvas& c, Style style, const Rect& area, const Anim& a, float level, const float* bands);

}  // namespace oface
