#pragma once
// Giao dien chung cho mat robot: OLED (FaceDisplay) hoac man mau TFT (TftFace).
// Board chon loai man luc khoi dong (tu nhan hoac theo cai dat "disp"/"type"), roi chi dung FaceUi.

#include <sdkconfig.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "oled_face.h"

struct FaceConfig {
    oface::Style style = oface::Style::Block;
    bool status_line = false;  // show "Đang nghe..." above the face
    bool subtitle = false;     // scroll the reply under the face
    bool clock = true;         // show a clock when idle
    int clock_after_s = 60;    // idle seconds before the clock
    int brightness = 70;       // 1..100
    bool talk_anim = true;     // animate the face while speaking
    bool flip = false;         // screen turned 180 degrees
    bool outline = false;      // hollow eyes: white outline, black inside
    bool invert = false;       // dark face on a lit screen
    // Man mau: 0 = doi mau theo cam xuc, 1 = mot mau co dinh (rgb), 2 = cau vong
    int color_mode = 0;
    uint32_t rgb = 0x6EA8FF;
#if CONFIG_AIMAKER_ROBOT || CONFIG_AIMAKER_ROBOT_OLED13
    bool indicators = true;    // WiFi bars and battery in the top right corner
#else
    bool indicators = false;
#endif
};

class FaceUi {
public:
    using Config = FaceConfig;
    virtual ~FaceUi() = default;
    virtual Config GetConfig() = 0;
    virtual void SetConfig(const Config& config) = 0;
    virtual void PreviewMood(oface::Mood mood, bool talking = false, int duration_ms = 4000) = 0;
    virtual void ShowInfo(const std::string& ip, int duration_ms = 15000) = 0;
    virtual void ShowQr(const std::string& payload, const std::string& hint = "", int duration_ms = 60000) = 0;
    virtual void HideQr() = 0;
    virtual void SetMusic(bool playing, const std::string& title) = 0;
    virtual void SetMusicLevel(float level) = 0;
    virtual void CopyFrame(std::vector<uint8_t>* pixels, bool* inverted) = 0;
    virtual void SetMoodListener(std::function<void(oface::Mood)> listener) = 0;
    virtual void SetChatListener(std::function<void(const char* role, const char* content)> listener) = 0;
    virtual void SetBattery(int percent) = 0;
};
