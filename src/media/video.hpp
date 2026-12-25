#pragma once

#include <imvideo/imvideo.hpp>

#include "ffmpeg.hpp"

#include <utility>

struct AVStream;
struct SwsContext;
struct AVBufferPool;

namespace imvideo {

constexpr int maximum_display_dimension = 16384;

struct Frame::Impl {
    Impl(AvFramePtr value, double seconds) : av_frame(std::move(value)), timestamp(seconds) {}
    AvFramePtr av_frame;
    double timestamp;
};

// Converts decoded frames to tightly aligned display RGBA, applying SAR
// scaling and display-matrix / metadata rotation.
class DisplayConverter {
public:
    DisplayConverter() = default;
    ~DisplayConverter();

    DisplayConverter(const DisplayConverter&) = delete;
    DisplayConverter& operator=(const DisplayConverter&) = delete;

    [[nodiscard]] AvFramePtr convert(AVFrame* source, const AVStream* stream);

private:
    SwsContext* sws_ = nullptr;
    AVBufferPool* rgba_pool_ = nullptr;
    int pool_size_ = 0;
    AvFramePtr download_;
    AvFramePtr scratch_;
};

} // namespace imvideo
