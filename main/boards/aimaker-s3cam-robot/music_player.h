// Plays songs from ZingMP3 straight from the board (personal test build).
//
// Play("Nơi này có anh") searches ZingMP3 and plays the results as a
// playlist, best match first. PlayChart() plays the top of a ZingMP3 chart.
// Songs only free accounts can't play (VIP) are skipped. Each song's 128 kbps
// MP3 is downloaded and decoded on the board, and the PCM goes into the
// normal playback queue, so the volume setting works as it does for the
// assistant's voice.
//
// Music only plays while the assistant is idle. Talking to it (touch, wake
// word) stops the song; the playlist is kept, so Skip() can go on with it.
#pragma once

#include "zing_client.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

class MusicPlayer {
public:
    // Called from the player task when a song starts (playing = true, with
    // a title such as "3/20 · Song - Artist") and when it ends or is stopped.
    using StateCallback = std::function<void(bool playing, const std::string& title)>;

    // What the player is doing, for the status tool and the web page.
    struct Status {
        bool playing = false;
        std::string title;  // current or last song, "Song - Artist"
        int position = 0;   // 1-based place of that song in the playlist
        int count = 0;      // songs in the playlist
        std::string next;   // the song after it, if any
        std::string error;  // last error, empty if none
        std::string song, artists;  // current song split, for the player screen
        int duration = 0;           // seconds, 0 = unknown
        bool live = false;          // radio stream
    };

    void SetStateCallback(StateCallback callback) { callback_ = std::move(callback); }
    // Called about every 60 ms while playing with the loudness, 0..1.
    void SetLevelCallback(std::function<void(float)> callback) { level_callback_ = std::move(callback); }

    // Each of these blocks a few seconds until the first song is found. On
    // success *title is "Song - Artist" and the playlist starts in the
    // background once the assistant is idle, replacing the current one.
    bool Play(const std::string& query, std::string* title, std::string* error);
    bool PlayChart(zing::Chart chart, std::string* title, std::string* error);
    // Moves in the current playlist: +1 next song, -1 previous, 0 again.
    bool Skip(int delta, std::string* title, std::string* error);
    // Plays a live MP3 stream (a radio channel) until stopped. The stream is
    // reopened if the connection drops.
    bool PlayLive(const std::string& url, const std::string& name, std::string* title, std::string* error);
    void Stop();

    bool playing() const { return playing_; }
    // True from the moment a play request starts until the playlist ends.
    // Boards use this so Application cannot put Wi‑Fi back to sleep mid-stream.
    bool keep_wifi_awake() const { return keep_wifi_awake_; }
    std::string title();
    std::string last_error();
    Status GetStatus();

private:
    enum class Job { kSearch, kChart, kSkip, kLive };
    struct TaskArgs;

    bool Start(Job job, const std::string& query, zing::Chart chart, int index, std::string* title,
               std::string* error);
    static void TaskEntry(void* arg);
    bool LoadPlaylist(TaskArgs* args);
    bool FindPlayable(int from, int step, uint32_t token, int* index, std::string* url, std::string* error);
    int Run(const std::string& url, int index, uint32_t token);
    bool WaitUntilIdle(uint32_t token);
    int Stream(const std::string& url, uint32_t token);
    bool Cancelled(uint32_t token) const { return token_ != token; }
    void SetError(const std::string& error);
    void HoldWifi(bool hold);
    static std::string SongTitle(const zing::Song& song);

    StateCallback callback_;
    std::function<void(float)> level_callback_;
    std::atomic<uint32_t> token_{0};
    std::atomic<bool> playing_{false};
    std::atomic<bool> keep_wifi_awake_{false};
    std::mutex mutex_;
    std::vector<zing::Song> playlist_;  // guarded by mutex_
    int index_ = -1;                    // current song in playlist_
    std::string last_error_;
    zing::Song live_;                   // the stream PlayLive() hands to the task, guarded by mutex_
};
