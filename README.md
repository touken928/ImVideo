<h1 align="center">ImVideo</h1>

<p align="center">
  <strong>Lightweight C++17 video playback for Dear ImGui, powered by FFmpeg.</strong>
</p>

<p align="center">
  <a href="https://en.cppreference.com/w/cpp/17.html"><img src="https://img.shields.io/badge/C%2B%2B-17-blue.svg?style=for-the-badge&amp;logo=cplusplus" alt="C++17"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-blue.svg?style=for-the-badge" alt="License: Apache 2.0"></a>
  <a href="https://github.com/touken928/ImVideo/actions/workflows/build-and-release.yml"><img src="https://img.shields.io/github/actions/workflow/status/touken928/ImVideo/build-and-release.yml?style=for-the-badge&amp;logo=githubactions&amp;logoColor=white&amp;label=build" alt="Build status"></a>
  <a href="https://github.com/touken928/ImVideo/releases"><img src="https://img.shields.io/github/v/release/touken928/ImVideo?style=for-the-badge&amp;logo=github&amp;label=release" alt="GitHub release"></a>
  <a href="https://github.com/touken928/ImVideo/stargazers"><img src="https://img.shields.io/github/stars/touken928/ImVideo?style=for-the-badge&amp;color=yellow&amp;logo=github" alt="GitHub stars"></a>
</p>

ImVideo plays local files, HTTP(S) streams, and RTSP sources (TCP). It tries
platform hardware decoders before falling back to multithreaded software
decoding, and exposes display-oriented RGBA8 frames plus pull-based stereo
float32 PCM:

```
Path or URL -> Player -> take_frame() (RGBA8) -> Your Texture / Backend
                      -> read_audio() (f32x2) -> Your Audio Callback
```

The core library has no dependency on OpenGL, SDL, or any window/audio toolkit.
Upload `Frame::data()` with `width()`, `height()`, and `stride()` to OpenGL,
Vulkan, Metal, Direct3D, or SDL.

## Usage

Include `<imvideo.hpp>`. Keep a `Player` alive across frames and upload each
frame returned by `take_frame()`.

```cpp
#include <imvideo.hpp>

imvideo::Player player;
player.enable_audio(48000); // Optional: enable stereo float32 PCM output
player.play("movie.mp4");   // Opens asynchronously and starts playing

// In the UI loop
const auto status = player.snapshot();
if (status.state == imvideo::State::Error) {
    // Handle status.error
} else if (const auto frame = player.take_frame()) {
    // Upload frame.data() (RGBA8, width(), height(), stride())
}

// In your audio device callback (lock-free, real-time safe)
// player.read_audio(output_stereo_f32, frame_count);
```

### API Notes

- **Opening**: `play(uri)` opens asynchronously on the worker thread and starts
  playing once ready. `open(uri)` waits for initialization and enters `Paused`
  so callers can inspect metadata or `seek()` before calling `play()`. Both
  replace any active session; calling `close()` from another thread interrupts a
  blocking `open()`.
- **Controls**: Call controls from one thread. `set_volume()`, `set_loop()`,
  `enable_audio()`, and `disable_audio()` take effect immediately and persist
  across opens. Seekable inputs support `0.25x`–`4.0x` playback via
  `set_speed()`; live sources stay at `1.0x`. `seek()` waits for the demuxer;
  calling `play()` from `Ended` restarts a seekable input.
- **Frames & Status**: `snapshot()` returns one consistent read of `state`,
  `position`, `duration` (`std::optional<double>`), `speed`, `volume`, `loop`,
  `seekable`, `live`, `sample_rate`, and `error`. `take_frame()` returns each
  new decoded `Frame` once (or an empty `Frame` if unchanged), so callers do not
  need to track a previous frame. Copying a `Frame` shares its pooled RGBA8
  pixels and stays valid after `close()`.
- **Audio**: Pull interleaved stereo `float32` PCM via `read_audio()`. It is
  lock-free, applies volume, zero-fills unfilled tail frames, and drives A/V sync
  while buffered samples are available (falling back to the steady clock
  otherwise). Stop calling `read_audio()` before destroying `Player`.

## Build and Package

Requires Conan 2 and CMake. The recipe pins FFmpeg 9.0.2 and doctest 2.5.3.

```sh
conan profile detect --force
conan create . -s build_type=Release -b missing
```

Consumers link `imvideo::imvideo` after `find_package(imvideo CONFIG REQUIRED)`.

For a system build (FFmpeg 9 dev packages, pkg-config, doctest):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DIMVIDEO_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

### Example (`implayer`)

The SDL3 + Dear ImGui example consumes the packaged `imvideo` library:

```sh
cd example/implayer
conan install . -s build_type=Release -b missing
cmake --preset conan-release
cmake --build --preset conan-release
./build/Release/implayer /path/to/movie.mp4
```

## Development and Releases

### Formatting

Check and format tracked C++ files with pinned `clang-format 22.1.8`:

```sh
git ls-files -z '*.hpp' '*.cpp' | xargs -0 uvx --from clang-format==22.1.8 clang-format -i
git ls-files -z '*.hpp' '*.cpp' | xargs -0 uvx --from clang-format==22.1.8 clang-format --dry-run --Werror
```

### CI and Windows Releases

Every push checks formatting and builds/tests `imvideo` on `ubuntu-latest` for
Linux x86_64 and Windows x86_64 using Zig with cached Conan dependencies.

Pushing a version tag `vx.y.z` (matching `conanfile.py`, `CMakeLists.txt`, and
`example/implayer/conanfile.py`) additionally builds a statically linked Windows
x86_64 `implayer` (no FFmpeg, SDL3, or MSVC runtime DLLs required) and publishes
`implayer-windows-x86_64.zip` to the GitHub Release:

```sh
git tag vx.y.z
git push origin vx.y.z
```
