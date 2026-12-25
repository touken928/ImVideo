#include "playback/audio_buffer.hpp"

#include <doctest/doctest.h>

#include <vector>

TEST_SUITE("internal/audio_buffer") {

    TEST_CASE("writes, scales volume, and zero-fills tail") {
        imvideo::AudioBuffer buffer;
        buffer.allocate();
        buffer.set_playing(true);
        buffer.set_volume(0.5F);

        const std::vector<float> input = {1.0F, -1.0F, 0.5F, -0.5F};
        REQUIRE(buffer.write(input.data(), 2) == 2);
        REQUIRE(buffer.written_frames() == 2);
        REQUIRE(buffer.consumed_frames() == 0);

        std::vector<float> out(8, 9.0F);
        REQUIRE(buffer.read(out.data(), 4) == 2);
        REQUIRE(buffer.consumed_frames() == 2);
        CHECK(out[0] == doctest::Approx(0.5F).epsilon(1e-6));
        CHECK(out[1] == doctest::Approx(-0.5F).epsilon(1e-6));
        CHECK(out[2] == doctest::Approx(0.25F).epsilon(1e-6));
        CHECK(out[3] == doctest::Approx(-0.25F).epsilon(1e-6));
        for (std::size_t i = 4; i < out.size(); ++i)
            CHECK(out[i] == 0.0F);
    }

    TEST_CASE("outputs silence while paused without advancing read position") {
        imvideo::AudioBuffer buffer;
        buffer.allocate();
        buffer.set_playing(false);

        const std::vector<float> input = {0.25F, 0.75F};
        REQUIRE(buffer.write(input.data(), 1) == 1);

        std::vector<float> out(4, 1.0F);
        REQUIRE(buffer.read(out.data(), 2) == 0);
        REQUIRE(buffer.consumed_frames() == 0);
        for (const float sample : out)
            CHECK(sample == 0.0F);

        buffer.set_playing(true);
        REQUIRE(buffer.read(out.data(), 2) == 1);
        REQUIRE(buffer.consumed_frames() == 1);
        CHECK(out[0] == doctest::Approx(0.25F).epsilon(1e-6));
        CHECK(out[1] == doctest::Approx(0.75F).epsilon(1e-6));
    }

    TEST_CASE("flush discards stale samples and resets counters") {
        imvideo::AudioBuffer buffer;
        buffer.allocate();
        buffer.set_playing(true);

        const std::vector<float> old_samples(20, 1.0F);
        REQUIRE(buffer.write(old_samples.data(), 10) == 10);

        std::vector<float> out(8, 0.0F);
        REQUIRE(buffer.read(out.data(), 4) == 4);
        REQUIRE(buffer.consumed_frames() == 4);

        buffer.flush();
        REQUIRE(buffer.written_frames() == 0);
        REQUIRE(buffer.consumed_frames() == 0);

        const std::vector<float> new_samples = {0.2F, 0.4F, 0.6F, 0.8F};
        REQUIRE(buffer.write(new_samples.data(), 2) == 2);
        REQUIRE(buffer.written_frames() == 2);

        REQUIRE(buffer.read(out.data(), 4) == 2);
        REQUIRE(buffer.consumed_frames() == 2);
        CHECK(out[0] == doctest::Approx(0.2F).epsilon(1e-6));
        CHECK(out[1] == doctest::Approx(0.4F).epsilon(1e-6));
        CHECK(out[2] == doctest::Approx(0.6F).epsilon(1e-6));
        CHECK(out[3] == doctest::Approx(0.8F).epsilon(1e-6));
    }

    TEST_CASE("wraps cleanly around capacity boundaries") {
        imvideo::AudioBuffer buffer;
        buffer.allocate();
        buffer.set_playing(true);

        const std::size_t chunk = imvideo::AudioBuffer::capacity - 16;
        std::vector<float> fill(chunk * 2, 0.5F);
        REQUIRE(buffer.write(fill.data(), chunk) == chunk);

        std::vector<float> drain(chunk * 2, 0.0F);
        REQUIRE(buffer.read(drain.data(), chunk) == chunk);

        std::vector<float> wrap(64 * 2);
        for (std::size_t i = 0; i < wrap.size(); ++i)
            wrap[i] = static_cast<float>(i);
        REQUIRE(buffer.write(wrap.data(), 64) == 64);

        std::vector<float> out(64 * 2, -1.0F);
        REQUIRE(buffer.read(out.data(), 64) == 64);
        CHECK(out == wrap);
    }

} // TEST_SUITE
