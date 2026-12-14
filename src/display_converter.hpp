#pragma once

#include "frame_internal.hpp"

#include <cstdint>
#include <vector>

struct AVStream;
struct SwsContext;
struct AVBufferPool;

namespace imvideo {

#if defined(__EMSCRIPTEN__)
constexpr std::int64_t maximum_web_pixels = 1920 * 1080;
#endif

struct DisplayFrame {
    AvFramePtr frame;
    DisplayGeometry geometry;
};

// Prepares a display frame. Deferred YUV frames retain their decoded storage
// and carry display geometry separately.
class DisplayConverter {
public:
    DisplayConverter() = default;
    ~DisplayConverter();

    DisplayConverter(const DisplayConverter&) = delete;
    DisplayConverter& operator=(const DisplayConverter&) = delete;

    void reset();
    [[nodiscard]] DisplayFrame convert(const AVFrame* source, const AVStream* stream, bool prefer_gpu = false);
    [[nodiscard]] AvFramePtr rgba(const AVFrame* source, const DisplayGeometry& geometry);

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
