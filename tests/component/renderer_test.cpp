#include <imvideo/imvideo.hpp>

#include <catch2/catch_test_macros.hpp>

#include <EGL/egl.h>
#include <GL/gl.h>
#include <array>
#include <chrono>
#include <thread>

namespace {
struct OffscreenContext {
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;

    bool open() {
        if (!eglInitialize(display, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API)) return false;
        const EGLint config_attrs[]{EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
        EGLConfig config{};
        EGLint count = 0;
        if (!eglChooseConfig(display, config_attrs, &config, 1, &count) || !count) return false;
        const EGLint size[]{EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
        surface = eglCreatePbufferSurface(display, config, size);
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, nullptr);
        return surface && context && eglMakeCurrent(display, surface, surface, context);
    }
    ~OffscreenContext() {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (context) eglDestroyContext(display, context);
        if (surface) eglDestroySurface(display, surface);
        eglTerminate(display);
    }
};
} // namespace

TEST_CASE("Repeated frames skip texture uploads until invalidation", "[renderer]") {
    OffscreenContext gl;
    REQUIRE(gl.open());
    imvideo::Player player;
    imvideo::Renderer renderer;
    REQUIRE(player.open(IMVIDEO_TEST_IMAGE));
    for (int i = 0; i < 200 && !player.snapshot().frame; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto frame = player.snapshot().frame;
    const auto view = renderer.update(frame);
    REQUIRE(view);
    REQUIRE(view.width == 8);
    REQUIRE(view.height == 8);
    REQUIRE(view.aspect_ratio() == 1.0F);

    GLuint texture = view.id;
    glBindTexture(GL_TEXTURE_2D, texture);
    std::array<GLubyte, 8 * 8 * 4> image{};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
    const auto original = image;
    image[0] ^= 0xff;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
    REQUIRE(renderer.update(player.snapshot().frame));
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
    REQUIRE(image != original);
    glDeleteTextures(1, &texture);
    renderer.invalidate();
    const auto recreated = renderer.update(frame);
    REQUIRE(recreated);
    glBindTexture(GL_TEXTURE_2D, recreated.id);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
    REQUIRE(image == original);
    REQUIRE(glGetError() == GL_NO_ERROR);
}
