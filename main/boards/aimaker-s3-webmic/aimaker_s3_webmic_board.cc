#include "wifi_board.h"
#include "wifi_manager.h"
#include "codecs/no_audio_codec.h"
#include "display/oled_display.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "led/single_led.h"
#include "adc_battery_monitor.h"
#include "assets/lang_config.h"
#include "web_mic_codec.h"
#include "web_mic_server.h"
#include "face_ui.h"
#include "face_display.h"
#include "tft_face.h"   // man mau TFT 1.8" / 1.44" (chon luc khoi dong)
#include "backlight.h"
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include "music_player.h"
#include "radio_client.h"
#include "system_info.h"
#include "aimaker_diag.h"
#include "robot_controller.h"

#include <cJSON.h>
#include <mbedtls/base64.h>
#include "settings.h"
#include <algorithm>
#include <atomic>
#include <esp_timer.h>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_netif.h>
#include <mdns.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>

#include <esp_lcd_panel_sh1106.h>   // SH1106 / SSD1306 chon luc khoi dong
#if CONFIG_AIMAKER_LESSONS
#include "cyd_link.h"
#include "lesson_engine.h"
#endif

#define TAG "AiMakerS3WebMicBoard"


class AiMakerS3WebMicBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t display_i2c_bus_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;
    FaceUi* face_display_ = nullptr;  // same object as display_ when the OLED works
    uint16_t display_addr_ = 0x3C;
    bool oled_found_ = false;       // co man OLED tra loi tren I2C (41/42)
    bool tft_active_ = false;       // dang dung man mau TFT
    TftFace* tft_rot_ = nullptr;   // man 1.44" xoay duoc
    std::string display_kind_ = "none";   // man dang chay: sh1106 / ssd1306 / tft
    // Robot name on the web page and its network name <hostname_>.local,
    // both set from the settings page.
    std::string name_;
    std::string hostname_;
    // Conversation for the Chat tab: what the robot heard and its replies.
    struct ChatLine {
        bool user;
        std::string text;
    };
    std::mutex chat_mutex_;
    std::deque<ChatLine> chat_;   // guarded by chat_mutex_, last kChatLines
    uint32_t chat_ver_ = 0;       // guarded by chat_mutex_, bumped on every change
    static constexpr size_t kChatLines = 40;
    bool mdns_started_ = false;
    MusicPlayer music_;
    bool touch_stopped_music_ = false;
    std::atomic<bool> touch_pending_{false};    // robot ranh: cho xem la xoa (ngan) hay giu de noi
    std::atomic<bool> touch_listening_{false};
    esp_timer_handle_t touch_hold_timer_ = nullptr;
    int pet_count_ = 0;
    static constexpr int kTouchHoldMs = 600;    // giu lau hon = noi chuyen
#if CONFIG_AIMAKER_ROBOT
    // Every pin, including mic, amp and OLED, comes from the settings page
    // (read once at boot; must stay above the members that use it).
    RobotPins hw_ = RobotPins::Load();
#define HW_PIN(field, fixed) static_cast<gpio_num_t>(hw_.field)
#else
#define HW_PIN(field, fixed) (fixed)
#endif
    Button boot_button_;
    Button touch_button_;
    WebMicCodec audio_codec_;
    WebMicServer web_mic_server_;
#if CONFIG_AIMAKER_ROBOT
    RobotController robot_;
    AdcBatteryMonitor* battery_ = nullptr;  // only when a battery pin is set
#endif
#if CONFIG_AIMAKER_LESSONS
    CydLink cyd_;
    LessonEngine lessons_;
#endif

    void InitializeDisplayI2c() {
        i2c_master_bus_config_t bus_config = {
            .i2c_port = (i2c_port_t)0,
            .sda_io_num = HW_PIN(oled_sda, DISPLAY_SDA_PIN),
            .scl_io_num = HW_PIN(oled_scl, DISPLAY_SCL_PIN),
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &display_i2c_bus_));
        ScanI2c();
    }

    // Logs every device that answers on the display bus. 1.3" OLED modules
    // answer at 0x3C or 0x3D; use whichever responds.
    void ScanI2c() {
        int found = 0;
        for (uint16_t addr = 0x08; addr < 0x78; addr++) {
            if (i2c_master_probe(display_i2c_bus_, addr, 50) == ESP_OK) {
                ESP_LOGI(TAG, "I2C device found at 0x%02X (SDA=GPIO%d, SCL=GPIO%d)", addr, (int)HW_PIN(oled_sda, DISPLAY_SDA_PIN),
                         (int)HW_PIN(oled_scl, DISPLAY_SCL_PIN));
                if (found == 0 && (addr == 0x3C || addr == 0x3D)) {
                    display_addr_ = addr;
                    oled_found_ = true;
                }
                found++;
            }
        }
        if (found == 0) {
            ESP_LOGW(TAG, "No I2C device answered on SDA=GPIO%d, SCL=GPIO%d: check OLED wiring and power",
                     (int)HW_PIN(oled_sda, DISPLAY_SDA_PIN), (int)HW_PIN(oled_scl, DISPLAY_SCL_PIN));
        }
    }

    // SH1106 doc lai duoc RAM man qua I2C, SSD1306 thi khong: ghi mau A5 5A 3C vao trang 0 roi doc lai.
    bool DetectSh1106() {
        i2c_master_dev_handle_t dev = nullptr;
        i2c_device_config_t cfg = {};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = display_addr_;
        cfg.scl_speed_hz = 100 * 1000;
        if (i2c_master_bus_add_device(display_i2c_bus_, &cfg, &dev) != ESP_OK) return true;
        const uint8_t set_pos[] = {0x00, 0xB0, 0x02, 0x10};    // trang 0, cot 2 (SH1106 lech 2 cot)
        const uint8_t pattern[] = {0x40, 0xA5, 0x5A, 0x3C};
        const uint8_t rd[] = {0x40};
        uint8_t got[6] = {};
        bool ok = i2c_master_transmit(dev, set_pos, sizeof(set_pos), 50) == ESP_OK &&
                  i2c_master_transmit(dev, pattern, sizeof(pattern), 50) == ESP_OK &&
                  i2c_master_transmit(dev, set_pos, sizeof(set_pos), 50) == ESP_OK &&
                  i2c_master_transmit_receive(dev, rd, 1, got, sizeof(got), 50) == ESP_OK;
        i2c_master_bus_rm_device(dev);
        bool sh1106 = false;
        for (int i = 0; ok && i + 2 < (int)sizeof(got); i++)
            if (got[i] == 0xA5 && got[i + 1] == 0x5A && got[i + 2] == 0x3C) sh1106 = true;
        ESP_LOGI(TAG, "OLED probe%s: %02X %02X %02X %02X %02X %02X -> %s", ok ? "" : " (read failed)", got[0], got[1],
                 got[2], got[3], got[4], got[5], sh1106 ? "SH1106" : "SSD1306");
        return sh1106;
    }

    void InitializeSsd1306Display(bool sh1106) {
        // SSD1306 config
        esp_lcd_panel_io_i2c_config_t io_config = {
            .dev_addr = display_addr_,
            .scl_speed_hz = 100 * 1000,  // breadboard wires: 400 kHz is unreliable
            .control_phase_bytes = 1,
            .dc_bit_offset = 6,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .on_color_trans_done = nullptr,
            .user_ctx = nullptr,
            .flags = {
                .dc_low_on_data = 0,
                .disable_control_phase = 0,
            },
        };

        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(display_i2c_bus_, &io_config, &panel_io_));

        ESP_LOGI(TAG, "Install SSD1306 driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.bits_per_pixel = 1;

        esp_lcd_panel_ssd1306_config_t ssd1306_config = {
            .height = static_cast<uint8_t>(DISPLAY_HEIGHT),
        };
        panel_config.vendor_config = &ssd1306_config;

        if (sh1106) {
            ESP_ERROR_CHECK(esp_lcd_new_panel_sh1106(panel_io_, &panel_config, &panel_));
        } else {
            ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(panel_io_, &panel_config, &panel_));
        }
        display_kind_ = sh1106 ? "sh1106" : "ssd1306";
        ESP_LOGI(TAG, "SSD1306 driver installed");

        // Reset the display
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize display");
            display_ = new NoDisplay();
            return;
        }
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, false));

        // Set the display to on
        ESP_LOGI(TAG, "Turning display on");
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        auto* fd = new FaceDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        face_display_ = fd;
        display_ = fd;
    }

    // Man mau TFT 1.8" ST7735 tren SPI. Kit: GPIO 9-14. Robot: SDA/SCL = chan OLED (41/42),
    // DC/CS/RES/BLK tu trang Cai dat (mac dinh 40/39/21/47).
    // type: "tft" (1.8" ST7735 160x128), "tft144" (1.44" ST7735 128x128), "tft240" (1.3" IPS ST7789 240x240)
    void InitializeTft(const std::string& type) {
        const bool small144 = type == "tft144";
        const bool ips240 = type == "tft240";
        spi_bus_config_t bus = {};
        bus.mosi_io_num = HW_PIN(oled_sda, TFT_MOSI_PIN);
        bus.miso_io_num = GPIO_NUM_NC;
        bus.sclk_io_num = HW_PIN(oled_scl, TFT_CLK_PIN);
        bus.quadwp_io_num = GPIO_NUM_NC;
        bus.quadhd_io_num = GPIO_NUM_NC;
        bus.max_transfer_sz = TFT240_SIZE * TFT240_SIZE * sizeof(uint16_t);   // du cho moi loai man
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO));
        esp_lcd_panel_io_handle_t io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        esp_lcd_panel_io_spi_config_t io_cfg = {};
        io_cfg.cs_gpio_num = HW_PIN(tft_cs, TFT_CS_PIN);
        io_cfg.dc_gpio_num = HW_PIN(tft_dc, TFT_DC_PIN);
        io_cfg.spi_mode = ips240 ? 3 : 0;   // man 240x240 thuong khong co chan CS: can SPI mode 3
        io_cfg.pclk_hz = 40 * 1000 * 1000;
        io_cfg.trans_queue_depth = 10;
        io_cfg.lcd_cmd_bits = 8;
        io_cfg.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_cfg, &io));
        esp_lcd_panel_dev_config_t pc = {};
        pc.reset_gpio_num = HW_PIN(tft_rst, TFT_RST_PIN);
        pc.rgb_ele_order = small144 ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB;   // ST7789 IPS: RGB
        pc.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &pc, &panel));
        // Bat cong tac: nguon pin + mach tang ap len cham, chip man chua san sang khi ESP gui lenh -> man
        // trang, an reset moi len. Cho nguon on dinh, reset 2 lan, moi lan cho 150 ms (ST7735 can 120 ms).
        {
            const esp_reset_reason_t rr = esp_reset_reason();
            if (rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT) vTaskDelay(pdMS_TO_TICKS(300));
        }
        for (int i = 0; i < 2; i++) {
            esp_lcd_panel_reset(panel);
            vTaskDelay(pdMS_TO_TICKS(150));
        }
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, ips240 ? TFT240_INVERT : false);   // IPS: dao mau moi dung
        const bool square = small144 || ips240;
        const bool mx = square ? false : TFT_MIRROR_X, my = square ? false : TFT_MIRROR_Y;
        const bool sw = square ? false : TFT_SWAP_XY;
        esp_lcd_panel_swap_xy(panel, sw);
        esp_lcd_panel_mirror(panel, mx, my);
        {   // mat sang tren nen den: luon theme toi
            Settings st("display", true);
            if (st.GetString("theme", "") != "dark") st.SetString("theme", "dark");
        }
        tft_active_ = true;
        display_kind_ = ips240 ? "tft240" : small144 ? "tft144" : "tft";
        const int w = ips240 ? TFT240_SIZE : small144 ? TFT144_SIZE : TFT_WIDTH;
        const int h = ips240 ? TFT240_SIZE : small144 ? TFT144_SIZE : TFT_HEIGHT;
        auto* tf = new TftFace(io, panel, w, h, 0, 0, mx, my, sw);
        if (small144) {   // man vuong: xoay 4 huong tren trang web, do lech tu theo huong
            static const int kGaps[4][2] = TFT144_GAPS;
            tf->EnableRotation(kGaps, Settings("disp").GetInt("rot", TFT144_ROT));
            tft_rot_ = tf;
        } else if (ips240) {   // RAM ST7789 240x320: lat theo truc 320 thi lech 80
            static const int kGaps[4][2] = TFT240_GAPS;
            tf->EnableRotation(kGaps, Settings("disp").GetInt("rot240", TFT240_ROT));
            tft_rot_ = tf;
        }
        face_display_ = tf;
        display_ = tf;
        GetBacklight()->RestoreBrightness();
    }

public:
    virtual Backlight* GetBacklight() override {
        if (!tft_active_) return nullptr;   // OLED: do sang chinh bang lenh cua man
        const gpio_num_t bl = HW_PIN(tft_bl, TFT_BL_PIN);
        if (bl == GPIO_NUM_NC) return nullptr;   // robot: BLK noi thang 3V3
        static PwmBacklight backlight(bl, false);
        return &backlight;
    }
private:

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        boot_button_.OnLongPress([this]() {
            AnnounceWebMicAddress(true);
        });
#if CONFIG_AIMAKER_ROBOT
        // Bam BOOT 5 lan lien tiep: tra moi chan (ca mic, loa, man) ve mac dinh roi khoi dong lai.
        // Dung khi doi chan sai lam mat tieng / mat man.
        boot_button_.OnMultipleClick([this]() {
            ESP_LOGW(TAG, "BOOT x5: pins back to defaults, restarting");
            robot_.Stop();
            RobotPins::Defaults().Save();
            if (display_ != nullptr) display_->ShowNotification("Đã về chân mặc định", 3000);
            RestartSoon();
        }, 5);
#endif
        // A touch while music plays only stops the song.
        // Robot ranh: cham/xoa ngan = robot lac lu, mat cuoi; giu > kTouchHoldMs = giu de noi.
        esp_timer_create_args_t hold_args = {};
        hold_args.callback = [](void* arg) {
            auto* self = static_cast<AiMakerS3WebMicBoard*>(arg);
            if (!self->touch_pending_.exchange(false)) return;
            self->touch_listening_ = true;
            Application::GetInstance().StartListening();
        };
        hold_args.arg = this;
        hold_args.name = "touch_hold";
        esp_timer_create(&hold_args, &touch_hold_timer_);
        touch_button_.OnPressDown([this]() {
            if (face_display_ != nullptr) face_display_->HideQr();
            touch_stopped_music_ = music_.playing();
            if (touch_stopped_music_) {
                music_.Stop();
                return;
            }
#if CONFIG_AIMAKER_ROBOT
            if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle && touch_hold_timer_ != nullptr) {
                touch_pending_ = true;
                esp_timer_stop(touch_hold_timer_);
                esp_timer_start_once(touch_hold_timer_, kTouchHoldMs * 1000);
                return;
            }
#endif
            touch_listening_ = true;
            Application::GetInstance().StartListening();
        });
        touch_button_.OnPressUp([this]() {
            if (touch_stopped_music_) {
                touch_stopped_music_ = false;
                return;
            }
            if (touch_pending_.exchange(false)) {
                esp_timer_stop(touch_hold_timer_);
                OnPetted();
                return;
            }
            if (touch_listening_.exchange(false)) Application::GetInstance().StopListening();
        });
    }

    // Duoc xoa dau: mat cuoi tit (thinh thoang tim), robot lac lu.
    void OnPetted() {
#if CONFIG_AIMAKER_ROBOT
        pet_count_++;
        face::Mood mood = (pet_count_ % 3 == 0) ? face::Mood::Love : face::Mood::Laughing;
        ESP_LOGI(TAG, "Petted (%d)", pet_count_);
        if (face_display_ != nullptr) face_display_->PreviewMood(mood, false, 3000);
        robot_.Pet();
#endif
    }

    std::string GetStationIp() {
        esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip_info = {};
        if (netif == nullptr || esp_netif_get_ip_info(netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
            return "";
        }
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ip_info.ip));
        return ip;
    }

    // QR code for the board's settings page (same WiFi as the phone).
    bool ShowSettingsQr(const std::string& ip) {
        if (face_display_ == nullptr || ip.empty()) return false;
        face_display_->ShowQr("http://" + ip, "", 15000);
        return true;
    }

    // Logs the page address; with info_page (long press BOOT) also shows
    // its QR code.
    void AnnounceWebMicAddress(bool info_page = false) {
        std::string ip = GetStationIp();
        if (ip.empty()) {
            ESP_LOGW(TAG, "No IP address yet");
            return;
        }
        ESP_LOGI(TAG, "Settings page: http://%s (microphone: https://%s or https://%s.local)", ip.c_str(),
                 ip.c_str(), hostname_.c_str());
        if (info_page) {
            Application::GetInstance().Schedule([this, ip]() { ShowSettingsQr(ip); });
        }
    }

    // Advertises the board as <hostname_>.local so the phone can open a
    // fixed address instead of an IP that the router may change.
    void StartMdns() {
        if (mdns_started_) {
            return;
        }
        if (mdns_init() != ESP_OK) {
            ESP_LOGE(TAG, "mDNS init failed");
            return;
        }
        mdns_hostname_set(hostname_.c_str());
        mdns_instance_name_set(name_.c_str());
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
        mdns_service_add(nullptr, "_https", "_tcp", 443, nullptr, 0);
        mdns_started_ = true;
        ESP_LOGI(TAG, "mDNS hostname: %s.local", hostname_.c_str());
    }

    static cJSON* FaceConfigJson(const FaceUi::Config& c) {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "face");
        cJSON_AddStringToObject(j, "style", face::StyleName(c.style));
        cJSON_AddBoolToObject(j, "status", c.status_line);
        cJSON_AddBoolToObject(j, "subtitle", c.subtitle);
        cJSON_AddBoolToObject(j, "clock", c.clock);
        cJSON_AddNumberToObject(j, "clock_after", c.clock_after_s);
        cJSON_AddNumberToObject(j, "bright", c.brightness);
        cJSON_AddBoolToObject(j, "talk_anim", c.talk_anim);
        cJSON_AddBoolToObject(j, "flip", c.flip);
        cJSON_AddBoolToObject(j, "outline", c.outline);
        cJSON_AddBoolToObject(j, "invert", c.invert);
        cJSON_AddBoolToObject(j, "indicators", c.indicators);
        static const char* kModes[] = {"mood", "fixed", "rainbow"};
        cJSON_AddStringToObject(j, "cmode", kModes[std::clamp(c.color_mode, 0, 2)]);
        char rgb[8];
        snprintf(rgb, sizeof(rgb), "#%06lX", (unsigned long)(c.rgb & 0xFFFFFF));
        cJSON_AddStringToObject(j, "rgb", rgb);
        cJSON_AddStringToObject(j, "version", PRODUCT_VERSION);
        return j;
    }

    static std::string PrintAndFree(cJSON* j) {
        char* text = cJSON_PrintUnformatted(j);
        std::string out = text != nullptr ? text : "";
        cJSON_free(text);
        cJSON_Delete(j);
        return out;
    }

    void LoadName() {
        Settings s("device", false);
#if CONFIG_AIMAKER_ROBOT
        name_ = s.GetString("name", "Robo");
#else
        name_ = s.GetString("name", "AI Maker");
#endif
        hostname_ = s.GetString("host", "aimaker");
    }

    static bool ValidHostname(const std::string& h) {
        if (h.empty() || h.size() > 24 || h.front() == '-' || h.back() == '-') return false;
        for (char c : h) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
        }
        return true;
    }

#if CONFIG_AIMAKER_ROBOT
    // Wake models packed into the robot's assets (config.json); the first is the default.
    static constexpr const char* kWakeModels[][2] = {
        {"wn9_hiesp", "Hi ESP"}, {"wn9_hijason_tts2", "Hi Jason"}, {"wn9_hilili_tts", "Hi Lily"}};
#endif

    static void RestartSoon() {
        xTaskCreate(
            [](void*) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                esp_restart();
            },
            "restart", 2048, nullptr, 1, nullptr);
    }

    // A reply arrives sentence by sentence: they join the robot's last bubble.
    void AddChat(bool user, const std::string& text) {
        // Skip the idle hint ("Hãy nói "Hi,ESP" để đánh thức tôi."): not part of the talk.
        static const std::string hint = Lang::Strings::WAKE_WORD_HINT;
        const std::string hint_prefix = hint.substr(0, hint.find("%s"));
        if (!user && !hint_prefix.empty() && text.rfind(hint_prefix, 0) == 0) return;
        std::lock_guard<std::mutex> lock(chat_mutex_);
        if (!chat_.empty() && chat_.back().user == user) {
            if (user && chat_.back().text == text) return;
            if (!user) {
                chat_.back().text += " " + text;
                chat_ver_++;
                return;
            }
        }
        chat_.push_back({user, text});
        while (chat_.size() > kChatLines) chat_.pop_front();
        chat_ver_++;
    }

    std::string ChatReply() {
        std::lock_guard<std::mutex> lock(chat_mutex_);
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "chat");
        cJSON_AddNumberToObject(j, "ver", chat_ver_);
        cJSON* lines = cJSON_AddArrayToObject(j, "lines");
        for (const auto& line : chat_) {
            cJSON* l = cJSON_CreateObject();
            cJSON_AddBoolToObject(l, "u", line.user);
            cJSON_AddStringToObject(l, "t", line.text.c_str());
            cJSON_AddItemToArray(lines, l);
        }
        return PrintAndFree(j);
    }

    // Everything the page header and tabs show, polled about once a second.
    std::string StatusReply() {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "status");
        cJSON_AddStringToObject(j, "name", name_.c_str());
        cJSON_AddStringToObject(j, "host", hostname_.c_str());
        cJSON_AddStringToObject(j, "product", PRODUCT_NAME);
        cJSON_AddStringToObject(j, "version", PRODUCT_VERSION);
        cJSON_AddStringToObject(j, "ip", GetStationIp().c_str());
        auto& wifi = WifiManager::GetInstance();
        cJSON_AddNumberToObject(j, "rssi", wifi.IsConnected() ? wifi.GetRssi() : 0);
        cJSON_AddStringToObject(j, "ssid", wifi.IsConnected() ? wifi.GetSsid().c_str() : "");
        int level = -1;
        bool charging = false, discharging = false;
        if (!GetBatteryLevel(level, charging, discharging)) level = -1;
        cJSON_AddNumberToObject(j, "battery", level);
        cJSON_AddNumberToObject(j, "volume", audio_codec_.output_volume());
        cJSON_AddNumberToObject(j, "state", Application::GetInstance().GetDeviceState());
        {
            std::lock_guard<std::mutex> lock(chat_mutex_);
            cJSON_AddNumberToObject(j, "chat_ver", chat_ver_);
        }
        // AI server: "ota_url" is empty while the built-in default is in use.
        cJSON_AddStringToObject(j, "ota_url", Settings("wifi").GetString("ota_url").c_str());
        cJSON_AddStringToObject(j, "ota_default", CONFIG_OTA_URL);
        // Device id for HeyBot Premium (radio), the same one the radio server sees.
        cJSON_AddStringToObject(j, "mac", SystemInfo::GetMacAddress().c_str());
        // Loai man: cai dat (auto/sh1106/ssd1306/tft) va man dang chay
        cJSON_AddStringToObject(j, "disp", Settings("disp").GetString("type", CONFIG_AIMAKER_DISPLAY_DEFAULT).c_str());
        cJSON_AddStringToObject(j, "disp_now", display_kind_.c_str());
        cJSON_AddBoolToObject(j, "disp_tft", true);
        if (tft_rot_) cJSON_AddNumberToObject(j, "disp_rot", tft_rot_->rotation());
        cJSON_AddNumberToObject(j, "nr", Settings("audio").GetInt("nr", 0));
#if CONFIG_AIMAKER_ROBOT
        cJSON_AddBoolToObject(j, "is_robot", true);
        cJSON_AddItemToObject(j, "r", RobotStatusJson());
        {
            std::string wake = Settings("wake").GetString("model", kWakeModels[0][0]);
            cJSON_AddStringToObject(j, "wake", wake.c_str());
            cJSON* list = cJSON_AddArrayToObject(j, "wakes");
            for (const auto& w : kWakeModels) {
                cJSON* o = cJSON_CreateObject();
                cJSON_AddStringToObject(o, "id", w[0]);
                cJSON_AddStringToObject(o, "name", w[1]);
                cJSON_AddItemToArray(list, o);
            }
        }
#else
        cJSON_AddBoolToObject(j, "is_robot", false);
#endif
        return PrintAndFree(j);
    }

    // The face on the OLED, 128x64 packed 1 bit per pixel (MSB first), base64.
    std::string FrameReply() {
        if (face_display_ == nullptr) return "{\"type\":\"error\",\"message\":\"no display\"}";
        std::vector<uint8_t> px;
        bool inverted = false;
        face_display_->CopyFrame(&px, &inverted);
        if (px.size() != 128 * 64) return "{\"type\":\"error\",\"message\":\"no frame yet\"}";
        std::vector<uint8_t> packed(128 * 64 / 8, 0);
        for (size_t i = 0; i < px.size(); i++) {
            if (px[i]) packed[i >> 3] |= 0x80 >> (i & 7);
        }
        std::vector<unsigned char> b64(1400, 0);
        size_t len = 0;
        if (mbedtls_base64_encode(b64.data(), b64.size() - 1, &len, packed.data(), packed.size()) != 0) return "";
        b64[len] = 0;
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "frame");
        cJSON_AddBoolToObject(j, "inv", inverted);
        cJSON_AddStringToObject(j, "d", reinterpret_cast<char*>(b64.data()));
        return PrintAndFree(j);
    }

    //   {"cmd":"status"}  {"cmd":"frame"}  {"cmd":"volume","v":70}
    //   {"cmd":"chat"}  {"cmd":"chat_clear"}
    //   {"cmd":"set_name","name":"Bo","host":"bo"}  {"cmd":"show_qr"}
    //   {"cmd":"reboot"}  {"cmd":"wifi_reset"}  {"cmd":"set_wake","model":"wn9_hijason_tts2"}
    bool HandleSystemCommand(const char* name, cJSON* root, std::string* reply) {
        cJSON* v;
        if (std::strcmp(name, "status") == 0) {
            *reply = StatusReply();
        } else if (std::strcmp(name, "chat") == 0) {
            *reply = ChatReply();
        } else if (std::strcmp(name, "chat_clear") == 0) {
            {
                std::lock_guard<std::mutex> lock(chat_mutex_);
                chat_.clear();
                chat_ver_++;
            }
            *reply = ChatReply();

        } else if (std::strcmp(name, "frame") == 0) {
            *reply = FrameReply();
        } else if (std::strcmp(name, "volume") == 0) {
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "v"))) {
                audio_codec_.SetOutputVolume(std::clamp(v->valueint, 0, 100));
            }
            *reply = StatusReply();
        } else if (std::strcmp(name, "set_name") == 0) {
            cJSON* n = cJSON_GetObjectItem(root, "name");
            cJSON* h = cJSON_GetObjectItem(root, "host");
            std::string new_name = cJSON_IsString(n) ? n->valuestring : "";
            std::string new_host = cJSON_IsString(h) ? h->valuestring : "";
            if (new_name.empty() || new_name.size() > 48 || !ValidHostname(new_host)) {
                *reply = "{\"type\":\"error\",\"message\":\"Tên không hợp lệ\"}";
                return true;
            }
            name_ = new_name;
            hostname_ = new_host;
            {
                Settings s("device", true);
                s.SetString("name", name_);
                s.SetString("host", hostname_);
            }
            if (mdns_started_) {
                mdns_hostname_set(hostname_.c_str());
                mdns_instance_name_set(name_.c_str());
            }
            ESP_LOGI(TAG, "Name: %s, network name %s.local", name_.c_str(), hostname_.c_str());
            *reply = StatusReply();
        } else if (std::strcmp(name, "show_qr") == 0) {
            std::string ip = GetStationIp();
            Application::GetInstance().Schedule([this, ip]() { ShowSettingsQr(ip); });
            *reply = "{\"type\":\"ok\"}";
#if CONFIG_AIMAKER_ROBOT
        } else if (std::strcmp(name, "set_wake") == 0) {
            cJSON* m = cJSON_GetObjectItem(root, "model");
            const char* model = cJSON_IsString(m) ? m->valuestring : "";
            bool known = false;
            for (const auto& w : kWakeModels) known = known || std::strcmp(w[0], model) == 0;
            if (!known) {
                *reply = "{\"type\":\"error\",\"message\":\"Tên trợ lý không hợp lệ\"}";
                return true;
            }
            Settings("wake", true).SetString("model", model);
            ESP_LOGI(TAG, "Wake model %s, restarting", model);
            RestartSoon();
            *reply = "{\"type\":\"ok\"}";
#endif
        } else if (std::strcmp(name, "set_ota") == 0) {
            // Empty url goes back to the built-in server (CONFIG_OTA_URL).
            cJSON* u = cJSON_GetObjectItem(root, "url");
            std::string url = cJSON_IsString(u) ? u->valuestring : "";
            bool ok = url.empty() || (url.size() < 200 &&
                (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0));
            if (!ok) {
                *reply = "{\"type\":\"error\",\"message\":\"Địa chỉ server không hợp lệ\"}";
                return true;
            }
            {
                Settings s("wifi", true);
                if (url.empty()) s.EraseKey("ota_url"); else s.SetString("ota_url", url);
            }
            ESP_LOGI(TAG, "AI server %s, restarting", url.empty() ? CONFIG_OTA_URL : url.c_str());
            RestartSoon();
            *reply = "{\"type\":\"ok\"}";
        } else if (std::strcmp(name, "disp_rot") == 0) {   // xoay man 1.44" 90 do, luu NVS
            cJSON* r = cJSON_GetObjectItem(root, "rot");
            if (tft_rot_ && cJSON_IsNumber(r)) {
                tft_rot_->SetRotation(r->valueint);
                Settings("disp", true).SetInt(display_kind_ == "tft240" ? "rot240" : "rot", tft_rot_->rotation());
            }
            *reply = StatusReply();
        } else if (std::strcmp(name, "set_disp") == 0) {
            // Loai man hinh, ap dung sau khi khoi dong lai
            cJSON* t = cJSON_GetObjectItem(root, "type");
            std::string type = cJSON_IsString(t) ? t->valuestring : "";
            bool ok = type == "auto" || type == "sh1106" || type == "ssd1306" || type == "tft" || type == "tft144" || type == "tft240";
            if (!ok) {
                *reply = "{\"type\":\"error\",\"message\":\"Loại màn không hợp lệ\"}";
                return true;
            }
            Settings("disp", true).SetString("type", type);
            RestartSoon();
            *reply = "{\"type\":\"ok\"}";
        } else if (std::strcmp(name, "set_nr") == 0) {
            // Loc tieng on micro 0/1/2 (AfeAudioEngine doc luc khoi dong)
            v = cJSON_GetObjectItem(root, "level");
            if (!cJSON_IsNumber(v) || v->valueint < 0 || v->valueint > 2) {
                *reply = "{\"type\":\"error\",\"message\":\"Mức lọc không hợp lệ\"}";
                return true;
            }
            Settings("audio", true).SetInt("nr", v->valueint);
            RestartSoon();
            *reply = "{\"type\":\"ok\"}";
        } else if (std::strcmp(name, "reboot") == 0) {
            ESP_LOGI(TAG, "Restart from the web page");
            RestartSoon();
            *reply = "{\"type\":\"ok\"}";
        } else if (std::strcmp(name, "wifi_reset") == 0) {
            ESP_LOGI(TAG, "WiFi setup from the web page");
            Application::GetInstance().Schedule([this]() { EnterWifiConfigMode(); });
            *reply = "{\"type\":\"ok\"}";
        } else {
            return false;
        }
        return true;
    }

    // JSON commands from the settings page:
    //   {"cmd":"get"}
    //   {"cmd":"set","style":"cartoon","status":true,"subtitle":false,"clock":true,"clock_after":60,"bright":70}
    //   {"cmd":"preview","mood":"happy"}   (mood "speaking" previews the talking animation)
    std::string HandleCommand(const std::string& text) {
        cJSON* root = cJSON_Parse(text.c_str());
        if (root == nullptr) {
            return "{\"type\":\"error\",\"message\":\"bad json\"}";
        }
        std::string reply;
        cJSON* cmd = cJSON_GetObjectItem(root, "cmd");
        const char* name = cJSON_IsString(cmd) ? cmd->valuestring : "";
        if (HandleSystemCommand(name, root, &reply)) {
            // done
        } else if (std::strncmp(name, "music_", 6) == 0) {
            reply = HandleMusicCommand(name, root);
#if CONFIG_AIMAKER_ROBOT
        } else if (std::strncmp(name, "robot_", 6) == 0) {
            reply = HandleRobotCommand(name, root);
#endif
        } else if (face_display_ == nullptr) {
            reply = "{\"type\":\"error\",\"message\":\"no display\"}";
        } else if (cJSON_IsString(cmd) && std::strcmp(cmd->valuestring, "get") == 0) {
            reply = PrintAndFree(FaceConfigJson(face_display_->GetConfig()));
        } else if (cJSON_IsString(cmd) && std::strcmp(cmd->valuestring, "set") == 0) {
            FaceUi::Config c = face_display_->GetConfig();
            cJSON* v = cJSON_GetObjectItem(root, "style");
            face::Style style;
            if (cJSON_IsString(v) && face::StyleFromName(v->valuestring, &style)) c.style = style;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "status"))) c.status_line = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "subtitle"))) c.subtitle = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "clock"))) c.clock = cJSON_IsTrue(v);
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "clock_after"))) c.clock_after_s = v->valueint;
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "bright"))) c.brightness = v->valueint;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "talk_anim"))) c.talk_anim = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "flip"))) c.flip = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "outline"))) c.outline = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "invert"))) c.invert = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "indicators"))) c.indicators = cJSON_IsTrue(v);
            if (cJSON_IsString(v = cJSON_GetObjectItem(root, "cmode"))) {
                if (std::strcmp(v->valuestring, "fixed") == 0) c.color_mode = 1;
                else if (std::strcmp(v->valuestring, "rainbow") == 0) c.color_mode = 2;
                else c.color_mode = 0;
            }
            if (cJSON_IsString(v = cJSON_GetObjectItem(root, "rgb")) && v->valuestring[0] == '#' && std::strlen(v->valuestring) == 7) {
                c.rgb = uint32_t(std::strtoul(v->valuestring + 1, nullptr, 16)) & 0xFFFFFF;
                c.color_mode = 1;   // chon mau = dung mau do
            }
            face_display_->SetConfig(c);
            reply = PrintAndFree(FaceConfigJson(face_display_->GetConfig()));
        } else if (cJSON_IsString(cmd) && std::strcmp(cmd->valuestring, "preview") == 0) {
            cJSON* mood = cJSON_GetObjectItem(root, "mood");
            if (cJSON_IsString(mood)) {
                bool talking = std::strcmp(mood->valuestring, "speaking") == 0;
                face_display_->PreviewMood(talking ? face::Mood::Neutral : face::MoodFromName(mood->valuestring),
                                           talking);
#if CONFIG_AIMAKER_ROBOT
                if (!talking) robot_.Gesture(static_cast<int>(face::MoodFromName(mood->valuestring)));   // thu ca cu dong
#endif
            }
            reply = "{\"type\":\"ok\"}";
        } else {
            reply = "{\"type\":\"error\",\"message\":\"unknown cmd\"}";
        }
        cJSON_Delete(root);
        return reply;
    }

    //   {"cmd":"music_play","q":"Nơi này có anh"}   {"cmd":"music_stop"}
    //   {"cmd":"music_status"}
    //   {"cmd":"music_chart","chart":"top"|"new"}   {"cmd":"music_skip","delta":1}
    std::string HandleMusicCommand(const char* name, cJSON* root) {
        cJSON* v;
        std::string title, error;
        if (std::strcmp(name, "music_play") == 0 && cJSON_IsString(v = cJSON_GetObjectItem(root, "q"))) {
            music_.Play(v->valuestring, &title, &error);
        } else if (std::strcmp(name, "music_chart") == 0) {
            v = cJSON_GetObjectItem(root, "chart");
            bool fresh = cJSON_IsString(v) && std::strcmp(v->valuestring, "new") == 0;
            music_.PlayChart(fresh ? zing::Chart::kNewRelease : zing::Chart::kRealtime, &title, &error);
        } else if (std::strcmp(name, "music_skip") == 0) {
            v = cJSON_GetObjectItem(root, "delta");
            music_.Skip(cJSON_IsNumber(v) ? v->valueint : 1, &title, &error);
        } else if (std::strcmp(name, "music_stop") == 0) {
            music_.Stop();
        } else if (std::strcmp(name, "music_status") != 0) {
            return "{\"type\":\"error\",\"message\":\"unknown cmd\"}";
        }
        cJSON* r = MusicStatusJson();
        cJSON_AddStringToObject(r, "type", "music");
        if (!error.empty()) cJSON_ReplaceItemInObject(r, "error", cJSON_CreateString(error.c_str()));
        return PrintAndFree(r);
    }

#if CONFIG_AIMAKER_ROBOT
    cJSON* RobotStatusJson() {
        RobotController::Config c = robot_.GetConfig();
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "robot");
        cJSON_AddNumberToObject(j, "speed", c.speed);
        cJSON_AddBoolToObject(j, "inv_l", c.invert_left);
        cJSON_AddBoolToObject(j, "inv_r", c.invert_right);
        cJSON_AddBoolToObject(j, "swap", c.swap_sides);
        cJSON_AddBoolToObject(j, "edge", c.edge_guard);
        cJSON_AddNumberToObject(j, "edge_mm", c.edge_mm);
        cJSON_AddBoolToObject(j, "leds", c.leds);
        cJSON_AddBoolToObject(j, "sensor", robot_.has_sensor());
        cJSON_AddNumberToObject(j, "dist", robot_.distance_mm());
        cJSON_AddNumberToObject(j, "edge_stops", robot_.edge_stops());
        cJSON_AddNumberToObject(j, "turn_ms", c.turn_ms);
        cJSON_AddNumberToObject(j, "gest", c.gestures);
        cJSON_AddBoolToObject(j, "mdance", c.music_dance);
        RobotPins p = RobotPins::Load();
        cJSON* pins = cJSON_AddObjectToObject(j, "pins");
        cJSON_AddNumberToObject(pins, "l1", p.left1);
        cJSON_AddNumberToObject(pins, "l2", p.left2);
        cJSON_AddNumberToObject(pins, "r1", p.right1);
        cJSON_AddNumberToObject(pins, "r2", p.right2);
        cJSON_AddNumberToObject(pins, "sda", p.tof_sda);
        cJSON_AddNumberToObject(pins, "scl", p.tof_scl);
        cJSON_AddNumberToObject(pins, "led1", p.led1);
        cJSON_AddNumberToObject(pins, "led2", p.led2);
        cJSON_AddNumberToObject(pins, "touch", p.touch);
        cJSON_AddNumberToObject(pins, "bat", p.battery);
        cJSON_AddNumberToObject(pins, "mws", p.mic_ws);
        cJSON_AddNumberToObject(pins, "msck", p.mic_sck);
        cJSON_AddNumberToObject(pins, "msd", p.mic_sd);
        cJSON_AddNumberToObject(pins, "sdin", p.spk_din);
        cJSON_AddNumberToObject(pins, "sbclk", p.spk_bclk);
        cJSON_AddNumberToObject(pins, "slrc", p.spk_lrc);
        cJSON_AddNumberToObject(pins, "dsda", p.oled_sda);
        cJSON_AddNumberToObject(pins, "dscl", p.oled_scl);
        if (RobotPins::TftSelected()) {   // 4 chan rieng cua man mau, chi hien khi dang chon man mau
            cJSON_AddNumberToObject(pins, "tdc", p.tft_dc);
            cJSON_AddNumberToObject(pins, "tcs", p.tft_cs);
            cJSON_AddNumberToObject(pins, "trst", p.tft_rst);
            cJSON_AddNumberToObject(pins, "tbl", p.tft_bl);
        }
        int level = -1;
        bool charging = false, discharging = false;
        if (!GetBatteryLevel(level, charging, discharging)) level = -1;
        cJSON_AddNumberToObject(j, "battery", level);
        auto& wifi = WifiManager::GetInstance();
        cJSON_AddNumberToObject(j, "rssi", wifi.IsConnected() ? wifi.GetRssi() : 0);
        return j;
    }

    //   {"cmd":"robot_drive","l":80,"r":80}   hold-to-drive, resend every 150 ms
    //   {"cmd":"robot_stop"}   {"cmd":"robot_dance","name":"wiggle"|"spin"|"shuffle"}
    //   {"cmd":"robot_get"}    {"cmd":"robot_set","speed":70,"inv_l":false,...}
    //   {"cmd":"robot_turn","deg":360}   (right turn, to measure turn_ms)
    std::string HandleRobotCommand(const char* name, cJSON* root) {
        cJSON* v;
        if (std::strcmp(name, "robot_drive") == 0) {
            cJSON* l = cJSON_GetObjectItem(root, "l");
            cJSON* r = cJSON_GetObjectItem(root, "r");
            if (cJSON_IsNumber(l) && cJSON_IsNumber(r)) robot_.Drive(l->valueint, r->valueint, 400);
            return "";
        }
        if (std::strcmp(name, "robot_pins") == 0) {
            return SaveRobotPins(cJSON_GetObjectItem(root, "pins"));
        }
        if (std::strcmp(name, "robot_stop") == 0) {
            robot_.Stop();
        } else if (std::strcmp(name, "robot_dance") == 0) {
            v = cJSON_GetObjectItem(root, "name");
            if (cJSON_IsString(v)) robot_.Dance(v->valuestring);
        } else if (std::strcmp(name, "robot_set") == 0) {
            RobotController::Config c = robot_.GetConfig();
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "speed"))) c.speed = v->valueint;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "inv_l"))) c.invert_left = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "inv_r"))) c.invert_right = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "swap"))) c.swap_sides = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "edge"))) c.edge_guard = cJSON_IsTrue(v);
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "edge_mm"))) c.edge_mm = v->valueint;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "leds"))) c.leds = cJSON_IsTrue(v);
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "turn_ms"))) c.turn_ms = v->valueint;
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "gest"))) c.gestures = v->valueint;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "mdance"))) c.music_dance = cJSON_IsTrue(v);
            robot_.SetConfig(c);
        } else if (std::strcmp(name, "robot_turn") == 0) {
            v = cJSON_GetObjectItem(root, "deg");
            robot_.Turn("right", cJSON_IsNumber(v) ? v->valueint : 360);
        } else if (std::strcmp(name, "robot_get") != 0) {
            return "{\"type\":\"error\",\"message\":\"unknown cmd\"}";
        }
        return PrintAndFree(RobotStatusJson());
    }

    //   {"cmd":"robot_pins","pins":{"l1":11,"l2":12,"r1":13,"r2":14,"sda":1,"scl":2,"led1":38,"led2":18,"touch":17}}
    // Pins take effect after a restart, which follows a second after a valid set.
    std::string SaveRobotPins(cJSON* pins) {
        if (!cJSON_IsObject(pins)) return "{\"type\":\"robot_pins\",\"ok\":false,\"message\":\"thiếu pins\"}";
        RobotPins p = RobotPins::Load();
        auto get = [pins](const char* key, int* out) {
            cJSON* v = cJSON_GetObjectItem(pins, key);
            if (cJSON_IsNumber(v)) *out = v->valueint;
        };
        get("l1", &p.left1);
        get("l2", &p.left2);
        get("r1", &p.right1);
        get("r2", &p.right2);
        get("sda", &p.tof_sda);
        get("scl", &p.tof_scl);
        get("led1", &p.led1);
        get("led2", &p.led2);
        get("touch", &p.touch);
        get("bat", &p.battery);
        get("mws", &p.mic_ws);
        get("msck", &p.mic_sck);
        get("msd", &p.mic_sd);
        get("sdin", &p.spk_din);
        get("sbclk", &p.spk_bclk);
        get("slrc", &p.spk_lrc);
        get("dsda", &p.oled_sda);
        get("dscl", &p.oled_scl);
        get("tdc", &p.tft_dc);
        get("tcs", &p.tft_cs);
        get("trst", &p.tft_rst);
        get("tbl", &p.tft_bl);
        std::string error = p.Check();
        cJSON* r = cJSON_CreateObject();
        cJSON_AddStringToObject(r, "type", "robot_pins");
        cJSON_AddBoolToObject(r, "ok", error.empty());
        cJSON_AddStringToObject(r, "message", error.c_str());
        if (error.empty()) {
            robot_.Stop();
            p.Save();
            ESP_LOGI(TAG, "Robot pins saved, restarting");
            RestartSoon();
        }
        return PrintAndFree(r);
    }

    // Voice control: "tiến lên", "quay trái", "nhảy một điệu đi".
    void InitializeRobot() {
        robot_.SetEdgeCallback([this]() {
            Application::GetInstance().Schedule([this]() {
                if (display_ != nullptr) display_->ShowNotification("Mép bàn! Lùi lại", 3000);
            });
        });
        RobotPins pins = RobotPins::Load();
        robot_.Init(pins);
        // Robot cu dong theo cam xuc cua cau tra loi (lac nhe khi dang noi: trong RobotController)
        if (face_display_ != nullptr) {
            face_display_->SetMoodListener([this](face::Mood mood) {
                robot_.SetMood(static_cast<int>(mood));
                robot_.Gesture(static_cast<int>(mood));
            });
        }
        if (pins.battery >= 0) {
            // ESP32-S3: GPIO1..10 are ADC1 channels 0..9.
            battery_ = new AdcBatteryMonitor(ADC_UNIT_1, static_cast<adc_channel_t>(pins.battery - 1), 100000.0f,
                                             100000.0f);
            ESP_LOGI(TAG, "Battery sensing on GPIO%d", pins.battery);
            xTaskCreate(
                [](void* arg) {
                    auto* self = static_cast<AiMakerS3WebMicBoard*>(arg);
                    while (true) {
                        if (self->face_display_ != nullptr) self->face_display_->SetBattery(self->battery_->GetBatteryLevel());
                        vTaskDelay(pdMS_TO_TICKS(10000));
                    }
                },
                "battery", 3072, this, 1, nullptr);
        }
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.robot.move",
                    "Điều khiển robot xe 2 bánh di chuyển. Move the robot car. direction: forward (tiến, đi "
                    "thẳng, lên), backward (lùi), left (quay trái tại chỗ), right (quay phải tại "
                    "chỗ). Để quay một góc hoặc một số vòng (quay 1 vòng, quay nửa vòng, rẽ trái 90 độ) thì "
                    "dùng self.robot.turn, không dùng tool này. duration_ms: thời gian chạy, mặc định 1000 "
                    "(1 giây). speed: 20-100, mặc định 100 là tốc độ bình thường, chậm thì 50. The robot stops "
                    "by itself after the time, and backs up if the edge sensor sees the end of the table.",
                    PropertyList({Property("direction", kPropertyTypeString),
                                  Property("duration_ms", kPropertyTypeInteger, 1000, 100, 10000),
                                  Property("speed", kPropertyTypeInteger, 100, 20, 100)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto direction = properties["direction"].value<std::string>();
                        if (!robot_.Move(direction, properties["duration_ms"].value<int>(),
                                         properties["speed"].value<int>())) {
                            return std::unexpected("direction must be forward, backward, left or right");
                        }
                        return true;
                    });
        mcp.AddTool("self.robot.turn",
                    "Quay robot tại chỗ một góc. Turn the robot on the spot by an angle. direction: left "
                    "(trái) or right (phải). degrees: 90 = rẽ / quay một góc vuông, 180 = quay nửa vòng / quay "
                    "đầu, 360 = quay 1 vòng, 720 = 2 vòng. Use it whenever the user gives an angle or a "
                    "number of turns (vòng).",
                    PropertyList({Property("direction", kPropertyTypeString),
                                  Property("degrees", kPropertyTypeInteger, 90, 5, 3600)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        if (!robot_.Turn(properties["direction"].value<std::string>(),
                                         properties["degrees"].value<int>())) {
                            return std::unexpected("direction must be left or right");
                        }
                        return true;
                    });
        mcp.AddTool("self.robot.stop", "Dừng robot ngay. Stop the robot's wheels now.", PropertyList(),
                    [this](const PropertyList&) -> ToolResult {
                        robot_.Stop();
                        return true;
                    });
        mcp.AddTool("self.robot.dance",
                    "Cho robot nhảy múa / biểu diễn. Make the robot dance. style: wiggle (lắc lư, lắc mông, "
                    "khoảng 1.5 giây), spin (xoay vòng tròn rồi xoay ngược lại, khoảng 4 giây), shuffle "
                    "(nhảy tiến lùi, khoảng 5 giây). Chọn ngẫu nhiên nếu người dùng không nói kiểu nào.",
                    PropertyList({Property("style", kPropertyTypeString, std::string("wiggle"))}),
                    [this](const PropertyList& properties) -> ToolResult {
                        if (!robot_.Dance(properties["style"].value<std::string>())) {
                            return std::unexpected("style must be wiggle, spin or shuffle");
                        }
                        return true;
                    });
        mcp.AddTool("self.robot.get_distance",
                    "Đọc cảm biến khoảng cách TOF050C ở đầu robot (nhìn xuống mặt bàn, để chống rơi). Read "
                    "the downward edge sensor in mm; 255 means no table under it (robot lifted or at an "
                    "edge).",
                    PropertyList(), [this](const PropertyList&) -> ToolResult {
                        if (!robot_.has_sensor()) return std::unexpected("Robot chưa nối cảm biến TOF050C");
                        return robot_.distance_mm();
                    });
        mcp.AddTool("self.robot.set_lights", "Bật hoặc tắt 2 đèn LED của robot. Turn the robot's LEDs on or off.",
                    PropertyList({Property("enabled", kPropertyTypeBoolean)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto c = robot_.GetConfig();
                        c.leds = properties["enabled"].value<bool>();
                        robot_.SetConfig(c);
                        return true;
                    });
    }
#endif

    void InitializeMusic() {
        music_.SetStateCallback([this](bool playing, const std::string& title) {
            if (face_display_ != nullptr) face_display_->SetMusic(playing, title);
            // Wi‑Fi hold is owned by MusicPlayer::HoldWifi (PERFORMANCE while
            // searching/streaming). Reinforce here when a song actually starts.
            if (playing) SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
        });
        music_.SetLevelCallback([this](float level) {
            if (face_display_ != nullptr) face_display_->SetMusicLevel(level);
#if CONFIG_AIMAKER_ROBOT
            robot_.MusicBeat(level);   // lac lu theo nhip
#endif
        });
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.music.play",
                    "Tìm và phát nhạc trên ZingMP3. Search ZingMP3 and play the results on the speaker as a "
                    "playlist: the best match first, then the other results. Use it whenever the user asks "
                    "for a song, an artist or a kind of music. query: tên bài hát, có thể kèm ca sĩ, hoặc "
                    "tên ca sĩ (song title, optionally with the artist, or an artist). For top/trending/new "
                    "songs use self.music.play_chart instead. The music starts after you finish your reply; "
                    "keep the reply short. Talking to the assistant or touching the sensor stops it.",
                    PropertyList({Property("query", kPropertyTypeString)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto query = properties["query"].value<std::string>();
                        if (query.empty()) return std::unexpected("query is empty");
                        std::string title, error;
                        if (!music_.Play(query, &title, &error)) return MusicError(error);
                        return "Đã tìm thấy bài \"" + title + "\" trên ZingMP3, sau đó sẽ phát tiếp các bài "
                               "liên quan. Nhạc phát ngay khi bạn trả lời xong; hãy nói ngắn gọn tên bài và ca sĩ.";
                    });
        mcp.AddTool("self.music.play_chart",
                    "Phát bảng xếp hạng ZingMP3 (top 20 bài), lần lượt từng bài. Play a ZingMP3 chart, top "
                    "20 songs in order. chart: \"top\" = #zingchart, top bài hát đang hot / thịnh hành / "
                    "nghe nhiều nhất hiện nay; \"new\" = BXH nhạc mới, bài mới phát hành. Use it when the "
                    "user asks for top, hot, trending, popular or new songs without naming one. The music "
                    "starts after you finish your reply; keep the reply short.",
                    PropertyList({Property("chart", kPropertyTypeString, std::string("top"))}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto chart = properties["chart"].value<std::string>();
                        bool fresh = chart == "new" || chart == "moi" || chart == "mới";
                        std::string title, error;
                        if (!music_.PlayChart(fresh ? zing::Chart::kNewRelease : zing::Chart::kRealtime, &title,
                                              &error)) {
                            return MusicError(error);
                        }
                        return std::string("Sẽ phát top 20 ") + (fresh ? "BXH Nhạc Mới" : "#zingchart") +
                               " trên ZingMP3, bắt đầu bằng bài số 1: \"" + title +
                               "\". Hãy giới thiệu thật ngắn gọn rồi dừng nói để nhạc phát.";
                    });
        mcp.AddTool("self.music.skip",
                    "Chuyển bài trong danh sách đang nghe. Move in the current playlist: direction "
                    "\"next\" = bài tiếp theo / bài khác, \"previous\" = bài trước, \"again\" = phát lại bài "
                    "vừa rồi / phát tiếp. Use it when the user asks for the next, previous or same song. "
                    "The music starts after you finish your reply; keep the reply short.",
                    PropertyList({Property("direction", kPropertyTypeString, std::string("next"))}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto direction = properties["direction"].value<std::string>();
                        int delta = direction == "previous" ? -1 : direction == "again" ? 0 : 1;
                        std::string title, error;
                        if (!music_.Skip(delta, &title, &error)) return MusicError(error);
                        return "Sẽ phát bài \"" + title + "\". Hãy nói thật ngắn gọn.";
                    });
        mcp.AddTool("self.radio.play",
                    "Nghe radio VOV trực tiếp (Đài Tiếng nói Việt Nam). Play a live VOV radio channel on the "
                    "speaker until stopped. channel: vov1 (Thời sự, tin tức), vov2 (Văn hóa, Đời sống), vov3 "
                    "(Âm nhạc), vov4 (Dân tộc), vov5 (Đối ngoại), vov247 (VOV24/7 tiếng Anh), vovgt (VOV Giao "
                    "thông Hà Nội). Use it when the user asks for radio, đài, VOV or a channel above. If no "
                    "channel is named, use vov3. Stop it with self.music.stop. The radio starts after you "
                    "finish your reply; keep the reply short.",
                    PropertyList({Property("channel", kPropertyTypeString, std::string("vov3"))}),
                    [this](const PropertyList& properties) -> ToolResult {
                        return PlayRadio(properties["channel"].value<std::string>());
                    });
        mcp.AddTool("self.music.status",
                    "Bài nhạc đang phát hoặc vừa phát và bài tiếp theo. What song is playing or was just "
                    "playing (it pauses while the user talks), its place in the playlist and the next song. "
                    "Use it when the user asks what song this is.",
                    PropertyList(), [this](const PropertyList&) -> ToolResult {
                        return PrintAndFree(MusicStatusJson());
                    });
        mcp.AddTool("self.music.stop", "Dừng nhạc đang phát. Stop the music.", PropertyList(),
                    [this](const PropertyList&) -> ToolResult {
                        music_.Stop();
                        return true;
                    });
    }

    ToolResult PlayRadio(const std::string& query) {
        const radio::Channel* channel = radio::Find(query.empty() ? "vov3" : query);
        if (channel == nullptr) {
            return std::unexpected("Không có kênh \"" + query + "\". Các kênh: vov1, vov2, vov3, vov4, vov5, "
                                   "vov247, vovgt.");
        }
        std::string note, error, title;
        if (!radio::CheckAccess(&note, &error)) {
            if (display_ != nullptr) display_->ShowNotification(error, 8000);
            return std::unexpected(error);
        }
        if (!music_.PlayLive(radio::StreamUrl(*channel), channel->name, &title, &error)) return MusicError(error);
        return "Sẽ phát " + std::string(channel->name) + " trực tiếp. " +
               (note.empty() ? "" : note + " (Hãy nhắc người dùng điều này.) ") +
               "Hãy nói thật ngắn gọn rồi dừng để radio phát.";
    }

    ToolResult MusicError(const std::string& error) {
        if (display_ != nullptr) display_->ShowNotification("Lỗi nhạc: " + error, 8000);
        return std::unexpected("Không phát được nhạc trên ZingMP3: " + error);
    }

    cJSON* MusicStatusJson() {
        MusicPlayer::Status s = music_.GetStatus();
        cJSON* r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "playing", s.playing);
        cJSON_AddStringToObject(r, "title", s.title.c_str());
        cJSON_AddNumberToObject(r, "position", s.position);
        cJSON_AddNumberToObject(r, "count", s.count);
        cJSON_AddStringToObject(r, "next", s.next.c_str());
        cJSON_AddStringToObject(r, "error", s.error.c_str());
        return r;
    }

    // Voice control: "đổi sang mặt mèo", "tắt đồng hồ", "giảm độ sáng màn hình".
#if CONFIG_AIMAKER_LESSONS
    // Bé Bot: lesson pack + CYD screen. The pack decides what to teach; the LLM only
    // reads each step's "say" and reacts, so it can't wander off the curriculum.
    void InitializeLessons() {
        cyd_.Start(CYD_UART_NUM, CYD_TX_PIN, CYD_RX_PIN, CYD_BAUD);
        // The pack lives in its own flash partition (partitions/v2/16m_lessons.csv), not in the app.
        if (!lessons_.LoadPartition("lessons", &cyd_)) return;
        cyd_.SetTouchHandler([this](int x, int y, bool card) { lessons_.OnTouch(x, y, card); });
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.lesson.list",
                    "Danh sách bài học tiếng Việt cho bé trên robot và bài nào đã học xong. List the lessons "
                    "of the child's reading course and which are done.",
                    PropertyList(), [this](const PropertyList&) -> ToolResult { return lessons_.List(); });
        mcp.AddTool("self.lesson.start",
                    "Bắt đầu một bài học cho bé (học chữ, đánh vần, dấu thanh) và hiện thẻ đầu tiên trên màn. "
                    "Dùng khi bé hoặc bố mẹ muốn học, học bài, học chữ, đánh vần. lesson: mã bài (vd L02) hoặc "
                    "để trống để học bài tiếp theo. Sau đó LUÔN đọc đúng nội dung trường say cho bé, không tự "
                    "dạy nội dung khác, và làm theo trường howto.",
                    PropertyList({Property("lesson", kPropertyTypeString, std::string(""))}),
                    [this](const PropertyList& p) -> ToolResult {
                        return lessons_.Start(p["lesson"].value<std::string>());
                    });
        mcp.AddTool("self.lesson.next",
                    "Sang bước tiếp theo của bài học đang học và hiện thẻ mới. Đọc đúng trường say trả về.",
                    PropertyList(), [this](const PropertyList&) -> ToolResult { return lessons_.Next(); });
        mcp.AddTool("self.lesson.answer",
                    "Chấm câu trả lời của bé trong bài học đang học. text: nguyên văn lời bé vừa nói. "
                    "Làm theo trường note trả về.",
                    PropertyList({Property("text", kPropertyTypeString)}),
                    [this](const PropertyList& p) -> ToolResult {
                        return lessons_.Answer(p["text"].value<std::string>());
                    });
        mcp.AddTool("self.lesson.repeat", "Hiện lại thẻ và nhắc lại bước học hiện tại khi bé muốn nghe lại.",
                    PropertyList(), [this](const PropertyList&) -> ToolResult { return lessons_.Repeat(); });
        mcp.AddTool("self.lesson.stop", "Dừng bài học, màn hình về khuôn mặt robot. Dùng khi bé muốn nghỉ.",
                    PropertyList(), [this](const PropertyList&) -> ToolResult { return lessons_.Stop(); });
    }
#endif

    void InitializeTools() {
        if (face_display_ == nullptr) {
            return;
        }
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.screen.set_face_style",
                    "Đổi kiểu mặt trên màn OLED của trợ lý. Change the face shown on the OLED screen. "
                    "style: block (mắt khối), cartoon (mặt hoạt hình), kitty (mặt mèo nhỏ), pixel (mắt pixel)",
                    PropertyList({Property("style", kPropertyTypeString)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto name = properties["style"].value<std::string>();
                        face::Style style;
                        if (!face::StyleFromName(name.c_str(), &style)) {
                            return std::unexpected("style must be block, cartoon, kitty or pixel");
                        }
                        auto c = face_display_->GetConfig();
                        c.style = style;
                        face_display_->SetConfig(c);
                        return true;
                    });
        mcp.AddTool("self.screen.show_settings_qr",
                    "Hiện mã QR trên màn hình để người dùng quét bằng điện thoại và mở trang cài đặt / quản lý "
                    "của robot (đổi mặt, độ sáng, phát nhạc, micro điện thoại). Dùng khi người dùng xin mã QR, "
                    "link hoặc địa chỉ trang cài đặt, trang cấu hình, trang quản lý. Điện thoại phải dùng cùng "
                    "WiFi với robot. Mã hiện 15 giây, chạm cảm biến để tắt. "
                    "Show a QR code that opens the robot's settings web page.",
                    PropertyList(),
                    [this](const PropertyList&) -> ToolResult {
                        std::string ip = GetStationIp();
                        if (!ShowSettingsQr(ip)) {
                            return std::unexpected("Robot chưa kết nối WiFi");
                        }
                        return "Đã hiện mã QR trên màn hình. Trang cài đặt: http://" + ip;
                    });
        mcp.AddTool("self.screen.set_idle_clock",
                    "Bật hoặc tắt đồng hồ hiện trên màn khi trợ lý rảnh. Turn the idle clock on or off.",
                    PropertyList({Property("enabled", kPropertyTypeBoolean)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto c = face_display_->GetConfig();
                        c.clock = properties["enabled"].value<bool>();
                        face_display_->SetConfig(c);
                        return true;
                    });
        mcp.AddTool("self.screen.set_brightness",
                    "Đặt độ sáng màn OLED từ 1 đến 100. Set the OLED screen brightness (1-100).",
                    PropertyList({Property("brightness", kPropertyTypeInteger, 1, 100)}),
                    [this](const PropertyList& properties) -> ToolResult {
                        auto c = face_display_->GetConfig();
                        c.brightness = properties["brightness"].value<int>();
                        face_display_->SetConfig(c);
                        return true;
                    });
    }

    void OnWifiConnected() {
        if (!web_mic_server_.started() && !web_mic_server_.Start()) {
            return;
        }
        StartMdns();
        AnnounceWebMicAddress();
    }

    static gpio_num_t TouchPin() {
#if CONFIG_AIMAKER_ROBOT
        int pin = RobotPins::Load().touch;  // the robot's pins can be changed on the settings page
        return pin < 0 ? GPIO_NUM_NC : static_cast<gpio_num_t>(pin);
#else
        return TOUCH_BUTTON_GPIO;
#endif
    }

public:
    AiMakerS3WebMicBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        touch_button_(TouchPin(), true),  // TTP223 is active high
        audio_codec_(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, HW_PIN(spk_bclk, AUDIO_I2S_SPK_GPIO_BCLK),
                     HW_PIN(spk_lrc, AUDIO_I2S_SPK_GPIO_LRCK), HW_PIN(spk_din, AUDIO_I2S_SPK_GPIO_DOUT),
                     HW_PIN(mic_sck, AUDIO_I2S_MIC_GPIO_SCK), HW_PIN(mic_ws, AUDIO_I2S_MIC_GPIO_WS),
                     HW_PIN(mic_sd, AUDIO_I2S_MIC_GPIO_DIN)),
        web_mic_server_(&audio_codec_) {
        ESP_LOGI(TAG, "%s firmware v%s", PRODUCT_NAME, PRODUCT_VERSION);
        // Hop den + lenh "diag" cho trang heybot.store/kiem-tra
        aimaker_diag::Start(PRODUCT_NAME, PRODUCT_VERSION, [this](cJSON* x) {
            cJSON_AddStringToObject(x, "screen", display_kind_.c_str());
            cJSON_AddStringToObject(x, "screen_set", Settings("disp").GetString("type", CONFIG_AIMAKER_DISPLAY_DEFAULT).c_str());
            cJSON_AddBoolToObject(x, "oled_i2c", oled_found_);
        });
        LoadName();
        // Chon man: cai dat "disp"/"type" = auto | sh1106 | ssd1306 | tft | tft144 | tft240.
        // auto: co OLED tren I2C thi tu phan biet SH1106/SSD1306, khong co OLED thi (kit) dung man mau.
        {
            std::string type = Settings("disp").GetString("type", CONFIG_AIMAKER_DISPLAY_DEFAULT);
#if CONFIG_AIMAKER_ROBOT
            // Robot: man mau dung chung chan SDA/SCL voi OLED nen khong mo I2C; auto van la OLED.
            if (type == "tft" || type == "tft144" || type == "tft240") {
                InitializeTft(type);
            } else {
                InitializeDisplayI2c();
#else
            InitializeDisplayI2c();
            if (type == "tft" || type == "tft144" || type == "tft240" || (type == "auto" && !oled_found_)) {
                InitializeTft(type == "auto" ? std::string("tft") : type);
            } else {
#endif

#if CONFIG_AIMAKER_ROBOT && !CONFIG_OLED_SSD1306_128X64
                // Robot ban SH1106: shop chi ban OLED 1.3" nen khong do (do loi khi day long -> nhieu man).
                // Chi chay SSD1306 khi chon tay trong Cai dat hoac nap ban SSD1306.
                bool sh1106 = type != "ssd1306";
#else
                bool sh1106 = type == "sh1106" || (type != "ssd1306" && (!oled_found_ || DetectSh1106()));
#endif
                InitializeSsd1306Display(sh1106);
            }
            ESP_LOGI(TAG, "Display: setting %s -> %s", type.c_str(), display_kind_.c_str());
        }
        InitializeButtons();
        if (face_display_ != nullptr) {
            face_display_->SetChatListener([this](const char* role, const char* content) {
                AddChat(std::strcmp(role, "user") == 0, content);
            });
        }
        InitializeTools();
#if CONFIG_AIMAKER_LESSONS
        InitializeLessons();
#endif
        InitializeMusic();
#if CONFIG_AIMAKER_ROBOT
        InitializeRobot();
#endif
        web_mic_server_.SetCommandHandler([this](const std::string& text) { return HandleCommand(text); });
#if CONFIG_HEAP_POISONING_COMPREHENSIVE
        // Diagnostic builds only: catch heap corruption close to when it happens.
        xTaskCreate(
            [](void*) {
                while (true) {
                    vTaskDelay(pdMS_TO_TICKS(500));
                    if (!heap_caps_check_integrity(MALLOC_CAP_INTERNAL, true)) {
                        ESP_LOGE("HeapCheck", "internal heap corrupted");
                        abort();
                    }
                }
            },
            "heap_check", 4096, nullptr, 1, nullptr);
#endif
    }

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

#if CONFIG_AIMAKER_ROBOT
    // Lets the assistant answer "còn bao nhiêu pin?".
    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (battery_ == nullptr) return false;
        level = battery_->GetBatteryLevel();
        charging = battery_->IsCharging();
        discharging = !charging;
        return true;
    }
#endif

    virtual AudioCodec* GetAudioCodec() override {
        return &audio_codec_;
    }

    // USB-powered desk board: never use deep Wi‑Fi sleep (LOW_POWER /
    // WIFI_PS_MAX_MODEM) — it misses mDNS so aimaker.local stops resolving.
    // Idle stays at BALANCED (MIN_MODEM). Music/radio needs PERFORMANCE
    // (WIFI_PS_NONE); refuse demotions while MusicPlayer::keep_wifi_awake()
    // because Application often sets LOW_POWER when the chat channel closes.
    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (music_.keep_wifi_awake() && level != PowerSaveLevel::PERFORMANCE) {
            level = PowerSaveLevel::PERFORMANCE;
        } else if (level == PowerSaveLevel::LOW_POWER) {
            level = PowerSaveLevel::BALANCED;
        }
        WifiBoard::SetPowerSaveLevel(level);
    }

    // Start the web microphone page as soon as Wi-Fi is up, then pass the
    // event on to the application unchanged.
    virtual void SetNetworkEventCallback(NetworkEventCallback callback) override {
        WifiBoard::SetNetworkEventCallback(
            [this, callback = std::move(callback)](NetworkEvent event, const std::string& data) {
                if (event == NetworkEvent::Connected) {
                    OnWifiConnected();
                }
                if (callback) {
                    callback(event, data);
                }
            });
    }

    virtual Display* GetDisplay() override {
        return display_;
    }
};

DECLARE_BOARD(AiMakerS3WebMicBoard);
