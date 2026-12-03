#ifndef _WEB_MIC_CODEC_H
#define _WEB_MIC_CODEC_H

#include "codecs/no_audio_codec.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>

// Speaker output goes to the I2S amplifier as usual. Microphone input comes
// from the I2S microphone (INMP441) by default; while the web page is
// streaming, it comes from 16 kHz mono PCM pushed by the phone instead.
class WebMicCodec : public NoAudioCodecSimplex {
public:
    WebMicCodec(int input_sample_rate, int output_sample_rate, gpio_num_t spk_bclk, gpio_num_t spk_ws,
                gpio_num_t spk_dout, gpio_num_t mic_sck, gpio_num_t mic_ws, gpio_num_t mic_din);

    // Switches input between the phone (true) and the I2S microphone (false).
    // Turning the phone on drops any audio buffered from an earlier session.
    void SetWebActive(bool active);

    // Called from the web server task with little-endian int16 samples.
    void PushSamples(const int16_t* samples, size_t count);

protected:
    int Read(int16_t* dest, int samples) override;

private:
    int ReadWeb(int16_t* dest, int samples);

    // Keep at most 3 s of phone audio; older samples are dropped when nobody reads.
    static constexpr size_t kMaxBufferedSamples = 16000 * 3;

    std::atomic<bool> web_active_{false};
    std::mutex buffer_mutex_;
    std::condition_variable buffer_cv_;
    std::deque<int16_t> buffer_;
};

#endif  // _WEB_MIC_CODEC_H
