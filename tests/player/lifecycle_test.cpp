#include "helpers.hpp"

#include <imvideo.hpp>

#include <doctest/doctest.h>

#include <chrono>
#include <string>
#include <thread>

using imvideo::test::fixture;
using imvideo::test::StallServer;
using imvideo::test::wait_until;

TEST_SUITE("player/lifecycle") {

    TEST_CASE("decodes local image, exposes RGBA pixels, and retains frame across close") {
        imvideo::Player player;

        REQUIRE(player.open(fixture("frame.xbm")));
        CHECK(player.snapshot().state == imvideo::State::Paused);
        CHECK_FALSE(player.snapshot().has_audio());
        CHECK_FALSE(player.snapshot().live);
        CHECK_FALSE(player.snapshot().frame);

        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));

        const auto retained = player.snapshot().frame;
        const auto copied = retained;
        CHECK(retained == copied);
        CHECK(retained != imvideo::Frame{});
        CHECK(retained.data() != nullptr);
        CHECK(retained.width() == 8);
        CHECK(retained.height() == 8);
        CHECK(retained.stride() >= 8 * 4);
        CHECK(retained.size_bytes() == static_cast<std::size_t>(retained.stride()) * 8);
        CHECK(retained.aspect_ratio() == 1.0F);
        const auto retained_time = retained.timestamp();

        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);
        CHECK_FALSE(player.snapshot().frame);
        CHECK(retained);
        CHECK(retained.data() != nullptr);
        CHECK(retained.width() == 8);
        CHECK(retained.height() == 8);
        CHECK(retained.timestamp() == retained_time);

        REQUIRE(player.open(fixture("frame.xbm")));
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        CHECK(retained != player.snapshot().frame);
    }

    TEST_CASE("close after pause returns and playback can reopen") {
        for (int attempt = 0; attempt < 25; ++attempt) {
            imvideo::Player repeated;
            REQUIRE(repeated.open(fixture("frame.xbm")));
            repeated.play();
            repeated.pause();
            repeated.close();
            CHECK(repeated.snapshot().state == imvideo::State::Idle);
        }

        imvideo::Player player;
        REQUIRE(player.open(fixture("frame.xbm")));
        CHECK(player.snapshot().state == imvideo::State::Paused);
        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);

        REQUIRE(player.open(fixture("frame.xbm")));
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);
    }

    TEST_CASE("closing an ended player permits reopening") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        player.play();
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }, std::chrono::seconds(5)));

        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);
        CHECK_FALSE(player.snapshot().frame);

        REQUIRE(player.open(fixture("frame.xbm")));
        CHECK(player.snapshot().state == imvideo::State::Paused);
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        player.close();
        CHECK(player.snapshot().state == imvideo::State::Idle);
    }

    TEST_CASE("retained frames stay valid after pool destruction on close") {
        imvideo::Player player;
        REQUIRE(player.open(fixture("clip.mkv")));
        player.play();
        REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
        player.pause();
        const auto retained = player.snapshot().frame;
        player.close();
        CHECK(retained.data() != nullptr);
        CHECK(retained.width() > 0);
        CHECK(retained.height() > 0);
    }

    TEST_CASE("close() cancels a blocking open in another thread") {
        StallServer server;
        REQUIRE(server.ok());
        imvideo::Player player;
        const auto uri = server.url();
        bool opened = true;
        std::thread opener([&] { opened = player.open(uri); });
        const bool connected = server.connected();
        const auto pending = player.snapshot();
        player.close();
        opener.join();
        CHECK(connected);
        CHECK(pending.state == imvideo::State::Opening);
        CHECK_FALSE(opened);
        CHECK(player.snapshot().state == imvideo::State::Idle);
    }

    TEST_CASE("replacing a stalled async open cancels the old session") {
        StallServer server;
        REQUIRE(server.ok());
        imvideo::Player player;
        player.open_async(server.url());
        REQUIRE(server.connected());
        CHECK(player.snapshot().state == imvideo::State::Opening);
        player.set_volume(0.25F);
        player.open_async(fixture("frame.xbm"));
        player.play();
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }));
        const auto snapshot = player.snapshot();
        CHECK(snapshot.frame.width() == 8);
        CHECK(snapshot.volume == 0.25F);
        CHECK(snapshot.error.empty());
    }

    TEST_CASE("async open owns its arguments and publishes a coherent snapshot") {
        imvideo::Player player;
        {
            player.open_async(std::string(fixture("offset.ts")));
        }
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Paused; }));
        player.play();
        REQUIRE(wait_until([&] { return player.snapshot().position > 0; }));
        const auto saved = player.snapshot();
        player.close();
        CHECK(saved.frame);
        CHECK(saved.position == saved.frame.timestamp());
        CHECK(saved.error.empty());
        CHECK_FALSE(player.snapshot().frame);
    }

    TEST_CASE("async open reports failure and supports immediate replacement") {
        imvideo::Player player;
        player.open_async("");
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Error; }));
        const auto failed = player.snapshot();
        player.open_async(fixture("clip.mkv"));
        player.open_async(fixture("frame.xbm"));
        player.play();
        REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }));
        const auto image = player.snapshot();
        CHECK(image.frame.width() == 8);
        CHECK(image.error.empty());
        CHECK_FALSE(failed.error.empty());
    }

} // TEST_SUITE
