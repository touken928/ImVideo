#include "helpers.hpp"

#include <imvideo.hpp>

#include <doctest/doctest.h>

#include <chrono>

using imvideo::test::fixture;
using imvideo::test::wait_until;

TEST_SUITE("player/playback") {

    TEST_CASE("reaches the end of a finite clip") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        REQUIRE(player.snapshot().duration.has_value());
        CHECK(*player.snapshot().duration > 1.8);
        CHECK(*player.snapshot().duration < 2.2);

        player.play();
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }, std::chrono::seconds(5)));
        const auto status = player.snapshot();
        CAPTURE(status.position);
        CAPTURE(*status.duration);
        // The last frame PTS is one frame before the container duration.
        CHECK(status.position + 0.12 >= *status.duration);
    }

    TEST_CASE("seek presents the requested media time") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        REQUIRE(player.snapshot().seekable);
        REQUIRE(player.seek(1.0));

        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(player.snapshot().position >= 0.8);
        CHECK(player.snapshot().position < 1.6);
    }

    TEST_CASE("changing speed at a seeked position while paused is retained on resume") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        REQUIRE(player.seek(1.0));
        CHECK(player.snapshot().state == imvideo::State::Paused);
        CHECK(player.snapshot().position == 1.0);

        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(player.snapshot().position >= 0.8);
        CHECK(player.snapshot().position < 1.6);

        player.pause();
        CHECK(player.snapshot().state == imvideo::State::Paused);
        const auto paused_frame = player.snapshot().frame;
        REQUIRE(paused_frame);
        const double paused_time = paused_frame.timestamp();
        const double paused_position = player.snapshot().position;
        REQUIRE(player.snapshot().seekable);
        REQUIRE(player.set_speed(2.0));
        CHECK(player.snapshot().speed == 2.0);

        player.play();
        CHECK(player.snapshot().state == imvideo::State::Playing);
        CHECK(player.snapshot().speed == 2.0);
        const bool advanced = wait_until(
            [&] {
                const auto frame = player.snapshot().frame;
                return frame && frame.timestamp() > paused_time && player.snapshot().position > paused_position;
            },
            std::chrono::seconds(1));
        CAPTURE(paused_time);
        CAPTURE(paused_position);
        CHECK(advanced);
        player.close();
    }

    TEST_CASE("position is relative to a non-zero input start time") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("offset.ts")));
        REQUIRE(player.snapshot().duration.has_value());
        CHECK(*player.snapshot().duration > 1.5);
        CHECK(*player.snapshot().duration < 2.5);
        CHECK_FALSE(player.snapshot().live);

        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(player.snapshot().position >= 0.0);
        CHECK(player.snapshot().position < 0.5);
    }

    TEST_CASE("looping clip restarts instead of ending") {
        imvideo::Player player;
        player.set_loop(true);
        REQUIRE(player.open(fixture("clip.mkv")));
        player.play();

        bool saw_late_position = false;
        REQUIRE(wait_until(
            [&] {
                const auto status = player.snapshot();
                if (status.position > 1.5) saw_late_position = true;
                return saw_late_position && status.position < 0.4 && status.state == imvideo::State::Playing;
            },
            std::chrono::seconds(6)));
    }

    TEST_CASE("seeking after EOF preserves the new position on play") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        player.play();
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }, std::chrono::seconds(5)));
        REQUIRE(player.seek(1.0));
        CHECK(player.snapshot().state == imvideo::State::Paused);
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(player.snapshot().position >= 1.0);
    }

    TEST_CASE("anamorphic video uses display dimensions") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("wide.mkv")));
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(player.snapshot().frame.width() == 320);
        CHECK(player.snapshot().frame.height() == 120);
    }

    TEST_CASE("rotated video uses display dimensions") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("rotated.mkv")));
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(player.snapshot().frame.width() == 120);
        CHECK(player.snapshot().frame.height() == 160);
    }

} // TEST_SUITE
