// VOV radio through the HeyBot server (AIMAKER_RADIO_URL).
//
// VOV streams HLS/AAC, which the board can't play, so the server re-encodes
// each channel to MP3 and the music player streams that like a song. The
// server allows a daily free trial and unlimited listening for Premium
// devices, identified by the Wi-Fi MAC.
#pragma once

#include <string>

namespace radio {

struct Channel {
    const char* id;    // server channel id
    const char* name;  // what the assistant says and the screen shows
};

// The channels, in the order the tool lists them.
const Channel* Channels(size_t* count);

// Finds a channel from what the user said ("vov3", "VOV Giao thông", "âm nhạc").
const Channel* Find(const std::string& query);

// Asks the server whether this device may listen now. On true *note says what
// is left of the free trial (empty for Premium). On false *error is a sentence
// the assistant can read out (trial used up, server down).
bool CheckAccess(std::string* note, std::string* error);

// The MP3 stream URL of a channel for this device.
std::string StreamUrl(const Channel& channel);

}  // namespace radio
