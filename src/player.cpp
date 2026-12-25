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
    std::thread worker;

    std::mutex mutex;
    std::condition_variable changed;
    Snapshot status;
    Frame pending_frame;
    std::atomic<bool> has_frame{false};
    int desired_audio_rate = 0;
    std::optional<int> pending_audio_rate;
    std::optional<double> pending_seek;
    bool seek_ok = false;
    bool resume_pending = false;

    ~Impl() {
        close();
    }

    [[nodiscard]] bool stopped() const noexcept {
        return stop.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool has_pending_command() const noexcept {
        return pending_audio_rate || pending_seek;
    }

    [[nodiscard]] bool has_active_session() const noexcept {
        return status.state == State::Paused || status.state == State::Playing || status.state == State::Ended;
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
        pending_audio_rate.reset();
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
        audio_buffer.flush();

        std::lock_guard lock(mutex);
        const float volume = status.volume;
        const bool loop = status.loop;
        status = {};
        status.volume = volume;
        status.loop = loop;
        clear_frame();
        pending_audio_rate.reset();
        pending_seek.reset();
        seek_ok = resume_pending = false;
    }

    void start(std::string uri, bool autoplay) {
        close();
        std::lock_guard lock(mutex);
        stop.store(false, std::memory_order_release);
        status.state = State::Opening;
        worker = std::thread(&Impl::run, this, std::move(uri), desired_audio_rate, autoplay);
    }

    void configure_audio(int sample_rate) {
        std::unique_lock lock(mutex);
        desired_audio_rate = sample_rate;
        if (has_active_session()) {
            pending_audio_rate = sample_rate;
            changed.notify_all();
            changed.wait(lock, [&] { return !pending_audio_rate || stopped() || status.state == State::Error; });
        }
    }

    CommandResult handle_commands(PlaybackScheduler &playback, std::unique_lock<std::mutex> &lock) {
        const double rate = status.speed;
        if (pending_audio_rate) {
            const int next_rate = *pending_audio_rate;
            audio_buffer.set_playing(false);
            const int actual = with_unlocked(lock, [&] { return playback.configure_audio(next_rate, rate); });
            status.sample_rate = actual;
            sync_audio_playing();
            pending_audio_rate.reset();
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

    void run(std::string uri, int sample_rate, bool autoplay) {
        PlaybackScheduler playback(audio_buffer);
        if (auto err = playback.open(uri, sample_rate, stop); !err) {
            std::lock_guard lock(mutex);
            fail(std::move(err.error));
            return;
        }

        std::unique_lock lock(mutex);
        while (!stopped() && desired_audio_rate != sample_rate) {
            sample_rate = desired_audio_rate;
            with_unlocked(lock, [&] { playback.configure_audio(sample_rate, 1.0); });
        }
        if (stopped()) return;

        const auto info = playback.media_info();
        status.state = autoplay ? State::Playing : State::Paused;
        status.duration = info.duration;
        status.seekable = info.seekable;
        status.live = info.live;
        status.sample_rate = info.sample_rate;
        if (autoplay) playback.resume();
        sync_audio_playing();
        changed.notify_all();
        drive(playback, lock);
    }

    void drive(PlaybackScheduler &playback, std::unique_lock<std::mutex> &lock) {
        for (;;) {
            changed.wait(lock, [&] { return stopped() || has_pending_command() || status.state == State::Playing; });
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
            if (has_pending_command() || status.state != State::Playing) continue;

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
                    return stopped() || has_pending_command() || resume_pending || status.state != State::Playing ||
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
    if (!impl_) return false;
    impl_->start(std::string(uri), false);
    std::unique_lock lock(impl_->mutex);
    impl_->changed.wait(lock, [&] { return impl_->stopped() || impl_->status.state != State::Opening; });
    return !impl_->stopped() && impl_->status.state != State::Error;
}

void Player::play(std::string_view uri) {
    if (!impl_) return;
    impl_->start(std::string(uri), true);
}

void Player::close() {
    if (impl_) impl_->close();
}

void Player::play() {
    if (!impl_) return;
    std::unique_lock lock(impl_->mutex);
    if (impl_->status.state == State::Ended) {
        if (!with_unlocked(lock, [&] { return seek(0); })) return;
    }
    if (impl_->status.state == State::Paused) impl_->transition(State::Playing);
}

void Player::pause() {
    if (!impl_) return;
    std::lock_guard lock(impl_->mutex);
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

bool Player::enable_audio(int sample_rate) {
    if (!impl_ || sample_rate <= 0) return false;
    impl_->configure_audio(sample_rate);
    return true;
}

void Player::disable_audio() {
    if (impl_) impl_->configure_audio(0);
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
