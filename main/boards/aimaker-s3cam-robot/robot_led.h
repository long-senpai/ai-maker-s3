// 2 LED (moi LED 1 dien tro 330R) tren GPIO43 = chan TX cua cong COM (chip CH343).
// Board V2 khong con chan trong, nen chan nay dung chung:
//   - 20 s dau sau khi bat va 10 phut sau moi lan may tinh gui du lieu vao cong COM
//     (trang kiem-tra, lenh "diag"): chan 43 la TX -> log + hop den doc duoc nhu cu.
//   - con lai: chan 43 dieu khien LED (PWM).
// Cai dat luu NVS "led": pin 0 tu dong / 1 chi log / 2 chi LED; mode auto / on / off
// (alert = den canh bao, khong luu: khoi dong lai la het).
#pragma once

#include <driver/ledc.h>
#include <driver/uart.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>

#include "application.h"
#include "settings.h"

class RobotLed {
public:
    enum Pin { kPinAuto = 0, kPinLog = 1, kPinLed = 2 };
    enum Mode { kAuto = 0, kOn = 1, kOff = 2, kAlert = 3 };
    static constexpr gpio_num_t kGpio = GPIO_NUM_43;

    static const char* ModeName(int m) {
        static const char* n[] = {"auto", "on", "off", "alert"};
        return (m >= 0 && m <= 3) ? n[m] : "auto";
    }
    static int ModeFromName(const char* s) {
        for (int i = 0; i <= 3; i++)
            if (strcmp(s, ModeName(i)) == 0) return i;
        return -1;
    }
    static const char* PinName(int p) {
        static const char* n[] = {"auto", "log", "led"};
        return (p >= 0 && p <= 2) ? n[p] : "auto";
    }
    static int PinFromName(const char* s) {
        for (int i = 0; i <= 2; i++)
            if (strcmp(s, PinName(i)) == 0) return i;
        return -1;
    }

    void Start(std::function<bool()> music_playing) {
        music_playing_ = std::move(music_playing);
        Settings s("led");
        pin_ = std::clamp(int(s.GetInt("pin", kPinAuto)), 0, 2);
        int m = s.GetInt("mode", kAuto);
        mode_ = (m == kOn || m == kOff) ? m : kAuto;
        log_until_us_ = esp_timer_get_time() + 20 * 1000000LL;

        ledc_timer_config_t t = {};
        t.speed_mode = LEDC_LOW_SPEED_MODE;
        t.duty_resolution = LEDC_TIMER_10_BIT;
        t.timer_num = LEDC_TIMER_1;   // T1/CH6 danh cho LED (camera T3/CH7, dong co T2/CH2-5)
        t.freq_hz = 5000;
        t.clk_cfg = LEDC_AUTO_CLK;
        ledc_timer_config(&t);
        xTaskCreate([](void* a) { static_cast<RobotLed*>(a)->Loop(); }, "led", 3072, this, 2, nullptr);
    }

    // May tinh vua gui du lieu vao cong COM: giu chan 43 la TX them 10 phut de doc log / hop den
    void OnSerialActivity() {
        log_until_us_ = esp_timer_get_time() + 10 * 60 * 1000000LL;
        if (pin_ != kPinLed && on_led_) ToLog();   // doi ngay, truoc khi in tra loi "diag"
    }

    void SetMusicLevel(float level) { music_level_ = level; }

    int mode() const { return mode_; }
    int pin() const { return pin_; }
    bool on_led() const { return on_led_; }

    void SetMode(int m) {
        mode_ = m;
        if (m != kAlert) Settings("led", true).SetInt("mode", m);
    }
    void SetPin(int p) {
        pin_ = p;
        Settings("led", true).SetInt("pin", p);
    }

private:
    std::function<bool()> music_playing_;
    std::atomic<int> pin_{kPinAuto};
    std::atomic<int> mode_{kAuto};
    std::atomic<int64_t> log_until_us_{0};
    std::atomic<float> music_level_{0};
    std::atomic<bool> on_led_{false};
    std::mutex sw_mutex_;
    float beat_ = 0;

    void ToLed() {
        std::lock_guard<std::mutex> lk(sw_mutex_);
        if (on_led_) return;
        uart_wait_tx_idle_polling(UART_NUM_0);   // in not dong log dang do
        ledc_channel_config_t c = {};
        c.gpio_num = kGpio;
        c.speed_mode = LEDC_LOW_SPEED_MODE;
        c.channel = LEDC_CHANNEL_6;
        c.timer_sel = LEDC_TIMER_1;
        c.duty = 0;
        ledc_channel_config(&c);
        on_led_ = true;
    }
    void ToLog() {
        std::lock_guard<std::mutex> lk(sw_mutex_);
        if (!on_led_) return;
        ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, 1);   // TX nghi o muc cao
        uart_set_pin(UART_NUM_0, kGpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        on_led_ = false;
        ESP_LOGI("RobotLed", "GPIO43 -> log (cong COM)");
    }

    float Brightness(int64_t now_us) {
        const int64_t ms = now_us / 1000;
        switch (int(mode_)) {
            case kOn: return 1;
            case kOff: return 0;
            case kAlert: {   // canh bao: nhay doi nhanh lap lai
                int p = ms % 600;
                return (p < 80 || (p >= 160 && p < 240)) ? 1 : 0;
            }
            default: break;
        }
        // Tu dong theo trang thai robot
        auto state = Application::GetInstance().GetDeviceState();
        switch (state) {
            case kDeviceStateListening: return 1;
            case kDeviceStateSpeaking: return 0.35f + 0.65f * std::fabs(std::sin(ms * 0.00628f));   // 2 lan/giay
            case kDeviceStateConnecting:
            case kDeviceStateActivating:
            case kDeviceStateStarting:
            case kDeviceStateUpgrading: return (ms % 1000) < 500 ? 0.8f : 0;
            case kDeviceStateWifiConfiguring: return (ms % 400) < 200 ? 0.8f : 0;
            default: break;
        }
        if (music_playing_ && music_playing_()) {   // nhay theo nhac: len nhanh, tat dan
            float l = std::clamp(music_level_.load() * 1.6f, 0.0f, 1.0f);
            beat_ = l > beat_ ? l : beat_ * 0.85f;
            return beat_;
        }
        // Cho: cu 3 giay nhay nhe mot lan
        int p = ms % 3000;
        return p < 400 ? std::sin(3.14159f * p / 400.0f) : 0;
    }

    void Loop() {
        for (;;) {
            const int64_t now = esp_timer_get_time();
            const bool want_led = pin_ == kPinLed || (pin_ == kPinAuto && now > log_until_us_);
            if (want_led && !on_led_) {
                ESP_LOGI("RobotLed", "GPIO43 -> LED (log tat; gui lenh bat ky vao cong COM de mo lai 10 phut)");
                ToLed();
            } else if (!want_led && on_led_) {
                ToLog();
            }
            if (on_led_) {
                float b = std::clamp(Brightness(now), 0.0f, 1.0f);
                ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, uint32_t(b * b * 1023));   // gamma cho mat nguoi
                ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
};
