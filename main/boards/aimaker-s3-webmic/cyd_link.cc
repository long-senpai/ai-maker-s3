#include "cyd_link.h"

#include <cstring>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "CydLink"

static constexpr uint8_t kSync = 0xA5;

bool CydLink::Start(uart_port_t port, int tx_pin, int rx_pin, int baud) {
    uart_config_t uc = {};
    uc.baud_rate = baud;
    uc.data_bits = UART_DATA_8_BITS;
    uc.parity = UART_PARITY_DISABLE;
    uc.stop_bits = UART_STOP_BITS_1;
    uc.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    uc.source_clk = UART_SCLK_DEFAULT;
    // TX buffer 0: uart_write_bytes blocks until the frame is in the FIFO, so a card
    // never needs a 36 KB copy in internal RAM.
    if (uart_driver_install(port, 1024, 0, 0, nullptr, 0) != ESP_OK ||
        uart_param_config(port, &uc) != ESP_OK ||
        uart_set_pin(port, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        ESP_LOGE(TAG, "UART%d init failed", port);
        return false;
    }
    port_ = port;
    xTaskCreate(RxTask, "cyd_rx", 3072, this, 4, nullptr);
    Ping();
    ESP_LOGI(TAG, "UART%d TX=%d RX=%d %d baud", port, tx_pin, rx_pin, baud);
    return true;
}

void CydLink::Send(char type, const void* payload, size_t len) {
    if (port_ == UART_NUM_MAX) return;
    uint8_t h[5] = {kSync, (uint8_t)type, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
    std::lock_guard<std::mutex> lock(tx_mutex_);
    uart_write_bytes(port_, h, sizeof(h));
    if (len) uart_write_bytes(port_, payload, len);
}

void CydLink::SendCard(const uint8_t* jpeg, size_t len) { Send('C', jpeg, len); }
void CydLink::SendFace(const char* emotion) { Send('F', emotion, strlen(emotion)); }
void CydLink::Ping() { Send('P', nullptr, 0); }

bool CydLink::Read(void* buf, size_t n, int ms) {
    return uart_read_bytes(port_, buf, n, pdMS_TO_TICKS(ms)) == (int)n;
}

void CydLink::RxTask(void* arg) {
    auto* self = static_cast<CydLink*>(arg);
    uint8_t p[32];
    while (true) {
        uint8_t b;
        if (uart_read_bytes(self->port_, &b, 1, portMAX_DELAY) != 1 || b != kSync) continue;
        uint8_t h[4];
        if (!self->Read(h, 4, 50)) continue;
        uint32_t len = ((uint32_t)h[1] << 16) | (h[2] << 8) | h[3];
        if (len > sizeof(p) || !self->Read(p, len, 100)) continue;
        switch (h[0]) {
        case 'R':
            // Logged every time: a second "ready" means the CYD rebooted (power dip?).
            ESP_LOGI(TAG, "CYD ready: %.*s", (int)len, (const char*)p);
            self->alive_ = true;
            break;
        case 'T':
            if (len >= 5 && self->on_touch_) {
                int x = (p[0] << 8) | p[1], y = (p[2] << 8) | p[3];
                self->on_touch_(x, y, p[4] != 0);
            }
            break;
        case 'H':   // heartbeat: mode stage loops[4] ok[2] bad[2] heap[4]
            if (len >= 14) {
                ESP_LOGI(TAG, "CYD hb mode=%s stage=%d loops=%lu cards ok=%d bad=%d heap=%lu",
                         p[0] ? "card" : "face", p[1],
                         (unsigned long)((p[2] << 24) | (p[3] << 16) | (p[4] << 8) | p[5]), (p[6] << 8) | p[7],
                         (p[8] << 8) | p[9], (unsigned long)((p[10] << 24) | (p[11] << 16) | (p[12] << 8) | p[13]));
            }
            break;
        case 'A':
            if (len >= 2) ESP_LOGI(TAG, "CYD card shown in %d ms", (p[0] << 8) | p[1]);
            break;
        default:
            break;
        }
    }
}
