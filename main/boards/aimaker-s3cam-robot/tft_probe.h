// Tim cach xoay / lech cho man ST7735 vuong (1.44"): luot qua 8 cach, moi cach hien
// so 1..8 lon, khung trang sat mep va o vuong goc tren-trai. Nen RAM to mau truoc,
// cach dung la cach khong con vien mau, khung du 4 canh, o vuong o goc tren-trai.
// Chi dung khi thu phan cung (ROBOT_TFT144_PROBE).
#pragma once

#include <esp_heap_caps.h>
#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstring>

namespace tft_probe {

struct Mode { bool sw, mx, my; int gx, gy; };

inline const Mode kModes[8] = {
    {true, false, true, 0, 0},  {true, false, true, 32, 0},
    {true, true, false, 0, 0},  {true, true, false, 32, 0},
    {true, false, false, 0, 0}, {true, false, false, 32, 0},
    {true, true, true, 0, 0},   {true, true, true, 32, 0},
};

// 5x7, digits 1..8
inline const uint8_t kFont[8][7] = {
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}, {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},
};

inline void Fill(esp_lcd_panel_handle_t p, uint16_t* buf, int w, int h, uint16_t c) {
    constexpr int kRows = 8;
    for (int i = 0; i < w * kRows; i++) buf[i] = c;
    for (int y = 0; y < h; y += kRows) {
        esp_lcd_panel_draw_bitmap(p, 0, y, w, y + kRows, buf);
        vTaskDelay(pdMS_TO_TICKS(3));
    }
}

inline void Run(esp_lcd_panel_handle_t p, int cycles) {
    constexpr int N = 128;
    auto* img = (uint16_t*)heap_caps_malloc(N * N * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    auto* fill = (uint16_t*)heap_caps_malloc(168 * 8 * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!img || !fill) { ESP_LOGE("Probe", "no DMA memory"); heap_caps_free(img); heap_caps_free(fill); return; }
    const uint16_t kWhite = 0xFFFF, kBlack = 0, kRed = 0x00F8, kGreen = 0xE007;  // byte-swapped RGB565
    for (int c = 0; c < cycles; c++) {
        for (int m = 0; m < 8; m++) {
            const Mode& md = kModes[m];
            ESP_LOGW("Probe", "mode %d: swap=%d mx=%d my=%d gap=%d,%d", m + 1, md.sw, md.mx, md.my, md.gx, md.gy);
            // Whole RAM in red (no gap, any orientation covers it)
            esp_lcd_panel_set_gap(p, 0, 0);
            esp_lcd_panel_swap_xy(p, false);
            esp_lcd_panel_mirror(p, false, false);
            Fill(p, fill, 168, 168, kRed);
            esp_lcd_panel_swap_xy(p, md.sw);
            esp_lcd_panel_mirror(p, md.mx, md.my);
            esp_lcd_panel_set_gap(p, md.gx, md.gy);
            // Test image
            for (int i = 0; i < N * N; i++) img[i] = kBlack;
            for (int i = 0; i < N; i++) {
                for (int t = 0; t < 2; t++) {
                    img[t * N + i] = img[(N - 1 - t) * N + i] = kWhite;
                    img[i * N + t] = img[i * N + N - 1 - t] = kWhite;
                }
            }
            for (int y = 6; y < 26; y++)
                for (int x = 6; x < 26; x++) img[y * N + x] = kGreen;  // top-left marker
            const int s = 12, ox = (N - 5 * s) / 2, oy = (N - 7 * s) / 2 + 6;
            for (int r = 0; r < 7; r++)
                for (int col = 0; col < 5; col++)
                    if (kFont[m][r] & (0x10 >> col))
                        for (int y = 0; y < s; y++)
                            for (int x = 0; x < s; x++) img[(oy + r * s + y) * N + ox + col * s + x] = kWhite;
            for (int y = 0; y < N; y += 16) {
                esp_lcd_panel_draw_bitmap(p, 0, y, N, y + 16, img + y * N);
                vTaskDelay(pdMS_TO_TICKS(3));
            }
            vTaskDelay(pdMS_TO_TICKS(6000));
        }
    }
    heap_caps_free(img);
    heap_caps_free(fill);
}

}  // namespace tft_probe
