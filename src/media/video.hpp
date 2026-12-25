#pragma once

#include <imvideo.hpp>

#include "ffmpeg.hpp"

#include <cstdint>

extern "C" {
#include <libavutil/buffer.h>
#include <libswscale/swscale.h>
}

struct AVStream;

namespace imvideo {

constexpr int maximum_display_dimension = 16384;

// Owns a pooled RGBA8 pixel buffer without keeping an AVFrame alive per frame.
struct VideoImage {
    AvPtr<AVBufferRef, av_buffer_unref> buffer;
    const std::uint8_t *data = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;
    double timestamp = 0;

    [[nodiscard]] explicit operator bool() const noexcept {
        return buffer && data != nullptr;
    }
};

struct Frame::Impl : VideoImage {};

// Converts decoded frames to display-oriented RGBA8, applying SAR scaling
// and display-matrix / metadata rotation.
class DisplayConverter {
public:
    DisplayConverter() = default;
    DisplayConverter(const DisplayConverter &) = delete;
    DisplayConverter &operator=(const DisplayConverter &) = delete;

    [[nodiscard]] Result<VideoImage> convert(AVFrame *source, const AVStream *stream, double timestamp);

private:
    struct Geometry {
        int scaled_width = 0;
        int scaled_height = 0;
        int output_width = 0;
        int output_height = 0;
        int rotation = 0;
    };

    static Geometry compute_geometry(const AVFrame *source, const AVStream *stream) noexcept;
    [[nodiscard]] Status download_hardware_frame(AVFrame *source);
    bool prepare_output_frame(int width, int height) noexcept;
    AVFrame *ensure_scratch(int width, int height) noexcept;

    AvPtr<SwsContext, sws_free_context> sws_;
    AvPtr<AVBufferPool, av_buffer_pool_uninit> rgba_pool_;
    int pool_size_ = 0;
    AvFramePtr output_frame_;
    AvFramePtr download_;
    AvFramePtr scratch_;
};

} // namespace imvideo
