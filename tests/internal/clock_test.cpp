#include "playback/clock.hpp"

#include <doctest/doctest.h>

using namespace std::chrono_literals;

TEST_SUITE("internal/clock") {

    TEST_CASE("bridges missing PCM but respects a stalled sink") {
        imvideo::PlaybackClock clock;
        const imvideo::PlaybackClock::Time start{};
        clock.reset(1, 2, start);
        CHECK(clock.position(start + 500ms, 0, 0) == doctest::Approx(2.0).epsilon(1e-9));
        clock.align_audio(2, 0);
        CHECK(clock.position(start + 1s, 0, 0.5) == doctest::Approx(2.08).epsilon(1e-9));
        CHECK(clock.position(start + 2s, 0, 0.5) == doctest::Approx(2.08).epsilon(1e-9));
        CHECK(clock.position(start + 2500ms, 0.5, 0.5) == doctest::Approx(3.08).epsilon(1e-9));
        clock.align_audio(4, 0.5);
        CHECK(clock.audio_time(0.75) == doctest::Approx(4.5).epsilon(1e-9));
    }

    TEST_CASE("seeking and resuming reset elapsed time at the selected rate") {
        imvideo::PlaybackClock clock;
        const imvideo::PlaybackClock::Time start{};
        clock.reset(15, 0.25, start);
        CHECK(clock.position(start + 2s, 0, 0) == doctest::Approx(15.5).epsilon(1e-9));
        clock.anchor(15.5, start + 10s);
        CHECK(clock.position(start + 11s, 0, 0) == doctest::Approx(15.75).epsilon(1e-9));
        clock.reset(0, 4, start + 12s);
        CHECK(clock.position(start + 13s, 0, 0) == doctest::Approx(4.0).epsilon(1e-9));
    }

} // TEST_SUITE
