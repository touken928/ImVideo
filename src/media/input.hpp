#pragma once

#include "ffmpeg.hpp"

#include <atomic>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace imvideo {

// The demuxer and all its decoders have the lifetime of one open input.
// The interrupt flag must outlive the session, including format teardown.
class MediaInput {
public:
    MediaInput(const std::string &uri, std::atomic<bool> &stop);

    // The hardware format callback points into this object.
    MediaInput(const MediaInput &) = delete;
    MediaInput &operator=(const MediaInput &) = delete;

    void open_audio();
    void disable_audio() noexcept;
    int read_frame(AVPacket *packet) {
        return av_read_frame(format_.get(), packet);
    }
    bool seek(double seconds);
    double timestamp(const AVFrame &frame, int stream, double fallback) const noexcept;

    AVCodecContext *video_codec() const noexcept {
        return video_codec_.get();
    }
    AVCodecContext *audio_codec() const noexcept {
        return audio_codec_.get();
    }
    int video_stream() const noexcept {
        return video_stream_;
    }
    int audio_stream() const noexcept {
        return audio_stream_;
    }
    const AVStream *video_av_stream() const noexcept {
        return format_->streams[video_stream_];
    }
    double duration() const noexcept {
        return duration_;
    }
    bool seekable() const noexcept {
        return seekable_;
    }
    bool live() const noexcept {
        return live_;
    }

private:
    using FormatPtr = std::unique_ptr<AVFormatContext, AvDeleter<AVFormatContext, avformat_close_input>>;
    using CodecPtr = std::unique_ptr<AVCodecContext, AvDeleter<AVCodecContext, avcodec_free_context>>;

    CodecPtr open_decoder(int index, bool hardware);
    void configure_hardware(const AVCodec *codec, AVCodecContext *context);

    FormatPtr format_;
    AVPixelFormat hardware_format_ = AV_PIX_FMT_NONE;
    CodecPtr video_codec_;
    CodecPtr audio_codec_;
    int video_stream_ = -1;
    int audio_stream_ = -1;
    double start_time_ = 0;
    double duration_ = 0;
    bool seekable_ = false;
    bool live_ = false;
};

} // namespace imvideo
