#include <imvideo.hpp>

#include "playback/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace imvideo {
namespace {

template <class Action>
decltype(auto) with_unlocked(std::unique_lock<std::mutex> &lock, Action &&action) {
    struct Relock {
        std::unique_lock<std::mutex> &lock;
        ~Relock() {
            lock.lock();
        }
    };
    lock.unlock();
    Relock relock{lock};
    return std::forward<Action>(action)();
}

} // namespace

struct Player::Impl {
    enum class CommandResult { None,
                               Handled,
                               Failed };

    std::atomic<bool> stop{false}; // Also polled by FFmpeg's interrupt callback.
    AudioBuffer audio_buffer;
    std::optional<PlaybackScheduler> session;
    std::thread worker;

    std::mutex mutex;
    std::condition_variable changed;
    Snapshot status;
    Frame pending_frame;
    std::atomic<bool> has_frame{false};
    int desired_sample_rate = 0;
    std::optional<int> pending_sample_rate;
    std::optional<double> pending_seek;
    bool seek_ok = false;
    bool resume_pending = false;
    bool play_on_ready = false;

    ~Impl() {
        close();
    }

    [[nodiscard]] bool stopped() const noexcept {
        return stop.load(std::memory_order_acquire);
    }

    void sync_audio_playing() noexcept {
        audio_buffer.set_playing(status.has_audio() && status.state == State::Playing);
    }

    void transition(State next) {
        status.state = next;
        resume_pending = next == State::Playing;
        sync_audio_playing();
        changed.notify_all();
    }

    void fail(std::string message) {
        if (stopped()) return;
        play_on_ready = false;
        pending_sample_rate.reset();
        pending_seek.reset();
        status.error = std::move(message);
        transition(State::Error);
    }

    void clear_frame() noexcept {
        pending_frame = {};
        has_frame.store(false, std::memory_order_relaxed);
    }

    void close() {
        audio_buffer.set_playing(false);
        {
            std::lock_guard lock(mutex);
            stop.store(true, std::memory_order_release);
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
        clear_frame();
        pending_sample_rate.reset();
        pending_seek.reset();
        seek_ok = resume_pending = play_on_ready = false;
    }

    void start(std::string uri) {
        close();
        std::lock_guard lock(mutex);
        stop.store(false, std::memory_order_release);
        status.state = State::Opening;
        worker = std::thread(&Impl::run, this, std::move(uri), desired_sample_rate);
    }

    CommandResult handle_commands(PlaybackScheduler &playback, std::unique_lock<std::mutex> &lock) {
        const double rate = status.speed;
        if (pending_sample_rate) {
            const int next_rate = *pending_sample_rate;
            audio_buffer.set_playing(false);
            const int actual = with_unlocked(lock, [&] { return playback.set_sample_rate(next_rate, rate); });
            status.sample_rate = actual;
            sync_audio_playing();
            pending_sample_rate.reset();
            changed.notify_all();
            return CommandResult::Handled;
        }
        if (pending_seek) {
            const double seconds = *pending_seek;
            auto result = with_unlocked(lock, [&] { return playback.seek(seconds, rate); });
            if (!result) {
                fail(std::move(result.error));
                return CommandResult::Failed;
            }
            if (*result) {
                status.position = seconds;
                clear_frame();
                if (status.state == State::Ended) status.state = State::Paused;
            }
            seek_ok = *result;
            pending_seek.reset();
            changed.notify_all();
            return CommandResult::Handled;
        }
        return CommandResult::None;
    }

    void run(std::string uri, int sample_rate) {
        session.emplace(audio_buffer);
        if (auto err = session->open(uri, sample_rate, stop); !err) {
            std::lock_guard lock(mutex);
            fail(std::move(err.error));
            return;
        }

        std::unique_lock lock(mutex);
        while (!stopped() && desired_sample_rate != sample_rate) {
            sample_rate = desired_sample_rate;
            with_unlocked(lock, [&] { session->set_sample_rate(sample_rate, 1.0); });
        }
        if (stopped()) return;

        auto initial = session->initial_status();
        initial.volume = status.volume;
        initial.loop = status.loop;
        initial.state = std::exchange(play_on_ready, false) ? State::Playing : State::Paused;
        status = std::move(initial);
        sync_audio_playing();
        changed.notify_all();
        drive(*session, lock);
    }

    void drive(PlaybackScheduler &playback, std::unique_lock<std::mutex> &lock) {
        for (;;) {
            changed.wait(
                lock, [&] { return stopped() || pending_sample_rate || pending_seek || status.state == State::Playing; });
            if (stopped()) return;
            const auto cmd = handle_commands(playback, lock);
            if (cmd == CommandResult::Failed) return;
            if (cmd == CommandResult::Handled) continue;

            const double rate = status.speed;
            if (std::exchange(resume_pending, false)) playback.resume();
            auto step = with_unlocked(lock, [&] { return playback.step(rate); });
            if (stopped()) return;
            if (!step) {
                fail(std::move(step.error));
                return;
            }
            if (pending_sample_rate || pending_seek || status.state != State::Playing) continue;

            if (auto image = playback.take_output()) {
                status.position = image.timestamp;
                pending_frame.impl_ = std::make_shared<Frame::Impl>(Frame::Impl{std::move(image)});
                has_frame.store(true, std::memory_order_release);
            }
            if (playback.ended()) {
                if (status.loop && status.seekable) {
                    auto restarted = with_unlocked(lock, [&] { return playback.seek(0, rate); });
                    if (stopped()) return;
                    if (!restarted || !*restarted) {
                        fail(restarted ? "cannot restart input" : std::move(restarted.error));
                        return;
                    }
                    status.position = 0;
                    clear_frame();
                } else {
                    transition(State::Ended);
                }
            } else if (*step > 0) {
                changed.wait_for(lock, std::chrono::duration<double>(*step), [&] {
                    return stopped() || pending_sample_rate || pending_seek || resume_pending ||
                           status.state != State::Playing || status.speed != rate;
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
    if (!impl_) return false;
    impl_->start(std::string(uri));
    std::unique_lock lock(impl_->mutex);
    impl_->changed.wait(lock, [&] { return impl_->stopped() || impl_->status.state != State::Opening; });
    return !impl_->stopped() && impl_->status.state != State::Error;
}

void Player::open_async(std::string_view uri) {
    if (!impl_) return;
    impl_->start(std::string(uri));
}

void Player::close() {
    if (impl_) impl_->close();
}

void Player::play() {
    if (!impl_) return;
    std::unique_lock lock(impl_->mutex);
    if (impl_->status.state == State::Opening) {
        impl_->play_on_ready = true;
        return;
    }
    if (impl_->status.state == State::Ended) {
        if (!with_unlocked(lock, [&] { return seek(0); })) return;
    }
    if (impl_->status.state == State::Paused) impl_->transition(State::Playing);
}

void Player::pause() {
    if (!impl_) return;
    std::lock_guard lock(impl_->mutex);
    impl_->play_on_ready = false;
    if (impl_->status.state == State::Playing) impl_->transition(State::Paused);
}

void Player::stop() {
    pause();
    seek(0);
}

bool Player::seek(double seconds) {
    if (!impl_ || !std::isfinite(seconds)) return false;
    std::unique_lock lock(impl_->mutex);
    const auto &state = impl_->status;
    if (!state.seekable || state.state == State::Error || impl_->stopped()) return false;
    const double upper = state.duration ? std::max(0.0, *state.duration) : std::max(0.0, seconds);
    impl_->pending_seek = std::clamp(seconds, 0.0, upper);
    impl_->changed.notify_all();
    impl_->changed.wait(lock, [&] { return !impl_->pending_seek || impl_->stopped() || state.state == State::Error; });
    return !impl_->stopped() && !impl_->pending_seek && impl_->seek_ok;
}

bool Player::set_speed(double speed) {
    if (!impl_ || !std::isfinite(speed) || speed < 0.25 || speed > 4.0) return false;
    std::lock_guard lock(impl_->mutex);
    if (!impl_->status.seekable || impl_->status.state == State::Error) return false;
    impl_->status.speed = speed;
    impl_->changed.notify_all();
    return true;
}

void Player::set_volume(float volume) {
    if (!impl_) return;
    const float clamped = std::isnan(volume) ? 0.0F : std::clamp(volume, 0.0F, 1.0F);
    impl_->audio_buffer.set_volume(clamped);
    std::lock_guard lock(impl_->mutex);
    impl_->status.volume = clamped;
}

void Player::set_loop(bool loop) {
    if (!impl_) return;
    std::lock_guard lock(impl_->mutex);
    impl_->status.loop = loop;
}

bool Player::set_sample_rate(int rate_hz) {
    if (!impl_ || rate_hz < 0) return false;
    std::unique_lock lock(impl_->mutex);
    impl_->desired_sample_rate = rate_hz;
    const auto state = impl_->status.state;
    if (state == State::Paused || state == State::Playing || state == State::Ended) {
        impl_->pending_sample_rate = rate_hz;
        impl_->changed.notify_all();
        impl_->changed.wait(lock, [&] {
            return !impl_->pending_sample_rate || impl_->stopped() || impl_->status.state == State::Error;
        });
    }
    return true;
}

Frame Player::take_frame() {
    if (!impl_ || !impl_->has_frame.load(std::memory_order_acquire)) return {};
    std::lock_guard lock(impl_->mutex);
    impl_->has_frame.store(false, std::memory_order_relaxed);
    return std::exchange(impl_->pending_frame, {});
}

std::size_t Player::read_audio(float *samples, std::size_t frames) noexcept {
    if (!impl_) {
        if (samples && frames > 0) std::fill_n(samples, frames * AudioBuffer::channels, 0.0F);
        return 0;
    }
    return impl_->audio_buffer.read(samples, frames);
}

Snapshot Player::snapshot() const {
    if (!impl_) return {};
    std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

} // namespace imvideo
