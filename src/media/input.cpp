#include "input.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

extern "C" {
#include <libavutil/avstring.h>
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

namespace imvideo {
namespace {

constexpr auto hardware_candidates() noexcept {
#if defined(_WIN32)
    return std::array{AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2};
#elif defined(__APPLE__)
    return std::array{AV_HWDEVICE_TYPE_VIDEOTOOLBOX};
#else
    return std::array{AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_CUDA};
#endif
}

AVPixelFormat choose_hardware_format(AVCodecContext *context, const AVPixelFormat *formats) noexcept {
    const auto *preferred = static_cast<const AVPixelFormat *>(context->opaque);
    AVPixelFormat software = AV_PIX_FMT_NONE;
    for (auto *current = formats; *current != AV_PIX_FMT_NONE; ++current) {
        if (preferred && *current == *preferred) return *current;
        const auto *desc = av_pix_fmt_desc_get(*current);
        if (software == AV_PIX_FMT_NONE && desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) software = *current;
    }
    return software;
}

int interrupt_check(void *flag) noexcept {
    return static_cast<std::atomic<bool> *>(flag)->load(std::memory_order_relaxed) ? 1 : 0;
}

} // namespace

Status MediaInput::open(const std::string &uri, std::atomic<bool> &stop) {
    if (uri.empty()) return Status::fail("source URI is empty");

    const bool rtsp = av_stristart(uri.c_str(), "rtsp://", nullptr) || av_stristart(uri.c_str(), "rtsps://", nullptr);
    const bool http = av_stristart(uri.c_str(), "http://", nullptr) || av_stristart(uri.c_str(), "https://", nullptr);

    AVFormatContext *raw = avformat_alloc_context();
    if (!raw) return Status::oom();
    raw->interrupt_callback = {interrupt_check, &stop};

    AVDictionary *raw_options = nullptr;
    if (rtsp) av_dict_set(&raw_options, "rtsp_transport", "tcp", 0);
    const int open_result = avformat_open_input(&raw, uri.c_str(), nullptr, &raw_options);
    AvPtr<AVDictionary, av_dict_free> options{raw_options};
    format_.reset(raw);
    if (auto err = Status::av(open_result, "cannot open input"); !err) return err;
    if (auto err = Status::av(avformat_find_stream_info(format_.get(), nullptr), "cannot read stream information"); !err)
        return err;

    video_stream_ = av_find_best_stream(format_.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (auto err = Status::av(video_stream_, "input has no decodable video stream"); !err) return err;

    auto video_decoder = open_decoder(video_stream_, true);
    if (!video_decoder) return std::move(video_decoder).status();
    video_codec_ = std::move(*video_decoder);

    if (format_->start_time != AV_NOPTS_VALUE) {
        start_time_ = static_cast<double>(format_->start_time) / AV_TIME_BASE;
    } else if (const auto *stream = video_av_stream(); stream->start_time != AV_NOPTS_VALUE) {
        start_time_ = stream->start_time * av_q2d(stream->time_base);
    }
    if (format_->duration != AV_NOPTS_VALUE) duration_ = static_cast<double>(format_->duration) / AV_TIME_BASE;
    live_ = rtsp || (http && duration_ <= 0);
    seekable_ = !live_ && (!format_->pb || (format_->pb->seekable & AVIO_SEEKABLE_NORMAL));
    return Status::success();
}

Status MediaInput::open_audio() {
    const int index = av_find_best_stream(format_.get(), AVMEDIA_TYPE_AUDIO, -1, video_stream_, nullptr, 0);
    if (index == AVERROR_STREAM_NOT_FOUND) return Status::success();
    if (auto err = Status::av(index, "cannot select audio stream"); !err) return err;

    auto audio_decoder = open_decoder(index, false);
    if (!audio_decoder) return std::move(audio_decoder).status();
    audio_codec_ = std::move(*audio_decoder);
    audio_stream_ = index;
    return Status::success();
}

void MediaInput::disable_audio() noexcept {
    audio_codec_.reset();
    audio_stream_ = -1;
}

bool MediaInput::seek(double seconds) noexcept {
    const auto timestamp = static_cast<std::int64_t>(std::llround((start_time_ + seconds) * AV_TIME_BASE));
    if (!seekable_ || av_seek_frame(format_.get(), -1, timestamp, AVSEEK_FLAG_BACKWARD) < 0) return false;
    avcodec_flush_buffers(video_codec_.get());
    if (audio_codec_) avcodec_flush_buffers(audio_codec_.get());
    return true;
}

double MediaInput::timestamp(const AVFrame &frame, int stream, double fallback) const noexcept {
    if (frame.best_effort_timestamp == AV_NOPTS_VALUE) return fallback;
    const double seconds = frame.best_effort_timestamp * av_q2d(format_->streams[stream]->time_base);
    return std::max(0.0, seconds - start_time_);
}

Result<MediaInput::CodecPtr> MediaInput::open_decoder(int index, bool hardware) {
    const auto *params = format_->streams[index]->codecpar;
    const auto *codec = avcodec_find_decoder(params->codec_id);
    if (!codec) return Status::fail("decoder is unavailable");

    CodecPtr context{avcodec_alloc_context3(codec)};
    if (!context) return Status::oom();
    if (auto err = Status::av(avcodec_parameters_to_context(context.get(), params), "cannot configure decoder"); !err)
        return err;

    if (hardware) {
        hardware_format_ = AV_PIX_FMT_NONE;
        configure_hardware(codec, context.get());
    }
    if (!context->hw_device_ctx) context->thread_count = 0;

    const int result = avcodec_open2(context.get(), codec, nullptr);
    if (result < 0 && hardware && hardware_format_ != AV_PIX_FMT_NONE) {
        hardware_format_ = AV_PIX_FMT_NONE;
        return open_decoder(index, false);
    }
    if (auto err = Status::av(result, "cannot open decoder"); !err) return err;
    return context;
}

void MediaInput::configure_hardware(const AVCodec *codec, AVCodecContext *context) noexcept {
    for (const auto type : hardware_candidates()) {
        for (int i = 0;; ++i) {
            const AVCodecHWConfig *config = avcodec_get_hw_config(codec, i);
            if (!config) break;
            if (config->device_type != type || !(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) continue;
            AVBufferRef *device = nullptr;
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
