#include "scheduler.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace imvideo {
namespace {
using Clock = PlaybackClock::Clock;
constexpr double max_buffer = 0.5;
constexpr double timestamp_slack = 0.0005;
constexpr double poll_interval = 0.005;
constexpr double gap_threshold = 0.05;
} // namespace

PlaybackScheduler::PlaybackScheduler(const std::string &uri, int sample_rate, AudioBuffer &audio_buffer,
                                     std::atomic<bool> &stop)
    : media_(uri, stop), audio_buffer_(audio_buffer) {
    if (!packet_ || !video_.frame || !sound_.frame) throw std::bad_alloc();
    if (sample_rate > 0) {
        try {
            media_.open_audio();
            if (media_.audio_codec() && !audio_.open(media_.audio_codec(), audio_buffer_, sample_rate, 1))
                throw std::runtime_error("cannot open audio output");
        } catch (const std::runtime_error &) {
            audio_.close();
            media_.disable_audio();
        }
    }
    clock_.reset(0, 1, Clock::now());
}

Snapshot PlaybackScheduler::initial_status() const {
    Snapshot status;
    status.state = State::Paused;
    if (media_.duration() > 0) status.duration = media_.duration();
    status.seekable = media_.seekable();
    status.live = media_.live();
    status.sample_rate = audio_.sample_rate();
    return status;
}

int PlaybackScheduler::set_sample_rate(int sample_rate, double speed) {
    if (sample_rate == audio_.sample_rate()) return audio_.sample_rate();
    audio_.close();
    sound_.clear();
    drained_ = false;
    if (sample_rate <= 0) {
        media_.disable_audio();
        clock_.anchor(position, Clock::now());
        return 0;
    }
    try {
        if (!media_.audio_codec()) media_.open_audio();
        if (media_.audio_codec() && !audio_.open(media_.audio_codec(), audio_buffer_, sample_rate, speed))
            throw std::runtime_error("cannot open audio output");
    } catch (const std::runtime_error &) {
        audio_.close();
        media_.disable_audio();
        clock_.anchor(position, Clock::now());
        return 0;
    }
    if (!audio_.opened()) {
        clock_.anchor(position, Clock::now());
        return 0;
    }
    if (media_.seekable()) {
        if (!seek(position, speed)) {
            audio_.close();
            media_.disable_audio();
            clock_.anchor(position, Clock::now());
            return 0;
        }
    } else {
        clock_.reset(position, speed, Clock::now());
        next_audio_ = position;
    }
    return audio_.sample_rate();
}

void PlaybackScheduler::Track::consume() {
    av_frame_unref(frame.get());
    state = State::Receiving;
}

void PlaybackScheduler::Track::clear() {
    packets.clear();
    av_frame_unref(frame.get());
    state = State::NeedPacket;
}

// Drain all output before sending another packet, including multi-frame packets.
// The caller holds at most one decoded frame per track between steps.
bool PlaybackScheduler::Track::decode(AVCodecContext *codec, AVPacket *packet, bool eof) {
    if (ready() || finished()) return false;
    if (state == State::NeedPacket) {
        const bool have_packet = packets.pop(packet);
        if (!have_packet && !eof) return false;
        const int sent = avcodec_send_packet(codec, have_packet ? packet : nullptr);
        av_packet_unref(packet);
        check_av(sent, "decoder rejected packet");
    }
    const int result = avcodec_receive_frame(codec, frame.get());
    if (result == AVERROR(EAGAIN))
        state = State::NeedPacket;
    else if (result == AVERROR_EOF)
        state = State::Finished;
    else {
        check_av(result, "frame decode failed");
        state = State::Ready;
    }
    return true;
}

bool PlaybackScheduler::seek(double seconds, double speed) {
    if (!media_.seek(seconds)) return false;
    if (audio_.opened() && !audio_.reset_tempo(speed)) throw std::runtime_error("cannot reset audio processing");
    output.reset();
    prepared_ = {};
    video_.clear();
    sound_.clear();
    eof_ = drained_ = ended = false;
    first_ = true;
    position = discard_before_ = next_audio_ = seconds;
    clock_.reset(seconds, speed, Clock::now());
    return true;
}

void PlaybackScheduler::resume() {
    clock_.anchor(position, Clock::now());
}

void PlaybackScheduler::change_rate(double speed) {
    if (!audio_.opened()) {
        clock_.reset(position, speed, Clock::now());
        return;
    }
    // Refill from the presented position. Flushing alone loses queued audio.
    if (!seek(position, speed)) throw std::runtime_error("cannot reposition for speed change");
}

double PlaybackScheduler::read() {
    const int result = media_.read_frame(packet_.get());
    if (result == AVERROR(EAGAIN)) return poll_interval;
    if (result == AVERROR_EOF) {
        eof_ = true;
        return 0;
    }
    check_av(result, "input read failed");
    const auto index = packet_->stream_index;
    if (index == media_.video_stream()) {
        if (!video_.packets.push(packet_.get())) throw std::bad_alloc();
    } else if (index == media_.audio_stream()) {
        if (!sound_.packets.push(packet_.get())) throw std::bad_alloc();
    }
    av_packet_unref(packet_.get());
    return 0;
}

bool PlaybackScheduler::feed_audio(double now, double queued) {
    if (sound_.finished()) {
        if (drained_) return false;
        if (!audio_.drain()) throw std::runtime_error("cannot drain audio");
        drained_ = true;
        return true;
    }
    if (!media_.live() && queued >= max_buffer) return false;
    if (!sound_.ready()) return sound_.decode(media_.audio_codec(), packet_.get(), eof_);

    const double seconds = media_.timestamp(*sound_.frame, media_.audio_stream(), next_audio_);
    if (seconds + timestamp_slack >= discard_before_) {
        // A gap belongs on the media timeline. Keep the first frame after it
        // pending while video advances and previously queued samples drain.
        const bool gap = std::abs(seconds - next_audio_) > gap_threshold;
        if (gap && !media_.live() && (queued > PlaybackClock::drain_slack || seconds > now + poll_interval * rate()))
            return false;
        if (gap || !audio_.wrote_samples()) clock_.align_audio(seconds, audio_.written_seconds());
        next_audio_ = seconds + double(sound_.frame->nb_samples) / std::max(1, sound_.frame->sample_rate);
        if (!audio_.consume(sound_.frame.get())) throw std::runtime_error("audio conversion failed");
    }
    sound_.consume();
    return true;
}

void PlaybackScheduler::publish(AvFramePtr frame, double seconds) {
    output = std::move(frame);
    position = seconds;
    last_display_ = Clock::now();
    if (first_ && !audio_.opened()) clock_.anchor(seconds, last_display_);
    first_ = false;
}

void PlaybackScheduler::prepare_video(double now) {
    const double seconds = media_.timestamp(*video_.frame, media_.video_stream(), now);
    // Under sustained overload, still show progress at least every 100 ms.
    const bool late = !media_.live() && !first_ && now - seconds > 0.08 * rate() &&
                      Clock::now() - last_display_ < std::chrono::milliseconds(100);
    if (!late && seconds + timestamp_slack >= discard_before_) {
        AvFramePtr converted = display_.convert(video_.frame.get(), media_.video_av_stream());
        if (!converted) throw std::runtime_error("video conversion failed");
        if (media_.live() || seconds <= now)
            publish(std::move(converted), seconds);
        else
            prepared_ = {std::move(converted), seconds};
    }
    video_.consume();
}

double PlaybackScheduler::step(double speed) {
    if (speed != rate()) change_rate(speed);
    if (output) return 0; // Still pending after a pause during conversion.

    const bool audio = audio_.opened();
    const double played = audio ? audio_.consumed_seconds() : 0;
    const double written = audio_.written_seconds();
    const double queued = written - played;
    const double now = clock_.position(Clock::now(), played, written);

    double delay = poll_interval;
    if (prepared_.frame) {
        const double due = (prepared_.seconds - now) / rate();
        if (media_.live() || due <= 0) {
            publish(std::move(prepared_.frame), prepared_.seconds);
            return 0;
        }
        delay = audio ? std::min(delay, due) : due;
    } else if (video_.ready()) {
        // Pre-convert the next video frame before its presentation time arrives.
        prepare_video(now);
        return 0;
    }

    if (audio && feed_audio(now, queued)) return 0;
    if (!video_.ready() && !video_.finished()) {
        if (video_.decode(media_.video_codec(), packet_.get(), eof_)) return 0;
    }

    // Only read when a decoder needs input. Full queues suppress read-ahead,
    // never presentation. In particular a missing audio track cannot stall video.
    const bool need_video = video_.needs_input();
    const bool need_audio = audio && sound_.needs_input() && (media_.live() || queued < max_buffer);
    if (!eof_ && (need_video || need_audio) && !video_.packets.full() && !sound_.packets.full()) return read();
    ended = !prepared_.frame && video_.finished() &&
            (!audio || (drained_ && (media_.live() || queued <= PlaybackClock::drain_slack)));
    return delay;
}
} // namespace imvideo
