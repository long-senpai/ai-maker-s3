#include "music_player.h"

#include "application.h"
#include "board.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <esp_audio_simple_dec.h>
#include <esp_audio_simple_dec_default.h>
#include <esp_mp3_dec.h>
#include <esp_ae_rate_cvt.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>

#define TAG "MusicPlayer"

namespace {

constexpr int kWaitIdleMs = 30000;   // the assistant finishes its sentence first
constexpr int kWaitFoundMs = 15000;  // a chart is ~60 KB to download and parse
constexpr size_t kReadSize = 4096;   // larger HTTP reads tolerate brief Wi‑Fi stalls
constexpr int kChunkMs = 60;         // PCM pushed to the playback queue per task
// Playback queue itself is only ~120 ms (voice latency). Decoded PCM waits in a
// PSRAM ring and a separate feeder task tops the queue up, so the speaker keeps
// playing while the download task is blocked inside a slow HTTP read.
constexpr int kPrebufferMs = 1000;  // before the first note
constexpr int kRebufferMs = 400;    // after an underrun: wait a little instead of stuttering
constexpr int kRingMs = 3000;       // max decoded audio held ahead (PSRAM)
constexpr size_t kChartSongs = 20;
constexpr int kMaxLinkTries = 6;      // songs tried when looking for a playable one
constexpr int kMaxFailedSongs = 3;    // downloads failing in a row end the playlist

// Decoded mono PCM shared by the download task (writer) and the feeder task (reader).
struct PcmFeeder {
    AudioService* audio = nullptr;
    std::function<bool()> should_stop;           // talking, touch, new request
    std::function<void(float)> level;            // speaker level, at play time
    int16_t* ring = nullptr;
    size_t cap = 0, head = 0, count = 0;         // guarded by mutex
    std::mutex mutex;
    size_t chunk = 0, prebuffer = 0, rebuffer = 0;
    int rate = 16000;
    std::atomic<bool> eos{false};    // writer: no more data will come
    std::atomic<bool> quit{false};   // writer: abort now
    std::atomic<bool> stop{false};   // feeder: playback must stop
    std::atomic<bool> done{false};   // feeder task has exited
    int underruns = 0;

    size_t Count() {
        std::lock_guard<std::mutex> lock(mutex);
        return count;
    }
    size_t Write(const int16_t* pcm, size_t n) {
        std::lock_guard<std::mutex> lock(mutex);
        n = std::min(n, cap - count);
        size_t tail = (head + count) % cap;
        size_t first = std::min(n, cap - tail);
        memcpy(ring + tail, pcm, first * sizeof(int16_t));
        memcpy(ring, pcm + first, (n - first) * sizeof(int16_t));
        count += n;
        return n;
    }
    void Peek(int16_t* dst, size_t n) {
        std::lock_guard<std::mutex> lock(mutex);
        size_t first = std::min(n, cap - head);
        memcpy(dst, ring + head, first * sizeof(int16_t));
        memcpy(dst + first, ring, (n - first) * sizeof(int16_t));
    }
    void Drop(size_t n) {
        std::lock_guard<std::mutex> lock(mutex);
        head = (head + n) % cap;
        count -= n;
    }

    void Loop() {
        bool primed = false;
        size_t target = prebuffer;
        while (!quit) {
            if (should_stop()) {
                stop = true;
                break;
            }
            size_t have = Count();
            if (!primed) {
                if (have >= target || (eos && have > 0)) {
                    primed = true;
                    ESP_LOGI(TAG, "Buffer ready (%u ms)", static_cast<unsigned>(have * 1000 / rate));
                } else if (eos) {
                    break;  // finished
                } else {
                    vTaskDelay(pdMS_TO_TICKS(10));
                    continue;
                }
            }
            if (have == 0) {
                if (eos) break;
                // Network slower than the music: refill a bit before going on.
                primed = false;
                target = rebuffer;
                underruns++;
                ESP_LOGW(TAG, "Underrun #%d, rebuffering", underruns);
                continue;
            }
            if (have < chunk && !eos) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            size_t n = std::min(have, chunk);
            std::vector<int16_t> pcm(n);
            Peek(pcm.data(), n);
            float rms = 0;
            if (level) {
                double sum = 0;
                for (int16_t v : pcm) sum += static_cast<double>(v) * v;
                rms = std::sqrt(sum / n);
            }
            if (!audio->TryPushPcmToPlaybackQueue(std::move(pcm))) {
                vTaskDelay(pdMS_TO_TICKS(10));  // queue full (~120 ms): speaker is busy
                continue;
            }
            Drop(n);
            if (level) level(std::min(1.0f, rms / 9000.0f));
        }
    }
    static void Entry(void* arg) {
        auto* self = static_cast<PcmFeeder*>(arg);
        self->Loop();
        self->done = true;  // the writer may free *self after this
        vTaskDeleteWithCaps(nullptr);
    }
};

}  // namespace

// Shared between Start() and the player task, which first finds a song,
// reports back, then plays the playlist from there.
struct MusicPlayer::TaskArgs {
    MusicPlayer* player;
    Job job;
    std::string query;
    zing::Chart chart;
    int index;  // kSkip: the song to play
    int step;   // direction to look for a playable song
    uint32_t token;
    SemaphoreHandle_t found;  // given once the first song is found (or not)
    bool ok = false;
    std::string title;
    std::string error;
    std::atomic<int> refs{2};

    void Release() {
        if (--refs == 0) {
            vSemaphoreDelete(found);
            delete this;
        }
    }
};

std::string MusicPlayer::SongTitle(const zing::Song& song) {
    return song.title + (song.artists.empty() ? "" : " - " + song.artists);
}

bool MusicPlayer::Play(const std::string& query, std::string* title, std::string* error) {
    return Start(Job::kSearch, query, zing::Chart::kRealtime, 0, title, error);
}

bool MusicPlayer::PlayChart(zing::Chart chart, std::string* title, std::string* error) {
    return Start(Job::kChart, "", chart, 0, title, error);
}

bool MusicPlayer::Skip(int delta, std::string* title, std::string* error) {
    int index;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (playlist_.empty()) {
            *error = "no playlist yet, ask for a song or a chart first";
            return false;
        }
        index = std::max(index_, 0) + delta;
        if (index >= static_cast<int>(playlist_.size())) {
            *error = "this was the last song of the playlist";
            return false;
        }
        index = std::max(index, 0);
    }
    return Start(Job::kSkip, "", zing::Chart::kRealtime, index, title, error);
}

bool MusicPlayer::PlayLive(const std::string& url, const std::string& name, std::string* title,
                           std::string* error) {
    zing::Song song;
    song.id = "live";
    song.title = name;
    song.url = url;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        live_ = song;
    }
    return Start(Job::kLive, "", zing::Chart::kRealtime, 0, title, error);
}

void MusicPlayer::HoldWifi(bool hold) {
    keep_wifi_awake_ = hold;
    // PERFORMANCE = WIFI_PS_NONE. Ask the board now; its SetPowerSaveLevel also
    // refuses demotions while keep_wifi_awake_ is set (Application often puts
    // Wi‑Fi to sleep when the chat channel closes, right as streaming starts).
    auto& board = Board::GetInstance();
    if (hold) {
        board.SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
    } else if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
        board.SetPowerSaveLevel(PowerSaveLevel::LOW_POWER);
    }
}

bool MusicPlayer::Start(Job job, const std::string& query, zing::Chart chart, int index, std::string* title,
                        std::string* error) {
    uint32_t token = ++token_;  // stops the current song
    SetError("");
    HoldWifi(true);  // wake Wi‑Fi before search / chart / stream download
    auto* args = new TaskArgs{this, job, query, chart, index, index < 0 ? -1 : 1, token, xSemaphoreCreateBinary()};
    if (job == Job::kSkip) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (index < index_) args->step = -1;  // going back: skip VIP songs backwards
    }
    // TLS and the MP3 decoder need a roomy stack (the caller may be the main task).
    if (args->found == nullptr || xTaskCreateWithCaps(TaskEntry, "music", 12288, args, 3, nullptr, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (args->found) vSemaphoreDelete(args->found);
        delete args;
        *error = "out of memory";
        SetError(*error);
        HoldWifi(false);
        return false;
    }
    bool done = xSemaphoreTake(args->found, pdMS_TO_TICKS(kWaitFoundMs)) == pdTRUE;
    bool ok = done && args->ok;
    if (ok) {
        *title = args->title;
    } else {
        *error = done ? args->error : "ZingMP3 did not answer in time";
        SetError(*error);
        if (!done) ++token_;  // the task gives up when it finishes
        HoldWifi(false);
    }
    args->Release();
    return ok;
}

void MusicPlayer::Stop() {
    ++token_;
    if (playing_.exchange(false)) {
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateIdle) {
            app.GetAudioService().ResetDecoder();  // drop the buffered music
        }
        if (callback_) callback_(false, "");
    }
    HoldWifi(false);
}

std::string MusicPlayer::title() {
    std::lock_guard<std::mutex> lock(mutex_);
    return index_ >= 0 && index_ < static_cast<int>(playlist_.size()) ? SongTitle(playlist_[index_]) : "";
}

std::string MusicPlayer::last_error() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

MusicPlayer::Status MusicPlayer::GetStatus() {
    Status s;
    s.playing = playing_;
    std::lock_guard<std::mutex> lock(mutex_);
    s.count = playlist_.size();
    if (index_ >= 0 && index_ < s.count) {
        s.title = SongTitle(playlist_[index_]);
        s.song = playlist_[index_].title;
        s.artists = playlist_[index_].artists;
        s.duration = playlist_[index_].duration;
        s.live = !playlist_[index_].url.empty();
        s.position = index_ + 1;
        for (int i = index_ + 1; i < s.count; i++) {
            if (!playlist_[i].vip) {
                s.next = SongTitle(playlist_[i]);
                break;
            }
        }
    }
    s.error = last_error_;
    return s;
}

void MusicPlayer::SetError(const std::string& error) {
    if (!error.empty()) ESP_LOGW(TAG, "%s", error.c_str());
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ = error;
}

// Fetches the playlist for a search or a chart. Skips keep the current one.
bool MusicPlayer::LoadPlaylist(TaskArgs* args) {
    if (args->job == Job::kSkip) return true;
    std::vector<zing::Song> songs;
    if (args->job == Job::kLive) {
        std::lock_guard<std::mutex> lock(mutex_);
        songs.push_back(live_);
    }
    bool ok = args->job == Job::kLive ? true
            : args->job == Job::kSearch ? zing::Search(args->query, &songs, &args->error)
                                        : zing::GetChart(args->chart, kChartSongs, &songs, &args->error);
    if (!ok) return false;
    ESP_LOGI(TAG, "Playlist: %u songs", static_cast<unsigned>(songs.size()));
    std::lock_guard<std::mutex> lock(mutex_);
    if (Cancelled(args->token)) {
        args->error = "replaced by another request";
        return false;
    }
    playlist_ = std::move(songs);
    index_ = -1;
    return true;
}

// Looks for a song with a free 128 kbps link, starting at `from`.
bool MusicPlayer::FindPlayable(int from, int step, uint32_t token, int* index, std::string* url,
                               std::string* error) {
    int tries = 0;
    for (int i = from; tries < kMaxLinkTries && !Cancelled(token); i += step) {
        zing::Song song;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (i < 0 || i >= static_cast<int>(playlist_.size())) break;
            song = playlist_[i];
        }
        if (!song.url.empty()) {  // live stream: nothing to look up
            *url = song.url;
            *index = i;
            return true;
        }
        if (song.vip) continue;  // no link for guests, don't waste a request
        tries++;
        if (zing::GetStreamUrl(song.id, url, error)) {
            *index = i;
            return true;
        }
        ESP_LOGW(TAG, "%s: %s", song.title.c_str(), error->c_str());
    }
    if (error->empty() || tries == 0) *error = "no free song left in the playlist (VIP only)";
    return false;
}

void MusicPlayer::TaskEntry(void* arg) {
    auto* args = static_cast<TaskArgs*>(arg);
    MusicPlayer* player = args->player;
    const uint32_t token = args->token;
    int index = -1;
    std::string url;
    bool ok = player->LoadPlaylist(args) &&
              player->FindPlayable(args->index, args->step, token, &index, &url, &args->error);
    if (ok) {
        std::lock_guard<std::mutex> lock(player->mutex_);
        args->title = SongTitle(player->playlist_[index]);
    }
    args->ok = ok;
    if (ok) ESP_LOGI(TAG, "Found: %s", args->title.c_str());
    xSemaphoreGive(args->found);
    args->Release();

    int failed = 0;
    bool args_live = false;
    if (ok) {
        std::lock_guard<std::mutex> lock(player->mutex_);
        args_live = !player->playlist_[index].url.empty();
    }
    while (ok) {
        int result = player->Run(url, index, token);
        if (result == 0 || player->Cancelled(token)) break;  // stopped or replaced
        failed = result < 0 ? failed + 1 : 0;
        if (failed >= kMaxFailedSongs) break;
        if (args_live) {
            // A live stream that ended cleanly was closed by the server (free
            // minutes used up); one that broke is reopened.
            if (result > 0) break;
            vTaskDelay(pdMS_TO_TICKS(2000 * failed));
            continue;
        }
        std::string error;
        if (!player->FindPlayable(index + 1, 1, token, &index, &url, &error)) {
            ESP_LOGI(TAG, "Playlist finished");
            break;
        }
    }
    // Keeps the music face between songs; drops it once the playlist ends.
    // Only the owner of the current token may release the Wi‑Fi hold — a newer
    // Start() already re-held it for the next playlist.
    if (!player->Cancelled(token)) {
        if (player->playing_.exchange(false) && player->callback_) {
            player->callback_(false, "");
        }
        player->HoldWifi(false);
    }
    vTaskDeleteWithCaps(nullptr);   // stack nam trong PSRAM (RAM trong khong du 12 KB)
}

// Waits until the assistant has finished answering. In auto mode it goes back
// to listening after speaking, so that conversation is closed here.
bool MusicPlayer::WaitUntilIdle(uint32_t token) {
    auto& app = Application::GetInstance();
    bool saw_speaking = false;
    bool closed = false;
    const int64_t deadline = esp_timer_get_time() / 1000 + kWaitIdleMs;
    while (!Cancelled(token)) {
        DeviceState state = app.GetDeviceState();
        if (state == kDeviceStateIdle) return true;
        if (state == kDeviceStateSpeaking) saw_speaking = true;
        if (state == kDeviceStateListening && saw_speaking && !closed) {
            app.ToggleChatState();
            closed = true;
        }
        if (esp_timer_get_time() / 1000 > deadline) {
            SetError("assistant is busy");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
}

// Plays one song of the playlist: 1 when it played to the end, 0 when it was
// stopped (talking, touch, a new request), -1 when the download failed.
int MusicPlayer::Run(const std::string& url, int index, uint32_t token) {
    if (!WaitUntilIdle(token)) return 0;
    std::string label;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (Cancelled(token)) return 0;
        index_ = index;
        label = !playlist_[index].url.empty()
                    ? "Radio · " + SongTitle(playlist_[index])
                    : std::to_string(index + 1) + "/" + std::to_string(playlist_.size()) + " · " +
                          SongTitle(playlist_[index]);
    }
    playing_ = true;
    if (callback_) callback_(true, label);
    return Stream(url, token);
}

int MusicPlayer::Stream(const std::string& url, uint32_t token) {
    auto& app = Application::GetInstance();
    auto& audio = app.GetAudioService();
    const int out_rate = audio.OutputSampleRate();

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    // IPv4: zingmp3.vn tra ca AAAA; duong IPv6 cua robot chap chon lam ket noi treo toi het timeout
    cfg.addr_type = HTTP_ADDR_TYPE_INET;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 15000;
    cfg.buffer_size = 8192;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        SetError("cannot open the song");
        return -1;
    }
    // The Zing CDN answers 302 to the real file server; follow it.
    int status = 0;
    for (int hop = 0; hop < 5; hop++) {
        if (esp_http_client_open(client, 0) != ESP_OK) {
            status = -1;
            break;
        }
        esp_http_client_fetch_headers(client);
        status = esp_http_client_get_status_code(client);
        if (status < 300 || status >= 400) break;
        ESP_LOGI(TAG, "Redirect %d", status);
        esp_http_client_flush_response(client, nullptr);
        esp_http_client_close(client);
        if (esp_http_client_set_redirection(client) != ESP_OK) break;
    }
    if (status != 200) {
        SetError("song download failed: http " + std::to_string(status));
        esp_http_client_cleanup(client);
        return -1;
    }

    static bool registered = false;
    if (!registered) {
        esp_mp3_dec_register();               // the MP3 decoder itself
        esp_audio_simple_dec_register_default();  // and the stream parsers
        registered = true;
    }
    esp_audio_simple_dec_cfg_t dec_cfg = {};
    dec_cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    esp_audio_simple_dec_handle_t dec = nullptr;
    if (esp_audio_simple_dec_open(&dec_cfg, &dec) != ESP_AUDIO_ERR_OK) {
        SetError("mp3 decoder unavailable");
        esp_http_client_cleanup(client);
        return -1;
    }

    PcmFeeder feeder;
    feeder.audio = &audio;
    feeder.rate = out_rate;
    feeder.cap = static_cast<size_t>(out_rate) * kRingMs / 1000;
    feeder.ring = static_cast<int16_t*>(heap_caps_malloc(feeder.cap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    feeder.chunk = static_cast<size_t>(out_rate) * kChunkMs / 1000;
    feeder.prebuffer = static_cast<size_t>(out_rate) * kPrebufferMs / 1000;
    feeder.rebuffer = static_cast<size_t>(out_rate) * kRebufferMs / 1000;
    feeder.level = level_callback_;
    feeder.should_stop = [this, token, &app]() {
        return Cancelled(token) || app.GetDeviceState() != kDeviceStateIdle;
    };
    if (feeder.ring == nullptr ||
        xTaskCreateWithCaps(PcmFeeder::Entry, "music_feed", 4096, &feeder, 4, nullptr,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (feeder.ring != nullptr) heap_caps_free(feeder.ring);
        SetError("out of memory for music");
        esp_audio_simple_dec_close(dec);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return -1;
    }

    std::vector<uint8_t> in(kReadSize);
    std::vector<uint8_t> out(4608 * 2);  // one MP3 frame: 1152 samples x 2 ch x 16 bit
    std::vector<int16_t> mono;
    std::vector<int16_t> chunk;          // resampled PCM not yet in the ring
    esp_ae_rate_cvt_handle_t resampler = nullptr;
    int src_rate = 0;
    int channels = 0;
    bool stop = false;      // talking, touch or a new request
    int result = -1;        // stays -1 if the download breaks

    // Move decoded PCM into the ring; waits while the ring is full.
    auto enqueue = [&]() {
        size_t off = 0;
        while (off < chunk.size()) {
            if (feeder.stop || Cancelled(token)) {
                stop = true;
                break;
            }
            size_t w = feeder.Write(chunk.data() + off, chunk.size() - off);
            off += w;
            if (w == 0) vTaskDelay(pdMS_TO_TICKS(20));
        }
        chunk.clear();
    };

    while (!stop && !Cancelled(token) && !feeder.stop) {
        int n = esp_http_client_read(client, reinterpret_cast<char*>(in.data()), in.size());
        if (n < 0) {
            SetError("music stream interrupted");
            break;
        }
        bool eos = n == 0 && esp_http_client_is_complete_data_received(client);
        if (n == 0 && !eos) {
            // CDN/Wi‑Fi stall: the feeder keeps playing from the ring meanwhile.
            bool recovered = false;
            for (int retry = 0; retry < 40 && !Cancelled(token) && !feeder.stop; retry++) {
                vTaskDelay(pdMS_TO_TICKS(50));
                n = esp_http_client_read(client, reinterpret_cast<char*>(in.data()), in.size());
                if (n > 0) {
                    recovered = true;
                    break;
                }
                if (n == 0 && esp_http_client_is_complete_data_received(client)) {
                    eos = true;
                    recovered = true;
                    break;
                }
                if (n < 0) break;
            }
            if (!recovered) {
                SetError("music stream stalled");
                break;
            }
            if (eos && n <= 0) {
                result = 1;
                break;
            }
        }
        esp_audio_simple_dec_raw_t raw = {};
        raw.buffer = in.data();
        raw.len = n;
        raw.eos = eos;
        do {
            esp_audio_simple_dec_out_t frame = {};
            frame.buffer = out.data();
            frame.len = out.size();
            auto ret = esp_audio_simple_dec_process(dec, &raw, &frame);
            if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                out.resize(frame.needed_size);
                continue;
            }
            if (ret != ESP_AUDIO_ERR_OK) {
                ESP_LOGW(TAG, "decode error %d", ret);
                raw.len = 0;
                break;
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
            if (frame.decoded_size == 0) {
                if (raw.consumed == 0) break;  // decoder wants more input
                continue;
            }

            if (resampler == nullptr && src_rate == 0) {
                esp_audio_simple_dec_info_t info = {};
                esp_audio_simple_dec_get_info(dec, &info);
                src_rate = info.sample_rate;
                channels = info.channel;
                ESP_LOGI(TAG, "MP3 %d Hz, %d ch, %lu bps -> %d Hz mono", src_rate, channels,
                         static_cast<unsigned long>(info.bitrate), out_rate);
                if (src_rate != out_rate) {
                    esp_ae_rate_cvt_cfg_t rc = {};
                    rc.src_rate = src_rate;
                    rc.dest_rate = out_rate;
                    rc.channel = 1;
                    rc.bits_per_sample = ESP_AUDIO_BIT16;
                    rc.complexity = 2;
                    rc.perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED;
                    esp_ae_rate_cvt_open(&rc, &resampler);
                }
            }
            // Downmix to mono.
            const int16_t* pcm = reinterpret_cast<const int16_t*>(out.data());
            size_t frames = frame.decoded_size / sizeof(int16_t) / std::max(channels, 1);
            mono.resize(frames);
            for (size_t i = 0; i < frames; i++) {
                if (channels == 2) {
                    mono[i] = static_cast<int16_t>((pcm[2 * i] + pcm[2 * i + 1]) / 2);
                } else {
                    mono[i] = pcm[i * std::max(channels, 1)];
                }
            }
            if (resampler != nullptr) {
                uint32_t max_out = 0;
                esp_ae_rate_cvt_get_max_out_sample_num(resampler, frames, &max_out);
                chunk.resize(max_out);
                uint32_t produced = max_out;
                esp_ae_rate_cvt_process(resampler, (esp_ae_sample_t)mono.data(), frames,
                                        (esp_ae_sample_t)chunk.data(), &produced);
                chunk.resize(produced);
            } else {
                chunk.assign(mono.begin(), mono.end());
            }
            enqueue();
        } while (raw.len > 0 && !stop);
        if (eos) {
            result = 1;
            break;
        }
    }

    // Song downloaded: let the feeder play out the ring. Otherwise stop it now.
    if (result == 1 && !stop && !Cancelled(token)) {
        feeder.eos = true;
    } else {
        feeder.quit = true;
    }
    while (!feeder.done) vTaskDelay(pdMS_TO_TICKS(20));
    if (feeder.stop) stop = true;
    heap_caps_free(feeder.ring);
    if (feeder.underruns > 0) ESP_LOGW(TAG, "Song had %d underruns", feeder.underruns);

    if (resampler != nullptr) esp_ae_rate_cvt_close(resampler);
    esp_audio_simple_dec_close(dec);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (stop || Cancelled(token)) result = 0;
    ESP_LOGI(TAG, "Stream ended (%d)", result);
    return result;
}
