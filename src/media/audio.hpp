#pragma once

#include "ffmpeg.hpp"
#include "playback/audio_buffer.hpp"

#include <cstdint>
#include <vector>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
}

struct AVCodecContext;
struct AVFilterContext;
struct AVFilterGraph;
struct AVFrame;
struct SwrContext;

namespace imvideo {

// Decoder-thread audio conversion and tempo processing into an AudioBuffer.
class AudioPipeline {
public:
    AudioPipeline() = default;
    ~AudioPipeline();
    AudioPipeline(const AudioPipeline &) = delete;
    AudioPipeline &operator=(const AudioPipeline &) = delete;

    bool open(AVCodecContext *codec, AudioBuffer &buffer, int sample_rate, double rate);
    void close();
    bool reset_tempo(double rate);
    bool consume(AVFrame *decoded);
    bool drain();

    [[nodiscard]] bool opened() const noexcept {
        return buffer_ != nullptr;
    }
    [[nodiscard]] int sample_rate() const noexcept {
        return static_cast<int>(output_rate_);
    }
    [[nodiscard]] bool wrote_samples() const noexcept {
        return buffer_ && buffer_->written_frames() > 0;
    }
    [[nodiscard]] double written_seconds() const noexcept {
        return output_rate_ && buffer_ ? static_cast<double>(buffer_->written_frames()) / output_rate_ : 0.0;
    }
    [[nodiscard]] double consumed_seconds() const noexcept {
        return output_rate_ && buffer_ ? static_cast<double>(buffer_->consumed_frames()) / output_rate_ : 0.0;
    }

private:
    static constexpr std::uint32_t output_channels_ = AudioBuffer::channels;

    bool configure_filter(double rate);
    bool append_atempo(AVFilterGraph *graph, AVFilterContext *&previous, double rate, int index);
    bool receive_filtered();
    void reset_resampler();
    bool configure_resampler(const AVFrame *frame);
    bool write_frame(const AVFrame *frame);
    void write_samples(const float *samples, std::size_t frames);

    AVCodecContext *codec_ = nullptr;
    AudioBuffer *buffer_ = nullptr;
    SwrContext *resampler_ = nullptr;
    AVChannelLayout resampler_input_layout_{};
    AVSampleFormat resampler_input_format_ = AV_SAMPLE_FMT_NONE;
    int resampler_input_rate_ = 0;
    AVFilterGraph *graph_ = nullptr;
    AVFilterContext *source_ = nullptr;
    AVFilterContext *sink_filter_ = nullptr;
    AvFramePtr filtered_;
    std::uint32_t output_rate_ = 0;
    std::vector<float> samples_;
};

} // namespace imvideo
