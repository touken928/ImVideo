#pragma once

#if defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#elif defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl3.h>
#elif defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#else
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#endif

// The Windows SDK's GL 1.1 header omits these later core enums.
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_UNPACK_SKIP_ROWS
#define GL_UNPACK_SKIP_ROWS 0x0CF3
#endif
#ifndef GL_UNPACK_SKIP_PIXELS
#define GL_UNPACK_SKIP_PIXELS 0x0CF4
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER_BINDING
#define GL_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
extern "C" void glBindBuffer(GLenum, GLuint);
#endif

namespace imvideo {

#if defined(_WIN32)
using BindBufferProc = void(APIENTRY*)(GLenum, GLuint);
#else
using BindBufferProc = void (*)(GLenum, GLuint);
#endif

inline BindBufferProc load_bind_buffer() noexcept {
#if defined(_WIN32)
    auto proc = reinterpret_cast<BindBufferProc>(wglGetProcAddress("glBindBuffer"));
    if (proc == nullptr || proc == reinterpret_cast<BindBufferProc>(1) || proc == reinterpret_cast<BindBufferProc>(2) ||
        proc == reinterpret_cast<BindBufferProc>(3) || proc == reinterpret_cast<BindBufferProc>(-1))
        return nullptr;
    return proc;
#else
    return &glBindBuffer;
#endif
}

inline void clear_gl_errors() noexcept {
    while (glGetError() != GL_NO_ERROR) {}
}

inline void set_texture_parameters(GLint filter) noexcept {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// Both RGBA and planar uploads must ignore and restore the host's unpack/PBO
// state, including WebGL's additional image-conversion flags.
class PixelUnpackState {
public:
    explicit PixelUnpackState(BindBufferProc bind_buffer) : bind_buffer_(bind_buffer) {
        if (!bind_buffer_) return;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment_);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length_);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows_);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_pixels_);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &buffer_);
        bind_buffer_(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
#if defined(__EMSCRIPTEN__)
        glGetIntegerv(flip_y, &flip_);
        glGetIntegerv(premultiply_alpha, &premultiply_);
        glGetIntegerv(colorspace_conversion, &colorspace_);
        glPixelStorei(flip_y, GL_FALSE);
        glPixelStorei(premultiply_alpha, GL_FALSE);
        glPixelStorei(colorspace_conversion, GL_NONE);
#endif
    }

    ~PixelUnpackState() {
        if (!bind_buffer_) return;
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment_);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length_);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, skip_rows_);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, skip_pixels_);
        bind_buffer_(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(buffer_));
#if defined(__EMSCRIPTEN__)
        glPixelStorei(flip_y, flip_);
        glPixelStorei(premultiply_alpha, premultiply_);
        glPixelStorei(colorspace_conversion, colorspace_);
#endif
    }

    PixelUnpackState(const PixelUnpackState&) = delete;
    PixelUnpackState& operator=(const PixelUnpackState&) = delete;

private:
    BindBufferProc bind_buffer_ = nullptr;
    GLint alignment_ = 0;
    GLint row_length_ = 0;
    GLint skip_rows_ = 0;
    GLint skip_pixels_ = 0;
    GLint buffer_ = 0;
#if defined(__EMSCRIPTEN__)
    static constexpr GLenum flip_y = 0x9240;
    static constexpr GLenum premultiply_alpha = 0x9241;
    static constexpr GLenum colorspace_conversion = 0x9243;
    GLint flip_ = 0;
    GLint premultiply_ = 0;
    GLint colorspace_ = 0;
#endif
};

} // namespace imvideo
