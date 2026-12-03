#pragma once
// TOF050C (VL6180X, I2C 0x29): do khoang cach 0-255 mm.
// Che do bao ve (NVS "tof"/"mode", chinh tren trang web):
//   1 = vat can: cam bien nhin thang, xe dang tien ma vat < obstacle_mm thi dung
//   2 = mep ban: cam bien chuc xuong o mui xe, khong thay mat ban (> edge_mm) thi dung + lui
//   0 = tat, chi do khoang cach
// Driver lay tu robot aimaker (robot_controller.cc).

#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <algorithm>
#include <atomic>

#include "car_motor.h"
#include "mcp_server.h"
#include "settings.h"

class CarTof {
public:
    struct Config {
        int mode = TOF_GUARD_MODE;
        int obstacle_mm = TOF_OBSTACLE_MM;
        int edge_mm = TOF_EDGE_MM;
    };

    // bus == nullptr: khong co cam bien (van tra ve trang thai cho trang web)
    CarTof(i2c_master_bus_handle_t bus, CarMotor* motor) : motor_(motor) {
        Settings s("tof", false);
        config_.mode = std::clamp<int>(s.GetInt("mode", config_.mode), 0, 2);
        config_.obstacle_mm = std::clamp<int>(s.GetInt("obst", config_.obstacle_mm), 30, 250);
        config_.edge_mm = std::clamp<int>(s.GetInt("edge", config_.edge_mm), 20, 200);

        if (bus == nullptr || !Init(bus)) {
            ESP_LOGW(kTag, "TOF050C (VL6180X) not found at 0x29 - guard off");
            return;
        }
        present_ = true;
        ESP_LOGI(kTag, "TOF050C ready, guard mode %d", config_.mode);
        xTaskCreate([](void* arg) { static_cast<CarTof*>(arg)->Loop(); }, "car_tof", 3072, this, 5,
                    nullptr);

        McpServer::GetInstance().AddTool("self.car.get_distance",
            "Doc khoang cach (mm) cam bien TOF o mui xe robot. 255 = khong co gi trong tam do.",
            PropertyList(),
            [this](const PropertyList&) -> ToolResult { return distance_mm_.load(); });
    }

    bool present() const { return present_; }
    int distance_mm() const { return distance_mm_; }
    int guard_stops() const { return stops_; }
    Config GetConfig() const { return config_; }
    void SetConfig(Config c) {
        c.mode = std::clamp(c.mode, 0, 2);
        c.obstacle_mm = std::clamp(c.obstacle_mm, 30, 250);
        c.edge_mm = std::clamp(c.edge_mm, 20, 200);
        config_ = c;
        Settings s("tof", true);
        s.SetInt("mode", c.mode);
        s.SetInt("obst", c.obstacle_mm);
        s.SetInt("edge", c.edge_mm);
    }

private:
    static constexpr const char* kTag = "CarTof";
    static constexpr uint8_t kAddr = 0x29;
    i2c_master_dev_handle_t dev_ = nullptr;
    CarMotor* motor_;
    bool present_ = false;
    Config config_;   // int fields, read/written whole by one task each: good enough here
    std::atomic<int> distance_mm_{255};
    std::atomic<int> stops_{0};

    bool Write(uint16_t reg, uint8_t v) {
        uint8_t b[3] = {uint8_t(reg >> 8), uint8_t(reg & 0xFF), v};
        return i2c_master_transmit(dev_, b, 3, 20) == ESP_OK;
    }
    bool Read(uint16_t reg, uint8_t* v) {
        uint8_t a[2] = {uint8_t(reg >> 8), uint8_t(reg & 0xFF)};
        return i2c_master_transmit_receive(dev_, a, 2, v, 1, 20) == ESP_OK;
    }

    bool Init(i2c_master_bus_handle_t bus) {
        if (i2c_master_probe(bus, kAddr, 50) != ESP_OK) return false;
        i2c_device_config_t cfg = {};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = kAddr;
        cfg.scl_speed_hz = 100 * 1000;
        if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) return false;
        uint8_t model = 0;
        if (!Read(0x000, &model) || model != 0xB4) {
            ESP_LOGW(kTag, "unexpected model id 0x%02X", model);
            return false;
        }
        uint8_t fresh = 0;
        Read(0x016, &fresh);
        if (fresh == 1) {
            // ST AN4545 private + public registers (30 ms max convergence)
            static const struct { uint16_t reg; uint8_t v; } kTuning[] = {
                {0x0207, 0x01}, {0x0208, 0x01}, {0x0096, 0x00}, {0x0097, 0xFD}, {0x00E3, 0x01},
                {0x00E4, 0x03}, {0x00E5, 0x02}, {0x00E6, 0x01}, {0x00E7, 0x03}, {0x00F5, 0x02},
                {0x00D9, 0x05}, {0x00DB, 0xCE}, {0x00DC, 0x03}, {0x00DD, 0xF8}, {0x009F, 0x00},
                {0x00A3, 0x3C}, {0x00B7, 0x00}, {0x00BB, 0x3C}, {0x00B2, 0x09}, {0x00CA, 0x09},
                {0x0198, 0x01}, {0x01B0, 0x17}, {0x01AD, 0x00}, {0x00FF, 0x05}, {0x0100, 0x05},
                {0x0199, 0x05}, {0x01A6, 0x1B}, {0x01AC, 0x3E}, {0x01A7, 0x1F}, {0x0030, 0x00},
                {0x0011, 0x10}, {0x010A, 0x30}, {0x003F, 0x46}, {0x0031, 0xFF}, {0x0040, 0x00},
                {0x0041, 0x63}, {0x002E, 0x01}, {0x001B, 0x09}, {0x003E, 0x31}, {0x0014, 0x24},
                {0x001C, 0x1E}, {0x02A3, 0x00}, {0x0016, 0x00},
            };
            for (const auto& t : kTuning) {
                if (!Write(t.reg, t.v)) return false;
            }
        }
        return true;
    }

    // Mot lan do single-shot (~10-30 ms). Tra ve mm, 255 = khong co vat / loi, -1 = khong doc duoc
    int Measure() {
        if (!Write(0x018, 0x01)) return -1;  // SYSRANGE__START
        for (int i = 0; i < 20; i++) {
            vTaskDelay(pdMS_TO_TICKS(5));
            uint8_t st = 0;
            if (Read(0x04F, &st) && (st & 0x07) == 0x04) {
                uint8_t range = 255, err = 0;
                Read(0x062, &range);
                Read(0x04D, &err);
                Write(0x015, 0x07);  // clear interrupts
                return (err >> 4) != 0 ? 255 : range;
            }
        }
        Write(0x015, 0x07);
        return -1;
    }

    void Loop() {
        int hits = 0;
        while (true) {
            int d = Measure();
            if (d >= 0) distance_mm_ = d;
            Config c = config_;
            bool danger = false;
            if (c.mode == 1) danger = d >= 0 && d < c.obstacle_mm;
            if (c.mode == 2) danger = d >= 0 && d > c.edge_mm;
            hits = (danger && motor_->IsMovingForward()) ? hits + 1 : 0;
            if (hits >= 2) {  // 2 lan lien tiep de tranh nhieu
                ESP_LOGW(kTag, "guard stop at %d mm (mode %d)", d, c.mode);
                stops_++;
                motor_->EmergencyStop();
                if (c.mode == 2) motor_->Drive(-60, -60, 300);  // lui ra khoi mep ban
                hits = 0;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
};
