#include "zing_client.h"
#include "aimaker_secrets.h"

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <miniz.h>
#include <psa/crypto.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <strings.h>

#define TAG "Zing"

namespace zing {
namespace {

constexpr const char* kDomain = "https://zingmp3.vn";
constexpr const char* kApiKey = AIMAKER_ZING_API_KEY;
constexpr const char* kSecret = AIMAKER_ZING_SECRET;
constexpr const char* kVersion = "1.22.4";
constexpr const char* kUserAgent = "Mozilla/5.0 (X11; Linux x86_64) Chrome/130 Safari/537.36";
constexpr size_t kMaxBody = 256 * 1024;

std::mutex g_mutex;
std::string g_cookies;  // "name=value; name2=value2"

std::string Hex(const uint8_t* data, size_t len) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; i++) {
        out += hex[data[i] >> 4];
        out += hex[data[i] & 15];
    }
    return out;
}

std::string Sha256Hex(const std::string& in) {
    uint8_t out[32];
    size_t len = 0;
    psa_hash_compute(PSA_ALG_SHA_256, reinterpret_cast<const uint8_t*>(in.data()), in.size(), out,
                     sizeof(out), &len);
    return Hex(out, len);
}

// HMAC-SHA512 built on the PSA hash call; the key is shorter than one block.
std::string HmacSha512Hex(const std::string& key, const std::string& msg) {
    constexpr size_t kBlock = 128;
    std::string ipad(kBlock, 0x36), opad(kBlock, 0x5c);
    for (size_t i = 0; i < key.size() && i < kBlock; i++) {
        ipad[i] ^= key[i];
        opad[i] ^= key[i];
    }
    uint8_t inner[64], outer[64];
    size_t len = 0;
    std::string a = ipad + msg;
    psa_hash_compute(PSA_ALG_SHA_512, reinterpret_cast<const uint8_t*>(a.data()), a.size(), inner,
                     sizeof(inner), &len);
    std::string b = opad + std::string(reinterpret_cast<char*>(inner), 64);
    psa_hash_compute(PSA_ALG_SHA_512, reinterpret_cast<const uint8_t*>(b.data()), b.size(), outer,
                     sizeof(outer), &len);
    return Hex(outer, 64);
}

std::string UrlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// signed_params must be sorted by key and only contain ctime/id/type/page/count/version.
std::string ApiUrl(const std::string& path, std::vector<std::pair<std::string, std::string>> signed_params,
                   const std::string& extra) {
    char ctime[16];
    snprintf(ctime, sizeof(ctime), "%lld", static_cast<long long>(time(nullptr)));
    signed_params.push_back({"ctime", ctime});
    signed_params.push_back({"version", kVersion});
    std::sort(signed_params.begin(), signed_params.end());
    std::string concat, query;
    for (auto& [k, v] : signed_params) {
        concat += k + "=" + v;
        query += "&" + k + "=" + UrlEncode(v);
    }
    std::string sig = HmacSha512Hex(kSecret, path + Sha256Hex(concat));
    return std::string(kDomain) + path + "?" + query.substr(1) + extra + "&apiKey=" + kApiKey + "&sig=" + sig;
}

struct Response {
    std::string body;
    std::string cookies;
};

esp_err_t OnEvent(esp_http_client_event_t* e) {
    auto* r = static_cast<Response*>(e->user_data);
    if (e->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(e->header_key, "Set-Cookie") == 0) {
        std::string v = e->header_value;
        v = v.substr(0, v.find(';'));
        if (!r->cookies.empty()) r->cookies += "; ";
        r->cookies += v;
    } else if (e->event_id == HTTP_EVENT_ON_DATA && r->body.size() + e->data_len <= kMaxBody) {
        r->body.append(static_cast<const char*>(e->data), e->data_len);
    }
    return ESP_OK;
}

bool Get(const std::string& url, Response* r, std::string* error) {
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    // IPv4: zingmp3.vn tra ca AAAA; duong IPv6 cua robot chap chon lam ket noi treo toi het timeout
    cfg.addr_type = HTTP_ADDR_TYPE_INET;
    cfg.event_handler = OnEvent;
    cfg.user_data = r;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 10000;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 2048;
    cfg.user_agent = kUserAgent;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        *error = "http init failed";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_cookies.empty()) esp_http_client_set_header(client, "Cookie", g_cookies.c_str());
    }
    esp_http_client_set_header(client, "Accept", "application/json, text/plain, */*");
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "GET %.60s -> %d, %u bytes, cookies %u", url.c_str(), status,
             static_cast<unsigned>(r->body.size()), static_cast<unsigned>(r->cookies.size()));
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        *error = std::string("network error: ") + esp_err_to_name(err);
        return false;
    }
    if (!r->cookies.empty()) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_cookies = r->cookies;
    }
    if (status != 200) {
        *error = "http status " + std::to_string(status);
        return false;
    }
    return true;
}

// Zing answers gzip even when asked for identity. Inflates a gzip body in
// place; leaves other bodies untouched.
bool Gunzip(std::string* body) {
    const auto* in = reinterpret_cast<const uint8_t*>(body->data());
    size_t len = body->size();
    if (len < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) return true;
    const uint8_t flags = in[3];
    size_t pos = 10;
    if (flags & 4) pos += 2 + (in[pos] | (in[pos + 1] << 8));  // FEXTRA
    if (flags & 8) while (pos < len && in[pos++] != 0) {}        // FNAME
    if (flags & 16) while (pos < len && in[pos++] != 0) {}       // FCOMMENT
    if (flags & 2) pos += 2;                                      // FHCRC
    if (pos >= len - 8) return false;
    const uint32_t size = in[len - 4] | (in[len - 3] << 8) | (in[len - 2] << 16) | (uint32_t(in[len - 1]) << 24);
    if (size == 0 || size > kMaxBody * 8) return false;
    std::string out(size, '\0');
    // The decompressor state is ~11 KB: keep it off the task stack.
    auto* d = static_cast<tinfl_decompressor*>(heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM));
    if (d == nullptr) return false;
    tinfl_init(d);
    size_t in_bytes = len - pos - 8;
    size_t out_bytes = size;
    auto* dst = reinterpret_cast<mz_uint8*>(out.data());
    tinfl_status st = tinfl_decompress(d, in + pos, &in_bytes, dst, dst, &out_bytes,
                                       TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    heap_caps_free(d);
    if (st != TINFL_STATUS_DONE) {
        ESP_LOGW(TAG, "gunzip failed: %d", static_cast<int>(st));
        return false;
    }
    out.resize(out_bytes);
    *body = std::move(out);
    return true;
}

// Calls the API and returns the "data" object (caller frees the root).
cJSON* CallApi(const std::string& url, cJSON** root, std::string* error) {
    bool need_cookies;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        need_cookies = g_cookies.empty();
    }
    if (need_cookies) {
        Response home;
        std::string ignored;
        Get(std::string(kDomain) + "/", &home, &ignored);  // sets zmp3_rqid
    }
    Response r;
    if (!Get(url, &r, error)) return nullptr;
    if (!Gunzip(&r.body)) {
        *error = "cannot unzip the answer";
        return nullptr;
    }
    // Charts are 300-500 KB of JSON. cJSON makes thousands of small nodes,
    // which would go to the scarce internal RAM; put them in PSRAM instead.
    // free() releases memory from either heap, so other tasks parsing JSON
    // meanwhile are not affected.
    static cJSON_Hooks psram_hooks = {
        [](size_t size) { return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT); }, free};
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        cJSON_InitHooks(&psram_hooks);
        *root = cJSON_ParseWithLength(r.body.data(), r.body.size());
        cJSON_InitHooks(nullptr);
    }
    if (*root == nullptr) {
        const auto* b = reinterpret_cast<const uint8_t*>(r.body.data());
        ESP_LOGW(TAG, "Bad JSON (%u bytes, starts %02x %02x %02x %02x): %.120s", static_cast<unsigned>(r.body.size()),
                 r.body.size() > 0 ? b[0] : 0, r.body.size() > 1 ? b[1] : 0, r.body.size() > 2 ? b[2] : 0,
                 r.body.size() > 3 ? b[3] : 0, r.body.c_str());
        *error = "bad json";
        return nullptr;
    }
    cJSON* err = cJSON_GetObjectItem(*root, "err");
    if (!cJSON_IsNumber(err) || err->valueint != 0) {
        cJSON* msg = cJSON_GetObjectItem(*root, "msg");
        *error = std::string("zing error ") + (cJSON_IsNumber(err) ? std::to_string(err->valueint) : "?") + ": " +
                 (cJSON_IsString(msg) ? msg->valuestring : "");
        if (cJSON_IsNumber(err) && err->valueint == -403) {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_cookies.clear();  // fetch fresh cookies next time
        }
        return nullptr;
    }
    return cJSON_GetObjectItem(*root, "data");
}

// Reads song objects (encodeId, title, artistsNames, streamingStatus).
void ParseSongs(cJSON* items, size_t max_songs, std::vector<Song>* songs) {
    cJSON* item;
    cJSON_ArrayForEach(item, items) {
        if (songs->size() >= max_songs) break;
        cJSON* id = cJSON_GetObjectItem(item, "encodeId");
        cJSON* title = cJSON_GetObjectItem(item, "title");
        cJSON* artists = cJSON_GetObjectItem(item, "artistsNames");
        cJSON* status = cJSON_GetObjectItem(item, "streamingStatus");
        cJSON* duration = cJSON_GetObjectItem(item, "duration");
        if (!cJSON_IsString(id) || !cJSON_IsString(title)) continue;
        Song s;
        s.id = id->valuestring;
        s.title = title->valuestring;
        s.artists = cJSON_IsString(artists) ? artists->valuestring : "";
        s.vip = cJSON_IsNumber(status) && status->valueint == 2;
        s.duration = cJSON_IsNumber(duration) ? duration->valueint : 0;
        songs->push_back(std::move(s));
    }
}

}  // namespace

bool Search(const std::string& query, std::vector<Song>* songs, std::string* error) {
    psa_crypto_init();
    std::string url = ApiUrl("/api/v2/search", {{"count", "10"}, {"page", "1"}, {"type", "song"}},
                             "&q=" + UrlEncode(query));
    cJSON* root = nullptr;
    cJSON* data = CallApi(url, &root, error);
    if (data != nullptr) {
        ParseSongs(cJSON_GetObjectItem(data, "items"), 10, songs);
        if (songs->empty()) *error = "no song found";
    }
    cJSON_Delete(root);
    return !songs->empty();
}

bool GetChart(Chart chart, size_t max_songs, std::vector<Song>* songs, std::string* error) {
    psa_crypto_init();
    const bool realtime = chart == Chart::kRealtime;
    cJSON* root = nullptr;
    cJSON* data = CallApi(ApiUrl(realtime ? "/api/v2/page/get/chart-home" : "/api/v2/page/get/newrelease-chart",
                                 {}, ""),
                          &root, error);
    if (data != nullptr) {
        // chart-home: data.RTChart.items; newrelease-chart: data.items
        cJSON* items = realtime ? cJSON_GetObjectItem(cJSON_GetObjectItem(data, "RTChart"), "items")
                                : cJSON_GetObjectItem(data, "items");
        ParseSongs(items, max_songs, songs);
        if (songs->empty()) *error = "chart is empty";
    }
    cJSON_Delete(root);
    return !songs->empty();
}

bool GetStreamUrl(const std::string& id, std::string* url, std::string* error) {
    psa_crypto_init();
    cJSON* root = nullptr;
    cJSON* data = CallApi(ApiUrl("/api/v2/song/get/streaming", {{"id", id}}, ""), &root, error);
    bool ok = false;
    if (data != nullptr) {
        cJSON* link = cJSON_GetObjectItem(data, "128");
        if (cJSON_IsString(link) && std::strncmp(link->valuestring, "http", 4) == 0) {
            *url = link->valuestring;
            ok = true;
        } else {
            *error = "song is VIP only";
        }
    }
    cJSON_Delete(root);
    return ok;
}

}  // namespace zing
