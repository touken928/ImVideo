#include "media/audio.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace {

using CodecPtr = imvideo::AvPtr<AVCodecContext, avcodec_free_context>;

CodecPtr make_audio_codec() {
    CodecPtr codec{avcodec_alloc_context3(nullptr)};
    REQUIRE(codec != nullptr);
    codec->sample_rate = 48000;
    codec->sample_fmt = AV_SAMPLE_FMT_FLT;
    codec->ch_layout = AV_CHANNEL_LAYOUT_STEREO;
    return codec;
}

imvideo::AvFramePtr make_audio_frame(AVSampleFormat format, int rate, int samples) {
    auto frame = imvideo::make_av_frame();
    REQUIRE(frame != nullptr);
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

TEST_SUITE("internal/audio_pipeline") {

    TEST_CASE("normal-rate audio preserves packed and planar stereo samples") {
        for (const AVSampleFormat format : {AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_FLTP}) {
            CAPTURE(format);
            auto codec = make_audio_codec();
            imvideo::AudioBuffer buffer;
            imvideo::AudioPipeline pipeline;
            REQUIRE(pipeline.open(codec.get(), buffer, 48000, 1.0));

            auto frame = make_audio_frame(format, 48000, 1024);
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
            CHECK(pipeline.written_seconds() == doctest::Approx(1024.0 / 48000.0).epsilon(1e-12));
            CHECK(drain_buffer(buffer) == expected);
            CHECK(pipeline.consumed_seconds() == doctest::Approx(1024.0 / 48000.0).epsilon(1e-12));
        }
    }

    TEST_CASE("normal-rate audio resamples to target rate and drains tails") {
        auto codec = make_audio_codec();
        imvideo::AudioBuffer buffer;
        imvideo::AudioPipeline pipeline;
        REQUIRE(pipeline.open(codec.get(), buffer, 48000, 1.0));

        auto frame = make_audio_frame(AV_SAMPLE_FMT_FLT, 44100, 4410);
        auto *samples = reinterpret_cast<float *>(frame->data[0]);
        std::fill_n(samples, frame->nb_samples * 2, 0.25F);

        REQUIRE(pipeline.consume(frame.get()));
        const auto before_drain = buffer.written_frames();
        REQUIRE(pipeline.drain());
        CHECK(buffer.written_frames() > before_drain);
        CHECK(buffer.written_frames() == 4800);
        CHECK(pipeline.written_seconds() == doctest::Approx(0.1).epsilon(1e-12));
        CHECK(drain_buffer(buffer).size() == 4800 * 2);
    }

    TEST_CASE("buffer accounting tracks only frames accepted when full") {
        auto codec = make_audio_codec();
        imvideo::AudioBuffer buffer;
        imvideo::AudioPipeline pipeline;
        REQUIRE(pipeline.open(codec.get(), buffer, 48000, 1.0));

        const std::vector<float> filler((imvideo::AudioBuffer::capacity - 128) * 2, 0.0F);
        REQUIRE(buffer.write(filler.data(), imvideo::AudioBuffer::capacity - 128) == imvideo::AudioBuffer::capacity - 128);

        auto frame = make_audio_frame(AV_SAMPLE_FMT_FLT, 48000, 1024);
        std::fill_n(reinterpret_cast<float *>(frame->data[0]), 2048, 0.0F);
        REQUIRE(pipeline.consume(frame.get()));
        REQUIRE(pipeline.drain());
        CHECK(buffer.written_frames() == imvideo::AudioBuffer::capacity);
        CHECK(drain_buffer(buffer).size() == imvideo::AudioBuffer::capacity * 2);
        CHECK(pipeline.consumed_seconds() == pipeline.written_seconds());
    }

} // TEST_SUITE
