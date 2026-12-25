#include "helpers.hpp"

#include <imvideo.hpp>

#include <doctest/doctest.h>

#include <limits>
#include <string>
#include <type_traits>
#include <utility>

using imvideo::test::fixture;

TEST_SUITE("player/control") {

    TEST_CASE("default frame is empty and copy-stable") {
        const imvideo::Frame frame;
        const auto copy = frame;

        CHECK_FALSE(frame);
        CHECK_FALSE(copy);
        CHECK(frame == copy);
        CHECK_FALSE(frame != copy);
        CHECK(frame.data() == nullptr);
        CHECK(frame.width() == 0);
        CHECK(frame.height() == 0);
        CHECK(frame.stride() == 0);
        CHECK(frame.size_bytes() == 0);
        CHECK(frame.aspect_ratio() == 0.0F);
        CHECK(frame.timestamp() == 0.0);
    }

    TEST_CASE("new player has idle defaults") {
        imvideo::Player player;
        const auto status = player.snapshot();

        CHECK(status.state == imvideo::State::Idle);
        CHECK(status.position == doctest::Approx(0.0).epsilon(1e-12));
        CHECK_FALSE(status.duration.has_value());
        CHECK_FALSE(status.seekable);
        CHECK_FALSE(status.live);
        CHECK_FALSE(status.loop);
        CHECK(status.speed == doctest::Approx(1.0).epsilon(1e-12));
        CHECK(status.volume == doctest::Approx(1.0F).epsilon(1e-6));
        CHECK_FALSE(status.has_audio());
        CHECK(status.sample_rate == 0);
        CHECK(status.error.empty());
        CHECK_FALSE(player.take_frame());
    }

    TEST_CASE("clamps volume to supported range") {
        imvideo::Player player;

        player.set_volume(-1.0F);
        CHECK(player.snapshot().volume == doctest::Approx(0.0F).epsilon(1e-6));

        player.set_volume(0.25F);
        CHECK(player.snapshot().volume == doctest::Approx(0.25F).epsilon(1e-6));

        player.set_volume(2.0F);
        CHECK(player.snapshot().volume == doctest::Approx(1.0F).epsilon(1e-6));

        player.set_volume(std::numeric_limits<float>::quiet_NaN());
        CHECK(player.snapshot().volume == doctest::Approx(0.0F).epsilon(1e-6));

        player.set_volume(std::numeric_limits<float>::infinity());
        CHECK(player.snapshot().volume == doctest::Approx(1.0F).epsilon(1e-6));
    }

    TEST_CASE("validates audio sample rate and preserves settings across opens") {
        imvideo::Player player;

        CHECK_FALSE(player.enable_audio(-1));
        CHECK_FALSE(player.enable_audio(0));
        CHECK(player.enable_audio(48000));
        player.disable_audio();

        player.set_volume(0.25F);
        player.set_loop(true);

        REQUIRE_FALSE(player.open(""));
        const auto status = player.snapshot();
        CHECK(status.volume == doctest::Approx(0.25F).epsilon(1e-6));
        CHECK(status.loop);
    }

    TEST_CASE("controls are inert before a source is open") {
        imvideo::Player player;

        player.play();
        player.pause();
        player.stop();

        CHECK(player.snapshot().state == imvideo::State::Idle);
        CHECK_FALSE(player.seek(1.0));
        CHECK_FALSE(player.seek(std::numeric_limits<double>::quiet_NaN()));
        CHECK_FALSE(player.set_speed(0.25));
        CHECK_FALSE(player.set_speed(1.0));
        CHECK_FALSE(player.set_speed(4.0));
        CHECK_FALSE(player.set_speed(std::numeric_limits<double>::infinity()));
        CHECK(player.snapshot().speed == doctest::Approx(1.0).epsilon(1e-12));
    }

    TEST_CASE("snapshots own their error message and close recovers") {
        static_assert(std::is_same_v<decltype(std::declval<const imvideo::Player &>().snapshot().error), std::string>);

        imvideo::Player player;
        REQUIRE_FALSE(player.open(""));
        const auto saved = player.snapshot();
        CHECK(saved.state == imvideo::State::Error);
        CHECK(saved.error.find("empty") != std::string::npos);

        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);
        CHECK(player.snapshot().error.empty());

        REQUIRE_FALSE(player.open("imvideo-file-that-does-not-exist.mp4"));
        CHECK(player.snapshot().state == imvideo::State::Error);
        CHECK_FALSE(player.snapshot().error.empty());
    }

    TEST_CASE("idle player can be moved safely") {
        imvideo::Player original;
        original.set_volume(0.4F);
        original.set_loop(true);

        imvideo::Player moved = std::move(original);

        CHECK(moved.snapshot().state == imvideo::State::Idle);
        CHECK(moved.snapshot().volume == doctest::Approx(0.4F).epsilon(1e-6));
        CHECK(moved.snapshot().loop);

        float samples[8] = {1, 1, 1, 1, 1, 1, 1, 1};
        CHECK(original.read_audio(samples, 4) == 0);
        for (const float value : samples)
            CHECK(value == 0.0F);
    }

    TEST_CASE("playback speed follows source capabilities and limits") {
        imvideo::Player player;

        REQUIRE(player.open(fixture("frame.xbm")));
        CHECK_FALSE(player.set_speed(0.1));
        CHECK_FALSE(player.set_speed(8.0));
        CHECK_FALSE(player.set_speed(std::numeric_limits<double>::quiet_NaN()));

        const bool supported = player.snapshot().seekable;
        CHECK(player.set_speed(2.0) == supported);
        CHECK(player.snapshot().speed == (supported ? 2.0 : 1.0));

        player.close();
        CHECK(player.snapshot().speed == 1.0);
        CHECK_FALSE(player.snapshot().seekable);
    }

} // TEST_SUITE
