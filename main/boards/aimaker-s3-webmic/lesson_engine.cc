#include "lesson_engine.h"

#include <cstring>

#include <cJSON.h>
#include <esp_log.h>
#include <esp_partition.h>

#include "application.h"
#include "cyd_link.h"
#include "settings.h"

#define TAG "Lesson"

namespace {

uint16_t Rd16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t Rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

std::string Str(const cJSON* o, const char* key) {
    const cJSON* v = cJSON_GetObjectItem(o, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

std::vector<std::string> StrList(const cJSON* o, const char* key) {
    std::vector<std::string> out;
    const cJSON* a = cJSON_GetObjectItem(o, key);
    const cJSON* it;
    cJSON_ArrayForEach(it, a) out.push_back(cJSON_IsString(it) ? it->valuestring : "");
    return out;
}

// Lower-case the Vietnamese letters an ASR may capitalise (Latin-1, Latin Extended-A/B bits,
// and U+1EA0..U+1EF9 where upper/lower alternate).
uint32_t Lower(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 0x20;
    if (c == 0x102 || c == 0x110 || c == 0x128 || c == 0x168 || c == 0x1A0) return c + 1;
    if (c == 0x1AF) return 0x1B0;
    if (c >= 0x1EA0 && c <= 0x1EF9 && (c & 1) == 0) return c + 1;
    return c;
}

bool IsLetter(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) ||
           (c >= 0x300 && c <= 0x36F) || (c >= 0x1E00 && c <= 0x1EFF);
}

void PutUtf8(std::string& s, uint32_t c) {
    if (c < 0x80) {
        s += (char)c;
    } else if (c < 0x800) {
        s += (char)(0xC0 | (c >> 6));
        s += (char)(0x80 | (c & 0x3F));
    } else {
        s += (char)(0xE0 | (c >> 12));
        s += (char)(0x80 | ((c >> 6) & 0x3F));
        s += (char)(0x80 | (c & 0x3F));
    }
}

// "Con Cá ạ!" -> {"con", "cá", "ạ"}
std::vector<std::string> Words(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < text.size();) {
        uint8_t b = text[i];
        uint32_t c;
        int n;
        if (b < 0x80) { c = b; n = 1; }
        else if ((b >> 5) == 6) { c = b & 0x1F; n = 2; }
        else if ((b >> 4) == 14) { c = b & 0x0F; n = 3; }
        else { c = b & 0x07; n = 4; }
        for (int k = 1; k < n && i + k < text.size(); k++) c = (c << 6) | (text[i + k] & 0x3F);
        i += n;
        c = Lower(c);
        if (IsLetter(c)) {
            PutUtf8(cur, c);
        } else if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool Says(const std::vector<std::string>& words, const std::string& target) {
    auto t = Words(target);
    if (t.empty()) return false;
    for (size_t i = 0; i + t.size() <= words.size(); i++) {
        bool ok = true;
        for (size_t k = 0; k < t.size() && ok; k++) ok = words[i + k] == t[k];
        if (ok) return true;
    }
    return false;
}

const char* kPraise[] = {"Đúng rồi! Khen bé thật cụ thể.", "Giỏi quá! Khen bé rồi đi tiếp."};

}  // namespace

bool LessonEngine::LoadPartition(const char* label, CydLink* cyd) {
    auto* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (!part) {
        ESP_LOGE(TAG, "no '%s' partition (build with partitions/v2/16m_lessons.csv)", label);
        return false;
    }
    // Header: 'BBPK', u32 version, u32 count, then the index. Read it to find where the pack ends,
    // so only that much flash is mapped (not the whole partition).
    uint8_t h[12];
    if (esp_partition_read(part, 0, h, sizeof(h)) != ESP_OK || memcmp(h, "BBPK", 4) != 0) {
        ESP_LOGE(TAG, "'%s' partition holds no lesson pack (flash one at 0x%lx)", label, (unsigned long)part->address);
        return false;
    }
    uint32_t count = h[8] | (h[9] << 8) | (h[10] << 16) | ((uint32_t)h[11] << 24);
    size_t pos = sizeof(h), end = 0;
    for (uint32_t i = 0; i < count && pos < part->size; i++) {
        uint8_t nl[2];
        if (esp_partition_read(part, pos, nl, 2) != ESP_OK) return false;
        pos += 2 + (nl[0] | (nl[1] << 8));
        uint8_t e[8];
        if (esp_partition_read(part, pos, e, 8) != ESP_OK) return false;
        pos += 8;
        uint32_t off = e[0] | (e[1] << 8) | (e[2] << 16) | ((uint32_t)e[3] << 24);
        uint32_t sz = e[4] | (e[5] << 8) | (e[6] << 16) | ((uint32_t)e[7] << 24);
        if (off + sz > end) end = off + sz;
    }
    if (end == 0 || end > part->size) {
        ESP_LOGE(TAG, "lesson pack index broken (end %u, partition %lu)", (unsigned)end, (unsigned long)part->size);
        return false;
    }
    const void* ptr;
    esp_partition_mmap_handle_t handle;
    esp_err_t err = esp_partition_mmap(part, 0, end, ESP_PARTITION_MMAP_DATA, &ptr, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mmap lesson pack (%u bytes): %s", (unsigned)end, esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "lesson pack: %u bytes, %lu files, from partition '%s'", (unsigned)end, (unsigned long)count, label);
    return Load(static_cast<const uint8_t*>(ptr), end, cyd);   // mapped for the device's lifetime
}

bool LessonEngine::Load(const uint8_t* bundle, size_t len, CydLink* cyd) {
    bundle_ = bundle;
    bundle_len_ = len;
    cyd_ = cyd;
    if (len < 12 || memcmp(bundle, "BBPK", 4) != 0) {
        ESP_LOGE(TAG, "not a lesson pack");
        return false;
    }
    const uint8_t* manifest;
    const uint8_t* lessons;
    size_t ml, ll;
    if (!Find("manifest.json", &manifest, &ml) || !Find("lessons.json", &lessons, &ll)) {
        ESP_LOGE(TAG, "pack without manifest/lessons");
        return false;
    }
    cJSON* m = cJSON_ParseWithLength((const char*)manifest, ml);
    pack_id_ = Str(m, "id");
    title_ = Str(m, "title");
    cJSON_Delete(m);

    cJSON* root = cJSON_ParseWithLength((const char*)lessons, ll);
    const cJSON* lj;
    cJSON_ArrayForEach(lj, root) {
        Lesson L;
        L.id = Str(lj, "id");
        L.title = Str(lj, "title");
        L.result = StrList(lj, "result");
        L.result_snd = StrList(lj, "result_snd");
        const cJSON* sj;
        cJSON_ArrayForEach(sj, cJSON_GetObjectItem(lj, "steps")) {
            Step s;
            s.type = Str(sj, "type");
            s.img = Str(sj, "img");
            s.img_ok = Str(sj, "img_ok");
            s.say = Str(sj, "say");
            s.word = Str(sj, "word");
            s.expect = StrList(sj, "expect");
            s.accept = StrList(sj, "accept");
            s.img_no = StrList(sj, "img_no");   // null entries become ""
            s.snd = Str(sj, "snd");
            s.snd_ok = Str(sj, "snd_ok");
            s.snd_reveal = Str(sj, "snd_reveal");
            s.snd_no = StrList(sj, "snd_no");
            const cJSON* a = cJSON_GetObjectItem(sj, "answer");
            if (cJSON_IsNumber(a)) s.answer = a->valueint;
            L.steps.push_back(std::move(s));
        }
        lessons_.push_back(std::move(L));
    }
    cJSON_Delete(root);

    esp_timer_create_args_t ta = {};
    ta.callback = RevertCb;
    ta.arg = this;
    ta.name = "lesson_revert";
    esp_timer_create(&ta, &revert_timer_);
    ESP_LOGI(TAG, "pack %s: %d lessons", pack_id_.c_str(), (int)lessons_.size());
    return !lessons_.empty();
}

bool LessonEngine::Find(const std::string& name, const uint8_t** data, size_t* len) const {
    uint32_t count = Rd32(bundle_ + 8);
    const uint8_t* p = bundle_ + 12;
    for (uint32_t i = 0; i < count; i++) {
        uint16_t nl = Rd16(p);
        if (nl == name.size() && memcmp(p + 2, name.data(), nl) == 0) {
            uint32_t off = Rd32(p + 2 + nl), sz = Rd32(p + 6 + nl);
            if (off + sz > bundle_len_) return false;
            *data = bundle_ + off;
            *len = sz;
            return true;
        }
        p += 10 + nl;
    }
    return false;
}

void LessonEngine::Show(const std::string& name) {
    const uint8_t* d;
    size_t n;
    if (name.empty() || !Find(name, &d, &n)) {
        ESP_LOGW(TAG, "card %s missing", name.c_str());
        return;
    }
    if (cyd_ != nullptr) cyd_->SendCard(d, n);
}

// Card mode works offline: speak while no AI conversation uses the speaker, including
// before Wi-Fi is set up (starting / Wi-Fi config mode).
static bool CardVoiceAllowed() {
    auto s = Application::GetInstance().GetDeviceState();
    return s == kDeviceStateIdle || s == kDeviceStateWifiConfiguring || s == kDeviceStateStarting;
}

void LessonEngine::Play(const std::string& name) {
    const uint8_t* d;
    size_t n;
    if (!speak_ || name.empty() || !Find(name, &d, &n)) {
        ESP_LOGI(TAG, "no voice for %s (speak=%d)", name.c_str(), speak_);
        return;
    }
    ESP_LOGI(TAG, "voice %s (%u B)", name.c_str(), (unsigned)n);
    auto& app = Application::GetInstance();
    app.Schedule([d, n]() {
        auto& app = Application::GetInstance();
        if (!CardVoiceAllowed()) {   // the AI took over meanwhile
            ESP_LOGI(TAG, "voice skipped, state %d", (int)app.GetDeviceState());
            return;
        }
        ESP_LOGI(TAG, "voice playing");
        app.GetAudioService().ResetDecoder();                  // cut the previous line
        app.PlaySound(std::string_view(reinterpret_cast<const char*>(d), n));
    });
}

// NVS keys are at most 15 characters.
std::string LessonEngine::ProgressKey() const { return "n_" + pack_id_.substr(0, 13); }

int LessonEngine::Stars() const { return mistakes_ == 0 ? 3 : mistakes_ <= 2 ? 2 : 1; }

std::string LessonEngine::StepJson(const char* note) {
    const Lesson& L = lessons_[lesson_];
    const Step& s = L.steps[step_];
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "lesson", (L.id + " " + L.title).c_str());
    cJSON_AddNumberToObject(j, "step", step_ + 1);
    cJSON_AddNumberToObject(j, "of", L.steps.size());
    cJSON_AddStringToObject(j, "type", s.type.c_str());
    cJSON_AddStringToObject(j, "say", s.say.c_str());
    if (note != nullptr) cJSON_AddStringToObject(j, "note", note);
    std::string howto;
    if (s.type == "quiz") {
        howto = "Đọc câu say. Bé trả lời bằng lời hoặc chạm vào hình. Khi bé nói, gọi self.lesson.answer với lời bé.";
    } else if (!s.expect.empty()) {
        howto = "Đọc câu say, mời bé đọc theo, rồi gọi self.lesson.answer với lời bé. Bé đọc xong thì gọi self.lesson.next.";
    } else {
        howto = "Đọc câu say, hỏi bé đã sẵn sàng chưa, rồi gọi self.lesson.next.";
    }
    cJSON_AddStringToObject(j, "howto", howto.c_str());
    char* out = cJSON_PrintUnformatted(j);
    std::string r = out;
    cJSON_free(out);
    cJSON_Delete(j);
    return r;
}

std::string LessonEngine::List() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    int next = Settings("lesson").GetInt(ProgressKey(), 0);
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "pack", title_.c_str());
    cJSON* arr = cJSON_AddArrayToObject(j, "lessons");
    for (size_t i = 0; i < lessons_.size(); i++) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", lessons_[i].id.c_str());
        cJSON_AddStringToObject(o, "title", lessons_[i].title.c_str());
        cJSON_AddBoolToObject(o, "done", (int)i < next);
        cJSON_AddItemToArray(arr, o);
    }
    if (lesson_ >= 0) cJSON_AddStringToObject(j, "running", lessons_[lesson_].id.c_str());
    char* out = cJSON_PrintUnformatted(j);
    std::string r = out;
    cJSON_free(out);
    cJSON_Delete(j);
    return r;
}

std::string LessonEngine::Start(const std::string& lesson_id) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    int idx = -1;
    for (size_t i = 0; i < lessons_.size(); i++) {
        if (lessons_[i].id == lesson_id || lessons_[i].title == lesson_id) idx = i;
    }
    if (idx < 0) {
        idx = Settings("lesson").GetInt(ProgressKey(), 0);
        if (idx >= (int)lessons_.size()) idx = 0;   // all done: start over
    }
    lesson_ = idx;
    step_ = 0;
    mistakes_ = tries_ = 0;
    solved_ = showing_result_ = false;
    ESP_LOGI(TAG, "start %s", lessons_[idx].id.c_str());
    Show(lessons_[idx].steps[0].img);
    Play(lessons_[idx].steps[0].snd);
    return StepJson("Bài mới bắt đầu. Chào bé thật vui rồi đọc câu say.");
}

std::string LessonEngine::Next() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lesson_ < 0) return "{\"error\":\"Chưa có bài nào đang học. Gọi self.lesson.start trước.\"}";
    if (showing_result_) return Stop();
    esp_timer_stop(revert_timer_);
    const Step& cur = lessons_[lesson_].steps[step_];
    if (cur.type == "quiz" && !solved_) mistakes_++;   // skipped a quiz
    if (++step_ >= (int)lessons_[lesson_].steps.size()) return Finish();
    solved_ = false;
    tries_ = 0;
    Show(lessons_[lesson_].steps[step_].img);
    Play(lessons_[lesson_].steps[step_].snd);
    return StepJson();
}

std::string LessonEngine::Finish() {
    int stars = Stars();
    const Lesson& L = lessons_[lesson_];
    showing_result_ = true;
    if (stars >= 1 && (int)L.result.size() >= stars) Show(L.result[stars - 1]);
    if (stars >= 1 && (int)L.result_snd.size() >= stars) Play(L.result_snd[stars - 1]);
    Settings s("lesson", true);
    int next = s.GetInt(ProgressKey(), 0);
    if (lesson_ + 1 > next) s.SetInt(ProgressKey(), lesson_ + 1);
    std::string r = "{\"done\":true,\"stars\":" + std::to_string(stars) +
                    ",\"say\":\"Bé được " + std::to_string(stars) +
                    " sao! Khen bé, tóm tắt bài vừa học thật ngắn, hỏi bé muốn học bài tiếp hay nghỉ. "
                    "Bé nghỉ thì gọi self.lesson.stop; học tiếp thì gọi self.lesson.start.\"}";
    return r;
}

std::string LessonEngine::Grade(int picked, bool by_touch) {
    const Step& s = lessons_[lesson_].steps[step_];
    esp_timer_stop(revert_timer_);
    if (picked == s.answer) {
        solved_ = true;
        Show(s.img_ok);
        Play(s.snd_ok);
        return by_touch ? "" : std::string("{\"correct\":true,\"note\":\"") + kPraise[tries_ % 2] +
                                   " Sau đó gọi self.lesson.next.\"}";
    }
    tries_++;
    mistakes_++;
    if (by_touch && tries_ >= 2) {
        // Second miss: show where the answer is and say it; the next touch moves on.
        solved_ = true;
        Show(s.img_ok);
        Play(s.snd_reveal);
        return "";
    }
    if (picked >= 0 && picked < (int)s.img_no.size() && !s.img_no[picked].empty()) {
        Show(s.img_no[picked]);
        if (picked < (int)s.snd_no.size()) Play(s.snd_no[picked]);
        ArmRevert();
    }
    if (by_touch) return "";
    std::string right = s.answer >= 0 && s.answer < (int)s.accept.size() ? s.accept[s.answer] : "";
    if (tries_ >= 2) {
        return "{\"correct\":false,\"note\":\"Bé chưa đúng lần 2. Khen bé đã cố gắng, chỉ cho bé đáp án là '" + right +
               "', rồi gọi self.lesson.next.\"}";
    }
    return "{\"correct\":false,\"note\":\"Chưa đúng. Động viên nhẹ nhàng, gợi ý một chút và cho bé thử lại.\"}";
}

std::string LessonEngine::Answer(const std::string& text) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lesson_ < 0 || showing_result_) return "{\"error\":\"Không có câu hỏi nào đang chờ.\"}";
    const Step& s = lessons_[lesson_].steps[step_];
    auto words = Words(text);
    if (s.type == "quiz") {
        if (solved_) return "{\"correct\":true,\"note\":\"Bé đã trả lời đúng rồi. Gọi self.lesson.next.\"}";
        int picked = -1;
        for (size_t i = 0; i < s.accept.size() && picked < 0; i++) {
            if (Says(words, s.accept[i])) picked = i;
        }
        if (picked < 0) {
            return "{\"correct\":false,\"note\":\"Chưa nghe rõ bé chọn hình nào. Mời bé nói lại hoặc chạm vào hình.\"}";
        }
        return Grade(picked, false);
    }
    if (s.expect.empty()) return "{\"note\":\"Bước này không cần trả lời. Gọi self.lesson.next.\"}";
    for (const auto& e : s.expect) {
        if (Says(words, e)) {
            solved_ = true;
            return std::string("{\"correct\":true,\"note\":\"") + kPraise[tries_ % 2] + " Sau đó gọi self.lesson.next.\"}";
        }
    }
    tries_++;
    if (tries_ >= 2) {
        return "{\"correct\":false,\"note\":\"Máy nghe chưa rõ, có thể bé nói đúng mà máy nghe nhầm. "
               "Khen bé đã cố gắng rồi gọi self.lesson.next.\"}";
    }
    return "{\"correct\":false,\"note\":\"Mời bé đọc lại chậm và to hơn một chút.\"}";
}

std::string LessonEngine::Repeat() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (lesson_ < 0) return "{\"error\":\"Chưa có bài nào đang học.\"}";
    if (showing_result_) return "{\"note\":\"Bài đã xong.\"}";
    Show(lessons_[lesson_].steps[step_].img);
    return StepJson("Nhắc lại bước này.");
}

std::string LessonEngine::Stop() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    esp_timer_stop(revert_timer_);
    bool was = lesson_ >= 0;
    lesson_ = step_ = -1;
    showing_result_ = false;
    if (cyd_ != nullptr) cyd_->SendFace("happy");
    return was ? "{\"stopped\":true,\"note\":\"Chào bé, hẹn bé lần sau.\"}" : "{\"stopped\":false}";
}

void LessonEngine::ArmRevert() {
    esp_timer_stop(revert_timer_);
    esp_timer_start_once(revert_timer_, 1500 * 1000);
}

void LessonEngine::RevertCb(void* arg) {
    auto* self = static_cast<LessonEngine*>(arg);
    std::lock_guard<std::recursive_mutex> lock(self->mutex_);
    if (self->lesson_ >= 0 && !self->showing_result_ && !self->solved_) {
        self->Show(self->lessons_[self->lesson_].steps[self->step_].img);
    }
}

// Card mode: the child walks the lesson by touch, with or without the AI.
void LessonEngine::OnTouch(int x, int y, bool card_mode) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    // Speak the pack's lines only when no AI conversation runs; otherwise the AI talks.
    speak_ = CardVoiceAllowed();
    struct Quiet {
        bool& f;
        ~Quiet() { f = false; }
    } quiet{speak_};
    if (lesson_ < 0) {
        Start("");   // tap on the face: start the next lesson
        return;
    }
    if (showing_result_) {
        Stop();
        return;
    }
    const Step& s = lessons_[lesson_].steps[step_];
    if (s.type == "quiz" && !solved_ && card_mode) {
        int zone = x < 107 ? 0 : x < 213 ? 1 : 2;
        Grade(zone, true);
        return;
    }
    Next();
}
