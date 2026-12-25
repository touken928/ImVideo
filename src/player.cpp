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
    std::optional<double> target;
    bool seek_ok = false;
    bool resume = false;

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
        status = {};
        status.volume = volume;
        target.reset();
        seek_ok = resume = false;
    }

    void start(std::string uri, OpenOptions options) {
        close();
        std::lock_guard lock(mutex);
        stop = false;
        status.state = State::Opening;
        try {
            worker = std::thread(&Impl::run, this, std::move(uri), std::move(options));
        } catch (const std::exception &ex) {
            status.error = ex.what();
            status.state = State::Error;
        }
    }

    void transition(State next) {
        status.state = next;
        resume = next == State::Playing;
        audio_buffer.set_playing(status.audio_enabled && resume);
        changed.notify_all();
    }

    void run(std::string uri, OpenOptions options) {
        try {
            session.emplace(uri, options, audio_buffer, stop);
            {
                std::lock_guard lock(mutex);
                if (stop) return;
                auto initial = session->initial_status(options.autoplay);
                initial.volume = status.volume;
                status = std::move(initial);
                audio_buffer.set_playing(status.audio_enabled && options.autoplay);
            }
            changed.notify_all();
            drive(*session, options.loop);
        } catch (const std::exception &ex) {
            std::lock_guard lock(mutex);
            if (stop) return;
            status.error = ex.what();
            transition(State::Error);
        }
    }

    void drive(PlaybackScheduler &playback, bool loop) {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return stop || target || status.state == State::Playing; });
            if (stop) return;
            const double rate = status.speed;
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
            status.statistics = playback.stats;
            if (playback.output) {
                status.frame.impl_ = std::make_shared<Frame::Impl>(std::move(playback.output), playback.position);
                status.position = playback.position;
            }
            if (playback.ended) {
                if (loop && status.seekable) {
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
                    return stop || target || resume || status.state != State::Playing || status.speed != rate;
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
bool Player::open(std::string uri, OpenOptions options) {
    impl_->start(std::move(uri), std::move(options));
    std::unique_lock lock(impl_->mutex);
    impl_->changed.wait(lock, [&] { return impl_->stop || impl_->status.state != State::Opening; });
    return !impl_->stop && impl_->status.state != State::Error;
}

void Player::open_async(std::string uri, OpenOptions options) {
    impl_->start(std::move(uri), std::move(options));
}

void Player::close() {
    impl_->close();
}

void Player::play() {
    std::unique_lock lock(impl_->mutex);
    if (impl_->status.state == State::Ended) {
        lock.unlock();
        if (!seek(0)) return;
        lock.lock();
    }
    if (impl_->status.state == State::Paused) impl_->transition(State::Playing);
}

void Player::pause() {
    std::lock_guard lock(impl_->mutex);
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
    impl_->target = std::clamp(seconds, 0.0, std::max(0.0, state.duration));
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
