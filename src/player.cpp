#include <imvideo.hpp>

#include "media/video.hpp"
#include "playback/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace imvideo {

struct Player::Impl {
    std::atomic<bool> stop{false}; // Also read by FFmpeg's interrupt callback.
    AudioBuffer audio_buffer;
    std::optional<PlaybackScheduler> session;
    std::thread worker;

    std::mutex mutex;
    std::condition_variable changed;
    Snapshot status;
    int desired_sample_rate = 0;
    std::optional<int> pending_sample_rate;
    std::optional<double> target;
    bool seek_ok = false;
    bool resume = false;
    bool pending_play = false;

    ~Impl() {
        close();
    }

    void close() {
        audio_buffer.set_playing(false);
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        changed.notify_all();
        if (worker.joinable()) worker.join();
        session.reset();
        audio_buffer.flush();
        std::lock_guard lock(mutex);
        const float volume = status.volume;
        const bool loop = status.loop;
        status = {};
        status.volume = volume;
        status.loop = loop;
        pending_sample_rate.reset();
        target.reset();
        seek_ok = resume = pending_play = false;
    }

    void start(std::string uri) {
        close();
        std::lock_guard lock(mutex);
        stop = false;
        status.state = State::Opening;
        const int sample_rate = desired_sample_rate;
        try {
            worker = std::thread(&Impl::run, this, std::move(uri), sample_rate);
        } catch (const std::exception &ex) {
            status.error = ex.what();
            status.state = State::Error;
        }
    }

    void transition(State next) {
        status.state = next;
        resume = next == State::Playing;
        audio_buffer.set_playing(status.has_audio() && resume);
        changed.notify_all();
    }

    void run(std::string uri, int sample_rate) {
        try {
            session.emplace(uri, sample_rate, audio_buffer, stop);
            {
                std::lock_guard lock(mutex);
                if (stop) return;
                if (desired_sample_rate != sample_rate) {
                    const int updated = desired_sample_rate;
                    session->set_sample_rate(updated, 1.0);
                }
                auto initial = session->initial_status();
                initial.volume = status.volume;
                initial.loop = status.loop;
                const bool start_playing = std::exchange(pending_play, false);
                initial.state = start_playing ? State::Playing : State::Paused;
                status = std::move(initial);
                audio_buffer.set_playing(status.has_audio() && start_playing);
            }
            changed.notify_all();
            drive(*session);
        } catch (const std::exception &ex) {
            std::lock_guard lock(mutex);
            if (stop) return;
            pending_play = false;
            pending_sample_rate.reset();
            status.error = ex.what();
            transition(State::Error);
        }
    }

    void drive(PlaybackScheduler &playback) {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return stop || pending_sample_rate || target || status.state == State::Playing; });
            if (stop) return;
            const double rate = status.speed;
            if (pending_sample_rate) {
                const int next_rate = *pending_sample_rate;
                audio_buffer.set_playing(false);
                lock.unlock();
                const int actual = playback.set_sample_rate(next_rate, rate);
                lock.lock();
                status.sample_rate = actual;
                audio_buffer.set_playing(status.has_audio() && status.state == State::Playing);
                pending_sample_rate.reset();
                changed.notify_all();
                continue;
            }
            if (target) {
                const double seconds = *target;
                lock.unlock();
                const bool ok = playback.seek(seconds, rate);
                lock.lock();
                if (ok) {
                    status.position = seconds;
                    status.frame = {};
                    if (status.state == State::Ended) status.state = State::Paused;
                }
                seek_ok = ok;
                target.reset();
                changed.notify_all();
                continue;
            }
            if (std::exchange(resume, false)) playback.resume();
            lock.unlock();
            const double delay = playback.step(rate);
            lock.lock();
            if (stop || target || status.state != State::Playing) continue;
            if (playback.output) {
                status.frame.impl_ = std::make_shared<Frame::Impl>(std::move(playback.output), playback.position);
                status.position = playback.position;
            }
            if (playback.ended) {
                if (status.loop && status.seekable) {
                    lock.unlock();
                    if (!playback.seek(0, rate)) throw std::runtime_error("cannot restart input");
                    lock.lock();
                    status.position = 0;
                    status.frame = {};
                } else {
                    transition(State::Ended);
                }
            } else if (delay > 0) {
                changed.wait_for(lock, std::chrono::duration<double>(delay), [&] {
                    return stop || pending_sample_rate || target || resume || status.state != State::Playing ||
                           status.speed != rate;
                });
            }
        }
    }
};

Player::Player() : impl_(std::make_unique<Impl>()) {
}
Player::~Player() = default;
Player::Player(Player &&) noexcept = default;
Player &Player::operator=(Player &&) noexcept = default;

bool Player::open(std::string_view uri) {
    impl_->start(std::string(uri));
    std::unique_lock lock(impl_->mutex);
    impl_->changed.wait(lock, [&] { return impl_->stop || impl_->status.state != State::Opening; });
    return !impl_->stop && impl_->status.state != State::Error;
}

void Player::open_async(std::string_view uri) {
    impl_->start(std::string(uri));
}

void Player::close() {
    impl_->close();
}

void Player::play() {
    std::unique_lock lock(impl_->mutex);
    if (impl_->status.state == State::Opening) {
        impl_->pending_play = true;
        return;
    }
    if (impl_->status.state == State::Ended) {
        lock.unlock();
        if (!seek(0)) return;
        lock.lock();
    }
    if (impl_->status.state == State::Paused) impl_->transition(State::Playing);
}

void Player::pause() {
    std::lock_guard lock(impl_->mutex);
    impl_->pending_play = false;
    if (impl_->status.state == State::Playing) impl_->transition(State::Paused);
}

void Player::stop() {
    pause();
    seek(0);
}

bool Player::seek(double seconds) {
    if (!std::isfinite(seconds)) return false;
    std::unique_lock lock(impl_->mutex);
    const auto &state = impl_->status;
    if (!state.seekable || state.state == State::Error || impl_->stop) return false;
    const double upper = state.duration ? std::max(0.0, *state.duration) : std::max(0.0, seconds);
    impl_->target = std::clamp(seconds, 0.0, upper);
    impl_->changed.notify_all();
    impl_->changed.wait(lock, [&] { return !impl_->target || impl_->stop || state.state == State::Error; });
    return !impl_->stop && !impl_->target && impl_->seek_ok;
}

bool Player::set_speed(double speed) {
    if (!std::isfinite(speed) || speed < 0.25 || speed > 4) return false;
    std::lock_guard lock(impl_->mutex);
    if (!impl_->status.seekable || impl_->status.state == State::Error) return false;
    impl_->status.speed = speed;
    impl_->changed.notify_all();
    return true;
}

void Player::set_volume(float volume) {
    const float clamped = std::isnan(volume) ? 0.0F : std::clamp(volume, 0.0F, 1.0F);
    impl_->audio_buffer.set_volume(clamped);
    std::lock_guard lock(impl_->mutex);
    impl_->status.volume = clamped;
}

void Player::set_loop(bool loop) {
    std::lock_guard lock(impl_->mutex);
    impl_->status.loop = loop;
}

bool Player::set_sample_rate(int rate_hz) {
    if (rate_hz < 0) return false;
    std::unique_lock lock(impl_->mutex);
    impl_->desired_sample_rate = rate_hz;
    const auto state = impl_->status.state;
    if (state == State::Paused || state == State::Playing || state == State::Ended) {
        impl_->pending_sample_rate = rate_hz;
        impl_->changed.notify_all();
        impl_->changed.wait(lock, [&] {
            return !impl_->pending_sample_rate || impl_->stop || impl_->status.state == State::Error;
        });
    }
    return true;
}

std::size_t Player::read_audio(float *samples, std::size_t frames) noexcept {
    if (!impl_) {
        if (samples && frames > 0) std::fill_n(samples, frames * AudioBuffer::channels, 0.0F);
        return 0;
    }
    return impl_->audio_buffer.read(samples, frames);
}

Snapshot Player::snapshot() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

} // namespace imvideo
