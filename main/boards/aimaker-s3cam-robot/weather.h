// Thoi tiet tu Open-Meteo (mien phi, khong can khoa API). Robot tu lay 30 phut/lan theo tinh/thanh
// khach chon tren trang web (NVS "weather"/"city", mac dinh Ha Noi). Man dong ho hien bieu tuong +
// nhiet do; AI doc du bao qua cong cu MCP self.weather.get.
#pragma once

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "settings.h"

namespace weather {

struct City {
    const char* id;
    const char* name;
    float lat, lon;
    const char* short_name = nullptr;   // tren man dong ho khi ten day du khong vua (nullptr = bo phan "(...)")
};

inline constexpr City kCities[] = {
    {"hanoi", "Hà Nội", 21.03f, 105.85f},           {"hcm", "TP Hồ Chí Minh", 10.78f, 106.70f, "HCM"},
    {"danang", "Đà Nẵng", 16.05f, 108.22f},         {"haiphong", "Hải Phòng", 20.86f, 106.68f},
    {"cantho", "Cần Thơ", 10.03f, 105.78f},         {"hue", "Huế", 16.46f, 107.59f},
    {"nhatrang", "Nha Trang", 12.24f, 109.19f},     {"dalat", "Đà Lạt", 11.94f, 108.44f},
    {"vungtau", "Vũng Tàu", 10.35f, 107.08f},       {"halong", "Hạ Long", 20.95f, 107.08f},
    {"vinh", "Vinh (Nghệ An)", 18.67f, 105.69f},    {"thanhhoa", "Thanh Hóa", 19.81f, 105.78f},
    {"bacninh", "Bắc Ninh", 21.19f, 106.07f},       {"haiduong", "Hải Dương", 20.94f, 106.33f},
    {"namdinh", "Nam Định", 20.43f, 106.17f},       {"ninhbinh", "Ninh Bình", 20.25f, 105.97f},
    {"thainguyen", "Thái Nguyên", 21.59f, 105.85f, "T.Nguyên"}, {"vinhyen", "Vĩnh Yên", 21.31f, 105.60f},
    {"sapa", "Sa Pa (Lào Cai)", 22.34f, 103.84f},   {"dongha", "Đông Hà (Quảng Trị)", 16.82f, 107.10f},
    {"tamky", "Tam Kỳ", 15.57f, 108.47f},           {"quangngai", "Quảng Ngãi", 15.12f, 108.80f, "Q.Ngãi"},
    {"quynhon", "Quy Nhơn", 13.78f, 109.22f},       {"pleiku", "Pleiku", 13.98f, 108.00f},
    {"buonmathuot", "Buôn Ma Thuột", 12.67f, 108.04f, "BMT"}, {"bienhoa", "Biên Hòa", 10.95f, 106.82f},
    {"thudaumot", "Thủ Dầu Một", 10.98f, 106.65f, "TDM"},  {"longxuyen", "Long Xuyên", 10.39f, 105.43f, "L.Xuyên"},
    {"phuquoc", "Phú Quốc", 10.23f, 103.96f},       {"camau", "Cà Mau", 9.18f, 105.15f},
};
inline constexpr int kCityCount = sizeof(kCities) / sizeof(kCities[0]);

// Ten ngan cho man: short_name, hoac ten bo phan "(...)" ("Vinh (Nghệ An)" -> "Vinh")
inline std::string ShortName(const City& c) {
    if (c.short_name) return c.short_name;
    std::string n = c.name;
    size_t p = n.find(" (");
    return p == std::string::npos ? n : n.substr(0, p);
}

// Bieu tuong cho man dong ho
enum Icon { kClear = 0, kPartly, kCloud, kRain, kStorm, kFog };

inline int IconOf(int code) {
    if (code <= 0) return kClear;
    if (code <= 2) return kPartly;
    if (code == 3) return kCloud;
    if (code == 45 || code == 48) return kFog;
    if (code >= 95) return kStorm;
    return kRain;   // mua phun, mua, mua rao, tuyet
}

inline const char* CodeText(int code) {
    if (code == 0) return "trời quang";
    if (code <= 2) return "ít mây";
    if (code == 3) return "nhiều mây";
    if (code == 45 || code == 48) return "sương mù";
    if (code >= 51 && code <= 57) return "mưa phùn";
    if ((code >= 61 && code <= 67)) return "mưa";
    if (code >= 71 && code <= 77) return "tuyết";
    if (code >= 80 && code <= 82) return "mưa rào";
    if (code == 85 || code == 86) return "mưa tuyết";
    if (code >= 95) return "có giông";
    return "không rõ";
}

struct Data {
    bool ok = false;
    float temp = 0;
    int code = -1;
    bool day = true;
    float tmax[2] = {}, tmin[2] = {};
    int rain[2] = {};      // % kha nang mua (hom nay, ngay mai)
    int dcode[2] = {-1, -1};
    int64_t at_ms = 0;     // luc lay duoc
};

class Service {
public:
    static Service& Get() {
        static Service s;
        return s;
    }

    void Start() {
        if (started_) return;
        started_ = true;
        std::string id = Settings("weather").GetString("city", "hanoi");
        city_ = 0;
        for (int i = 0; i < kCityCount; i++)
            if (id == kCities[i].id) city_ = i;
        xTaskCreatePinnedToCoreWithCaps([](void* a) { static_cast<Service*>(a)->Loop(); }, "weather", 8192, this, 2,
                                        nullptr, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    int city() const { return city_; }
    const City& city_info() const { return kCities[city_]; }

    // id hoac ten ("hanoi", "Hà Nội", "ha noi"...). false neu khong co trong danh sach.
    bool SetCity(const std::string& q) {
        int found = -1;
        std::string k = Fold(q);
        for (int i = 0; i < kCityCount && found < 0; i++)
            if (k == kCities[i].id || k == Fold(kCities[i].name)) found = i;
        for (int i = 0; i < kCityCount && found < 0; i++)   // "nghe an" khop "Vinh (Nghệ An)"
            if (!k.empty() && Fold(kCities[i].name).find(k) != std::string::npos) found = i;
        if (found < 0) return false;
        city_ = found;
        Settings("weather", true).SetString("city", kCities[found].id);
        {
            std::lock_guard<std::mutex> lk(mu_);
            data_ = Data();
        }
        refresh_ = true;
        return true;
    }

    Data data() {
        std::lock_guard<std::mutex> lk(mu_);
        return data_;
    }

    // Cho AI doc / trang web: thanh pho, hien tai, hom nay, ngay mai
    std::string Json() {
        Data d = data();
        cJSON* j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "city", city_info().name);
        cJSON_AddStringToObject(j, "city_id", city_info().id);
        if (d.ok) {
            cJSON_AddNumberToObject(j, "temp_c", std::round(d.temp));
            cJSON_AddStringToObject(j, "now", CodeText(d.code));
            const char* names[2] = {"today", "tomorrow"};
            for (int i = 0; i < 2; i++) {
                cJSON* o = cJSON_AddObjectToObject(j, names[i]);
                cJSON_AddStringToObject(o, "sky", CodeText(d.dcode[i]));
                cJSON_AddNumberToObject(o, "max_c", std::round(d.tmax[i]));
                cJSON_AddNumberToObject(o, "min_c", std::round(d.tmin[i]));
                cJSON_AddNumberToObject(o, "rain_chance_percent", d.rain[i]);
            }
            cJSON_AddNumberToObject(j, "age_min", int((esp_timer_get_time() / 1000 - d.at_ms) / 60000));
        } else {
            cJSON_AddStringToObject(j, "error", "chua lay duoc thoi tiet (dang ket noi)");
        }
        char* t = cJSON_PrintUnformatted(j);
        std::string out = t ? t : "{}";
        cJSON_free(t);
        cJSON_Delete(j);
        return out;
    }

private:
    std::atomic<int> city_{0};
    std::atomic<bool> refresh_{false};
    bool started_ = false;
    std::mutex mu_;
    Data data_;

    // Bo dau tieng Viet + chu thuong de so ten thanh pho
    static std::string Fold(const std::string& s) {
        static const char* kMap[][2] = {
            {"à", "a"}, {"á", "a"}, {"ả", "a"}, {"ã", "a"}, {"ạ", "a"}, {"ă", "a"}, {"ằ", "a"}, {"ắ", "a"},
            {"ẳ", "a"}, {"ẵ", "a"}, {"ặ", "a"}, {"â", "a"}, {"ầ", "a"}, {"ấ", "a"}, {"ẩ", "a"}, {"ẫ", "a"},
            {"ậ", "a"}, {"è", "e"}, {"é", "e"}, {"ẻ", "e"}, {"ẽ", "e"}, {"ẹ", "e"}, {"ê", "e"}, {"ề", "e"},
            {"ế", "e"}, {"ể", "e"}, {"ễ", "e"}, {"ệ", "e"}, {"ì", "i"}, {"í", "i"}, {"ỉ", "i"}, {"ĩ", "i"},
            {"ị", "i"}, {"ò", "o"}, {"ó", "o"}, {"ỏ", "o"}, {"õ", "o"}, {"ọ", "o"}, {"ô", "o"}, {"ồ", "o"},
            {"ố", "o"}, {"ổ", "o"}, {"ỗ", "o"}, {"ộ", "o"}, {"ơ", "o"}, {"ờ", "o"}, {"ớ", "o"}, {"ở", "o"},
            {"ỡ", "o"}, {"ợ", "o"}, {"ù", "u"}, {"ú", "u"}, {"ủ", "u"}, {"ũ", "u"}, {"ụ", "u"}, {"ư", "u"},
            {"ừ", "u"}, {"ứ", "u"}, {"ử", "u"}, {"ữ", "u"}, {"ự", "u"}, {"ỳ", "y"}, {"ý", "y"}, {"ỷ", "y"},
            {"ỹ", "y"}, {"ỵ", "y"}, {"đ", "d"}, {"Đ", "d"}, {"Â", "a"}, {"Ă", "a"}, {"Ê", "e"}, {"Ô", "o"},
            {"Ơ", "o"}, {"Ư", "u"}, {"Á", "a"}, {"Ạ", "a"}, {"Ố", "o"}, {"Ồ", "o"},
        };
        std::string r = s;
        for (auto& m : kMap)
            for (size_t p; (p = r.find(m[0])) != std::string::npos;) r.replace(p, strlen(m[0]), m[1]);
        std::string out;
        for (char c : r) {
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;   // bo dau cach, ngoac
        }
        // "tp ho chi minh" / "sai gon" -> hcm
        if (out == "tphochiminh" || out == "hochiminh" || out == "saigon" || out == "tphcm") out = "hcm";
        return out;
    }

    static esp_err_t OnEvent(esp_http_client_event_t* e) {
        auto* body = static_cast<std::string*>(e->user_data);
        if (e->event_id == HTTP_EVENT_ON_DATA && body->size() + e->data_len <= 4096)
            body->append(static_cast<const char*>(e->data), e->data_len);
        return ESP_OK;
    }

    bool Fetch() {
        const City& c = city_info();
        char url[320];
        snprintf(url, sizeof(url),
                 "https://api.open-meteo.com/v1/forecast?latitude=%.2f&longitude=%.2f"
                 "&current=temperature_2m,weather_code,is_day"
                 "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
                 "&timezone=Asia%%2FBangkok&forecast_days=2",
                 c.lat, c.lon);
        std::string body;
        esp_http_client_config_t cfg = {};
        cfg.url = url;
        cfg.timeout_ms = 10000;
        cfg.event_handler = OnEvent;
        cfg.user_data = &body;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        esp_http_client_handle_t h = esp_http_client_init(&cfg);
        if (h == nullptr) return false;
        esp_err_t err = esp_http_client_perform(h);
        int status = esp_http_client_get_status_code(h);
        esp_http_client_cleanup(h);
        if (err != ESP_OK || status != 200) {
            ESP_LOGW("Weather", "lay thoi tiet loi: %s, http %d", esp_err_to_name(err), status);
            return false;
        }
        cJSON* j = cJSON_Parse(body.c_str());
        if (j == nullptr) return false;
        Data d;
        cJSON* cur = cJSON_GetObjectItem(j, "current");
        cJSON* daily = cJSON_GetObjectItem(j, "daily");
        auto num = [](cJSON* o, const char* k, float def) {
            cJSON* v = cJSON_GetObjectItem(o, k);
            return cJSON_IsNumber(v) ? float(v->valuedouble) : def;
        };
        auto arr = [](cJSON* o, const char* k, int i, float def) {
            cJSON* v = cJSON_GetArrayItem(cJSON_GetObjectItem(o, k), i);
            return cJSON_IsNumber(v) ? float(v->valuedouble) : def;
        };
        if (cur != nullptr) {
            d.temp = num(cur, "temperature_2m", 0);
            d.code = int(num(cur, "weather_code", -1));
            d.day = num(cur, "is_day", 1) != 0;
            d.ok = d.code >= 0;
        }
        for (int i = 0; i < 2 && daily != nullptr; i++) {
            d.dcode[i] = int(arr(daily, "weather_code", i, -1));
            d.tmax[i] = arr(daily, "temperature_2m_max", i, 0);
            d.tmin[i] = arr(daily, "temperature_2m_min", i, 0);
            d.rain[i] = int(arr(daily, "precipitation_probability_max", i, 0));
        }
        cJSON_Delete(j);
        if (!d.ok) return false;
        d.at_ms = esp_timer_get_time() / 1000;
        {
            std::lock_guard<std::mutex> lk(mu_);
            data_ = d;
        }
        ESP_LOGI("Weather", "%s: %.1f C, %s (code %d)", c.name, d.temp, CodeText(d.code), d.code);
        return true;
    }

    void Loop() {
        vTaskDelay(pdMS_TO_TICKS(15000));   // doi WiFi + kich hoat xong
        int64_t next = 0;
        for (;;) {
            int64_t now = esp_timer_get_time() / 1000;
            if (refresh_.exchange(false) || now >= next) {
                next = now + (Fetch() ? 30 * 60 * 1000 : 60 * 1000);   // loi: thu lai sau 1 phut
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
};

}  // namespace weather
