#pragma once
// HTTP nho tren cong 80 de chep goi bai vao the SD qua WiFi (dung trong mang nha).
//   PUT /sd/<duong dan>   ghi file (tu tao thu muc)
//   GET /sd/<thu muc>     liet ke file
// Chi chap nhan duong dan duoi /sdcard, khong co "..".

#include <dirent.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <sys/stat.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

class SdHttp {
public:
    bool Start() {
        httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
        cfg.uri_match_fn = httpd_uri_match_wildcard;
        cfg.stack_size = 6144;
        cfg.max_uri_handlers = 4;
        if (httpd_start(&server_, &cfg) != ESP_OK) {
            ESP_LOGW(kTag, "httpd start failed");
            return false;
        }
        httpd_uri_t put = {.uri = "/sd/*", .method = HTTP_PUT, .handler = OnPut, .user_ctx = nullptr};
        httpd_uri_t get = {.uri = "/sd/*", .method = HTTP_GET, .handler = OnGet, .user_ctx = nullptr};
        httpd_register_uri_handler(server_, &put);
        httpd_register_uri_handler(server_, &get);
        ESP_LOGI(kTag, "SD upload server on :80 (/sd/...)");
        return true;
    }

private:
    static constexpr const char* kTag = "SdHttp";
    httpd_handle_t server_ = nullptr;

    // "/sd/lessons/colors/pack.json" -> "/sdcard/lessons/colors/pack.json"
    static bool MapPath(const char* uri, std::string& out) {
        std::string p(uri + 3);   // bo "/sd"
        size_t q = p.find('?');
        if (q != std::string::npos) p.resize(q);
        if (p.find("..") != std::string::npos) return false;
        out = "/sdcard" + p;
        while (out.size() > 7 && out.back() == '/') out.pop_back();
        return true;
    }

    static void MakeParents(const std::string& path) {
        for (size_t i = 8; i < path.size(); i++) {
            if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0775);
        }
    }

    static esp_err_t OnPut(httpd_req_t* req) {
        std::string path;
        if (!MapPath(req->uri, path)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad path");
        MakeParents(path);
        FILE* f = fopen(path.c_str(), "wb");
        if (f == nullptr) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        char buf[2048];
        int left = req->content_len;
        while (left > 0) {
            int n = httpd_req_recv(req, buf, std::min(left, int(sizeof(buf))));
            if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
            if (n <= 0) { fclose(f); remove(path.c_str()); return ESP_FAIL; }
            fwrite(buf, 1, n, f);
            left -= n;
        }
        fclose(f);
        ESP_LOGI(kTag, "wrote %s (%d B)", path.c_str(), req->content_len);
        return httpd_resp_sendstr(req, "ok\n");
    }

    static esp_err_t OnGet(httpd_req_t* req) {
        std::string path;
        if (!MapPath(req->uri, path)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad path");
        DIR* d = opendir(path.c_str());
        if (d == nullptr) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no such dir");
        httpd_resp_set_type(req, "text/plain");
        while (dirent* e = readdir(d)) {
            std::string full = path + "/" + e->d_name;
            struct stat st = {};
            stat(full.c_str(), &st);
            std::string line = std::string(e->d_name) + (e->d_type == DT_DIR ? "/ " : " ") +
                               std::to_string(long(st.st_size)) + "\n";
            httpd_resp_sendstr_chunk(req, line.c_str());
        }
        closedir(d);
        return httpd_resp_sendstr_chunk(req, nullptr);
    }
};
