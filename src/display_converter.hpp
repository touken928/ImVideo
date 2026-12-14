#pragma once

#include "ffmpeg_raii.hpp"

#include <cstdint>
#include <vector>

struct AVStream;
struct SwsContext;
struct AVBufferPool;

namespace imvideo {

// Converts decoded frames to tightly aligned display RGBA, applying SAR
// scaling and display-matrix / metadata rotation.
class DisplayConverter {
public:
    DisplayConverter() = default;
    ~DisplayConverter();

    DisplayConverter(const DisplayConverter&) = delete;
    DisplayConverter& operator=(const DisplayConverter&) = delete;

    void reset();
    [[nodiscard]] AvFramePtr convert(const AVFrame* source, const AVStream* stream);

private:
    struct ScalerKey {
        int source_width = 0;
        int source_height = 0;
        int scaled_width = 0;
        int scaled_height = 0;
        int source_format = -1;
        int color_space = -1;
        int color_range = -1;

        [[nodiscard]] bool shape_matches(const ScalerKey& other) const noexcept {
            return source_width == other.source_width && source_height == other.source_height &&
                   scaled_width == other.scaled_width && scaled_height == other.scaled_height &&
                   source_format == other.source_format;
        }
        [[nodiscard]] bool colors_match(const ScalerKey& other) const noexcept {
            return color_space == other.color_space && color_range == other.color_range;
        }
    };

    SwsContext* sws_ = nullptr;
    AVBufferPool* rgba_pool_ = nullptr;
    int pool_size_ = 0;
    ScalerKey scaler_key_;
    std::vector<std::uint8_t> rotated_pixels_;
};

} // namespace imvideo
