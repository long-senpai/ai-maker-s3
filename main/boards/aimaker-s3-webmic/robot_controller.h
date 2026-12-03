// Robot car parts of the AI Maker Robot build (CONFIG_AIMAKER_ROBOT):
//   two DC motors on a Mini L298N driver, PWM on every input pin
//   TOF050C (VL6180X) distance sensor looking down at the front: when it
//     stops seeing the table while the robot drives forward, the robot stops
//     and backs up (edge guard)
//   two decorative LEDs that follow the assistant's state
//
// Everything runs in one task every 20 ms. Wheel speeds ramp up and down
// (0 to full in about 200 ms) so motor start-up does not brown out the board.
#pragma once

#include <sdkconfig.h>

#if CONFIG_AIMAKER_ROBOT

#include <driver/i2c_master.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>

// Robot pins, changeable from the settings page (saved in flash, used from
// the next boot). -1 = not connected (sensor, LEDs, touch only).
struct RobotPins {
    int left1, left2, right1, right2;  // Mini L298N IN1..IN4
    int tof_sda, tof_scl;              // TOF050C (VL6180X)
    int led1, led2;
    int touch;                         // TTP223
    int battery;                       // battery + through 100k/100k divider (ADC1 pin)
    // Audio and screen, also changeable (used from the next boot)
    int mic_ws, mic_sck, mic_sd;       // INMP441
    int spk_din, spk_bclk, spk_lrc;    // MAX98357A
    int oled_sda, oled_scl;            // OLED I2C; with the color TFT: SDA (MOSI) and SCL (CLK)
    int tft_dc, tft_cs, tft_rst, tft_bl;  // color TFT only (checked only when it is selected)

    static RobotPins Defaults();
    static RobotPins Load();
    void Save() const;
    // GPIOs a module may use: not flash/PSRAM, USB, boot pins (0, 45, 46),
    // the UART log pins or the on-board RGB LED.
    static bool Usable(int gpio);
    static bool UsableAdc(int gpio) { return gpio >= 1 && gpio <= 10 && Usable(gpio); }
    // The screen setting (NVS disp/type) picks the color TFT: its 4 extra pins are in use.
    static bool TftSelected();
    // Empty when the set is valid, else a message for the user.
    std::string Check() const;
};

class RobotController {
public:
    struct Config {
        int speed = 70;             // 20..100, used by voice moves and the web pad
        bool invert_left = false;   // left wheel turns the wrong way
        bool invert_right = false;  // right wheel turns the wrong way
        bool swap_sides = false;    // left and right wheels swapped
        bool edge_guard = true;
        int edge_mm = 60;  // the table is gone when the sensor reads farther than this
        bool leds = true;
        // Time for one full turn on the spot at kTurnPower. Wheels, battery and
        // floor change it, so the web page lets the user measure it.
        int turn_ms = 2400;
        // Cu dong theo cam xuc: 0 tat, 1 khi cau tra loi co cam xuc, 2 ca lac nhe khi dang noi
        int gestures = 2;
        bool music_dance = true;   // lac lu theo nhip nhac
    };
    static constexpr int kTurnPower = 80;  // fixed so turn_ms stays valid when speed changes

    void Init(const RobotPins& pins);

    // Wheel speeds -100..100 (percent of full speed, before Config::speed).
    // Hold-to-drive from the web page: the robot stops by itself when no new
    // Drive() comes within hold_ms, so a dropped connection never leaves it
    // running.
    void Drive(int left, int right, int hold_ms);
    // Timed moves for voice. direction: forward, backward, left, right
    // (left/right turn on the spot).
    bool Move(const std::string& direction, int duration_ms, int speed);
    // name: wiggle, spin, shuffle. Returns false for an unknown name.
    bool Dance(const std::string& name);
    // Turns on the spot by about this many degrees (timed from Config::turn_ms).
    // direction: left, right.
    bool Turn(const std::string& direction, int degrees);
    void Stop();

    // Cu dong ngan theo cam xuc cua cau tra loi (mood: face::Mood). Moi dong tac co dong tac
    // nguoc lai de robot ve gan cho cu; bo qua khi dang lai/nhay, toi da 1 lan / 1,5 s.
    void Gesture(int mood);
    // Duoc xoa cam bien cham: lac lu vui ve (khong phu thuoc cai dat cu dong).
    void Pet();
    // Cam xuc hien tai cua cau tra loi (de TalkSway biet dang gian)
    void SetMood(int mood) { mood_ = mood; }
    // Do lon nhac 0..1 (~16 lan/giay): phach thi xoay nhe, luan phien trai/phai.
    void MusicBeat(float level);

    bool has_sensor() const { return tof_ != nullptr; }
    // Last reading in mm: -1 without sensor, 255 when nothing is in range
    // (no table under the sensor).
    int distance_mm() const { return distance_mm_; }
    bool moving() const { return left_now_ != 0 || right_now_ != 0; }
    // Count of edge-guard stops since boot, for the web page.
    int edge_stops() const { return edge_stops_; }

    Config GetConfig();
    void SetConfig(const Config& config);  // saved to flash

    // Called from the robot task each time the edge guard stops the robot.
    void SetEdgeCallback(std::function<void()> callback) { edge_callback_ = std::move(callback); }

private:
    struct Step {
        int left, right, ms;
        bool fixed = false;  // speeds are absolute, not scaled by Config::speed
        bool instant = false;  // bo qua tang toc tu tu (giat ngan khi gian)
    };

    static void TaskEntry(void* arg);
    void Loop();
    void PollSensor(int64_t now);
    void ApplyWheel(int index, int value);
    void UpdateLeds(int64_t now);
    void LoadConfig();
    void Plan(std::deque<Step> steps);

    bool InitSensor();
    bool TofWrite(uint16_t reg, uint8_t value);
    bool TofRead(uint16_t reg, uint8_t* value);

    RobotPins pins_{};
    std::mutex mutex_;
    Config config_;               // guarded by mutex_
    std::deque<Step> steps_;      // guarded by mutex_
    int64_t step_end_ms_ = 0;     // guarded by mutex_, 0 = current step not started
    int drive_left_ = 0, drive_right_ = 0;  // guarded by mutex_
    int64_t drive_until_ms_ = 0;            // guarded by mutex_

    std::atomic<int> left_now_{0}, right_now_{0};  // ramped speeds being output
    std::atomic<int> distance_mm_{-1};
    std::atomic<int> edge_stops_{0};
    int far_count_ = 0;
    int64_t edge_quiet_until_ms_ = 0;
    std::function<void()> edge_callback_;
    int64_t last_gesture_ms_ = 0;
    std::atomic<int> mood_{0};
    float avg_level_ = 0, prev_level_ = 0;
    int beat_dir_ = 1;
    bool TryStartGesture(int64_t min_gap_ms, std::deque<Step> steps);
    void TalkSway(int64_t now);

    i2c_master_bus_handle_t tof_bus_ = nullptr;
    i2c_master_dev_handle_t tof_ = nullptr;
    bool tof_busy_ = false;
    int64_t tof_started_ms_ = 0;
};

#endif  // CONFIG_AIMAKER_ROBOT
