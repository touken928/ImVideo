#include <imvideo.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <limits>
#include <string>
#include <type_traits>
#include <utility>

using Catch::Matchers::WithinAbs;

TEST_CASE("A new player has idle defaults", "[player][control]") {
    const imvideo::Player player;
    const auto status = player.snapshot();

    REQUIRE(status.state == imvideo::State::Idle);
    REQUIRE_THAT(status.position, WithinAbs(0.0, 1e-12));
    REQUIRE_FALSE(status.duration.has_value());
    REQUIRE_FALSE(status.seekable);
    REQUIRE_FALSE(status.live);
    REQUIRE_FALSE(status.loop);
    REQUIRE_THAT(status.speed, WithinAbs(1.0, 1e-12));
    REQUIRE_THAT(status.volume, WithinAbs(1.0F, 1e-6));
    REQUIRE_FALSE(status.has_audio());
    REQUIRE(status.sample_rate == 0);
    REQUIRE(status.error.empty());
    REQUIRE_FALSE(status.frame);
}

TEST_CASE("Player clamps volume to the supported range", "[player][control]") {
    imvideo::Player player;

    player.set_volume(-1.0F);
    REQUIRE_THAT(player.snapshot().volume, WithinAbs(0.0F, 1e-6));

    player.set_volume(0.25F);
    REQUIRE_THAT(player.snapshot().volume, WithinAbs(0.25F, 1e-6));

    player.set_volume(2.0F);
    REQUIRE_THAT(player.snapshot().volume, WithinAbs(1.0F, 1e-6));

    player.set_volume(std::numeric_limits<float>::quiet_NaN());
    REQUIRE_THAT(player.snapshot().volume, WithinAbs(0.0F, 1e-6));

    player.set_volume(std::numeric_limits<float>::infinity());
    REQUIRE_THAT(player.snapshot().volume, WithinAbs(1.0F, 1e-6));
}

TEST_CASE("Player validates audio sample rate and preserves settings across opens", "[player][control]") {
    imvideo::Player player;

    REQUIRE_FALSE(player.set_sample_rate(-1));
    REQUIRE(player.set_sample_rate(48000));
    REQUIRE(player.set_sample_rate(0));

    player.set_volume(0.25F);
    player.set_loop(true);

    REQUIRE_FALSE(player.open(""));

    const auto status = player.snapshot();
    REQUIRE_THAT(status.volume, WithinAbs(0.25F, 1e-6));
    REQUIRE(status.loop);
}

TEST_CASE("Playback controls are inert before a source is open", "[player][control]") {
    imvideo::Player player;

    player.play();
    player.pause();
    player.stop();

    REQUIRE(player.snapshot().state == imvideo::State::Idle);
    REQUIRE_FALSE(player.seek(1.0));
    REQUIRE_FALSE(player.seek(std::numeric_limits<double>::quiet_NaN()));
    REQUIRE_FALSE(player.set_speed(0.25));
    REQUIRE_FALSE(player.set_speed(1.0));
    REQUIRE_FALSE(player.set_speed(4.0));
    REQUIRE_FALSE(player.set_speed(std::numeric_limits<double>::infinity()));
    REQUIRE_THAT(player.snapshot().speed, WithinAbs(1.0, 1e-12));
}

TEST_CASE("Snapshots own their error message", "[player][error]") {
    static_assert(std::is_same_v<decltype(std::declval<const imvideo::Player &>().snapshot().error), std::string>);

    imvideo::Player player;
    REQUIRE_FALSE(player.open(""));
    const auto saved = player.snapshot();

    player.close();

    REQUIRE(player.snapshot().state == imvideo::State::Idle);
    REQUIRE(player.snapshot().error.empty());
    REQUIRE(saved.error.find("empty") != std::string::npos);
}

TEST_CASE("An idle player can be moved", "[player][control]") {
    imvideo::Player original;
    original.set_volume(0.4F);
    original.set_loop(true);

    imvideo::Player moved = std::move(original);

    REQUIRE(moved.snapshot().state == imvideo::State::Idle);
    REQUIRE_THAT(moved.snapshot().volume, WithinAbs(0.4F, 1e-6));
    REQUIRE(moved.snapshot().loop);

    float samples[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    REQUIRE(original.read_audio(samples, 4) == 0);
    for (const float value : samples)
        REQUIRE(value == 0.0F);
}
