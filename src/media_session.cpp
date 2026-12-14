#include "media_session.hpp"

#include "display_converter.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

namespace imvideo {
namespace {

constexpr auto hardware_candidates() noexcept {
#if defined(__EMSCRIPTEN__)
    return std::array<AVHWDeviceType, 0>{};
#elif defined(_WIN32)
    return std::array{AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2};
#elif defined(__APPLE__)
    return std::array{AV_HWDEVICE_TYPE_VIDEOTOOLBOX};
#else
    return std::array{AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_CUDA};
#endif
}

AVPixelFormat choose_hardware_format(AVCodecContext* context, const AVPixelFormat* formats) {
    const auto* preferred = static_cast<const AVPixelFormat*>(context->opaque);
    if (!preferred) return formats[0];
    for (const auto* current = formats; *current != AV_PIX_FMT_NONE; ++current) {
        if (*current == *preferred) return *current;
    }
    return formats[0];
}

} // namespace

void MediaSession::FormatDeleter::operator()(AVFormatContext* format) const noexcept { avformat_close_input(&format); }
void MediaSession::CodecDeleter::operator()(AVCodecContext* codec) const noexcept { avcodec_free_context(&codec); }

MediaSession::MediaSession() = default;
MediaSession::~MediaSession() = default;

std::string MediaSession::error_string(int code) {
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buffer, sizeof(buffer));
    return buffer;
}

bool MediaSession::open_input(const Source& source, int (*interrupt_cb)(void*), void* opaque, std::string& error) {
    AVFormatContext* raw_format = avformat_alloc_context();
    if (!raw_format) {
        error = "cannot allocate input context";
        return false;
    }
    raw_format->interrupt_callback.callback = interrupt_cb;
    raw_format->interrupt_callback.opaque = opaque;
    AVDictionary* dictionary = nullptr;
    if (source.mode() == SourceMode::Rtsp) av_dict_set(&dictionary, "rtsp_transport", "tcp", 0);
    const int result = avformat_open_input(&raw_format, source.uri().c_str(), nullptr, &dictionary);
    av_dict_free(&dictionary);
    format_.reset(raw_format);
    if (result < 0) {
        error = "cannot open input: " + error_string(result);
        return false;
    }
    return true;
}

bool MediaSession::probe_streams(std::string& error) {
    const int result = avformat_find_stream_info(format_.get(), nullptr);
    if (result < 0) {
        error = "cannot read stream information: " + error_string(result);
        return false;
    }
    return true;
}

bool MediaSession::open_video(std::string& error) {
    video_stream_ = av_find_best_stream(format_.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_stream_ < 0) {
        error = "input has no decodable video stream";
        return false;
    }
    return open_decoder(video_stream_, video_codec_, true, error);
}

bool MediaSession::open_audio(bool fail_on_error, std::string& error) {
    audio_stream_ = av_find_best_stream(format_.get(), AVMEDIA_TYPE_AUDIO, -1, video_stream_, nullptr, 0);
    if (audio_stream_ < 0) {
        if (audio_stream_ != AVERROR_STREAM_NOT_FOUND && fail_on_error) {
            error = "cannot select audio stream: " + error_string(audio_stream_);
            return false;
        }
        audio_stream_ = -1;
        return true;
    }
    if (!open_decoder(audio_stream_, audio_codec_, false, error)) {
        if (fail_on_error) return false;
        close_audio();
    }
    return true;
}

void MediaSession::close_audio() noexcept {
    audio_codec_.reset();
    audio_stream_ = -1;
}

void MediaSession::configure_timeline(SourceMode mode) noexcept {
    start_time_ = 0.0;
    if (format_->start_time != AV_NOPTS_VALUE)
        start_time_ = static_cast<double>(format_->start_time) / AV_TIME_BASE;
    else if (const AVStream* stream = format_->streams[video_stream_]; stream->start_time != AV_NOPTS_VALUE)
        start_time_ = stream->start_time * av_q2d(stream->time_base);
    duration_ = format_->duration != AV_NOPTS_VALUE ? static_cast<double>(format_->duration) / AV_TIME_BASE : 0.0;
    live_ = mode == SourceMode::Rtsp || (mode == SourceMode::Url && duration_ <= 0.0);
    seekable_ = !live_ && (format_->pb == nullptr || (format_->pb->seekable & AVIO_SEEKABLE_NORMAL) != 0);
}

void MediaSession::close() noexcept {
    audio_codec_.reset();
    video_codec_.reset();
    format_.reset();
    video_stream_ = audio_stream_ = -1;
    hardware_format_ = AV_PIX_FMT_NONE;
    software_frame_.reset();
    start_time_ = duration_ = 0.0;
    seekable_ = live_ = false;
}

int MediaSession::read_frame(AVPacket* packet) { return av_read_frame(format_.get(), packet); }

bool MediaSession::seek(double relative_seconds) {
    const double absolute = start_time_ + relative_seconds;
    const auto timestamp = static_cast<std::int64_t>(std::llround(absolute * AV_TIME_BASE));
    if (!format_ || av_seek_frame(format_.get(), -1, timestamp, AVSEEK_FLAG_BACKWARD) < 0) return false;
    if (video_codec_) avcodec_flush_buffers(video_codec_.get());
    if (audio_codec_) avcodec_flush_buffers(audio_codec_.get());
    return true;
}

AVFrame* MediaSession::transfer_if_hardware(AVFrame* decoded) {
    const auto pixel_format = static_cast<AVPixelFormat>(decoded->format);
    const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(pixel_format);
    if (!descriptor || (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0) return decoded;
    if (!software_frame_) software_frame_ = make_av_frame();
    if (!software_frame_) return nullptr;
    av_frame_unref(software_frame_.get());
    if (av_hwframe_transfer_data(software_frame_.get(), decoded, 0) < 0 ||
        av_frame_copy_props(software_frame_.get(), decoded) < 0)
        return nullptr;
    return software_frame_.get();
}

void MediaSession::release_software_frame() noexcept {
    if (software_frame_) av_frame_unref(software_frame_.get());
}

const AVStream* MediaSession::video_av_stream() const noexcept {
    return format_ && video_stream_ >= 0 ? format_->streams[video_stream_] : nullptr;
}

double MediaSession::frame_seconds(const AVFrame* frame, int stream_index) const noexcept {
    if (!format_ || stream_index < 0 || frame->best_effort_timestamp == AV_NOPTS_VALUE) return 0.0;
    return frame->best_effort_timestamp * av_q2d(format_->streams[stream_index]->time_base);
}

double MediaSession::relative_seconds(double absolute) const noexcept {
    const double relative = absolute - start_time_;
    if (relative < 0.0 && relative > -0.05) return 0.0;
    return std::max(0.0, relative);
}

MediaSession::CodecPtr MediaSession::open_codec_context(const AVCodec* codec, const AVCodecParameters* parameters,
                                                        bool hardware, std::string& error) {
    CodecPtr context{avcodec_alloc_context3(codec)};
    if (!context) {
        error = "cannot allocate decoder";
        return {};
    }
    int result = avcodec_parameters_to_context(context.get(), parameters);
    if (result < 0) {
        error = "cannot configure decoder: " + error_string(result);
        return {};
    }
    if (hardware) configure_hardware(codec, context.get());
#if defined(__EMSCRIPTEN__)
    context->thread_count = 1;
    context->max_pixels = maximum_web_pixels;
    if (static_cast<std::int64_t>(context->width) * context->height > maximum_web_pixels) {
        error = "video exceeds the browser build's 2073600-pixel limit";
        return {};
    }
#endif
    result = avcodec_open2(context.get(), codec, nullptr);
    if (result < 0) {
        error = "cannot open decoder: " + error_string(result);
        return {};
    }
    return context;
}

bool MediaSession::open_decoder(int stream_index, CodecPtr& out, bool hardware, std::string& error) {
    const AVCodecParameters* parameters = format_->streams[stream_index]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(parameters->codec_id);
    if (!codec) {
        error = "decoder is unavailable";
        return false;
    }
    out = open_codec_context(codec, parameters, hardware, error);
    if (!out && hardware && hardware_format_ != AV_PIX_FMT_NONE) {
        hardware_format_ = AV_PIX_FMT_NONE;
        out = open_codec_context(codec, parameters, false, error);
    }
    return static_cast<bool>(out);
}

void MediaSession::configure_hardware(const AVCodec* codec, AVCodecContext* context) {
    hardware_format_ = AV_PIX_FMT_NONE;
    for (const auto type : hardware_candidates()) {
        for (int i = 0;; ++i) {
            const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
            if (!config) break;
            if (config->device_type != type || !(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) continue;
            AVBufferRef* device = nullptr;
            if (av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0) < 0) continue;
            hardware_format_ = config->pix_fmt;
            context->opaque = &hardware_format_;
            context->get_format = choose_hardware_format;
            context->hw_device_ctx = device;
            return;
        }
    }
}

} // namespace imvideo
