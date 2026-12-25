#pragma once

#include "clock.hpp"
#include "media/audio.hpp"
#include "media/input.hpp"
#include "media/video.hpp"
#include "packet_queue.hpp"

#include <optional>
#include <utility>

namespace imvideo {

// Single-threaded playback state machine driven by the player worker.
// Coordinates demuxing, video/audio decoding, audio-master synchronization,
// and pre-conversion of the next display frame without C++ exceptions.
class PlaybackScheduler {
public:
    struct MediaInfo {
        std::optional<double> duration;
        bool seekable = false;
        bool live = false;
        int sample_rate = 0;
    };

    explicit PlaybackScheduler(AudioBuffer &audio_buffer) noexcept : audio_buffer_(audio_buffer) {
    }

    [[nodiscard]] Status open(const std::string &uri, int sample_rate, std::atomic<bool> &stop);
    [[nodiscard]] MediaInfo media_info() const noexcept;
    int configure_audio(int sample_rate, double speed);
    [[nodiscard]] Result<bool> seek(double seconds, double speed);
    void resume() noexcept;
    // Advance one incremental unit of work and return the wait delay in seconds.
    [[nodiscard]] Result<double> step(double speed);

    [[nodiscard]] bool ended() const noexcept {
        return ended_;
    }
    [[nodiscard]] VideoImage take_output() noexcept {
        return std::exchange(output_, {});
    }

private:
    struct Track {
        enum class State { NeedPacket,
                           Receiving,
                           Ready,
                           Finished };

        PacketQueue packets;
        AvFramePtr frame = make_av_frame();
        State state = State::NeedPacket;

        [[nodiscard]] bool ready() const noexcept {
            return state == State::Ready;
        }
        [[nodiscard]] bool finished() const noexcept {
            return state == State::Finished;
        }
        [[nodiscard]] bool needs_input() const noexcept {
            return state == State::NeedPacket && packets.empty();
        }
        void clear() noexcept;
        void consume() noexcept;
        [[nodiscard]] Result<bool> decode(AVCodecContext *codec, AVPacket *packet, bool eof);
    };

    [[nodiscard]] double rate() const noexcept {
        return clock_.rate();
    }
    bool open_audio(int sample_rate);
    void disable_audio() noexcept;
    [[nodiscard]] Status change_rate(double speed);
    [[nodiscard]] Result<bool> feed_audio(double now, double queued);
    void publish(VideoImage frame) noexcept;
    [[nodiscard]] Status prepare_video(double now);
    [[nodiscard]] Result<double> read_packet();

    MediaInput media_;
    AudioBuffer &audio_buffer_;
    AudioPipeline audio_;
    Track video_;
    Track sound_;
    VideoImage prepared_;
    VideoImage output_;
    AvPacketPtr packet_ = make_av_packet();
    DisplayConverter display_;
    PlaybackClock clock_;

    bool eof_ = false;
    bool drained_ = false;
    bool first_ = true;
    bool ended_ = false;
    PlaybackClock::Time last_display_{};
    double position_ = 0;
    double discard_before_ = 0;
    double next_audio_ = 0;
};

} // namespace imvideo
