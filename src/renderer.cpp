#include <imvideo/imvideo.hpp>

#include "media/video.hpp"

#include <cstdint>

extern "C" {
#include <libavutil/pixfmt.h>
}

#if defined(__APPLE__)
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

#if !defined(_WIN32)
extern "C" void glBindBuffer(GLenum, GLuint);
#endif

namespace imvideo {
namespace {
#if defined(_WIN32)
using BindBufferProc = void(APIENTRY*)(GLenum, GLuint);
#else
using BindBufferProc = void (*)(GLenum, GLuint);
#endif

BindBufferProc load_bind_buffer() noexcept {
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

void clear_gl_errors() noexcept {
    while (glGetError() != GL_NO_ERROR) {}
}

void set_texture_parameters(GLint filter) noexcept {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// Ignore and restore the host's unpack/PBO state around texture uploads.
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
    }

    ~PixelUnpackState() {
        if (!bind_buffer_) return;
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment_);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length_);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, skip_rows_);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, skip_pixels_);
        bind_buffer_(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(buffer_));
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
};
} // namespace

struct Renderer::Impl {
    ~Impl() {
        if (texture_id != 0) glDeleteTextures(1, &texture_id);
    }

    bool update(AVFrame* source) {
        if (!source || source->width <= 0 || source->height <= 0 || source->width > maximum_display_dimension ||
            source->height > maximum_display_dimension)
            return false;
        if (maximum_size == 0) glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum_size);
        if (source->width > maximum_size || source->height > maximum_size) return false;
        if (source->format != AV_PIX_FMT_RGBA || !source->data[0] || source->linesize[0] < source->width * 4)
            return false;

        const int next_width = source->width;
        const int next_height = source->height;
        if (source->linesize[0] % 4 != 0) return false;
        if (!upload(next_width, next_height, source->data[0], source->linesize[0] / 4)) return false;
        width = next_width;
        height = next_height;
        return true;
    }

    bool upload(int upload_width, int upload_height, const std::uint8_t* data, int row_length) {
        clear_gl_errors();
        if (!bind_buffer) bind_buffer = load_bind_buffer();
        if (!bind_buffer) return false;
        const PixelUnpackState unpack{bind_buffer};
        GLint previous_binding = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_binding);

        const bool create_texture = texture_id == 0;
        if (create_texture) glGenTextures(1, &texture_id);
        if (texture_id != 0) {
            glBindTexture(GL_TEXTURE_2D, texture_id);
            if (create_texture) set_texture_parameters(GL_LINEAR);
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
        if (texture_id != 0) {
            if (upload_width == width && upload_height == height) {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, upload_width, upload_height, GL_RGBA, GL_UNSIGNED_BYTE, data);
            } else {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, upload_width, upload_height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             data);
            }
        }
        const bool uploaded = texture_id != 0 && glGetError() == GL_NO_ERROR;
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_binding));
        if (!uploaded) {
            if (create_texture && texture_id != 0) {
                glDeleteTextures(1, &texture_id);
                texture_id = 0;
            }
            clear_gl_errors();
            return false;
        }
        return true;
    }

    BindBufferProc bind_buffer = nullptr;
    GLuint texture_id = 0;
    int width = 0;
    int height = 0;
    GLint maximum_size = 0;
    std::weak_ptr<Frame::Impl> uploaded;
};

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}
Renderer::~Renderer() = default;
Renderer::Renderer(Renderer&&) noexcept = default;
Renderer& Renderer::operator=(Renderer&&) noexcept = default;

Texture Renderer::update(const Frame& frame) {
    if (!impl_ || !frame) return {};
    if (impl_->uploaded.lock() != frame.impl_) {
        // An unsuccessful upload may have changed part of the previous texture.
        impl_->uploaded.reset();
        if (!impl_->update(frame.impl_->av_frame.get())) return {};
        impl_->uploaded = frame.impl_;
    }
    return {impl_->texture_id, impl_->width, impl_->height};
}

void Renderer::invalidate() noexcept {
    if (!impl_) return;
    impl_->bind_buffer = nullptr;
    impl_->texture_id = 0;
    impl_->width = impl_->height = 0;
    impl_->maximum_size = 0;
    impl_->uploaded.reset();
}

} // namespace imvideo
