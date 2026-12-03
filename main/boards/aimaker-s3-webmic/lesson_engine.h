// Lesson engine for Bé Bot: the lesson pack decides WHAT to teach, the AI only HOW.
// It reads a pack built by ~/dev/esp32/be-bot-lessons (BBPK bundle), shows its cards on the
// CYD and keeps the lesson/step state, so the LLM can't drift off the curriculum.
// Works without AI too: touching the screen walks through the lesson (card mode) and the
// robot speaks the pack's pre-recorded lines: the question, right/wrong feedback, the stars.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <esp_timer.h>

class CydLink;

class LessonEngine {
public:
    bool Load(const uint8_t* bundle, size_t len, CydLink* cyd);
    // Map the pack from a data partition (label "lessons"), flashed separately from the app.
    bool LoadPartition(const char* label, CydLink* cyd);

    // Tool entry points. Each returns JSON (UTF-8) for the LLM.
    std::string List();
    std::string Start(const std::string& lesson_id);   // "" = the next unfinished lesson
    std::string Next();
    std::string Answer(const std::string& text);
    std::string Repeat();
    std::string Stop();

    // Touch from the CYD (screen coordinates of its current mode).
    void OnTouch(int x, int y, bool card_mode);
    bool active() const { return lesson_ >= 0; }
    const std::string& title() const { return title_; }

private:
    struct Step {
        std::string type, img, img_ok, say, word;
        std::string snd, snd_ok, snd_reveal;          // card-mode voice clips (Ogg/Opus)
        std::vector<std::string> img_no, snd_no, expect, accept;
        int answer = -1;
    };
    struct Lesson {
        std::string id, title;
        std::vector<Step> steps;
        std::vector<std::string> result;       // 1, 2, 3 stars
        std::vector<std::string> result_snd;
    };

    bool Find(const std::string& name, const uint8_t** data, size_t* len) const;
    void Show(const std::string& name);
    // Speak a pack clip, only in card mode (a touch while no AI conversation is running).
    void Play(const std::string& name);
    std::string StepJson(const char* note = nullptr);
    std::string Finish();
    std::string Grade(int picked, bool by_touch);
    int Stars() const;
    std::string ProgressKey() const;
    void ArmRevert();
    static void RevertCb(void* arg);

    const uint8_t* bundle_ = nullptr;
    size_t bundle_len_ = 0;
    CydLink* cyd_ = nullptr;
    std::string pack_id_, title_;
    std::vector<Lesson> lessons_;

    std::recursive_mutex mutex_;
    int lesson_ = -1, step_ = -1;      // -1: no lesson running
    bool solved_ = false;              // current quiz/expect answered right
    bool showing_result_ = false;
    int tries_ = 0, mistakes_ = 0;
    bool speak_ = false;               // set while handling a touch with the assistant idle
    esp_timer_handle_t revert_timer_ = nullptr;
};
