#pragma once

#include <imvideo.hpp>

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>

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

namespace imvideo::test {

inline std::string fixture(std::string_view name) {
    return std::string(IMVIDEO_FIXTURES_DIR) + "/" + std::string(name);
}

template <typename Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (predicate()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

inline imvideo::Frame wait_frame(imvideo::Player &player, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    imvideo::Frame frame;
    wait_until([&] {
        frame = player.take_frame();
        return static_cast<bool>(frame);
    },
               timeout);
    return frame;
}

inline std::size_t drain_audio(imvideo::Player &player) {
    float scratch[4096 * 2];
    std::size_t total = 0;
    for (;;) {
        const std::size_t read = player.read_audio(scratch, 4096);
        total += read;
        if (read < 4096) break;
    }
    return total;
}

class StallServer {
public:
    StallServer() {
#if defined(_WIN32)
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
        listen_socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#else
        listen_socket_ = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
        if (listen_socket_ == invalid_socket) return;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (::bind(listen_socket_, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) return;
        socklen_t length = sizeof(address);
        if (::getsockname(listen_socket_, reinterpret_cast<sockaddr *>(&address), &length) != 0) return;
        port_ = ntohs(address.sin_port);
        if (::listen(listen_socket_, 1) != 0) return;
        ready_ = true;
    }

    ~StallServer() {
        if (listen_socket_ != invalid_socket) close_socket(listen_socket_);
        if (accepted_ != invalid_socket) close_socket(accepted_);
#if defined(_WIN32)
        WSACleanup();
#endif
    }

    StallServer(const StallServer &) = delete;
    StallServer &operator=(const StallServer &) = delete;

    [[nodiscard]] bool ok() const noexcept {
        return ready_;
    }
    [[nodiscard]] std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/clip.mp4";
    }

    // Wait for the client connection without sending a response so FFmpeg blocks in network I/O.
    bool connected() {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(listen_socket_, &read_set);
        timeval timeout{2, 0};
        if (select(static_cast<int>(listen_socket_ + 1), &read_set, nullptr, nullptr, &timeout) <= 0) return false;
        accepted_ = ::accept(listen_socket_, nullptr, nullptr);
        return accepted_ != invalid_socket;
    }

private:
#if defined(_WIN32)
    using Socket = SOCKET;
    static constexpr Socket invalid_socket = INVALID_SOCKET;
    static void close_socket(Socket s) noexcept {
        closesocket(s);
    }
#else
    using Socket = int;
    static constexpr Socket invalid_socket = -1;
    static void close_socket(Socket s) noexcept {
        ::close(s);
    }
#endif

    Socket listen_socket_ = invalid_socket;
    Socket accepted_ = invalid_socket;
    int port_ = 0;
    bool ready_ = false;
};

} // namespace imvideo::test
