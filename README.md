<h1 align="center">ImVideo</h1>

<p align="center">
  <strong>Lightweight C++17 video playback for Dear ImGui, powered by FFmpeg and OpenGL.</strong>
</p>

<p align="center">
  <a href="https://en.cppreference.com/w/cpp/17.html"><img src="https://img.shields.io/badge/C%2B%2B-17-blue.svg?style=for-the-badge&amp;logo=cplusplus" alt="C++17"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-blue.svg?style=for-the-badge" alt="License: Apache 2.0"></a>
  <a href="https://github.com/touken928/ImVideo/actions/workflows/build-and-release.yml"><img src="https://img.shields.io/github/actions/workflow/status/touken928/ImVideo/build-and-release.yml?style=for-the-badge&amp;logo=githubactions&amp;logoColor=white&amp;label=build" alt="Build status"></a>
  <a href="https://github.com/touken928/ImVideo/releases"><img src="https://img.shields.io/github/v/release/touken928/ImVideo?style=for-the-badge&amp;logo=github&amp;label=release" alt="GitHub release"></a>
  <a href="https://github.com/touken928/ImVideo/stargazers"><img src="https://img.shields.io/github/stars/touken928/ImVideo?style=for-the-badge&amp;color=yellow&amp;logo=github" alt="GitHub stars"></a>
</p>

ImVideo accepts local files, HTTP(S) streams, and RTSP sources. It tries
platform hardware decoders before falling back to software decoding, then
exposes decoded video through a small pipeline:

```
Path or URL -> Player -> Snapshot.frame -> Renderer -> Texture
```

The library uses OpenGL for rendering. It does not depend on a window toolkit;
the host may use GLFW, SDL3, Qt, or another OpenGL context provider.

## Build and package

The package uses Conan 2, CMake and Ninja. The 0.3 recipe pins FFmpeg 9.0.2
and builds tests with Catch2 3.16.1.

```sh
conan profile detect --force
conan create . -s build_type=Release -b missing
```

The recipe creates `imvideo/x.y.z`. Consumers use the normal Conan CMake flow
and link `imvideo::imvideo` after `find_package(imvideo CONFIG REQUIRED)`.

For a system build, install FFmpeg 9 development packages, pkg-config,
OpenGL development headers and Catch2 3.16 or newer. Then run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DIMVIDEO_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Add `-DIMVIDEO_TEST_EGL=ON` for the OpenGL upload test. On headless Linux
with Mesa, run CTest with `EGL_PLATFORM=surfaceless`. The network cancellation
test opens a temporary loopback socket.

## Code formatting

The project is formatted with clang-format 22.1.8. Use `uvx` to run the pinned
version on tracked C++ sources and headers before submitting changes:

```sh
git ls-files -z '*.hpp' '*.cpp' | xargs -0 uvx --from clang-format==22.1.8 clang-format -i
git ls-files -z '*.hpp' '*.cpp' | xargs -0 uvx --from clang-format==22.1.8 clang-format --dry-run --Werror
```

GitHub Actions runs the same check on every push.

## Build the example through the package

The example deliberately consumes the packaged library rather than adding the
source tree as a subdirectory. Build it after creating the core package.

```sh
cd example/implayer
conan install . -of build -s build_type=Release -b missing
cmake --preset conan-release
cmake --build --preset conan-release
./build/build/Release/implayer /path/to/movie.mp4
```

Pass an HTTP(S) URL or RTSP URL in place of a local file. The example provides
play/pause, seeking when supported, `0.25x` to `4.0x` playback controls, volume
control, and aspect-preserving video scaling. Its GLFW host is borderless; the visible title
bar, roll-up control, drag region, resize handles, and close control are
provided by ImGui.

## Continuous integration and Windows releases

Every push builds, tests, and packages the core `imvideo` library on
`ubuntu-latest` for Linux x86_64 and Windows x86_64 using Zig. Platform-specific
Conan caches retain the compiled dependency packages between runs, so unchanged
dependencies such as FFmpeg are not rebuilt from source for every commit.

Pushing a version tag such as `vx.y.z` additionally builds the statically linked
Windows x86_64 `implayer`, verifies that the tag matches the Conan package
version, and publishes `implayer-windows-x86_64.zip` in the corresponding GitHub
Release. The executable still uses Windows system libraries, but does not
require separately distributed FFmpeg, GLFW, or MSVC runtime DLLs.

```sh
git tag vx.y.z
git push origin vx.y.z
```

Keep the library version in `conanfile.py`, `CMakeLists.txt` and the example recipe in sync.

## Playback

Include `<imvideo/imvideo.hpp>` for the public API. Keep a player and renderer
alive across UI frames. The renderer needs a current OpenGL context during
upload and destruction.

```cpp
#include <imvideo/imvideo.hpp>
#include <imgui.h>

imvideo::Player player;
imvideo::Renderer renderer;

// Once, when the user chooses a file or URL
player.open_async("movie.mp4");

// In the UI loop
const auto video = player.snapshot();
if (video.state == imvideo::State::Error) {
    ImGui::TextUnformatted(video.error.c_str());
} else if (auto image = renderer.update(video.frame)) {
    ImGui::Image((ImTextureID)image.id, {float(image.width), float(image.height)});
}
```

For a synchronous startup, `player.open("movie.mp4")` returns a success flag.
Both opening methods accept local paths, HTTP(S) and RTSP URLs. A new open
stops and joins the previous session first. `open_async()` runs probing and
decoder initialization on the playback worker. Track progress through
`snapshot().state`. A paused open starts decoding when you call `play()`.

Call controls from one thread. `seek(seconds)` waits for the demuxer and can
block on an in-flight network read. A second thread may use `close()` to
interrupt a synchronous open once the state reaches `Opening`.

### Public API changes in 0.3

- Pass paths and URLs directly. The player detects RTSP and selects TCP.
- Read one `Snapshot` per UI tick. It owns the current `frame`, `error` and
  `statistics`, together with `state`, `position`, `duration`, `speed`, `volume`,
  `seekable`, `live`, `audio_enabled` and `audio_sample_rate`. Copying the frame
  shares its pixels. `Frame::timestamp()` and position use seconds from the
  start of the input.
- Seekable inputs support 0.25x through 4x playback. Live sources stay at 1x.
  Seeking from `Ended` leaves the player paused at the requested position.
  Playing directly from `Ended` restarts a seekable input.
- `Renderer::update(frame)` returns a borrowed `Texture` with `id`, `width`,
  `height` and `aspect_ratio()`. It returns an empty view on empty input or
  upload failure. Reusing a frame skips all GL calls. Treat the texture as
  read-only and call `invalidate()` after context loss.
- Audio is pull-based. Set `OpenOptions::audio_sample_rate` to your audio
  device's sample rate (for example `48000`) and call `player.read_audio()` from
  your audio callback. `read_audio()` is lock-free and real-time safe, applies
  volume, zero-fills any unfilled tail frames, and returns the number of
  interleaved stereo float32 frames read. Stop calling `read_audio()` before
  destroying `Player`.

### Scheduling and diagnostics

The control thread publishes commands to one worker. The worker keeps one
pending decoded frame per track. It stops reading ahead at 64 packets or a
16 MiB payload watermark per track. An individual packet can cross that
watermark. Audio and video share a single interruptible wait. Buffered PCM in
the internal lock-free ring constrains presentation as frames are pulled through
`read_audio()`. Before the first audio sample, between audio segments and after
the audio tail, the steady clock advances video.

Audio is optional. Set `OpenOptions::audio_sample_rate` to a positive rate to
enable decoding, tempo filtering and stereo resampling. Set `fail_on_audio_error`
to report decoder or configuration failures. Without an audio stream, video
still plays. The worker drains buffered samples before ending or looping finite
media. Speed changes with audio seek back to the presented position and rebuild
the tempo filter.

Enable `collect_statistics` to read `player.snapshot().statistics`. Counters cover
decoded frames, CPU conversions and frames discarded before conversion.
`decode_ms` and `display_ms` measure elapsed video processing time and exclude
presentation waits and OpenGL uploads. Hardware frames are downloaded for
CPU conversion to RGBA. A retained `Frame` stays valid after closing the player.
