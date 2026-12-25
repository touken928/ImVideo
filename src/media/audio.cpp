#include "audio.hpp"

#include <charconv>
#include <cstdio>
#include <limits>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/mathematics.h>
}

namespace imvideo {

bool AudioPipeline::open(AVCodecContext *codec, AudioBuffer &buffer, int sample_rate, double rate) {
    close();
    if (!codec || sample_rate <= 0) return false;
    codec_ = codec;
    output_rate_ = static_cast<std::uint32_t>(sample_rate);
    if (!configure_filter(rate)) {
        close();
        return false;
    }
    buffer.allocate();
    buffer.flush();
    buffer_ = &buffer;
    return true;
}

void AudioPipeline::close() noexcept {
    if (buffer_) buffer_->flush();
    reset_resampler();
    graph_.reset();
    source_ = nullptr;
    sink_filter_ = nullptr;
    filtered_.reset();
    output_rate_ = 0;
    buffer_ = nullptr;
    codec_ = nullptr;
}

bool AudioPipeline::reset_tempo(double rate) {
    if (!configure_filter(rate)) return false;
    reset_resampler();
    if (buffer_) buffer_->flush();
    return true;
}

bool AudioPipeline::consume(AVFrame *decoded) {
    if (!buffer_ || !decoded) return false;
    if (!source_) return write_frame(decoded);
    if (av_buffersrc_add_frame_flags(source_, decoded, AV_BUFFERSRC_FLAG_KEEP_REF) < 0) return false;
    return receive_filtered();
}

bool AudioPipeline::receive_filtered() {
    for (;;) {
        const int result = av_buffersink_get_frame(sink_filter_, filtered_.get());
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
        if (result < 0) return false;
        const bool ok = write_frame(filtered_.get());
        av_frame_unref(filtered_.get());
        if (!ok) return false;
    }
}

bool AudioPipeline::drain() {
    if (!buffer_) return true;
    if (source_) {
        const int sent = av_buffersrc_add_frame_flags(source_, nullptr, 0);
        if (sent < 0 && sent != AVERROR_EOF) return false;
        if (!receive_filtered()) return false;
    }
    if (resampler_) {
        constexpr int chunk = 4096;
        samples_.resize(chunk * output_channels_);
        for (;;) {
            auto *destination = reinterpret_cast<std::uint8_t *>(samples_.data());
            const int produced = swr_convert(resampler_.get(), &destination, chunk, nullptr, 0);
            if (produced < 0) return false;
            if (produced == 0) break;
            buffer_->write(samples_.data(), static_cast<std::size_t>(produced));
        }
    }
    return true;
}

bool AudioPipeline::configure_filter(double rate) {
    graph_.reset();
    source_ = nullptr;
    sink_filter_ = nullptr;
    if (!codec_) return false;

    // Bypass the filter graph at normal speed.
    if (rate == 1.0) return true;
    if (!filtered_) filtered_ = make_av_frame();
    if (!filtered_) return false;

    AvPtr<AVFilterGraph, avfilter_graph_free> graph{avfilter_graph_alloc()};
    if (!graph) return false;

    char layout[256]{};
    if (av_channel_layout_describe(&codec_->ch_layout, layout, sizeof(layout)) < 0) return false;
    const char *sample_format = av_get_sample_fmt_name(codec_->sample_fmt);
    if (!sample_format) return false;

    char arguments[512]{};
    std::snprintf(arguments, sizeof(arguments), "time_base=1/%d:sample_rate=%d:sample_fmt=%s:channel_layout=%s",
                  codec_->sample_rate, codec_->sample_rate, sample_format, layout);

    const AVFilter *source_filter = avfilter_get_by_name("abuffer");
    const AVFilter *sink_filter = avfilter_get_by_name("abuffersink");
    AVFilterContext *source = nullptr;
    AVFilterContext *sink = nullptr;
    if (!source_filter || !sink_filter ||
        avfilter_graph_create_filter(&source, source_filter, "audio_source", arguments, nullptr, graph.get()) < 0)
        return false;

    AVFilterContext *previous = source;
    double remaining = rate;
    int index = 0;
    while (remaining < 0.5 || remaining > 2.0) {
        const double stage = remaining < 0.5 ? 0.5 : 2.0;
        remaining /= stage;
        if (!append_atempo(graph.get(), previous, stage, index++)) return false;
    }
    if (remaining != 1.0 && !append_atempo(graph.get(), previous, remaining, index)) return false;

    if (avfilter_graph_create_filter(&sink, sink_filter, "audio_sink", nullptr, nullptr, graph.get()) < 0 ||
        avfilter_link(previous, 0, sink, 0) < 0 || avfilter_graph_config(graph.get(), nullptr) < 0)
        return false;

    graph_ = std::move(graph);
    source_ = source;
    sink_filter_ = sink;
    return true;
}

bool AudioPipeline::append_atempo(AVFilterGraph *graph, AVFilterContext *&previous, double rate, int index) {
    const AVFilter *atempo = avfilter_get_by_name("atempo");
    if (!atempo) return false;
    char name[32]{};
    std::snprintf(name, sizeof(name), "atempo_%d", index);
    char value[48] = "tempo=";
    const auto formatted = std::to_chars(value + 6, value + sizeof(value) - 1, rate, std::chars_format::general, 6);
    if (formatted.ec != std::errc{}) return false;
    *formatted.ptr = '\0';
    AVFilterContext *filter = nullptr;
    if (avfilter_graph_create_filter(&filter, atempo, name, value, nullptr, graph) < 0 ||
        avfilter_link(previous, 0, filter, 0) < 0)
        return false;
    previous = filter;
    return true;
}

void AudioPipeline::reset_resampler() noexcept {
    resampler_.reset();
    resampler_input_layout_.reset();
    resampler_input_format_ = AV_SAMPLE_FMT_NONE;
    resampler_input_rate_ = 0;
}

bool AudioPipeline::configure_resampler(const AVFrame *frame) {
    const auto input_format = static_cast<AVSampleFormat>(frame->format);
    const int input_rate = frame->sample_rate > 0 ? frame->sample_rate : codec_->sample_rate;
    if (input_format == AV_SAMPLE_FMT_NONE || input_rate <= 0 || frame->ch_layout.nb_channels <= 0) return false;
    if (resampler_ && resampler_input_format_ == input_format && resampler_input_rate_ == input_rate &&
        resampler_input_layout_.equals(frame->ch_layout))
        return true;

    reset_resampler();
    SwrContext *raw = nullptr;
    AVChannelLayout output_layout = AV_CHANNEL_LAYOUT_STEREO;
    if (swr_alloc_set_opts2(&raw, &output_layout, AV_SAMPLE_FMT_FLT, static_cast<int>(output_rate_), &frame->ch_layout,
                            input_format, input_rate, 0, nullptr) < 0 ||
        !raw) {
        swr_free(&raw);
        return false;
    }
    resampler_.reset(raw);
    if (swr_init(resampler_.get()) < 0 || !resampler_input_layout_.copy_from(frame->ch_layout)) {
        reset_resampler();
        return false;
    }
    resampler_input_format_ = input_format;
    resampler_input_rate_ = input_rate;
    return true;
}

bool AudioPipeline::write_frame(const AVFrame *frame) {
    if (!frame || !buffer_ || frame->nb_samples < 0) return false;
    const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    if (frame->format == AV_SAMPLE_FMT_FLT && frame->sample_rate == static_cast<int>(output_rate_) &&
        av_channel_layout_compare(&frame->ch_layout, &stereo) == 0 && !resampler_) {
        buffer_->write(reinterpret_cast<const float *>(frame->data[0]), static_cast<std::size_t>(frame->nb_samples));
        return true;
    }
    if (!configure_resampler(frame)) return false;
    const auto delay = swr_get_delay(resampler_.get(), resampler_input_rate_);
    const auto required = av_rescale_rnd(delay + frame->nb_samples, output_rate_, resampler_input_rate_, AV_ROUND_UP);
    if (required < 0 || required > std::numeric_limits<int>::max()) return false;
    if (required == 0) return true;

    const int capacity = static_cast<int>(required);
    samples_.resize(static_cast<std::size_t>(capacity) * output_channels_);
    std::uint8_t *output[] = {reinterpret_cast<std::uint8_t *>(samples_.data())};
    const int produced = swr_convert(resampler_.get(), output, capacity,
                                     const_cast<const std::uint8_t **>(frame->extended_data), frame->nb_samples);
    if (produced > 0) buffer_->write(samples_.data(), static_cast<std::size_t>(produced));
    return produced >= 0;
}

} // namespace imvideo
