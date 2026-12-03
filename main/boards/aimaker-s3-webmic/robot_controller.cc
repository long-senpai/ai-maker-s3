#include "robot_controller.h"
#include "face_renderer.h"

#if CONFIG_AIMAKER_ROBOT

#include "application.h"
#include "config.h"
#include "device_state.h"
#include "settings.h"

#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstdlib>

#define TAG "Robot"

namespace {

constexpr int kTickMs = 20;
constexpr int kRampPerTick = 10;  // speed points per tick: 0 to 100 in 200 ms
// Small toy motors stall below about a third of full power, so any non-zero
// speed starts there.
constexpr int kMinDutyPercent = 35;
constexpr ledc_timer_t kTimer = LEDC_TIMER_2;
constexpr ledc_mode_t kMode = LEDC_LOW_SPEED_MODE;
constexpr int kDutyBits = 10;
constexpr int kPwmHz = 1000;
constexpr ledc_channel_t kChannels[2][2] = {{LEDC_CHANNEL_2, LEDC_CHANNEL_3}, {LEDC_CHANNEL_4, LEDC_CHANNEL_5}};

constexpr uint8_t kTofAddress = 0x29;
constexpr int kEdgeReadings = 2;  // readings in a row past the edge before stopping

int64_t NowMs() { return esp_timer_get_time() / 1000; }

}  // namespace

// ---------------------------------------------------------------- pins

RobotPins RobotPins::Defaults() {
    return {ROBOT_LEFT_IN1, ROBOT_LEFT_IN2, ROBOT_RIGHT_IN1, ROBOT_RIGHT_IN2, ROBOT_TOF_SDA, ROBOT_TOF_SCL,
            ROBOT_LED1,     ROBOT_LED2,     TOUCH_BUTTON_GPIO, -1,
            AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_DIN,
            AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK,
            DISPLAY_SDA_PIN, DISPLAY_SCL_PIN,
            ROBOT_TFT_DC, ROBOT_TFT_CS, ROBOT_TFT_RST, ROBOT_TFT_BL};
}

bool RobotPins::TftSelected() {
    std::string type = Settings("disp").GetString("type", CONFIG_AIMAKER_DISPLAY_DEFAULT);
    return type == "tft" || type == "tft144" || type == "tft240";
}

RobotPins RobotPins::Load() {
    RobotPins d = Defaults();
    Settings s("robot_pins", false);
    RobotPins p = {s.GetInt("l1", d.left1),   s.GetInt("l2", d.left2),   s.GetInt("r1", d.right1),
                   s.GetInt("r2", d.right2),  s.GetInt("sda", d.tof_sda), s.GetInt("scl", d.tof_scl),
                   s.GetInt("led1", d.led1),  s.GetInt("led2", d.led2),   s.GetInt("touch", d.touch),
                   s.GetInt("bat", d.battery),
                   s.GetInt("mws", d.mic_ws),    s.GetInt("msck", d.mic_sck),  s.GetInt("msd", d.mic_sd),
                   s.GetInt("sdin", d.spk_din),  s.GetInt("sbclk", d.spk_bclk), s.GetInt("slrc", d.spk_lrc),
                   s.GetInt("dsda", d.oled_sda), s.GetInt("dscl", d.oled_scl),
                   s.GetInt("tdc", d.tft_dc),    s.GetInt("tcs", d.tft_cs),   s.GetInt("trst", d.tft_rst),
                   s.GetInt("tbl", d.tft_bl)};
    std::string error = p.Check();
    if (!error.empty()) {
        ESP_LOGW(TAG, "Saved pins not usable (%s): using the defaults", error.c_str());
        return d;
    }
    return p;
}

void RobotPins::Save() const {
    Settings s("robot_pins", true);
    s.SetInt("l1", left1);
    s.SetInt("l2", left2);
    s.SetInt("r1", right1);
    s.SetInt("r2", right2);
    s.SetInt("sda", tof_sda);
    s.SetInt("scl", tof_scl);
    s.SetInt("led1", led1);
    s.SetInt("led2", led2);
    s.SetInt("touch", touch);
    s.SetInt("bat", battery);
    s.SetInt("mws", mic_ws);
    s.SetInt("msck", mic_sck);
    s.SetInt("msd", mic_sd);
    s.SetInt("sdin", spk_din);
    s.SetInt("sbclk", spk_bclk);
    s.SetInt("slrc", spk_lrc);
    s.SetInt("dsda", oled_sda);
    s.SetInt("dscl", oled_scl);
    s.SetInt("tdc", tft_dc);
    s.SetInt("tcs", tft_cs);
    s.SetInt("trst", tft_rst);
    s.SetInt("tbl", tft_bl);
}

bool RobotPins::Usable(int gpio) {
    static const int kUsable[] = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13,
                                  14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42, 47};
    for (int g : kUsable) {
        if (g == gpio) return true;
    }
    return false;
}

std::string RobotPins::Check() const {
    struct Named {
        int gpio;
        const char* name;
        bool required;
    };
    const Named all[] = {{left1, "Motor 1 IN1", true}, {left2, "Motor 1 IN2", true}, {right1, "Motor 2 IN3", true},
                         {right2, "Motor 2 IN4", true},    {tof_sda, "TOF SDA", false}, {tof_scl, "TOF SCL", false},
                         {led1, "LED 1", false},   {led2, "LED 2", false},   {touch, "Cảm biến chạm", false},
                         {battery, "Đo pin", false},
                         {mic_ws, "Micro WS", true},   {mic_sck, "Micro SCK", true}, {mic_sd, "Micro SD", true},
                         {spk_din, "Loa DIN", true},   {spk_bclk, "Loa BCLK", true}, {spk_lrc, "Loa LRC", true},
                         {oled_sda, "Màn SDA", true},  {oled_scl, "Màn SCL", true},
                         {tft_dc, "Màn DC", true},     {tft_cs, "Màn CS", true},
                         {tft_rst, "Màn RES", false},  {tft_bl, "Màn BLK", false}};
    // The 4 color-screen pins only count when the color screen is selected
    const size_t n = sizeof(all) / sizeof(all[0]) - (TftSelected() ? 0 : 4);
    for (size_t i = 0; i < n; i++) {
        const Named& a = all[i];
        if (a.gpio == -1) {
            if (a.required) return std::string(a.name) + " phải nối vào một chân";
            continue;
        }
        if (!Usable(a.gpio)) return std::string(a.name) + ": GPIO" + std::to_string(a.gpio) + " không dùng được";
        for (size_t j = 0; j < i; j++) {
            if (all[j].gpio == a.gpio) {
                return std::string(a.name) + " và " + all[j].name + " trùng GPIO" + std::to_string(a.gpio);
            }
        }
    }
    if ((tof_sda == -1) != (tof_scl == -1)) return "TOF cần cả SDA và SCL";
    if (battery != -1 && !UsableAdc(battery)) {
        return "Đo pin phải dùng chân ADC: GPIO1, 2, 3, 8, 9 hoặc 10";
    }
    return "";
}

// ---------------------------------------------------------------- init

void RobotController::Init(const RobotPins& pins) {
    pins_ = pins;
    LoadConfig();
    const int motor[2][2] = {{pins_.left1, pins_.left2}, {pins_.right1, pins_.right2}};

    ledc_timer_config_t timer = {};
    timer.speed_mode = kMode;
    timer.duty_resolution = static_cast<ledc_timer_bit_t>(kDutyBits);
    timer.timer_num = kTimer;
    timer.freq_hz = kPwmHz;
    timer.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    for (int w = 0; w < 2; w++) {
        for (int p = 0; p < 2; p++) {
            ledc_channel_config_t ch = {};
            ch.gpio_num = motor[w][p];
            ch.speed_mode = kMode;
            ch.channel = kChannels[w][p];
            ch.timer_sel = kTimer;
            ch.duty = 0;
            ESP_ERROR_CHECK(ledc_channel_config(&ch));
        }
    }
    ESP_LOGI(TAG, "Pins: motors IN1=%d IN2=%d IN3=%d IN4=%d, TOF SDA=%d SCL=%d, LEDs %d %d, touch %d",
             pins_.left1, pins_.left2, pins_.right1, pins_.right2, pins_.tof_sda, pins_.tof_scl, pins_.led1,
             pins_.led2, pins_.touch);

    uint64_t led_mask = 0;
    if (pins_.led1 >= 0) led_mask |= 1ULL << pins_.led1;
    if (pins_.led2 >= 0) led_mask |= 1ULL << pins_.led2;
    if (led_mask != 0) {
        gpio_config_t leds = {};
        leds.pin_bit_mask = led_mask;
        leds.mode = GPIO_MODE_OUTPUT;
        gpio_config(&leds);
    }

    if (pins_.tof_sda < 0) {
        ESP_LOGI(TAG, "TOF050C not configured: edge guard off");
    } else if (!InitSensor()) {
        ESP_LOGW(TAG, "TOF050C (VL6180X) not found on SDA=GPIO%d SCL=GPIO%d: edge guard off", pins_.tof_sda,
                 pins_.tof_scl);
    }
    xTaskCreate(TaskEntry, "robot", 4096, this, 5, nullptr);
}

// ---------------------------------------------------------------- commands

void RobotController::Drive(int left, int right, int hold_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    steps_.clear();
    step_end_ms_ = 0;
    drive_left_ = std::clamp(left, -100, 100);
    drive_right_ = std::clamp(right, -100, 100);
    drive_until_ms_ = NowMs() + std::clamp(hold_ms, 0, 2000);
}

void RobotController::Plan(std::deque<Step> steps) {
    std::lock_guard<std::mutex> lock(mutex_);
    steps_ = std::move(steps);
    step_end_ms_ = 0;
    drive_until_ms_ = 0;
}

bool RobotController::Move(const std::string& direction, int duration_ms, int speed) {
    int s = std::clamp(speed, 20, 100);
    int ms = std::clamp(duration_ms, 100, 10000);
    if (direction == "forward") {
        Plan({{s, s, ms}});
    } else if (direction == "backward") {
        Plan({{-s, -s, ms}});
    } else if (direction == "left") {
        Plan({{-s, s, ms}});
    } else if (direction == "right") {
        Plan({{s, -s, ms}});
    } else {
        return false;
    }
    return true;
}

bool RobotController::Dance(const std::string& name) {
    std::deque<Step> steps;
    if (name == "wiggle") {
        for (int i = 0; i < 4; i++) {
            steps.push_back({80, -80, 180});
            steps.push_back({-80, 80, 180});
        }
    } else if (name == "spin") {
        steps.push_back({90, -90, 1800});
        steps.push_back({0, 0, 200});
        steps.push_back({-90, 90, 1800});
    } else if (name == "shuffle") {
        for (int i = 0; i < 2; i++) {
            steps.push_back({70, 70, 300});
            steps.push_back({-70, -70, 300});
            steps.push_back({-80, 80, 250});
            steps.push_back({80, -80, 250});
        }
        steps.push_back({90, -90, 900});
    } else {
        return false;
    }
    Plan(std::move(steps));
    return true;
}

// ---------------------------------------------------------------- gestures

bool RobotController::TryStartGesture(int64_t min_gap_ms, std::deque<Step> steps) {
    int64_t now = NowMs();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!steps_.empty() || now < drive_until_ms_) return false;   // dang lai / dang nhay
        if (now - last_gesture_ms_ < min_gap_ms) return false;
        last_gesture_ms_ = now;
    }
    for (auto& s : steps) s.fixed = true;   // toc do tuyet doi, khong phu thuoc Config::speed
    Plan(std::move(steps));
    return true;
}

void RobotController::Gesture(int mood) {
    if (GetConfig().gestures < 1) return;
    // Banh tang toc ~200 ms nen moi buoc >= 220 ms de robot kip nhuc nhich
    std::deque<Step> steps;
    switch (static_cast<face::Mood>(mood)) {
    case face::Mood::Happy:
    case face::Mood::Laughing:   // lac lu
        for (int i = 0; i < 2; i++) { steps.push_back({-70, 70, 250}); steps.push_back({70, -70, 250}); }
        break;
    case face::Mood::Angry:      // gian / doi: giat len roi giat ve 4 lan, khong tang toc tu tu
        for (int i = 0; i < 4; i++) {
            Step fwd{90, 90, 80}, back{-90, -90, 80};
            fwd.instant = back.instant = true;
            steps.push_back(fwd);
            steps.push_back(back);
        }
        break;
    case face::Mood::Sad:        // lui cham roi quay lai
        steps = {{-55, -55, 450}, {0, 0, 300}, {55, 55, 400}};
        break;
    case face::Mood::Surprised:  // giat lui
        steps = {{-90, -90, 250}, {0, 0, 300}, {75, 75, 250}};
        break;
    case face::Mood::Love:       // dung dua
        for (int i = 0; i < 2; i++) { steps.push_back({60, -60, 300}); steps.push_back({-60, 60, 300}); }
        break;
    case face::Mood::Thinking:
    case face::Mood::Confused:   // nhin quanh
        steps = {{-65, 65, 280}, {0, 0, 300}, {65, -65, 520}, {0, 0, 300}, {-65, 65, 260}};
        break;
    default:
        return;
    }
    TryStartGesture(1500, std::move(steps));
}

void RobotController::Pet() {
    std::deque<Step> steps;
    for (int i = 0; i < 3; i++) { steps.push_back({-75, 75, 220}); steps.push_back({75, -75, 220}); }
    TryStartGesture(600, std::move(steps));
}

void RobotController::MusicBeat(float level) {
    float prev = prev_level_;
    prev_level_ = level;
    avg_level_ += (level - avg_level_) * 0.08f;
    if (!GetConfig().music_dance || level < 0.22f) return;
    // Phach: vot len so voi lan do truoc va tren trung binh; nhac bi nen (luon to) thi lac deu 1,2 s/lan
    bool onset = level - prev > 0.08f && level > avg_level_ * 1.1f;
    // Banh tang toc ~200 ms nen moi buoc 220 ms
    if (TryStartGesture(onset ? 520 : 1200, {{-60 * beat_dir_, 60 * beat_dir_, 220}})) beat_dir_ = -beat_dir_;
}

// Dang noi: thinh thoang xoay nhe sang mot ben roi ve
void RobotController::TalkSway(int64_t now) {
    if (GetConfig().gestures < 2) return;
    if (static_cast<face::Mood>(mood_.load()) == face::Mood::Angry) {   // van gian: giat lai moi ~2,5 s
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (now - last_gesture_ms_ < 2500) return;
            last_gesture_ms_ = 0;
        }
        Gesture(static_cast<int>(face::Mood::Angry));
        return;
    }
    int dir = (now / 1000) & 1 ? 1 : -1;
    TryStartGesture(2500, {{-65 * dir, 65 * dir, 220}, {0, 0, 150}, {65 * dir, -65 * dir, 220}});
}

bool RobotController::Turn(const std::string& direction, int degrees) {
    int sign;
    if (direction == "left") {
        sign = -1;
    } else if (direction == "right") {
        sign = 1;
    } else {
        return false;
    }
    int ms = static_cast<int>(static_cast<int64_t>(GetConfig().turn_ms) * std::clamp(degrees, 5, 3600) / 360);
    Step step{sign * kTurnPower, -sign * kTurnPower, ms};
    step.fixed = true;
    Plan({step});
    return true;
}

void RobotController::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    steps_.clear();
    step_end_ms_ = 0;
    drive_until_ms_ = 0;
}

// ---------------------------------------------------------------- config

void RobotController::LoadConfig() {
    Settings s("robot", false);
    Config c;
    c.speed = std::clamp<int>(s.GetInt("speed", c.speed), 20, 100);
    c.invert_left = s.GetBool("inv_l", c.invert_left);
    c.invert_right = s.GetBool("inv_r", c.invert_right);
    c.swap_sides = s.GetBool("swap", c.swap_sides);
    c.edge_guard = s.GetBool("edge", c.edge_guard);
    c.edge_mm = std::clamp<int>(s.GetInt("edge_mm", c.edge_mm), 20, 200);
    c.leds = s.GetBool("leds", c.leds);
    c.turn_ms = std::clamp<int>(s.GetInt("turn_ms", c.turn_ms), 500, 10000);
    c.gestures = std::clamp<int>(s.GetInt("gest", c.gestures), 0, 2);
    c.music_dance = s.GetBool("mdance", c.music_dance);
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = c;
}

RobotController::Config RobotController::GetConfig() {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

void RobotController::SetConfig(const Config& config) {
    Config c = config;
    c.speed = std::clamp(c.speed, 20, 100);
    c.edge_mm = std::clamp(c.edge_mm, 20, 200);
    c.turn_ms = std::clamp(c.turn_ms, 500, 10000);
    c.gestures = std::clamp(c.gestures, 0, 2);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_ = c;
    }
    Settings s("robot", true);
    s.SetInt("speed", c.speed);
    s.SetBool("inv_l", c.invert_left);
    s.SetBool("inv_r", c.invert_right);
    s.SetBool("swap", c.swap_sides);
    s.SetBool("edge", c.edge_guard);
    s.SetInt("edge_mm", c.edge_mm);
    s.SetBool("leds", c.leds);
    s.SetInt("turn_ms", c.turn_ms);
    s.SetInt("gest", c.gestures);
    s.SetBool("mdance", c.music_dance);
}

// ---------------------------------------------------------------- task

void RobotController::TaskEntry(void* arg) {
    static_cast<RobotController*>(arg)->Loop();
}

void RobotController::Loop() {
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(kTickMs));
        int64_t now = NowMs();
        PollSensor(now);
        if (Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking) TalkSway(now);

        int target_left = 0, target_right = 0;
        bool fixed = false;
        bool instant = false;
        Config config;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config = config_;
            if (!steps_.empty()) {
                if (step_end_ms_ == 0) {
                    step_end_ms_ = now + steps_.front().ms;
                } else if (now >= step_end_ms_) {
                    steps_.pop_front();
                    step_end_ms_ = steps_.empty() ? 0 : now + steps_.front().ms;
                }
            }
            if (!steps_.empty()) {
                target_left = steps_.front().left;
                target_right = steps_.front().right;
                fixed = steps_.front().fixed;
                instant = steps_.front().instant;
            } else if (now < drive_until_ms_) {
                target_left = drive_left_;
                target_right = drive_right_;
            }
        }

        // Edge guard: driving forward and the sensor no longer sees the table.
        bool forward = target_left + target_right > 30;
        int distance = distance_mm_;
        if (now < edge_quiet_until_ms_) {
            if (forward) target_left = target_right = 0;
        } else if (config.edge_guard && forward && distance >= 0) {
            far_count_ = distance > config.edge_mm ? far_count_ + 1 : 0;
            if (far_count_ >= kEdgeReadings) {
                far_count_ = 0;
                edge_stops_++;
                ESP_LOGW(TAG, "Edge: sensor reads %d mm (limit %d), backing up", distance, config.edge_mm);
                // Hard stop now, then back away from the edge.
                left_now_ = right_now_ = 0;
                Plan({{-70, -70, 350}});
                target_left = target_right = 0;
                edge_quiet_until_ms_ = now + 1500;
                if (edge_callback_) edge_callback_();
            }
        } else {
            far_count_ = 0;
        }

        // Ramp toward the target speeds.
        auto ramp = [](int now_value, int target) {
            if (target > now_value) return std::min(target, now_value + kRampPerTick);
            return std::max(target, now_value - kRampPerTick);
        };
        int left = instant ? target_left : ramp(left_now_, target_left);
        int right = instant ? target_right : ramp(right_now_, target_right);
        left_now_ = left;
        right_now_ = right;

        int scale = fixed ? 100 : config.speed;
        int scaled_left = left * scale / 100;
        int scaled_right = right * scale / 100;
        if (config.invert_left) scaled_left = -scaled_left;
        if (config.invert_right) scaled_right = -scaled_right;
        if (config.swap_sides) std::swap(scaled_left, scaled_right);
        ApplyWheel(0, scaled_left);
        ApplyWheel(1, scaled_right);

        UpdateLeds(now);
    }
}

void RobotController::ApplyWheel(int index, int value) {
    const uint32_t full = (1u << kDutyBits) - 1;
    uint32_t duty = 0;
    if (value != 0) {
        int percent = kMinDutyPercent + (100 - kMinDutyPercent) * std::abs(value) / 100;
        duty = full * percent / 100;
    }
    // Forward: PWM on IN1, IN2 low. Backward: the other way round. Both low
    // lets the wheel coast.
    uint32_t duty_fwd = value > 0 ? duty : 0;
    uint32_t duty_back = value < 0 ? duty : 0;
    ledc_set_duty(kMode, kChannels[index][0], duty_fwd);
    ledc_update_duty(kMode, kChannels[index][0]);
    ledc_set_duty(kMode, kChannels[index][1], duty_back);
    ledc_update_duty(kMode, kChannels[index][1]);
}

void RobotController::UpdateLeds(int64_t now) {
    bool on1 = false, on2 = false;
    if (GetConfig().leds) {
        switch (Application::GetInstance().GetDeviceState()) {
            case kDeviceStateListening:  // both blink fast
                on1 = on2 = (now / 150) % 2 == 0;
                break;
            case kDeviceStateSpeaking:  // take turns
                on1 = (now / 220) % 2 == 0;
                on2 = !on1;
                break;
            case kDeviceStateWifiConfiguring:
            case kDeviceStateConnecting:
            case kDeviceStateStarting:  // slow blink
                on1 = on2 = (now / 600) % 2 == 0;
                break;
            default:
                on1 = on2 = true;
                break;
        }
    }
    if (pins_.led1 >= 0) gpio_set_level(static_cast<gpio_num_t>(pins_.led1), on1);
    if (pins_.led2 >= 0) gpio_set_level(static_cast<gpio_num_t>(pins_.led2), on2);
}

// ---------------------------------------------------------------- VL6180X

bool RobotController::TofWrite(uint16_t reg, uint8_t value) {
    uint8_t buf[3] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF), value};
    return i2c_master_transmit(tof_, buf, sizeof(buf), 20) == ESP_OK;
}

bool RobotController::TofRead(uint16_t reg, uint8_t* value) {
    uint8_t addr[2] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF)};
    return i2c_master_transmit_receive(tof_, addr, sizeof(addr), value, 1, 20) == ESP_OK;
}

bool RobotController::InitSensor() {
    i2c_master_bus_config_t bus_config = {
        .i2c_port = (i2c_port_t)1,
        .sda_io_num = static_cast<gpio_num_t>(pins_.tof_sda),
        .scl_io_num = static_cast<gpio_num_t>(pins_.tof_scl),
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };
    if (i2c_new_master_bus(&bus_config, &tof_bus_) != ESP_OK) {
        return false;
    }
    for (uint16_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(tof_bus_, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "I2C device found at 0x%02X (SDA=GPIO%d, SCL=GPIO%d)", addr, pins_.tof_sda,
                     pins_.tof_scl);
        }
    }
    if (i2c_master_probe(tof_bus_, kTofAddress, 50) != ESP_OK) {
        return false;
    }
    i2c_device_config_t dev_config = {};
    dev_config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_config.device_address = kTofAddress;
    dev_config.scl_speed_hz = 100 * 1000;
    if (i2c_master_bus_add_device(tof_bus_, &dev_config, &tof_) != ESP_OK) {
        tof_ = nullptr;
        return false;
    }
    uint8_t model = 0;
    if (!TofRead(0x000, &model) || model != 0xB4) {
        ESP_LOGW(TAG, "VL6180X: unexpected model id 0x%02X", model);
        i2c_master_bus_rm_device(tof_);
        tof_ = nullptr;
        return false;
    }
    uint8_t fresh = 0;
    TofRead(0x016, &fresh);
    if (fresh == 1) {
        // Private registers from ST's application note AN4545.
        static const struct { uint16_t reg; uint8_t value; } kTuning[] = {
            {0x0207, 0x01}, {0x0208, 0x01}, {0x0096, 0x00}, {0x0097, 0xFD}, {0x00E3, 0x01},
            {0x00E4, 0x03}, {0x00E5, 0x02}, {0x00E6, 0x01}, {0x00E7, 0x03}, {0x00F5, 0x02},
            {0x00D9, 0x05}, {0x00DB, 0xCE}, {0x00DC, 0x03}, {0x00DD, 0xF8}, {0x009F, 0x00},
            {0x00A3, 0x3C}, {0x00B7, 0x00}, {0x00BB, 0x3C}, {0x00B2, 0x09}, {0x00CA, 0x09},
            {0x0198, 0x01}, {0x01B0, 0x17}, {0x01AD, 0x00}, {0x00FF, 0x05}, {0x0100, 0x05},
            {0x0199, 0x05}, {0x01A6, 0x1B}, {0x01AC, 0x3E}, {0x01A7, 0x1F}, {0x0030, 0x00},
            // Public registers: ranging with 30 ms max convergence.
            {0x0011, 0x10}, {0x010A, 0x30}, {0x003F, 0x46}, {0x0031, 0xFF}, {0x0040, 0x00},
            {0x0041, 0x63}, {0x002E, 0x01}, {0x001B, 0x09}, {0x003E, 0x31}, {0x0014, 0x24},
            {0x001C, 0x1E}, {0x02A3, 0x00}, {0x0016, 0x00},
        };
        for (const auto& t : kTuning) {
            if (!TofWrite(t.reg, t.value)) {
                ESP_LOGW(TAG, "VL6180X: setup write 0x%04X failed", t.reg);
                i2c_master_bus_rm_device(tof_);
                tof_ = nullptr;
                return false;
            }
        }
    }
    ESP_LOGI(TAG, "TOF050C (VL6180X) ready: edge guard %s", GetConfig().edge_guard ? "on" : "off");
    return true;
}

// One single-shot range measurement at a time, checked every tick (a
// measurement takes 10-30 ms).
void RobotController::PollSensor(int64_t now) {
    if (tof_ == nullptr) return;
    if (!tof_busy_) {
        if (TofWrite(0x018, 0x01)) {  // SYSRANGE__START single shot
            tof_busy_ = true;
            tof_started_ms_ = now;
        }
        return;
    }
    uint8_t status = 0;
    if (!TofRead(0x04F, &status) || (status & 0x07) != 0x04) {
        if (now - tof_started_ms_ > 200) {  // lost: clear and start over
            TofWrite(0x015, 0x07);
            tof_busy_ = false;
        }
        return;
    }
    uint8_t range = 255, error = 0;
    TofRead(0x062, &range);
    TofRead(0x04D, &error);
    TofWrite(0x015, 0x07);  // clear interrupts
    tof_busy_ = false;
    // Any range error (mostly "no target" / overflow) means nothing close
    // enough: the table is gone.
    distance_mm_ = (error >> 4) != 0 ? 255 : range;
}

#endif  // CONFIG_AIMAKER_ROBOT
