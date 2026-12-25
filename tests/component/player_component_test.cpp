#include <imvideo.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

template <typename Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return predicate();
}

#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
inline void close_socket(Socket socket) {
    closesocket(socket);
}
#else
using Socket = int;
constexpr Socket invalid_socket = -1;
inline void close_socket(Socket socket) {
    ::close(socket);
}
#endif

class StallServer {
public:
    StallServer() {
#if defined(_WIN32)
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
        listen_socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#else
        listen_socket = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
        if (listen_socket == invalid_socket) return;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (::bind(listen_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) return;
        socklen_t length = sizeof(address);
        if (::getsockname(listen_socket, reinterpret_cast<sockaddr *>(&address), &length) != 0) return;
        port_ = ntohs(address.sin_port);
        if (::listen(listen_socket, 1) != 0) return;
        ready = true;
    }

    ~StallServer() {
        if (listen_socket != invalid_socket) close_socket(listen_socket);
        if (accepted != invalid_socket) close_socket(accepted);
#if defined(_WIN32)
        WSACleanup();
#endif
    }

    [[nodiscard]] bool ok() const noexcept {
        return ready;
    }
    [[nodiscard]] int port() const noexcept {
        return port_;
    }

    // Wait for the connection before cancelling. The server deliberately
    // sends no response so FFmpeg stays in its network read.
    bool connected() {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(listen_socket, &read_set);
        timeval timeout{2, 0};
        if (select(static_cast<int>(listen_socket + 1), &read_set, nullptr, nullptr, &timeout) <= 0) return false;
        accepted = ::accept(listen_socket, nullptr, nullptr);
        return accepted != invalid_socket;
    }

private:
    Socket listen_socket = invalid_socket;
    Socket accepted = invalid_socket;
    int port_ = 0;
    bool ready = false;
};

std::size_t drain_audio(imvideo::Player &player) {
    float scratch[4096 * 2];
    std::size_t total = 0;
    for (;;) {
        const std::size_t read = player.read_audio(scratch, 4096);
        total += read;
        if (read < 4096) break;
    }
    return total;
}

} // namespace

TEST_CASE("Player decodes a local image and retains the frame", "[player][decode]") {
    imvideo::Player player;
    imvideo::OpenOptions options;
    options.autoplay = false;

    REQUIRE(player.open(IMVIDEO_TEST_IMAGE, options));
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    REQUIRE_FALSE(player.snapshot().audio_enabled);
    REQUIRE_FALSE(player.snapshot().live);
    REQUIRE_FALSE(player.snapshot().frame);

    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));

    const auto retained = player.snapshot().frame;
    const auto copied = retained;
    REQUIRE(retained == copied);
    REQUIRE(retained != imvideo::Frame{});
    REQUIRE(retained.width() == 8);
    REQUIRE(retained.height() == 8);
    const auto retained_time = retained.timestamp();

    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
    REQUIRE_FALSE(player.snapshot().frame);
    REQUIRE(retained);
    REQUIRE(retained.width() == 8);
    REQUIRE(retained.height() == 8);
    REQUIRE(retained.timestamp() == retained_time);

    REQUIRE(player.open(IMVIDEO_TEST_IMAGE));
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(retained != player.snapshot().frame);
}

TEST_CASE("A video-only source does not enable audio", "[player][audio]") {
    imvideo::OpenOptions options;
    options.audio_sample_rate = 48000;

    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_IMAGE, options));
    REQUIRE_FALSE(player.snapshot().audio_enabled);
    REQUIRE(player.snapshot().audio_sample_rate == 0);

    float samples[16];
    std::fill(std::begin(samples), std::end(samples), 1.0F);
    REQUIRE(player.read_audio(samples, 8) == 0);
    for (const float sample : samples)
        REQUIRE(sample == 0.0F);

    player.set_volume(0.5F);
    player.pause();
    player.close();
}

TEST_CASE("Audio initialization failures can be reported instead of playing silently", "[player][audio]") {
    imvideo::OpenOptions options;
    options.audio_sample_rate = -1;
    options.autoplay = false;
    imvideo::Player player;

    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE_FALSE(player.snapshot().audio_enabled);
    player.close();

    options.fail_on_audio_error = true;
    REQUIRE_FALSE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE(player.snapshot().state == imvideo::State::Error);
    REQUIRE(player.snapshot().error.find("audio") != std::string::npos);
    player.close();

    options.audio_sample_rate = 48000;
    REQUIRE(player.open(IMVIDEO_TEST_WIDE, options));
    REQUIRE_FALSE(player.snapshot().audio_enabled);
}

TEST_CASE("Playback speed follows source capabilities and limits", "[player][speed]") {
    imvideo::OpenOptions options;
    options.autoplay = false;
    imvideo::Player player;

    REQUIRE(player.open(IMVIDEO_TEST_IMAGE, options));
    REQUIRE_FALSE(player.set_speed(0.1));
    REQUIRE_FALSE(player.set_speed(8.0));
    REQUIRE_FALSE(player.set_speed(std::numeric_limits<double>::quiet_NaN()));

    const bool supported = player.snapshot().seekable;
    REQUIRE(player.set_speed(2.0) == supported);
    REQUIRE(player.snapshot().speed == (supported ? 2.0 : 1.0));

    player.close();
    REQUIRE(player.snapshot().speed == 1.0);
    REQUIRE_FALSE(player.snapshot().seekable);
}

TEST_CASE("Opening an empty source reports an error and close recovers", "[player][error]") {
    imvideo::Player player;

    REQUIRE_FALSE(player.open(""));
    REQUIRE(player.snapshot().state == imvideo::State::Error);
    REQUIRE_FALSE(player.snapshot().error.empty());

    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
}

TEST_CASE("Opening a missing file reports an error", "[player][error]") {
    imvideo::Player player;

    REQUIRE_FALSE(player.open("imvideo-file-that-does-not-exist.mp4"));
    REQUIRE(player.snapshot().state == imvideo::State::Error);
    REQUIRE_FALSE(player.snapshot().error.empty());
}

TEST_CASE("Close after pause returns and playback can restart", "[player][lifecycle]") {
    for (int attempt = 0; attempt < 25; ++attempt) {
        imvideo::Player repeated;
        imvideo::OpenOptions paused;
        paused.autoplay = false;
        REQUIRE(repeated.open(IMVIDEO_TEST_IMAGE, paused));
        repeated.play();
        repeated.pause();
        repeated.close();
        REQUIRE(repeated.snapshot().state == imvideo::State::Idle);
    }

    imvideo::Player player;
    imvideo::OpenOptions options;
    options.autoplay = false;
    REQUIRE(player.open(IMVIDEO_TEST_IMAGE, options));
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);

    REQUIRE(player.open(IMVIDEO_TEST_IMAGE, options));
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
}

TEST_CASE("Playback reaches the end of a finite clip", "[player][timeline]") {
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP));
    REQUIRE(player.snapshot().duration > 1.8);
    REQUIRE(player.snapshot().duration < 2.2);

    REQUIRE(
        wait_until([&player] { return player.snapshot().state == imvideo::State::Ended; }, std::chrono::seconds(5)));
    UNSCOPED_INFO("position=" << player.snapshot().position << " duration=" << player.snapshot().duration);
    // The last frame PTS is one frame before the container duration.
    REQUIRE(player.snapshot().position + 0.12 >= player.snapshot().duration);
}

TEST_CASE("Closing an ended player permits reopening", "[player][lifecycle]") {
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP));
    REQUIRE(
        wait_until([&player] { return player.snapshot().state == imvideo::State::Ended; }, std::chrono::seconds(5)));

    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
    REQUIRE_FALSE(player.snapshot().frame);
    imvideo::OpenOptions still_options;
    still_options.autoplay = false;
    REQUIRE(player.open(IMVIDEO_TEST_IMAGE, still_options));
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
}

TEST_CASE("Changing speed at a seeked position while paused is retained on resume", "[player][speed][timeline]") {
    imvideo::OpenOptions options;
    options.autoplay = false;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE(player.seek(1.0));
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    REQUIRE(player.snapshot().position == 1.0);
    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().position >= 0.8);
    REQUIRE(player.snapshot().position < 1.6);
    player.pause();
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    const auto paused_frame = player.snapshot().frame;
    REQUIRE(paused_frame);
    const auto paused_time = paused_frame.timestamp();
    const auto paused_position = player.snapshot().position;
    REQUIRE(player.snapshot().seekable);
    REQUIRE(player.set_speed(2.0));
    REQUIRE(player.snapshot().speed == 2.0);

    player.play();
    REQUIRE(player.snapshot().state == imvideo::State::Playing);
    REQUIRE(player.snapshot().speed == 2.0);
    const bool advanced = wait_until(
        [&player, paused_time, paused_position] {
            const auto frame = player.snapshot().frame;
            return frame && frame.timestamp() > paused_time && player.snapshot().position > paused_position;
        },
        std::chrono::seconds(1));
    UNSCOPED_INFO("paused time=" << paused_time << " position=" << paused_position << "; resumed time="
                                 << player.snapshot().frame.timestamp() << " position=" << player.snapshot().position);
    REQUIRE(advanced);
    player.close();
}

TEST_CASE("Seek presents the requested media time", "[player][timeline]") {
    imvideo::OpenOptions options;
    options.autoplay = false;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE(player.snapshot().seekable);
    REQUIRE(player.seek(1.0));

    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().position >= 0.8);
    REQUIRE(player.snapshot().position < 1.6);
}

TEST_CASE("Position is relative to a non-zero input start time", "[player][timeline]") {
    imvideo::OpenOptions options;
    options.autoplay = false;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_OFFSET, options));
    REQUIRE(player.snapshot().duration > 1.5);
    REQUIRE(player.snapshot().duration < 2.5);
    REQUIRE_FALSE(player.snapshot().live);

    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().position >= 0.0);
    REQUIRE(player.snapshot().position < 0.5);
}

TEST_CASE("A looping clip restarts instead of ending", "[player][timeline]") {
    imvideo::OpenOptions options;
    options.loop = true;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));

    bool saw_late_position = false;
    REQUIRE(wait_until(
        [&player, &saw_late_position] {
            if (player.snapshot().position > 1.5) saw_late_position = true;
            return saw_late_position && player.snapshot().position < 0.4 &&
                   player.snapshot().state == imvideo::State::Playing;
        },
        std::chrono::seconds(6)));
}

TEST_CASE("Player produces audio samples from a clip", "[player][audio]") {
    imvideo::OpenOptions options;
    options.audio_sample_rate = 48000;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE(player.snapshot().audio_enabled);
    REQUIRE(player.snapshot().audio_sample_rate == 48000);
    std::size_t frames = 0;
    REQUIRE(wait_until([&] {
        frames += drain_audio(player);
        return frames > 0;
    }));
    player.pause();
    float silence[16];
    std::fill(std::begin(silence), std::end(silence), 1.0F);
    REQUIRE(player.read_audio(silence, 8) == 0);
    for (const float sample : silence)
        REQUIRE(sample == 0.0F);
    player.close();
}

TEST_CASE("Audio filters and queued samples drain before playback ends", "[player][audio][sync]") {
    imvideo::OpenOptions options;
    options.audio_sample_rate = 48000;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    std::size_t total_frames = 0;
    REQUIRE(wait_until([&] {
        total_frames += drain_audio(player);
        return player.snapshot().state == imvideo::State::Ended;
    }));
    REQUIRE(static_cast<double>(total_frames) / 48000.0 > 1.95);
    REQUIRE(player.snapshot().error.empty());
}

TEST_CASE("Audio tempo tails do not stall video near end of input", "[player][audio][speed][sync]") {
    for (const bool loop : {false, true}) {
        imvideo::OpenOptions options;
        options.audio_sample_rate = 48000;
        options.autoplay = false;
        options.loop = loop;
        imvideo::Player player;
        REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
        REQUIRE(player.seek(1.8));
        REQUIRE(player.set_speed(4.0));
        player.play();
        REQUIRE(wait_until([&] {
            drain_audio(player);
            return loop ? player.snapshot().position < 0.6 : player.snapshot().state == imvideo::State::Ended;
        }));
        REQUIRE(player.snapshot().error.empty());
        player.close();
    }
}

TEST_CASE("Video does not run ahead of a stalled audio clock", "[player][sync]") {
    imvideo::OpenOptions options;
    options.audio_sample_rate = 48000;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE(player.snapshot().audio_enabled);

    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    UNSCOPED_INFO("position=" << player.snapshot().position);
    REQUIRE(player.snapshot().position < 0.3);
    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
}

TEST_CASE("Changing speed flushes queued audio and follows newly consumed samples", "[player][speed][sync]") {
    for (const double speed : {0.5, 2.0}) {
        imvideo::OpenOptions options;
        options.audio_sample_rate = 48000;
        imvideo::Player player;
        REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
        REQUIRE(player.snapshot().audio_enabled);
        REQUIRE(player.snapshot().seekable);

        // Let the decoder fill its bounded audio lead before changing speed.
        REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const double old_position = player.snapshot().position;

        REQUIRE(player.set_speed(speed));
        REQUIRE(player.snapshot().speed == speed);

        std::size_t post_speed_frames = 0;
        const bool progressed = wait_until(
            [&] {
                post_speed_frames += drain_audio(player);
                return player.snapshot().position > old_position;
            },
            std::chrono::seconds(3));
        UNSCOPED_INFO("speed=" << speed << " old position=" << old_position
                               << " new position=" << player.snapshot().position << " frames=" << post_speed_frames);
        REQUIRE(progressed);
        REQUIRE(post_speed_frames > 0);
        player.close();
    }
}

TEST_CASE("close() cancels an open that is blocked in another thread", "[player][lifecycle]") {
    StallServer server;
    REQUIRE(server.ok());
    imvideo::Player player;
    const auto uri = "http://127.0.0.1:" + std::to_string(server.port()) + "/clip.mp4";
    bool opened = true;
    std::thread opener([&] { opened = player.open(uri); });
    const bool connected = server.connected();
    const auto pending = player.snapshot();
    player.close();
    opener.join();
    REQUIRE(connected);
    REQUIRE(pending.state == imvideo::State::Opening);
    REQUIRE_FALSE(opened);
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
}

TEST_CASE("Replacing a stalled async open cancels the old session", "[player][lifecycle]") {
    StallServer server;
    REQUIRE(server.ok());
    imvideo::Player player;
    player.open_async("http://127.0.0.1:" + std::to_string(server.port()) + "/clip.mp4");
    REQUIRE(server.connected());
    REQUIRE(player.snapshot().state == imvideo::State::Opening);
    player.set_volume(0.25F);
    player.open_async(IMVIDEO_TEST_IMAGE);
    REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }));
    const auto snapshot = player.snapshot();
    REQUIRE(snapshot.frame.width() == 8);
    REQUIRE(snapshot.volume == 0.25F);
    REQUIRE(snapshot.error.empty());
}

TEST_CASE("Anamorphic video uses display dimensions", "[player][display]") {
    imvideo::OpenOptions options;
    options.autoplay = false;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_WIDE, options));
    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().frame.width() == 320);
    REQUIRE(player.snapshot().frame.height() == 120);
}

TEST_CASE("Rotated video uses display dimensions", "[player][display]") {
    imvideo::OpenOptions options;
    options.autoplay = false;
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_ROTATED, options));
    player.play();
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().frame.width() == 120);
    REQUIRE(player.snapshot().frame.height() == 160);
}

TEST_CASE("Player can reopen a source after closing", "[player][lifecycle]") {
    imvideo::Player player;

    REQUIRE(player.open(IMVIDEO_TEST_IMAGE));
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    player.close();

    REQUIRE(player.open(IMVIDEO_TEST_IMAGE));
    REQUIRE(wait_until([&player] { return static_cast<bool>(player.snapshot().frame); }));
    player.close();
    REQUIRE(player.snapshot().state == imvideo::State::Idle);
}

TEST_CASE("Playback statistics are opt-in and reset on close", "[player][display]") {
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP));
    REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().statistics.decoded_frames == 0);
    player.close();

    imvideo::OpenOptions options;
    options.collect_statistics = true;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP, options));
    REQUIRE(wait_until([&] { return player.snapshot().statistics.cpu_converted_frames > 1; }));
    player.pause();
    const auto stats = player.snapshot().statistics;
    REQUIRE(stats.decoded_frames >= stats.cpu_converted_frames);
    REQUIRE(stats.decode_ms > 0.0);
    REQUIRE(stats.display_ms > 0.0);
    const auto retained = player.snapshot().frame;
    player.close();
    REQUIRE(player.snapshot().statistics.decoded_frames == 0);
    REQUIRE(player.snapshot().statistics.display_ms == 0.0);
    // Pool destruction must not invalidate frames retained by a consumer.
    REQUIRE(retained.width() > 0);
    REQUIRE(retained.height() > 0);
}

TEST_CASE("Playback crosses a delayed audio start and a gap in audio PTS", "[player][sync]") {
    for (const auto *path : {IMVIDEO_TEST_DELAYED, IMVIDEO_TEST_GAP}) {
        CAPTURE(path);
        imvideo::OpenOptions options;
        options.audio_sample_rate = 48000;
        imvideo::Player player;
        REQUIRE(player.open(path, options));
        REQUIRE(player.snapshot().audio_enabled);
        std::size_t total_frames = 0;
        REQUIRE(wait_until(
            [&] {
                total_frames += drain_audio(player);
                return player.snapshot().state == imvideo::State::Ended;
            },
            std::chrono::seconds(4)));
        REQUIRE(player.snapshot().position > 1.9);
        REQUIRE(static_cast<double>(total_frames) / 48000.0 > 0.6);
        REQUIRE(player.snapshot().error.empty());
    }
}

TEST_CASE("Seeking after EOF preserves the new position on play", "[player][timeline]") {
    imvideo::Player player;
    REQUIRE(player.open(IMVIDEO_TEST_CLIP));
    REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }));
    REQUIRE(player.seek(1.0));
    REQUIRE(player.snapshot().state == imvideo::State::Paused);
    player.play();
    REQUIRE(wait_until([&] { return static_cast<bool>(player.snapshot().frame); }));
    REQUIRE(player.snapshot().position >= 1.0);
}

TEST_CASE("Async open owns its arguments and publishes a coherent snapshot", "[player][async]") {
    imvideo::Player player;
    {
        imvideo::OpenOptions options;
        options.autoplay = false;
        options.collect_statistics = true;
        player.open_async(std::string(IMVIDEO_TEST_OFFSET), options);
    }
    REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Paused; }));
    player.play();
    REQUIRE(wait_until([&] { return player.snapshot().position > 0; }));
    const auto saved = player.snapshot();
    player.close();
    REQUIRE(saved.frame);
    REQUIRE(saved.position == saved.frame.timestamp());
    REQUIRE(saved.statistics.cpu_converted_frames > 0);
    REQUIRE(saved.error.empty());
    REQUIRE_FALSE(player.snapshot().frame);
}

TEST_CASE("Async open reports failure and supports immediate replacement", "[player][async]") {
    imvideo::Player player;
    player.open_async("");
    REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Error; }));
    const auto failed = player.snapshot();
    player.open_async(IMVIDEO_TEST_CLIP);
    player.open_async(IMVIDEO_TEST_IMAGE);
    REQUIRE(wait_until([&] { return player.snapshot().state == imvideo::State::Ended; }));
    const auto image = player.snapshot();
    REQUIRE(image.frame.width() == 8);
    REQUIRE(image.error.empty());
    REQUIRE_FALSE(failed.error.empty());
}
