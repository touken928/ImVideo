#include "playback/clock.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

using namespace std::chrono_literals;
using Catch::Matchers::WithinAbs;

TEST_CASE("The media clock bridges missing PCM but respects a stalled sink", "[clock]") {
    imvideo::PlaybackClock clock;
    const imvideo::PlaybackClock::Time start{};
    clock.reset(1, 2, start);
    REQUIRE_THAT(clock.position(start + 500ms, 0, 0), WithinAbs(2, 1e-9));
    clock.align_audio(2, 0);
    REQUIRE_THAT(clock.position(start + 1s, 0, 0.5), WithinAbs(2.08, 1e-9));
    REQUIRE_THAT(clock.position(start + 2s, 0, 0.5), WithinAbs(2.08, 1e-9));
    REQUIRE_THAT(clock.position(start + 2500ms, 0.5, 0.5), WithinAbs(3.08, 1e-9));
    clock.align_audio(4, 0.5);
    REQUIRE_THAT(clock.audio_time(0.75), WithinAbs(4.5, 1e-9));
}

TEST_CASE("Seeking and resuming reset elapsed time at the selected rate", "[clock]") {
    imvideo::PlaybackClock clock;
    const imvideo::PlaybackClock::Time start{};
    clock.reset(15, 0.25, start);
    REQUIRE_THAT(clock.position(start + 2s, 0, 0), WithinAbs(15.5, 1e-9));
    clock.anchor(15.5, start + 10s);
    REQUIRE_THAT(clock.position(start + 11s, 0, 0), WithinAbs(15.75, 1e-9));
    clock.reset(0, 4, start + 12s);
    REQUIRE_THAT(clock.position(start + 13s, 0, 0), WithinAbs(4, 1e-9));
}
