#include "helpers.hpp"

#include <imvideo.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <thread>

using imvideo::test::drain_audio;
using imvideo::test::fixture;
using imvideo::test::wait_until;

TEST_SUITE("player/audio") {

    TEST_CASE("video-only source does not enable audio") {
        imvideo::Player player;
        REQUIRE(player.set_sample_rate(48000));
        REQUIRE(player.open(fixture("frame.xbm")));
        CHECK_FALSE(player.snapshot().has_audio());
        CHECK(player.snapshot().sample_rate == 0);

        float samples[16];
        std::fill(std::begin(samples), std::end(samples), 1.0F);
        CHECK(player.read_audio(samples, 8) == 0);
        for (const float sample : samples)
            CHECK(sample == 0.0F);

        player.set_volume(0.5F);
        player.pause();
        player.close();
    }

    TEST_CASE("produces audio samples and outputs silence when paused") {
        imvideo::Player player;
        REQUIRE(player.set_sample_rate(48000));
        REQUIRE(player.open(fixture("clip.mkv")));
        CHECK(player.snapshot().has_audio());
        CHECK(player.snapshot().sample_rate == 48000);

        player.play();
        std::size_t frames = 0;
        REQUIRE(wait_until([&] {
            frames += drain_audio(player);
            return frames > 0;
        }));

        player.pause();
        float silence[16];
        std::fill(std::begin(silence), std::end(silence), 1.0F);
        CHECK(player.read_audio(silence, 8) == 0);
        for (const float sample : silence)
            CHECK(sample == 0.0F);
        player.close();
    }

    TEST_CASE("audio filters and queued samples drain before playback ends") {
        imvideo::Player player;
        REQUIRE(player.set_sample_rate(48000));
        REQUIRE(player.open(fixture("clip.mkv")));
        player.play();
        std::size_t total_frames = 0;
        REQUIRE(wait_until([&] {
            total_frames += drain_audio(player);
            return player.snapshot().state == imvideo::State::Ended;
        }));
        CHECK(static_cast<double>(total_frames) / 48000.0 > 1.95);
        CHECK(player.snapshot().error.empty());
    }

    TEST_CASE("audio tempo tails do not stall video near end of input") {
        for (const bool loop : {false, true}) {
            CAPTURE(loop);
            imvideo::Player player;
            REQUIRE(player.set_sample_rate(48000));
            player.set_loop(loop);
            REQUIRE(player.open(fixture("clip.mkv")));
            REQUIRE(player.seek(1.8));
            REQUIRE(player.set_speed(4.0));
            player.play();
            REQUIRE(wait_until([&] {
                drain_audio(player);
                return loop ? player.snapshot().position < 0.6 : player.snapshot().state == imvideo::State::Ended;
            }));
            CHECK(player.snapshot().error.empty());
            player.close();
        }
    }

    TEST_CASE("video does not run ahead of a stalled audio clock") {
        imvideo::Player player;
        REQUIRE(player.set_sample_rate(48000));
        REQUIRE(player.open(fixture("clip.mkv")));
        REQUIRE(player.snapshot().has_audio());
        player.play();

        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        const double position = player.snapshot().position;
        CAPTURE(position);
        CHECK(position < 0.3);
        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);
    }

    TEST_CASE("changing speed flushes queued audio and follows newly consumed samples") {
        for (const double speed : {0.5, 2.0}) {
            CAPTURE(speed);
            imvideo::Player player;
            REQUIRE(player.set_sample_rate(48000));
            REQUIRE(player.open(fixture("clip.mkv")));
            REQUIRE(player.snapshot().has_audio());
            REQUIRE(player.snapshot().seekable);
            player.play();

            // Let the decoder fill its bounded audio lead before changing speed.
            REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const double old_position = player.snapshot().position;

            REQUIRE(player.set_speed(speed));
            CHECK(player.snapshot().speed == speed);

            std::size_t post_speed_frames = 0;
            const bool progressed = wait_until(
                [&] {
                    post_speed_frames += drain_audio(player);
                    return player.snapshot().position > old_position;
                },
                std::chrono::seconds(3));
            CAPTURE(old_position);
            CAPTURE(post_speed_frames);
            CHECK(progressed);
            CHECK(post_speed_frames > 0);
            player.close();
        }
    }

    TEST_CASE("playback crosses a delayed audio start and a gap in audio PTS") {
        for (const auto *name : {"delayed.mkv", "gap.mkv"}) {
            CAPTURE(name);
            imvideo::Player player;
            REQUIRE(player.set_sample_rate(48000));
            REQUIRE(player.open(fixture(name)));
            REQUIRE(player.snapshot().has_audio());
            player.play();
            std::size_t total_frames = 0;
            REQUIRE(wait_until(
                [&] {
                    total_frames += drain_audio(player);
                    return player.snapshot().state == imvideo::State::Ended;
                },
                std::chrono::seconds(4)));
            CHECK(player.snapshot().position > 1.9);
            CHECK(static_cast<double>(total_frames) / 48000.0 > 0.6);
            CHECK(player.snapshot().error.empty());
        }
    }

    TEST_CASE("sample rate can be changed dynamically after opening") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        CHECK_FALSE(player.snapshot().has_audio());
        CHECK(player.snapshot().sample_rate == 0);

        REQUIRE(player.set_sample_rate(48000));
        CHECK(player.snapshot().has_audio());
        CHECK(player.snapshot().sample_rate == 48000);

        player.play();
        std::size_t frames = 0;
        REQUIRE(wait_until([&] {
            frames += drain_audio(player);
            return frames > 0;
        }));

        REQUIRE(player.set_sample_rate(44100));
        CHECK(player.snapshot().sample_rate == 44100);
        std::size_t reconfigured_frames = 0;
        REQUIRE(wait_until([&] {
            reconfigured_frames += drain_audio(player);
            return reconfigured_frames > 0;
        }));

        REQUIRE(player.set_sample_rate(0));
        CHECK_FALSE(player.snapshot().has_audio());
        CHECK(player.snapshot().sample_rate == 0);
        player.close();
    }

} // TEST_SUITE
