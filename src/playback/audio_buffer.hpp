#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace imvideo {

// Lock-free SPSC interleaved stereo float32 PCM ring buffer.
// Producer: playback worker thread (or control thread after worker joins).
// Consumer: real-time audio thread via read().
// Control:  set_playing() and set_volume() may be called from any thread.
class AudioBuffer {
public:
    static constexpr std::size_t channels = 2;
    static constexpr std::size_t capacity = 131072; // Power of 2 (~2.73 s at 48 kHz)
    static constexpr std::size_t mask = capacity - 1;

    void allocate() {
        if (!storage_) storage_ = std::make_unique<float[]>(capacity * channels);
    }

    // Producer-only. Writes up to `frames` interleaved stereo float32 frames.
    std::size_t write(const float *samples, std::size_t frames) noexcept {
        if (!storage_ || !samples || frames == 0) return 0;
        const std::uint64_t w = write_index_.load(std::memory_order_relaxed);
        const std::uint64_t r = read_index_.load(std::memory_order_acquire);
        const std::size_t used = static_cast<std::size_t>(w - r);
        const std::size_t free = used < capacity ? capacity - used : 0;
        const std::size_t count = std::min(frames, free);
        if (count == 0) return 0;

        const std::size_t offset = static_cast<std::size_t>(w & mask);
        const std::size_t first = std::min(count, capacity - offset);
        std::copy_n(samples, first * channels, storage_.get() + offset * channels);
        if (count > first) std::copy_n(samples + first * channels, (count - first) * channels, storage_.get());
        write_index_.store(w + count, std::memory_order_release);
        return count;
    }

    // Producer-only. Logically discards buffered samples without racing with
    // the consumer and resets written/consumed frame counters.
    void flush() noexcept {
        const std::uint64_t w = write_index_.load(std::memory_order_relaxed);
        epoch_start_.store(w, std::memory_order_release);
    }

    // Producer-only queries relative to the latest flush().
    [[nodiscard]] std::uint64_t written_frames() const noexcept {
        const std::uint64_t w = write_index_.load(std::memory_order_relaxed);
        const std::uint64_t epoch = epoch_start_.load(std::memory_order_relaxed);
        return w - epoch;
    }

    [[nodiscard]] std::uint64_t consumed_frames() const noexcept {
        const std::uint64_t r = read_index_.load(std::memory_order_acquire);
        const std::uint64_t epoch = epoch_start_.load(std::memory_order_relaxed);
        return r > epoch ? r - epoch : 0;
    }

    void set_playing(bool playing) noexcept {
        playing_.store(playing, std::memory_order_release);
    }
    void set_volume(float volume) noexcept {
        volume_.store(volume, std::memory_order_release);
    }

    // Consumer-only (real-time safe, lock-free).
    // Reads up to `frames` stereo float32 frames with volume applied and
    // zero-fills any remaining frames. Returns the number of frames read.
    std::size_t read(float *samples, std::size_t frames) noexcept {
        if (!samples || frames == 0) return 0;
        if (!playing_.load(std::memory_order_acquire)) {
            advance_discard();
            std::fill_n(samples, frames * channels, 0.0F);
            return 0;
        }

        const std::uint64_t r = advance_discard();
        const std::uint64_t w = write_index_.load(std::memory_order_acquire);
        const std::size_t avail = w > r ? static_cast<std::size_t>(w - r) : 0;
        const std::size_t count = std::min(frames, avail);
        const float gain = volume_.load(std::memory_order_relaxed);

        if (count > 0) {
            const std::size_t offset = static_cast<std::size_t>(r & mask);
            const std::size_t first = std::min(count, capacity - offset);
            const float *src1 = storage_.get() + offset * channels;
            for (std::size_t i = 0; i < first * channels; ++i)
                samples[i] = src1[i] * gain;
            if (count > first) {
                const float *src2 = storage_.get();
                float *dst2 = samples + first * channels;
                for (std::size_t i = 0; i < (count - first) * channels; ++i)
                    dst2[i] = src2[i] * gain;
            }
            read_index_.store(r + count, std::memory_order_release);
        }
        if (count < frames) std::fill_n(samples + count * channels, (frames - count) * channels, 0.0F);
        return count;
    }

private:
    std::uint64_t advance_discard() noexcept {
        std::uint64_t r = read_index_.load(std::memory_order_relaxed);
        const std::uint64_t epoch = epoch_start_.load(std::memory_order_acquire);
        if (r < epoch) {
            r = epoch;
            read_index_.store(r, std::memory_order_release);
        }
        return r;
    }

    std::unique_ptr<float[]> storage_;
    std::atomic<std::uint64_t> write_index_{0};
    std::atomic<std::uint64_t> read_index_{0};
    std::atomic<std::uint64_t> epoch_start_{0};
    std::atomic<bool> playing_{false};
    std::atomic<float> volume_{1.0F};
};

} // namespace imvideo
