#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace imvideo {

enum class State {
    Idle,
    Opening,
    Playing,
    Paused,
    Ended,
    Error,
};

// Immutable shared RGBA8 pixels in display orientation (SAR and rotation applied).
// A frame stays valid after seek, close, or reopen.
class Frame {
public:
    Frame() = default;
    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] const std::uint8_t *data() const noexcept;
    [[nodiscard]] int width() const noexcept;
    [[nodiscard]] int height() const noexcept;
    // Row stride in bytes (>= width() * 4).
    [[nodiscard]] int stride() const noexcept;
    [[nodiscard]] std::size_t size_bytes() const noexcept;
    [[nodiscard]] float aspect_ratio() const noexcept;
    // Presentation time in seconds relative to the start of the input.
    [[nodiscard]] double timestamp() const noexcept;
    // Equality compares frame identity, including across timestamp resets.
    [[nodiscard]] bool operator==(const Frame &other) const noexcept;
    [[nodiscard]] bool operator!=(const Frame &other) const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    friend class Player;
};

// One consistent read of the controls and timeline.
// Position and duration are in seconds.
struct Snapshot {
    State state = State::Idle;
    double position = 0;
    std::optional<double> duration;
    double speed = 1;
    float volume = 1;
    bool loop = false;
    bool seekable = false;
    bool live = false;
    int sample_rate = 0;
    std::string error;

    [[nodiscard]] bool has_audio() const noexcept {
        return sample_rate > 0;
    }
};

class Player {
public:
    Player();
    ~Player();
    Player(Player &&) noexcept;
    Player &operator=(Player &&) noexcept;
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    // Pass a file path, HTTP(S) URL, or RTSP URL. Both calls replace any
    // previous session. open waits for initialization and enters Paused.
    // play(uri) opens asynchronously and starts playing once ready.
    [[nodiscard]] bool open(std::string_view uri);
    void play(std::string_view uri);
    // Serialize controls on one thread. close may also interrupt a blocking
    // open from another thread once the state reaches Opening.
    void close();
    void play();
    void pause();
    // Pauses and seeks back to the start of seekable inputs.
    void stop();
    // Waits for the demuxer, including any in-flight network read.
    bool seek(double seconds);
    bool set_speed(double speed);       // 0.25 to 4 on seekable inputs
    void set_volume(float volume);      // 0 to 1, retained across opens
    void set_loop(bool loop);           // retained across opens
    bool enable_audio(int sample_rate); // stereo float32 PCM Hz (> 0), retained across opens
    void disable_audio();               // retained across opens

    // Take the latest decoded video frame once. Returns an empty Frame if no
    // new frame has been produced since the previous call.
    [[nodiscard]] Frame take_frame();

    // Pull interleaved stereo float32 PCM frames with volume applied.
    // Lock-free and real-time safe; may run on an audio thread concurrently
    // with controls and open/close. Unfilled tail frames are zero-filled.
    // Returns the number of frames read. Stop calling before destroying Player.
    std::size_t read_audio(float *samples, std::size_t frames) noexcept;

    [[nodiscard]] Snapshot snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace imvideo
