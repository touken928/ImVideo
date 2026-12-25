#pragma once

#include <imvideo.hpp>

#include "clock.hpp"
#include "media/audio.hpp"
#include "media/input.hpp"
#include "media/video.hpp"
#include "packet_queue.hpp"

#include <utility>

namespace imvideo {

// Single-threaded playback state machine driven by the player worker.
// Coordinates demuxing, video/audio decoding, audio-master synchronization,
// and pre-conversion of the next display frame.
class PlaybackScheduler {
public:
    PlaybackScheduler(const std::string &uri, int sample_rate, AudioBuffer &audio_buffer, std::atomic<bool> &stop);

    [[nodiscard]] Snapshot initial_status() const;
    int set_sample_rate(int sample_rate, double speed);
    bool seek(double seconds, double speed);
    void resume();
    // Advance one incremental unit of work and return the wait delay in seconds.
    double step(double speed);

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
        bool decode(AVCodecContext *codec, AVPacket *packet, bool eof);
    };

    [[nodiscard]] double rate() const noexcept {
        return clock_.rate();
    }
    bool open_audio(int sample_rate, double speed);
    void disable_audio() noexcept;
    void change_rate(double speed);
    bool feed_audio(double now, double queued);
    void publish(VideoImage frame);
    void prepare_video(double now);
    double read_packet();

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
