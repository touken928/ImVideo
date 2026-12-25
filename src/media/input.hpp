#pragma once

#include "ffmpeg.hpp"

#include <atomic>
#include <optional>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace imvideo {

// Owns the demuxer and video/audio decoders for one open input.
// The interrupt flag must outlive the session, including format teardown.
class MediaInput {
public:
    MediaInput() = default;

    // Hardware format callback points into this object.
    MediaInput(const MediaInput &) = delete;
    MediaInput &operator=(const MediaInput &) = delete;

    [[nodiscard]] Status open(const std::string &uri, std::atomic<bool> &stop);
    [[nodiscard]] bool open_audio();
    void disable_audio() noexcept;
    int read_frame(AVPacket *packet) noexcept {
        return av_read_frame(format_.get(), packet);
    }
    bool seek(double seconds) noexcept;
    [[nodiscard]] double timestamp(const AVFrame &frame, int stream, double fallback) const noexcept;

    [[nodiscard]] AVCodecContext *video_codec() const noexcept {
        return video_codec_.get();
    }
    [[nodiscard]] AVCodecContext *audio_codec() const noexcept {
        return audio_codec_.get();
    }
    [[nodiscard]] int video_stream() const noexcept {
        return video_stream_;
    }
    [[nodiscard]] int audio_stream() const noexcept {
        return audio_stream_;
    }
    [[nodiscard]] const AVStream *video_av_stream() const noexcept {
        return format_->streams[video_stream_];
    }
    [[nodiscard]] std::optional<double> duration() const noexcept {
        return duration_;
    }
    [[nodiscard]] bool seekable() const noexcept {
        return seekable_;
    }
    [[nodiscard]] bool live() const noexcept {
        return live_;
    }

private:
    using FormatPtr = AvPtr<AVFormatContext, avformat_close_input>;
    using CodecPtr = AvPtr<AVCodecContext, avcodec_free_context>;

    [[nodiscard]] Result<CodecPtr> open_decoder(int index, bool hardware);
    void configure_hardware(const AVCodec *codec, AVCodecContext *context) noexcept;

    FormatPtr format_;
    AVPixelFormat hardware_format_ = AV_PIX_FMT_NONE;
    CodecPtr video_codec_;
    CodecPtr audio_codec_;
    int video_stream_ = -1;
    int audio_stream_ = -1;
    double start_time_ = 0;
    std::optional<double> duration_;
    bool seekable_ = false;
    bool live_ = false;
};

} // namespace imvideo
