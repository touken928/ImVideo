#include "video.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace imvideo {

Frame::operator bool() const noexcept {
    return impl_ && impl_->av_frame && impl_->av_frame->data[0] != nullptr;
}
const std::uint8_t *Frame::data() const noexcept {
    return *this ? impl_->av_frame->data[0] : nullptr;
}
int Frame::width() const noexcept {
    return *this ? impl_->av_frame->width : 0;
}
int Frame::height() const noexcept {
    return *this ? impl_->av_frame->height : 0;
}
int Frame::stride() const noexcept {
    return *this ? impl_->av_frame->linesize[0] : 0;
}
std::size_t Frame::size_bytes() const noexcept {
    if (!*this || impl_->av_frame->linesize[0] <= 0 || impl_->av_frame->height <= 0) return 0;
    return static_cast<std::size_t>(impl_->av_frame->linesize[0]) * static_cast<std::size_t>(impl_->av_frame->height);
}
float Frame::aspect_ratio() const noexcept {
    const int h = height();
    return h > 0 ? static_cast<float>(width()) / static_cast<float>(h) : 0.0F;
}
double Frame::timestamp() const noexcept {
    return *this ? impl_->timestamp : 0;
}
bool Frame::operator==(const Frame &other) const noexcept {
    return impl_ == other.impl_;
}
bool Frame::operator!=(const Frame &other) const noexcept {
    return !(*this == other);
}

namespace {

int normalize_rotation(double angle) {
    if (!std::isfinite(angle)) return 0;
    int rounded = static_cast<int>(std::lround(angle)) % 360;
    if (rounded < 0) rounded += 360;
    if (rounded == 90 || rounded == 180 || rounded == 270) return rounded;
    return 0;
}

bool rotation_from_matrix(const std::uint8_t *data, std::size_t size, int &rotation) {
    if (!data || size < 9 * sizeof(std::int32_t)) return false;
    std::int32_t matrix[9];
    std::memcpy(matrix, data, sizeof(matrix));
    const auto angle = av_display_rotation_get(matrix);
    // The matrix angle is counterclockwise. Metadata and display use clockwise degrees.
    rotation = normalize_rotation(-angle);
    return true;
}

int display_rotation_degrees(const AVFrame *frame, const AVStream *stream) {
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
                 std::uint8_t *destination, int destination_stride, int clockwise_degrees) {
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
    const bool right = clockwise_degrees == 90;
    // Keep a short strip of destination rows hot during the transpose.
    for (int column = 0; column < source_width; column += 32) {
        for (int y = 0; y < source_height; ++y) {
            for (int x = column; x < std::min(column + 32, source_width); ++x) {
                const int output_x = right ? source_height - 1 - y : y;
                const int output_y = right ? x : source_width - 1 - x;
                std::memcpy(destination + static_cast<std::size_t>(output_y) * destination_stride +
                                static_cast<std::size_t>(output_x) * 4,
                            source + static_cast<std::size_t>(y) * source_stride + static_cast<std::size_t>(x) * 4, 4);
            }
        }
    }
}
} // namespace

DisplayConverter::~DisplayConverter() {
    sws_free_context(&sws_);
    av_buffer_pool_uninit(&rgba_pool_);
}

AvFramePtr DisplayConverter::convert(AVFrame *source, const AVStream *stream) {
    if (!source || source->width <= 0 || source->height <= 0) return {};
    const auto *descriptor = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(source->format));
    if (descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
        if (!download_) download_ = make_av_frame();
        if (!download_) throw std::bad_alloc();
        check_av(av_hwframe_transfer_data(download_.get(), source, 0), "hardware frame transfer failed");
        check_av(av_frame_copy_props(download_.get(), source), "cannot copy hardware frame properties");
        // The caller owns the decoded frame and releases it after conversion.
        av_frame_unref(source);
        av_frame_move_ref(source, download_.get());
        descriptor = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(source->format));
    }
    int scaled_width = source->width;
    int scaled_height = source->height;
    AVRational sar = source->sample_aspect_ratio;
    if ((sar.num <= 0 || sar.den <= 0) && stream) sar = stream->sample_aspect_ratio;
    if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) {
        const auto width = std::max<std::int64_t>(1, av_rescale(source->width, sar.num, sar.den));
        if (width > maximum_display_dimension) return {};
        scaled_width = static_cast<int>(width);
    }
    const int rotation = display_rotation_degrees(source, stream);
    const bool swap_axes = rotation == 90 || rotation == 270;
    const int output_width = swap_axes ? scaled_height : scaled_width;
    const int output_height = swap_axes ? scaled_width : scaled_height;
    if (output_width > maximum_display_dimension || output_height > maximum_display_dimension) return {};

    if (!sws_) {
        sws_ = sws_alloc_context();
        if (!sws_) return {};
        sws_->scaler = SWS_SCALE_BILINEAR;
        sws_->threads = 0;
    }

    auto output = make_av_frame();
    if (!output) return {};
    output->format = AV_PIX_FMT_RGBA;
    output->width = output_width;
    output->height = output_height;
    const int bytes = av_image_get_buffer_size(AV_PIX_FMT_RGBA, output->width, output->height, 32);
    if (bytes <= 0) return {};
    if (!rgba_pool_ || pool_size_ != bytes) {
        av_buffer_pool_uninit(&rgba_pool_);
        rgba_pool_ = av_buffer_pool_init(static_cast<std::size_t>(bytes), nullptr);
        pool_size_ = bytes;
    }
    output->buf[0] = rgba_pool_ ? av_buffer_pool_get(rgba_pool_) : nullptr;
    if (!output->buf[0] || av_image_fill_arrays(output->data, output->linesize, output->buf[0]->data, AV_PIX_FMT_RGBA,
                                                output->width, output->height, 32) < 0)
        return {};

    AVFrame *target = output.get();
    if (rotation != 0) {
        if (!scratch_ || scratch_->width != scaled_width || scratch_->height != scaled_height) {
            auto scratch = make_av_frame();
            if (!scratch) return {};
            scratch->width = scaled_width;
            scratch->height = scaled_height;
            scratch->format = AV_PIX_FMT_RGBA;
            if (av_frame_get_buffer(scratch.get(), 32) < 0) return {};
            scratch_ = std::move(scratch);
        }
        target = scratch_.get();
    }

    // Dynamic swscale consumes per-frame color metadata and caches its own graph.
    if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB) && source->colorspace == AVCOL_SPC_UNSPECIFIED)
        source->colorspace = source->height > 576 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
    target->colorspace = AVCOL_SPC_RGB;
    target->color_range = AVCOL_RANGE_JPEG;
    target->color_trc = source->color_trc;
    target->color_primaries = source->color_primaries;
    check_av(sws_scale_frame(sws_, target, source), "video conversion failed");
    if (rotation != 0)
        rotate_rgba(target->data[0], scaled_width, scaled_height, target->linesize[0], output->data[0],
                    output->linesize[0], rotation);
    return output;
}

} // namespace imvideo
