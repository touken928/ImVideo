#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace imvideo {

enum class State { Idle,
                   Opening,
                   Playing,
                   Paused,
                   Ended,
                   Error };

struct OpenOptions {
    bool autoplay = true;
    bool loop = false;
    // Target stereo float32 PCM sample rate in Hz. Set to 0 to disable audio decoding.
    int audio_sample_rate = 0;
    // Report audio initialization failures. Video-only inputs remain valid.
    bool fail_on_audio_error = false;
    bool collect_statistics = false;
};

// Immutable shared pixels. A frame stays valid after seek, close or reopen.
class Frame {
public:
    Frame() = default;
    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] int width() const noexcept;
    [[nodiscard]] int height() const noexcept;
    // Presentation time in seconds relative to the start of the input.
    [[nodiscard]] double timestamp() const noexcept;
    // Equality compares frame identity, including across timestamp resets.
    [[nodiscard]] bool operator==(const Frame &other) const noexcept;
    [[nodiscard]] bool operator!=(const Frame &other) const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    friend class Player;
    friend class Renderer;
};

struct PlaybackStatistics {
    std::uint64_t decoded_frames = 0;
    std::uint64_t cpu_converted_frames = 0;
    std::uint64_t dropped_frames = 0;
    double decode_ms = 0;
    double display_ms = 0;
};

// One consistent read of the controls, timeline and latest video frame.
// Position and duration are in seconds. Zero duration means unknown.
struct Snapshot {
    State state = State::Idle;
    Frame frame;
    double position = 0;
    double duration = 0;
    double speed = 1;
    float volume = 1;
    bool seekable = false;
    bool live = false;
    bool audio_enabled = false;
    int audio_sample_rate = 0;
    std::string error;
    PlaybackStatistics statistics;
};

class Player {
public:
    Player();
    ~Player();
    Player(Player &&) noexcept;
    Player &operator=(Player &&) noexcept;
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    // Pass a file path, HTTP(S) URL or RTSP URL. Both calls replace the old
    // session. open waits for initialization. open_async reports via snapshot.
    [[nodiscard]] bool open(std::string uri, OpenOptions options = {});
    void open_async(std::string uri, OpenOptions options = {});
    // Serialize controls on one thread. close may also interrupt a blocking
    // open from another thread once the state reaches Opening.
    void close();
    void play();
    void pause();
    void stop();
    // Waits for the demuxer, including any in-flight network read.
    bool seek(double seconds);
    bool set_speed(double speed);  // 0.25 to 4 on seekable inputs
    void set_volume(float volume); // 0 to 1, retained across opens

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

// Borrowed OpenGL texture. Its contents may change on the next update.
struct Texture {
    std::uintptr_t id = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] explicit operator bool() const noexcept {
        return id != 0;
    }
    [[nodiscard]] float aspect_ratio() const noexcept {
        return height > 0 ? static_cast<float>(width) / height : 0.0F;
    }
};

class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(Renderer &&) noexcept;
    Renderer &operator=(Renderer &&) noexcept;
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // Update and destroy with a current OpenGL context. An empty frame or
    // upload failure returns an empty view. Repeated frames skip GL calls.
    [[nodiscard]] Texture update(const Frame &frame);
    // Forget a lost context's texture without calling GL.
    void invalidate() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace imvideo
