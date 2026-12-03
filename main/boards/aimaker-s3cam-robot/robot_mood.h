// Tam trang robot (kieu thu ao), hien o man "Bang tin" va cho AI biet qua cong cu self.robot.get_mood.
//  - Vui ve (0..100): tang khi tro chuyen, cham dau, bat nhac, lai xe; giam 5/gio khi bi bo quen > 30 phut
//  - Nang luong (0..100): giam dan ban ngay (va khi noi nhieu), hoi day khi ngu dem 22h-6h
//  - Than thiet (cap 1..7): theo so ngay co choi voi robot, chi tang
// Khong bao gio "chet"/phat: thap nhat la buon. Dem khong giam vui. Luu NVS "mood" 10 phut/lan.
#pragma once

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>

#include "application.h"
#include "settings.h"

class RobotMood {
public:
    enum Kind { kHappy = 0, kOk, kSad, kSleepy };

    static RobotMood& Get() {
        static RobotMood m;
        return m;
    }

    void Start(std::function<bool()> music_playing) {
        if (started_) return;
        started_ = true;
        music_playing_ = std::move(music_playing);
        Settings s("mood");
        happy_ = std::clamp(int(s.GetInt("happy", 70)), 0, 100);
        energy_ = std::clamp(int(s.GetInt("energy", 80)), 0, 100);
        days_ = std::max(0, int(s.GetInt("days", 0)));
        last_day_ = s.GetInt("lastday", 0);
        saved_at_ = s.GetInt("at", 0);
        // Stack PHAI o RAM trong: task nay ghi NVS (flash), ghi flash tu task co stack PSRAM la panic
        // (assert esp_task_stack_is_sane_cache_disabled)
        xTaskCreate([](void* a) { static_cast<RobotMood*>(a)->Loop(); }, "mood", 4096, this, 1, nullptr);
    }

    // Tuong tac ngoai hoi thoai (cham dau, lai xe...): cong diem vui
    void Poke(float amount) {
        std::lock_guard<std::mutex> lk(mu_);
        Interact(amount);
    }

    Kind kind() {
        std::lock_guard<std::mutex> lk(mu_);
        return KindLocked();
    }
    int happy() const { return int(happy_ + 0.5f); }
    int energy() const { return int(energy_ + 0.5f); }
    int days() const { return days_; }
    int level() const {
        static const int kNeed[] = {0, 3, 7, 14, 30, 60, 100};
        int l = 1;
        for (int i = 1; i < 7; i++)
            if (days_ >= kNeed[i]) l = i + 1;
        return l;
    }
    // Thanh tren man: muc vui (buon ngu thi hien nang luong)
    int bar_pct() { return kind() == kSleepy ? energy() : happy(); }

    static const char* KindText(int k) {
        static const char* t[] = {"vui vẻ", "bình yên", "nhớ bạn", "buồn ngủ"};
        return t[std::clamp(k, 0, 3)];
    }
    static const char* LevelName(int l) {
        static const char* n[] = {"Mới quen", "Quen biết", "Bạn bè", "Bạn tốt", "Bạn thân", "Tri kỷ", "Gia đình"};
        return n[std::clamp(l, 1, 7) - 1];
    }

    std::string Json() {
        std::lock_guard<std::mutex> lk(mu_);
        char b[256];
        const int l = level();
        snprintf(b, sizeof(b),
                 "{\"mood\":\"%s\",\"happy\":%d,\"energy\":%d,\"level\":%d,\"level_name\":\"%s\",\"days_played\":%d,"
                 "\"minutes_since_last_chat\":%d}",
                 KindText(KindLocked()), int(happy_ + 0.5f), int(energy_ + 0.5f), l, LevelName(l), days_,
                 last_interact_us_ ? int((esp_timer_get_time() - last_interact_us_) / 60000000LL) : -1);
        return b;
    }

    void Reset() {
        std::lock_guard<std::mutex> lk(mu_);
        happy_ = 70;
        energy_ = 80;
        days_ = 0;
        last_day_ = 0;
        dirty_ = true;
        Save();
    }

private:
    std::function<bool()> music_playing_;
    std::mutex mu_;
    bool started_ = false;
    float happy_ = 70, energy_ = 80;
    int days_ = 0;
    int32_t last_day_ = 0;      // yyyymmdd lan choi gan nhat
    int32_t saved_at_ = 0;      // epoch luc luu
    int64_t last_interact_us_ = 0;
    int64_t last_save_us_ = 0;
    bool dirty_ = false;
    bool caught_up_ = false;

    static bool LocalNow(struct tm* t) {
        time_t now = time(nullptr);
        if (now < 1700000000) return false;
        localtime_r(&now, t);
        return true;
    }
    static bool Night(const struct tm& t) { return t.tm_hour >= 22 || t.tm_hour < 6; }

    Kind KindLocked() {
        struct tm t;
        const bool night = LocalNow(&t) && Night(t);
        const bool recent = last_interact_us_ && esp_timer_get_time() - last_interact_us_ < 5 * 60 * 1000000LL;
        if ((night && !recent) || energy_ < 25) return kSleepy;
        if (happy_ >= 65) return kHappy;
        if (happy_ >= 35) return kOk;
        return kSad;
    }

    void Interact(float amount) {
        happy_ = std::min(100.0f, happy_ + amount);
        last_interact_us_ = esp_timer_get_time();
        dirty_ = true;
        struct tm t;
        if (LocalNow(&t)) {
            int32_t today = (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
            if (today != last_day_) {
                last_day_ = today;
                days_++;
                ESP_LOGI("Mood", "ngay choi thu %d (cap %d)", days_, level());
                Save();
            }
        }
    }

    void Save() {
        Settings s("mood", true);
        s.SetInt("happy", int(happy_ + 0.5f));
        s.SetInt("energy", int(energy_ + 0.5f));
        s.SetInt("days", days_);
        s.SetInt("lastday", last_day_);
        time_t now = time(nullptr);
        if (now > 1700000000) s.SetInt("at", int32_t(now));
        dirty_ = false;
        last_save_us_ = esp_timer_get_time();
    }

    // Thay doi trong 'sec' giay (ca luc robot tat: bu lai mot lan khi co gio)
    void Decay(float sec, bool night, bool idle_long) {
        const float h = sec / 3600.0f;
        if (night) {
            energy_ = std::min(100.0f, energy_ + 25 * h);
        } else {
            energy_ = std::max(5.0f, energy_ - 3 * h);
            if (idle_long) happy_ = std::max(10.0f, happy_ - 5 * h);
        }
    }

    void Loop() {
        auto& app = Application::GetInstance();
        DeviceState prev = app.GetDeviceState();
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            std::lock_guard<std::mutex> lk(mu_);
            struct tm t;
            const bool clock = LocalNow(&t);
            const bool night = clock && Night(t);
            if (clock && !caught_up_) {   // bu thoi gian robot tat (toi da 3 ngay), coi nhu ban ngay
                caught_up_ = true;
                time_t now = time(nullptr);
                if (saved_at_ > 1700000000 && now > saved_at_) {
                    float sec = std::min<float>(float(now - saved_at_), 3 * 86400.0f);
                    happy_ = std::max(10.0f, happy_ - 5 * sec / 3600.0f * 0.6f);   // ~40% la ban dem
                    energy_ = std::min(100.0f, energy_ + 10 * sec / 3600.0f);
                    dirty_ = true;
                }
            }
            DeviceState st = app.GetDeviceState();
            if (st == kDeviceStateListening && prev != kDeviceStateListening) Interact(6);   // moi luot noi
            if (st == kDeviceStateSpeaking) energy_ = std::max(5.0f, energy_ - 0.01f);
            if (music_playing_ && music_playing_()) {
                happy_ = std::min(100.0f, happy_ + 0.02f);   // ~1.2 diem/phut
                last_interact_us_ = esp_timer_get_time();
            }
            prev = st;
            const bool idle_long = !last_interact_us_ || esp_timer_get_time() - last_interact_us_ > 30 * 60 * 1000000LL;
            Decay(1, night, idle_long);
            if (dirty_ && esp_timer_get_time() - last_save_us_ > 10 * 60 * 1000000LL) Save();
            // luu ca khi chi so troi it (khong danh dau dirty_ moi giay): 1 gio/lan
            if (esp_timer_get_time() - last_save_us_ > 60 * 60 * 1000000LL) Save();
        }
    }
};
