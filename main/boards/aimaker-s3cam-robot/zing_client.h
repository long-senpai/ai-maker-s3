// Minimal client for the ZingMP3 web API (personal test build).
//
// Requests are signed the way the zingmp3.vn web app (v1.22.4) signs them:
//   sig = HMAC-SHA512(secret, path + SHA256("ctime=..id=..version=.."))
// Zing changes the version and keys from time to time; when it does the API
// answers err -201/403 and the constants in zing_client.cc need updating.
#pragma once

#include <string>
#include <vector>

namespace zing {

struct Song {
    std::string id;
    std::string title;
    std::string artists;
    bool vip = false;  // streamingStatus 2: only for paying accounts
    int duration = 0;  // seconds, 0 = unknown
    std::string url;   // set for a live stream (radio): played as is, no Zing lookup
};

// Searches songs. Returns false and sets *error on failure.
bool Search(const std::string& query, std::vector<Song>* songs, std::string* error);

enum class Chart {
    kRealtime,    // #zingchart, the real-time top songs
    kNewRelease,  // "BXH Nhạc Mới", the new release chart
};

// Gets the first max_songs songs of a chart, in chart order.
bool GetChart(Chart chart, size_t max_songs, std::vector<Song>* songs, std::string* error);

// Gets the 128 kbps MP3 link of a song.
bool GetStreamUrl(const std::string& id, std::string* url, std::string* error);

}  // namespace zing
