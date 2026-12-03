// AI Maker S3 CAM Robot: xe 2 banh co camera, mat robot tren TFT 1.8", chu tren OLED 0.91",
// cam bien TOF050C, 4 LED, cham TTP223. Chan xem config.h.

#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "web_mic_codec.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "settings.h"
#include "esp32_camera.h"
#include "led/gpio_led.h"
#include "led/led.h"
#include "backlight.h"

#include "car_display.h"
#include "oled13_car_display.h"
#if CONFIG_AIMAKER_ROBOT_OLED13
#include <esp_lcd_panel_sh1106.h>
using RobotDisplay = Oled13CarDisplay;   // mat tren OLED 1.3" SH1106 (I2C 38/21)
static constexpr const char* kScreenName = "oled13";
#else
using RobotDisplay = CarDisplay;         // mat tren man mau SPI
static constexpr const char* kScreenName = ROBOT_TFT240 ? "tft240" : ROBOT_TFT144 ? "tft144" : "tft18";
#endif
#include "car_motor.h"
#include "robot_mood.h"
#include "car_tof.h"
#include "car_web.h"
// Huong/do lech luu rieng cho tung loai man (doi man 1.8 <-> 1.44 khong lay nham so)
#if ROBOT_TFT240
#define LCD_KEY(k) k "240"
#elif ROBOT_TFT144
#define LCD_KEY(k) k "144"
#else
#define LCD_KEY(k) k
#endif
#if ROBOT_TFT144_PROBE
#include "tft_probe.h"
#endif
#include "music_player.h"
#include "robot_led.h"
#include "weather.h"
#include "radio_client.h"
#include "assets/lang_config.h"
#include "system_info.h"
#include "aimaker_diag.h"
#include "wifi_manager.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_netif.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>
#include <mdns.h>
#include <algorithm>
#include <cstring>

#include <esp_log.h>
#include <esp_system.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>

#define TAG "AimakerS3CamRobot"

class AimakerS3CamRobot : public WifiBoard {
private:
    Button boot_button_;
    RobotDisplay* display_ = nullptr;
    Esp32Camera* camera_ = nullptr;
    CarMotor* car_ = nullptr;
    CarTof* tof_ = nullptr;
    CarWeb web_;
    MusicPlayer music_;
    RobotLed led_;   // 2 LED tren GPIO43 (chung chan TX cong COM)
    std::string name_, hostname_;
    bool mdns_started_ = false;

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_CLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = DISPLAY_PCLK_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;  // NC: RES noi 3V3, reset bang lenh
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
        // Bat cong tac (nguon pin + mach tang ap len cham, RES noi cung 3V3): chip man chua tu reset xong
        // khi ESP da gui lenh -> man trang, phai an reset moi len. Cho nguon on dinh roi reset bang lenh 2 lan.
        {
            const esp_reset_reason_t rr = esp_reset_reason();
            if (rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT) vTaskDelay(pdMS_TO_TICKS(300));
        }
        for (int i = 0; i < 2; i++) {
            esp_lcd_panel_reset(panel);
            // RES noi 3V3 nen chi reset bang lenh: ST7789 can 120 ms sau reset moi nhan lenh tiep,
            // gui som thi man bo qua lenh huong (MADCTL) -> ve sai cho, man soc rac sau khi khoi dong lai
            vTaskDelay(pdMS_TO_TICKS(150));
        }
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
#if ROBOT_TFT144_PROBE
        esp_lcd_panel_disp_on_off(panel, true);
        tft_probe::Run(panel, 3);
        esp_lcd_panel_set_gap(panel, 0, 0);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
#endif

        // Mat robot chi dep tren nen den: luon dung theme toi (NVS co the con "light"
        // tu firmware khac nap truoc do)
        {
            Settings settings("display", true);
            if (settings.GetString("theme", "") != "dark") {
                settings.SetString("theme", "dark");
            }
        }
        // Do lech cua man (moi xuong dan kinh lech khac nhau): dat o panel, chinh duoc tren web
        lcd_panel_ = panel;
        {
            Settings st("disp");
            lcd_gx_ = st.GetInt(LCD_KEY("gx"), DISPLAY_OFFSET_X);
            lcd_gy_ = st.GetInt(LCD_KEY("gy"), DISPLAY_OFFSET_Y);
            lcd_rot_ = st.GetInt(LCD_KEY("rot"), DISPLAY_ROT);
        }
        ApplyLcdRot();
        esp_lcd_panel_set_gap(panel, lcd_gx_, lcd_gy_);
#if !CONFIG_AIMAKER_ROBOT_OLED13
        display_ = new CarDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT, 0, 0,
                                  DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
#endif
    }

    void InitializeCamera() {
        camera_config_t config = {};
        config.pin_d0 = CAMERA_PIN_D0;
        config.pin_d1 = CAMERA_PIN_D1;
        config.pin_d2 = CAMERA_PIN_D2;
        config.pin_d3 = CAMERA_PIN_D3;
        config.pin_d4 = CAMERA_PIN_D4;
        config.pin_d5 = CAMERA_PIN_D5;
        config.pin_d6 = CAMERA_PIN_D6;
        config.pin_d7 = CAMERA_PIN_D7;
        config.pin_xclk = CAMERA_PIN_XCLK;
        config.pin_pclk = CAMERA_PIN_PCLK;
        config.pin_vsync = CAMERA_PIN_VSYNC;
        config.pin_href = CAMERA_PIN_HREF;
        config.pin_sccb_sda = CAMERA_PIN_SIOD;
        config.pin_sccb_scl = CAMERA_PIN_SIOC;
        config.sccb_i2c_port = 0;
        config.pin_pwdn = CAMERA_PIN_PWDN;
        config.pin_reset = CAMERA_PIN_RESET;
        config.xclk_freq_hz = XCLK_FREQ_HZ;
        // LEDC: camera T3/CH7, LED T1/CH6, dong co T2/CH2-5
        config.ledc_timer = LEDC_TIMER_3;
        config.ledc_channel = LEDC_CHANNEL_7;
        config.pixel_format = PIXFORMAT_RGB565;
        config.frame_size = FRAMESIZE_VGA;
        config.jpeg_quality = 12;
        config.fb_count = 2;  // 1 cho AI chup anh, 1 cho trang web
        config.fb_location = CAMERA_FB_IN_PSRAM;
        config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
        camera_ = new Esp32Camera(config);
        // Khong nhan camera (chua cam / cam long): bo han, de AI khong co cong cu chup anh,
        // khong mo cong 81 (tiet kiem socket) va trang web / hop den bao dung "khong co camera"
        if (esp_camera_sensor_get() == nullptr) {
            ESP_LOGW(TAG, "Khong co camera (chua cam cap?) - tat chuc nang camera");
            delete camera_;
            camera_ = nullptr;
        }
    }

#if CONFIG_AIMAKER_ROBOT_OLED13
    // OLED 1.3" SH1106 (0x3C) lam man chinh, cung bus voi TOF050C
    void CreateOled13(i2c_master_bus_handle_t bus) {
        esp_lcd_panel_io_i2c_config_t io_config = {};
        io_config.dev_addr = 0x3C;
        io_config.scl_speed_hz = 400 * 1000;
        io_config.control_phase_bytes = 1;
        io_config.dc_bit_offset = 6;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        esp_lcd_panel_io_handle_t io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(bus, &io_config, &io));
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.bits_per_pixel = 1;
        esp_lcd_panel_ssd1306_config_t vendor = {.height = 64};
        panel_config.vendor_config = &vendor;
        ESP_ERROR_CHECK(esp_lcd_new_panel_sh1106(io, &panel_config, &panel));
        esp_lcd_panel_reset(panel);
        if (esp_lcd_panel_init(panel) != ESP_OK) {
            ESP_LOGW(TAG, "OLED 1.3\" khong tra loi (chua noi SDA 38 / SCL 21?)");
        }
        esp_lcd_panel_invert_color(panel, false);
        esp_lcd_panel_disp_on_off(panel, true);
        display_ = new Oled13CarDisplay(io, panel);
    }
#endif

    // Bus I2C rieng (38/21) cho OLED + TOF050C; tao sau camera de camera giu cong I2C cua no
    void InitializeRobotI2c() {
        if (ROBOT_I2C_SDA == GPIO_NUM_NC) {
            ESP_LOGI(TAG, "Legacy LCD wiring: OLED/TOF disabled");
            static CarTof no_tof(nullptr, car_);
            tof_ = &no_tof;
            return;
        }
        // Chan doan: day I2C ranh phai o muc cao (co dien tro keo len). Muc thap = chap GND
        // hoac module chua cap nguon keo day xuong.
        for (gpio_num_t pin : {ROBOT_I2C_SDA, ROBOT_I2C_SCL}) {
            gpio_reset_pin(pin);
            gpio_set_direction(pin, GPIO_MODE_INPUT);
            gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
        }
        vTaskDelay(pdMS_TO_TICKS(2));
        int sda_level = gpio_get_level(ROBOT_I2C_SDA), scl_level = gpio_get_level(ROBOT_I2C_SCL);
        if (sda_level && scl_level) {
            ESP_LOGI(TAG, "I2C idle OK: SDA(GPIO%d)=1 SCL(GPIO%d)=1", ROBOT_I2C_SDA, ROBOT_I2C_SCL);
        } else {
            ESP_LOGW(TAG, "I2C line stuck LOW: SDA(GPIO%d)=%d SCL(GPIO%d)=%d - check wiring/power",
                     ROBOT_I2C_SDA, sda_level, ROBOT_I2C_SCL, scl_level);
        }

        i2c_master_bus_config_t cfg = {};
        cfg.i2c_port = (i2c_port_t)-1;  // tu chon cong con trong
        cfg.sda_io_num = ROBOT_I2C_SDA;
        cfg.scl_io_num = ROBOT_I2C_SCL;
        cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        cfg.glitch_ignore_cnt = 7;
        cfg.flags.enable_internal_pullup = 1;
        i2c_master_bus_handle_t bus = nullptr;
        if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) {
            ESP_LOGW(TAG, "Robot I2C bus init failed");
            bus = nullptr;
        } else {
            std::string found;
            for (uint16_t a = 0x08; a < 0x78; a++) {
                if (i2c_master_probe(bus, a, 20) == ESP_OK) {
                    char b[8];
                    snprintf(b, sizeof(b), " 0x%02X", a);
                    found += b;
                }
            }
            ESP_LOGI(TAG, "I2C scan (SDA %d, SCL %d):%s", ROBOT_I2C_SDA, ROBOT_I2C_SCL,
                     found.empty() ? " nothing" : found.c_str());
#if CONFIG_AIMAKER_ROBOT_OLED13
            CreateOled13(bus);
#else
            display_->AttachOled(bus);
#endif
        }
        static CarTof tof(bus, car_);
        tof_ = &tof;
    }

    // ------------------------------------------------------------------ trang web
    // Ten tro ly (tu danh thuc) dong goi trong assets; cai dau la mac dinh
    static constexpr const char* kWakeModels[][2] = {
        {"wn9_hilili_tts", "Hi Lily"}, {"wn9_hiesp", "Hi ESP"}, {"wn9_hijason_tts2", "Hi Jason"}};

    static std::string PrintAndFree(cJSON* j) {
        char* text = cJSON_PrintUnformatted(j);
        std::string out = text != nullptr ? text : "";
        cJSON_free(text);
        cJSON_Delete(j);
        return out;
    }
    static std::string Error(const char* msg) {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "error");
        cJSON_AddStringToObject(j, "message", msg);
        return PrintAndFree(j);
    }
    static void RestartSoon() {
        xTaskCreate([](void*) { vTaskDelay(pdMS_TO_TICKS(1000)); esp_restart(); }, "restart", 2048, nullptr, 1,
                    nullptr);
    }
    static std::string StationIp() {
        esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip = {};
        if (netif == nullptr || esp_netif_get_ip_info(netif, &ip) != ESP_OK || ip.ip.addr == 0) return "";
        char buf[16];
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip.ip));
        return buf;
    }
    static bool ValidHostname(const std::string& h) {
        if (h.empty() || h.size() > 24 || h.front() == '-' || h.back() == '-') return false;
        for (char c : h) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
        }
        return true;
    }

    void LoadName() {
        Settings s("device", false);
        name_ = s.GetString("name", "Robo");
        hostname_ = s.GetString("host", "robot");
    }

    void StartMdns() {
        if (mdns_started_) return;
        if (mdns_init() != ESP_OK) {
            ESP_LOGE(TAG, "mDNS init failed");
            return;
        }
        mdns_hostname_set(hostname_.c_str());
        mdns_instance_name_set(name_.c_str());
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
        mdns_started_ = true;
        ESP_LOGI(TAG, "Web page: http://%s.local", hostname_.c_str());
    }

    void OnWifiConnected() {
        if (!web_.Start()) return;
        StartMdns();
        std::string ip = StationIp();
        if (!ip.empty()) {
            ESP_LOGI(TAG, "Web page: http://%s", ip.c_str());
            Application::GetInstance().Schedule([this, ip]() {
                display_->ShowNotification("Trang quản lý: " + ip, 8000);
            });
        }
    }

    cJSON* RobotJson() {
        CarMotor::Config c = car_->GetConfig();
        CarTof::Config t = tof_->GetConfig();
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "robot");
        cJSON_AddNumberToObject(j, "speed", c.speed);
        cJSON_AddBoolToObject(j, "inv_l", c.invert_left);
        cJSON_AddBoolToObject(j, "inv_r", c.invert_right);
        cJSON_AddBoolToObject(j, "swap", c.swap_sides);
        cJSON_AddNumberToObject(j, "gest", c.gestures);
        cJSON_AddBoolToObject(j, "mdance", c.music_dance);
        cJSON_AddBoolToObject(j, "sensor", tof_->present());
        cJSON_AddNumberToObject(j, "dist", tof_->distance_mm());
        cJSON_AddNumberToObject(j, "stops", tof_->guard_stops());
        cJSON_AddNumberToObject(j, "guard", t.mode);
        cJSON_AddNumberToObject(j, "obst_mm", t.obstacle_mm);
        cJSON_AddNumberToObject(j, "edge_mm", t.edge_mm);
        return j;
    }

    cJSON* FaceJson() {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "face");
        cJSON_AddStringToObject(j, "style", CarDisplay::StyleNameOf(display_->GetFaceStyle()));
        cJSON_AddStringToObject(j, "color", face::ColorName(display_->GetFaceColor()));
        cJSON_AddStringToObject(j, "size", face::SizeName(display_->GetFaceSize()));
        cJSON_AddBoolToObject(j, "status_bar", display_->GetStatusBar());
#if !CONFIG_AIMAKER_ROBOT_OLED13
        cJSON_AddStringToObject(j, "idle_bg", wallpaper::KindName(display_->GetIdleBg()));
        cJSON* bgs = cJSON_AddArrayToObject(j, "idle_bgs");
        for (int k = 0; k < wallpaper::Count(); k++) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", wallpaper::KindName(k));
            cJSON_AddStringToObject(o, "name", wallpaper::KindLabel(k));
            cJSON_AddItemToArray(bgs, o);
        }
#endif
        cJSON* list = cJSON_AddArrayToObject(j, "styles");
        for (int k = 0; k < CarDisplay::StyleCount(); k++) {
            int i = (k + face::kStyleCount) % CarDisplay::StyleCount();   // mat OLED dung dau
            cJSON_AddItemToArray(list, cJSON_CreateString(CarDisplay::StyleNameOf(i)));
        }
        return j;
    }

    std::string StatusReply() {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "status");
        cJSON_AddStringToObject(j, "name", name_.c_str());
        cJSON_AddStringToObject(j, "host", hostname_.c_str());
        cJSON_AddStringToObject(j, "product", PRODUCT_NAME);
        cJSON_AddStringToObject(j, "version", PRODUCT_VERSION);
        cJSON_AddStringToObject(j, "ip", StationIp().c_str());
        auto& wifi = WifiManager::GetInstance();
        cJSON_AddNumberToObject(j, "rssi", wifi.IsConnected() ? wifi.GetRssi() : 0);
        cJSON_AddStringToObject(j, "ssid", wifi.IsConnected() ? wifi.GetSsid().c_str() : "");
        cJSON_AddNumberToObject(j, "volume", GetAudioCodec()->output_volume());
        cJSON_AddNumberToObject(j, "state", Application::GetInstance().GetDeviceState());
        cJSON_AddNumberToObject(j, "chat_ver", display_->ChatVersion());
        cJSON_AddStringToObject(j, "ota_url", Settings("wifi").GetString("ota_url").c_str());
        cJSON_AddStringToObject(j, "mac", SystemInfo::GetMacAddress().c_str());
        cJSON_AddBoolToObject(j, "camera", camera_ != nullptr);
        cJSON_AddNumberToObject(j, "cam_rot", cam_rot_);
        cJSON_AddNumberToObject(j, "lcd_gx", lcd_gx_);
        cJSON_AddNumberToObject(j, "lcd_gy", lcd_gy_);
        cJSON_AddNumberToObject(j, "lcd_rot", lcd_rot_);
        cJSON_AddNumberToObject(j, "heap", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddStringToObject(j, "style", CarDisplay::StyleNameOf(display_->GetFaceStyle()));
        cJSON_AddStringToObject(j, "color", face::ColorName(display_->GetFaceColor()));
        std::string wake = Settings("wake").GetString("model", kWakeModels[0][0]);
        cJSON_AddStringToObject(j, "wake", wake.c_str());
        cJSON* wakes = cJSON_AddArrayToObject(j, "wakes");
        for (const auto& w : kWakeModels) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", w[0]);
            cJSON_AddStringToObject(o, "name", w[1]);
            cJSON_AddItemToArray(wakes, o);
        }
        cJSON_AddItemToObject(j, "r", RobotJson());
        cJSON_AddItemToObject(j, "music", MusicStatusJson());
        cJSON_AddNumberToObject(j, "nr", Settings("audio").GetInt("nr", 0));
        return PrintAndFree(j);
    }

    std::string ChatReply() {
        int ver = 0;
        auto lines = display_->GetChat(&ver);
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "chat");
        cJSON_AddNumberToObject(j, "ver", ver);
        cJSON* arr = cJSON_AddArrayToObject(j, "lines");
        for (const auto& l : lines) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddBoolToObject(o, "u", l.user);
            cJSON_AddStringToObject(o, "t", l.text.c_str());
            cJSON_AddItemToArray(arr, o);
        }
        return PrintAndFree(j);
    }

    // Lenh JSON tu trang web. Moi lenh tra ve JSON co "type" (chuoi rong = khong tra loi).
    std::string HandleCommand(const std::string& text) {
        cJSON* root = cJSON_Parse(text.c_str());
        if (root == nullptr) return Error("bad json");
        cJSON* c = cJSON_GetObjectItem(root, "cmd");
        std::string cmd = cJSON_IsString(c) ? c->valuestring : "";
        std::string reply = HandleCommand(cmd, root);
        cJSON_Delete(root);
        return reply;
    }

    std::string HandleCommand(const std::string& cmd, cJSON* root) {
        cJSON* v;
        auto str = [root](const char* key) -> std::string {
            cJSON* x = cJSON_GetObjectItem(root, key);
            return cJSON_IsString(x) ? x->valuestring : "";
        };
        auto& app = Application::GetInstance();

        // ---- he thong
        if (cmd == "status") return StatusReply();
        if (cmd == "chat") return ChatReply();
        if (cmd == "chat_clear") { display_->ClearChat(); return ChatReply(); }
        if (cmd == "talk") {   // bat/tat hoi thoai bang micro cua robot
            app.Schedule([&app]() { app.ToggleChatState(); });
            return "{\"type\":\"ok\"}";
        }
        if (cmd == "volume") {
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "v"))) {
                GetAudioCodec()->SetOutputVolume(std::clamp(v->valueint, 0, 100));
            }
            return StatusReply();
        }
        if (cmd == "set_name") {
            std::string n = str("name"), h = str("host");
            if (n.empty() || n.size() > 48 || !ValidHostname(h)) return Error("Tên không hợp lệ");
            name_ = n;
            hostname_ = h;
            Settings s("device", true);
            s.SetString("name", name_);
            s.SetString("host", hostname_);
            if (mdns_started_) {
                mdns_hostname_set(hostname_.c_str());
                mdns_instance_name_set(name_.c_str());
            }
            return StatusReply();
        }
        if (cmd == "set_wake") {
            std::string m = str("model");
            bool known = false;
            for (const auto& w : kWakeModels) known = known || m == w[0];
            if (!known) return Error("Tên trợ lý không hợp lệ");
            Settings("wake", true).SetString("model", m);
            RestartSoon();
            return "{\"type\":\"ok\"}";
        }
        if (cmd == "set_ota") {   // url rong = quay ve xiaozhi.me mac dinh
            std::string url = str("url");
            bool ok = url.empty() ||
                      (url.size() < 200 && (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0));
            if (!ok) return Error("Địa chỉ server không hợp lệ");
            Settings s("wifi", true);
            if (url.empty()) s.EraseKey("ota_url"); else s.SetString("ota_url", url);
            RestartSoon();
            return "{\"type\":\"ok\"}";
        }
        if (cmd == "show_qr") { ShowSettingsQr(); return "{\"type\":\"ok\"}"; }
        if (cmd == "reboot") { RestartSoon(); return "{\"type\":\"ok\"}"; }
        if (cmd == "cam_rot") {
            cJSON* r = cJSON_GetObjectItem(root, "rot");
            if (!cJSON_IsNumber(r)) return Error("thiếu rot");
            ApplyCameraRotation(r->valueint);
            Settings("cam", true).SetInt("rot", cam_rot_);
            return StatusReply();
        }
        if (cmd == "lcd_gap") {   // can man: {dx,dy} hoac {gx,gy}, luu NVS, to do phan RAM ngoai man
            cJSON* gx = cJSON_GetObjectItem(root, "gx");
            cJSON* gy = cJSON_GetObjectItem(root, "gy");
            cJSON* dx = cJSON_GetObjectItem(root, "dx");
            cJSON* dy = cJSON_GetObjectItem(root, "dy");
            int nx = cJSON_IsNumber(gx) ? gx->valueint : lcd_gx_ + (cJSON_IsNumber(dx) ? dx->valueint : 0);
            int ny = cJSON_IsNumber(gy) ? gy->valueint : lcd_gy_ + (cJSON_IsNumber(dy) ? dy->valueint : 0);
            cJSON* rot = cJSON_GetObjectItem(root, "rot");
            if (cJSON_IsNumber(rot)) {   // xoay 90 do: 0..3, -1 = theo config.h
                lcd_rot_ = rot->valueint < 0 ? -1 : rot->valueint % 4;
                // Man chu nhat: chi lat 180 do (giu nguyen ngang/doc de LVGL khong sai kich thuoc)
                if (DISPLAY_WIDTH != DISPLAY_HEIGHT && lcd_rot_ >= 0 && (lcd_rot_ % 2) != (DISPLAY_SWAP_XY ? 1 : 0))
                    lcd_rot_ = (lcd_rot_ + 1) % 4;
                // Doi huong ma khong gui gx/gy: dung do lech chuan cua huong do
                static const int kGap[4][2] = DISPLAY_GAP_TABLE;
                if (lcd_rot_ >= 0 && !cJSON_IsNumber(gx) && !cJSON_IsNumber(gy)) {
                    nx = kGap[lcd_rot_][0];
                    ny = kGap[lcd_rot_][1];
                }
                Settings("disp", true).SetInt(LCD_KEY("rot"), lcd_rot_);
            }
            ApplyLcdGap(std::clamp(nx, 0, ROBOT_TFT240 ? 80 : 40), std::clamp(ny, 0, ROBOT_TFT240 ? 80 : 40));
            return StatusReply();
        }
        if (cmd == "set_nr") {   // loc tieng on micro 0/1/2, ap dung sau khi khoi dong lai
            cJSON* lv = cJSON_GetObjectItem(root, "level");
            if (!cJSON_IsNumber(lv) || lv->valueint < 0 || lv->valueint > 2) return Error("Mức lọc không hợp lệ");
            Settings("audio", true).SetInt("nr", lv->valueint);
            RestartSoon();
            return "{\"type\":\"ok\"}";
        }
        if (cmd == "wifi_reset") {
            app.Schedule([this]() { EnterWifiConfigMode(); });
            return "{\"type\":\"ok\"}";
        }

        // ---- mat
        if (cmd == "face_get") return PrintAndFree(FaceJson());
        if (cmd == "weather") {   // {"cmd":"weather","city":"hanoi"} (bo trong = chi doc)
            std::string c = str("city");
            if (!c.empty() && !weather::Service::Get().SetCity(c)) return Error("Không có thành phố này");
            std::string w = weather::Service::Get().Json();
            std::string cities = "[";
            for (int i = 0; i < weather::kCityCount; i++) {
                if (i) cities += ",";
                cities += std::string("{\"id\":\"") + weather::kCities[i].id + "\",\"name\":\"" + weather::kCities[i].name + "\"}";
            }
            cities += "]";
            return "{\"type\":\"weather\",\"cities\":" + cities + ",\"data\":" + w + "}";
        }
        if (cmd == "led") {   // {"cmd":"led","mode":"auto|on|off|alert","pin":"auto|log|led"} (bo trong = chi doc)
            int m = RobotLed::ModeFromName(str("mode").c_str());
            if (m >= 0) led_.SetMode(m);
            int pn = RobotLed::PinFromName(str("pin").c_str());
            if (pn >= 0) led_.SetPin(pn);
            return PrintAndFree(LedJson());
        }
        if (cmd == "face_set") {
            std::string style = str("style"), color = str("color"), size = str("size");
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "status_bar"))) display_->SetStatusBar(cJSON_IsTrue(v));
#if !CONFIG_AIMAKER_ROBOT_OLED13
            std::string bg = str("idle_bg");
            if (!bg.empty()) {
                int k = wallpaper::KindFromName(bg.c_str());
                if (k < 0) return Error("Hình nền không hợp lệ");
                display_->SetIdleBg(k);
                if (k > 0) display_->PreviewIdle(8000);   // chon xong cho xem ngay 8 giay
            }
#endif
            if (!size.empty()) {
                int z = face::SizeFromName(size.c_str());
                if (z < 0) return Error("Cỡ mắt không hợp lệ");
                display_->SetFaceSize(z);
            }
            if (!style.empty()) {
                int st = CarDisplay::StyleFromNameAll(style.c_str());
                if (st < 0) return Error("Kiểu mắt không hợp lệ");
                display_->SetFaceStyle(st);
            }
            if (!color.empty()) {
                int co = face::ColorFromName(color.c_str());
                if (co < 0) return Error("Màu không hợp lệ");
                display_->SetFaceColor(co);
            }
            return PrintAndFree(FaceJson());
        }
#if !CONFIG_AIMAKER_ROBOT_OLED13
        if (cmd == "idle_preview") { display_->PreviewIdle(10000); return "{\"type\":\"ok\"}"; }
#endif
        if (cmd == "preview") {
            std::string mood = str("mood");
            if (!mood.empty()) {
                display_->PreviewExpression(mood.c_str());
                car_->Gesture(face::ExprFromEmotion(mood.c_str()));   // thu ca cu dong
            }
            return "{\"type\":\"ok\"}";
        }

        // ---- nhac
        if (cmd.rfind("music_", 0) == 0) return HandleMusicCommand(cmd, root);

        // ---- xe
        if (cmd == "mood") {   // {"cmd":"mood"} doc; {"cmd":"mood","reset":true} choi lai tu dau
            if (cJSON_IsTrue(cJSON_GetObjectItem(root, "reset"))) RobotMood::Get().Reset();
            return RobotMood::Get().Json();
        }
        if (cmd == "robot_drive") {   // giu nut: trang gui lai moi 150 ms, het 400 ms thi tu dung
            RobotMood::Get().Poke(0.05f);   // lai xe cung tinh la choi voi robot
            cJSON* l = cJSON_GetObjectItem(root, "l");
            cJSON* r = cJSON_GetObjectItem(root, "r");
            if (cJSON_IsNumber(l) && cJSON_IsNumber(r)) {
                int sp = car_->GetConfig().speed;
                car_->Drive(std::clamp(l->valueint, -1, 1) * sp, std::clamp(r->valueint, -1, 1) * sp, 400);
            }
            return "";
        }
        if (cmd == "robot_stop") { car_->Stop(); return PrintAndFree(RobotJson()); }
        if (cmd == "robot_dance") { car_->Dance(str("name")); return PrintAndFree(RobotJson()); }
        if (cmd == "robot_get") return PrintAndFree(RobotJson());
        if (cmd == "robot_set") {
            CarMotor::Config mc = car_->GetConfig();
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "speed"))) mc.speed = v->valueint;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "inv_l"))) mc.invert_left = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "inv_r"))) mc.invert_right = cJSON_IsTrue(v);
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "swap"))) mc.swap_sides = cJSON_IsTrue(v);
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "gest"))) mc.gestures = v->valueint;
            if (cJSON_IsBool(v = cJSON_GetObjectItem(root, "mdance"))) mc.music_dance = cJSON_IsTrue(v);
            car_->SetConfig(mc);
            CarTof::Config tc = tof_->GetConfig();
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "guard"))) tc.mode = v->valueint;
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "obst_mm"))) tc.obstacle_mm = v->valueint;
            if (cJSON_IsNumber(v = cJSON_GetObjectItem(root, "edge_mm"))) tc.edge_mm = v->valueint;
            tof_->SetConfig(tc);
            return PrintAndFree(RobotJson());
        }
        return Error("unknown cmd");
    }

    // ------------------------------------------------------------------ nhac (ZingMP3, radio VOV)
    void InitializeMusic() {
        music_.SetLevelCallback([this](float level) {
            display_->SetMusicLevel(level);
            car_->MusicBeat(level);   // lac lu theo nhip
            led_.SetMusicLevel(level);
        });
        music_.SetStateCallback([this](bool playing, const std::string& title) {
            if (playing) {   // man hinh phat nhac: ten bai, ca si, thoi luong
                auto st = music_.GetStatus();
                display_->SetMusicInfo(st.song.empty() ? title : st.song, st.artists, st.live ? "Radio" : "ZingMP3",
                                       st.position, st.count, st.duration, st.live);
            }
            display_->SetMusic(playing, title);
            // Wi‑Fi hold is owned by MusicPlayer::HoldWifi (PERFORMANCE while
            // searching/streaming). Reinforce here when a song actually starts.
            if (playing) SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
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
            display_->ShowNotification(error, 8000);
            return std::unexpected(error);
        }
        if (!music_.PlayLive(radio::StreamUrl(*channel), channel->name, &title, &error)) return MusicError(error);
        return "Sẽ phát " + std::string(channel->name) + " trực tiếp. " +
               (note.empty() ? "" : note + " (Hãy nhắc người dùng điều này.) ") +
               "Hãy nói thật ngắn gọn rồi dừng để radio phát.";
    }

    ToolResult MusicError(const std::string& error) {
        display_->ShowNotification("Lỗi nhạc: " + error, 8000);
        return std::unexpected("Không phát được nhạc trên ZingMP3: " + error);
    }

    cJSON* MusicStatusJson() {
        MusicPlayer::Status st = music_.GetStatus();
        cJSON* r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "playing", st.playing);
        cJSON_AddStringToObject(r, "title", st.title.c_str());
        cJSON_AddNumberToObject(r, "position", st.position);
        cJSON_AddNumberToObject(r, "count", st.count);
        cJSON_AddStringToObject(r, "next", st.next.c_str());
        cJSON_AddStringToObject(r, "error", st.error.c_str());
        return r;
    }

    //   {"cmd":"music_play","q":"Lạc trôi"}  {"cmd":"music_chart","chart":"top"|"new"}
    //   {"cmd":"music_skip","delta":1}  {"cmd":"music_radio","channel":"vov3"}  {"cmd":"music_stop"}
    //   {"cmd":"music_status"}   Tim bai mat vai giay: chay trong task rieng, trang hoi lai bang music_status.
    std::string HandleMusicCommand(const std::string& cmd, cJSON* root) {
        cJSON* v;
        std::string arg;
        if ((v = cJSON_GetObjectItem(root, "q")) && cJSON_IsString(v)) arg = v->valuestring;
        if ((v = cJSON_GetObjectItem(root, "chart")) && cJSON_IsString(v)) arg = v->valuestring;
        if ((v = cJSON_GetObjectItem(root, "channel")) && cJSON_IsString(v)) arg = v->valuestring;
        int delta = (v = cJSON_GetObjectItem(root, "delta")) && cJSON_IsNumber(v) ? v->valueint : 1;
        if (cmd == "music_stop") {
            music_.Stop();
        } else if (cmd == "music_play" || cmd == "music_chart" || cmd == "music_skip" || cmd == "music_radio") {
            struct Job { AimakerS3CamRobot* self; std::string cmd, arg; int delta; };
            auto* job = new Job{this, cmd, arg, delta};
            xTaskCreateWithCaps(   // stack trong PSRAM: RAM trong cua robot mau rat it
                [](void* p) {
                    auto* j = static_cast<Job*>(p);
                    std::string title, error;
                    auto& m = j->self->music_;
                    if (j->cmd == "music_play") m.Play(j->arg, &title, &error);
                    else if (j->cmd == "music_chart")
                        m.PlayChart(j->arg == "new" ? zing::Chart::kNewRelease : zing::Chart::kRealtime, &title,
                                    &error);
                    else if (j->cmd == "music_skip") m.Skip(j->delta, &title, &error);
                    else j->self->PlayRadio(j->arg);
                    delete j;
                    vTaskDeleteWithCaps(nullptr);
                },
                "web_music", 10240, job, 3, nullptr, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        } else if (cmd != "music_status") {
            return Error("unknown cmd");
        }
        cJSON* r = MusicStatusJson();
        cJSON_AddStringToObject(r, "type", "music");
        return PrintAndFree(r);
    }

    // Huong camera theo chieu kim dong ho: 0/90/180/270. 180 = lat ca 2 chieu tren cam bien (anh cho AI cung
    // dung chieu); phan 90 xoay bang phan mem cho trang web.
    int cam_rot_ = 0;
    esp_lcd_panel_handle_t lcd_panel_ = nullptr;
    int lcd_gx_ = 0, lcd_gy_ = 0, lcd_rot_ = -1;
    // Huong man: -1 = theo config.h, 0..3 = bang xoay ST7735 (0: MX|MY, 1: MY|MV, 2: khong, 3: MX|MV)
    void ApplyLcdRot() {
        static const bool kTab[4][3] = {{false, true, true}, {true, false, true}, {false, false, false}, {true, true, false}};
        bool sw = DISPLAY_SWAP_XY, mx = DISPLAY_MIRROR_X, my = DISPLAY_MIRROR_Y;
        if (lcd_rot_ >= 0) { sw = kTab[lcd_rot_][0]; mx = kTab[lcd_rot_][1]; my = kTab[lcd_rot_][2]; }
        esp_lcd_panel_swap_xy(lcd_panel_, sw);
        esp_lcd_panel_mirror(lcd_panel_, mx, my);
    }
    // To do ca RAM man (132x162), dat do lech moi roi ve lai: phan nao con do la con lech.
    void ApplyLcdGap(int gx, int gy, uint16_t fill = 0x00F8) {   // fill: mau to ca RAM man (mac dinh do)
        if (!lcd_panel_) return;
        lcd_gx_ = gx; lcd_gy_ = gy;
        Settings st("disp", true);
        st.SetInt(LCD_KEY("gx"), gx); st.SetInt(LCD_KEY("gy"), gy);
        constexpr int kW = ROBOT_TFT240 ? 320 : 168, kRows = 8;
        auto* buf = (uint16_t*)heap_caps_malloc(kW * kRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        DisplayLockGuard lock(display_);
        if (buf) {
            for (int i = 0; i < kW * kRows; i++) buf[i] = fill;  // 0x00F8 = do (RGB565 dao byte)
            esp_lcd_panel_set_gap(lcd_panel_, 0, 0);
            esp_lcd_panel_swap_xy(lcd_panel_, false);
            esp_lcd_panel_mirror(lcd_panel_, false, false);
            for (int y = 0; y < kW; y += kRows) esp_lcd_panel_draw_bitmap(lcd_panel_, 0, y, kW, y + kRows, buf);
            vTaskDelay(pdMS_TO_TICKS(30));
            ApplyLcdRot();
        }
        esp_lcd_panel_set_gap(lcd_panel_, gx, gy);
        lv_obj_invalidate(lv_screen_active());
        if (buf) heap_caps_free(buf);
    }
    void ApplyCameraRotation(int rot) {
        cam_rot_ = ((rot % 360) + 360) % 360 / 90 * 90;
        if (camera_ != nullptr) {
            bool flip = cam_rot_ >= 180;
            camera_->SetHMirror(flip);
            camera_->SetVFlip(flip);
        }
        web_.SetRotate90(cam_rot_ % 180 == 90);
    }

    void InitializeWeb() {
        LoadName();
        web_.SetCommandHandler([this](const std::string& t) { return HandleCommand(t); });
        web_.SetMicCodec(static_cast<WebMicCodec*>(GetAudioCodec()));
        web_.SetFrameProvider([this](std::vector<uint16_t>* px, int* w, int* h) {
            return display_->CopyFrame(px, w, h);
        });
#if !CONFIG_AIMAKER_ROBOT_OLED13
        // Anh/GIF lam mat: POST /face_img (trang web cat anh cho vua man roi gui len)
        web_.SetImageSink([this](uint16_t* px, size_t bytes, int frames, int ms, const std::string& map,
                                 int listen) -> std::string {
            int m[face::kExprCount];
            bool has_map = false;
            for (int e = 0; e < face::kExprCount; e++) m[e] = -1;
            {   // "0,4,0,2" -> khung cho neutral, happy, sad, angry... (dau phay ngan cach, %2C cung duoc)
                std::string s = map;
                for (size_t p; (p = s.find("%2C")) != std::string::npos;) s.replace(p, 3, ",");
                int e = 0;
                size_t i = 0;
                while (e < face::kExprCount && i < s.size()) {
                    size_t j = s.find(',', i);
                    if (j == std::string::npos) j = s.size();
                    if (j > i) { m[e] = atoi(s.substr(i, j - i).c_str()); has_map = true; }
                    e++;
                    i = j + 1;
                }
            }
            bool ok = display_->SetImageFace(px, bytes, frames, ms, has_map ? m : nullptr, listen);
            char r[96];
            snprintf(r, sizeof(r), "{\"ok\":%s,\"w\":%d,\"h\":%d,\"frames\":%d}", ok ? "true" : "false",
                     display_->width(), display_->height(), ok ? frames : 0);
            return r;
        });
#endif
        web_.SetCameraAvailable(camera_ != nullptr);
        ApplyCameraRotation(Settings("cam").GetInt("rot", 0));
    }

    void InitializeButtons() {
        // TTP223 tren GPIO0 hoat dong nhu nut BOOT: cham de bat/tat hoi thoai.
        // Dang phat nhac thi cham 1 lan dung nhac, cham 2 lan sang bai tiep.
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            RobotMood::Get().Poke(5);   // cham dau: robot vui hon
            if (display_->QrShown()) {   // dang hien ma QR: cham de tat
                display_->HideQr();
                return;
            }
            if (music_.playing()) {
                music_.Stop();
                return;
            }
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        // Cham 2 lan nhanh luc dang (vua) phat nhac: bai tiep theo. Lan cham dau da dung nhac,
        // danh sach bai van giu nen Skip phat tiep bai sau.
        // Giu ~1.5 s: hien ma QR mo trang cai dat (dien thoai cung WiFi quet la vao)
        boot_button_.OnLongPress([this]() { ShowSettingsQr(); });
        boot_button_.OnDoubleClick([this]() {
            if (music_.GetStatus().count > 0) HandleCommand("{\"cmd\":\"music_skip\",\"delta\":1}");
        });
    }

    bool ShowSettingsQr() {
        std::string ip = StationIp();
        if (ip.empty()) {
            display_->ShowNotification("Chưa có WiFi", 3000);
            return false;
        }
        ESP_LOGI(TAG, "Settings QR: http://%s", ip.c_str());
        display_->ShowQr("http://" + ip, 15000);
        display_->ShowNotification(ip, 15000);
        return true;
    }

    cJSON* LedJson() {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "type", "led");
        cJSON_AddStringToObject(j, "mode", RobotLed::ModeName(led_.mode()));
        cJSON_AddStringToObject(j, "pin", RobotLed::PinName(led_.pin()));
        cJSON_AddBoolToObject(j, "on_led", led_.on_led());
        return j;
    }

    void InitializeWeatherTools() {
#if !CONFIG_AIMAKER_ROBOT_OLED13
        std::string bgs;
        for (int k = 0; k < wallpaper::Count(); k++) {
            if (k) bgs += ", ";
            bgs += std::string(wallpaper::KindName(k)) + " (" + wallpaper::KindLabel(k) + ")";
        }
        McpServer::GetInstance().AddTool("self.screen.set_idle_background",
            "Doi hinh nen man hinh cho (hien khi robot ranh 1 phut, kem dong ho va thoi tiet). background la mot "
            "trong: " + bgs + ".",
            PropertyList({Property("background", kPropertyTypeString)}),
            [this](const PropertyList& p) -> ToolResult {
                int k = wallpaper::KindFromName(p["background"].value<std::string>().c_str());
                if (k < 0) return std::unexpected("unknown background");
                display_->SetIdleBg(k);
                if (k > 0) display_->PreviewIdle(8000);
                return true;
            });
#endif
        std::string names;
        for (int i = 0; i < weather::kCityCount; i++) {
            if (i) names += ", ";
            names += weather::kCities[i].name;
        }
        McpServer::GetInstance().AddTool("self.weather.get",
            "Lay thoi tiet hien tai, hom nay va ngay mai (nhiet do, troi, kha nang mua) cua thanh pho robot dang "
            "dat. Dung khi nguoi dung hoi thoi tiet, nong lanh, co mua khong, nen mang o khong.",
            PropertyList(), [](const PropertyList&) -> ToolResult { return weather::Service::Get().Json(); });
        McpServer::GetInstance().AddTool("self.weather.set_city",
            "Doi thanh pho xem thoi tiet. city la mot trong: " + names + ".",
            PropertyList({Property("city", kPropertyTypeString)}),
            [](const PropertyList& p) -> ToolResult {
                if (!weather::Service::Get().SetCity(p["city"].value<std::string>()))
                    return std::unexpected("thanh pho khong co trong danh sach");
                return true;
            });
    }

    void InitializeMoodTool() {
        McpServer::GetInstance().AddTool("self.robot.get_mood",
            "Tam trang that cua chinh robot (nhu thu ao): mood (vui ve / binh yen / nho ban / buon ngu), happy va "
            "energy 0-100, level than thiet voi chu (tang theo so ngay choi cung), so phut tu lan tro chuyen truoc. "
            "Dung khi nguoi dung hoi 'ban thay the nao', 'ban co vui khong', 'ban co nho minh khong', 'ban met chua', "
            "de tra loi dung theo tam trang (vd lau khong ai choi thi noi nho, ban dem thi buon ngu).",
            PropertyList(), [](const PropertyList&) -> ToolResult { return RobotMood::Get().Json(); });
    }

    void InitializeLedTool() {
        McpServer::GetInstance().AddTool("self.led.set",
            "Bat tat den LED cua robot. mode: auto (tu dong: luc cho cu 3 giay nhay mot lan, dang nghe thi sang, "
            "dang noi thi nhap nhay, phat nhac thi nhay theo nhac), on (bat sang het), off (tat het), "
            "alert (den canh bao nhay nhanh lien tuc, den khi doi che do khac).",
            PropertyList({Property("mode", kPropertyTypeString)}),
            [this](const PropertyList& p) -> ToolResult {
                int m = RobotLed::ModeFromName(p["mode"].value<std::string>().c_str());
                if (m < 0) return std::unexpected("unknown mode");
                led_.SetMode(m);
                return true;
            });
    }

    void InitializeFaceTools() {
        McpServer::GetInstance().AddTool("self.settings.show_qr",
            "Hiện mã QR trên màn hình để người dùng quét bằng điện thoại và mở trang cài đặt / quản lý "
            "của robot (lái xe, đổi mặt, camera, phát nhạc). Dùng khi người dùng xin mã QR, link hoặc địa chỉ "
            "trang cài đặt, trang cấu hình, trang quản lý. Điện thoại phải dùng cùng WiFi với robot. Mã hiện "
            "15 giây, chạm vào robot để tắt. Show a QR code that opens the robot's settings web page.",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                if (!ShowSettingsQr()) return std::unexpected("Robot chưa kết nối WiFi");
                return "Đã hiện mã QR trên màn hình. Trang cài đặt: http://" + StationIp();
            });

        std::string names;
        for (int i = 0; i < CarDisplay::StyleCount(); i++) {
            if (i) names += ", ";
            names += CarDisplay::StyleNameOf(i);
        }
        McpServer::GetInstance().AddTool("self.face.set_style",
            "Doi kieu mat robot tren man hinh. style la mot trong: " + names +
            ". (classic: mat oval, round_eye: mat tron co con nguoi, pixel: o vuong, dot_matrix: cham LED, "
            "scan_hud: radar, dual_line: net xeo, cyberpunk: neon tim, mecha: may moc, goggles: kinh, "
            "anime: mat anime, matrix: ma tran xanh la, oled_block/oled_cartoon/oled_kitty/oled_pixel: mat kieu OLED "
            "khoi/hoat hinh/meo/pixel, song dong nhat)",
            PropertyList({Property("style", kPropertyTypeString)}),
            [this](const PropertyList& p) -> ToolResult {
                int s = CarDisplay::StyleFromNameAll(p["style"].value<std::string>().c_str());
                if (s < 0) return std::unexpected("unknown style");
                display_->SetFaceStyle(s);
                return true;
            });
        McpServer::GetInstance().AddTool("self.face.set_color",
            "Doi mau mat robot. color: auto (mau theo kieu mat), cyan (xanh ngoc), blue (xanh duong), "
            "green (xanh la), pink (hong), purple (tim), red (do), orange (cam), yellow (vang), white (trang), "
            "rainbow (cau vong, doi mau lien tuc).",
            PropertyList({Property("color", kPropertyTypeString)}),
            [this](const PropertyList& p) -> ToolResult {
                int c = face::ColorFromName(p["color"].value<std::string>().c_str());
                if (c < 0) return std::unexpected("unknown color");
                display_->SetFaceColor(c);
                return true;
            });
        McpServer::GetInstance().AddTool("self.face.set_size",
            "Doi co mat robot tren man hinh. size: small (nho), medium (vua), large (to).",
            PropertyList({Property("size", kPropertyTypeString)}),
            [this](const PropertyList& p) -> ToolResult {
                int z = face::SizeFromName(p["size"].value<std::string>().c_str());
                if (z < 0) return std::unexpected("size: small/medium/large");
                display_->SetFaceSize(z);
                return true;
            });
    }

public:
    AimakerS3CamRobot() : boot_button_(BOOT_BUTTON_GPIO) {
        // Hop den + lenh "diag" cho trang heybot.store/kiem-tra (bat dau som de ghi duoc ca loi khoi dong)
        aimaker_diag::Start(PRODUCT_NAME, PRODUCT_VERSION, [this](cJSON* x) {
            cJSON_AddStringToObject(x, "screen", kScreenName);
            cJSON_AddBoolToObject(x, "camera", camera_ != nullptr);
            cJSON_AddBoolToObject(x, "tof", tof_ != nullptr && tof_->present());
            cJSON_AddNumberToObject(x, "lcd_rot", lcd_rot_);
            cJSON_AddStringToObject(x, "face", display_ ? CarDisplay::StyleNameOf(display_->GetFaceStyle()) : "");
            cJSON_AddStringToObject(x, "wake", Settings("wake").GetString("model").c_str());
            cJSON_AddStringToObject(x, "led", RobotLed::ModeName(led_.mode()));
            cJSON_AddStringToObject(x, "led_pin", RobotLed::PinName(led_.pin()));
        });
        // Chua chon ten tro ly tren web: dung mac dinh (Hi Lily) truoc khi bo nghe tu danh thuc khoi dong
        if (Settings("wake").GetString("model").empty()) {
            Settings("wake", true).SetString("model", kWakeModels[0][0]);
        }
#if !CONFIG_AIMAKER_ROBOT_OLED13
        InitializeSpi();
        InitializeLcdDisplay();
#endif
        InitializeButtons();
        InitializeCamera();
        static CarMotor car(MOTOR_LEFT_IN1_GPIO, MOTOR_LEFT_IN2_GPIO, MOTOR_RIGHT_IN3_GPIO,
                            MOTOR_RIGHT_IN4_GPIO);
        car_ = &car;
        // Robot cu dong theo cam xuc cua cau tra loi, va lac nhe khi dang noi
        InitializeRobotI2c();   // ban OLED 1.3": tao man hinh o day (OLED nam tren bus I2C robot)
        display_->SetExpressionCallback([this](int expr) { car_->Gesture(expr); });
        display_->SetSpeakingTick([this](int expr) { car_->TalkSway(expr); });
        InitializeFaceTools();
        InitializeMusic();
        led_.Start([this] { return music_.playing(); });
        RobotMood::Get().Start([this] { return music_.playing(); });
        aimaker_diag::RxHook() = [this] { led_.OnSerialActivity(); };
        InitializeLedTool();
        InitializeMoodTool();
        InitializeWeatherTools();
        weather::Service::Get().Start();
        InitializeWeb();
        // Xoa sach RAM man (ca phan ngoai khung hien) va dat lai huong/do lech sau khi man da on dinh
        if (lcd_panel_ != nullptr) ApplyLcdGap(lcd_gx_, lcd_gy_, 0x0000);
        if (GetBacklight() != nullptr) {
            GetBacklight()->RestoreBrightness();
        }
    }

    virtual Backlight* GetBacklight() override {
        if (DISPLAY_BACKLIGHT_PIN == GPIO_NUM_NC) return nullptr;
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual Led* GetLed() override {
        if (ROBOT_LED_GPIO == GPIO_NUM_NC) {
            static NoLed no_led;
            return &no_led;
        }
        static GpioLed led(ROBOT_LED_GPIO, 0, LEDC_TIMER_1, LEDC_CHANNEL_6);
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
        // Mic INMP441 mac dinh; trang web https gui tieng tu micro dien thoai thi dung tieng do
        static WebMicCodec audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
                                               AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK,
                                               AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK,
                                               AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
        return &audio_codec;
    }

    virtual void SetNetworkEventCallback(NetworkEventCallback callback) override {
        WifiBoard::SetNetworkEventCallback(
            [this, callback = std::move(callback)](NetworkEvent event, const std::string& data) {
                if (event == NetworkEvent::Connected) OnWifiConnected();
                if (callback) callback(event, data);
            });
    }

    // Idle: BALANCED (WIFI_PS_MIN_MODEM) so web control stays responsive — not
    // LOW_POWER (MAX_MODEM), which makes phone commands lag.
    // Music/radio: keep PERFORMANCE (WIFI_PS_NONE). Application often sets
    // LOW_POWER when the chat channel closes, right as streaming starts; refuse
    // that demotion while MusicPlayer::keep_wifi_awake().
    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (music_.keep_wifi_awake() && level != PowerSaveLevel::PERFORMANCE) {
            level = PowerSaveLevel::PERFORMANCE;
        } else if (level == PowerSaveLevel::LOW_POWER) {
            level = PowerSaveLevel::BALANCED;
        }
        WifiBoard::SetPowerSaveLevel(level);
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Camera* GetCamera() override { return camera_; }
};

DECLARE_BOARD(AimakerS3CamRobot);
