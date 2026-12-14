#include <imvideo/renderer.hpp>

#include "frame_internal.hpp"
#include "gl_api.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

extern "C" {
#include <libavutil/pixfmt.h>
}

namespace imvideo {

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
        const std::uint8_t* data = source->data[0];
        int row_length = source->linesize[0] / 4;
        if (source->linesize[0] % 4 != 0) {
            pixels.resize(static_cast<std::size_t>(next_width) * next_height * 4);
            for (int row = 0; row < next_height; ++row) {
                std::memcpy(pixels.data() + static_cast<std::size_t>(row) * next_width * 4,
                            source->data[0] + static_cast<std::size_t>(row) * source->linesize[0],
                            static_cast<std::size_t>(next_width) * 4);
            }
            data = pixels.data();
            row_length = next_width;
        }
        if (!upload(next_width, next_height, data, row_length)) return false;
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
    std::vector<std::uint8_t> pixels;
};

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}
Renderer::~Renderer() = default;
Renderer::Renderer(Renderer&&) noexcept = default;
Renderer& Renderer::operator=(Renderer&&) noexcept = default;

bool Renderer::update(const Frame& frame) {
    return impl_ && frame.impl_ && frame.impl_->av_frame && impl_->update(frame.impl_->av_frame.get());
}

void Renderer::invalidate() noexcept {
    if (!impl_) return;
    impl_->bind_buffer = nullptr;
    impl_->texture_id = 0;
    impl_->width = impl_->height = 0;
    impl_->maximum_size = 0;
    impl_->pixels.clear();
}

std::uintptr_t Renderer::texture() const noexcept { return impl_ ? impl_->texture_id : 0; }
int Renderer::width() const noexcept { return impl_ ? impl_->width : 0; }
int Renderer::height() const noexcept { return impl_ ? impl_->height : 0; }

} // namespace imvideo
