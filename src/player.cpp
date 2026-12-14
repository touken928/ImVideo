#include <imvideo/player.hpp>

#include "audio_pipeline.hpp"
#include "display_converter.hpp"
#include "ffmpeg_raii.hpp"
#include "frame_internal.hpp"
#include "media_session.hpp"
#include "packet_queue.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#if defined(__EMSCRIPTEN__)
#include <emscripten/threading.h>
#if !defined(__EMSCRIPTEN_PTHREADS__)
#error "imvideo requires Emscripten pthreads"
#endif
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

namespace imvideo {
namespace {

constexpr double minimum_speed = 0.25;
constexpr double maximum_speed = 4.0;
constexpr double discard_slack_seconds = 0.0005;
constexpr double audio_drain_slack_seconds = 0.0001;
constexpr double audio_sync_lead_seconds = 0.04;
constexpr double maximum_video_lag_seconds = 0.08;
constexpr double audio_prefetch_lead_seconds = 0.12;
constexpr double maximum_audio_lead_seconds = 0.5;
constexpr auto audio_drain_poll_interval = std::chrono::milliseconds(5);
constexpr auto audio_lead_poll_interval = std::chrono::milliseconds(10);
constexpr auto video_reanchor_lag = std::chrono::milliseconds(50);
#if defined(__EMSCRIPTEN__)
// Keep audio-clock presentation jitter below a browser refresh interval.
constexpr auto audio_clock_poll_interval = std::chrono::milliseconds(2);
#else
constexpr auto audio_clock_poll_interval = std::chrono::milliseconds(10);
#endif

struct PresentationClock {
    std::chrono::steady_clock::time_point origin{};
    double media_origin = 0.0;
    bool origin_set = false;
    std::uint64_t observed_revision = 0;

    void anchor(double seconds) noexcept {
        origin = std::chrono::steady_clock::now();
        media_origin = seconds;
        origin_set = true;
    }
};

struct PlaybackMetrics {
    struct ScopedTimer {
        ScopedTimer(bool active, std::atomic<std::uint64_t>& target) noexcept
            : target_(active ? &target : nullptr),
              started_(active ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
        ~ScopedTimer() {
            if (!target_) return;
            target_->fetch_add(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started_)
                    .count()));
        }

        ScopedTimer(const ScopedTimer&) = delete;
        ScopedTimer& operator=(const ScopedTimer&) = delete;

    private:
        std::atomic<std::uint64_t>* target_;
        std::chrono::steady_clock::time_point started_;
    };

    void reset(bool collect = false) noexcept {
        enabled = collect;
        decoded_frames = 0;
        cpu_converted_frames = 0;
        gpu_prepared_frames = 0;
        decode_ns = 0;
        display_ns = 0;
    }

    [[nodiscard]] ScopedTimer time_decode() noexcept { return {enabled, decode_ns}; }
    [[nodiscard]] ScopedTimer time_display() noexcept { return {enabled, display_ns}; }

    [[nodiscard]] PlaybackStatistics snapshot() const noexcept {
        return {decoded_frames.load(), cpu_converted_frames.load(), gpu_prepared_frames.load(),
                static_cast<double>(decode_ns.load()) / 1000000.0, static_cast<double>(display_ns.load()) / 1000000.0};
    }

    bool enabled = false;
    std::atomic<std::uint64_t> decoded_frames{0};
    std::atomic<std::uint64_t> cpu_converted_frames{0};
    std::atomic<std::uint64_t> gpu_prepared_frames{0};
    std::atomic<std::uint64_t> decode_ns{0};
    std::atomic<std::uint64_t> display_ns{0};
};

struct AudioSyncState {
    void reset(double origin = 0.0) noexcept {
        media_origin = origin;
        anchored = false;
        exhausted = false;
    }

    void reset_epoch(double origin) noexcept {
        media_origin = origin;
        anchored = false;
    }

    void anchor(double relative_seconds) noexcept {
        if (anchored) return;
        media_origin = std::max(media_origin, relative_seconds);
        anchored = true;
    }

    [[nodiscard]] double clock_seconds(const AudioPipeline& audio) const noexcept {
        return media_origin + audio.sink()->clock_seconds() * std::max(audio.applied_rate(), minimum_speed);
    }

    [[nodiscard]] static bool drained(const AudioPipeline& audio) noexcept {
        return audio.sink()->clock_seconds() + audio_drain_slack_seconds >= audio.written_seconds();
    }

    [[nodiscard]] bool finished(const AudioPipeline& audio) const noexcept { return exhausted && drained(audio); }

    double media_origin = 0.0;
    bool anchored = false;
    bool exhausted = false;
};

} // namespace

struct Player::Impl {
    ~Impl() { close(); }

    bool open(const Source& source, const Options& requested) {
        close();
        std::unique_lock life(lifecycle_mutex);
#if defined(__EMSCRIPTEN__)
        if (source.mode() != SourceMode::File)
            return fail_open("browser inputs must be downloaded to the virtual filesystem first");
#endif
        if (source.uri().empty()) return fail_open("source URI is empty");
        set_error({});
        loop = requested.loop;
        gpu_color_conversion = requested.gpu_color_conversion;
        metrics.reset(requested.collect_statistics);
        audio_sync.reset();
        {
            std::lock_guard lock(open_mutex);
            open_thread = std::this_thread::get_id();
            open_active = true;
        }
        {
            std::lock_guard lock(control_mutex);
            stop_requested = false;
            state_value = State::Opening;
        }

        const auto interrupt_cb = [](void* opaque) {
            return static_cast<const Impl*>(opaque)->stop_requested.load() ? 1 : 0;
        };
        std::string error;
        life.unlock();
        const bool opened = session.open_input(source, interrupt_cb, this, error);
        life.lock();
        if (stop_requested) return fail_open("open cancelled");
        if (!opened) return fail_open(std::move(error));

        life.unlock();
        const bool probed = session.probe_streams(error);
        life.lock();
        if (stop_requested) return fail_open("open cancelled");
        if (!probed) return fail_open(std::move(error));

        if (!session.open_video(error)) return fail_open(std::move(error));
        if (requested.audio_sink && !open_audio(requested)) return false;
        if (stop_requested) return fail_open("open cancelled");

        session.configure_timeline(source.mode());
        {
            std::unique_lock lock(control_mutex);
            if (stop_requested) {
                lock.unlock();
                return fail_open("open cancelled");
            }
            worker_running = true;
            seek_completed = true;
            seek_request = -1.0;
            try {
                worker = std::thread([this] { decode_loop(); });
            } catch (...) {
                worker_running = false;
                // Release the control lock before fail_open publishes the terminal state.
                lock.unlock();
                return fail_open("cannot start playback thread");
            }
            state_value = requested.autoplay ? State::Playing : State::Paused;
        }
        condition.notify_all();
        finish_open();
        return true;
    }

    bool open_audio(const Options& requested) {
        std::string error;
        if (!session.open_audio(requested.fail_on_audio_error, error)) return fail_open(std::move(error));
        if (session.audio_codec() &&
            !audio.open(session.audio_codec(), requested.audio_sink, volume_value, playback_rate_value.load())) {
            if (requested.fail_on_audio_error) return fail_open("cannot open audio filter or output sink");
            session.close_audio();
        }
        return true;
    }

    bool fail_open(std::string message) {
        set_error(std::move(message));
        release_media();
        set_state(State::Error);
        finish_open();
        return false;
    }

    void finish_open() {
        {
            std::lock_guard lock(open_mutex);
            open_active = false;
        }
        open_finished.notify_all();
    }

    void close() {
        std::unique_lock life(lifecycle_mutex);
        bool wait_for_open = false;
        {
            std::lock_guard lock(open_mutex);
            wait_for_open = open_active && open_thread != std::this_thread::get_id();
        }
        {
            std::lock_guard lock(control_mutex);
            stop_requested = true;
        }
        condition.notify_all();
        if (wait_for_open) {
            life.unlock();
            std::unique_lock lock(open_mutex);
            open_finished.wait(lock, [this] { return !open_active; });
            lock.unlock();
            life.lock();
        }
        {
            std::lock_guard lock(control_mutex);
            stop_requested = true;
        }
        condition.notify_all();
        if (worker.joinable()) worker.join();
        release_media();
        set_error({});
        position_value = 0.0;
        metrics.reset();
        audio_sync.reset();
        playback_rate_value = 1.0;
        presentation_revision = 0;
        seek_request = -1.0;
        seek_completed = true;
        seek_ok = false;
        worker_running = false;
        discard_until = -1.0;
        set_state(State::Idle);
    }

    void release_media() {
        audio.close();
        session.close();
        {
            std::lock_guard lock(frame_mutex);
            latest = {};
        }
        held_packets.release();
        prefetch_packet.reset();
        prefetch_frame.reset();
        input_eof = false;
        audio_sync.exhausted = false;
        display.reset();
    }

    void finish_worker() {
        {
            std::lock_guard lock(control_mutex);
            worker_running = false;
            if (!seek_completed) {
                seek_ok = false;
                seek_completed = true;
            }
        }
        condition.notify_all();
    }

    void decode_loop() {
        auto packet = make_av_packet();
        auto decoded = make_av_frame();
        PresentationClock clock;
        clock.observed_revision = presentation_revision.load();
        if (!packet || !decoded) {
            set_error("cannot allocate decode buffers");
            set_state(State::Error);
            finish_worker();
            return;
        }

        while (!stop_requested) {
            {
                std::unique_lock lock(control_mutex);
                condition.wait(lock, [this] {
                    return stop_requested.load() || state_value.load() == State::Playing || seek_request >= 0.0;
                });
                if (stop_requested) break;
            }

            double relative = 0.0;
            if (take_seek(relative)) {
                apply_seek(relative, clock, true);
                continue;
            }
            if (state_value != State::Playing) continue;

            const int read_result = read_next_packet(packet.get());
            if (read_result < 0) {
                av_packet_unref(packet.get());
                if (stop_requested) break;
                if (read_result == AVERROR_EXIT || read_result == AVERROR(EAGAIN)) continue;
                if (read_result == AVERROR_EOF) {
                    finish_input(decoded.get(), clock);
                    continue;
                }
                set_error("input read failed: " + MediaSession::error_string(read_result));
                set_state(State::Error);
                continue;
            }

            if (packet->stream_index == session.video_stream()) {
                if (send_video_packet(packet.get()) >= 0) receive_video(decoded.get(), clock);
            } else if (session.audio_codec() && packet->stream_index == session.audio_stream()) {
                decode_audio(packet.get(), decoded.get());
            }
            av_packet_unref(packet.get());
        }
        finish_worker();
    }

    void finish_input(AVFrame* decoded, PresentationClock& clock) {
        finish_audio(decoded);
        if (state_value == State::Error) return;
        drain_video(decoded, clock);
        if (audio.opened() && !session.live()) {
            // Do not pause or flush a device while its final PCM is still
            // queued. This also preserves the tail before a looping seek.
            while (!AudioSyncState::drained(audio)) {
                std::unique_lock lock(control_mutex);
                if (stop_requested || seek_request >= 0.0) return;
                condition.wait_for(lock, audio_drain_poll_interval);
            }
        }
        if (stop_requested || seek_pending()) return;
        if (loop && session.seekable()) {
            apply_seek(0.0, clock, false);
            return;
        }
        set_state(State::Ended);
        if (audio.opened()) audio.sink()->pause(true);
    }

    int read_next_packet(AVPacket* packet) {
        if (held_packets.pop(packet)) return 0;
        if (input_eof) return AVERROR_EOF;
        const int result = session.read_frame(packet);
        if (result == AVERROR_EOF) input_eof = true;
        return result;
    }

    // Separate reusable scratch storage is required: audio is decoded while
    // a video frame is still waiting for its presentation deadline.
    bool pump_audio() {
        if (held_packets.full() || input_eof || stop_requested || !session.audio_codec()) return false;
        if (!prefetch_packet) prefetch_packet = make_av_packet();
        if (!prefetch_frame) prefetch_frame = make_av_frame();
        if (!prefetch_packet || !prefetch_frame) {
            set_error("cannot allocate audio prefetch buffers");
            set_state(State::Error);
            return false;
        }
        auto* packet = prefetch_packet.get();
        auto* decoded = prefetch_frame.get();
        bool wrote = false;
        while (!held_packets.full() && !stop_requested && !input_eof) {
            const int result = session.read_frame(packet);
            if (result == AVERROR_EOF) {
                input_eof = true;
                finish_audio(decoded);
                break;
            }
            if (result < 0) break;
            if (packet->stream_index == session.audio_stream()) {
                decode_audio(packet, decoded);
                wrote = true;
                break;
            }
            // Streams which the player does not consume need not occupy the
            // bounded video queue (subtitles/attachments/alternate tracks).
            if (packet->stream_index == session.video_stream() && !held_packets.push(packet)) {
                set_error("cannot buffer video packet");
                set_state(State::Error);
                break;
            }
            av_packet_unref(packet);
        }
        av_frame_unref(decoded);
        av_packet_unref(packet);
        return wrote;
    }

    bool seek_pending() {
        std::lock_guard lock(control_mutex);
        return seek_request >= 0.0;
    }

    bool take_seek(double& relative) {
        std::lock_guard lock(control_mutex);
        if (seek_request < 0.0) return false;
        relative = std::exchange(seek_request, -1.0);
        return true;
    }

    bool apply_seek(double relative, PresentationClock& clock, bool notify_waiter) {
        bool ok = session.seek(relative);
        if (ok && audio.opened() && !audio.reset_tempo(playback_rate_value.load())) {
            set_error("cannot reset audio tempo filter after seek");
            set_state(State::Error);
            ok = false;
        }
        if (ok) {
            held_packets.clear();
            input_eof = false;
            position_value = relative;
            audio_sync.reset(relative);
            discard_until = session.start_time() + relative;
            clock.origin_set = false;
            std::lock_guard frame_lock(frame_mutex);
            latest = {};
        }
        if (notify_waiter) {
            {
                std::lock_guard lock(control_mutex);
                seek_ok = ok;
                seek_completed = true;
            }
            condition.notify_all();
        }
        return ok;
    }

    int send_video_packet(const AVPacket* packet) {
        const auto timer = metrics.time_decode();
        return avcodec_send_packet(session.video_codec(), packet);
    }

    void receive_video(AVFrame* decoded, PresentationClock& clock) {
        for (;;) {
            int result = 0;
            {
                const auto timer = metrics.time_decode();
                result = avcodec_receive_frame(session.video_codec(), decoded);
            }
            if (result < 0) break;
            if (metrics.enabled) ++metrics.decoded_frames;
            const bool keep_going = present_video_frame(decoded, clock);
            av_frame_unref(decoded);
            if (!keep_going) break;
        }
    }

    void drain_video(AVFrame* decoded, PresentationClock& clock) {
        if (!session.video_codec() || send_video_packet(nullptr) < 0) return;
        receive_video(decoded, clock);
    }

    void drain_audio(AVFrame* decoded) {
        if (!session.audio_codec() || avcodec_send_packet(session.audio_codec(), nullptr) < 0) return;
        while (avcodec_receive_frame(session.audio_codec(), decoded) >= 0) {
            if (!stop_requested) emit_audio_frame(decoded);
            av_frame_unref(decoded);
            if (state_value == State::Error) return;
        }
    }

    void finish_audio(AVFrame* decoded) {
        if (audio_sync.exhausted || !session.audio_codec()) return;
        drain_audio(decoded);
        if (audio.opened() && !audio.drain()) {
            set_error("cannot drain audio at end of input");
            set_state(State::Error);
        }
        audio_sync.exhausted = true;
    }

    bool present_video_frame(AVFrame* decoded, PresentationClock& clock) {
        const bool has_pts = decoded->best_effort_timestamp != AV_NOPTS_VALUE;
        const double seconds = has_pts ? session.frame_seconds(decoded, session.video_stream()) : 0.0;
        if (has_pts && discard_until >= 0.0 && seconds + discard_slack_seconds < discard_until) return !stop_requested;
        if (!session.live() && has_pts) {
            if (!wait_until_due(clock, seconds)) return false;
        } else if (stop_requested) {
            return false;
        }
        publish_frame(decoded);
        if (has_pts) position_value = session.relative_seconds(seconds);
        return !stop_requested;
    }

    bool wait_until_due(PresentationClock& clock, double seconds) {
        std::unique_lock lock(control_mutex);
        if (stop_requested || seek_request >= 0.0) return false;
        const bool master_audio = audio.opened() && !session.live() && !audio_sync.finished(audio);
        const double relative = session.relative_seconds(seconds);
        const auto blocked = [this] {
            return stop_requested.load() || state_value.load() != State::Playing || seek_request >= 0.0;
        };
        while (!blocked()) {
            const auto revision = presentation_revision.load();
            if (revision != clock.observed_revision) {
                clock.observed_revision = revision;
                clock.origin_set = false;
                lock.unlock();
                if (!synchronize_audio_rate()) return false;
                lock.lock();
                if (stop_requested || seek_request >= 0.0) return false;
                if (state_value != State::Playing || presentation_revision.load() != revision) continue;
            }
            if (!clock.origin_set) clock.anchor(seconds);
            const double rate = std::max(playback_rate_value.load(), minimum_speed);
            if (master_audio) {
                while (!blocked() && presentation_revision.load() == revision) {
                    lock.unlock();
                    const bool rate_ok = synchronize_audio_rate();
                    lock.lock();
                    if (!rate_ok) return false;
                    if (blocked() || presentation_revision.load() != revision) break;
                    if (audio_sync.clock_seconds(audio) + audio_sync_lead_seconds >= relative) break;
                    if (audio_sync.finished(audio)) {
                        // Audio can end before the video or a tempo filter can
                        // emit fewer samples than the remaining video spans.
                        break;
                    }
                    lock.unlock();
                    const bool wrote_audio = pump_audio();
                    lock.lock();
                    if (stop_requested || seek_request >= 0.0) return false;
                    if (!wrote_audio)
                        condition.wait_for(lock, audio_clock_poll_interval, [this, revision, &blocked] {
                            return blocked() || presentation_revision.load() != revision;
                        });
                }
            }
            // A device consumes audio in blocks. Releasing video immediately
            // when a block crosses the audio threshold produces alternating
            // short/long frame intervals. Keep a steady cadence as well as
            // honoring the audio master, including after a clock re-anchor.
            const auto paced_delay = std::chrono::duration<double>((seconds - clock.media_origin) / rate);
            const auto due =
                clock.origin + std::chrono::duration_cast<std::chrono::steady_clock::duration>(paced_delay);
            const bool catch_up =
                master_audio && relative + maximum_video_lag_seconds < audio_sync.clock_seconds(audio);
            if (catch_up || (master_audio && std::chrono::steady_clock::now() > due + video_reanchor_lag)) {
                clock.anchor(seconds);
            } else if (master_audio) {
                while (!blocked() && presentation_revision.load() == revision &&
                       std::chrono::steady_clock::now() < due) {
                    // Waiting for video must not starve the same thread's
                    // audio producer. Maintain a short, bounded PCM lead.
                    if (!audio_sync.exhausted &&
                        audio.written_seconds() - audio.sink()->clock_seconds() < audio_prefetch_lead_seconds) {
                        lock.unlock();
                        const bool wrote_audio = pump_audio();
                        lock.lock();
                        if (wrote_audio) continue;
                    }
                    condition.wait_until(
                        lock, std::min(due, std::chrono::steady_clock::now() + audio_clock_poll_interval),
                        [this, revision, &blocked] { return blocked() || presentation_revision.load() != revision; });
                }
            } else {
                condition.wait_until(lock, due, [this, revision, &blocked] {
                    return blocked() || presentation_revision.load() != revision;
                });
            }
            if (stop_requested || seek_request >= 0.0) return false;
            if (presentation_revision.load() != revision) continue;
            if (state_value != State::Playing) {
                condition.wait(lock, [this] {
                    return stop_requested.load() || state_value.load() == State::Playing || seek_request >= 0.0;
                });
                if (stop_requested || seek_request >= 0.0) return false;
                clock.observed_revision = presentation_revision.load();
                clock.anchor(seconds);
                continue;
            }
            return true;
        }
        return false;
    }

    void publish_frame(AVFrame* decoded) {
        DisplayFrame converted;
        {
            const auto timer = metrics.time_display();
            AVFrame* source = session.transfer_if_hardware(decoded);
            if (!source) return;
            converted = display.convert(source, session.video_av_stream(), gpu_color_conversion);
            if (source != decoded) session.release_software_frame();
#if defined(__EMSCRIPTEN__)
            if (!converted.frame) {
                set_error("cannot convert video within the browser display limits");
                set_state(State::Error);
            }
#endif
            if (!converted.frame) return;
        }
        if (metrics.enabled) {
            if (converted.frame->format == AV_PIX_FMT_RGBA)
                ++metrics.cpu_converted_frames;
            else
                ++metrics.gpu_prepared_frames;
        }
        Frame next;
        next.impl_ = std::make_shared<Frame::Impl>(std::move(converted.frame), decoded->best_effort_timestamp,
                                                   converted.geometry);
        std::lock_guard lock(frame_mutex);
        latest = std::move(next);
    }

    void decode_audio(AVPacket* packet, AVFrame* decoded) {
        if (avcodec_send_packet(session.audio_codec(), packet) < 0) return;
        while (avcodec_receive_frame(session.audio_codec(), decoded) >= 0) {
            emit_audio_frame(decoded);
            av_frame_unref(decoded);
            if (state_value == State::Error) return;
        }
    }

    void emit_audio_frame(AVFrame* decoded) {
        if (discard_audio(decoded) || !synchronize_audio_rate()) return;
        if (decoded->best_effort_timestamp != AV_NOPTS_VALUE && session.audio_stream() >= 0) {
            const double relative = session.relative_seconds(session.frame_seconds(decoded, session.audio_stream()));
            audio_sync.anchor(relative);
            if (!wait_for_audio_lead(relative, presentation_revision.load())) return;
        }
        if (!audio.consume(decoded)) {
            set_error("cannot resample filtered audio");
            set_state(State::Error);
        }
    }

    bool wait_for_audio_lead(double relative, std::uint64_t synced_revision) {
        if (!audio.opened() || session.live()) return true;
        std::unique_lock lock(control_mutex);
        const auto blocked = [this] {
            return stop_requested.load() || seek_request >= 0.0;
        };
        while (!blocked()) {
            if (state_value != State::Playing) {
                condition.wait(lock, [this, &blocked] { return blocked() || state_value.load() == State::Playing; });
                continue;
            }
            if (presentation_revision.load() != synced_revision) {
                const auto requested_revision = presentation_revision.load();
                lock.unlock();
                if (!synchronize_audio_rate()) return false;
                audio_sync.anchor(relative);
                lock.lock();
                if (blocked()) break;
                synced_revision = requested_revision;
                continue;
            }
            if (!audio.wrote_samples()) return true;
            if (relative <= audio_sync.clock_seconds(audio) + maximum_audio_lead_seconds) return true;
            condition.wait_for(lock, audio_lead_poll_interval, blocked);
        }
        return !stop_requested && seek_request < 0.0;
    }

    bool discard_audio(const AVFrame* frame) const {
        if (discard_until < 0.0 || session.audio_stream() < 0 || frame->best_effort_timestamp == AV_NOPTS_VALUE)
            return false;
        return session.frame_seconds(frame, session.audio_stream()) + discard_slack_seconds < discard_until;
    }

    bool synchronize_audio_rate() {
        const double requested_rate = playback_rate_value.load();
        if (audio.opened() && requested_rate != audio.applied_rate()) {
            // Preserve the media clock using the rate that was active before the flush.
            const double played = audio_sync.clock_seconds(audio);
            if (!audio.reset_tempo(requested_rate)) {
                set_error("cannot configure audio tempo filter");
                set_state(State::Error);
                return false;
            }
            audio_sync.reset_epoch(std::max(audio_sync.media_origin, played));
        }
        return true;
    }

    void set_state(State state) {
        {
            std::lock_guard lock(control_mutex);
            state_value = state;
        }
        condition.notify_all();
    }

    template <typename Predicate>
    void transition_playback(Predicate allowed, State next_state, bool bump_revision, bool pause_audio) {
        bool toggle_audio = false;
        {
            std::lock_guard lock(control_mutex);
            if (!allowed(state_value.load())) return;
            if (bump_revision) ++presentation_revision;
            state_value = next_state;
            toggle_audio = audio.opened();
        }
        condition.notify_all();
        if (toggle_audio) audio.sink()->pause(pause_audio);
    }

    void set_error(std::string message) {
        std::lock_guard lock(error_mutex);
        error_message = std::move(message);
    }

    MediaSession session;
    AudioPipeline audio;
    DisplayConverter display;
    PlaybackMetrics metrics;
    AudioSyncState audio_sync;
    bool loop = false;
    bool gpu_color_conversion = false;
    std::thread worker;
    std::condition_variable condition;
    std::mutex lifecycle_mutex;
    std::mutex open_mutex;
    std::condition_variable open_finished;
    bool open_active = false;
    std::thread::id open_thread{};
    std::mutex control_mutex;
    std::mutex frame_mutex;
    mutable std::mutex error_mutex;
    Frame latest;
    std::string error_message;
    std::atomic<State> state_value{State::Idle};
    std::atomic<bool> stop_requested{false};
    std::atomic<double> position_value{0.0};
    std::atomic<float> volume_value{1.0F};
    std::atomic<double> playback_rate_value{1.0};
    std::atomic<std::uint64_t> presentation_revision{0};
    double seek_request = -1.0;
    bool seek_completed = true;
    bool seek_ok = false;
    bool worker_running = false;
    double discard_until = -1.0;
    PacketQueue held_packets;
    AvPacketPtr prefetch_packet;
    AvFramePtr prefetch_frame;
    bool input_eof = false;
};

Player::Player() : impl_(std::make_unique<Impl>()) {}
Player::~Player() = default;
Player::Player(Player&&) noexcept = default;
Player& Player::operator=(Player&&) noexcept = default;
bool Player::open(const Source& source, const Options& options) { return impl_->open(source, options); }
void Player::close() { impl_->close(); }
void Player::play() {
    if (impl_->state_value == State::Ended && impl_->session.seekable()) seek(0.0);
    impl_->transition_playback([](State s) { return s == State::Paused || s == State::Ended; }, State::Playing, true,
                               false);
}
void Player::pause() {
    impl_->transition_playback([](State s) { return s == State::Playing; }, State::Paused, false, true);
}
void Player::stop() {
    const auto is_active = [](State s) {
        return s != State::Idle && s != State::Opening && s != State::Error;
    };
    if (!is_active(impl_->state_value.load())) return;
    if (impl_->session.seekable()) seek(0.0);
    impl_->transition_playback(is_active, State::Paused, false, true);
}
bool Player::seek(double seconds) {
    if (!std::isfinite(seconds)) return false;
    std::unique_lock lock(impl_->control_mutex);
    const auto state = impl_->state_value.load();
    if (!impl_->session.seekable() || !impl_->worker_running || state == State::Idle || state == State::Opening ||
        state == State::Error)
        return false;
    impl_->seek_request = std::clamp(seconds, 0.0, std::max(0.0, impl_->session.duration()));
    impl_->seek_completed = false;
    impl_->seek_ok = false;
    impl_->condition.notify_all();
    impl_->condition.wait(
        lock, [&] { return impl_->seek_completed || !impl_->worker_running || impl_->stop_requested.load(); });
    return impl_->seek_completed && impl_->seek_ok;
}
bool Player::set_speed(double speed) {
    if (!can_set_speed() || !std::isfinite(speed) || speed < minimum_speed || speed > maximum_speed) return false;
    {
        std::lock_guard lock(impl_->control_mutex);
        if (impl_->playback_rate_value.exchange(speed) != speed) ++impl_->presentation_revision;
    }
    impl_->condition.notify_all();
    return true;
}
State Player::state() const noexcept { return impl_->state_value; }
double Player::position() const noexcept { return impl_->position_value; }
double Player::duration() const noexcept { return impl_->session.duration(); }
bool Player::seekable() const noexcept { return impl_->session.seekable(); }
bool Player::live() const noexcept { return impl_->session.live(); }
bool Player::can_set_speed() const noexcept { return impl_->session.seekable() && !impl_->session.live(); }
double Player::speed() const noexcept { return impl_->playback_rate_value.load(); }
Frame Player::frame() const {
    std::lock_guard lock(impl_->frame_mutex);
    return impl_->latest;
}
void Player::set_volume(float volume) {
    impl_->volume_value = std::isnan(volume) ? 0.0F : std::clamp(volume, 0.0F, 1.0F);
    impl_->audio.set_volume(impl_->volume_value);
}
float Player::volume() const noexcept { return impl_->volume_value.load(); }
bool Player::audio_enabled() const noexcept { return impl_->session.audio_codec() != nullptr; }
std::string Player::error() const {
    std::lock_guard lock(impl_->error_mutex);
    return impl_->error_message;
}
PlaybackStatistics Player::statistics() const noexcept { return impl_->metrics.snapshot(); }

} // namespace imvideo
