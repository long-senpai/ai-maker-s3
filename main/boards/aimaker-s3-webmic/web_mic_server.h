#ifndef _WEB_MIC_SERVER_H
#define _WEB_MIC_SERVER_H

#include <esp_http_server.h>

#include <atomic>
#include <functional>
#include <string>

class WebMicCodec;

// HTTPS (port 443) and HTTP (port 80) servers that serve a push-to-talk page and receives the phone's
// microphone audio over a WebSocket at /ws. The phone microphone needs
// https; the settings work on plain http (no certificate warning). While the page streams, the
// phone replaces the INMP441 as the audio input.
//   text frame "start" -> begin listening
//   text frame "stop"  -> stop listening
//   binary frame       -> 16 kHz mono int16 little-endian PCM
//   text frame "{...}" -> JSON command for the board (settings page); the
//                         handler's non-empty reply is sent back as text
class WebMicServer {
public:
    using CommandHandler = std::function<std::string(const std::string&)>;

    explicit WebMicServer(WebMicCodec* codec);
    bool Start();
    bool started() const { return server_ != nullptr; }
    void SetCommandHandler(CommandHandler handler) { command_handler_ = std::move(handler); }

private:
    static esp_err_t HandleIndex(httpd_req_t* req);
    static esp_err_t HandleWebSocket(httpd_req_t* req);
    void HandleText(httpd_req_t* req, const char* text, size_t len);
    void RegisterHandlers(httpd_handle_t server);

    WebMicCodec* codec_;
    httpd_handle_t server_ = nullptr;       // https
    httpd_handle_t http_server_ = nullptr;  // http
    std::atomic<bool> streaming_{false};
    CommandHandler command_handler_;
};

#endif  // _WEB_MIC_SERVER_H
