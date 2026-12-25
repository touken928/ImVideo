#pragma once

#include "media/ffmpeg.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace imvideo {

// A decoder-thread queue. Packet headers are allocated lazily, reused across
// read-ahead/seek cycles, and released with the current media session.
class PacketQueue {
public:
    static constexpr std::size_t capacity = 64;

    // Admit the packet just read, then stop prefetching even when one large
    // keyframe alone crosses this watermark.
    static constexpr std::size_t byte_limit = 16 * 1024 * 1024;

    [[nodiscard]] bool empty() const noexcept {
        return size_ == 0;
    }
    [[nodiscard]] bool full() const noexcept {
        return size_ == capacity || bytes_ >= byte_limit;
    }

    bool push(AVPacket *packet) noexcept {
        if (full()) return false;
        auto &slot = packets_[(head_ + size_) % capacity];
        if (!slot) slot = make_av_packet();
        if (!slot) return false;
        bytes_ += static_cast<std::size_t>(std::max(0, packet->size));
        av_packet_move_ref(slot.get(), packet);
        ++size_;
        return true;
    }

    bool pop(AVPacket *packet) noexcept {
        if (empty()) return false;
        av_packet_unref(packet);
        av_packet_move_ref(packet, packets_[head_].get());
        head_ = (head_ + 1) % capacity;
        bytes_ -= static_cast<std::size_t>(std::max(0, packet->size));
        --size_;
        return true;
    }

    void clear() noexcept {
        while (!empty()) {
            av_packet_unref(packets_[head_].get());
            head_ = (head_ + 1) % capacity;
            --size_;
        }
        head_ = bytes_ = 0;
    }

private:
    std::array<AvPacketPtr, capacity> packets_;
    std::size_t bytes_ = 0;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
};

} // namespace imvideo
