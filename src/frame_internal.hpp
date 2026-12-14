#pragma once

#include <imvideo/frame.hpp>

#include "ffmpeg_raii.hpp"

#include <cstdint>
#include <utility>

namespace imvideo {

constexpr int maximum_display_dimension = 16384;

struct Frame::Impl {
    explicit Impl(AvFramePtr value, std::int64_t timestamp) : av_frame(std::move(value)), pts_value(timestamp) {}

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    AvFramePtr av_frame;
    std::int64_t pts_value = 0;
};

} // namespace imvideo
