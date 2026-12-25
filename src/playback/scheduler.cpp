#include "scheduler.hpp"

#include <algorithm>
#include <cmath>

namespace imvideo {
namespace {
using Clock = PlaybackClock::Clock;
constexpr double max_audio_lead = 0.5;
constexpr double timestamp_slack = 0.0005;
constexpr double poll_interval = 0.005;
constexpr double gap_threshold = 0.05;
constexpr double late_drop_threshold = 0.08;
constexpr auto max_drop_interval = std::chrono::milliseconds(100);
} // namespace

Status PlaybackScheduler::open(const std::string &uri, int sample_rate, std::atomic<bool> &stop) {
    if (!packet_ || !video_.frame || !sound_.frame) return Status::oom();
    if (auto err = media_.open(uri, stop); !err) return err;
    if (sample_rate > 0) open_audio(sample_rate, 1.0);
    clock_.reset(0, 1.0, Clock::now());
    return Status::success();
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

bool PlaybackScheduler::open_audio(int sample_rate, double speed) {
    if (!media_.audio_codec()) {
        if (!media_.open_audio()) {
            disable_audio();
            return false;
        }
    }
    if (!media_.audio_codec()) return false;
    if (!audio_.open(media_.audio_codec(), audio_buffer_, sample_rate, speed)) {
        disable_audio();
        return false;
    }
    return true;
}

void PlaybackScheduler::disable_audio() noexcept {
    audio_.close();
    media_.disable_audio();
}

int PlaybackScheduler::set_sample_rate(int sample_rate, double speed) {
    if (sample_rate == audio_.sample_rate()) return audio_.sample_rate();
    audio_.close();
    sound_.clear();
    drained_ = false;

    if (sample_rate <= 0 || !open_audio(sample_rate, speed)) {
        media_.disable_audio();
        clock_.anchor(position_, Clock::now());
        return 0;
    }
    if (media_.seekable()) {
        auto sought = seek(position_, speed);
        if (!sought || !*sought) {
            disable_audio();
            clock_.anchor(position_, Clock::now());
            return 0;
        }
    } else {
        clock_.reset(position_, speed, Clock::now());
        next_audio_ = position_;
    }
    return audio_.sample_rate();
}

void PlaybackScheduler::Track::consume() noexcept {
    av_frame_unref(frame.get());
    state = State::Receiving;
}

void PlaybackScheduler::Track::clear() noexcept {
    packets.clear();
    av_frame_unref(frame.get());
    state = State::NeedPacket;
}

// Drain all output before sending another packet, including multi-frame packets.
// The caller holds at most one decoded frame per track between steps.
Result<bool> PlaybackScheduler::Track::decode(AVCodecContext *codec, AVPacket *packet, bool eof) {
    if (ready() || finished()) return false;
    if (state == State::NeedPacket) {
        const bool have_packet = packets.pop(packet);
        if (!have_packet && !eof) return false;
        const int sent = avcodec_send_packet(codec, have_packet ? packet : nullptr);
        av_packet_unref(packet);
        if (auto err = Status::av(sent, "decoder rejected packet"); !err) return err;
    }
    const int result = avcodec_receive_frame(codec, frame.get());
    if (result == AVERROR(EAGAIN))
        state = State::NeedPacket;
    else if (result == AVERROR_EOF)
        state = State::Finished;
    else {
        if (auto err = Status::av(result, "frame decode failed"); !err) return err;
        state = State::Ready;
    }
    return true;
}

Result<bool> PlaybackScheduler::seek(double seconds, double speed) {
    if (!media_.seek(seconds)) return false;
    if (audio_.opened() && !audio_.reset_tempo(speed)) return Status::fail("cannot reset audio processing");
    output_ = {};
    prepared_ = {};
    video_.clear();
    sound_.clear();
    eof_ = drained_ = ended_ = false;
    first_ = true;
    position_ = discard_before_ = next_audio_ = seconds;
    clock_.reset(seconds, speed, Clock::now());
    return true;
}

void PlaybackScheduler::resume() noexcept {
    clock_.anchor(position_, Clock::now());
}

Status PlaybackScheduler::change_rate(double speed) {
    if (!audio_.opened()) {
        clock_.reset(position_, speed, Clock::now());
        return Status::success();
    }
    // Refill from the presented position; flushing alone loses queued audio.
    auto sought = seek(position_, speed);
    if (!sought) return std::move(sought).status();
    if (!*sought) return Status::fail("cannot reposition for speed change");
    return Status::success();
}

Result<double> PlaybackScheduler::read_packet() {
    const int result = media_.read_frame(packet_.get());
    if (result == AVERROR(EAGAIN)) return poll_interval;
    if (result == AVERROR_EOF) {
        eof_ = true;
        return 0.0;
    }
    if (auto err = Status::av(result, "input read failed"); !err) return err;
    const int index = packet_->stream_index;
    if (index == media_.video_stream()) {
        if (!video_.packets.push(packet_.get())) return Status::oom();
    } else if (index == media_.audio_stream()) {
        if (!sound_.packets.push(packet_.get())) return Status::oom();
    }
    av_packet_unref(packet_.get());
    return 0.0;
}

Result<bool> PlaybackScheduler::feed_audio(double now, double queued) {
    if (sound_.finished()) {
        if (drained_) return false;
        if (!audio_.drain()) return Status::fail("cannot drain audio");
        drained_ = true;
        return true;
    }
    if (!media_.live() && queued >= max_audio_lead) return false;
    if (!sound_.ready()) return sound_.decode(media_.audio_codec(), packet_.get(), eof_);

    const double seconds = media_.timestamp(*sound_.frame, media_.audio_stream(), next_audio_);
    if (seconds + timestamp_slack >= discard_before_) {
        // Hold the first frame after a PTS gap while queued samples drain and video catches up.
        const bool gap = std::abs(seconds - next_audio_) > gap_threshold;
        if (gap && !media_.live() && (queued > PlaybackClock::drain_slack || seconds > now + poll_interval * rate()))
            return false;
        if (gap || !audio_.wrote_samples()) clock_.align_audio(seconds, audio_.written_seconds());
        next_audio_ = seconds + static_cast<double>(sound_.frame->nb_samples) / std::max(1, sound_.frame->sample_rate);
        if (!audio_.consume(sound_.frame.get())) return Status::fail("audio conversion failed");
    }
    sound_.consume();
    return true;
}

void PlaybackScheduler::publish(VideoImage frame) noexcept {
    position_ = frame.timestamp;
    output_ = std::move(frame);
    last_display_ = Clock::now();
    if (first_ && !audio_.opened()) clock_.anchor(position_, last_display_);
    first_ = false;
}

Status PlaybackScheduler::prepare_video(double now) {
    const double seconds = media_.timestamp(*video_.frame, media_.video_stream(), now);
    // Under sustained overload, still show progress at least every 100 ms.
    const bool late = !media_.live() && !first_ && now - seconds > late_drop_threshold * rate() &&
                      Clock::now() - last_display_ < max_drop_interval;
    if (!late && seconds + timestamp_slack >= discard_before_) {
        auto converted = display_.convert(video_.frame.get(), media_.video_av_stream(), seconds);
        if (!converted) return std::move(converted).status();
        if (media_.live() || seconds <= now)
            publish(std::move(*converted));
        else
            prepared_ = std::move(*converted);
    }
    video_.consume();
    return Status::success();
}

Result<double> PlaybackScheduler::step(double speed) {
    if (speed != rate()) {
        if (auto err = change_rate(speed); !err) return err;
    }
    if (output_) return 0.0; // Still pending after a pause during conversion.

    const bool audio = audio_.opened();
    const double played = audio ? audio_.consumed_seconds() : 0;
    const double written = audio_.written_seconds();
    const double queued = written - played;
    const double now = clock_.position(Clock::now(), played, written);

    double delay = poll_interval;
    if (prepared_) {
        const double due = (prepared_.timestamp - now) / rate();
        if (media_.live() || due <= 0) {
            publish(std::exchange(prepared_, {}));
            return 0.0;
        }
        delay = audio ? std::min(delay, due) : due;
    } else if (video_.ready()) {
        // Pre-convert the next frame before its presentation timestamp arrives.
        if (auto err = prepare_video(now); !err) return err;
        return 0.0;
    }

    if (audio) {
        auto fed = feed_audio(now, queued);
        if (!fed) return std::move(fed).status();
        if (*fed) return 0.0;
    }
    if (!video_.ready() && !video_.finished()) {
        auto decoded = video_.decode(media_.video_codec(), packet_.get(), eof_);
        if (!decoded) return std::move(decoded).status();
        if (*decoded) return 0.0;
    }

    // Only read when a decoder needs input; full queues suppress read-ahead, never presentation.
    const bool need_video = video_.needs_input();
    const bool need_audio = audio && sound_.needs_input() && (media_.live() || queued < max_audio_lead);
    if (!eof_ && (need_video || need_audio) && !video_.packets.full() && !sound_.packets.full()) return read_packet();

    ended_ = !prepared_ && video_.finished() &&
             (!audio || (drained_ && (media_.live() || queued <= PlaybackClock::drain_slack)));
    return delay;
}

} // namespace imvideo
