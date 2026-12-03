#pragma once
// Bai "Colors" (Cap 1, chu de 2) chay offline tu the SD: /sdcard/lessons/colors/
//   pack.json            danh sach mau {id, en, vi, hex}
//   snd/*.ogg            giong doc + am hieu ung (be-bot-lessons/tools/gen_colors.py)
//   img/balloon_<id>.bin, img/star_on.bin, img/star_off.bin   (ARGB8888, 4 byte dau = w,h)
//
// Luong: Hoc (6 mau, cham de nghe lai) -> Ban bong bay (8 luot) -> Sao + chao.
// Robot phan ung qua mood_(mode, ms). Moi thao tac LVGL chay trong task LVGL (timer/su kien).

#include <cJSON.h>
#include <dirent.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <lvgl.h>
#include <sys/stat.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "application.h"
#include "audio/audio_service.h"
#include "eye_render.h"

class ColorsLesson {
public:
    using MoodFn = std::function<void(int mode, int ms)>;
    using LayoutFn = std::function<void(bool on)>;

    static constexpr const char* kDir = "/sdcard/lessons/colors";

    void Init(MoodFn mood, LayoutFn layout) {
        mood_ = std::move(mood);
        layout_ = std::move(layout);
        lvgl_port_lock(0);
        timer_ = lv_timer_create(TimerCb, 33, this);
        lvgl_port_unlock();
    }

    bool active() const { return phase_ != kOff; }

    // Goi tu bat ky task nao (nut tren man hinh, cong cu MCP). Bat dau khi robot ranh.
    void RequestStart() { start_requested_ = true; }

    static bool PackPresent() {
        struct stat st = {};
        return stat("/sdcard/lessons/colors/pack.json", &st) == 0;
    }

private:
    static constexpr const char* kTag = "Lesson";
    static constexpr int kPanelY = 236;          // vung bai hoc: y 236..480 (robot thu len tren)
    static constexpr int kRounds = 8;
    static constexpr int kBalloonW = 76, kBalloonH = 112;
    static constexpr int kParticles = 12;

    enum Phase { kOff, kLearn, kGameIntro, kGame, kEnd };
    struct Word { std::string id; uint32_t hex; };
    struct Clip { const uint8_t* data = nullptr; size_t size = 0; };
    struct Balloon {
        lv_obj_t* img = nullptr;
        int word = 0;
        float x = 0, y = 0, phase = 0, shake = 0;
        bool alive = false;
    };

    MoodFn mood_;
    LayoutFn layout_;
    lv_timer_t* timer_ = nullptr;
    volatile bool start_requested_ = false;
    bool stop_sent_ = false;
    Phase phase_ = kOff;

    // Du lieu goi bai (nap 1 lan, giu trong PSRAM)
    bool loaded_ = false;
    std::vector<Word> words_;
    std::map<std::string, Clip> clips_;
    std::map<std::string, lv_image_dsc_t> imgs_;

    // UI
    lv_obj_t* root_ = nullptr;
    lv_obj_t* blob_ = nullptr;
    lv_obj_t* word_ = nullptr;
    lv_obj_t* next_ = nullptr;
    lv_obj_t* dots_[6] = {};
    lv_obj_t* round_label_ = nullptr;
    lv_obj_t* stars_[3] = {};
    lv_obj_t* end_label_ = nullptr;
    lv_obj_t* again_ = nullptr;
    lv_obj_t* done_ = nullptr;
    lv_obj_t* close_ = nullptr;
    Balloon balloons_[3];
    struct Particle { lv_obj_t* o; float x, y, vx, vy, life; } parts_[kParticles] = {};

    // Tien trinh
    int learn_idx_ = 0;
    int round_ = 0, target_ = -1, mistakes_ = 0;
    int64_t busy_until_us_ = 0;      // dang doc: chua bat su kien tiep theo
    int64_t next_show_us_ = 0;       // luc hien nut "Tiep"
    int64_t round_at_us_ = 0;        // luc tha bong cua luot moi
    int64_t start_us_ = 0;

    // ---------------------------------------------------------------- data
    static int64_t Now() { return esp_timer_get_time(); }

    static uint8_t* ReadFile(const std::string& path, size_t* n) {
        FILE* f = fopen(path.c_str(), "rb");
        if (f == nullptr) return nullptr;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t* buf = sz > 0 ? (uint8_t*)heap_caps_malloc(sz + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
        if (buf != nullptr && fread(buf, 1, sz, f) != size_t(sz)) { heap_caps_free(buf); buf = nullptr; }
        fclose(f);
        if (buf != nullptr) { buf[sz] = 0; *n = sz; }
        return buf;
    }

    bool LoadImage(const std::string& name) {
        size_t n = 0;
        uint8_t* b = ReadFile(std::string(kDir) + "/img/" + name + ".bin", &n);
        if (b == nullptr || n < 4) return false;
        uint16_t w = b[0] | (b[1] << 8), h = b[2] | (b[3] << 8);
        if (n < 4 + size_t(w) * h * 4) return false;
        // Du lieu anh can can 4 byte: chep sang vung moi
        uint8_t* px = (uint8_t*)heap_caps_aligned_alloc(4, size_t(w) * h * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (px == nullptr) { heap_caps_free(b); return false; }
        memcpy(px, b + 4, size_t(w) * h * 4);
        heap_caps_free(b);
        lv_image_dsc_t d = {};
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_ARGB8888;
        d.header.w = w;
        d.header.h = h;
        d.header.stride = w * 4;
        d.data_size = size_t(w) * h * 4;
        d.data = px;
        imgs_[name] = d;
        return true;
    }

    bool Load() {
        if (loaded_) return true;
        size_t n = 0;
        uint8_t* js = ReadFile(std::string(kDir) + "/pack.json", &n);
        if (js == nullptr) { ESP_LOGW(kTag, "no pack at %s", kDir); return false; }
        cJSON* root = cJSON_Parse((const char*)js);
        heap_caps_free(js);
        cJSON* ws = root ? cJSON_GetObjectItem(root, "words") : nullptr;
        cJSON* w;
        cJSON_ArrayForEach(w, ws) {
            cJSON* id = cJSON_GetObjectItem(w, "id");
            cJSON* hx = cJSON_GetObjectItem(w, "hex");
            if (!cJSON_IsString(id) || !cJSON_IsString(hx) || strlen(hx->valuestring) != 7) continue;
            words_.push_back({id->valuestring, (uint32_t)strtoul(hx->valuestring + 1, nullptr, 16)});
            if (words_.size() == 6) break;
        }
        cJSON_Delete(root);
        if (words_.size() < 3) { ESP_LOGW(kTag, "pack has %u words", (unsigned)words_.size()); return false; }

        std::string sdir = std::string(kDir) + "/snd";
        DIR* d = opendir(sdir.c_str());
        while (d != nullptr) {
            dirent* e = readdir(d);
            if (e == nullptr) break;
            std::string f = e->d_name;
            if (f.size() < 5 || f.substr(f.size() - 4) != ".ogg") continue;
            size_t sz = 0;
            uint8_t* b = ReadFile(sdir + "/" + f, &sz);
            if (b != nullptr) clips_[f.substr(0, f.size() - 4)] = {b, sz};
        }
        if (d != nullptr) closedir(d);
        for (auto& wd : words_) LoadImage("balloon_" + wd.id);
        LoadImage("star_on");
        LoadImage("star_off");
        ESP_LOGI(kTag, "pack loaded: %u words, %u clips, %u images", (unsigned)words_.size(),
                 (unsigned)clips_.size(), (unsigned)imgs_.size());
        loaded_ = true;
        return true;
    }

    // Thoi luong uoc tinh cua clip (opus ~24 kbps)
    int64_t ClipUs(const std::string& name) {
        auto it = clips_.find(name);
        return it == clips_.end() ? 0 : int64_t(it->second.size) * 8 * 1000000 / 24000 + 250000;
    }

    // Phat lien tiep cac clip; cut = ngat cau dang doc
    void Say(std::initializer_list<const char*> names, bool cut = true) {
        std::vector<Clip> list;
        int64_t total = 0;
        for (const char* nm : names) {
            auto it = clips_.find(nm);
            if (it == clips_.end()) { ESP_LOGW(kTag, "missing clip %s", nm); continue; }
            list.push_back(it->second);
            total += ClipUs(nm);
        }
        busy_until_us_ = Now() + total;
        Application::GetInstance().Schedule([list, cut]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() != kDeviceStateIdle) return;   // AI dang dung loa
            if (cut) app.GetAudioService().ResetDecoder();
            for (auto& c : list) app.PlaySound(std::string_view((const char*)c.data, c.size));
        });
    }
    void Say(const std::string& name, bool cut = true) { Say({name.c_str()}, cut); }

    // ---------------------------------------------------------------- UI helpers
    static lv_obj_t* Pill(lv_obj_t* parent, const char* text, uint32_t bg, int w) {
        lv_obj_t* b = lv_obj_create(parent);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, w, 48);
        lv_obj_set_style_radius(b, 24, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 16, 0);
        lv_obj_set_style_shadow_color(b, lv_color_hex(bg), 0);
        lv_obj_set_style_shadow_opa(b, LV_OPA_50, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* l = lv_label_create(b);
        lv_label_set_text(l, text);
        lv_obj_set_style_text_color(l, lv_color_white(), 0);
        lv_obj_center(l);
        return b;
    }

    static void Show(lv_obj_t* o, bool on) {
        if (o == nullptr) return;
        if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }

    void BuildUi() {
        lv_obj_t* scr = lv_screen_active();
        root_ = lv_obj_create(scr);
        lv_obj_remove_style_all(root_);
        lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_CLICKABLE);

        // Nen vung bai hoc: the bo goc toi
        lv_obj_t* panel = lv_obj_create(root_);
        lv_obj_remove_style_all(panel);
        lv_obj_set_pos(panel, 8, kPanelY);
        lv_obj_set_size(panel, 304, 480 - kPanelY - 8);
        lv_obj_set_style_radius(panel, 22, 0);
        lv_obj_set_style_bg_color(panel, lv_color_hex(0x0C1420), 0);
        lv_obj_set_style_bg_opa(panel, LV_OPA_90, 0);
        lv_obj_set_style_border_width(panel, 1, 0);
        lv_obj_set_style_border_color(panel, lv_color_hex(0x1C4658), 0);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

        // Hoc: cham mau to + chu + nut Tiep + 6 cham tien do
        blob_ = lv_obj_create(root_);
        lv_obj_remove_style_all(blob_);
        lv_obj_set_size(blob_, 120, 120);
        lv_obj_set_pos(blob_, 160 - 60, kPanelY + 18);
        lv_obj_set_style_radius(blob_, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(blob_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(blob_, 4, 0);
        lv_obj_set_style_border_color(blob_, lv_color_white(), 0);
        lv_obj_set_style_border_opa(blob_, LV_OPA_70, 0);
        lv_obj_set_style_shadow_width(blob_, 36, 0);
        lv_obj_set_style_shadow_opa(blob_, LV_OPA_70, 0);
        lv_obj_add_flag(blob_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(blob_, OnBlob, LV_EVENT_CLICKED, this);

        word_ = lv_label_create(root_);
        lv_obj_set_width(word_, 140);
        lv_obj_set_style_text_align(word_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(word_, lv_color_white(), 0);
        lv_obj_set_style_transform_scale(word_, 512, 0);           // chu to x2
        lv_obj_set_style_transform_pivot_x(word_, 70, 0);
        lv_obj_set_style_transform_pivot_y(word_, 12, 0);
        lv_obj_set_pos(word_, 160 - 70, kPanelY + 162);

        next_ = Pill(root_, "Tiếp", 0x22A45D, 104);
        lv_obj_set_pos(next_, 196, 480 - 8 - 60);
        lv_obj_add_event_cb(next_, OnNext, LV_EVENT_CLICKED, this);

        for (int i = 0; i < 6; i++) {
            lv_obj_t* d = lv_obj_create(root_);
            lv_obj_remove_style_all(d);
            lv_obj_set_size(d, 10, 10);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
            lv_obj_set_pos(d, 40 + i * 18, 480 - 8 - 41);
            dots_[i] = d;
        }

        // Tro choi: 3 qua bong + so luot
        for (auto& b : balloons_) {
            b.img = lv_image_create(root_);
            lv_obj_add_flag(b.img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(b.img, OnBalloon, LV_EVENT_PRESSED, this);
            lv_obj_add_flag(b.img, LV_OBJ_FLAG_HIDDEN);
        }
        round_label_ = lv_label_create(root_);
        lv_obj_set_style_text_color(round_label_, lv_color_hex(0x9FD8FF), 0);
        lv_obj_set_pos(round_label_, 24, kPanelY + 10);
        for (auto& p : parts_) {
            p.o = lv_obj_create(root_);
            lv_obj_remove_style_all(p.o);
            lv_obj_set_size(p.o, 8, 8);
            lv_obj_set_style_radius(p.o, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(p.o, LV_OPA_COVER, 0);
            lv_obj_remove_flag(p.o, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(p.o, LV_OBJ_FLAG_HIDDEN);
            p.life = 0;
        }

        // Ket thuc: 3 sao + loi khen + 2 nut
        for (int i = 0; i < 3; i++) {
            stars_[i] = lv_image_create(root_);
            lv_obj_set_pos(stars_[i], 160 - 104 + i * 72, kPanelY + 30 - (i == 1 ? 14 : 0));
        }
        end_label_ = lv_label_create(root_);
        lv_obj_set_width(end_label_, 280);
        lv_obj_set_style_text_align(end_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(end_label_, lv_color_white(), 0);
        lv_obj_set_pos(end_label_, 20, kPanelY + 112);
        again_ = Pill(root_, "Chơi lại", 0x2D7FF9, 124);
        lv_obj_set_pos(again_, 24, 480 - 8 - 64);
        lv_obj_add_event_cb(again_, OnAgain, LV_EVENT_CLICKED, this);
        done_ = Pill(root_, "Xong", 0x22A45D, 124);
        lv_obj_set_pos(done_, 172, 480 - 8 - 64);
        lv_obj_add_event_cb(done_, OnDone, LV_EVENT_CLICKED, this);

        // Nut thoat nho goc tren phai cua vung bai hoc
        close_ = Pill(root_, "X", 0x3A3F55, 40);
        lv_obj_set_size(close_, 40, 40);
        lv_obj_set_pos(close_, 320 - 8 - 48, kPanelY + 8);
        lv_obj_add_event_cb(close_, OnDone, LV_EVENT_CLICKED, this);
    }

    void HideAll() {
        for (lv_obj_t* o : {blob_, word_, next_, round_label_, end_label_, again_, done_}) Show(o, false);
        for (auto* d : dots_) Show(d, false);
        for (auto* s : stars_) Show(s, false);
        for (auto& b : balloons_) { b.alive = false; Show(b.img, false); }
    }

    // ---------------------------------------------------------------- flow
    void Begin() {
        if (!Load()) return;
        if (root_ == nullptr) BuildUi();
        Show(root_, true);
        lv_obj_move_foreground(root_);
        layout_(true);
        start_us_ = Now();
        mistakes_ = 0;
        round_ = 0;
        learn_idx_ = 0;
        phase_ = kLearn;
        ShowWord(true);
        ESP_LOGI(kTag, "lesson colors started");
    }

    void End() {
        phase_ = kOff;
        if (root_ != nullptr) Show(root_, false);
        layout_(false);
        ESP_LOGI(kTag, "lesson ended");
    }

    void ShowWord(bool first) {
        HideAll();
        const Word& w = words_.at(learn_idx_);
        lv_obj_set_style_bg_color(blob_, lv_color_hex(w.hex), 0);
        lv_obj_set_style_shadow_color(blob_, lv_color_hex(w.hex), 0);
        lv_label_set_text(word_, w.id.c_str());
        Show(blob_, true);
        Show(word_, true);
        for (int i = 0; i < 6; i++) {
            Show(dots_[i], true);
            lv_obj_set_style_bg_color(dots_[i], lv_color_hex(i <= learn_idx_ ? words_.at(i).hex : 0x2A3344), 0);
        }
        // Bung ra: phong tu 40% len 100%
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, blob_);
        lv_anim_set_values(&a, 100, 256);
        lv_anim_set_duration(&a, 260);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
        lv_anim_set_exec_cb(&a, [](void* o, int32_t v) {
            lv_obj_set_style_transform_scale((lv_obj_t*)o, v, 0);
        });
        lv_obj_set_style_transform_pivot_x(blob_, 60, 0);
        lv_obj_set_style_transform_pivot_y(blob_, 60, 0);
        lv_anim_start(&a);
        std::string wn = "w_" + w.id, its = "its_" + w.id;
        if (first) Say({"intro", wn.c_str(), its.c_str()});
        else Say({wn.c_str(), its.c_str()});
        mood_(eyes::kSpeaking, 1500);
        next_show_us_ = busy_until_us_;
    }

    void StartGame() {
        HideAll();
        phase_ = kGameIntro;
        Say({"play", "letsplay"});
        mood_(eyes::kHappy, 1500);
        round_at_us_ = busy_until_us_;
    }

    void NewRound() {
        HideAll();
        if (round_ >= kRounds) { ShowEnd(); return; }
        phase_ = kGame;
        int prev = target_;
        do { target_ = esp_random() % words_.size(); } while (target_ == prev && words_.size() > 1);
        int other[2];
        do { other[0] = esp_random() % words_.size(); } while (other[0] == target_);
        do { other[1] = esp_random() % words_.size(); } while (other[1] == target_ || other[1] == other[0]);
        int ids[3] = {target_, other[0], other[1]};
        int lane0 = esp_random() % 3;
        for (int i = 0; i < 3; i++) {
            Balloon& b = balloons_[(lane0 + i) % 3];
            b.word = ids[i];
            b.x = 26 + ((lane0 + i) % 3) * 96;
            b.y = 480 + (esp_random() % 40);
            b.phase = (esp_random() % 628) / 100.0f;
            b.shake = 0;
            b.alive = true;
            auto it = imgs_.find("balloon_" + words_.at(b.word).id);
            if (it != imgs_.end()) lv_image_set_src(b.img, &it->second);
            lv_obj_set_pos(b.img, int(b.x), int(b.y));
            Show(b.img, true);
        }
        char t[24];
        snprintf(t, sizeof(t), "%d / %d", round_ + 1, kRounds);
        lv_label_set_text(round_label_, t);
        Show(round_label_, true);
        std::string pn = "pop_" + words_.at(target_).id;
        Say(pn);
    }

    void ShowEnd() {
        HideAll();
        phase_ = kEnd;
        int stars = mistakes_ == 0 ? 3 : mistakes_ <= 2 ? 2 : 1;
        for (int i = 0; i < 3; i++) {
            auto it = imgs_.find(i < stars ? "star_on" : "star_off");
            if (it != imgs_.end()) lv_image_set_src(stars_[i], &it->second);
            Show(stars_[i], true);
        }
        lv_label_set_text(end_label_, stars == 3 ? "Tuyệt vời! Great job!" : "Giỏi lắm! Good job!");
        Show(end_label_, true);
        Show(again_, true);
        Show(done_, true);
        Say({"s_star", "great", "stars"});
        mood_(eyes::kLove, 3500);
        Burst(160, kPanelY + 60, 0xFFD23F);
    }

    void Burst(float x, float y, uint32_t color) {
        for (int i = 0; i < kParticles; i++) {
            Particle& p = parts_[i];
            float a = i * 6.2832f / kParticles;
            float v = 140 + (esp_random() % 80);
            p.x = x; p.y = y; p.vx = cosf(a) * v; p.vy = sinf(a) * v - 60; p.life = 0.6f;
            lv_obj_set_style_bg_color(p.o, lv_color_hex(i % 3 == 0 ? 0xFFFFFF : color), 0);
            Show(p.o, true);
            lv_obj_move_foreground(p.o);
        }
    }

    // ---------------------------------------------------------------- events
    static ColorsLesson* Self(lv_event_t* e) { return static_cast<ColorsLesson*>(lv_event_get_user_data(e)); }

    static void OnBlob(lv_event_t* e) {
        auto* s = Self(e);
        if (s->phase_ != kLearn) return;
        const std::string& id = s->words_.at(s->learn_idx_).id;
        std::string wn = "w_" + id, vi = "vi_" + id;
        s->Say({wn.c_str(), vi.c_str()});
        s->mood_(eyes::kHappy, 1200);
        s->Burst(160, kPanelY + 78, s->words_.at(s->learn_idx_).hex);
    }

    static void OnNext(lv_event_t* e) {
        auto* s = Self(e);
        if (s->phase_ != kLearn) return;
        if (++s->learn_idx_ >= int(s->words_.size())) s->StartGame();
        else s->ShowWord(false);
    }

    static void OnBalloon(lv_event_t* e) {
        auto* s = Self(e);
        if (s->phase_ != kGame) return;
        lv_obj_t* o = (lv_obj_t*)lv_event_get_target(e);
        for (auto& b : s->balloons_) {
            if (b.img != o || !b.alive) continue;
            if (b.word == s->target_) {
                b.alive = false;
                Show(b.img, false);
                s->Burst(b.x + kBalloonW / 2, b.y + 40, s->words_.at(b.word).hex);
                std::string its = "its_" + s->words_.at(b.word).id;
                s->Say({"s_pop", (s->round_ % 2) ? "yay" : "wow", its.c_str()});
                s->mood_(eyes::kHappy, 1600);
                for (auto& other : s->balloons_) { other.alive = false; }
                s->round_++;
                s->round_at_us_ = s->busy_until_us_;
                s->phase_ = kGameIntro;
            } else {
                b.shake = 0.5f;
                s->mistakes_++;
                std::string pn = "pop_" + s->words_.at(s->target_).id;
                s->Say({"s_boing", "try", pn.c_str()});
                s->mood_(eyes::kSad, 1200);
            }
            return;
        }
    }

    static void OnAgain(lv_event_t* e) {
        auto* s = Self(e);
        s->mistakes_ = 0;
        s->round_ = 0;
        s->StartGame();
    }

    static void OnDone(lv_event_t* e) {
        auto* s = Self(e);
        if (s->phase_ == kEnd) s->Say("bye");
        s->End();
    }

    // ---------------------------------------------------------------- frame
    static void TimerCb(lv_timer_t* t) { static_cast<ColorsLesson*>(lv_timer_get_user_data(t))->Tick(); }

    void Tick() {
        const int64_t now = Now();
        auto state = Application::GetInstance().GetDeviceState();
        if (start_requested_ && state == kDeviceStateIdle) {
            start_requested_ = false;
            stop_sent_ = false;
            if (phase_ == kOff) Begin();
        } else if (start_requested_ && state == kDeviceStateListening && !stop_sent_) {
            // AI vua mo bai (tool MCP) va dang nghe tiep: ket thuc luot tro chuyen de vao bai
            stop_sent_ = true;
            Application::GetInstance().ToggleChatState();
        }
        if (phase_ == kOff) return;
        // Be goi AI (wake word / nut) giua chung: nhuong man hinh cho tro chuyen
        if (state != kDeviceStateIdle && now - start_us_ > 2000000) { End(); return; }

        const float dt = 0.033f;
        for (auto& p : parts_) {
            if (p.life <= 0) continue;
            p.life -= dt;
            p.vy += 400 * dt;
            p.x += p.vx * dt;
            p.y += p.vy * dt;
            lv_obj_set_pos(p.o, int(p.x), int(p.y));
            lv_obj_set_style_bg_opa(p.o, lv_opa_t(std::max(0.0f, p.life / 0.6f) * 255), 0);
            if (p.life <= 0) Show(p.o, false);
        }

        switch (phase_) {
        case kLearn:
            Show(next_, now >= next_show_us_);
            if (now >= next_show_us_) {   // nut Tiep nhun nhe de be chu y
                lv_obj_set_y(next_, 480 - 8 - 60 + int(3 * sinf(now / 150000.0f)));
            }
            break;
        case kGameIntro:
            if (now >= round_at_us_) NewRound();
            break;
        case kGame: {
            const float tt = now / 1e6f;
            bool escaped = false;
            for (auto& b : balloons_) {
                if (!b.alive) continue;
                b.y -= 34 * dt;
                float sx = 6 * sinf(tt * 1.6f + b.phase);
                if (b.shake > 0) { sx += 7 * sinf(tt * 50); b.shake -= dt; }
                lv_obj_set_pos(b.img, int(b.x + sx), int(b.y));
                if (b.word == target_ && b.y < 120) escaped = true;
            }
            if (escaped && now >= busy_until_us_) NewRound();   // bong dung bay mat: luot moi, khong tinh loi
            break;
        }
        default:
            break;
        }
    }
};
