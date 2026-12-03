// Hinh nen man hinh cho (robot ranh 1 phut): anh that (Unsplash, giay phep dung tu do) nen JPEG 240x240,
// dong goi trong wallpapers/wallpapers.bin (pack.py). Chon anh nao thi giai nen 1 lan, co gian
// "cover" cho vua man (1.8" 160x128, 1.44" 128x128, 1.54" 240x240) roi giu trong PSRAM. Anh dung yen:
// moi khung chi chep lai, dong ho + thoi tiet ve de len o CarDisplay.
#pragma once

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <jpeg_decoder.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "config.h"

extern const uint8_t kWallpapersStart[] asm("_binary_wallpapers_bin_start");
extern const uint8_t kWallpapersEnd[] asm("_binary_wallpapers_bin_end");

namespace wallpaper {

// Goi: "WPK1", u32 so anh, moi anh {char id[16]; char name[32]; u32 offset; u32 size}, roi du lieu JPEG
struct Entry {
    char id[16];
    char name[32];
    uint32_t offset;
    uint32_t size;
};

inline int PackCount() {
    if (kWallpapersEnd - kWallpapersStart < 8 || memcmp(kWallpapersStart, "WPK1", 4) != 0) return 0;
    uint32_t n;
    memcpy(&n, kWallpapersStart + 4, 4);
    return int(std::min<uint32_t>(n, 32));
}
inline const Entry* PackEntry(int i) { return reinterpret_cast<const Entry*>(kWallpapersStart + 8) + i; }

// Kieu 0 = dong ho don gian (khong hinh nen), 1..N = anh trong goi, cuoi cung (man 1.54", 1.8") = "Bang tin"
#if ROBOT_TFT240 || (!ROBOT_TFT144 && !CONFIG_AIMAKER_ROBOT_OLED13)   // 1.54" 240x240 va 1.8" 160x128
inline constexpr bool kHasDash = true;
#else
inline constexpr bool kHasDash = false;
#endif
inline int DashKind() { return kHasDash ? 1 + PackCount() : -1; }
inline bool IsDash(int k) { return kHasDash && k == DashKind(); }
inline bool IsPhoto(int k) { return k >= 1 && k < 1 + PackCount(); }
inline int Count() { return 1 + PackCount() + (kHasDash ? 1 : 0); }
inline const char* KindName(int k) { return IsPhoto(k) ? PackEntry(k - 1)->id : IsDash(k) ? "dash" : "none"; }
inline const char* KindLabel(int k) {
    return IsPhoto(k) ? PackEntry(k - 1)->name : IsDash(k) ? "Bảng tin" : "Đồng hồ đơn giản";
}
inline int KindFromName(const char* s) {
    for (int k = 0; k < Count(); k++)
        if (strcmp(s, KindName(k)) == 0) return k;
    return -1;
}

class Painter {
public:
    ~Painter() { heap_caps_free(base_); }

    void Render(uint16_t* out, int w, int h, int kind, int64_t /*now_ms*/) {
        if (!IsPhoto(kind)) return;
        if (kind != kind_ || w != w_ || h != h_ || base_ == nullptr) Build(kind, w, h);
        if (base_ != nullptr) memcpy(out, base_, size_t(w) * h * sizeof(uint16_t));
        else memset(out, 0, size_t(w) * h * sizeof(uint16_t));
    }

private:
    uint16_t* base_ = nullptr;
    int kind_ = -1, w_ = 0, h_ = 0;

    void Build(int kind, int w, int h) {
        if (base_ == nullptr || w * h != w_ * h_) {
            heap_caps_free(base_);
            base_ = static_cast<uint16_t*>(heap_caps_malloc(size_t(w) * h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        kind_ = kind;
        w_ = w;
        h_ = h;
        if (base_ == nullptr) return;
        const Entry* e = PackEntry(kind - 1);
        constexpr int kSrc = 240;
        auto* src = static_cast<uint16_t*>(heap_caps_malloc(kSrc * kSrc * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (src == nullptr) {
            memset(base_, 0, size_t(w) * h * 2);
            return;
        }
        esp_jpeg_image_cfg_t cfg = {};
        cfg.indata = const_cast<uint8_t*>(kWallpapersStart + e->offset);
        cfg.indata_size = e->size;
        cfg.outbuf = reinterpret_cast<uint8_t*>(src);
        cfg.outbuf_size = kSrc * kSrc * 2;
        cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
        cfg.out_scale = JPEG_IMAGE_SCALE_0;
        esp_jpeg_image_output_t info = {};
        if (esp_jpeg_decode(&cfg, &info) != ESP_OK || info.width != kSrc || info.height != kSrc) {
            ESP_LOGW("Wallpaper", "giai nen anh %s loi", e->id);
            memset(base_, 0, size_t(w) * h * 2);
            heap_caps_free(src);
            return;
        }
        // "Cover": phu kin man, cat phan thua o giua; lay mau song tuyen tinh cho min khi thu nho
        const float s = std::max(w / float(kSrc), h / float(kSrc));
        const float ox = (kSrc - w / s) / 2, oy = (kSrc - h / s) / 2;
        for (int y = 0; y < h; y++) {
            const float fy = oy + (y + 0.5f) / s - 0.5f;
            const int y0 = std::clamp(int(fy), 0, kSrc - 1), y1 = std::min(y0 + 1, kSrc - 1);
            const float ty = std::clamp(fy - y0, 0.0f, 1.0f);
            for (int x = 0; x < w; x++) {
                const float fx = ox + (x + 0.5f) / s - 0.5f;
                const int x0 = std::clamp(int(fx), 0, kSrc - 1), x1 = std::min(x0 + 1, kSrc - 1);
                const float tx = std::clamp(fx - x0, 0.0f, 1.0f);
                const uint16_t p[4] = {src[y0 * kSrc + x0], src[y0 * kSrc + x1], src[y1 * kSrc + x0], src[y1 * kSrc + x1]};
                const float wgt[4] = {(1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty};
                float r = 0, g = 0, b = 0;
                for (int i = 0; i < 4; i++) {
                    r += ((p[i] >> 11) & 31) * wgt[i];
                    g += ((p[i] >> 5) & 63) * wgt[i];
                    b += (p[i] & 31) * wgt[i];
                }
                base_[y * w + x] = uint16_t((int(r + .5f) << 11) | (int(g + .5f) << 5) | int(b + .5f));
            }
        }
        heap_caps_free(src);
        ESP_LOGI("Wallpaper", "hinh nen %s (%s) %dx%d", e->id, e->name, w, h);
    }
};

}  // namespace wallpaper
