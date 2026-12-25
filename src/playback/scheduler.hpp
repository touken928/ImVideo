#pragma once

#include <imvideo.hpp>

#include "clock.hpp"
#include "media/audio.hpp"
#include "media/input.hpp"
#include "media/video.hpp"
#include "packet_queue.hpp"

namespace imvideo {

// The worker opens the input and drives decoding. The control thread
// releases the session after joining the worker.
class PlaybackScheduler {
public:
    PlaybackScheduler(const std::string &uri, int sample_rate, AudioBuffer &audio_buffer,
                      std::atomic<bool> &stop);
    Snapshot initial_status() const;
    int set_sample_rate(int sample_rate, double speed);
    bool seek(double seconds, double speed);
    void resume();
    // Advance one operation and return the delay in seconds until the next step.
    double step(double speed);

    bool ended = false;
    double position = 0;
    AvFramePtr output;

private:
    struct Track {
        PacketQueue packets;
        AvFramePtr frame = make_av_frame();
        enum class State { NeedPacket,
                           Receiving,
                           Ready,
                           Finished };
        State state = State::NeedPacket;
        bool ready() const {
            return state == State::Ready;
        }
        bool finished() const {
            return state == State::Finished;
        }
        bool needs_input() const {
            return state == State::NeedPacket && packets.empty();
        }
        void clear();
        void consume();
        bool decode(AVCodecContext *codec, AVPacket *packet, bool eof);
    };

    struct PreparedFrame {
        AvFramePtr frame;
        double seconds = 0;
    };

    double rate() const {
        return clock_.rate();
    }
    void change_rate(double speed);
    bool feed_audio(double now, double queued);
    void publish(AvFramePtr frame, double seconds);
    void prepare_video(double now);
    double read();

    MediaInput media_;
    AudioBuffer &audio_buffer_;
    AudioPipeline audio_;
    Track video_;
    Track sound_;
    PreparedFrame prepared_;
    AvPacketPtr packet_ = make_av_packet();
    DisplayConverter display_;
    PlaybackClock clock_;
    bool eof_ = false;
    bool drained_ = false;
    bool first_ = true;
    PlaybackClock::Time last_display_{};
    double discard_before_ = 0;
    double next_audio_ = 0;
};

} // namespace imvideo
