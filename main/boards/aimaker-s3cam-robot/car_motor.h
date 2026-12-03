#pragma once
// Xe 2 banh qua mach dong co 2 kenh (L298N / MX1508), PWM tren 4 chan IN (giu jumper ENA/ENB).
// Moi lenh di chuyen tu dung sau duration_ms de xe khong chay mat kiem soat.
// Cai dat (NVS "car"): toc do mac dinh, dao chieu banh trai/phai, doi ben trai <-> phai.

#include <driver/ledc.h>
#include <driver/gpio.h>
#include <esp_timer.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

#include "mcp_server.h"
#include "settings.h"

class CarMotor {
public:
    struct Config {
        int speed = 70;           // toc do khi lai tu trang web / giong noi, 30-100
        bool invert_left = false;
        bool invert_right = false;
        bool swap_sides = false;
        int gestures = 2;          // cu dong theo cam xuc: 0 tat, 1 khi co cam xuc, 2 ca khi dang noi
        bool music_dance = true;   // lac lu theo nhip nhac
    };

    CarMotor(gpio_num_t l1, gpio_num_t l2, gpio_num_t r1, gpio_num_t r2) {
        // LEDC timer 2 / kenh 2-5 (kenh 0 cho den nen, timer 3/kenh 7 cho camera)
        ledc_timer_config_t timer = {};
        timer.speed_mode = LEDC_LOW_SPEED_MODE;
        timer.duty_resolution = LEDC_TIMER_8_BIT;
        timer.timer_num = LEDC_TIMER_2;
        timer.freq_hz = 1000;  // mach dong co cham, 1 kHz la vua
        timer.clk_cfg = LEDC_AUTO_CLK;
        ESP_ERROR_CHECK(ledc_timer_config(&timer));

        const gpio_num_t pins[4] = {l1, l2, r1, r2};
        for (int i = 0; i < 4; i++) {
            ledc_channel_config_t ch = {};
            ch.gpio_num = pins[i];
            ch.speed_mode = LEDC_LOW_SPEED_MODE;
            ch.channel = (ledc_channel_t)(LEDC_CHANNEL_2 + i);
            ch.timer_sel = LEDC_TIMER_2;
            ch.duty = 0;
            ESP_ERROR_CHECK(ledc_channel_config(&ch));
        }

        esp_timer_create_args_t args = {};
        args.callback = [](void* arg) { static_cast<CarMotor*>(arg)->Stop(); };
        args.arg = this;
        args.name = "car_stop";
        ESP_ERROR_CHECK(esp_timer_create(&args, &stop_timer_));

        LoadConfig();
        Stop();
        RegisterTools();
    }

    // Dung, huy hen gio va dieu nhay dang chay
    void Stop() {
        dance_token_++;
        busy_ = false;
        esp_timer_stop(stop_timer_);
        SetMotors(0, 0);
    }
    void EmergencyStop() { Stop(); }

    bool IsMovingForward() const { return left_ > 0 && right_ > 0; }

    // left/right: -100..100 (am = lui), theo huong cua xe (da tinh dao chieu)
    void Drive(int left, int right, int duration_ms) {
        dance_token_++;
        busy_ = false;
        DriveRaw(left, right, duration_ms);
    }

    struct Step { int l, r, ms; };

    // Cu dong ngan theo cam xuc (face::Expr). Bo qua neu dang lai/nhay hoac da tat trong cai dat.
    // Moi dong tac co dong tac nguoc lai de robot ve gan cho cu.
    void Gesture(int expr) {
        if (GetConfig().gestures < 1 || busy_ || left_ != 0 || right_ != 0) return;
        int64_t now = esp_timer_get_time();
        if (now - last_gesture_us_ < 1500000) return;   // toi da 1 dong tac / 1,5 s
        static const Step kHappy[] = {{-65, 65, 110}, {65, -65, 110}, {-65, 65, 110}, {65, -65, 110}};
        // Gian / doi: giat len roi giat ve, 4 lan (kem mat giat tren man hinh)
        static const Step kAngry[] = {{90, 90, 80}, {-90, -90, 80}, {90, 90, 80}, {-90, -90, 80},
                                      {90, 90, 80}, {-90, -90, 80}, {90, 90, 80}, {-90, -90, 80}};
        static const Step kSad[] = {{-50, -50, 300}, {0, 0, 400}, {50, 50, 250}};
        static const Step kSurprised[] = {{-90, -90, 140}, {0, 0, 300}, {70, 70, 140}};
        static const Step kLove[] = {{55, -55, 220}, {-55, 55, 220}, {55, -55, 220}, {-55, 55, 220}};
        static const Step kThinking[] = {{-60, 60, 180}, {0, 0, 300}, {60, -60, 360}, {0, 0, 300}, {-60, 60, 180}};
        static const Step kWink[] = {{65, -65, 100}, {-65, 65, 100}};
        const Step* st = nullptr;
        int n = 0;
        switch (expr) {
        case 1: st = kHappy; n = 4; break;       // face::kHappy
        case 2: st = kSad; n = 3; break;         // kSad
        case 3: st = kAngry; n = 8; break;       // kAngry
        case 4: st = kSurprised; n = 3; break;   // kSurprised
        case 5: st = kLove; n = 4; break;        // kLove
        case 7: st = kWink; n = 2; break;        // kWink
        case 8: case 9: st = kThinking; n = 5; break;   // kThinking, kConfused
        default: return;
        }
        last_gesture_us_ = now;
        RunSteps(st, n);
    }

    // Nhac: goi ~16 lan/giay voi do lon 0..1. Phach = do lon vot len tren muc trung binh gan day.
    // Moi phach xoay nhe, luan phien trai/phai de robot dung tai cho.
    void MusicBeat(float level) {
        float prev = prev_level_;
        prev_level_ = level;
        avg_level_ += (level - avg_level_) * 0.08f;
        if (!GetConfig().music_dance || busy_ || left_ != 0 || right_ != 0) return;
        int64_t now = esp_timer_get_time();
        if (now - last_beat_us_ < 480000 || level < 0.22f) return;
        // Phach: vot len so voi lan do truoc va tren trung binh; nhac bi nen (luon to) thi lac deu 1,2 s/lan
        bool onset = level - prev > 0.08f && level > avg_level_ * 1.1f;
        if (!onset && now - last_beat_us_ < 1200000) return;
        last_beat_us_ = now;
        beat_dir_ = -beat_dir_;
        static const Step kL[] = {{-60, 60, 120}};
        static const Step kR[] = {{60, -60, 120}};
        RunSteps(beat_dir_ > 0 ? kR : kL, 1);
    }

    // Dang noi: thinh thoang xoay nhe mot cai (goi deu dan, tu gioi han tan suat)
    // expr: cam xuc hien tai (face::Expr). Dang gian thi cu ~2,5 s lai giat mot tran.
    void TalkSway(int expr) {
        if (GetConfig().gestures < 2 || busy_ || left_ != 0 || right_ != 0) return;
        int64_t now = esp_timer_get_time();
        if (expr == 3) {   // face::kAngry
            if (now - last_gesture_us_ < 2500000) return;
            last_gesture_us_ = 0;   // cho Gesture() chay ngay
            Gesture(3);
            return;
        }
        if (now - last_gesture_us_ < 2200000) return;
        last_gesture_us_ = now;
        static const Step kLeft[] = {{-60, 60, 90}, {0, 0, 120}, {60, -60, 90}};
        static const Step kRight[] = {{60, -60, 90}, {0, 0, 120}, {-60, 60, 90}};
        RunSteps((now / 1000) & 1 ? kLeft : kRight, 3);
    }

    // Dieu nhay ngan: "wiggle" (lac lu), "spin" (xoay), "shuffle" (tien lui)
    bool Dance(const std::string& name) {
        static const Step kWiggle[] = {{-80, 80, 180}, {80, -80, 180}, {-80, 80, 180}, {80, -80, 180},
                                       {-80, 80, 180}, {80, -80, 180}};
        static const Step kSpin[] = {{90, -90, 1600}};
        static const Step kShuffle[] = {{80, 80, 300}, {-80, -80, 300}, {80, 80, 300}, {-80, -80, 300}};
        const Step* steps = nullptr;
        int n = 0;
        if (name == "wiggle") { steps = kWiggle; n = sizeof(kWiggle) / sizeof(Step); }
        else if (name == "spin") { steps = kSpin; n = sizeof(kSpin) / sizeof(Step); }
        else if (name == "shuffle") { steps = kShuffle; n = sizeof(kShuffle) / sizeof(Step); }
        else return false;

        RunSteps(steps, n);
        return true;
    }

    void RunSteps(const Step* steps, int n) {
        struct Job { CarMotor* self; const Step* steps; int n; uint32_t token; };
        auto* job = new Job{this, steps, n, ++dance_token_};
        busy_ = true;
        xTaskCreate(
            [](void* arg) {
                auto* j = static_cast<Job*>(arg);
                for (int i = 0; i < j->n && j->self->dance_token_ == j->token; i++) {
                    j->self->DriveRaw(j->steps[i].l, j->steps[i].r, j->steps[i].ms + 100);
                    vTaskDelay(pdMS_TO_TICKS(j->steps[i].ms));
                }
                if (j->self->dance_token_ == j->token) {
                    j->self->SetMotors(0, 0);
                    j->self->busy_ = false;
                }
                delete j;
                vTaskDelete(nullptr);
            },
            "car_dance", 3072, job, 4, nullptr);
    }

    Config GetConfig() {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_;
    }
    void SetConfig(Config c) {
        c.speed = std::clamp(c.speed, 30, 100);
        c.gestures = std::clamp(c.gestures, 0, 2);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            config_ = c;
        }
        Settings s("car", true);
        s.SetInt("speed", c.speed);
        s.SetBool("inv_l", c.invert_left);
        s.SetBool("inv_r", c.invert_right);
        s.SetBool("swap", c.swap_sides);
        s.SetInt("gest", c.gestures);
        s.SetBool("mdance", c.music_dance);
    }

private:
    static constexpr const char* TAG = "CarMotor";
    esp_timer_handle_t stop_timer_ = nullptr;
    std::atomic<int> left_{0}, right_{0};
    std::atomic<uint32_t> dance_token_{0};
    std::atomic<bool> busy_{false};         // dang nhay / cu dong
    int64_t last_gesture_us_ = 0;
    float avg_level_ = 0, prev_level_ = 0;
    int64_t last_beat_us_ = 0;
    int beat_dir_ = 1;
    std::mutex mutex_;
    Config config_;

    void LoadConfig() {
        Settings s("car", false);
        config_.speed = std::clamp<int>(s.GetInt("speed", config_.speed), 30, 100);
        config_.invert_left = s.GetBool("inv_l", false);
        config_.invert_right = s.GetBool("inv_r", false);
        config_.swap_sides = s.GetBool("swap", false);
        config_.gestures = std::clamp<int>(s.GetInt("gest", 2), 0, 2);
        config_.music_dance = s.GetBool("mdance", true);
    }

    void DriveRaw(int left, int right, int duration_ms) {
        esp_timer_stop(stop_timer_);
        SetMotors(left, right);
        if (duration_ms > 0) {
            esp_timer_start_once(stop_timer_, (uint64_t)duration_ms * 1000);
        }
    }

    static void SetDuty(int channel_offset, int duty) {
        auto ch = (ledc_channel_t)(LEDC_CHANNEL_2 + channel_offset);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, ch, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, ch);
    }

    static void SetOne(int first_channel, int speed) {
        speed = std::clamp(speed, -100, 100);
        int duty = std::abs(speed) * 255 / 100;
        SetDuty(first_channel, speed > 0 ? duty : 0);
        SetDuty(first_channel + 1, speed < 0 ? duty : 0);
    }

    void SetMotors(int left, int right) {
        if (left != left_ || right != right_) ESP_LOGD(TAG, "left=%d right=%d", left, right);
        left_ = left;
        right_ = right;
        Config c = GetConfig();
        int l = c.invert_left ? -left : left;
        int r = c.invert_right ? -right : right;
        if (c.swap_sides) std::swap(l, r);
        SetOne(0, l);
        SetOne(2, r);
    }

    void RegisterTools() {
        auto& mcp = McpServer::GetInstance();

        mcp.AddTool("self.car.move",
            "Di chuyen xe robot 2 banh. direction: forward (tien), backward (lui), "
            "left (quay trai), right (quay phai). speed: toc do 30-100 phan tram (0 = toc do da cai). "
            "duration_ms: thoi gian chay roi tu dung (100-5000 ms).",
            PropertyList({
                Property("direction", kPropertyTypeString),
                Property("speed", kPropertyTypeInteger, 0, 0, 100),
                Property("duration_ms", kPropertyTypeInteger, 1000, 100, 5000),
            }),
            [this](const PropertyList& p) -> ToolResult {
                std::string dir = p["direction"].value<std::string>();
                int s = p["speed"].value<int>();
                if (s < 30) s = GetConfig().speed;
                int t = p["duration_ms"].value<int>();
                if (dir == "forward")       Drive(s, s, t);
                else if (dir == "backward") Drive(-s, -s, t);
                else if (dir == "left")     Drive(-s, s, t);
                else if (dir == "right")    Drive(s, -s, t);
                else return std::unexpected("direction phai la forward/backward/left/right");
                return true;
            });

        mcp.AddTool("self.car.stop", "Dung xe robot ngay lap tuc.", PropertyList(),
            [this](const PropertyList&) -> ToolResult {
                Stop();
                return true;
            });

        mcp.AddTool("self.car.dance",
            "Xe robot nhay mot dieu ngan. name: wiggle (lac lu), spin (xoay mot vong), shuffle (tien lui).",
            PropertyList({Property("name", kPropertyTypeString)}),
            [this](const PropertyList& p) -> ToolResult {
                if (!Dance(p["name"].value<std::string>())) return std::unexpected("name: wiggle/spin/shuffle");
                return true;
            });
    }
};
