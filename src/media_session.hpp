#pragma once

#include <imvideo/source.hpp>

#include "ffmpeg_raii.hpp"

#include <memory>
#include <string>

extern "C" {
#include <libavutil/pixfmt.h>
}

struct AVCodec;
struct AVCodecContext;
struct AVCodecParameters;
struct AVFormatContext;
struct AVStream;

namespace imvideo {

// Owns an open FFmpeg input, its video/audio decoders, hardware-transfer
// scratch frame, and container timeline metadata. Not thread-safe; Player
// coordinates control-thread open/close and worker-thread reads.
class MediaSession {
public:
    MediaSession();
    ~MediaSession();

    MediaSession(const MediaSession&) = delete;
    MediaSession& operator=(const MediaSession&) = delete;

    bool open_input(const Source& source, int (*interrupt_cb)(void*), void* opaque, std::string& error);
    bool probe_streams(std::string& error);
    bool open_video(std::string& error);
    bool open_audio(bool fail_on_error, std::string& error);
    void close_audio() noexcept;
    void configure_timeline(SourceMode mode) noexcept;
    void close() noexcept;

    int read_frame(AVPacket* packet);
    bool seek(double relative_seconds);
    AVFrame* transfer_if_hardware(AVFrame* decoded);
    void release_software_frame() noexcept;

    [[nodiscard]] double frame_seconds(const AVFrame* frame, int stream_index) const noexcept;
    [[nodiscard]] double relative_seconds(double absolute) const noexcept;
    [[nodiscard]] static std::string error_string(int code);

    [[nodiscard]] AVCodecContext* video_codec() const noexcept { return video_codec_.get(); }
    [[nodiscard]] AVCodecContext* audio_codec() const noexcept { return audio_codec_.get(); }
    [[nodiscard]] int video_stream() const noexcept { return video_stream_; }
    [[nodiscard]] int audio_stream() const noexcept { return audio_stream_; }
    [[nodiscard]] const AVStream* video_av_stream() const noexcept;
    [[nodiscard]] double start_time() const noexcept { return start_time_; }
    [[nodiscard]] double duration() const noexcept { return duration_; }
    [[nodiscard]] bool seekable() const noexcept { return seekable_; }
    [[nodiscard]] bool live() const noexcept { return live_; }

private:
    struct FormatDeleter {
        void operator()(AVFormatContext* format) const noexcept;
    };
    struct CodecDeleter {
        void operator()(AVCodecContext* codec) const noexcept;
    };
    using FormatPtr = std::unique_ptr<AVFormatContext, FormatDeleter>;
    using CodecPtr = std::unique_ptr<AVCodecContext, CodecDeleter>;

    CodecPtr open_codec_context(const AVCodec* codec, const AVCodecParameters* parameters, bool hardware,
                                std::string& error);
    bool open_decoder(int stream_index, CodecPtr& out, bool hardware, std::string& error);
    void configure_hardware(const AVCodec* codec, AVCodecContext* context);

    FormatPtr format_;
    CodecPtr video_codec_;
    CodecPtr audio_codec_;
    int video_stream_ = -1;
    int audio_stream_ = -1;
    AVPixelFormat hardware_format_ = AV_PIX_FMT_NONE;
    AvFramePtr software_frame_;
    double start_time_ = 0.0;
    double duration_ = 0.0;
    bool seekable_ = false;
    bool live_ = false;
};

} // namespace imvideo
