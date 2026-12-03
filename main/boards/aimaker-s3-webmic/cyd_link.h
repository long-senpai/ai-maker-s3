// UART link to the CYD 2.8" screen running ~/dev/esp32/cyd-display.
// Frame: 0xA5, type, len[3] big-endian, payload.
//   S3 -> CYD: 'C' JPEG card, 'F' emotion name (face mode), 'B' backlight, 'P' ping
//   CYD -> S3: 'R' ready, 'A' card shown, 'T' touch x[2] y[2] mode[1] rawx[2] rawy[2]
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>

#include <driver/uart.h>

class CydLink {
public:
    // x, y in the coordinates of the CYD's current mode; card = true in card (landscape) mode.
    using TouchHandler = std::function<void(int x, int y, bool card)>;

    bool Start(uart_port_t port, int tx_pin, int rx_pin, int baud);
    void SendCard(const uint8_t* jpeg, size_t len);
    void SendFace(const char* emotion);
    void Ping();
    void SetTouchHandler(TouchHandler h) { on_touch_ = std::move(h); }
    // True once the CYD answered (boot 'R' or a ping reply).
    bool alive() const { return alive_; }

private:
    void Send(char type, const void* payload, size_t len);
    bool Read(void* buf, size_t n, int ms);
    static void RxTask(void* arg);

    uart_port_t port_ = UART_NUM_MAX;
    std::mutex tx_mutex_;
    TouchHandler on_touch_;
    volatile bool alive_ = false;
};
