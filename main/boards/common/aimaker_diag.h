// AI Maker: "hop den" va lenh chan doan qua cong USB / COM cho trang heybot.store/kiem-tra/.
//
// Hop den: moi lan khoi dong ghi ly do reset + thoi gian lan chay truoc (nho bo nho RTC
// giu qua reset mem / sut ap), moi lan rot WiFi ghi ly do. 24 su kien gan nhat nam trong
// NVS "diag", nen khach cam may sau khi loi da xay ra van doc duoc.
//
// Lenh: trang gui "diag\n" qua cong noi tiep (UART0 qua chip CH343 hoac USB-Serial-JTAG),
// firmware in mot dong "@@DIAG {json}". "diag clear" xoa hop den. Chi doc / in thong tin,
// khong in mat khau WiFi hay token.
//
// Cach dung (board .cc, header-only, chi include o MOT file):
//   aimaker_diag::Start(PRODUCT_NAME, PRODUCT_VERSION, [this](cJSON* x) { ...them truong rieng... });
#pragma once

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_attr.h>
#include <esp_chip_info.h>
#include <esp_event.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <hal/uart_ll.h>
#include <nvs.h>
#include <soc/usb_serial_jtag_struct.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>

namespace aimaker_diag {

struct Event {          // 12 byte, luu nguyen mang trong NVS
    uint32_t boot;      // so thu tu lan khoi dong
    uint32_t up_s;      // boot: thoi gian chay cua LAN TRUOC; con lai: thoi diem trong lan nay
    uint8_t type;       // 1 boot, 2 rot WiFi, 3 bo nho thap
    uint8_t code;       // boot: esp_reset_reason_t; wifi: ma ly do (cat 8 bit)
    uint16_t extra;     // mem: KB con lai
};
enum : uint8_t { kBoot = 1, kWifi = 2, kLowMem = 3 };
constexpr int kMax = 24;
constexpr uint32_t kMagic = 0xA1D1A600;

// Bo nho RTC khong bi xoa khi reset mem / watchdog / sut ap (chi mat khi rut nguon)
static RTC_NOINIT_ATTR uint32_t s_rtc_magic;
static RTC_NOINIT_ATTR uint32_t s_rtc_up_s;

struct State {
    std::mutex mu;
    Event ev[kMax] = {};
    uint32_t next = 0, boot = 0, prev_up = 0;
    bool dirty = false, low_mem_logged = false;
    int64_t last_flush_us = 0;
    uint16_t wifi_disc = 0;
    std::string product, version;
    std::function<void(cJSON*)> extra;
};
static State& S() { static State s; return s; }

inline const char* ResetName(int r) {
    switch (r) {
        case ESP_RST_POWERON: return "poweron";
        case ESP_RST_EXT: return "ext";
        case ESP_RST_SW: return "sw";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "int_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT: return "wdt";
        case ESP_RST_DEEPSLEEP: return "deepsleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO: return "sdio";
        case ESP_RST_USB: return "usb";
        case ESP_RST_JTAG: return "jtag";
        case ESP_RST_EFUSE: return "efuse";
        case ESP_RST_PWR_GLITCH: return "pwr_glitch";
        case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
        default: return "unknown";
    }
}

inline void Push(const Event& e) {   // goi khi da giu S().mu
    auto& s = S();
    s.ev[s.next % kMax] = e;
    s.next++;
    s.dirty = true;
}

inline void Flush() {
    auto& s = S();
    Event copy[kMax];
    uint32_t next;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.dirty) return;
        memcpy(copy, s.ev, sizeof(copy));
        next = s.next;
        s.dirty = false;
    }
    nvs_handle_t h;
    if (nvs_open("diag", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "ev", copy, sizeof(copy));
    nvs_set_u32(h, "next", next);
    nvs_set_u32(h, "boots", s.boot);
    nvs_commit(h);
    nvs_close(h);
    s.last_flush_us = esp_timer_get_time();
}

inline void Load() {
    auto& s = S();
    nvs_handle_t h;
    if (nvs_open("diag", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s.ev);
        if (nvs_get_blob(h, "ev", s.ev, &len) != ESP_OK || len != sizeof(s.ev)) memset(s.ev, 0, sizeof(s.ev));
        nvs_get_u32(h, "next", &s.next);
        nvs_get_u32(h, "boots", &s.boot);
        nvs_close(h);
    }
}

inline void OnWifi(void*, esp_event_base_t, int32_t, void* data) {
    auto* d = static_cast<wifi_event_sta_disconnected_t*>(data);
    auto& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    s.wifi_disc++;
    Push({s.boot, uint32_t(esp_timer_get_time() / 1000000), kWifi, uint8_t(d ? d->reason : 0), 0});
}

inline std::string Report() {
    auto& s = S();
    cJSON* j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "v", 1);
    cJSON_AddStringToObject(j, "product", s.product.c_str());
    cJSON_AddStringToObject(j, "version", s.version.c_str());
    cJSON_AddStringToObject(j, "sku", BOARD_NAME);
    const esp_app_desc_t* app = esp_app_get_description();
    cJSON_AddStringToObject(j, "base", app->version);
    cJSON_AddStringToObject(j, "built", (std::string(app->date) + " " + app->time).c_str());
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char buf[40];
    snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(j, "mac", buf);
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    cJSON_AddNumberToObject(j, "chip_rev", chip.revision);
    uint32_t id = 0, size = 0;
    esp_flash_read_id(nullptr, &id);
    esp_flash_get_size(nullptr, &size);
    snprintf(buf, sizeof(buf), "%06lx", (unsigned long)id);
    cJSON_AddStringToObject(j, "flash_id", buf);   // 20xxxx = XMC, c8xxxx = GigaDevice, 68xxxx = Boya ...
    cJSON_AddNumberToObject(j, "flash_mb", size >> 20);
    cJSON_AddNumberToObject(j, "psram_mb", heap_caps_get_total_size(MALLOC_CAP_SPIRAM) >> 20);
    cJSON_AddNumberToObject(j, "uptime_s", esp_timer_get_time() / 1000000);
    cJSON_AddNumberToObject(j, "boot", s.boot);
    cJSON_AddStringToObject(j, "reset", ResetName(esp_reset_reason()));
    cJSON_AddNumberToObject(j, "prev_up_s", s.prev_up);
    cJSON_AddNumberToObject(j, "heap_int", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(j, "heap_int_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(j, "heap_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON* w = cJSON_AddObjectToObject(j, "wifi");
    wifi_ap_record_t ap = {};
    bool up = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    cJSON_AddBoolToObject(w, "connected", up);
    if (up) {
        cJSON_AddStringToObject(w, "ssid", reinterpret_cast<const char*>(ap.ssid));
        cJSON_AddNumberToObject(w, "rssi", ap.rssi);
        cJSON_AddNumberToObject(w, "ch", ap.primary);
    }
    cJSON_AddNumberToObject(w, "disc", s.wifi_disc);
    cJSON* ev = cJSON_AddArrayToObject(j, "events");
    {
        std::lock_guard<std::mutex> lk(s.mu);
        uint32_t n = s.next < kMax ? s.next : kMax;
        for (uint32_t i = s.next - n; i < s.next; i++) {
            const Event& e = s.ev[i % kMax];
            if (!e.type) continue;
            cJSON* o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "b", e.boot);
            cJSON_AddNumberToObject(o, "up", e.up_s);
            cJSON_AddStringToObject(o, "t", e.type == kBoot ? "boot" : e.type == kWifi ? "wifi" : "mem");
            if (e.type == kBoot) cJSON_AddStringToObject(o, "r", ResetName(e.code));
            else if (e.type == kWifi) cJSON_AddNumberToObject(o, "r", e.code);
            else cJSON_AddNumberToObject(o, "kb", e.extra);
            cJSON_AddItemToArray(ev, o);
        }
    }
    if (s.extra) {
        cJSON* x = cJSON_AddObjectToObject(j, "board");
        s.extra(x);
    }
    char* text = cJSON_PrintUnformatted(j);
    std::string out = text ? text : "{}";
    cJSON_free(text);
    cJSON_Delete(j);
    return out;
}

// "diag cpu": do 3 s xem moi task chiem bao nhieu % CPU (can CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS)
inline void CpuReport() {
#if configGENERATE_RUN_TIME_STATS && configUSE_TRACE_FACILITY
    const UBaseType_t cap = uxTaskGetNumberOfTasks() + 8;
    auto* a = static_cast<TaskStatus_t*>(heap_caps_malloc(cap * sizeof(TaskStatus_t), MALLOC_CAP_8BIT));
    auto* b = static_cast<TaskStatus_t*>(heap_caps_malloc(cap * sizeof(TaskStatus_t), MALLOC_CAP_8BIT));
    if (!a || !b) { free(a); free(b); printf("\n@@CPU {\"error\":\"nomem\"}\n"); return; }
    configRUN_TIME_COUNTER_TYPE ta = 0, tb = 0;
    UBaseType_t na = uxTaskGetSystemState(a, cap, &ta);
    vTaskDelay(pdMS_TO_TICKS(3000));
    UBaseType_t nb = uxTaskGetSystemState(b, cap, &tb);
    const double wall = double(configRUN_TIME_COUNTER_TYPE(tb - ta));
    cJSON* j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "ms", int(wall / 1000));
    cJSON* arr = cJSON_AddArrayToObject(j, "tasks");
    for (UBaseType_t i = 0; i < nb && wall > 0; i++) {
        configRUN_TIME_COUNTER_TYPE prev = 0;
        for (UBaseType_t k = 0; k < na; k++)
            if (a[k].xHandle == b[i].xHandle) { prev = a[k].ulRunTimeCounter; break; }
        double pct = double(configRUN_TIME_COUNTER_TYPE(b[i].ulRunTimeCounter - prev)) * 100.0 / wall;
        if (pct < 0.5) continue;
        cJSON* t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "n", b[i].pcTaskName);
        BaseType_t core = xTaskGetCoreID(b[i].xHandle);
        cJSON_AddNumberToObject(t, "core", core == tskNO_AFFINITY ? -1 : int(core));
        cJSON_AddNumberToObject(t, "prio", int(b[i].uxCurrentPriority));
        cJSON_AddNumberToObject(t, "pct", int(pct + 0.5));
        cJSON_AddItemToArray(arr, t);
    }
    free(a);
    free(b);
    char* text = cJSON_PrintUnformatted(j);
    printf("\n@@CPU %s\n", text ? text : "{}");
    cJSON_free(text);
    cJSON_Delete(j);
#else
    printf("\n@@CPU {\"error\":\"run time stats off\"}\n");
#endif
    fflush(stdout);
}

inline void Handle(const char* line) {
    while (*line == ' ') line++;
    if (strncmp(line, "diag", 4) != 0) return;
    if (strstr(line, "cpu")) {
        CpuReport();
        return;
    }
    if (strstr(line, "clear")) {
        auto& s = S();
        {
            std::lock_guard<std::mutex> lk(s.mu);
            memset(s.ev, 0, sizeof(s.ev));
            s.next = 0;
            s.wifi_disc = 0;
            s.dirty = true;
        }
        Flush();
        printf("\n@@DIAG {\"cleared\":true}\n");
        return;
    }
    std::string r = Report();
    printf("\n@@DIAG %s\n", r.c_str());
    fflush(stdout);
}

// Board dung chung chan TX cua cong COM cho viec khac (Robot V2: GPIO43 = LED) dang ky ham nay:
// goi moi khi may tinh gui du lieu vao, truoc khi xu ly lenh, de tra chan ve TX kip in tra loi.
inline std::function<void()>& RxHook() {
    static std::function<void()> f;
    return f;
}

// Doc lenh tu ca UART0 (chip CH343, cong COM) va USB-Serial-JTAG bang thanh ghi:
// khong cai driver nen khong anh huong log dang in ra hai cong nay.
inline void Task(void*) {
    char line[48];
    int len = 0;
    bool wifi_hooked = false;
    int64_t last_beat = 0;
    for (;;) {
        uint8_t buf[32];
        uint32_t n = 0;
        uint32_t avail = uart_ll_get_rxfifo_len(&UART0);
        if (avail) {
            n = avail > sizeof(buf) ? sizeof(buf) : avail;
            uart_ll_read_rxfifo(&UART0, buf, n);
        }
        while (n < sizeof(buf) && USB_SERIAL_JTAG.ep1_conf.serial_out_ep_data_avail) buf[n++] = USB_SERIAL_JTAG.ep1.rdwr_byte;
        // Chi tinh ky tu that (chu, xuong dong): day RX tha noi khi chay pin co the cho ra 0x00/0xFF rac
        if (n && RxHook()) {
            for (uint32_t i = 0; i < n; i++)
                if (buf[i] == '\n' || buf[i] == '\r' || (buf[i] >= 0x20 && buf[i] < 0x7F)) { RxHook()(); break; }
        }
        for (uint32_t i = 0; i < n; i++) {
            char c = char(buf[i]);
            if (c == '\n' || c == '\r') {
                if (len) { line[len] = 0; Handle(line); }
                len = 0;
            } else if (len < int(sizeof(line)) - 1) {
                line[len++] = c;
            }
        }
        int64_t now = esp_timer_get_time();
        if (now - last_beat > 10 * 1000000LL) {   // nhip tim 10 s: thoi gian chay vao RTC, bo nho, ghi NVS
            last_beat = now;
            s_rtc_magic = kMagic;
            s_rtc_up_s = uint32_t(now / 1000000);
            if (!wifi_hooked)
                wifi_hooked = esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, OnWifi, nullptr, nullptr) == ESP_OK;
            auto& s = S();
            size_t mn = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
            if (mn < 12 * 1024 && !s.low_mem_logged) {
                std::lock_guard<std::mutex> lk(s.mu);
                s.low_mem_logged = true;
                Push({s.boot, uint32_t(now / 1000000), kLowMem, 0, uint16_t(mn / 1024)});
            }
            if (s.dirty && now - s.last_flush_us > 60 * 1000000LL) Flush();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

inline void Start(const char* product, const char* version, std::function<void(cJSON*)> extra = nullptr) {
    auto& s = S();
    s.product = product;
    s.version = version;
    s.extra = std::move(extra);
    Load();
    s.boot++;
    s.prev_up = s_rtc_magic == kMagic ? s_rtc_up_s : 0;   // rut nguon thi RTC mat: khong biet
    s_rtc_magic = kMagic;
    s_rtc_up_s = 0;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        Push({s.boot, s.prev_up, kBoot, uint8_t(esp_reset_reason()), 0});
    }
    Flush();
    // Stack trong RAM noi (ghi NVS khong chay duoc voi stack PSRAM)
    xTaskCreate(Task, "diag", 4096, nullptr, 1, nullptr);
    ESP_LOGI("Diag", "black box: boot #%lu, reset %s, previous run %lus", (unsigned long)s.boot,
             ResetName(esp_reset_reason()), (unsigned long)s.prev_up);
}

}  // namespace aimaker_diag
