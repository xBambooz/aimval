#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ingame_hud.hpp"
#include "minimap_math.hpp"
#include "weapon_wheel_layout.hpp"
#include "../../game/screens/equipment_icons.hpp"
#include "../installer_common/theme.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/json.hpp"

#include <d3dcompiler.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace aimval {

// port: app/site/local/wave-hud.mjs:30-44 @91eb5be
WaveHudText wave_hud_text(const av::sim::DrillWaves& w)
{
    using Phase = av::sim::DrillWaves::Phase;
    if (w.phase == Phase::done) return {"All waves", "Cleared", {}};
    const auto wave = std::format("{}/{}", w.wave, w.waves);
    if (w.phase == Phase::gap) {
        const auto suffix = w.next > 0 ? std::format(" in {:.1f} s", w.next) : std::string{};
        if (w.group > 1) return {"Next group" + suffix,
            std::format("{}/{}", w.group, w.groups), "Wave " + wave};
        return {std::string(w.first ? "First wave" : "Next wave") + suffix, wave,
            w.plays > 1 ? std::format("Play {}/{}", w.play, w.plays) : std::string{}};
    }
    std::string sub;
    const auto add = [&](std::string text) { if (!sub.empty()) sub += "   "; sub += text; };
    if (w.groups > 1) add(std::format("Group {}/{}", w.group, w.groups));
    if (w.plays > 1) add(std::format("Play {}/{}", w.play, w.plays));
    if (w.round > 1) add(std::format("Round {}", w.round));
    return {"Wave", wave, sub};
}

namespace {

using Microsoft::WRL::ComPtr;
namespace theme = av::installer::theme;

constexpr ImU32 hud_color(COLORREF color, int alpha = 255)
{
    return color | static_cast<ImU32>(alpha) << 24;
}

void draw_shot_error(ImDrawList& draw, ImFont* font, const IngameHudData& data,
                     float width, float scale)
{
    if (data.shot_graph_mode == ShotGraphMode::off) return;
    // app/shooting-error.js:21-26,66-116 and app/theme-esports.css:554-563 at 91eb5be.
    const auto& graph = data.shot_errors;
    const bool numbers = data.shot_graph_mode == ShotGraphMode::numbers;
    constexpr float axis = 30, plot_width = 91, plot_height = 34;
    const float x = width - (16 + axis + plot_width + (numbers ? 40 : 2)) * scale;
    const auto point = [&](float dx, float dy) {
        return ImVec2{x + dx * scale, (120 + dy) * scale};
    };
    const auto label = [&](float dx, float dy, float size, ImU32 color,
                           const std::string& text, bool right = false) {
        auto at = point(dx, dy);
        if (right) at.x -= font->CalcTextSizeA(size * scale, FLT_MAX, 0, text.c_str()).x;
        draw.AddText(font, size * scale, {at.x + scale, at.y + scale},
                     hud_color(theme::background, 204), text.c_str());
        draw.AddText(font, size * scale, at, color, text.c_str());
    };
    constexpr float top = 15, bottom = top + plot_height;
    const auto firing = hud_color(theme::amber);
    const auto movement = hud_color(theme::platinum);
    draw.AddRectFilled(point(axis, top), point(axis + plot_width, bottom),
                       hud_color(theme::background, 160));
    draw.AddRect(point(axis, top), point(axis + plot_width, bottom),
                 hud_color(theme::amber, 192), 0, 0, scale);
    draw.AddLine(point(axis, top + plot_height / 2), point(axis + plot_width, top + plot_height / 2),
                 hud_color(theme::text, 32), scale);
    label(0, 0, 11, hud_color(theme::text), "Shooting error");
    const double limit = graph.scale();
    const int digits = limit < 1 ? 2 : 1;
    label(axis - 3, top, 9, hud_color(theme::muted), std::format("{:.{}f}\xc2\xb0", limit, digits), true);
    label(axis - 3, top + plot_height / 2 - 5, 9, hud_color(theme::muted),
          std::format("{:.{}f}\xc2\xb0", limit / 2, digits), true);
    const auto bar = [&](double degrees) {
        return degrees > 0 ? std::max(1.f, std::round(float(degrees / limit) * (plot_height - 2))) : 0.f;
    };
    for (std::size_t i = 0; i < graph.count; ++i) {
        const auto& shot = graph.at(i);
        const float left = axis + 1 + float(ShotErrorGraph::capacity - graph.count + i) * 3;
        const float fire = bar(shot.firing);
        const float move = shot.movement > .01 ? std::min(plot_height - 2 - fire, bar(shot.movement)) : 0;
        constexpr float base = bottom - 1;
        draw.AddRectFilled(point(left, base - fire), point(left + 2, base), firing);
        draw.AddRectFilled(point(left, base - fire - move), point(left + 2, base - fire), movement);
    }
    if (numbers) {
        const auto* shot = graph.count ? &graph.at(graph.count - 1) : nullptr;
        label(axis + plot_width + 4, top + 3, 10, movement,
              shot ? std::format("{:.2f}\xc2\xb0", shot->movement) : "-");
        label(axis + plot_width + 4, top + 18, 10, firing,
              shot ? std::format("{:.2f}\xc2\xb0", shot->firing) : "-");
    }
}

void draw_movement_hud(ImDrawList& draw, ImFont* font, const IngameHudData& data,
                       float width, float height, float scale)
{
    if (data.movement_hud == MovementHudMode::off) return;
    const auto& feedback = data.movement_feedback;
    const float x = width - 180 * scale, y = 200 * scale;
    const auto text = [&](float dx, float dy, ImU32 color, const std::string& value) {
        draw.AddText(font, 12 * scale, {x + dx * scale, y + dy * scale}, color, value.c_str());
    };
    draw.AddRectFilled({x, y}, {x + 164 * scale, y + 72 * scale}, hud_color(theme::background, 190));
    constexpr const char* labels[]{"W", "A", "S", "D", "Walk", "Crouch", "Jump", "Fire", "ADS"};
    constexpr float positions[][2]{{24, 4}, {4, 20}, {24, 20}, {44, 20}, {70, 4},
                                    {110, 4}, {70, 20}, {110, 20}, {140, 20}};
    for (int i = 0; i < 9; ++i)
        text(positions[i][0], positions[i][1], hud_color(data.movement_keys[i] ? theme::amber : theme::muted), labels[i]);
    text(4, 39, hud_color(theme::text), std::format("Clean {} / {}   Deadzone {}",
         feedback.clean_shots, feedback.shots, feedback.deadzone_shots));
    text(4, 54, hud_color(theme::muted), feedback.strafes.count
         ? std::format("Strafe {:.0f} ms", feedback.last_strafe_seconds * 1000) : "Strafe -");
    if (data.movement_hud == MovementHudMode::pacer) {
        const float half = 60 * scale, cy = height * .5f + 72 * scale, cx = width * .5f;
        const float phase = std::fmod(static_cast<float>(ImGui::GetTime()), 1.28f) / .64f;
        const float offset = (phase <= 1 ? phase : 2 - phase) * 2 - 1;
        draw.AddLine({cx - half, cy}, {cx + half, cy}, hud_color(theme::muted), scale);
        draw.AddLine({cx - half * .12f, cy}, {cx + half * .12f, cy}, hud_color(theme::amber), 3 * scale);
        draw.AddCircleFilled({cx + offset * half, cy}, 3 * scale, hud_color(theme::text));
    }
}

void draw_angle_aids(ImDrawList& draw, const IngameHudData& data, ImVec2 center, float scale)
{
    // app/angle-aids.js:13-28,41-67 at 91eb5be.
    if (data.guide_ndc) {
        const auto& ndc = *data.guide_ndc;
        const ImVec2 target{center.x * (1.f + ndc[0]), center.y * (1.f - ndc[1])};
        draw.AddLine(center, target, hud_color(theme::background, 64), 4 * scale);
        draw.AddLine(center, target, hud_color(theme::accent, int(data.guide_alpha * 255)), 2 * scale);
    }
    if (data.order_total) {
        const float start = center.x - (data.order_total - 1) * 5.5f * scale;
        for (unsigned i = 0; i < data.order_total; ++i) {
            const ImVec2 point{start + float(i) * 11 * scale, center.y + 29 * scale};
            draw.AddCircleFilled(point, 3 * scale, i < data.order_done
                ? hud_color(theme::text, 217) : hud_color(theme::background, 64));
            if (i >= data.order_done)
                draw.AddCircle(point, 3 * scale, hud_color(theme::text, 179), 0, scale);
        }
    }
    if (data.height_tick) {
        const auto tick = *data.height_tick;
        const float y = center.y + tick.offset * scale;
        draw.AddRectFilled({center.x + 16 * scale, center.y - scale},
                           {center.x + 19 * scale, center.y + scale}, hud_color(theme::text, 115));
        draw.AddRectFilled({center.x + 19 * scale, y - 2 * scale},
                           {center.x + 29 * scale, y + 2 * scale}, hud_color(theme::background, 153));
        draw.AddRectFilled({center.x + 20 * scale, y - scale}, {center.x + 28 * scale, y + scale},
                           hud_color(tick.level ? theme::green : theme::amber));
    }
}

void draw_centered_text(ImDrawList* dl, ImFont* font, float size, ImVec2 center,
                        ImU32 color, const char* text);

// Kill Contract countdown and the Counter Raze hold dot, ported from
// iso-duel-hud.mjs and hold-dot-display.mjs.
void draw_special(ImDrawList& draw, ImFont* clock_font, ImFont* label_font,
                  const IngameHudData& data, ImVec2 center, float scale)
{
    if (!data.special) return;
    const auto& s = *data.special;
    if (s.isoDuel) {
        const bool pre = s.isoSeconds < s.isoDropAt;
        const double secs = pre ? s.isoDropAt - s.isoSeconds
                                : std::max(0.0, s.isoTimeout - s.isoSeconds);
        draw_centered_text(&draw, label_font, 12.f * scale, {center.x, 104.f * scale},
                           hud_color(theme::muted, 235), pre ? "Covers drop" : "Duel");
        const auto clock = std::format("{:.1f}", secs);
        draw_centered_text(&draw, clock_font, 34.f * scale, {center.x, 128.f * scale},
                           hud_color(theme::text), clock.c_str());
    }
    // hold-dot-display.mjs: a world dot whose edge is the allowed angle, red
    // while holding and green once the run starts.
    if (s.razeIntercept && s.holdDotState != 0 && data.hold_radius > 0.f) {
        const ImVec2 at{center.x + data.hold_offset[0] * center.y,
                        center.y - data.hold_offset[1] * center.y};
        const float radius = data.hold_radius * center.y;
        const ImU32 fill = s.holdDotState == 2 ? IM_COL32(57, 255, 136, 217)
                                               : IM_COL32(255, 59, 48, 217);
        draw.AddCircleFilled(at, radius, fill, 64);
    }
}

constexpr char sprite_shader[] = R"(    cbuffer Sprite : register(b0) {
        float4 rect;
        float4 tint;
        float4 xform; // x = cos(angle), y = sin(angle), z = flip_x (-1 or +1)
    };
    Texture2D tex : register(t0);
    SamplerState samp : register(s0);
    struct Vertex { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
    Vertex vs(uint id : SV_VERTEXID) {
        const float2 corner[4] = {
            float2(-1,  1),
            float2( 1,  1),
            float2(-1, -1),
            float2( 1, -1)
        };
        const float2 uv[4] = {
            float2(0, 0),
            float2(1, 0),
            float2(0, 1),
            float2(1, 1)
        };
        const float2 local = corner[id] * rect.zw;
        const float2 rotated = float2(
            local.x * xform.x - local.y * xform.y,
            local.x * xform.y + local.y * xform.x
        );
        Vertex output;
        output.position = float4(rect.xy + rotated, 0, 1);
        output.uv = float2(xform.z < 0.0 ? (1.0 - uv[id].x) : uv[id].x, uv[id].y);
        return output;
    }
    float4 ps(Vertex vertex) : SV_TARGET {
        return tex.Sample(samp, vertex.uv) * tint;
    }
)";

constexpr char minimap_shader[] = R"(
    cbuffer Minimap : register(b0) {
        float4 rect;      // xy center NDC, zw half-size NDC
        float4 player_uv; // xy player uv, zw cos/sin of map rotation
        float4 scale_uv;  // x UV radius, yz facing, w cone radius
        float4 mode;      // x fixed layout, yz cone origin (local), w cones on
    };
    Texture2D map_tex : register(t0);
    SamplerState map_samp : register(s0);
    struct Vertex { float4 position : SV_POSITION; float2 local : TEXCOORD0; };
    Vertex vs(uint id : SV_VERTEXID) {
        const float2 corner[4] = {
            float2(-1,  1),
            float2( 1,  1),
            float2(-1, -1),
            float2( 1, -1)
        };
        Vertex output;
        output.position = float4(rect.xy + corner[id] * rect.zw, 0, 1);
        output.local = float2(corner[id].x, -corner[id].y); // +y down, -y up
        return output;
    }
    float4 ps(Vertex vertex) : SV_TARGET {
        const float r = length(vertex.local);
        // Fixed layout (player not centered) shows the whole map square, like openVaim.
        const bool fixed_layout = mode.x > 0.5;
        if (!fixed_layout && r > 1.0) discard;

        const float edge_aa = fixed_layout ? 1.0 : smoothstep(1.0, 0.985, r);
        // Invert the canvas rotation into the unrotated map image UV.
        const float cos_y = player_uv.z;
        const float sin_y = player_uv.w;
        const float wx = vertex.local.x * cos_y + vertex.local.y * sin_y;
        const float wz = -vertex.local.x * sin_y + vertex.local.y * cos_y;
        const float2 uv = player_uv.xy + float2(wx, wz) * scale_uv.x;
        const float4 map_col = map_tex.Sample(map_samp, uv);

        // openVaim canvas: brightness(1.3), globalAlpha .9, image bounds 0..1. No dark fill:
        // where the map is transparent the world behind shows.
        const float inside = all(uv >= 0) && all(uv <= 1) ? 1.0 : 0.0;
        float4 out_col = float4(saturate(map_col.rgb * 1.3), map_col.a * .9 * inside);
        // VALORANT vision cone: bright light-gray/white fan masked strictly to opaque map floor
        // and raymarched in minimap UV space so it stops at walls instead of bleeding through them.
        const float map_mask = saturate(map_col.a * inside);
        const float2 from_player = vertex.local - mode.yz;
        const float forward = dot(from_player, scale_uv.yz);
        const float side = from_player.x * scale_uv.z - from_player.y * scale_uv.y;
        const float dist = length(from_player);
        if (mode.w > 0.5 && map_mask > 0.05 && dist < scale_uv.w && forward > 0.0 &&
            abs(side) < forward * 0.55) {
            const float2 pl = mode.yz;
            const float pwx = pl.x * cos_y + pl.y * sin_y;
            const float pwz = -pl.x * sin_y + pl.y * cos_y;
            const float2 p_uv = player_uv.xy + float2(pwx, pwz) * scale_uv.x;
            float visible = 1.0;
            [unroll]
            for (int i = 1; i <= 24; ++i) {
                const float t = (float)i / 25.0;
                const float2 step_uv = lerp(p_uv, uv, t);
                const float step_a = map_tex.SampleLevel(map_samp, step_uv, 0).a;
                if (step_a < 0.35) {
                    visible = 0.0;
                    break;
                }
            }
            if (visible > 0.5) {
                const float edge_soft = smoothstep(scale_uv.w, scale_uv.w * 0.88, dist);
                const float cone_a = 0.42 * edge_soft * smoothstep(0.05, 0.35, map_mask);
                out_col.rgb = lerp(out_col.rgb, float3(0.94, 0.96, 0.98), cone_a);
            }
        }
        out_col.a *= edge_aa;
        return out_col;
    }
)";

void require(HRESULT result, const char* op)
{
    if (FAILED(result)) {
        throw std::runtime_error(op);
    }
}

ComPtr<ID3DBlob> compile(const char* source, std::size_t size, const char* entry,
                         const char* profile, const char* label)
{
    ComPtr<ID3DBlob> code;
    require(D3DCompile(source, size, label, nullptr, nullptr, entry, profile,
                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr),
            label);
    return code;
}

std::filesystem::path find_map_pack(const std::filesystem::path& root, std::string_view map_id)
{
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        std::error_code ec;
        const auto p1 = av::pack_root(dir) / "maps" / (std::string(map_id) + ".pack");
        if (std::filesystem::is_regular_file(p1, ec)) {
            return p1;
        }
        const auto p2 = dir / "content" / "maps" / (std::string(map_id) + ".pack");
        if (std::filesystem::is_regular_file(p2, ec)) {
            return p2;
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    return {};
}

// All chat at the left edge, above the HUD's bottom row. Lines fade out when chat is closed.
void draw_chat(ImDrawList& dl, ImFont* font, const IngameHudData& data, float height, float scale)
{
    // Duel seat colors, matching the lobby chat names (player_screens.cpp color_hexes).
    static constexpr std::array<ImU32, 8> seat{
        IM_COL32(0xB3, 0x5D, 0xFF, 255), IM_COL32(0x3D, 0xA4, 0xF6, 255),
        IM_COL32(0x2E, 0xC6, 0xD3, 255), IM_COL32(0x89, 0xCA, 0x63, 255),
        IM_COL32(0xDE, 0xCB, 0x37, 255), IM_COL32(0xEA, 0x8F, 0x5B, 255),
        IM_COL32(0xD7, 0x80, 0xDC, 255), IM_COL32(0xED, 0x49, 0x9D, 255)};
    // Measured at 10 fps from a live match clip: 0.1 s fade in, gone 4.5 s after arrival, 0.4 s fade out.
    constexpr float shown_seconds = 4.5f, fade_in_seconds = .1f, fade_seconds = .4f;
    constexpr std::size_t max_rows = 8;
    if (data.chat.empty() && !data.chat_open) return;
    const float size = 15.f * scale, row = 24.f * scale, pad = 8.f * scale;
    const float left = 24.f * scale, width = 440.f * scale;
    // Bottom left, beside the health readout.
    const float input_top = height * .935f - row;
    const auto alpha_of = [&](const ChatHudLine& line) {
        if (data.chat_open) return 1.f;
        return std::clamp(std::min(line.age / fade_in_seconds, (shown_seconds - line.age) / fade_seconds),
                          0.f, 1.f);
    };
    const auto first = data.chat.size() > max_rows ? data.chat.size() - max_rows : std::size_t{0};
    if (data.chat_open) {
        const float top = input_top - row * static_cast<float>(max_rows) - pad;
        dl.AddRectFilled({left - pad, top}, {left + width, input_top + row + pad},
                         hud_color(theme::panel, 190));
        dl.AddRectFilled({left - pad, input_top}, {left + width, input_top + row + pad * .5f},
                         hud_color(theme::raised, 235));
        dl.AddRect({left - pad, input_top}, {left + width, input_top + row + pad * .5f},
                   hud_color(theme::border));
        const std::string prefix = "(All) ";
        const ImVec2 at{left, input_top + (row + pad * .5f - size) * .5f};
        dl.AddText(font, size, at, hud_color(theme::muted), prefix.c_str());
        const float prefix_w = font->CalcTextSizeA(size, FLT_MAX, 0.f, prefix.c_str()).x;
        const std::string typed = data.chat_input + "_";
        dl.AddText(font, size, {at.x + prefix_w, at.y}, hud_color(theme::text), typed.c_str());
    }
    // Closed chat keeps its newest line on the input row.
    float y = (data.chat_open ? input_top - pad * .5f : input_top + row) -
              row * static_cast<float>(data.chat.size() - first) + (row - size) * .5f;
    for (std::size_t i = first; i < data.chat.size(); ++i, y += row) {
        const auto& line = data.chat[i];
        const float a = alpha_of(line);
        if (a <= 0.f) continue;
        const int alpha = static_cast<int>(a * 255.f);
        const std::string name = "(All) " + line.name + ": ";
        const float name_w = font->CalcTextSizeA(size, FLT_MAX, 0.f, name.c_str()).x;
        // Fixed-width translucent bar per line so text reads over bright map areas.
        dl.AddRectFilled({left - pad, y - (row - size) * .5f}, {left + width, y + size + (row - size) * .5f},
                         IM_COL32(14, 17, 22, static_cast<int>(a * 140.f)));
        const ImU32 shadow = IM_COL32(0, 0, 0, static_cast<int>(a * 175.f));
        dl.AddText(font, size, {left + 1.f, y + 1.f}, shadow, name.c_str());
        dl.AddText(font, size, {left, y},
                   (seat[static_cast<std::size_t>(std::clamp(line.color, 0, 7))] & 0x00FFFFFFu) |
                       static_cast<ImU32>(alpha) << 24, name.c_str());
        dl.AddText(font, size, {left + name_w + 1.f, y + 1.f}, shadow, line.text.c_str());
        dl.AddText(font, size, {left + name_w, y}, hud_color(theme::text, alpha), line.text.c_str());
    }
}

ImU32 rgba_u32(float r, float g, float b, float a)
{
    return IM_COL32(
        static_cast<int>(std::clamp(r, 0.f, 1.f) * 255.f),
        static_cast<int>(std::clamp(g, 0.f, 1.f) * 255.f),
        static_cast<int>(std::clamp(b, 0.f, 1.f) * 255.f),
        static_cast<int>(std::clamp(a, 0.f, 1.f) * 255.f));
}

void draw_centered_text(ImDrawList* dl, ImFont* font, float size, ImVec2 center,
                        ImU32 color, const char* text)
{
    const ImVec2 dim = font->CalcTextSizeA(size, FLT_MAX, 0.f, text);
    const ImVec2 pos(center.x - dim.x * 0.5f, center.y - dim.y * 0.5f);
    dl->AddText(font, size, {pos.x + 1.f, pos.y + 1.f}, IM_COL32(0, 0, 0, 175), text);
    dl->AddText(font, size, pos, color, text);
}

void draw_right_text(ImDrawList* dl, ImFont* font, float size, ImVec2 right_center,
                     ImU32 color, const char* text)
{
    const ImVec2 dim = font->CalcTextSizeA(size, FLT_MAX, 0.f, text);
    const ImVec2 pos(right_center.x - dim.x, right_center.y - dim.y * 0.5f);
    dl->AddText(font, size, {pos.x + 1.f, pos.y + 1.f}, IM_COL32(0, 0, 0, 175), text);
    dl->AddText(font, size, pos, color, text);
}

std::string upper_ascii(std::string_view text)
{
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
    }
    return out;
}

} // namespace

IngameHud::IngameHud(ID3D11Device* device, const std::filesystem::path& root)
    : device_(device), root_(root), layers_(av::FileLayers::upward(root))
{
    const auto vs = compile(sprite_shader, sizeof(sprite_shader) - 1, "vs", "vs_5_0", "hud_sprite_vs");
    const auto ps = compile(sprite_shader, sizeof(sprite_shader) - 1, "ps", "ps_5_0", "hud_sprite_ps");
    const auto mvs = compile(minimap_shader, sizeof(minimap_shader) - 1, "vs", "vs_5_0", "hud_minimap_vs");
    const auto mps = compile(minimap_shader, sizeof(minimap_shader) - 1, "ps", "ps_5_0", "hud_minimap_ps");
    require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &sprite_vs_),
            "Create HUD sprite VS");
    require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &sprite_ps_),
            "Create HUD sprite PS");
    require(device->CreateVertexShader(mvs->GetBufferPointer(), mvs->GetBufferSize(), nullptr, &minimap_vs_),
            "Create HUD minimap VS");
    require(device->CreatePixelShader(mps->GetBufferPointer(), mps->GetBufferSize(), nullptr, &minimap_ps_),
            "Create HUD minimap PS");

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(SpriteConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    require(device->CreateBuffer(&cb, nullptr, &sprite_cb_), "Create HUD sprite CB");
    cb.ByteWidth = sizeof(MinimapConstants);
    require(device->CreateBuffer(&cb, nullptr, &minimap_cb_), "Create HUD minimap CB");

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    require(device->CreateBlendState(&blend, &blend_), "Create HUD blend");

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    require(device->CreateRasterizerState(&raster, &raster_), "Create HUD raster");

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&samp, &sampler_), "Create HUD sampler");

    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    samp.BorderColor[0] = samp.BorderColor[1] = samp.BorderColor[2] = samp.BorderColor[3] = 0.f;
    require(device->CreateSamplerState(&samp, &minimap_sampler_), "Create HUD minimap sampler");

    IMGUI_CHECKVERSION();
    auto* previous = ImGui::GetCurrentContext();
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
    ImGui::StyleColorsDark();
    io.Fonts->AddFontDefault();
    if (const auto* windows = std::getenv("WINDIR")) {
        const auto bahn = std::filesystem::path(windows) / "Fonts/bahnschrift.ttf";
        const auto arial = std::filesystem::path(windows) / "Fonts/arialbd.ttf";
        const auto font_path = std::filesystem::exists(bahn) ? bahn : arial;
        if (std::filesystem::exists(font_path)) {
            font_big_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), 48.f);
            font_med_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), 32.f);
            font_small_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), 18.f);
        }
    }
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Regular.ttf"))
        roster_regular_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 18.f);
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Medium.ttf"))
        roster_medium_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 18.f);
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    if (!ImGui_ImplDX11_Init(device_.Get(), ctx.Get())) {
        ImGui::DestroyContext(imgui_);
        ImGui::SetCurrentContext(previous);
        throw std::runtime_error("Cannot initialize HUD ImGui backend");
    }
    ImGui::SetCurrentContext(previous);

    load_sprites();
}

IngameHud::~IngameHud()
{
    if (!imgui_) {
        return;
    }
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(imgui_);
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext(imgui_);
    ImGui::SetCurrentContext(previous);
}

bool IngameHud::load_sprite(const std::filesystem::path& rel, Sprite& out)
{
    const auto file = layers_.resolve(rel);
    if (!file) {
        return false;
    }
    const auto bytes = av::assets::read_asset_bytes(*file);
    const auto decoded = av::assets::decode_image(bytes, file->filename().string(),
                                                  av::assets::ImageUsage::color);
    if (decoded.mips.empty()) {
        return false;
    }
    const auto& mip = decoded.mips.front();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = mip.width;
    desc.Height = mip.height;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA init{mip.bytes.data(), mip.width * 4, 0};
    ComPtr<ID3D11Texture2D> tex;
    require(device_->CreateTexture2D(&desc, &init, &tex), "Create HUD sprite texture");
    require(device_->CreateShaderResourceView(tex.Get(), nullptr, &out.view), "Create HUD sprite SRV");
    out.width = mip.width;
    out.height = mip.height;
    return true;
}

void IngameHud::load_sprites()
{
    (void)load_sprite("ui/hud/ammo_icon.png", ammo_icon_);
    (void)load_sprite("ui/hud/minimap_player.png", player_arrow_);
    (void)load_sprite("ui/hud/minimap_character_container.png", minimap_char_container_);
    (void)load_sprite("ui/hud/minimap_dead.png", minimap_dead_);
    (void)load_sprite("ui/hud/frames/bottom_outline.png", bottom_outline_);
    (void)load_sprite("ui/hud/frames/bottom_separator.png", bottom_separator_);
    (void)load_sprite("ui/hud/frames/charge_ornament.png", charge_ornament_);
    (void)load_sprite("ui/hud/frames/top_ornament.png", top_ornament_);
    (void)load_sprite("ui/hud/frames/top_endpoint.png", top_endpoint_);
    (void)load_sprite("ui/hud/frames/symbol_defenders.png", symbol_defenders_);
    (void)load_sprite("ui/hud/frames/symbol_attackers.png", symbol_attackers_);
    (void)load_sprite("ui/hud/frames/score_backing.png", score_backing_);
    (void)load_sprite("ui/hud/frames/timer_center.png", timer_center_);
    (void)load_sprite("ui/hud/frames/armor_shield_outline.png", armor_shield_outline_);
    (void)load_sprite("ui/hud/frames/armor_shield_fill.png", armor_shield_fill_);
    (void)load_sprite("ui/hud/frames/healthbar.png", healthbar_);
    (void)load_sprite("ui/hud/frames/armor_icon.png", armor_icon_);
    static constexpr std::array<const char*, 8> portrait_names{
        "jett", "neon", "chamber", "reyna", "kayo", "bot", "iso", "raze"};
    for (std::size_t i = 0; i < portrait_names.size(); ++i) {
        (void)load_sprite(
            std::format("ui/hud/portraits/{}.png", portrait_names[i]),
            portraits_[i]);
    }
    for (std::size_t i = 0; i < kayo_colors_.size(); ++i) {
        (void)load_sprite(std::format("ui/kayo_colors/kayo_{}.png", i), kayo_colors_[i]);
    }
    (void)load_sprite("ui/hud/frames/weapon_ornament.png", weapon_ornament_);
    (void)load_sprite("ui/hud/frames/scoreboard_backer.png", scoreboard_backer_);
    (void)load_sprite("ui/hud/killfeed/point.png", killfeed_point_);
    (void)load_sprite("ui/hud/killfeed/headshot.png", killfeed_headshot_);
    (void)load_sprite("ui/hud/killfeed/wallpen.png", killfeed_wallpen_);
    (void)load_sprite("ui/hud/killfeed/me_border.png", killfeed_me_border_);
    (void)load_sprite("ui/hud/killfeed/gradient.png", killfeed_gradient_);
    static constexpr std::array<const char*, 21> weapon_ids{
        "vandal", "phantom", "bulldog", "guardian", "warden", "classic", "shorty", "frenzy",
        "ghost", "bandit", "sheriff", "stinger", "spectre", "bucky", "judge", "marshal",
        "outlaw", "operator", "ares", "odin", "melee"};
    for (const char* wid : weapon_ids) {
        Sprite feed;
        if (load_sprite(std::format("ui/hud/killfeed/weapons/{}.png", wid), feed)) {
            killfeed_weapons_.emplace(wid, std::move(feed));
        }
        Sprite sp;
        if (load_sprite(std::format("ui/hud/weapons/{}.png", wid), sp) ||
            load_sprite(std::format("local/equipment-icons/{}.png", wid), sp)) {
            weapon_icons_.emplace(wid, std::move(sp));
        }
    }
    for (int n = 1; n <= 4; ++n) {
        for (int k = 1; k <= n; ++k) {
            (void)load_sprite(
                std::format("ui/hud/frames/charge_{}_{}.png", n, k),
                charge_segs_[n - 1][k - 1]);
        }
    }
    static constexpr std::array<const char*, 6> agents{"jett", "neon", "chamber", "reyna", "iso", "raze"};
    static constexpr std::array<const char*, 4> slots{"c", "q", "e", "x"};
    for (std::size_t a = 0; a < agents.size(); ++a) {
        for (std::size_t s = 0; s < slots.size(); ++s) {
            (void)load_sprite(
                std::format("ui/hud/abilities/{}_{}.png", agents[a], slots[s]),
                ability_icons_[a][s]);
        }
    }
    // Raze ships no HUD ability art; use the openVaim kit icons.
    (void)load_sprite("local/raze-icons/satchel.png", ability_icons_[5][1]);
    (void)load_sprite("local/raze-icons/showstopper.png", ability_icons_[5][3]);
}

const IngameHud::Sprite* IngameHud::killfeed_portrait(const std::string& agent, int color)
{
    if (agent.empty()) return nullptr;
    if (agent == "kayo" && color >= 0 && color < static_cast<int>(kayo_colors_.size()) &&
        kayo_colors_[static_cast<std::size_t>(color)].view) {
        return &kayo_colors_[static_cast<std::size_t>(color)];
    }
    auto it = killfeed_portraits_.find(agent);
    if (it == killfeed_portraits_.end()) {
        Sprite sprite;
        (void)load_sprite(std::format("ui/hud/killfeed/portraits/{}.png", agent), sprite);
        it = killfeed_portraits_.emplace(agent, std::move(sprite)).first;
    }
    return it->second.view ? &it->second : nullptr;
}

const IngameHud::Sprite* IngameHud::scoreboard_portrait(const std::string& agent, int color)
{
    if (agent.empty()) return nullptr;
    std::string id = agent;
    std::ranges::transform(id, id.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (id == "grenadier") id = "kayo";
    if (id == "kayo" && color >= 0 && color < static_cast<int>(kayo_colors_.size()) &&
        kayo_colors_[static_cast<std::size_t>(color)].view) {
        return &kayo_colors_[static_cast<std::size_t>(color)];
    }
    auto it = scoreboard_portraits_.find(id);
    if (it == scoreboard_portraits_.end()) {
        Sprite sprite;
        (void)load_sprite(std::format("ui/hud/portraits/{}.png", id), sprite);
        it = scoreboard_portraits_.emplace(id, std::move(sprite)).first;
    }
    return it->second.view ? &it->second : nullptr;
}

// Layout in 1080p pixels from KillFeedRow, KillFeed_Participant and WBP_KillFeedRow_Base: rows are
// 34 high with 5 between them, portraits 68x34, weapon icons fit a 130x24 box, headshot and
// wallbang icons 24x24, names at most 160 wide. The killer sits on the left with the weapon and
// kill icons after the name, the victim mirrored on the right.
void IngameHud::draw_killfeed(ImDrawList* dl, ImFont* font, const IngameHudData& data,
                              unsigned width, unsigned height, float scale)
{
    if (data.killfeed.empty() || !font || width == 0 || height == 0) return;
    constexpr float row_h = 34.f, row_gap = 5.f, right_margin = 25.f, top_margin = 60.f;
    constexpr float portrait_w = 68.f, name_max = 160.f, text_px = 16.f, name_gap = 8.f;
    constexpr float arrow_w = 8.f, icon_px = 24.f, icon_pad = 5.f, weapon_max_w = 130.f;
    const auto tex = [](const Sprite& sprite) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(sprite.view.Get()));
    };
    // The Vulcan color portraits are square; the killfeed draws a centered 2:1 band of them.
    const auto colored_kayo = [&](const std::string& agent, int color) {
        return agent == "kayo" && color >= 0 &&
               color < static_cast<int>(kayo_colors_.size()) &&
               kayo_colors_[static_cast<std::size_t>(color)].view;
    };
    const auto color = [](const std::array<float, 3>& c, float alpha) {
        return IM_COL32(static_cast<int>(c[0] * 255.f + .5f), static_cast<int>(c[1] * 255.f + .5f),
                        static_cast<int>(c[2] * 255.f + .5f),
                        static_cast<int>(std::clamp(alpha, 0.f, 1.f) * 255.f + .5f));
    };
    const auto text_width = [&](const std::string& text) {
        return font->CalcTextSizeA(text_px * scale, FLT_MAX, 0.f, text.c_str()).x;
    };
    const auto fit_name = [&](std::string text) {
        const float limit = name_max * scale;
        if (text_width(text) <= limit) return text;
        const auto drop_last = [](std::string& s) {
            if (s.empty()) return;
            do { s.pop_back(); } while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80);
        };
        while (!text.empty() && text_width(text + "...") > limit) drop_last(text);
        return text + "...";
    };
    const auto weapon_icon = [&](const std::string& id) -> const Sprite* {
        auto it = killfeed_weapons_.find(id);
        if (it == killfeed_weapons_.end() || !it->second.view) {
            const auto silhouette = weapon_silhouette_id(id);
            if (silhouette != id) it = killfeed_weapons_.find(std::string(silhouette));
        }
        return it != killfeed_weapons_.end() && it->second.view ? &it->second : nullptr;
    };
    const float right_edge = static_cast<float>(width) - right_margin * scale;
    float row_top = top_margin * scale;
    for (const auto& row : data.killfeed) {
        const float a = row.alpha;
        const float top = row_top + row.rise * scale;
        const float bottom = top + row_h * scale;
        row_top += (row_h + row_gap) * scale;

        const bool same_team = (row.killer_side == KillFeedSide::enemy) == (row.victim_side == KillFeedSide::enemy);
        const auto killer_colors = killfeed_participant_colors(row.killer_side, same_team);
        const auto victim_colors = killfeed_participant_colors(row.victim_side, same_team, true);
        const auto killer_name = fit_name(row.killer_name);
        const auto victim_name = fit_name(row.victim_name);
        const auto* weapon = weapon_icon(row.weapon);
        float weapon_w = 0.f, weapon_h = 0.f;
        if (weapon) {
            const float aspect = weapon->height ? static_cast<float>(weapon->width) / weapon->height : 5.33f;
            weapon_h = std::min(icon_px, weapon_max_w / aspect) * scale;
            weapon_w = weapon_h * aspect;
        }
        const float icons_w = (weapon ? weapon_w + 2.f * icon_pad * scale : 0.f) +
            (row.wallbang ? (icon_px + 2.f * icon_pad) * scale : 0.f) +
            (row.headshot ? (icon_px + 2.f * icon_pad) * scale : 0.f);
        const float killer_w = (portrait_w + name_gap) * scale + text_width(killer_name) +
            icon_pad * scale + icons_w + name_gap * scale;
        const float victim_w = name_gap * scale + text_width(victim_name) + (name_gap + portrait_w) * scale;
        const float arrow = arrow_w * scale;
        const float left = right_edge - (killer_w + arrow + victim_w);
        const float arrow_x = left + killer_w;
        const float victim_x = arrow_x + arrow;

        // Flat participant plates. VALORANT paints each half one colour (solid green and red in a
        // reference capture), so the plate keeps the average tone of the former gradient ramp.
        const float band_top = top + scale, band_bottom = bottom - scale;
        const int plate_alpha = static_cast<int>(std::clamp(a, 0.f, 1.f) * 255.f + .5f);
        const auto plate = [&](KillFeedSide side) {
            return side == KillFeedSide::enemy ? IM_COL32(231, 96, 89, plate_alpha)
                                               : IM_COL32(122, 177, 151, plate_alpha);
        };
        const ImU32 kp = plate(row.killer_side), vp = plate(row.victim_side);
        dl->AddRectFilled({left, top}, {arrow_x, bottom}, kp);
        dl->AddRectFilled({arrow_x, top}, {right_edge, bottom}, vp);

        // Self marker: accent bar at the outer edge, top and bottom lines fading inward, diamond.
        const auto marker = [&](bool on_left, float x0, float x1) {
            const std::array<float, 3> border{231.f / 255.f, 236.f / 255.f, 119.f / 255.f};
            const ImU32 on = color(border, a), off = color(border, 0.f);
            const float line = 2.f * scale;
            if (on_left) {
                dl->AddRectFilled({x0, band_top}, {x0 + line, band_bottom}, on);
                if (killfeed_gradient_.view) {
                    dl->AddImage(tex(killfeed_gradient_), {x0, top}, {x1, top + line}, {0, 0}, {1, 1}, on);
                    dl->AddImage(tex(killfeed_gradient_), {x0, bottom - line}, {x1, bottom}, {0, 0}, {1, 1}, on);
                } else {
                    dl->AddRectFilledMultiColor({x0, top}, {x1, top + line}, on, off, off, on);
                    dl->AddRectFilledMultiColor({x0, bottom - line}, {x1, bottom}, on, off, off, on);
                }
            } else {
                dl->AddRectFilled({x1 - line, band_top}, {x1, band_bottom}, on);
                if (killfeed_gradient_.view) {
                    dl->AddImage(tex(killfeed_gradient_), {x0, top}, {x1, top + line}, {1, 0}, {0, 1}, on);
                    dl->AddImage(tex(killfeed_gradient_), {x0, bottom - line}, {x1, bottom}, {1, 0}, {0, 1}, on);
                } else {
                    dl->AddRectFilledMultiColor({x0, top}, {x1, top + line}, off, on, on, off);
                    dl->AddRectFilledMultiColor({x0, bottom - line}, {x1, bottom}, off, on, on, off);
                }
            }
            if (killfeed_me_border_.view) {
                const float d = row_h * scale, cy = (top + bottom) * .5f;
                const float dx = on_left ? x0 - d : x1;
                dl->AddImage(tex(killfeed_me_border_), {dx, cy - d * .5f}, {dx + d, cy + d * .5f},
                             on_left ? ImVec2(0.f, 0.f) : ImVec2(1.f, 0.f),
                             on_left ? ImVec2(1.f, 1.f) : ImVec2(0.f, 1.f), on);
            }
        };
        // Killer half: portrait, name, weapon, wallbang, headshot.
        float x = left;
        if (const auto* portrait = killfeed_portrait(row.killer_agent, row.killer_color)) {
            const bool color = colored_kayo(row.killer_agent, row.killer_color);
            dl->AddImage(tex(*portrait), {x, top}, {x + portrait_w * scale, bottom},
                         {0.f, color ? 0.25f : 0.f}, {1.f, color ? 0.75f : 1.f},
                         IM_COL32(255, 255, 255, static_cast<int>(255.f * a)));
        }
        x += (portrait_w + name_gap) * scale;
        const float text_top = (top + bottom) * .5f - text_px * scale * .5f;
        const auto name_pos = [&](float px, const std::string& text, const KillFeedColors& c) {
            dl->AddText(font, text_px * scale, {px + scale, text_top + scale}, IM_COL32(0, 0, 0, static_cast<int>(110.f * a)), text.c_str());
            dl->AddText(font, text_px * scale, {px, text_top}, color(c.tertiary, a), text.c_str());
        };
        name_pos(x, killer_name, killer_colors);
        x += text_width(killer_name) + icon_pad * scale;
        const auto white = IM_COL32(255, 255, 255, static_cast<int>(255.f * a));
        const float mid = (top + bottom) * .5f;
        if (weapon) {
            x += icon_pad * scale;
            // The icon art faces left, the row mirrors it (WeaponImage RenderTransform Scale X -1).
            dl->AddImage(tex(*weapon), {x, mid - weapon_h * .5f}, {x + weapon_w, mid + weapon_h * .5f},
                         {1.f, 0.f}, {0.f, 1.f}, white);
            x += weapon_w + icon_pad * scale;
        }
        const auto kill_icon = [&](const Sprite& sprite, bool mirror) {
            x += icon_pad * scale;
            if (sprite.view) {
                const float d = icon_px * scale;
                dl->AddImage(tex(sprite), {x, mid - d * .5f}, {x + d, mid + d * .5f},
                             mirror ? ImVec2(1.f, 0.f) : ImVec2(0.f, 0.f),
                             mirror ? ImVec2(0.f, 1.f) : ImVec2(1.f, 1.f), white);
            }
            x += (icon_px + icon_pad) * scale;
        };
        if (row.wallbang) kill_icon(killfeed_wallpen_, false);
        if (row.headshot) kill_icon(killfeed_headshot_, true);

        // Arrow in the killer's color, pointing at the victim.
        if (killfeed_point_.view) {
            dl->AddImage(tex(killfeed_point_), {arrow_x, top}, {arrow_x + arrow, bottom}, {0.f, 0.f}, {1.f, 1.f},
                         kp);
        }

        // Victim half, mirrored: name then portrait at the outer edge.
        const float victim_name_x = victim_x + name_gap * scale;
        name_pos(victim_name_x, victim_name, victim_colors);
        if (const auto* portrait = killfeed_portrait(row.victim_agent, row.victim_color)) {
            const bool color = colored_kayo(row.victim_agent, row.victim_color);
            dl->AddImage(tex(*portrait), {right_edge - portrait_w * scale, top}, {right_edge, bottom},
                         {1.f, color ? 0.25f : 0.f}, {0.f, color ? 0.75f : 1.f},
                         IM_COL32(255, 255, 255, static_cast<int>(255.f * a)));
        }
        if (killfeed_me_border(row.killer_side)) marker(true, left, arrow_x);
        if (killfeed_me_border(row.victim_side)) marker(false, victim_x, right_edge);

        // InAnim: the left participant's primary color fades out.
        if (row.flash > 0.f) {
            dl->AddRectFilled({left, top}, {right_edge, bottom}, color(killer_colors.primary, row.flash * a));
        }
    }
}

void IngameHud::set_map(std::string_view map_id)
{
    if (loaded_map_ == map_id) {
        return;
    }
    loaded_map_ = std::string(map_id);
    minimap_callouts_.clear();
    map_srv_.Reset();
    has_map_ = false;
    scale_u_ = scale_v_ = 1.0;
    offset_u_ = offset_v_ = 0.0;
    if (map_id.empty() || map_id == "range") {
        return;
    }
    const auto pack_path = find_map_pack(root_, map_id);
    if (pack_path.empty()) {
        return;
    }
    try {
        const auto pack = av::assets::read_pack(pack_path);
        for (const auto& image : pack.images) {
            if (!image.name.ends_with(".minimap.png") ||
                image.texture.format != av::assets::TextureFormat::rgba8 ||
                image.texture.mips.empty()) {
                continue;
            }
            const auto& mip = image.texture.mips.front();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = mip.width;
            desc.Height = mip.height;
            desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            const D3D11_SUBRESOURCE_DATA init{mip.bytes.data(), mip.width * 4, 0};
            ComPtr<ID3D11Texture2D> tex;
            require(device_->CreateTexture2D(&desc, &init, &tex), "Create minimap texture");
            require(device_->CreateShaderResourceView(tex.Get(), nullptr, &map_srv_),
                    "Create minimap SRV");
            has_map_ = true;
            break;
        }
        for (const auto& blob : pack.blobs) {
            if (!blob.name.ends_with(".minimap.json")) {
                continue;
            }
            const std::string text(reinterpret_cast<const char*>(blob.bytes.data()),
                                   blob.bytes.size());
            const auto json = nlohmann::json::parse(text, nullptr, false);
            if (!json.is_discarded() && json.contains("transform")) {
                const auto& t = json["transform"];
                scale_u_ = t.value("scaleU", 1.0);
                offset_u_ = t.value("offsetU", 0.0);
                scale_v_ = t.value("scaleV", 1.0);
                offset_v_ = t.value("offsetV", 0.0);
            }
            if (const auto callouts = json.find("callouts");
                callouts != json.end() && callouts->is_array()) {
                for (const auto& entry : *callouts) {
                    if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string() ||
                        !entry.contains("x") || !entry["x"].is_number() ||
                        !entry.contains("z") || !entry["z"].is_number()) continue;
                    MinimapCallout callout{entry["name"].get<std::string>(),
                                          entry["x"].get<float>(), entry["z"].get<float>()};
                    if (callout.name.empty() || !std::isfinite(callout.x) ||
                        !std::isfinite(callout.z)) continue;
                    for (const std::string_view sep : {" \xe2\x80\x93 ", " - "}) {
                        for (std::size_t pos = callout.name.find(sep); pos != std::string::npos;
                             pos = callout.name.find(sep, pos)) {
                            callout.name.replace(pos, sep.size(), " ");
                        }
                    }
                    if (const auto id = entry.find("id"); id != entry.end() && id->is_string()) {
                        const auto& value = id->get_ref<const std::string&>();
                        if (value.size() >= 7 && value.ends_with("-site") &&
                            value[value.size() - 7] == ':') {
                            const char letter = value[value.size() - 6];
                            if (letter >= 'a' && letter <= 'c') {
                                callout.site[0] = static_cast<char>('A' + letter - 'a');
                            }
                        }
                    }
                    minimap_callouts_.push_back(std::move(callout));
                }
            }
            break;
        }
    } catch (...) {
        map_srv_.Reset();
        has_map_ = false;
    }
}

void IngameHud::draw_sprite(ID3D11DeviceContext* ctx, const Sprite& sprite,
                            std::array<float, 4> rect_px, unsigned screen_w, unsigned screen_h,
                            std::array<float, 4> tint, float angle_rad, bool flip_x)
{
    if (!sprite.view || screen_w == 0 || screen_h == 0) {
        return;
    }
    const float w = static_cast<float>(screen_w);
    const float h = static_cast<float>(screen_h);
    const float cx = (rect_px[0] + rect_px[2] * 0.5f) / w * 2.f - 1.f;
    const float cy = 1.f - (rect_px[1] + rect_px[3] * 0.5f) / h * 2.f;
    const float hw = rect_px[2] / w;
    const float hh = rect_px[3] / h;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(sprite_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        SpriteConstants constants{};
        constants.rect = {cx, cy, hw, hh};
        constants.tint = tint;
        constants.xform = {std::cos(angle_rad), std::sin(angle_rad), flip_x ? -1.f : 1.f, 0.f};
        std::memcpy(mapped.pData, &constants, sizeof(constants));
        ctx->Unmap(sprite_cb_.Get(), 0);
    }

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(sprite_vs_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, sprite_cb_.GetAddressOf());
    ctx->PSSetShader(sprite_ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, sprite_cb_.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, sprite.view.GetAddressOf());
    ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    ctx->Draw(4, 0);
}

void IngameHud::draw_minimap(ID3D11DeviceContext* ctx, unsigned width, unsigned height,
                             const IngameHudData& data, float scale)
{
    if (!has_map_ || !map_srv_) {
        return;
    }
    // Measured from VALORANT 1440p (MinimapSize=1.2 -> 577px diameter, x=25, y=56 ->
    // 360px diameter at MinimapSize=1.0 on 1080p, x=18, y=42).
    constexpr float minimap_canvas_scale = 360.f / 190.f;
    const float mm_scale = scale * data.minimap_size;
    const float hud_scale = mm_scale * minimap_canvas_scale;
    const float backing_r = 180.f * mm_scale;
    const float map_r = 178.f * mm_scale;
    const float cx_px = 18.f * scale + backing_r;
    const float cy_px = minimap_top() * scale + backing_r;
    const bool fixed_layout = !data.minimap_centered;
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);

    const float u0 = static_cast<float>(data.player_x * scale_u_ + offset_u_);
    const float v0 = static_cast<float>(data.player_z * scale_v_ + offset_v_);
    const bool rotates = data.minimap_rotates;
    const float rotation = minimap_rotation(data.player_yaw, rotates,
                                             minimap_quarter_turns(data.map_id));
    const double pixels_per_uv = fixed_layout
        ? 190.0 * minimap_fixed_fraction * hud_scale * data.minimap_zoom / 1.5
        : minimap_centered_pixels_per_meter * data.minimap_zoom * hud_scale / scale_u_;
    const auto facing = project_minimap(data.player_x - std::sin(data.player_yaw),
        data.player_z - std::cos(data.player_yaw), data.player_x, data.player_z,
        data.player_yaw, scale_u_, scale_v_, data.minimap_zoom, rotates,
        hud_scale, minimap_quarter_turns(data.map_id), false);
    const float facing_angle = std::atan2(facing.y, facing.x);
    // Where the player sits relative to the circle centre.
    const auto player_point = fixed_layout
        ? project_minimap_fixed(u0, v0, hud_scale, minimap_quarter_turns(data.map_id), false,
                                data.minimap_zoom, rotates, data.player_yaw)
        : MinimapPoint{};

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(minimap_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        MinimapConstants constants{};
        constants.rect = {cx_px / w * 2.f - 1.f, 1.f - cy_px / h * 2.f,
                          map_r * 2.f / w, map_r * 2.f / h};
        constants.player_uv = {fixed_layout ? .5f : u0, fixed_layout ? .5f : v0,
                               std::cos(rotation), std::sin(rotation)};
        // Vision cone reach in normalized minimap radius.
        constants.scale_uv = {static_cast<float>(map_r / pixels_per_uv),
                              std::cos(facing_angle), std::sin(facing_angle),
                              fixed_layout ? 0.58f : 0.65f};
        constants.mode = {fixed_layout ? 1.f : 0.f, player_point.x / map_r, player_point.y / map_r,
                          data.minimap_cones ? 1.f : 0.f};
        std::memcpy(mapped.pData, &constants, sizeof(constants));
        ctx->Unmap(minimap_cb_.Get(), 0);
    }

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(minimap_vs_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, minimap_cb_.GetAddressOf());
    ctx->PSSetShader(minimap_ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, minimap_cb_.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, map_srv_.GetAddressOf());
    ctx->PSSetSamplers(0, 1, minimap_sampler_.GetAddressOf());
    ctx->Draw(4, 0);

}

void IngameHud::draw(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target,
                     unsigned width, unsigned height, const IngameHudData& data)
{
    if (!data.active || width == 0 || height == 0) {
        return;
    }
    set_map(data.map_id);
    const float scale = static_cast<float>(height) / 1080.f;

    // 1. D3D11 pass: minimap dish + player arrow, ability icons, ammo icon.
    ctx->OMSetRenderTargets(1, &target, nullptr);
    const D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
    const float blend_factor[4]{};
    ctx->OMSetBlendState(blend_.Get(), blend_factor, 0xFFFFFFFFu);

    if (!data.blinded) draw_minimap(ctx, width, height, data, scale);

    // Ability anchors and sizes come from Widget_AbilityHUD_Default at 1920x1080.
    static const bool legacy_ability_layout = [] {
        const auto* layout = std::getenv("hud.ability_layout");
        return layout && std::string_view(layout) == "legacy";
    }();
    const auto abilities = ability_bar_layout(width, height, legacy_ability_layout);
    const float cx = static_cast<float>(width) * 0.5f;
    const float bottom = static_cast<float>(height);
    const float bar_bottom = bottom - 30.f * scale;
    const float bar_left = cx - 422.f * scale;
    const float readout_y = bottom - 58.f * scale;

    const auto find_weapon_icon = [&](std::string_view id) -> const Sprite* {
        const auto find = [&](std::string_view key) -> const Sprite* {
            const auto it = weapon_icons_.find(std::string(key));
            return it != weapon_icons_.end() && it->second.view ? &it->second : nullptr;
        };
        if (const auto* icon = find(id)) return icon;
        const auto silhouette = weapon_silhouette_id(id);
        return silhouette == id ? nullptr : find(silhouette);
    };
    WheelLayout wcol;
    if (!data.dead && !data.weapons.empty()) {
        std::vector<WheelSlotInput> inputs;
        inputs.reserve(data.weapons.size());
        for (const auto& slot : data.weapons) {
            const auto* icon = find_weapon_icon(slot.weapon_id);
            inputs.push_back({slot.equipped, !slot.skin_name.empty(),
                              icon ? static_cast<float>(icon->width) : 0.f,
                              icon ? static_cast<float>(icon->height) : 0.f});
        }
        wcol = compute_wheel_layout(inputs, width, height, scale,
                                    data.hud_time_seconds - data.last_slot_change_seconds);
    }

    if (!data.dead) {
        draw_sprite(ctx, bottom_separator_,
                    {abilities.row_left, abilities.charge_top, 4.f * abilities.pitch, 1.f * scale},
                    width, height, {0.90f, 0.93f, 0.95f, 0.44f});

        // Left health outline (TX_bottomhud_outline) and right mirrored ammo outline.
        const float out_w = 206.f * scale;
        const float out_h = 56.f * scale;
        draw_sprite(ctx, bottom_outline_, {bar_left, bar_bottom - out_h, out_w, out_h},
                    width, height, {0.90f, 0.93f, 0.95f, 0.86f}, 0.f, false);
        draw_sprite(ctx, bottom_outline_, {cx + 216.f * scale, bar_bottom - out_h, out_w, out_h},
                    width, height, {0.90f, 0.93f, 0.95f, 0.86f}, 0.f, true);
    }

    // Top-center timer plate, team score boxes, team portrait bars, ornaments, and wing lines.
    const float top_y0 = 15.0f * scale;
    const float top_line_y = top_y0 + 2.2f * scale;
    const float wing_len = 445.0f * scale;
    draw_sprite(ctx, top_ornament_, {cx - 128.0f * scale, top_y0, 128.0f * scale, 128.0f * scale},
                width, height, {0.92f, 0.94f, 0.96f, 0.34f}, 0.f, false);
    draw_sprite(ctx, top_ornament_, {cx, top_y0, 128.0f * scale, 128.0f * scale},
                width, height, {0.92f, 0.94f, 0.96f, 0.34f}, 0.f, true);
    draw_sprite(ctx, bottom_separator_,
                {cx - 128.0f * scale - wing_len, top_line_y, wing_len, 1.1f * scale},
                width, height, {0.96f, 0.97f, 0.98f, 0.50f});
    draw_sprite(ctx, bottom_separator_,
                {cx + 128.0f * scale, top_line_y, wing_len, 1.1f * scale},
                width, height, {0.96f, 0.97f, 0.98f, 0.50f});
    draw_sprite(ctx, bottom_separator_,
                {cx - 573.0f * scale, top_line_y, 6.0f * scale, 2.2f * scale},
                width, height, {0.96f, 0.97f, 0.98f, 0.72f});
    draw_sprite(ctx, bottom_separator_,
                {cx + 567.0f * scale, top_line_y, 6.0f * scale, 2.2f * scale},
                width, height, {0.96f, 0.97f, 0.98f, 0.72f});

    const float timer_y = 20.0f * scale;
    const float timer_h = 44.5f * scale;
    const float bar_h = 38.0f * scale;
    const float bar_y = timer_y + (timer_h - bar_h) * 0.5f;
    draw_sprite(ctx, timer_center_, {cx - 62.0f * scale, timer_y, 124.0f * scale, timer_h},
                width, height, {0.55f, 0.57f, 0.58f, 0.55f});

    static constexpr std::array<float, 4> score_tint{0.55f, 0.58f, 0.60f, 0.35f};
    static constexpr std::array<float, 4> ally_tint{0.337f, 0.910f, 0.722f, 0.38f};
    static constexpr std::array<float, 4> enemy_tint{1.0f, 0.275f, 0.333f, 0.38f};
    if (data.show_scores) {
        draw_sprite(ctx, score_backing_, {cx - 189.0f * scale, bar_y, 88.0f * scale, bar_h},
                    width, height, score_tint, 0.f, false);
        draw_sprite(ctx, score_backing_, {cx + 101.0f * scale, bar_y, 88.0f * scale, bar_h},
                    width, height, score_tint, 0.f, true);
    }

    const float bar_inner_x = 205.0f * scale;
    const float bar_center_w = 336.0f * scale;
    const float endcap_w = 32.0f * scale;
    // Left (ally) team bar.
    draw_sprite(ctx, top_endpoint_, {cx - bar_inner_x, bar_y, endcap_w, bar_h},
                width, height, ally_tint, 0.f, true);
    draw_sprite(ctx, bottom_separator_, {cx - bar_inner_x - bar_center_w, bar_y, bar_center_w, bar_h},
                width, height, ally_tint);
    draw_sprite(ctx, top_endpoint_, {cx - bar_inner_x - bar_center_w - endcap_w, bar_y, endcap_w, bar_h},
                width, height, ally_tint, 0.f, false);
    // Right (enemy) team bar.
    draw_sprite(ctx, top_endpoint_, {cx + bar_inner_x - endcap_w, bar_y, endcap_w, bar_h},
                width, height, enemy_tint, 0.f, false);
    draw_sprite(ctx, bottom_separator_, {cx + bar_inner_x, bar_y, bar_center_w, bar_h},
                width, height, enemy_tint);
    draw_sprite(ctx, top_endpoint_, {cx + bar_inner_x + bar_center_w, bar_y, endcap_w, bar_h},
                width, height, enemy_tint, 0.f, true);

    // TeamParticipantsWidget_v2: a 20 x 20 team objective symbol sits on each outer endcap, vertically
    // centered, right aligned on the left (Defenders) and left aligned on the right (Attackers).
    // The widget has them hidden until the game assigns sides; Duels have no sides, so the default
    // textures are shown (provisional: the white tint and the side per bar are not in the export).
    {
        const float symbol = 20.0f * scale;
        const float symbol_y = bar_y + (bar_h - symbol) * 0.5f;
        const std::array<float, 4> symbol_tint{1.0f, 1.0f, 1.0f, 0.9f};
        const float left_cap_x = cx - bar_inner_x - bar_center_w - endcap_w;
        draw_sprite(ctx, symbol_defenders_, {left_cap_x + endcap_w - symbol, symbol_y, symbol, symbol},
                    width, height, symbol_tint);
        draw_sprite(ctx, symbol_attackers_, {cx + bar_inner_x + bar_center_w, symbol_y, symbol, symbol},
                    width, height, symbol_tint);
    }

    const auto portrait_sprite = [&](const HudPortrait& p) -> const Sprite* {
        const auto idx = static_cast<std::size_t>(p.kind);
        if (!idx || idx > portraits_.size()) return nullptr;
        if (p.kind == HudPortraitKind::kayo && p.color >= 0 &&
            static_cast<std::size_t>(p.color) < kayo_colors_.size() && kayo_colors_[p.color].view)
            return &kayo_colors_[p.color];
        return &portraits_[idx - 1];
    };
    const auto draw_team_portraits = [&](const std::vector<HudPortrait>& list, float dir) {
        const float slot_pitch = (336.0f / 5.0f) * scale;
        const float portrait_size = 34.0f * scale;
        const float status_w = 34.0f * scale;
        const float status_h = 3.5f * scale;
        const std::size_t count = std::min<std::size_t>(list.size(), 5);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& p = list[i];
            const float slot_cx = cx + dir * (bar_inner_x + (static_cast<float>(i) + 0.5f) * slot_pitch);
            if (const auto* portrait = portrait_sprite(p); portrait && portrait->view) {
                const std::array<float, 4> ptint = p.alive
                    ? std::array<float, 4>{1.0f, 1.0f, 1.0f, 1.0f}
                    : std::array<float, 4>{0.42f, 0.44f, 0.48f, 0.55f};
                draw_sprite(ctx, *portrait,
                            {slot_cx - portrait_size * 0.5f, bar_y + 1.0f * scale, portrait_size, portrait_size},
                            width, height, ptint, 0.f, dir > 0.f && p.kind == HudPortraitKind::kayo);
            }
            const std::array<float, 4> stint = p.alive
                ? std::array<float, 4>{0.96f, 0.98f, 1.0f, 0.95f}
                : std::array<float, 4>{0.18f, 0.20f, 0.24f, 0.55f};
            draw_sprite(ctx, healthbar_,
                        {slot_cx - status_w * 0.5f, bar_y + bar_h - 2.5f * scale, status_w, status_h},
                        width, height, stint);
        }
    };
    draw_team_portraits(data.ally_portraits, -1.0f);
    draw_team_portraits(data.enemy_portraits, 1.0f);

    if (!data.dead) {
        int agent_idx = -1;
        if (data.agent == av::sim::AgentId::jett) agent_idx = 0;
        else if (data.agent == av::sim::AgentId::reyna) agent_idx = 3;
        else if (data.agent == av::sim::AgentId::neon) agent_idx = 1;
        else if (data.agent == av::sim::AgentId::chamber) agent_idx = 2;
        else if (data.agent == av::sim::AgentId::iso) agent_idx = 4;
        else if (data.agent == av::sim::AgentId::raze) agent_idx = 5;

        for (int i = 0; i < 4; ++i) {
            const auto& slot = data.abilities[i];
            const float slot_cx = abilities.slot_cx(i);

            if (i < 3) {
                const float separator_width = legacy_ability_layout
                    ? abilities.slot - abilities.charge_width + 2.f * scale
                    : abilities.pitch - abilities.slot;
                draw_sprite(ctx, bottom_separator_,
                            {slot_cx + abilities.slot * .5f - (legacy_ability_layout ? scale : 0.f),
                             abilities.charge_top, separator_width, scale},
                            width, height, {0.90f, 0.93f, 0.95f, 0.64f});
            }

            if (agent_idx >= 0) {
                const float icon_sz = abilities.icon_size;
                std::array<float, 4> tint{0.62f, 0.66f, 0.70f, 0.38f};
                if (slot.active || slot.primed) {
                    tint = {0.34f, 0.94f, 0.72f, 1.0f};
                } else if (slot.available && slot.charges > 0) {
                    tint = {0.96f, 0.97f, 0.98f, 0.96f};
                }
                draw_sprite(ctx, ability_icons_[agent_idx][i],
                            {slot_cx - icon_sz * 0.5f, abilities.icon_cy - icon_sz * 0.5f, icon_sz, icon_sz},
                            width, height, tint);
            }

            // The ultimate pips occupy the charge ornament in the new layout.
            const float ornament_width = legacy_ability_layout ? abilities.charge_width : abilities.slot;
            draw_sprite(ctx, charge_ornament_,
                        {slot_cx - ornament_width * .5f, abilities.charge_top,
                         ornament_width, abilities.charge_height},
                        width, height, {0.88f, 0.91f, 0.94f, slot.available ? 0.60f : 0.30f});
            if (!legacy_ability_layout && i == 3 && slot.max_charges > 1) {
                continue;
            }

            const int segs = std::clamp(i == 3 ? 1 : slot.max_charges, 1, 4);
            for (int s = 0; s < segs; ++s) {
                const bool filled = slot.available && (i == 3 ? slot.charges > 0 : s < slot.charges);
                std::array<float, 4> scol{0.62f, 0.66f, 0.70f, 0.30f};
                if (slot.active || slot.primed) {
                    scol = {0.34f, 0.94f, 0.72f, 0.96f};
                } else if (filled) {
                    scol = {0.94f, 0.96f, 0.98f, 0.92f};
                }
                draw_sprite(ctx, charge_segs_[segs - 1][s],
                            {slot_cx - abilities.charge_width * .5f, abilities.charge_top,
                             abilities.charge_width, abilities.charge_height},
                            width, height, scol);
            }
        }

        if (!data.is_melee) {
            draw_sprite(ctx, ammo_icon_,
                        {cx + 366.f * scale, readout_y - 12.f * scale,
                         24.f * scale, 24.f * scale},
                        width, height, {0.92f, 0.94f, 0.97f, 0.92f});
        }
        if (data.health || data.armor) {
            // ArmorHUDElement_CharacterHUD_Standard: the icon sits in a 38 x 38 SizeBox.
            const float shield_sz = 38.f * scale;
            const std::array<float, 4> shield_rect{
                cx - 400.f * scale - shield_sz * .5f,
                readout_y - shield_sz * .5f,
                shield_sz,
                shield_sz};
            const int armor_val = data.armor.value_or(0);
            const auto type = data.armor ? data.armor_type : IngameHudData::ArmorType::none;
            const bool has_shield_sprites = armor_shield_outline_.view && armor_shield_fill_.view;
            if (has_shield_sprites) {
                std::array<float, 4> fill_col{0.925f, 0.914f, 0.886f, 0.0f};
                std::array<float, 4> stroke_col{0.925f, 0.914f, 0.886f, 0.25f};
                // MI_UI_Temp_FillableArmor keeps its green fill and outline while any armor
                // remains, light or heavy; only a destroyed shield falls back to warm white.
                if (data.armor && armor_val > 0) {
                    // ArmorHUDElement_CharacterHUD_Standard: DefenderFillColor (7F2F8871) &
                    // DefenderStrokeColor (22FFC5).
                    fill_col = {0.184f, 0.533f, 0.443f, 0.50f};
                    stroke_col = {0.133f, 1.000f, 0.773f, 1.00f};
                } else if (type == IngameHudData::ArmorType::heavy ||
                           type == IngameHudData::ArmorType::light) {
                    // MI_UI_Temp_FillableArmor: Destroyed_Fill_Color & Destroyed_Outline_Color.
                    fill_col = {0.925f, 0.914f, 0.886f, 0.30f};
                    stroke_col = {0.925f, 0.914f, 0.886f, 0.394f};
                }
                if (fill_col[3] > 0.0f) {
                    draw_sprite(ctx, armor_shield_fill_, shield_rect, width, height, fill_col);
                }
                draw_sprite(ctx, armor_shield_outline_, shield_rect, width, height, stroke_col);
            } else if (data.armor) {
                const std::array<float, 4> fallback_col =
                    type == IngameHudData::ArmorType::heavy && armor_val > 0
                        ? std::array<float, 4>{0.133f, 1.000f, 0.773f, 0.92f}
                        : std::array<float, 4>{0.94f, 0.96f, 0.98f, 0.88f};
                draw_sprite(ctx, armor_icon_,
                            {cx - 417.f * scale, readout_y - 17.f * scale,
                             34.f * scale, 34.f * scale},
                            width, height, fallback_col);
            }
        }

        // Right-edge weapon inventory column.
        for (std::size_t i = 0; i < data.weapons.size(); ++i) {
            const auto& slot = data.weapons[i];
            const auto& row = wcol.rows[i];
            const float row_alpha = (slot.equipped ? 1.0f : 0.45f) * wcol.column_alpha;
            const float content_top = row.top + wheel::pad_y * scale;
            if (weapon_ornament_.view) {
                draw_sprite(ctx, weapon_ornament_,
                            {wcol.ornament_left, content_top, wcol.ornament_w, row.content_h},
                            width, height, {1.f, 1.f, 1.f, row_alpha});
            }
            if (const auto* icon = find_weapon_icon(slot.weapon_id)) {
                const float iw = static_cast<float>(icon->width);
                const float ih = static_cast<float>(icon->height);
                const float k = wheel_icon_scale(iw, ih) * scale;
                const float icon_w = iw * k;
                const float icon_h = ih * k;
                draw_sprite(ctx, *icon,
                            {wcol.icon_right - icon_w, content_top + (row.icon_h - icon_h) * .5f,
                             icon_w, icon_h},
                            width, height, {1.f, 1.f, 1.f, row_alpha});
            }
        }
    }

    // 2. ImGui DrawList pass: crisp chamfered frames, pips, markers, and Bahnschrift readouts.
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(imgui_);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime = 1.f / 60.f;
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();

    auto* dl = ImGui::GetForegroundDrawList();
    if (!data.dead) {
        draw_ability_screen_fx(dl, static_cast<float>(width), static_cast<float>(height),
                               data.screen_fx);
    }
    auto* f_big = font_big_ ? font_big_ : ImGui::GetFont();
    auto* f_med = font_med_ ? font_med_ : ImGui::GetFont();
    auto* f_small = font_small_ ? font_small_ : ImGui::GetFont();
    draw_shot_error(*dl, f_small, data, static_cast<float>(width), scale);
    draw_movement_hud(*dl, f_small, data, static_cast<float>(width), static_cast<float>(height), scale);
    draw_angle_aids(*dl, data, {width * .5f, height * .5f}, scale);
    draw_special(*dl, f_big, f_small, data, {width * .5f, height * .5f}, scale);
    draw_killfeed(dl, f_small, data, width, height, scale);
    draw_chat(*dl, f_small, data, static_cast<float>(height), scale);
    if (!data.rope_action.empty()) {
        const ImVec2 prompt_at{static_cast<float>(width) * .5f, static_cast<float>(height) * .58f};
        const std::string text = data.rope_key.empty() ? data.rope_action
            : "[" + data.rope_key + "]  " + data.rope_action;
        draw_centered_text(dl, f_small, 15.f * scale, prompt_at,
                           hud_color(theme::text), text.c_str());
    }

    // Minimap markers: agent portraits for the local player and visible enemies.
    if (has_map_ && !data.blinded) {
        constexpr float minimap_canvas_scale = 360.f / 190.f;
        const float mm_scale = scale * data.minimap_size;
        const float hud_scale = mm_scale * minimap_canvas_scale;
        const float radius_px = 180.f * mm_scale;
        const float mm_cx = 18.f * scale + radius_px;
        const float mm_cy = minimap_top() * scale + radius_px;
        dl->AddCircle({mm_cx, mm_cy}, 178.f * mm_scale, IM_COL32(255, 255, 255, 72), 96, scale);
        const auto highlight_rgb = [&]() -> std::array<int, 3> {
            if (data.enemy_highlight == 1) return {196, 112, 255};
            if (data.enemy_highlight == 2 || data.enemy_highlight == 3) return {255, 214, 0};
            return {255, 70, 85};
        };
        const auto highlight = highlight_rgb();
        const auto highlight_u32 = [&](int alpha) {
            return IM_COL32(highlight[0], highlight[1], highlight[2], alpha);
        };
        const auto project = [&](float x, float z, bool clamp = true) {
            if (!data.minimap_centered) {
                return project_minimap_fixed(x * scale_u_ + offset_u_, z * scale_v_ + offset_v_,
                    hud_scale, minimap_quarter_turns(data.map_id), clamp,
                    data.minimap_zoom, data.minimap_rotates, data.player_yaw);
            }
            return project_minimap(x, z, data.player_x, data.player_z, data.player_yaw,
                scale_u_, scale_v_, data.minimap_zoom, data.minimap_rotates, hud_scale,
                minimap_quarter_turns(data.map_id), clamp);
        };
        const MinimapCallout* current_callout = nullptr;
        float nearest_distance = std::numeric_limits<float>::infinity();
        for (const auto& callout : minimap_callouts_) {
            const float distance = std::hypot(callout.x - data.player_x, callout.z - data.player_z);
            if (distance < nearest_distance) {
                nearest_distance = distance;
                current_callout = &callout;
            }
            if (!callout.site.front()) continue;
            const auto point = project(callout.x, callout.z, false);
            if (std::hypot(point.x, point.y) >= radius_px - 18.f * mm_scale) continue;
            const ImVec2 at(mm_cx + point.x, mm_cy + point.y);
            draw_centered_text(dl, f_med, 26.f * mm_scale, at,
                               IM_COL32(77, 79, 75, 255), callout.site.data());
        }
        if (current_callout) {
            const ImVec2 at(mm_cx, mm_cy - radius_px - 9.f * scale);
            draw_centered_text(dl, f_med, 20.f * mm_scale, {at.x + scale, at.y + scale},
                               IM_COL32(12, 16, 22, 235), current_callout->name.c_str());
            draw_centered_text(dl, f_med, 20.f * mm_scale, at,
                               IM_COL32(246, 250, 252, 250), current_callout->name.c_str());
        }
        // ShooterCharacterMinimapWidget: TX_Minimap_CharacterContainer (34x43, circle center at (17,26),
        // directional caret tip at (17,0) pointing up) rotated to facing_angle behind the 1:1 agent portrait.
        const auto draw_caret_container = [&](const ImVec2& pt, float radius, float angle, ImU32 tint) {
            if (!minimap_char_container_.view) return false;
            const float s = radius / 17.f;
            const float theta = angle + std::numbers::pi_v<float> * .5f;
            const float c = std::cos(theta), sn = std::sin(theta);
            const auto rot = [&](float lx, float ly) -> ImVec2 {
                return {pt.x + lx * c - ly * sn, pt.y + lx * sn + ly * c};
            };
            const auto image = static_cast<ImTextureID>(
                reinterpret_cast<std::uintptr_t>(minimap_char_container_.view.Get()));
            dl->AddImageQuad(image,
                             rot(-17.f * s, -26.f * s), rot(17.f * s, -26.f * s),
                             rot(17.f * s, 17.f * s), rot(-17.f * s, 17.f * s),
                             {0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}, tint);
            return true;
        };
        const auto draw_portrait_marker = [&](const ImVec2& pt, float radius, const std::string& agent,
                                              int color, ImU32 ring, ImU32 backing, int alpha,
                                              std::optional<float> caret_angle = std::nullopt) {
            const bool drew_caret = caret_angle && draw_caret_container(pt, radius, *caret_angle, ring);
            const float inner = drew_caret ? radius * .84f : radius * .9f;
            dl->AddCircleFilled(pt, inner, backing, 24);
            const auto* sprite = scoreboard_portrait(agent.empty() ? "kayo" : agent, color);
            if (sprite && sprite->view) {
                // Circular-masked portrait via a 24-segment textured fan so square corners never
                // clip outside the minimap marker ring.
                constexpr int segs = 24;
                const auto image = static_cast<ImTextureID>(
                    reinterpret_cast<std::uintptr_t>(sprite->view.Get()));
                const ImU32 tint = IM_COL32(255, 255, 255, alpha);
                dl->PushTextureID(image);
                dl->PrimReserve(segs * 3, segs + 1);
                const ImDrawIdx center_idx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                dl->PrimWriteVtx(pt, {0.5f, 0.5f}, tint);
                for (int i = 0; i < segs; ++i) {
                    const float a = static_cast<float>(i) * (2.f * std::numbers::pi_v<float> / segs);
                    const float ca = std::cos(a), sa = std::sin(a);
                    dl->PrimWriteVtx({pt.x + inner * ca, pt.y + inner * sa},
                                     {0.5f + 0.5f * ca, 0.5f + 0.5f * sa}, tint);
                }
                for (int i = 0; i < segs; ++i) {
                    dl->PrimWriteIdx(center_idx);
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(center_idx + 1 + i));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(center_idx + 1 + ((i + 1) % segs)));
                }
                dl->PopTextureID();
            }
            if (!drew_caret)
                dl->AddCircle(pt, radius, ring, 24, 1.5f * scale);
        };
        // Self portrait + directional caret (LocalPlayerIcon: #FFFFA4 in ShooterCharacterMinimapWidget).
        {
            const float u0 = static_cast<float>(data.player_x * scale_u_ + offset_u_);
            const float v0 = static_cast<float>(data.player_z * scale_v_ + offset_v_);
            const auto self_point = data.minimap_centered ? MinimapPoint{}
                : project_minimap_fixed(u0, v0, hud_scale, minimap_quarter_turns(data.map_id), false,
                                        data.minimap_zoom, data.minimap_rotates, data.player_yaw);
            const auto facing = project_minimap(data.player_x - std::sin(data.player_yaw),
                data.player_z - std::cos(data.player_yaw), data.player_x, data.player_z,
                data.player_yaw, scale_u_, scale_v_, data.minimap_zoom, data.minimap_rotates,
                hud_scale, minimap_quarter_turns(data.map_id), false);
            const float facing_angle = std::atan2(facing.y, facing.x);
            const ImVec2 self_at(mm_cx + self_point.x, mm_cy + self_point.y);
            draw_portrait_marker(self_at, 10.5f * mm_scale, data.self_agent, data.self_color,
                                 IM_COL32(255, 255, 164, 255), IM_COL32(15, 25, 35, 240), 255,
                                 facing_angle);
        }
        for (const auto& p : data.pulses) {
            const auto point = project(p.x, p.z, false);
            if (std::hypot(point.x, point.y) >= radius_px - 8.f * scale) continue;
            const ImVec2 pt(mm_cx + point.x, mm_cy + point.y);
            if (p.death_icon) {
                constexpr float pulse_window_seconds = 5.f;
                constexpr float pulse_hz = 8.f;
                if (p.age_seconds < 0.f || p.age_seconds >= pulse_window_seconds) {
                    continue;
                }
                const float osc = 1.f + 0.25f *
                    std::sin(p.age_seconds * pulse_hz * 2.f * std::numbers::pi_v<float>);
                const float fade = std::clamp(1.f - p.age_seconds / pulse_window_seconds, 0.f, 1.f);
                const auto alpha = static_cast<int>(std::clamp(220.f * fade, 0.f, 255.f));
                const float r = 4.5f * osc * scale;
                const float cross = 3.2f * osc * scale;
                const ImU32 edge = p.enemy ? highlight_u32(alpha) : IM_COL32(86, 232, 184, alpha);
                if (minimap_dead_.view) {
                    const float hs = 8.f * osc * mm_scale;
                    const auto image = static_cast<ImTextureID>(
                        reinterpret_cast<std::uintptr_t>(minimap_dead_.view.Get()));
                    dl->AddImage(image, {pt.x - hs, pt.y - hs}, {pt.x + hs, pt.y + hs},
                                 {0.f, 0.f}, {1.f, 1.f}, edge);
                    continue;
                }
                const ImU32 fill = p.enemy ? highlight_u32(alpha / 2) : IM_COL32(86, 232, 184, alpha / 2);
                dl->AddCircleFilled(pt, r, fill, 16);
                dl->AddCircle(pt, r, edge, 16, 1.4f * scale);
                dl->AddLine({pt.x - cross, pt.y - cross}, {pt.x + cross, pt.y + cross},
                            IM_COL32(255, 255, 255, alpha), 1.4f * scale);
                dl->AddLine({pt.x - cross, pt.y + cross}, {pt.x + cross, pt.y - cross},
                            IM_COL32(255, 255, 255, alpha), 1.4f * scale);
                continue;
            }
            const float phase = std::fmod(std::max(0.f, p.age_seconds), 1.0f);
            const float fade = 1.0f - phase;
            const auto alpha = static_cast<int>(std::clamp(fade * 200.f, 0.f, 255.f));
            const ImU32 col = p.enemy ? highlight_u32(alpha) : IM_COL32(86, 232, 184, alpha);
            if (p.radius_meters > 0.f) {
                const float pixels_per_meter = data.minimap_centered
                    ? minimap_centered_pixels_per_meter * data.minimap_zoom * hud_scale
                    : static_cast<float>(190.0 * minimap_fixed_fraction * hud_scale * data.minimap_zoom / 1.5 * scale_u_);
                const float area_px = p.radius_meters * pixels_per_meter;
                dl->AddCircleFilled(pt, area_px, highlight_u32(36), 32);
                dl->AddCircle(pt, area_px * (0.65f + 0.5f * phase), col, 32, 1.5f * scale);
            } else {
                dl->AddCircle(pt, (4.f + 12.f * phase) * scale, col, 24, 1.6f * scale);
            }
        }
        for (const auto& m : data.markers) {
            const auto point = project(m.x, m.z);
            const bool clamped = point.clamped;
            const ImVec2 pt(mm_cx + point.x, mm_cy + point.y);
            const bool numbered = m.order > 0;
            // port: app/site/next/js/OkAdunfX.js:950 (f() circular minimap bot order dots) @91eb5be
            const float r_dot = (numbered ? 6.5f : 4.2f) * mm_scale;
            const ImU32 col = m.enemy ? highlight_u32(240) : IM_COL32(86, 232, 184, 240);
            if (clamped) {
                const float angle = std::atan2(point.y, point.x);
                const float tri = 6.f * scale * std::max(1.f, mm_scale * .7f);
                const ImVec2 tip(pt.x + std::cos(angle) * tri, pt.y + std::sin(angle) * tri);
                const ImVec2 left(pt.x + (-std::cos(angle) * tri * .8f - std::sin(angle) * tri * .8f),
                                  pt.y + (-std::sin(angle) * tri * .8f + std::cos(angle) * tri * .8f));
                const ImVec2 right(pt.x + (-std::cos(angle) * tri * .8f + std::sin(angle) * tri * .8f),
                                   pt.y + (-std::sin(angle) * tri * .8f - std::cos(angle) * tri * .8f));
                dl->AddTriangleFilled(tip, left, right, col);
                dl->AddTriangle(tip, left, right, IM_COL32(23, 36, 43, 255), 1.5f * scale);
            } else if (m.enemy) {
                draw_portrait_marker(pt, 9.5f * mm_scale, data.enemy_agent, data.enemy_color,
                                     highlight_u32(245), IM_COL32(15, 25, 35, 230), 245);
            } else {
                dl->AddCircleFilled(pt, r_dot + 1.2f * scale, IM_COL32(10, 12, 16, 200), 16);
                dl->AddCircleFilled(pt, r_dot, col, 16);
            }
            if (numbered) {
                const auto label = std::format("{}", m.order);
                draw_centered_text(dl, f_small, 9.5f * scale, pt,
                                   IM_COL32(255, 255, 255, 255), label.c_str());
            }
        }
    }

    // Top-center timer and score readouts, 22/28 pt in the UMG reference.
    const float top_center_y = 42.25f * scale;
    const int total_sec = std::max(0, static_cast<int>(std::floor(data.timer_seconds)));
    const auto timer_str = std::format("{}:{:02d}", total_sec / 60, total_sec % 60);
    draw_centered_text(dl, f_med, 28.f * scale, {cx, top_center_y}, IM_COL32(250, 251, 252, 250),
                       timer_str.c_str());

    if (data.waves) {
        const auto text = wave_hud_text(*data.waves);
        const bool done = data.waves->phase == av::sim::DrillWaves::Phase::done;
        const bool gap = data.waves->phase == av::sim::DrillWaves::Phase::gap;
        const float top = 100.f * scale, half = 70.f * scale;
        dl->AddRectFilled({cx - half, top}, {cx + half, top + 65.f * scale}, IM_COL32(9, 11, 15, 209));
        dl->AddRectFilled({cx - half, top}, {cx + half, top + 3.f * scale},
            done ? IM_COL32(93, 252, 176, 255) : gap ? IM_COL32(255, 255, 255, 128) : IM_COL32(255, 70, 85, 255));
        draw_centered_text(dl, f_small, 12.f * scale, {cx, top + 17.f * scale},
                           gap ? IM_COL32(255, 255, 255, 255) : IM_COL32(152, 161, 169, 255), text.label.c_str());
        draw_centered_text(dl, f_med, 26.f * scale, {cx, top + 43.f * scale},
                           done ? IM_COL32(93, 252, 176, 255) : IM_COL32(255, 255, 255, gap ? 179 : 255), text.value.c_str());
        if (!text.sub.empty()) draw_centered_text(dl, f_small, 11.f * scale,
            {cx, top + 76.f * scale}, IM_COL32(214, 217, 223, 255), text.sub.c_str());
    }

    if (data.show_scores) {
        const auto left_str = std::format("{}", data.left_score);
        draw_centered_text(dl, f_med, 22.f * scale, {cx - 145.0f * scale, top_center_y},
                           IM_COL32(246, 248, 250, 245), left_str.c_str());
        const auto right_str = std::format("{}", data.right_score);
        draw_centered_text(dl, f_med, 22.f * scale, {cx + 145.0f * scale, top_center_y},
                           IM_COL32(246, 248, 250, 245), right_str.c_str());
    }

    if (!data.dead) {
        // Bottom readouts: health right edge, armor shield left, ammo right edge.
        if (data.health) {
            const auto hp_str = std::format("{}", std::max(0, *data.health));
            draw_right_text(dl, f_big, 36.f * scale, {cx - 320.f * scale, readout_y},
                            *data.health <= 25 ? IM_COL32(255, 86, 98, 255) : IM_COL32(246, 248, 250, 250),
                            hp_str.c_str());
        }
        // Reyna overheal: health above 100, drawn as a magenta bonus beside the HP value
        // (reyna-hud.mjs .rh-hp b uses #ecc4ff on the same readout).
        if (data.overheal > 0.5f) {
            const auto oh_str = std::format("+{}", static_cast<int>(std::lround(data.overheal)));
            draw_right_text(dl, f_med, 22.f * scale, {cx - 372.f * scale, readout_y},
                            IM_COL32(236, 196, 255, 245), oh_str.c_str());
        }
        // Soul orb count and the soonest expiry, above the ability bar.
        if (data.soul_orbs > 0) {
            const auto orbs = std::format("{} SOUL ORB{}, {:.1f}s", data.soul_orbs,
                                          data.soul_orbs == 1 ? "" : "S",
                                          data.soul_soonest_seconds);
            draw_centered_text(dl, f_small, 12.f * scale,
                               {cx, abilities.charge_top - 26.f * scale},
                               IM_COL32(236, 196, 255, 245), orbs.c_str());
        }
        const float iso_top = abilities.icon_cy - abilities.icon_size * .5f;
        if (data.iso_orbs > 0) {
            const auto orbs = std::format("{} Focus orb{}, {:.1f}s", data.iso_orbs,
                                          data.iso_orbs == 1 ? "" : "s",
                                          data.iso_orb_soonest_seconds);
            draw_centered_text(dl, f_small, 12.f * scale,
                               {cx, iso_top - 32.f * scale},
                               IM_COL32(176, 212, 255, 245), orbs.c_str());
        }
        if (data.iso_shield) {
            draw_centered_text(dl, f_small, 12.f * scale,
                               {cx, iso_top - 16.f * scale},
                               IM_COL32(176, 212, 255, 245), "Shield");
        }
        if (data.health || data.armor) {
            const int armor_val = data.armor.value_or(0);
            const auto ar_str = std::format("{}", armor_val);
            const ImU32 ar_col = data.armor && armor_val > 0
                ? IM_COL32(236, 240, 244, 245)
                : IM_COL32(236, 233, 226, 110);
            // ArmorValue: DIN Next Medium 14, centered, padding left 0.4 and top -3 in an overlay
            // (a centered slot shifts by half of that). DIN Next is not shipped, so Bahnschrift is
            // drawn twice a third of a unit apart to get the Medium weight.
            const ImVec2 ar_pos{cx - 400.f * scale + 0.2f * scale, readout_y - 1.5f * scale};
            draw_centered_text(dl, f_small, 14.f * scale, ar_pos, ar_col, ar_str.c_str());
            draw_centered_text(dl, f_small, 14.f * scale, {ar_pos.x + 0.35f * scale, ar_pos.y}, ar_col,
                               ar_str.c_str());
        }

        // Ability key labels and ult points.
        for (int i = 0; i < 4; ++i) {
            const auto& slot = data.abilities[i];
            const float slot_cx = abilities.slot_cx(i);

            if (i == 3 && slot.max_charges > 1) {
                const int count = std::min(slot.max_charges, 8);
                const float pip_step = 8.5f * scale;
                const float pip_x0 = slot_cx - (count - 1) * pip_step * 0.5f;
                const float pip_y = abilities.pip_cy;
                const float pr = 2.6f * scale;
                for (int p = 0; p < count; ++p) {
                    const float px = pip_x0 + p * pip_step;
                    const bool lit = slot.available && p < slot.charges;
                    const ImU32 pcol = slot.active ? IM_COL32(86, 232, 184, 245)
                                     : lit ? IM_COL32(236, 242, 246, 235)
                                           : IM_COL32(120, 128, 138, 90);
                    const ImVec2 d[4] = {{px, pip_y - pr}, {px + pr, pip_y}, {px, pip_y + pr}, {px - pr, pip_y}};
                    dl->AddConvexPolyFilled(d, 4, pcol);
                }
            }

            draw_centered_text(dl, f_small, 10.f * scale,
                               {slot_cx, abilities.key_cy},
                               slot.available ? IM_COL32(230, 236, 242, 230) : IM_COL32(160, 168, 178, 120),
                               slot.key.c_str());
        }

        // Right ammo readout.
        if (data.is_melee) {
            draw_centered_text(dl, f_med, 28.f * scale,
                               {cx + 374.f * scale, readout_y},
                               IM_COL32(220, 226, 232, 210), "--");
        } else {
            const auto mag_str = std::format("{}", std::max(0, data.magazine));
            draw_right_text(dl, f_big, 36.f * scale,
                            {cx + 361.f * scale, readout_y},
                            IM_COL32(246, 248, 250, 250),
                            mag_str.c_str());
            const auto res_str = std::format("{}", std::max(0, data.reserve));
            draw_right_text(dl, f_small, 16.f * scale,
                            {cx + 416.f * scale, readout_y},
                            IM_COL32(220, 226, 234, 220), res_str.c_str());
        }

        // Right-edge weapon inventory column text, ornament fallback, keybind and diamond.
        for (std::size_t i = 0; i < data.weapons.size(); ++i) {
            const auto& slot = data.weapons[i];
            const auto& row = wcol.rows[i];
            const float row_alpha = (slot.equipped ? 1.0f : 0.45f) * wcol.column_alpha;
            const float content_top = row.top + wheel::pad_y * scale;
            if (!weapon_ornament_.view) {
                const int line_a = static_cast<int>(190.f * row_alpha);
                dl->AddLine({wcol.line_x, content_top}, {wcol.line_x, content_top + row.content_h},
                            IM_COL32(240, 244, 248, line_a), 1.5f * scale);
            }
            const auto* icon = find_weapon_icon(slot.weapon_id);
            const auto name_upper = upper_ascii(
                slot.display_name.empty() ? slot.weapon_id : slot.display_name);
            if (!icon) {
                const int text_a = static_cast<int>(235.f * row_alpha);
                draw_right_text(dl, f_med, wheel::name_px * scale,
                                {wcol.icon_right, content_top + row.icon_h * .5f},
                                IM_COL32(248, 250, 252, text_a), name_upper.c_str());
            }
            if (!slot.keybind.empty()) {
                const int key_a = static_cast<int>(235.f * row_alpha);
                draw_centered_text(dl, f_small, wheel::name_px * scale,
                                   {wcol.key_x, row.cy},
                                   IM_COL32(246, 248, 250, key_a), slot.keybind.c_str());
            }
            const float dr = 5.f * scale;
            const int d_a = static_cast<int>((slot.equipped ? 0.85f : 0.60f) * 255.f * wcol.column_alpha);
            const ImVec2 diamond[4]{
                {wcol.diamond_x, row.cy - dr},
                {wcol.diamond_x + dr, row.cy},
                {wcol.diamond_x, row.cy + dr},
                {wcol.diamond_x - dr, row.cy},
            };
            dl->AddConvexPolyFilled(diamond, 4, IM_COL32(255, 255, 255, d_a));

            if (slot.equipped) {
                const int name_a = static_cast<int>(0.75f * 255.f * wcol.column_alpha);
                float y = content_top + row.icon_h + wheel::pad_y * scale;
                if (icon) {
                    const float h = wheel::name_px * 1.2f * scale;
                    draw_right_text(dl, f_med, wheel::name_px * scale, {wcol.icon_right, y + h * .5f},
                                    IM_COL32(255, 255, 255, name_a), name_upper.c_str());
                    y += h;
                }
                if (!slot.skin_name.empty()) {
                    const auto skin_upper = upper_ascii(slot.skin_name);
                    const float h = wheel::skin_px * 1.2f * scale;
                    draw_right_text(dl, f_small, wheel::skin_px * scale, {wcol.icon_right, y + h * .5f},
                                    IM_COL32(255, 255, 255, name_a), skin_upper.c_str());
                }
            }
        }
    }

    if (!data.scoreboard.empty()) {
        // Layout and colors in 1080p UMG pixels from scoreboardPlayerCardAllyExtended3,
        // scoreboardPlayerCardEnemyExtended3 and scoreboardContent (UI/InGame/TacticalTabAndScoreboard):
        // UI_ScoreboardBacker2 (775x40) has baked column alpha bands matching the widget SizeBoxes:
        //   0..70   (71px, a=0.68): 40x40 portrait flush left + spacer
        //   71..240 (170px, a=0.56): nameContainer
        //   241..360 (120px, a=0.50): ultimateContainer / status
        //   361..480 (120px, a=0.30): kdaContainer
        //   481..630 (150px, a=0.50): weaponContainer (120) + armorContainer (30)
        //   631..720 (90px, a=0.30): moneyContainer (Score / Wins / HS %)
        //   721..775 (54px, a=0.50): pingContainer
        // Ally tint: 56DEC4 at 70% (self: dark slate base + 56DEC4 50% + 1px E9ED96 outline).
        // Enemy DefaultTeamColor: F05B57 at 55%. Header: 1E2328 60% over 1px white 50% bottomline
        // with 4x1 full-white LeftOverlay/RightOverlay end-caps.
        const auto& board = data.scoreboard;
        constexpr float panel_w = 775.f;
        constexpr float header_h = 26.f, team_h = 24.f, row_h = 40.f, row_gap = 1.f, gap_h = 8.f;
        constexpr float info_h = 24.f, info_row_h = 24.f, footer_h = 24.f;
        constexpr float pt = 4.f / 3.f; // UMG font points to 1080p pixels
        float inner_h = header_h + row_gap;
        for (std::size_t i = 0; i < board.teams.size(); ++i) {
            const auto& team = board.teams[i];
            if (!team.name.empty()) inner_h += team_h + row_gap;
            inner_h += static_cast<float>(team.rows.size()) * (row_h + row_gap);
            if (i + 1 < board.teams.size() || !board.info.empty() || !board.footer.empty())
                inner_h += gap_h;
        }
        if (!board.info.empty()) {
            inner_h += info_h + static_cast<float>(board.info.size()) * info_row_h;
            if (!board.footer.empty()) inner_h += gap_h;
        }
        if (!board.footer.empty()) inner_h += footer_h;
        const float unit = std::min({scale, width / (panel_w + 80.f), height / (inner_h + 40.f)});
        const float left = cx - panel_w * .5f * unit;
        const float right = left + panel_w * unit;
        const float top = (height - inner_h * unit) * .5f;
        const auto px = [&](float base) { return left + base * unit; };
        auto* regular = roster_regular_ ? roster_regular_ : f_small;
        auto* medium = roster_medium_ ? roster_medium_ : f_med;
        const auto rgba = [](std::uint32_t rgb, float alpha) {
            return IM_COL32((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff,
                            static_cast<int>(std::lround(std::clamp(alpha, 0.f, 1.f) * 255.f)));
        };
        const auto upper = [](std::string_view s) {
            std::string out(s);
            std::ranges::transform(out, out.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            return out;
        };
        constexpr std::uint32_t ink = 0xEDEDED, slate = 0x1E2328, self_gold = 0xE9ED96;
        constexpr std::uint32_t ally_tint = 0x56DEC4, enemy_tint = 0xF05B57;
        const ImU32 text = rgba(ink, 1.f);
        const ImU32 label = rgba(ink, .85f);
        const auto clipped_left = [&](ImFont* font, float size, float x, float cy, float x_end,
                                      ImU32 color, const std::string& value) {
            if (value.empty()) return;
            dl->PushClipRect({x, cy - size * 1.5f}, {x_end, cy + size * 1.5f}, true);
            dl->AddText(font, size, {x, cy - size * .55f}, color, value.c_str());
            dl->PopClipRect();
        };
        const auto image = [](const Sprite& sprite) {
            return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(sprite.view.Get()));
        };
        const auto draw_accent_rule = [&](float line_y) {
            dl->AddLine({left, line_y}, {right, line_y}, IM_COL32(255, 255, 255, 128), 1.f);
            dl->AddRectFilled({left, line_y}, {left + 4.f * unit, line_y + 1.f}, IM_COL32(255, 255, 255, 255));
            dl->AddRectFilled({right - 4.f * unit, line_y}, {right, line_y + 1.f}, IM_COL32(255, 255, 255, 255));
        };
        // Column coordinates aligned to UI_ScoreboardBacker2 (775px) baked bands.
        constexpr float name_x = 76.f, name_end = 238.f;
        constexpr float status_cx = 300.f;
        constexpr float kda_k = 384.f, kda_d = 420.f, kda_a = 456.f;
        constexpr float loadout_cx = 555.f, weapon_cx = 541.f, armor_cx = 615.f;
        constexpr float stat_cx = 675.f, ping_cx = 748.f;

        dl->AddRectFilled({left, top}, {right, top + inner_h * unit}, rgba(slate, .25f));

        float y = top;
        const float hdr_cy = y + header_h * unit * .5f;
        dl->AddRectFilled({left, y}, {right, y + header_h * unit}, rgba(slate, .6f));
        draw_accent_rule(y + header_h * unit);
        const float hdr_size = 9.f * pt * unit;
        clipped_left(medium, hdr_size, px(name_x), hdr_cy, px(name_end), label, "NAME");
        draw_centered_text(dl, medium, hdr_size, {px(kda_d), hdr_cy}, label, "KDA");
        draw_centered_text(dl, medium, hdr_size, {px(loadout_cx), hdr_cy}, label, "LOADOUT");
        const auto stat_hdr = upper(board.stat_label);
        draw_centered_text(dl, medium, hdr_size, {px(stat_cx), hdr_cy}, label, stat_hdr.c_str());
        draw_centered_text(dl, medium, hdr_size, {px(ping_cx), hdr_cy}, label, "PING");
        y += (header_h + row_gap) * unit;

        for (std::size_t ti = 0; ti < board.teams.size(); ++ti) {
            const auto& team = board.teams[ti];
            const std::uint32_t tint = team.tone == ScoreboardTeamTone::ally ? ally_tint
                : team.tone == ScoreboardTeamTone::enemy ? enemy_tint : ink;
            const float tint_alpha = team.tone == ScoreboardTeamTone::ally ? .7f
                : team.tone == ScoreboardTeamTone::enemy ? .55f : .35f;
            if (!team.name.empty()) {
                const float th = team_h * unit;
                dl->AddRectFilled({left, y}, {right, y + th}, rgba(slate, .5f));
                clipped_left(medium, 10.f * pt * unit, px(10), y + th * .5f, px(640), rgba(ink, .85f),
                             upper(team.name));
                if (team.score >= 0) {
                    const auto score = std::to_string(team.score);
                    draw_centered_text(dl, medium, 13.f * pt * unit, {px(ping_cx), y + th * .5f},
                                       rgba(tint, 1.f), score.c_str());
                }
                y += (team_h + row_gap) * unit;
            }
            for (const auto& row : team.rows) {
                const float rh = row_h * unit;
                const float cy = y + rh * .5f;
                // Dead players keep UI_ScoreboardBacker2 bands but switch to dark charcoal.
                // Self row sits over a dark slate base with 50% ally teal and a 1px E9ED96 border.
                if (row.self && row.alive)
                    dl->AddRectFilled({left, y}, {right, y + rh}, rgba(slate, .45f));
                const ImU32 backer = !row.alive ? rgba(slate, .82f)
                    : row.self ? rgba(tint, .5f)
                    : rgba(tint, tint_alpha);
                if (scoreboard_backer_.view)
                    dl->AddImage(image(scoreboard_backer_), {left, y}, {right, y + rh}, {0.f, 0.f},
                                 {1.f, 1.f}, backer);
                else
                    dl->AddRectFilled({left, y}, {right, y + rh},
                                      row.alive ? rgba(tint, tint_alpha * .45f) : rgba(slate, .45f));

                if (const auto* sprite = scoreboard_portrait(row.agent, row.agent_color)) {
                    const int shade = row.alive ? 255 : 120;
                    dl->AddImage(image(*sprite), {left, y}, {left + rh, y + rh},
                                 {0.f, 0.f}, {1.f, 1.f}, IM_COL32(shade, shade, shade, 255));
                }
                if (row.self)
                    dl->AddRect({left, y}, {right, y + rh}, rgba(self_gold, 1.f), 0.f, 0, 1.f);
                else if (row.selected)
                    dl->AddRect({left, y}, {right, y + rh}, rgba(ink, .9f), 0.f, 0, 1.5f * unit);

                const float alpha = row.alive ? 1.f : .8f;
                const ImU32 row_text = rgba(ink, alpha);
                const float name_size = 11.5f * pt * unit;
                clipped_left(medium, name_size, px(name_x), cy, px(name_end), row_text, row.name);
                if (!row.status.empty())
                    draw_centered_text(dl, regular, 9.5f * pt * unit, {px(status_cx), cy},
                                       rgba(ink, .75f * alpha), row.status.c_str());
                const auto cell = [](int value) {
                    return value < 0 ? std::string("-") : std::to_string(value);
                };
                const float stat_size = 11.f * pt * unit;
                for (const auto& [x, value] : {std::pair{kda_k, cell(row.kills)},
                                               std::pair{kda_d, cell(row.deaths)},
                                               std::pair{kda_a, cell(row.assists)}})
                    draw_centered_text(dl, medium, stat_size, {px(x), cy}, row_text, value.c_str());
                draw_centered_text(dl, medium, stat_size, {px(stat_cx), cy}, row_text, row.stat.c_str());

                std::string weapon_id = row.loadout;
                std::ranges::transform(weapon_id, weapon_id.begin(),
                                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto icon = weapon_icons_.find(weapon_id);
                if (icon != weapon_icons_.end() && icon->second.view && icon->second.height) {
                    const float box_w = 104.f * unit, box_h = 26.f * unit;
                    const float aspect = static_cast<float>(icon->second.width) /
                                         static_cast<float>(icon->second.height);
                    const float w = std::min(box_w, box_h * aspect);
                    const float h = w / aspect;
                    const float wx = row.armor > 0 ? px(weapon_cx) : px(loadout_cx);
                    dl->AddImage(image(icon->second), {wx - w * .5f, cy - h * .5f},
                                 {wx + w * .5f, cy + h * .5f}, {0.f, 0.f}, {1.f, 1.f}, row_text);
                } else {
                    draw_centered_text(dl, regular, 10.f * pt * unit, {px(loadout_cx), cy}, row_text,
                                       row.loadout.c_str());
                }
                if (row.armor > 0 && armor_shield_outline_.view) {
                    const float sw = 16.f * unit, sh = 18.f * unit;
                    const ImVec2 p0{px(armor_cx) - sw * .5f, cy - sh * .5f};
                    const ImVec2 p1{px(armor_cx) + sw * .5f, cy + sh * .5f};
                    if (armor_shield_fill_.view) {
                        const float fill_frac = row.armor > 25 ? 1.f : .55f;
                        const float y0 = p1.y - sh * fill_frac;
                        dl->AddImage(image(armor_shield_fill_), {p0.x, y0}, p1,
                                     {0.f, 1.f - fill_frac}, {1.f, 1.f}, row_text);
                    }
                    dl->AddImage(image(armor_shield_outline_), p0, p1, {0.f, 0.f}, {1.f, 1.f}, row_text);
                }
                draw_centered_text(dl, regular, 9.5f * pt * unit, {px(ping_cx), cy}, row_text,
                                   row.ping.c_str());
                y += (row_h + row_gap) * unit;
            }
            if (ti + 1 < board.teams.size() || !board.info.empty() || !board.footer.empty())
                y += gap_h * unit;
        }

        if (!board.info.empty()) {
            const float ih = info_h * unit;
            dl->AddRectFilled({left, y}, {right, y + ih}, rgba(slate, .6f));
            draw_accent_rule(y + ih);
            clipped_left(medium, 9.5f * pt * unit, px(10), y + ih * .5f, px(760), label, "SESSION");
            y += ih;
            for (const auto& info : board.info) {
                const float rh = info_row_h * unit;
                dl->AddRectFilled({left, y}, {right, y + rh}, rgba(slate, .38f));
                dl->AddLine({left, y + rh}, {right, y + rh}, rgba(ink, .08f), 1.f);
                clipped_left(regular, 9.f * pt * unit, px(10), y + rh * .5f, px(170), rgba(ink, .65f), info.label);
                clipped_left(medium, 10.f * pt * unit, px(180), y + rh * .5f, px(763), text, info.value);
                y += rh;
            }
            if (!board.footer.empty()) y += gap_h * unit;
        }
        if (!board.footer.empty()) {
            const float fh = footer_h * unit;
            dl->AddRectFilled({left, y}, {right, y + fh}, rgba(slate, .6f));
            draw_accent_rule(y);
            draw_centered_text(dl, regular, 9.f * pt * unit, {cx, y + fh * .5f}, label,
                               board.footer.c_str());
            y += fh;
        }
    }
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(previous);
}

} // namespace aimval
