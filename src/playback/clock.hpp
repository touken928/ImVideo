#pragma once

#include <algorithm>
#include <chrono>

namespace imvideo {

// Media seconds run at the requested rate. Device seconds count consumed PCM.
// A device can only be master while it has samples left to consume.
class PlaybackClock {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    static constexpr double drain_slack = 0.0001;

    void reset(double position, double speed, Time now) noexcept {
        rate_ = speed;
        audio_origin_ = position;
        anchor(position, now);
    }

    void anchor(double position, Time now) noexcept {
        origin_ = position;
        start_ = now;
    }

    void align_audio(double pts, double written) noexcept {
        audio_origin_ = pts - written * rate_;
    }
    [[nodiscard]] double audio_time(double samples) const noexcept {
        return audio_origin_ + samples * rate_;
    }
    [[nodiscard]] double rate() const noexcept {
        return rate_;
    }

    [[nodiscard]] double position(Time now, double played, double written) noexcept {
        const double wall = origin_ + std::chrono::duration<double>(now - start_).count() * rate_;
        if (written - played <= drain_slack) return wall;

        // Smooth blockwise device updates, but never run more than 40 ms ahead.
        const double audio = audio_time(played);
        const double result = std::clamp(wall, audio - 0.08 * rate_, audio + 0.04 * rate_);
        if (result != wall) anchor(result, now);
        return result;
    }

private:
    Time start_{};
    double origin_ = 0;
    double audio_origin_ = 0;
    double rate_ = 1;
};

} // namespace imvideo
