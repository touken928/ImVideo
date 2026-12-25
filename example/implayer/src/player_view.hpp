#pragma once

#include <imvideo.hpp>

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

class PlayerView {
public:
    PlayerView(SDL_Renderer *renderer, std::string_view uri) : renderer_(renderer) {
        constexpr SDL_AudioSpec spec{SDL_AUDIO_F32, 2, 48000};
        audio_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_callback, &player_);
        if (audio_) {
            player_.set_sample_rate(spec.freq);
            SDL_ResumeAudioStreamDevice(audio_);
        }
        player_.open_async(uri);
        player_.play();
    }

    ~PlayerView() {
        if (audio_) SDL_DestroyAudioStream(audio_);
        player_.close();
        SDL_DestroyTexture(texture_);
    }

    PlayerView(const PlayerView &) = delete;
    PlayerView &operator=(const PlayerView &) = delete;

    void draw() {
        const auto status = player_.snapshot();
        upload_frame(status.frame);

        const ImGuiViewport *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        constexpr ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("##implayer", nullptr, flags)) {
            if (status.state == imvideo::State::Error) {
                ImGui::TextWrapped("%s", status.error.c_str());
            } else if (status.state == imvideo::State::Opening) {
                ImGui::TextUnformatted("Opening video...");
            } else {
                draw_controls(status);
                draw_video();
            }
        }
        ImGui::End();
    }

private:
    static void SDLCALL audio_callback(void *userdata, SDL_AudioStream *stream, int additional_amount, int) {
        auto *player = static_cast<imvideo::Player *>(userdata);
        constexpr int frame_bytes = 2 * static_cast<int>(sizeof(float));
        int remaining = (additional_amount + frame_bytes - 1) / frame_bytes;
        float buffer[1024 * 2];
        while (remaining > 0) {
            const int frames = std::min(remaining, 1024);
            player->read_audio(buffer, static_cast<std::size_t>(frames));
            SDL_PutAudioStreamData(stream, buffer, frames * frame_bytes);
            remaining -= frames;
        }
    }

    void upload_frame(const imvideo::Frame &frame) {
        if (!frame || frame == last_frame_) return;
        if (frame.width() != tex_width_ || frame.height() != tex_height_) {
            SDL_DestroyTexture(texture_);
            tex_width_ = frame.width();
            tex_height_ = frame.height();
            texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, tex_width_,
                                         tex_height_);
        }
        if (texture_) SDL_UpdateTexture(texture_, nullptr, frame.data(), frame.stride());
        last_frame_ = frame;
    }

    void draw_controls(const imvideo::Snapshot &status) {
        const bool playing = status.state == imvideo::State::Playing;
        if (ImGui::Button(playing ? "Pause" : "Play", {54.0F, 0.0F})) playing ? player_.pause() : player_.play();

        ImGui::SameLine();
        static constexpr double rates[] = {0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};
        static constexpr const char *labels[] = {"0.25x", "0.5x", "1.0x", "1.5x", "2.0x", "3.0x", "4.0x"};
        int selected = 0;
        for (int i = 1; i < IM_ARRAYSIZE(rates); ++i)
            if (std::abs(rates[i] - status.speed) < std::abs(rates[selected] - status.speed)) selected = i;
        ImGui::BeginDisabled(!status.seekable);
        ImGui::SetNextItemWidth(64.0F);
        if (ImGui::Combo("##speed", &selected, labels, IM_ARRAYSIZE(labels))) player_.set_speed(rates[selected]);
        ImGui::EndDisabled();

        ImGui::SameLine();
        float volume = status.volume * 100.0F;
        ImGui::SetNextItemWidth(96.0F);
        if (ImGui::SliderFloat("##volume", &volume, 0.0F, 100.0F, "Vol %.0f%%")) player_.set_volume(volume / 100.0F);

        if (status.seekable && status.duration) {
            ImGui::SameLine();
            const float duration = static_cast<float>(*status.duration);
            if (!seeking_) seek_position_ = static_cast<float>(status.position);
            char fmt[48]{};
            std::snprintf(fmt, sizeof(fmt), "%%.1f / %.1f s", duration);
            ImGui::SetNextItemWidth(-1.0F);
            const bool edited = ImGui::SliderFloat("##position", &seek_position_, 0.0F, duration, fmt);
            const bool active = ImGui::IsItemActive();
            if ((seeking_ && !active) || (edited && !active)) player_.seek(seek_position_);
            seeking_ = active;
        }
    }

    void draw_video() const {
        if (!texture_ || tex_height_ <= 0) return;
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float aspect = static_cast<float>(tex_width_) / static_cast<float>(tex_height_);
        const float w = std::min(avail.x, avail.y * aspect);
        const float h = w / aspect;
        if (w <= 0 || h <= 0) return;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos({pos.x + (avail.x - w) * 0.5F, pos.y + (avail.y - h) * 0.5F});
        ImGui::Image((ImTextureID)texture_, {w, h});
    }

    SDL_Renderer *renderer_ = nullptr;
    SDL_AudioStream *audio_ = nullptr;
    SDL_Texture *texture_ = nullptr;
    int tex_width_ = 0;
    int tex_height_ = 0;
    imvideo::Player player_;
    imvideo::Frame last_frame_;
    bool seeking_ = false;
    float seek_position_ = 0.0F;
};
