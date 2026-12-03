#pragma once
// Trang quan ly robot (HTTP cong 80, khong can https vi robot co micro rieng).
//   GET /          trang web (web/index.html, gzip luc build)
//   GET /ws        WebSocket: client gui {"cmd":...}, board tra loi JSON co "type"
//   GET /face.bin  khung hinh mat dang hien tren TFT, RGB565 little-endian
//   GET /cam.jpg   anh chup camera (JPEG 320x240; ?full=1 de lay 640x480)
//   GET :81/stream video MJPEG 320x240 (~6-8 hinh/giay), server rieng de khong lam cham cong 80

#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "jpg/image_to_jpeg.h"
#include "application.h"
#include "web_mic_cert.h"
#include "web_mic_codec.h"
#include <esp_https_server.h>

extern const uint8_t kCarWebGzStart[] asm("_binary_web_index_html_gz_start");
extern const uint8_t kCarWebGzEnd[] asm("_binary_web_index_html_gz_end");

class CarWeb {
public:
    using CommandHandler = std::function<std::string(const std::string&)>;
    using FrameProvider = std::function<bool(std::vector<uint16_t>*, int*, int*)>;
    // Anh/GIF lam mat: px (PSRAM, n khung RGB565 dung kich thuoc man), n = 0 la bo anh. Tra loi JSON.
    // map: "0,4,0,..." khung cho tung bieu cam (thu tu face::ExprName), rong = chay lap nhu GIF; listen = khung khi nghe
    using ImageSink = std::function<std::string(uint16_t* px, size_t bytes, int frames, int delay_ms,
                                                const std::string& map, int listen)>;
    void SetImageSink(ImageSink s) { image_sink_ = std::move(s); }

    void SetCommandHandler(CommandHandler h) { command_handler_ = std::move(h); }
    void SetFrameProvider(FrameProvider f) { frame_provider_ = std::move(f); }
    void SetCameraAvailable(bool on) { camera_ = on; }
    // Micro dien thoai: trang https (cong 443) gui "start"/"stop" + PCM 16 kHz mono int16
    void SetMicCodec(WebMicCodec* codec) { mic_codec_ = codec; }
    // Xoay 90 do theo chieu kim dong ho (phan mem); 180 do lam bang lat cam bien o board
    void SetRotate90(bool on) { rot90_ = on; }

    bool Start() {
        if (server_ != nullptr) return true;
        httpd_config_t conf = HTTPD_DEFAULT_CONFIG();
        conf.server_port = 80;
        conf.max_open_sockets = 6;
        conf.stack_size = 10240;   // JSON tra loi + ma hoa JPEG
        conf.lru_purge_enable = true;
        if (httpd_start(&server_, &conf) != ESP_OK) {
            ESP_LOGE(kTag, "Failed to start web server");
            server_ = nullptr;
            return false;
        }
        Register("/", HandleIndex, false);
        Register("/ws", HandleWebSocket, true);
        Register("/face.bin", HandleFace, false);
        Register("/cam.jpg", HandleCamera, false);
        {
            httpd_uri_t u = {};
            u.uri = "/face_img";
            u.method = HTTP_POST;
            u.handler = HandleFaceImage;
            u.user_ctx = this;
            httpd_register_uri_handler(server_, &u);
        }
        ESP_LOGI(kTag, "Robot web page on port 80");
        StartStreamServer();
        StartHttpsServer();
        return true;
    }

private:
    static constexpr const char* kTag = "CarWeb";
    httpd_handle_t server_ = nullptr;
    CommandHandler command_handler_;
    FrameProvider frame_provider_;
    ImageSink image_sink_;
    bool camera_ = false;
    std::mutex camera_mutex_;

    httpd_handle_t stream_server_ = nullptr;
    httpd_handle_t https_server_ = nullptr;
    WebMicCodec* mic_codec_ = nullptr;
    std::atomic<bool> phone_streaming_{false};

    // Trinh duyet chi cho dung micro tren trang https: cung trang + /ws tren cong 443 (chung chi tu ky)
    void StartHttpsServer() {
        if (mic_codec_ == nullptr || https_server_ != nullptr) return;
        httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
        conf.servercert = reinterpret_cast<const uint8_t*>(kWebMicCertPem);
        conf.servercert_len = sizeof(kWebMicCertPem);
        conf.prvtkey_pem = reinterpret_cast<const uint8_t*>(kWebMicKeyPem);
        conf.prvtkey_len = sizeof(kWebMicKeyPem);
        conf.httpd.max_open_sockets = 3;
        conf.httpd.ctrl_port = 32770;
        conf.httpd.stack_size = 10240;
        conf.httpd.lru_purge_enable = true;
        if (httpd_ssl_start(&https_server_, &conf) != ESP_OK) {
            ESP_LOGW(kTag, "HTTPS server failed: phone microphone off");
            https_server_ = nullptr;
            return;
        }
        httpd_uri_t u = {};
        u.uri = "/";
        u.method = HTTP_GET;
        u.handler = HandleIndex;
        u.user_ctx = this;
        httpd_register_uri_handler(https_server_, &u);
        u.uri = "/ws";
        u.handler = HandleWebSocket;
        u.is_websocket = true;
        httpd_register_uri_handler(https_server_, &u);
        u.uri = "/face.bin";
        u.handler = HandleFace;
        u.is_websocket = false;
        httpd_register_uri_handler(https_server_, &u);
        u.uri = "/cam.jpg";
        u.handler = HandleCamera;
        httpd_register_uri_handler(https_server_, &u);
        ESP_LOGI(kTag, "Phone microphone page on https port 443");
    }

    void PhoneMic(bool on) {
        if (mic_codec_ == nullptr) return;
        if (on) {
            mic_codec_->SetWebActive(true);
            phone_streaming_ = true;
            ESP_LOGI(kTag, "Phone microphone on");
            Application::GetInstance().StartListening();
        } else if (phone_streaming_.exchange(false)) {
            mic_codec_->SetWebActive(false);
            ESP_LOGI(kTag, "Phone microphone off");
            Application::GetInstance().StopListening();
        }
    }
    std::atomic<bool> rot90_{false};

    // Server video rieng (cong 81): mot ket noi dai, stack trong PSRAM (khong ghi flash)
    void StartStreamServer() {
        if (!camera_ || stream_server_ != nullptr) return;
        httpd_config_t conf = HTTPD_DEFAULT_CONFIG();
        conf.server_port = 81;
        conf.ctrl_port = 32769;
        conf.max_open_sockets = 2;
        conf.stack_size = 8192;
        conf.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        conf.task_priority = 2;   // thap hon am thanh
        conf.lru_purge_enable = true;
        if (httpd_start(&stream_server_, &conf) != ESP_OK) {
            ESP_LOGW(kTag, "Camera stream server failed");
            stream_server_ = nullptr;
            return;
        }
        httpd_uri_t u = {};
        u.uri = "/stream";
        u.method = HTTP_GET;
        u.handler = HandleStream;
        u.user_ctx = this;
        httpd_register_uri_handler(stream_server_, &u);
        ESP_LOGI(kTag, "Camera stream on port 81");
    }

    // Lay 1 khung camera, doi sang RGB565 little-endian; half = thu nho 2 lan (320x240).
    // Tra ve buffer PSRAM (nguoi goi heap_caps_free) hoac nullptr.
    uint16_t* Grab(bool half, bool fresh, int* w, int* h) {
        std::lock_guard<std::mutex> lock(camera_mutex_);
        camera_fb_t* fb = esp_camera_fb_get();
        if (fresh && fb != nullptr) {   // khung cu dang cho trong hang: bo, lay khung moi
            esp_camera_fb_return(fb);
            fb = esp_camera_fb_get();
        }
        if (fb == nullptr) return nullptr;
        uint16_t* out = nullptr;
        if (fb->format == PIXFORMAT_RGB565) {
            const int sw = fb->width, sh = fb->height, step = half ? 2 : 1;
            *w = sw / step;
            *h = sh / step;
            out = static_cast<uint16_t*>(heap_caps_malloc(size_t(*w) * *h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (out != nullptr) {
                const uint16_t* src = reinterpret_cast<const uint16_t*>(fb->buf);
                for (int y = 0; y < *h; y++) {
                    const uint16_t* row = src + size_t(y * step) * sw;
                    uint16_t* dst = out + size_t(y) * *w;
                    for (int x = 0; x < *w; x++) dst[x] = __builtin_bswap16(row[x * step]);   // cam = big-endian
                }
            }
        }
        esp_camera_fb_return(fb);
        if (out != nullptr && rot90_) {   // xoay 90 do theo chieu kim dong ho
            const int ow = *w, oh = *h;
            uint16_t* r = static_cast<uint16_t*>(heap_caps_malloc(size_t(ow) * oh * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (r != nullptr) {
                for (int y = 0; y < oh; y++)
                    for (int x = 0; x < ow; x++) r[size_t(x) * oh + (oh - 1 - y)] = out[size_t(y) * ow + x];
                heap_caps_free(out);
                out = r;
                *w = oh;
                *h = ow;
            }
        }
        return out;
    }

    static esp_err_t HandleStream(httpd_req_t* req) {
        auto* self = static_cast<CarWeb*>(req->user_ctx);
        static const char* kBoundary = "frame";
        httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=frame");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
        std::vector<uint8_t> jpg;
        jpg.reserve(24 * 1024);
        while (true) {
            int64_t t0 = esp_timer_get_time();
            int w = 0, h = 0;
            uint16_t* rgb = self->Grab(true, false, &w, &h);
            if (rgb == nullptr) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
            jpg.clear();
            bool ok = image_to_jpeg_cb(
                reinterpret_cast<uint8_t*>(rgb), size_t(w) * h * 2, w, h, V4L2_PIX_FMT_RGB565, 55,
                [](void* arg, size_t, const void* data, size_t len) -> size_t {
                    if (data == nullptr || len == 0) return 0;
                    auto* v = static_cast<std::vector<uint8_t>*>(arg);
                    v->insert(v->end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + len);
                    return len;
                },
                &jpg);
            heap_caps_free(rgb);
            if (!ok || jpg.empty()) continue;
            char head[96];
            int n = snprintf(head, sizeof(head), "\r\n--%s\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                             kBoundary, unsigned(jpg.size()));
            if (httpd_resp_send_chunk(req, head, n) != ESP_OK ||
                httpd_resp_send_chunk(req, reinterpret_cast<const char*>(jpg.data()), jpg.size()) != ESP_OK) {
                break;   // nguoi xem da dong trang
            }
            // ~7 hinh/giay toi da: nhuong CPU cho am thanh va mat robot
            int64_t spent_ms = (esp_timer_get_time() - t0) / 1000;
            vTaskDelay(pdMS_TO_TICKS(std::max<int64_t>(20, 140 - spent_ms)));
        }
        return ESP_OK;
    }

    void Register(const char* uri, esp_err_t (*handler)(httpd_req_t*), bool ws) {
        httpd_uri_t u = {};
        u.uri = uri;
        u.method = HTTP_GET;
        u.handler = handler;
        u.user_ctx = this;
        u.is_websocket = ws;
        httpd_register_uri_handler(server_, &u);
    }

    static esp_err_t HandleIndex(httpd_req_t* req) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        return httpd_resp_send(req, reinterpret_cast<const char*>(kCarWebGzStart), kCarWebGzEnd - kCarWebGzStart);
    }

    static esp_err_t HandleWebSocket(httpd_req_t* req) {
        auto* self = static_cast<CarWeb*>(req->user_ctx);
        if (req->method == HTTP_GET) return ESP_OK;   // handshake
        httpd_ws_frame_t frame = {};
        esp_err_t ret = httpd_ws_recv_frame(req, &frame, 0);
        if (ret != ESP_OK) return ret;
        if (frame.len > 16384) return ESP_FAIL;
        std::vector<uint8_t> payload(frame.len + 1, 0);
        if (frame.len > 0) {
            frame.payload = payload.data();
            ret = httpd_ws_recv_frame(req, &frame, frame.len);
            if (ret != ESP_OK) return ret;
        }
        if (frame.type == HTTPD_WS_TYPE_BINARY) {   // PCM tu micro dien thoai
            if (self->mic_codec_ != nullptr && frame.len >= 2) {
                std::vector<int16_t> samples(frame.len / 2);
                memcpy(samples.data(), payload.data(), samples.size() * 2);
                self->mic_codec_->PushSamples(samples.data(), samples.size());
            }
            return ESP_OK;
        }
        if (frame.type == HTTPD_WS_TYPE_CLOSE) {
            self->PhoneMic(false);
            return ESP_OK;
        }
        if (frame.type == HTTPD_WS_TYPE_TEXT && frame.len == 5 && memcmp(payload.data(), "start", 5) == 0) {
            self->PhoneMic(true);
            return ESP_OK;
        }
        if (frame.type == HTTPD_WS_TYPE_TEXT && frame.len == 4 && memcmp(payload.data(), "stop", 4) == 0) {
            self->PhoneMic(false);
            return ESP_OK;
        }
        if (frame.type != HTTPD_WS_TYPE_TEXT || !self->command_handler_) return ESP_OK;
        std::string reply = self->command_handler_(std::string(reinterpret_cast<char*>(payload.data()), frame.len));
        if (!reply.empty()) {
            httpd_ws_frame_t out = {};
            out.final = true;
            out.type = HTTPD_WS_TYPE_TEXT;
            out.payload = reinterpret_cast<uint8_t*>(reply.data());
            out.len = reply.size();
            httpd_ws_send_frame(req, &out);
        }
        return ESP_OK;
    }

    // POST /face_img?n=<so khung>&ms=<ms moi khung>, than = n khung RGB565 little-endian (cung dinh dang /face.bin)
    static esp_err_t HandleFaceImage(httpd_req_t* req) {
        auto* self = static_cast<CarWeb*>(req->user_ctx);
        char q[160] = {}, v[12] = {}, mp[96] = {};
        int n = 0, ms = 100, listen = -1;
        if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
            if (httpd_query_key_value(q, "n", v, sizeof(v)) == ESP_OK) n = atoi(v);
            if (httpd_query_key_value(q, "ms", v, sizeof(v)) == ESP_OK) ms = atoi(v);
            if (httpd_query_key_value(q, "listen", v, sizeof(v)) == ESP_OK) listen = atoi(v);
            httpd_query_key_value(q, "map", mp, sizeof(mp));
        }
        const size_t len = req->content_len;
        if (!self->image_sink_ || n < 0 || n > 120 || len > 2 * 1024 * 1024 || (n > 0 && len == 0)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad image");
            return ESP_OK;
        }
        uint16_t* px = nullptr;
        if (len > 0) {
            px = static_cast<uint16_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (px == nullptr) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
                return ESP_OK;
            }
            size_t got = 0;
            while (got < len) {
                int r = httpd_req_recv(req, reinterpret_cast<char*>(px) + got, std::min<size_t>(len - got, 8192));
                if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
                if (r <= 0) {
                    heap_caps_free(px);
                    return ESP_FAIL;
                }
                got += r;
            }
        }
        std::string reply = self->image_sink_(px, len, n, ms, mp, listen);   // sink giu px (hoac tu giai phong)
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, reply.c_str());
    }

    static esp_err_t HandleFace(httpd_req_t* req) {
        auto* self = static_cast<CarWeb*>(req->user_ctx);
        std::vector<uint16_t> px;
        int w = 0, h = 0;
        if (!self->frame_provider_ || !self->frame_provider_(&px, &w, &h)) {
            httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no frame");
            return ESP_OK;
        }
        char dim[16];
        snprintf(dim, sizeof(dim), "%dx%d", w, h);
        httpd_resp_set_type(req, "application/octet-stream");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "X-Size", dim);
        return httpd_resp_send(req, reinterpret_cast<const char*>(px.data()), px.size() * 2);
    }

    // Camera co 2 frame buffer: Esp32Camera giu mot cai sau khi AI chup anh, cai con lai cho trang web.
    static esp_err_t HandleCamera(httpd_req_t* req) {
        auto* self = static_cast<CarWeb*>(req->user_ctx);
        if (!self->camera_) {
            httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no camera");
            return ESP_OK;
        }
        char q[16] = {};
        bool full = httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && strstr(q, "full=1") != nullptr;
        int w = 0, h = 0;
        uint16_t* rgb = self->Grab(!full, true, &w, &h);
        if (rgb == nullptr) {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "capture failed");
            return ESP_OK;
        }
        httpd_resp_set_type(req, "image/jpeg");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        bool ok = image_to_jpeg_cb(
            reinterpret_cast<uint8_t*>(rgb), size_t(w) * h * 2, w, h, V4L2_PIX_FMT_RGB565, full ? 75 : 60,
            [](void* arg, size_t, const void* data, size_t len) -> size_t {
                if (data == nullptr || len == 0) return 0;
                auto* r = static_cast<httpd_req_t*>(arg);
                return httpd_resp_send_chunk(r, static_cast<const char*>(data), len) == ESP_OK ? len : 0;
            },
            req);
        heap_caps_free(rgb);
        if (!ok) ESP_LOGW(kTag, "JPEG encode failed");
        return httpd_resp_send_chunk(req, nullptr, 0);
    }
};
