#include <imvideo.hpp>

#define MINIAUDIO_IMPLEMENTATION
#if defined(_WIN32)
#define NOMINMAX
#endif
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <miniaudio.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace {

class VideoTexture {
public:
    VideoTexture() = default;
    ~VideoTexture() {
        reset();
    }

    VideoTexture(const VideoTexture &) = delete;
    VideoTexture &operator=(const VideoTexture &) = delete;

    void reset() noexcept {
        if (id_ != 0) {
            glDeleteTextures(1, &id_);
            id_ = 0;
        }
        width_ = height_ = 0;
        last_frame_ = {};
    }

    bool update(const imvideo::Frame &frame) {
        if (!frame) return false;
        if (frame == last_frame_) return id_ != 0;
        if (frame.stride() % 4 != 0) return false;
        if (id_ == 0) {
            glGenTextures(1, &id_);
            if (id_ == 0) return false;
            glBindTexture(GL_TEXTURE_2D, id_);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            glBindTexture(GL_TEXTURE_2D, id_);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, frame.stride() / 4);
        if (frame.width() != width_ || frame.height() != height_) {
            width_ = frame.width();
            height_ = frame.height();
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width_, height_, 0, GL_RGBA, GL_UNSIGNED_BYTE, frame.data());
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, frame.data());
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        last_frame_ = frame;
        return true;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return id_ != 0;
    }
    [[nodiscard]] GLuint id() const noexcept {
        return id_;
    }
    [[nodiscard]] float aspect_ratio() const noexcept {
        return height_ > 0 ? static_cast<float>(width_) / static_cast<float>(height_) : 0.0F;
    }

private:
    GLuint id_ = 0;
    int width_ = 0;
    int height_ = 0;
    imvideo::Frame last_frame_;
};

class AudioOutput {
public:
    explicit AudioOutput(imvideo::Player &player) {
        auto config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_f32;
        config.playback.channels = 2;
        config.dataCallback = [](ma_device *device, void *output, const void *, ma_uint32 frames) {
            static_cast<imvideo::Player *>(device->pUserData)->read_audio(static_cast<float *>(output), frames);
        };
        config.pUserData = &player;
        if (ma_device_init(nullptr, &config, &device_) == MA_SUCCESS) {
            if (ma_device_start(&device_) == MA_SUCCESS) {
                sample_rate_ = static_cast<int>(device_.sampleRate);
                started_ = true;
            } else {
                ma_device_uninit(&device_);
            }
        }
    }

    ~AudioOutput() {
        if (started_) ma_device_uninit(&device_);
    }

    AudioOutput(const AudioOutput &) = delete;
    AudioOutput &operator=(const AudioOutput &) = delete;

    [[nodiscard]] int sample_rate() const noexcept {
        return sample_rate_;
    }

private:
    ma_device device_{};
    int sample_rate_ = 0;
    bool started_ = false;
};

enum ResizeEdge : unsigned {
    ResizeNone = 0,
    ResizeLeft = 1U << 0U,
    ResizeRight = 1U << 1U,
    ResizeTop = 1U << 2U,
    ResizeBottom = 1U << 3U,
};

struct WindowChromeState {
    bool dragging = false;
    bool resizing = false;
    bool collapsed = false;
    unsigned resize_edges = ResizeNone;
    int cursor_offset_x = 0;
    int cursor_offset_y = 0;
    int resize_cursor_x = 0;
    int resize_cursor_y = 0;
    int resize_window_x = 0;
    int resize_window_y = 0;
    int resize_width = 1280;
    int resize_height = 720;
    int expanded_width = 1280;
    int expanded_height = 720;
};

void get_screen_cursor_position(GLFWwindow *window, int &screen_x, int &screen_y) {
    int window_x = 0;
    int window_y = 0;
    double cursor_x = 0.0;
    double cursor_y = 0.0;
    glfwGetWindowPos(window, &window_x, &window_y);
    glfwGetCursorPos(window, &cursor_x, &cursor_y);
    screen_x = window_x + static_cast<int>(std::lround(cursor_x));
    screen_y = window_y + static_cast<int>(std::lround(cursor_y));
}

unsigned hovered_resize_edges(const ImVec2 &window_position, const ImVec2 &window_size) {
    constexpr float grip_size = 6.0F;
    const ImVec2 mouse = ImGui::GetMousePos();
    const ImVec2 window_max = {window_position.x + window_size.x, window_position.y + window_size.y};
    if (!ImGui::IsMouseHoveringRect(window_position, window_max, false)) return ResizeNone;

    unsigned edges = ResizeNone;
    if (mouse.x < window_position.x + grip_size) edges |= ResizeLeft;
    if (mouse.x >= window_max.x - grip_size) edges |= ResizeRight;
    if (mouse.y < window_position.y + grip_size) edges |= ResizeTop;
    if (mouse.y >= window_max.y - grip_size) edges |= ResizeBottom;
    return edges;
}

void set_resize_cursor(unsigned edges) {
    if (((edges & ResizeLeft) && (edges & ResizeTop)) || ((edges & ResizeRight) && (edges & ResizeBottom))) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
    } else if (((edges & ResizeRight) && (edges & ResizeTop)) || ((edges & ResizeLeft) && (edges & ResizeBottom))) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW);
    } else if (edges & (ResizeLeft | ResizeRight)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (edges & (ResizeTop | ResizeBottom)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    }
}

bool update_window_resize(GLFWwindow *window, WindowChromeState &state, const ImVec2 &window_position,
                          const ImVec2 &window_size) {
    constexpr int minimum_width = 480;
    constexpr int minimum_height = 270;
    const unsigned hovered_edges = hovered_resize_edges(window_position, window_size);
    const unsigned cursor_edges = state.resizing ? state.resize_edges : hovered_edges;
    if (cursor_edges != ResizeNone) set_resize_cursor(cursor_edges);

    if (!state.resizing && hovered_edges != ResizeNone && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        state.dragging = false;
        state.resizing = true;
        state.resize_edges = hovered_edges;
        get_screen_cursor_position(window, state.resize_cursor_x, state.resize_cursor_y);
        glfwGetWindowPos(window, &state.resize_window_x, &state.resize_window_y);
        glfwGetWindowSize(window, &state.resize_width, &state.resize_height);
    }
    if (!state.resizing) return hovered_edges != ResizeNone;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        state.resizing = false;
        state.resize_edges = ResizeNone;
        return hovered_edges != ResizeNone;
    }

    int cursor_x = 0;
    int cursor_y = 0;
    get_screen_cursor_position(window, cursor_x, cursor_y);
    const int delta_x = cursor_x - state.resize_cursor_x;
    const int delta_y = cursor_y - state.resize_cursor_y;
    int new_x = state.resize_window_x;
    int new_y = state.resize_window_y;
    int new_width = state.resize_width;
    int new_height = state.resize_height;

    if (state.resize_edges & ResizeLeft) {
        new_width = std::max(minimum_width, state.resize_width - delta_x);
        new_x = state.resize_window_x + state.resize_width - new_width;
    } else if (state.resize_edges & ResizeRight) {
        new_width = std::max(minimum_width, state.resize_width + delta_x);
    }
    if (state.resize_edges & ResizeTop) {
        new_height = std::max(minimum_height, state.resize_height - delta_y);
        new_y = state.resize_window_y + state.resize_height - new_height;
    } else if (state.resize_edges & ResizeBottom) {
        new_height = std::max(minimum_height, state.resize_height + delta_y);
    }

    glfwSetWindowSize(window, new_width, new_height);
    if (new_x != state.resize_window_x || new_y != state.resize_window_y) glfwSetWindowPos(window, new_x, new_y);
    state.expanded_width = new_width;
    state.expanded_height = new_height;
    return true;
}

void update_window_chrome(GLFWwindow *window, WindowChromeState &state) {
    const ImVec2 window_position = ImGui::GetWindowPos();
    const ImVec2 window_size = ImGui::GetWindowSize();
    const float title_bar_height = ImGui::GetFrameHeight();

    const bool collapsed = ImGui::IsWindowCollapsed();
    if (collapsed != state.collapsed) {
        if (collapsed) {
            glfwGetWindowSize(window, &state.expanded_width, &state.expanded_height);
            glfwSetWindowSize(window, state.expanded_width, static_cast<int>(std::ceil(title_bar_height)));
        } else {
            glfwSetWindowSize(window, state.expanded_width, state.expanded_height);
        }
        state.collapsed = collapsed;
    }

    const bool resize_region_active = !collapsed && update_window_resize(window, state, window_position, window_size);
    const ImVec2 drag_min = {
        window_position.x + title_bar_height,
        window_position.y,
    };
    const ImVec2 drag_max = {
        window_position.x + window_size.x - title_bar_height,
        window_position.y + title_bar_height,
    };
    const bool drag_region_hovered = ImGui::IsMouseHoveringRect(drag_min, drag_max, false);
    if (!resize_region_active && drag_region_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        double cursor_x = 0.0;
        double cursor_y = 0.0;
        glfwGetCursorPos(window, &cursor_x, &cursor_y);
        state.cursor_offset_x = static_cast<int>(std::lround(cursor_x));
        state.cursor_offset_y = static_cast<int>(std::lround(cursor_y));
        state.dragging = true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) state.dragging = false;
    if (!state.dragging) return;

    int screen_x = 0;
    int screen_y = 0;
    get_screen_cursor_position(window, screen_x, screen_y);
    glfwSetWindowPos(window, screen_x - state.cursor_offset_x, screen_y - state.cursor_offset_y);
}

void draw_controls(imvideo::Player &player, const imvideo::Snapshot &status, bool &seeking, float &seek_position) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {6.0F, 4.0F});
    const bool playing = status.state == imvideo::State::Playing;
    if (ImGui::Button(playing ? "Pause" : "Play", {54.0F, 0.0F})) playing ? player.pause() : player.play();

    ImGui::SameLine();
    static constexpr double rates[] = {0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};
    static constexpr const char *labels[] = {"0.25x", "0.5x", "1.0x", "1.5x", "2.0x", "3.0x", "4.0x"};
    int selected = 0;
    const double current_rate = status.speed;
    for (int index = 1; index < IM_ARRAYSIZE(rates); ++index)
        if (std::abs(rates[index] - current_rate) < std::abs(rates[selected] - current_rate)) selected = index;
    const bool rate_supported = status.seekable;
    ImGui::BeginDisabled(!rate_supported);
    ImGui::SetNextItemWidth(64.0F);
    if (ImGui::Combo("##speed", &selected, labels, IM_ARRAYSIZE(labels))) player.set_speed(rates[selected]);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(rate_supported ? "Playback speed"
                                         : "Playback speed is unavailable for live or non-seekable input");
    }

    ImGui::SameLine();
    float volume_percent = status.volume * 100.0F;
    ImGui::SetNextItemWidth(96.0F);
    if (ImGui::SliderFloat("##volume", &volume_percent, 0.0F, 100.0F, "Vol %.0f%%"))
        player.set_volume(volume_percent / 100.0F);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Volume");

    if (status.seekable && status.duration) {
        ImGui::SameLine();
        const float duration = static_cast<float>(*status.duration);
        if (!seeking) seek_position = static_cast<float>(status.position);
        char position_format[48]{};
        std::snprintf(position_format, sizeof(position_format), "%%.1f / %.1f s", duration);
        ImGui::SetNextItemWidth(-1.0F);
        const bool edited = ImGui::SliderFloat("##position", &seek_position, 0.0F, duration, position_format);
        const bool still_seeking = ImGui::IsItemActive();
        // Commit once on release because network seeks can block.
        if ((seeking && !still_seeking) || (edited && !still_seeking)) player.seek(seek_position);
        seeking = still_seeking;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Playback position");
    }
    ImGui::PopStyleVar();
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: implayer <file-or-url>\n");
        return 2;
    }
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
#if defined(__APPLE__)
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif
    GLFWwindow *window = glfwCreateWindow(1280, 720, "implayer", nullptr, nullptr);
    if (!window) {
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetStyle().WindowBorderSize = 0.0F;
    ImGui::GetStyle().WindowRounding = 0.0F;
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 150");

    imvideo::Player player;
    AudioOutput audio(player);
    VideoTexture texture;
    player.set_sample_rate(audio.sample_rate());
    player.open_async(argv[1]);
    player.play();

    bool player_window_open = true;
    bool seeking = false;
    float seek_position = 0.0F;
    WindowChromeState window_chrome;
    while (player_window_open && !glfwWindowShouldClose(window)) {
        glfwPollEvents();
        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED)) {
            glfwWaitEvents();
            continue;
        }
        const auto status = player.snapshot();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        const ImGuiViewport *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        constexpr ImGuiWindowFlags window_flags =
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;
        const bool show_player = ImGui::Begin("implayer", &player_window_open, window_flags);
        update_window_chrome(window, window_chrome);

        if (show_player) {
            if (status.state == imvideo::State::Error) {
                ImGui::TextWrapped("%s", status.error.c_str());
            } else if (status.state == imvideo::State::Opening) {
                ImGui::TextUnformatted("Opening video...");
            } else {
                draw_controls(player, status, seeking, seek_position);
                if (status.frame && !texture.update(status.frame)) {
                    ImGui::TextUnformatted("Video texture upload failed");
                } else if (texture) {
                    const ImVec2 available = ImGui::GetContentRegionAvail();
                    const float aspect = texture.aspect_ratio();
                    const float width = std::min(available.x, available.y * aspect);
                    const float height = width / aspect;
                    if (width > 0 && height > 0) {
                        const ImVec2 origin = ImGui::GetCursorScreenPos();
                        ImGui::SetCursorScreenPos(
                            {origin.x + (available.x - width) * 0.5F, origin.y + (available.y - height) * 0.5F});
                        ImGui::Image((ImTextureID)(std::uintptr_t)texture.id(), {width, height});
                    }
                }
            }
        }
        ImGui::End();
        if (!player_window_open) glfwSetWindowShouldClose(window, GLFW_TRUE);

        ImGui::Render();
        int width = 0, height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        glViewport(0, 0, width, height);
        glClearColor(0.08F, 0.08F, 0.1F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    player.close();
    texture.reset();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
