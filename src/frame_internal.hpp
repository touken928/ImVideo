#pragma once

#include <imvideo/frame.hpp>

#include "ffmpeg_raii.hpp"

#include <cstdint>
#include <utility>

namespace imvideo {

constexpr int maximum_display_dimension = 16384;

struct DisplayGeometry {
    int width = 0;
    int height = 0;
    int rotation = 0;
};

struct Frame::Impl {
    explicit Impl(AvFramePtr value, std::int64_t timestamp, DisplayGeometry display = {})
        : av_frame(std::move(value)), pts_value(timestamp), geometry(display) {
        if (geometry.width == 0 && av_frame) {
            geometry.width = av_frame->width;
            geometry.height = av_frame->height;
        }
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    AvFramePtr av_frame;
    std::int64_t pts_value = 0;
    DisplayGeometry geometry;
};

} // namespace imvideo
