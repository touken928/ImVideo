#include "playback/audio_buffer.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <vector>

using Catch::Matchers::WithinAbs;

TEST_CASE("AudioBuffer writes, scales volume, and zero-fills tail", "[audio][buffer]") {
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
    REQUIRE_THAT(out[0], WithinAbs(0.5F, 1e-6));
    REQUIRE_THAT(out[1], WithinAbs(-0.5F, 1e-6));
    REQUIRE_THAT(out[2], WithinAbs(0.25F, 1e-6));
    REQUIRE_THAT(out[3], WithinAbs(-0.25F, 1e-6));
    for (std::size_t i = 4; i < out.size(); ++i)
        REQUIRE(out[i] == 0.0F);
}

TEST_CASE("AudioBuffer outputs silence while paused without advancing read position", "[audio][buffer]") {
    imvideo::AudioBuffer buffer;
    buffer.allocate();
    buffer.set_playing(false);

    const std::vector<float> input = {0.25F, 0.75F};
    REQUIRE(buffer.write(input.data(), 1) == 1);

    std::vector<float> out(4, 1.0F);
    REQUIRE(buffer.read(out.data(), 2) == 0);
    REQUIRE(buffer.consumed_frames() == 0);
    for (const float sample : out)
        REQUIRE(sample == 0.0F);

    buffer.set_playing(true);
    REQUIRE(buffer.read(out.data(), 2) == 1);
    REQUIRE(buffer.consumed_frames() == 1);
    REQUIRE_THAT(out[0], WithinAbs(0.25F, 1e-6));
    REQUIRE_THAT(out[1], WithinAbs(0.75F, 1e-6));
}

TEST_CASE("AudioBuffer flush discards stale samples and resets counters", "[audio][buffer]") {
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
    REQUIRE_THAT(out[0], WithinAbs(0.2F, 1e-6));
    REQUIRE_THAT(out[1], WithinAbs(0.4F, 1e-6));
    REQUIRE_THAT(out[2], WithinAbs(0.6F, 1e-6));
    REQUIRE_THAT(out[3], WithinAbs(0.8F, 1e-6));
}

TEST_CASE("AudioBuffer wraps cleanly around capacity boundaries", "[audio][buffer]") {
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
    REQUIRE(out == wrap);
}
