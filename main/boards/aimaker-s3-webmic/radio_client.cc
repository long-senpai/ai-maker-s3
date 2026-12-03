#include "radio_client.h"
#include "aimaker_secrets.h"

#include "system_info.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>

#define TAG "Radio"

namespace radio {
namespace {

constexpr const char* kBase = AIMAKER_RADIO_URL;
constexpr size_t kMaxBody = 4096;

const Channel kChannels[] = {
    {"vov1", "VOV1 - Thời sự"},
    {"vov2", "VOV2 - Văn hóa, Đời sống"},
    {"vov3", "VOV3 - Âm nhạc"},
    {"vov4", "VOV4 - Dân tộc"},
    {"vov5", "VOV5 - Đối ngoại"},
    {"vov247", "VOV24/7 - tiếng Anh"},
    {"vovgt", "VOV Giao thông Hà Nội"},
};

// Words that pick a channel when the user names its content, not its number.
struct Alias {
    const char* word;
    const char* id;
};
const Alias kAliases[] = {
    {"giao thong", "vovgt"}, {"giao thông", "vovgt"}, {"gt", "vovgt"}, {"traffic", "vovgt"},
    {"24/7", "vov247"}, {"24 7", "vov247"}, {"247", "vov247"}, {"tieng anh", "vov247"}, {"tiếng anh", "vov247"},
    {"english", "vov247"}, {"am nhac", "vov3"}, {"âm nhạc", "vov3"}, {"nhac", "vov3"}, {"nhạc", "vov3"},
    {"thoi su", "vov1"}, {"thời sự", "vov1"}, {"tin tuc", "vov1"}, {"tin tức", "vov1"},
    {"van hoa", "vov2"}, {"văn hóa", "vov2"}, {"văn hoá", "vov2"}, {"dan toc", "vov4"}, {"dân tộc", "vov4"},
    {"doi ngoai", "vov5"}, {"đối ngoại", "vov5"},
};

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Mac() { return Lower(SystemInfo::GetMacAddress()); }

esp_err_t OnEvent(esp_http_client_event_t* e) {
    auto* body = static_cast<std::string*>(e->user_data);
    if (e->event_id == HTTP_EVENT_ON_DATA && body->size() + e->data_len <= kMaxBody) {
        body->append(static_cast<const char*>(e->data), e->data_len);
    }
    return ESP_OK;
}

}  // namespace

const Channel* Channels(size_t* count) {
    *count = sizeof(kChannels) / sizeof(kChannels[0]);
    return kChannels;
}

const Channel* Find(const std::string& query) {
    std::string q = Lower(query);
    // "vov 3", "v.o.v 3" -> "vov3"
    std::string compact;
    for (char c : q) {
        if (std::isalnum(static_cast<unsigned char>(c))) compact += c;
    }
    const Channel* found = nullptr;
    for (const auto& alias : kAliases) {
        if (q.find(alias.word) != std::string::npos) {
            found = nullptr;
            for (const auto& c : kChannels) {
                if (std::strcmp(c.id, alias.id) == 0) found = &c;
            }
            if (found) return found;
        }
    }
    // Longest id first, so "vov247" wins over "vov2".
    size_t best = 0;
    for (const auto& c : kChannels) {
        size_t n = std::strlen(c.id);
        if (n > best && compact.find(c.id) != std::string::npos) {
            found = &c;
            best = n;
        }
    }
    if (found == nullptr && compact.size() == 1 && compact[0] >= '1' && compact[0] <= '5') {
        found = &kChannels[compact[0] - '1'];  // "kênh 3"
    }
    return found;
}

bool CheckAccess(std::string* note, std::string* error) {
    std::string url = std::string(kBase) + "check?id=" + Mac();
    std::string body;
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    // IPv4: zingmp3.vn tra ca AAAA; duong IPv6 cua robot chap chon lam ket noi treo toi het timeout
    cfg.addr_type = HTTP_ADDR_TYPE_INET;
    cfg.event_handler = OnEvent;
    cfg.user_data = &body;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 8000;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        *error = "out of memory";
        return false;
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    ESP_LOGI(TAG, "check -> %d %s", status, body.c_str());
    if (err != ESP_OK || status != 200) {
        *error = "Máy chủ radio HeyBot không trả lời, thử lại sau";
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    cJSON* ok = cJSON_GetObjectItem(root, "ok");
    cJSON* message = cJSON_GetObjectItem(root, "message");
    cJSON* tier = cJSON_GetObjectItem(root, "tier");
    bool allowed = cJSON_IsTrue(ok);
    std::string text = cJSON_IsString(message) ? message->valuestring : "";
    bool premium = cJSON_IsString(tier) && std::strcmp(tier->valuestring, "premium") == 0;
    cJSON_Delete(root);
    if (allowed) {
        *note = premium ? "" : text;
    } else {
        *error = text.empty() ? "Thiết bị chưa được phép nghe radio" : text;
    }
    return allowed;
}

std::string StreamUrl(const Channel& channel) {
    return std::string(kBase) + channel.id + ".mp3?id=" + Mac();
}

}  // namespace radio
