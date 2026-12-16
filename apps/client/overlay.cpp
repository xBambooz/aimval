#include "overlay.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/latency/latency.hpp"
#include "av/render/d3d11_renderer.hpp"

#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <nlohmann/json.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <stdexcept>

namespace aimval {

Overlay::Overlay(const av::D3D11Renderer& renderer, const std::filesystem::path& root,
                 unsigned history_size)
    : history_(history_size)
{
    IMGUI_CHECKVERSION();
    auto* previous = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
    ImGui::StyleColorsDark();
    io.Fonts->AddFontDefault();
    if (const auto* windows = std::getenv("WINDIR")) {
        // PlayerFacingPerfTextStyle uses DINNext_Font (Bahnschrift is the Windows DIN equivalent).
        const auto bahn = std::filesystem::path(windows) / "Fonts/bahnschrift.ttf";
        const auto arial = std::filesystem::path(windows) / "Fonts/arialbd.ttf";
        const auto& font = std::filesystem::exists(bahn) ? bahn : arial;
        if (std::filesystem::exists(font)) {
            fps_font_ = io.Fonts->AddFontFromFileTTF(font.string().c_str(), 28.f);
        }
    }
    if (!ImGui_ImplDX11_Init(renderer.device(), renderer.context())) {
        ImGui::DestroyContext();
        ImGui::SetCurrentContext(previous);
        throw std::runtime_error("Cannot initialize the D3D11 overlay");
    }
    ImGui::SetCurrentContext(previous);
    load_damage_indicator(renderer, root);
}

void Overlay::load_damage_indicator(const av::D3D11Renderer& renderer,
                                    const std::filesystem::path& root)
{
    auto* device = renderer.device();
    // TX_HUD_DmgIndicator2 from DirectionalIndicator_UpdateOwnerLocation, packed like the
    // other VALORANT HUD art under assets-local/ui/hud.
    const auto file = av::FileLayers::upward(root).resolve("ui/hud/damage_indicator.png");
    if (!file) return;
    const auto bytes = av::assets::read_asset_bytes(*file);
    const auto decoded = av::assets::decode_image(bytes, file->filename().string(),
                                                  av::assets::ImageUsage::color);
    if (decoded.mips.empty()) return;
    const auto& mip = decoded.mips.front();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = mip.width;
    desc.Height = mip.height;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA init{mip.bytes.data(), mip.width * 4, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, &init, &texture))) return;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &view))) return;
    damage_indicator_ = view.Detach();
}

Overlay::~Overlay()
{
    if (damage_indicator_) {
        damage_indicator_->Release();
        damage_indicator_ = nullptr;
    }
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(context_);
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous);
}

void Overlay::draw(const av::D3D11Renderer& renderer, const av::Latency& latency,
                   double frame_ms, std::int64_t dx, std::int64_t dy,
                   const OverlayNetworkStats& network,
                   std::optional<DamageIndicator> damage_indicator,
                   int frame_meter, bool minimap, const nlohmann::json* pass_timings)
{
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(context_);
    if (next_ == 0) {
        pc_ms_ = latency.stats().pc_ms;
    }
    // port: app/frame-meter.js:32-58 @91eb5be. Switching the mode starts a fresh
    // sample window, as setEnabled and setMode do upstream. Off records nothing.
    if (frame_meter != frame_meter_mode_) {
        frame_meter_mode_ = frame_meter;
        metrics_.reset();
        metrics_clock_ms_ = 0;
    }
    minimap_ = minimap;
    const bool count_frames = frame_meter_mode_ != 0;
    if (count_frames && std::isfinite(frame_ms) && frame_ms > 0) {
        metrics_clock_ms_ += frame_ms;
        metrics_.frame(metrics_clock_ms_);
    }
    const auto meter = count_frames ? metrics_.snapshot(metrics_clock_ms_) : std::nullopt;
    history_[next_] = static_cast<float>(frame_ms);
    next_ = (next_ + 1) % static_cast<unsigned>(history_.size());
    count_ = std::min(count_ + 1, static_cast<unsigned>(history_.size()));

    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(renderer.width()),
                            static_cast<float>(renderer.height()));
    if (frame_ms > 0) {
        io.DeltaTime = static_cast<float>(frame_ms / 1000.0);
    }
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    const float scale = renderer.height() / 1080.f;
    // PlayerFacingPerfTextStyle: DINNext 10 pt (~13.33 px at 1080p), #E9E9E9 label, #86EFFF value,
    // and translucent #33FFFFFF backing (over a subtle dark tint for bright-sky contrast).
    const float stat = scale * (10.f * 4.f / 3.f) / 24.f;
    const float size = 24.f * stat;
    auto* font = fps_font_ ? fps_font_ : ImGui::GetFont();
    auto* draw = ImGui::GetForegroundDrawList();
    if (damage_indicator && damage_indicator_ && damage_indicator->age < .75f) {
        // DirectionalIndicator_UpdateOwnerLocation: TX_HUD_DmgIndicator2 at 190x48, Color
        // #FF3A3A, 0.15 s Intro (1.57 to 286 px, scale 0.8 to 1, alpha 0.2 to 1 in 0.083 s)
        // and a 0.25 s Outro fade ending at 0.75 s.
        const float t = std::max(0.f, damage_indicator->age);
        const auto ease = [](float v) { v = std::clamp(v, 0.f, 1.f); return v * v * (3.f - 2.f * v); };
        const float intro = ease(t / .15f);
        const float appear = ease(t / .0833333f);
        const float scale_anim = .8f + .2f * intro;
        const float offset = (1.5708f + (286.f - 1.5708f) * intro) * scale;
        float alpha = .2f + .8f * appear;
        if (t > .5f) alpha *= 1.f - ease((t - .5f) / .25f);
        const float rotation = -damage_indicator->angle;
        const float cs = std::cos(rotation), sn = std::sin(rotation);
        const ImVec2 center{io.DisplaySize.x * .5f, io.DisplaySize.y * .5f};
        const float hw = 95.f * scale * scale_anim;
        const float hh = 24.f * scale * scale_anim;
        const auto corner = [&](float x, float y) {
            return ImVec2(center.x + x * cs - y * sn, center.y + x * sn + y * cs);
        };
        const ImVec2 p1 = corner(-hw, -offset - hh);
        const ImVec2 p2 = corner(hw, -offset - hh);
        const ImVec2 p3 = corner(hw, -offset + hh);
        const ImVec2 p4 = corner(-hw, -offset + hh);
        const ImTextureID tex =
            static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(damage_indicator_));
        draw->AddImageQuad(tex, p1, p2, p3, p4, ImVec2(0.f, 0.f), ImVec2(1.f, 0.f),
                           ImVec2(1.f, 1.f), ImVec2(0.f, 1.f),
                           IM_COL32(255, 58, 58, static_cast<int>(255.f * std::clamp(alpha, 0.f, 1.f))));
    }
    const auto text = [&](ImVec2 at, ImU32 color, const char* value) {
        draw->AddText(font, size, {at.x + stat, at.y + stat}, IM_COL32(0, 0, 0, 180), value);
        draw->AddText(font, size, at, color, value);
    };
    const auto measure = [&](const char* label, const std::string& number) {
        const float label_width = font->CalcTextSizeA(size, FLT_MAX, 0, label).x;
        const float total_width = label_width +
            font->CalcTextSizeA(size, FLT_MAX, 0, number.c_str()).x;
        return std::pair{label_width, total_width};
    };
    // port: app/frame-meter.js:47 @91eb5be. The counter shows completed game
    // renders: one second for FPS and frame time, five seconds for the 1% low
    // and the worst frame. It reads "--" until a second of frames exists.
    const std::string fps_text = meter
        ? std::format("{}", static_cast<long long>(std::llround(meter->fps))) : "--";
    const std::string rtt_text = network.rtt_ms ? std::format("{:.0f} ms", *network.rtt_ms) : "--";
    const std::string loss_text = network.packet_loss_percent
        ? std::format("{:.0f}%", *network.packet_loss_percent) : "--";
    const auto fps_w = measure("Client FPS: ", fps_text);
    const auto rtt_w = network.show_rtt ? measure("Network RTT: ", rtt_text) : std::pair{0.f, 0.f};
    const auto loss_w = network.show_packet_loss ? measure("Packet loss: ", loss_text)
                                                 : std::pair{0.f, 0.f};
    const auto room_w = !network.room_code.empty()
        ? measure("Room: ", network.room_code) : std::pair{0.f, 0.f};
    const bool compact = frame_meter_mode_ == 1;
    const auto row = overlay_row_layout(
        {fps_w.second, rtt_w.second, loss_w.second},
        network.show_rtt, network.show_packet_loss, room_w.second, io.DisplaySize.x, stat,
        compact);
    const auto draw_box = [&](const OverlayBox& box, float label_width,
                              const char* label, const std::string& number) {
        draw->AddRectFilled({box.x0, box.y0}, {box.x1, box.y1}, IM_COL32(15, 18, 22, 72));
        draw->AddRectFilled({box.x0, box.y0}, {box.x1, box.y1}, IM_COL32(255, 255, 255, 42));
        const ImVec2 pos(box.x0 + 4.f * stat, box.y0 + 3.f * stat);
        text(pos, IM_COL32(233, 233, 233, 255), label);
        text({pos.x + label_width, pos.y}, IM_COL32(134, 239, 255, 255), number.c_str());
    };
    if (compact) draw_box(row.fps, fps_w.first, "Client FPS: ", fps_text);
    if (row.rtt) draw_box(*row.rtt, rtt_w.first, "Network RTT: ", rtt_text);
    if (row.loss) draw_box(*row.loss, loss_w.first, "Packet loss: ", loss_text);
    if (row.room) draw_box(*row.room, room_w.first, "Room: ", network.room_code);
    if (frame_meter_mode_ == 2) {
        // port: app/frame-meter.js:9-17 and 49-50 @91eb5be. Details sit under the
        // minimap (its box plus 64 px) and fall back to 16, 64 without one.
        ImFont* small_font = io.Fonts->Fonts.empty() ? font : io.Fonts->Fonts[0];
        const float small_size = 13.f * stat;
        const std::string timing = !meter
            ? std::string{"Measuring"}
            : meter->low_ready
                ? std::format("{:.2f} ms | 1% low {}", meter->frame_ms,
                              static_cast<long long>(std::llround(meter->one_percent_low)))
                : std::format("{:.2f} ms | 1% low measuring", meter->frame_ms);
        const std::string worst = meter && meter->ready
            ? std::format("Worst {:.2f} ms | last 5 s", meter->worst_ms) : std::string{};
        const std::string headline = std::format("{} FPS", fps_text);
        const float headline_w = font->CalcTextSizeA(size, FLT_MAX, 0, headline.c_str()).x;
        const float timing_w = small_font->CalcTextSizeA(small_size, FLT_MAX, 0, timing.c_str()).x;
        const float worst_w = worst.empty() ? 0.f
            : small_font->CalcTextSizeA(small_size, FLT_MAX, 0, worst.c_str()).x;
        const float pad = 8.f * stat;
        const float line = small_size * 1.35f;
        const float headline_h = size * 1.2f;
        const float x = (minimap_ ? 12.f : 16.f) * scale;
        const float y = (minimap_ ? 384.f : 64.f) * scale;
        const float width = std::max({headline_w, timing_w, worst_w}) + pad * 2.f;
        const float height = pad * 2.f + headline_h + line +
            (worst.empty() ? 0.f : line);
        draw->AddRectFilled({x, y}, {x + width, y + height}, IM_COL32(7, 21, 29, 232));
        draw->AddRect({x, y}, {x + width, y + height}, IM_COL32(50, 96, 107, 255));
        const ImU32 meter_text = IM_COL32(197, 231, 237, 255);
        draw->AddText(font, size, {x + pad, y + pad}, meter_text, headline.c_str());
        draw->AddText(small_font, small_size, {x + pad, y + pad + headline_h}, meter_text,
                      timing.c_str());
        if (!worst.empty()) {
            draw->AddText(small_font, small_size, {x + pad, y + pad + headline_h + line},
                          meter_text, worst.c_str());
        }
    }
    if (pass_timings && pass_timings->is_object()) {
        ImGui::SetNextWindowPos(ImVec2(8.f * scale, 420.f * scale));
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav;
        ImGui::Begin("Pass timings", nullptr, flags);
        ImGui::TextUnformatted("Pass                     p50 ms   p99 ms");
        for (const auto& [name, timing] : pass_timings->items()) {
            if (timing.contains("p50_ms")) {
                ImGui::Text("%-24s %7.3f  %7.3f", name.c_str(),
                            timing.at("p50_ms").get<double>(), timing.at("p99_ms").get<double>());
            }
        }
        ImGui::End();
    }
#ifdef AV_DEV_OVERLAY
    ImGui::SetNextWindowPos(ImVec2(304.f * scale, 40.f * scale));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav;
    ImGui::Begin("Performance", nullptr, flags);
    ImGui::Text("%.0f FPS", frame_ms > 0 ? 1000.0 / frame_ms : 0.0);
    ImGui::Text("Frame time %.2f ms", frame_ms);
    const int offset = count_ == history_.size() ? static_cast<int>(next_) : 0;
    ImGui::PlotLines("##frameTime", history_.data(), static_cast<int>(count_), offset,
                     nullptr, 0, FLT_MAX, ImVec2(220, 45));
    if (pc_ms_ > 0) {
        ImGui::Text("Reflex PC latency %.2f ms", pc_ms_);
    } else {
        ImGui::TextUnformatted("Reflex PC latency unavailable");
    }
    ImGui::Text("Mouse counts %lld / %lld", static_cast<long long>(dx), static_cast<long long>(dy));
    ImGui::End();
#endif
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(previous);
}

}
