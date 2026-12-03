#include "web_mic_codec.h"

#include <algorithm>
#include <chrono>

WebMicCodec::WebMicCodec(int input_sample_rate, int output_sample_rate, gpio_num_t spk_bclk,
                         gpio_num_t spk_ws, gpio_num_t spk_dout, gpio_num_t mic_sck, gpio_num_t mic_ws,
                         gpio_num_t mic_din)
    : NoAudioCodecSimplex(input_sample_rate, output_sample_rate, spk_bclk, spk_ws, spk_dout, mic_sck, mic_ws,
                          mic_din) {}

void WebMicCodec::SetWebActive(bool active) {
    if (active) {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        buffer_.clear();
    }
    web_active_ = active;
    buffer_cv_.notify_one();
}

void WebMicCodec::PushSamples(const int16_t* samples, size_t count) {
    if (!web_active_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        buffer_.insert(buffer_.end(), samples, samples + count);
        if (buffer_.size() > kMaxBufferedSamples) {
            buffer_.erase(buffer_.begin(), buffer_.begin() + (buffer_.size() - kMaxBufferedSamples));
        }
    }
    buffer_cv_.notify_one();
}

int WebMicCodec::Read(int16_t* dest, int samples) {
    if (web_active_) {
        return ReadWeb(dest, samples);
    }
    // No phone streaming: read the INMP441 over I2S. A missing or broken
    // microphone simply yields silence.
    return NoAudioCodecSimplex::Read(dest, samples);
}

int WebMicCodec::ReadWeb(int16_t* dest, int samples) {
    // Wait about one frame for phone audio so the input task keeps real-time
    // pace, then pad with silence.
    const auto frame = std::chrono::milliseconds(samples * 1000 / input_sample_rate_ + 20);
    std::unique_lock<std::mutex> lock(buffer_mutex_);
    buffer_cv_.wait_for(lock, frame,
                        [&] { return !web_active_ || buffer_.size() >= static_cast<size_t>(samples); });

    const size_t available = std::min(buffer_.size(), static_cast<size_t>(samples));
    std::copy_n(buffer_.begin(), available, dest);
    buffer_.erase(buffer_.begin(), buffer_.begin() + available);
    std::fill(dest + available, dest + samples, 0);
    return samples;
}
