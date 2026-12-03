#include "web_mic_server.h"

#include "application.h"
#include "web_mic_cert.h"
#include "web_mic_codec.h"

#include <esp_https_server.h>
#include <esp_log.h>

#include <cstring>
#include <vector>

#define TAG "WebMicServer"

// web/index.html, gzipped by main/CMakeLists.txt.
extern const uint8_t kWebPageGzStart[] asm("_binary_web_index_html_gz_start");
extern const uint8_t kWebPageGzEnd[] asm("_binary_web_index_html_gz_end");

// One frame holds at most this many bytes of PCM (about 0.5 s at 16 kHz).
static constexpr size_t kMaxFrameBytes = 16384;

WebMicServer::WebMicServer(WebMicCodec* codec) : codec_(codec) {}

bool WebMicServer::Start() {
    if (server_ != nullptr) {
        return true;
    }

    httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
    conf.servercert = reinterpret_cast<const uint8_t*>(kWebMicCertPem);
    conf.servercert_len = sizeof(kWebMicCertPem);
    conf.prvtkey_pem = reinterpret_cast<const uint8_t*>(kWebMicKeyPem);
    conf.prvtkey_len = sizeof(kWebMicKeyPem);
    conf.httpd.max_open_sockets = 4;
    conf.httpd.ctrl_port = 32770;
    conf.httpd.lru_purge_enable = true;

    if (httpd_ssl_start(&server_, &conf) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTPS server");
        server_ = nullptr;
        return false;
    }

    RegisterHandlers(server_);

    httpd_config_t http_conf = HTTPD_DEFAULT_CONFIG();
    http_conf.server_port = 80;
    http_conf.ctrl_port = 32771;
    http_conf.max_open_sockets = 4;
    // Command handlers build JSON replies (status, OLED frame): 4 KB overflows.
    http_conf.stack_size = 10240;
    http_conf.lru_purge_enable = true;
    if (httpd_start(&http_server_, &http_conf) == ESP_OK) {
        RegisterHandlers(http_server_);
    } else {
        ESP_LOGW(TAG, "Failed to start HTTP server");
        http_server_ = nullptr;
    }

    ESP_LOGI(TAG, "Web page started on ports 443 and 80");
    return true;
}

void WebMicServer::RegisterHandlers(httpd_handle_t server) {
    httpd_uri_t index_uri = {};
    index_uri.uri = "/";
    index_uri.method = HTTP_GET;
    index_uri.handler = HandleIndex;
    index_uri.user_ctx = this;
    httpd_register_uri_handler(server, &index_uri);

    httpd_uri_t ws_uri = {};
    ws_uri.uri = "/ws";
    ws_uri.method = HTTP_GET;
    ws_uri.handler = HandleWebSocket;
    ws_uri.user_ctx = this;
    ws_uri.is_websocket = true;
    httpd_register_uri_handler(server, &ws_uri);
}

esp_err_t WebMicServer::HandleIndex(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, reinterpret_cast<const char*>(kWebPageGzStart), kWebPageGzEnd - kWebPageGzStart);
}

esp_err_t WebMicServer::HandleWebSocket(httpd_req_t* req) {
    auto* self = static_cast<WebMicServer*>(req->user_ctx);
    if (req->method == HTTP_GET) {
        ESP_LOGI(TAG, "Phone connected");
        return ESP_OK;
    }

    httpd_ws_frame_t frame = {};
    esp_err_t ret = httpd_ws_recv_frame(req, &frame, 0);
    if (ret != ESP_OK) {
        return ret;
    }
    if (frame.len > kMaxFrameBytes) {
        ESP_LOGW(TAG, "Frame too large: %u bytes", static_cast<unsigned>(frame.len));
        return ESP_FAIL;
    }

    std::vector<uint8_t> payload(frame.len + 1, 0);
    if (frame.len > 0) {
        frame.payload = payload.data();
        ret = httpd_ws_recv_frame(req, &frame, frame.len);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    switch (frame.type) {
        case HTTPD_WS_TYPE_BINARY:
            if (frame.len >= 2) {
                const size_t count = frame.len / 2;
                std::vector<int16_t> samples(count);
                std::memcpy(samples.data(), payload.data(), count * 2);
                self->codec_->PushSamples(samples.data(), count);
            }
            break;
        case HTTPD_WS_TYPE_TEXT:
            self->HandleText(req, reinterpret_cast<const char*>(payload.data()), frame.len);
            break;
        case HTTPD_WS_TYPE_CLOSE:
            if (self->streaming_.exchange(false)) {
                self->codec_->SetWebActive(false);
                Application::GetInstance().StopListening();
            }
            ESP_LOGI(TAG, "Phone disconnected");
            break;
        default:
            break;
    }
    return ESP_OK;
}

void WebMicServer::HandleText(httpd_req_t* req, const char* text, size_t len) {
    if (len > 0 && text[0] == '{') {
        if (!command_handler_) return;
        std::string reply = command_handler_(std::string(text, len));
        if (!reply.empty()) {
            httpd_ws_frame_t out = {};
            out.final = true;
            out.type = HTTPD_WS_TYPE_TEXT;
            out.payload = reinterpret_cast<uint8_t*>(reply.data());
            out.len = reply.size();
            if (httpd_ws_send_frame(req, &out) != ESP_OK) {
                ESP_LOGW(TAG, "Failed to send reply");
            }
        }
        return;
    }
    if (len == 5 && std::memcmp(text, "start", 5) == 0) {
        codec_->SetWebActive(true);
        streaming_ = true;
        ESP_LOGI(TAG, "Phone microphone on");
        Application::GetInstance().StartListening();
    } else if (len == 4 && std::memcmp(text, "stop", 4) == 0) {
        if (streaming_.exchange(false)) {
            codec_->SetWebActive(false);
            ESP_LOGI(TAG, "Phone microphone off, back to INMP441");
            Application::GetInstance().StopListening();
        }
    } else {
        ESP_LOGW(TAG, "Unknown command (%u bytes)", static_cast<unsigned>(len));
    }
}
