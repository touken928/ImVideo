#pragma once

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

extern "C" {
#include <libavcodec/packet.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
}

namespace imvideo {

inline std::string av_error_string(int code, const char *operation) {
    char message[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, message, sizeof(message));
    return std::string(operation) + ": " + message;
}

// Lightweight exception-free status (empty string means success).
struct Status {
    std::string error;

    [[nodiscard]] bool ok() const noexcept {
        return error.empty();
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return ok();
    }

    static Status success() noexcept {
        return {};
    }
    static Status fail(std::string message) noexcept {
        return {std::move(message)};
    }
    static Status oom() {
        return fail("out of memory");
    }
    static Status av(int code, const char *operation) {
        return code >= 0 ? success() : fail(av_error_string(code, operation));
    }
};

// Lightweight exception-free value-or-error return type.
template <typename T>
struct Result {
    std::optional<T> value;
    std::string error;

    Result(T v) noexcept(std::is_nothrow_move_constructible_v<T>) : value(std::move(v)) {
    }
    Result(Status status) noexcept : error(std::move(status.error)) {
    }

    [[nodiscard]] bool ok() const noexcept {
        return value.has_value();
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return ok();
    }
    [[nodiscard]] Status status() && noexcept {
        return {std::move(error)};
    }
    T &operator*() noexcept {
        return *value;
    }
    const T &operator*() const noexcept {
        return *value;
    }
    T *operator->() noexcept {
        return &*value;
    }
    const T *operator->() const noexcept {
        return &*value;
    }
};

template <typename T, void (*Release)(T **)>
struct AvDeleter {
    void operator()(T *value) const noexcept {
        if (value) Release(&value);
    }
};

template <typename T, void (*Release)(T **)>
using AvPtr = std::unique_ptr<T, AvDeleter<T, Release>>;

using AvFramePtr = AvPtr<AVFrame, av_frame_free>;
using AvPacketPtr = AvPtr<AVPacket, av_packet_free>;

inline AvFramePtr make_av_frame() noexcept {
    return AvFramePtr{av_frame_alloc()};
}

inline AvPacketPtr make_av_packet() noexcept {
    return AvPacketPtr{av_packet_alloc()};
}

} // namespace imvideo
