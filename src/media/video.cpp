#include "video.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

namespace imvideo {

Frame::operator bool() const noexcept {
    return impl_ && impl_->data != nullptr;
}
const std::uint8_t *Frame::data() const noexcept {
    return impl_ ? impl_->data : nullptr;
}
int Frame::width() const noexcept {
    return impl_ ? impl_->width : 0;
}
int Frame::height() const noexcept {
    return impl_ ? impl_->height : 0;
}
int Frame::stride() const noexcept {
    return impl_ ? impl_->stride : 0;
}
std::size_t Frame::size_bytes() const noexcept {
    if (!impl_ || impl_->stride <= 0 || impl_->height <= 0) return 0;
    return static_cast<std::size_t>(impl_->stride) * static_cast<std::size_t>(impl_->height);
}
float Frame::aspect_ratio() const noexcept {
    return impl_ && impl_->height > 0 ? static_cast<float>(impl_->width) / static_cast<float>(impl_->height) : 0.0F;
}
double Frame::timestamp() const noexcept {
    return impl_ ? impl_->timestamp : 0.0;
}
bool Frame::operator==(const Frame &other) const noexcept {
    return impl_ == other.impl_;
}
bool Frame::operator!=(const Frame &other) const noexcept {
    return !(*this == other);
}

namespace {

constexpr int rgba_alignment = 32;
constexpr int transpose_tile = 32;

int normalize_rotation(double angle) noexcept {
    if (!std::isfinite(angle)) return 0;
    int rounded = static_cast<int>(std::lround(angle)) % 360;
    if (rounded < 0) rounded += 360;
    return (rounded == 90 || rounded == 180 || rounded == 270) ? rounded : 0;
}

bool rotation_from_matrix(const std::uint8_t *data, std::size_t size, int &rotation) noexcept {
    if (!data || size < 9 * sizeof(std::int32_t)) return false;
    std::int32_t matrix[9];
    std::memcpy(matrix, data, sizeof(matrix));
    // Display matrices are counterclockwise; metadata and display use clockwise degrees.
    rotation = normalize_rotation(-av_display_rotation_get(matrix));
    return true;
}

int display_rotation_degrees(const AVFrame *frame, const AVStream *stream) noexcept {
    if (const AVFrameSideData *side = av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX)) {
        int rotation = 0;
        if (rotation_from_matrix(side->data, side->size, rotation)) return rotation;
    }
    if (stream && stream->codecpar) {
        for (int index = 0; index < stream->codecpar->nb_coded_side_data; ++index) {
            const AVPacketSideData &data = stream->codecpar->coded_side_data[index];
            if (data.type != AV_PKT_DATA_DISPLAYMATRIX) continue;
            int rotation = 0;
            if (rotation_from_matrix(data.data, data.size, rotation) && rotation != 0) return rotation;
        }
    }
    if (stream) {
        if (const AVDictionaryEntry *rotate = av_dict_get(stream->metadata, "rotate", nullptr, 0))
            return normalize_rotation(std::atoi(rotate->value));
    }
    return 0;
}

void rotate_rgba(const std::uint8_t *source, int source_width, int source_height, int source_stride,
                 std::uint8_t *destination, int destination_stride, int clockwise_degrees) noexcept {
    if (clockwise_degrees == 180) {
        for (int y = 0; y < source_height; ++y) {
            const auto *row = source + static_cast<std::size_t>(y) * source_stride;
            auto *output = destination + static_cast<std::size_t>(source_height - 1 - y) * destination_stride;
            for (int x = 0; x < source_width; ++x)
                std::memcpy(output + static_cast<std::size_t>(source_width - 1 - x) * 4,
                            row + static_cast<std::size_t>(x) * 4, 4);
        }
        return;
    }
    // 2D cache-blocked transpose keeps both source and destination tiles in L1.
    const bool right = clockwise_degrees == 90;
    for (int tile_y = 0; tile_y < source_height; tile_y += transpose_tile) {
        const int y_end = std::min(tile_y + transpose_tile, source_height);
        for (int tile_x = 0; tile_x < source_width; tile_x += transpose_tile) {
            const int x_end = std::min(tile_x + transpose_tile, source_width);
            for (int y = tile_y; y < y_end; ++y) {
                const auto *src_row = source + static_cast<std::size_t>(y) * source_stride;
                const int out_x = right ? source_height - 1 - y : y;
                for (int x = tile_x; x < x_end; ++x) {
                    const int out_y = right ? x : source_width - 1 - x;
                    std::memcpy(destination + static_cast<std::size_t>(out_y) * destination_stride +
                                    static_cast<std::size_t>(out_x) * 4,
                                src_row + static_cast<std::size_t>(x) * 4, 4);
                }
            }
        }
    }
}

} // namespace

DisplayConverter::Geometry DisplayConverter::compute_geometry(const AVFrame *source, const AVStream *stream) noexcept {
    Geometry geom;
    geom.scaled_width = source->width;
    geom.scaled_height = source->height;

    AVRational sar = source->sample_aspect_ratio;
    if ((sar.num <= 0 || sar.den <= 0) && stream) sar = stream->sample_aspect_ratio;
    if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) {
        const auto width = std::max<std::int64_t>(1, av_rescale(source->width, sar.num, sar.den));
        if (width > maximum_display_dimension) return {};
        geom.scaled_width = static_cast<int>(width);
    }

    geom.rotation = display_rotation_degrees(source, stream);
    const bool swap_axes = geom.rotation == 90 || geom.rotation == 270;
    geom.output_width = swap_axes ? geom.scaled_height : geom.scaled_width;
    geom.output_height = swap_axes ? geom.scaled_width : geom.scaled_height;
    if (geom.output_width > maximum_display_dimension || geom.output_height > maximum_display_dimension) return {};
    return geom;
}

Status DisplayConverter::download_hardware_frame(AVFrame *source) {
    if (!download_) download_ = make_av_frame();
    if (!download_) return Status::oom();
    if (auto err = Status::av(av_hwframe_transfer_data(download_.get(), source, 0), "hardware frame transfer failed");
        !err)
        return err;
    if (auto err = Status::av(av_frame_copy_props(download_.get(), source), "cannot copy hardware frame properties");
        !err)
        return err;
    // The caller owns the decoded frame and releases it after conversion.
    av_frame_unref(source);
    av_frame_move_ref(source, download_.get());
    return Status::success();
}

bool DisplayConverter::prepare_output_frame(int width, int height) noexcept {
    if (!output_frame_) output_frame_ = make_av_frame();
    if (!output_frame_) return false;
    av_frame_unref(output_frame_.get());
    output_frame_->format = AV_PIX_FMT_RGBA;
    output_frame_->width = width;
    output_frame_->height = height;

    const int bytes = av_image_get_buffer_size(AV_PIX_FMT_RGBA, width, height, rgba_alignment);
    if (bytes <= 0) return false;
    if (!rgba_pool_ || pool_size_ != bytes) {
        rgba_pool_.reset(av_buffer_pool_init(static_cast<std::size_t>(bytes), nullptr));
        pool_size_ = bytes;
    }
    output_frame_->buf[0] = rgba_pool_ ? av_buffer_pool_get(rgba_pool_.get()) : nullptr;
    if (!output_frame_->buf[0] ||
        av_image_fill_arrays(output_frame_->data, output_frame_->linesize, output_frame_->buf[0]->data, AV_PIX_FMT_RGBA,
                             width, height, rgba_alignment) < 0) {
        av_frame_unref(output_frame_.get());
        return false;
    }
    return true;
}

AVFrame *DisplayConverter::ensure_scratch(int width, int height) noexcept {
    if (!scratch_ || scratch_->width != width || scratch_->height != height) {
        auto scratch = make_av_frame();
        if (!scratch) return nullptr;
        scratch->width = width;
        scratch->height = height;
        scratch->format = AV_PIX_FMT_RGBA;
        if (av_frame_get_buffer(scratch.get(), rgba_alignment) < 0) return nullptr;
        scratch_ = std::move(scratch);
    }
    return scratch_.get();
}

Result<VideoImage> DisplayConverter::convert(AVFrame *source, const AVStream *stream, double timestamp) {
    if (!source || source->width <= 0 || source->height <= 0) return Status::fail("invalid video frame dimensions");

    const auto *descriptor = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(source->format));
    if (descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
        if (auto err = download_hardware_frame(source); !err) return err;
        descriptor = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(source->format));
    }

    const Geometry geom = compute_geometry(source, stream);
    if (geom.output_width <= 0 || geom.output_height <= 0) return Status::fail("video frame dimensions exceed limit");

    if (!sws_) {
        sws_.reset(sws_alloc_context());
        if (!sws_) return Status::oom();
        sws_->scaler = SWS_SCALE_BILINEAR;
        sws_->threads = 0;
    }

    if (!prepare_output_frame(geom.output_width, geom.output_height)) return Status::oom();

    AVFrame *target = geom.rotation != 0 ? ensure_scratch(geom.scaled_width, geom.scaled_height) : output_frame_.get();
    if (!target) {
        av_frame_unref(output_frame_.get());
        return Status::oom();
    }

    // Dynamic swscale consumes per-frame color metadata and caches its own graph.
    if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB) && source->colorspace == AVCOL_SPC_UNSPECIFIED)
        source->colorspace = source->height > 576 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
    target->colorspace = AVCOL_SPC_RGB;
    target->color_range = AVCOL_RANGE_JPEG;
    target->color_trc = source->color_trc;
    target->color_primaries = source->color_primaries;

    if (auto err = Status::av(sws_scale_frame(sws_.get(), target, source), "video conversion failed"); !err) {
        av_frame_unref(output_frame_.get());
        return err;
    }
    if (geom.rotation != 0)
        rotate_rgba(target->data[0], geom.scaled_width, geom.scaled_height, target->linesize[0], output_frame_->data[0],
                    output_frame_->linesize[0], geom.rotation);

    VideoImage result;
    result.buffer.reset(std::exchange(output_frame_->buf[0], nullptr));
    result.data = output_frame_->data[0];
    result.width = output_frame_->width;
    result.height = output_frame_->height;
    result.stride = output_frame_->linesize[0];
    result.timestamp = timestamp;
    av_frame_unref(output_frame_.get());
    return result;
}

} // namespace imvideo
