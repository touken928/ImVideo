#include "media/audio.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace {

using CodecPtr = std::unique_ptr<AVCodecContext, imvideo::AvDeleter<AVCodecContext, avcodec_free_context>>;

CodecPtr audio_codec() {
    CodecPtr codec{avcodec_alloc_context3(nullptr)};
    REQUIRE(codec);
    codec->sample_rate = 48000;
    codec->sample_fmt = AV_SAMPLE_FMT_FLT;
    codec->ch_layout = AV_CHANNEL_LAYOUT_STEREO;
    return codec;
}

imvideo::AvFramePtr audio_frame(AVSampleFormat format, int rate, int samples) {
    auto frame = imvideo::make_av_frame();
    REQUIRE(frame);
    frame->format = format;
    frame->sample_rate = rate;
    frame->nb_samples = samples;
    frame->ch_layout = AV_CHANNEL_LAYOUT_STEREO;
    REQUIRE(av_frame_get_buffer(frame.get(), 0) == 0);
    return frame;
}

std::vector<float> drain_buffer(imvideo::AudioBuffer &buffer) {
    buffer.set_playing(true);
    std::vector<float> all;
    std::vector<float> chunk(4096 * 2);
    for (;;) {
        const std::size_t read = buffer.read(chunk.data(), 4096);
        if (read == 0) break;
        all.insert(all.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(read * 2));
    }
    return all;
}

} // namespace

TEST_CASE("Normal-rate audio preserves packed and planar stereo samples", "[audio][conversion]") {
    const auto format = GENERATE(AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_FLTP);
    auto codec = audio_codec();
    imvideo::AudioBuffer buffer;
    imvideo::AudioPipeline pipeline;
    REQUIRE(pipeline.open(codec.get(), buffer, 48000, 1.0));
    auto frame = audio_frame(format, 48000, 1024);
    std::vector<float> expected;
    for (int index = 0; index < frame->nb_samples; ++index) {
        for (int channel = 0; channel < 2; ++channel) {
            const float sample = static_cast<float>(std::sin(index * 0.01 + channel));
            expected.push_back(sample);
            const int plane = format == AV_SAMPLE_FMT_FLTP ? channel : 0;
            const int offset = format == AV_SAMPLE_FMT_FLTP ? index : index * 2 + channel;
            reinterpret_cast<float *>(frame->data[plane])[offset] = sample;
        }
    }
    REQUIRE(pipeline.consume(frame.get()));
    REQUIRE(pipeline.drain());
    REQUIRE_THAT(pipeline.written_seconds(), Catch::Matchers::WithinAbs(1024.0 / 48000, 1e-12));
    REQUIRE(drain_buffer(buffer) == expected);
    REQUIRE_THAT(pipeline.consumed_seconds(), Catch::Matchers::WithinAbs(1024.0 / 48000, 1e-12));
}

TEST_CASE("Normal-rate audio resamples to target rate and drains tails", "[audio][drain]") {
    auto codec = audio_codec();
    imvideo::AudioBuffer buffer;
    imvideo::AudioPipeline pipeline;
    REQUIRE(pipeline.open(codec.get(), buffer, 48000, 1.0));
    auto frame = audio_frame(AV_SAMPLE_FMT_FLT, 44100, 4410);
    auto *samples = reinterpret_cast<float *>(frame->data[0]);
    for (int index = 0; index < frame->nb_samples * 2; ++index)
        samples[index] = 0.25F;
    REQUIRE(pipeline.consume(frame.get()));
    const auto before_drain = buffer.written_frames();
    REQUIRE(pipeline.drain());
    REQUIRE(buffer.written_frames() > before_drain);
    REQUIRE(buffer.written_frames() == 4800);
    REQUIRE_THAT(pipeline.written_seconds(), Catch::Matchers::WithinAbs(0.1, 1e-12));
    REQUIRE(drain_buffer(buffer).size() == 4800 * 2);
}

TEST_CASE("Buffer accounting tracks only frames accepted when full", "[audio][drain]") {
    auto codec = audio_codec();
    imvideo::AudioBuffer buffer;
    imvideo::AudioPipeline pipeline;
    REQUIRE(pipeline.open(codec.get(), buffer, 48000, 1.0));
    const std::vector<float> filler((imvideo::AudioBuffer::capacity - 128) * 2, 0.0F);
    REQUIRE(buffer.write(filler.data(), imvideo::AudioBuffer::capacity - 128) == imvideo::AudioBuffer::capacity - 128);

    auto frame = audio_frame(AV_SAMPLE_FMT_FLT, 48000, 1024);
    std::fill_n(reinterpret_cast<float *>(frame->data[0]), 2048, 0.0F);
    REQUIRE(pipeline.consume(frame.get()));
    REQUIRE(pipeline.drain());
    REQUIRE(buffer.written_frames() == imvideo::AudioBuffer::capacity);
    REQUIRE(drain_buffer(buffer).size() == imvideo::AudioBuffer::capacity * 2);
    REQUIRE(pipeline.consumed_seconds() == pipeline.written_seconds());
}
