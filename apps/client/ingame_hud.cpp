#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ingame_hud.hpp"
#include "av/core/player_name.hpp"
#include "map_use_prompt.hpp"
#include "match_chat_settings.hpp"
#include "draw_name.hpp"
#include "minimap_math.hpp"
#include "minimap_site_label.hpp"
#include "shader_once.hpp"
#include "weapon_wheel_layout.hpp"
#include "../../game/screens/equipment_icons.hpp"
#include "../installer_common/theme.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/json.hpp"
#include "av/net/duel_agents.hpp"

#include <d3dcompiler.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <span>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace aimval {

// port: app/site/local/wave-hud.mjs:30-44 @91eb5be
MatchTitle wave_hud_text(const av::sim::DrillWaves& w)
{
    using Phase = av::sim::DrillWaves::Phase;
    using Kind = MatchTitleKind;
    if (w.phase == Phase::done) return {Kind::waves_cleared, "All waves cleared"};
    const auto wave = std::format("{}/{}", w.wave, w.waves);
    if (w.phase == Phase::gap) {
        const auto seconds = w.next > 0 ? std::format("{:.1f} s", w.next) : std::string{};
        if (w.group > 1)
            return {Kind::next_group, std::format("Next group {}/{}", w.group, w.groups),
                    (seconds.empty() ? "" : seconds + "   ") + "Wave " + wave};
        auto detail = seconds;
        if (w.plays > 1) {
            if (!detail.empty()) detail += "   ";
            detail += std::format("Play {}/{}", w.play, w.plays);
        }
        return {w.first ? Kind::first_wave : Kind::next_wave,
                (w.first ? "First wave " : "Next wave ") + wave, std::move(detail)};
    }
    std::string sub;
    const auto add = [&](std::string text) { if (!sub.empty()) sub += "   "; sub += text; };
    if (w.groups > 1) add(std::format("Group {}/{}", w.group, w.groups));
    if (w.plays > 1) add(std::format("Play {}/{}", w.play, w.plays));
    if (w.round > 1) add(std::format("Round {}", w.round));
    return {Kind::wave, "Wave " + wave, std::move(sub)};
}

std::vector<std::string_view> wrap_chat_text(ImFont& font, float size,
                                            float width, std::string_view text, bool trim_wrap_space)
{
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const auto* end = font.CalcWordWrapPositionA(size / font.FontSize, text.data(),
                                                   text.data() + text.size(), width);
        auto count = std::max<std::size_t>(1, end - text.data());
        // ImGui can return one byte when even the first glyph exceeds the width.
        while (count < text.size() && (static_cast<unsigned char>(text[count]) & 0xC0) == 0x80)
            ++count;
        lines.push_back(text.substr(0, count));
        text.remove_prefix(count);
        while (trim_wrap_space && text.starts_with(' ')) text.remove_prefix(1);
    }
    return lines;
}

namespace {

constexpr std::array<float, 4> ability_mint{0x5F / 255.f, 0xEE / 255.f, 0xB8 / 255.f, 1.f};
constexpr std::array<float, 4> ability_white{1.f, 1.f, 1.f, 1.f};
constexpr std::array<float, 4> ability_blank{1.f, 1.f, 1.f, 0.498039f};

constexpr ImU32 ultimate_pip_color(const AbilitySlotHud& slot, int point)
{
    if (slot.active || (slot.available && slot.charges >= slot.max_charges))
        return IM_COL32(0x5F, 0xEE, 0xB8, 255);
    return point < slot.charges ? IM_COL32(0xA4, 0xF8, 0xDE, 255) : IM_COL32(255, 255, 255, 128);
}

static_assert(ultimate_pip_color({2, 5, false}, 1) == IM_COL32(0xA4, 0xF8, 0xDE, 255));
static_assert(ultimate_pip_color({2, 5, false}, 2) == IM_COL32(255, 255, 255, 128));
static_assert(ultimate_pip_color({5, 5, true}, 4) == IM_COL32(0x5F, 0xEE, 0xB8, 255));
static_assert(ultimate_pip_color({0, 5, false, true}, 4) == IM_COL32(0x5F, 0xEE, 0xB8, 255));

using Microsoft::WRL::ComPtr;
namespace theme = av::installer::theme;


constexpr ImU32 hud_color(COLORREF color, int alpha = 255)
{
    return color | static_cast<ImU32>(alpha) << 24;
}

#include "match_title_draw.inc"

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

MatchTitle drill_match_title(const IngameHudData& data)
{
    using Kind = MatchTitleKind;
    if (data.special && data.special->isoDuel) {
        const auto& s = *data.special;
        const bool pre = s.isoSeconds < s.isoDropAt;
        const double secs = pre ? s.isoDropAt - s.isoSeconds
                                : std::max(0.0, s.isoTimeout - s.isoSeconds);
        return {pre ? Kind::covers_drop : Kind::duel, pre ? "Covers drop" : "Duel",
                std::format("{:.1f} s", secs)};
    }
    if (data.waves) return wave_hud_text(*data.waves);
    return {};
}

// Counter Raze hold dot, ported from hold-dot-display.mjs.
void draw_hold_dot(ImDrawList& draw, const IngameHudData& data, ImVec2 center)
{
    if (!data.special) return;
    const auto& s = *data.special;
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
        float4 xform; // cos(angle), sin(angle), flip sign, sample center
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
        const float2 sprite_uv = float2(xform.z < 0.0 ? (1.0 - uv[id].x) : uv[id].x, uv[id].y);
        output.uv = lerp(sprite_uv, float2(0.5, 0.5), xform.w);
        return output;
    }
    float4 ps(Vertex vertex) : SV_TARGET {
        return tex.Sample(samp, vertex.uv) * tint;
    }
)";

constexpr char sprite_instance_shader[] = R"(
    Texture2D tex : register(t0);
    SamplerState samp : register(s0);
    struct Instance {
        float4 rect : INSTANCE_RECT;
        float4 tint : INSTANCE_TINT;
        float4 xform : INSTANCE_XFORM;
    };
    struct Vertex {
        float4 position : SV_POSITION;
        float2 uv : TEXCOORD0;
        nointerpolation float4 tint : COLOR0;
    };
    Vertex vs(uint id : SV_VertexID, Instance inst) {
        const float2 corner[4] = {
            float2(-1,  1), float2(1,  1),
            float2(-1, -1), float2(1, -1)
        };
        const float2 uv[4] = {
            float2(0, 0), float2(1, 0),
            float2(0, 1), float2(1, 1)
        };
        const float2 local = corner[id] * inst.rect.zw;
        const float2 rotated = float2(
            local.x * inst.xform.x - local.y * inst.xform.y,
            local.x * inst.xform.y + local.y * inst.xform.x);
        Vertex output;
        output.position = float4(inst.rect.xy + rotated, 0, 1);
        const float2 sprite_uv = float2(inst.xform.z < 0.0 ? (1.0 - uv[id].x) : uv[id].x, uv[id].y);
        output.uv = lerp(sprite_uv, float2(0.5, 0.5), inst.xform.w);
        output.tint = inst.tint;
        return output;
    }
    float4 ps(Vertex vertex) : SV_TARGET {
        return tex.Sample(samp, vertex.uv) * vertex.tint;
    }
)";

static_assert(minimap_sight_samples == 128);
constexpr char minimap_shader[] = R"(
    cbuffer Minimap : register(b0) {
        float4 rect;      // xy center NDC, zw half-size NDC
        float4 player_uv; // xy player uv, zw cos/sin of map rotation
        float4 scale_uv;  // x UV radius, yz facing, w cone radius
        float4 mode;      // x fixed layout, yz cone origin (local), w cones on
        float4 sight;     // local to world scaling x/z, yaw, half angle
        float4 reach[32];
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

        const float inside = all(uv >= 0) && all(uv <= 1) ? 1.0 : 0.0;
        const float map_mask = saturate(map_col.a * inside);
        const float map_alpha = map_mask * .9;
        const float backing = 0.64 * (1.0 - smoothstep(.2, 1.0, r));
        const float alpha = map_alpha + backing * (1.0 - map_alpha);
        float4 out_col = float4(saturate(map_col.rgb * 1.3) * map_alpha / max(alpha, .001), alpha);
        const float2 from_player = vertex.local - mode.yz;
        const float forward = dot(from_player, scale_uv.yz);
        const float side = from_player.x * scale_uv.z - from_player.y * scale_uv.y;
        const float dist = length(from_player);
        if (mode.w > 0.5 && map_mask > 0.05 && dist < scale_uv.w && forward > 0.0 &&
            abs(side) < forward * 0.55) {
            const float2 world = float2(dot(from_player, float2(cos_y, sin_y)),
                                        dot(from_player, float2(-sin_y, cos_y))) * sight.xy;
            const float2 axis = -float2(sin(sight.z), cos(sight.z));
            const float angle = atan2(dot(world, float2(axis.y, -axis.x)), dot(world, axis));
            if (abs(angle) < sight.w) {
                const float sample = (angle / sight.w * .5 + .5) * 127.0;
                const uint lo = (uint)sample;
                const uint hi = min(lo + 1, 127u);
                // Keep the fade inside the shortest sampled ray, including at discontinuities.
                const float limit = min(reach[lo / 4][lo % 4], reach[hi / 4][hi % 4]);
                const float remaining = limit - length(world);
                const float wall_soft = smoothstep(0.0, max(length(sight.xy) * .012, .01), remaining);
                const float side_soft = smoothstep(0.0, .015, forward * .55 - abs(side));
                const float edge_soft = smoothstep(scale_uv.w, scale_uv.w * 0.88, dist);
                const float cone_a = 0.42 * wall_soft * side_soft * edge_soft * smoothstep(0.05, 0.35, map_mask);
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
    require(av::client::compile_shader_once(source, size, label, entry, profile,
                       D3DCOMPILE_OPTIMIZATION_LEVEL3, &code, nullptr),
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

template<class Key, class Query, class Format>
void draw_cached_text(ImDrawList* dl, ImFont* font, float size, ImVec2 anchor,
                      ImU32 color, bool right, HudLabelCache<Key>& cache, const Query& key,
                      Format&& format, HudWorkStats& stats)
{
    const auto& value = cache.get(key, font, size, std::forward<Format>(format),
        [&](const std::string& text) {
            const auto dim = font->CalcTextSizeA(size, FLT_MAX, 0.f, text.c_str());
            return std::array{dim.x, dim.y};
        }, &stats);
    const ImVec2 pos(anchor.x - value.extent[0] * (right ? 1.f : .5f),
                     anchor.y - value.extent[1] * .5f);
    dl->AddText(font, size, {pos.x + 1.f, pos.y + 1.f}, IM_COL32(0, 0, 0, 175), value.text.c_str());
    dl->AddText(font, size, pos, color, value.text.c_str());
}

const auto integer_label = [](int value) { return std::format("{}", value); };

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

    sprite_batch_.reserve(128);
    wheel_icons_.reserve(8);
    // Keep the old shader/CB for device failures and native A/B comparison.
    // Both paths use the same ordered sprite plan and pixel shader math.
    const auto* legacy = std::getenv("AIMVAL_HUD_SPRITE_LEGACY");
    if (!legacy || std::string_view(legacy) != "1") {
        try {
            const auto ivs = compile(sprite_instance_shader, sizeof(sprite_instance_shader) - 1,
                                     "vs", "vs_5_0", "hud_sprite_instance_vs");
            const auto ips = compile(sprite_instance_shader, sizeof(sprite_instance_shader) - 1,
                                     "ps", "ps_5_0", "hud_sprite_instance_ps");
            require(device->CreateVertexShader(ivs->GetBufferPointer(), ivs->GetBufferSize(), nullptr, &instance_vs_),
                    "Create HUD instance VS");
            require(device->CreatePixelShader(ips->GetBufferPointer(), ips->GetBufferSize(), nullptr, &instance_ps_),
                    "Create HUD instance PS");
            const D3D11_INPUT_ELEMENT_DESC elements[] = {
                {"INSTANCE_RECT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
                    static_cast<UINT>(offsetof(SpriteConstants, rect)), D3D11_INPUT_PER_INSTANCE_DATA, 1},
                {"INSTANCE_TINT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
                    static_cast<UINT>(offsetof(SpriteConstants, tint)), D3D11_INPUT_PER_INSTANCE_DATA, 1},
                {"INSTANCE_XFORM", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
                    static_cast<UINT>(offsetof(SpriteConstants, xform)), D3D11_INPUT_PER_INSTANCE_DATA, 1}
            };
            require(device->CreateInputLayout(elements, 3, ivs->GetBufferPointer(), ivs->GetBufferSize(),
                                              &instance_layout_), "Create HUD instance layout");
        } catch (const std::exception&) {
            instance_vs_.Reset();
            instance_ps_.Reset();
            instance_layout_.Reset();
        }
    }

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
    std::filesystem::path chat_body_font, emoji_font, system_fonts;
    if (const auto* windows = std::getenv("WINDIR")) {
        const auto bahn = std::filesystem::path(windows) / "Fonts/bahnschrift.ttf";
        const auto arial = std::filesystem::path(windows) / "Fonts/arialbd.ttf";
        const auto font_path = std::filesystem::exists(bahn) ? bahn : arial;
        if (std::filesystem::exists(font_path)) {
            font_big_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), 48.f);
            font_med_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), 32.f);
            font_small_ = io.Fonts->AddFontFromFileTTF(font_path.string().c_str(), 18.f);
            if (font_small_) chat_body_font = font_path;
        }
        system_fonts = std::filesystem::path(windows) / "Fonts";
        emoji_font = system_fonts / "seguiemj.ttf";
    }
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Regular.ttf"))
        roster_regular_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 18.f);
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Medium.ttf"))
        roster_medium_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 18.f);
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Medium.ttf")) {
        vitals_big_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 64.f);
        vitals_small_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 28.f);
    }
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Regular.ttf"))
        vitals_reserve_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 28.f);
    if (const auto path = layers_.resolve("ui/fonts/Roboto-Bold.ttf"))
        killfeed_numeral_font_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 16.f);
    auto title_path = layers_.resolve("ui/fonts/Tungsten-Bold.otf");
    if (!title_path) title_path = layers_.resolve("ui/fonts/Roboto-Bold.ttf");
    if (title_path)
        title_font_ = io.Fonts->AddFontFromFileTTF(title_path->string().c_str(), 64.f);
    if (const auto path = layers_.resolve("ui/fonts/DINNext_Bold.ttf"))
        use_key_font_ = io.Fonts->AddFontFromFileTTF(path->string().c_str(), 20.f);
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    auto* names = roster_medium_ ? roster_medium_ : font_small_;
    constexpr float name_size = 18.f;
    if (names && !system_fonts.empty()) {
        ImFontConfig merge;
        merge.MergeMode = true;
        merge.DstFont = names;
        static constexpr ImWchar latin_and_cyrillic[]{0x0020, 0x024f, 0x0400, 0x052f, 0};
        const auto add = [&](const wchar_t* file, const ImWchar* ranges) {
            const auto font = system_fonts / file;
            if (std::filesystem::is_regular_file(font))
                (void)io.Fonts->AddFontFromFileTTF(font.string().c_str(), name_size, &merge, ranges);
        };
        add(L"segoeui.ttf", latin_and_cyrillic);
        add(L"YuGothM.ttc", io.Fonts->GetGlyphRangesJapanese());
        add(L"malgun.ttf", io.Fonts->GetGlyphRangesKorean());
    }
    std::error_code emoji_error;
    if (std::filesystem::is_regular_file(emoji_font, emoji_error)) {
        auto* history = chat_body_font.empty() ? nullptr :
            io.Fonts->AddFontFromFileTTF(chat_body_font.string().c_str(), name_size);
        ImFontConfig fallback;
        fallback.SizePixels = name_size;
        if (!history) history = io.Fonts->AddFontDefault(&fallback);
        chat_emoji_glyphs_ = build_chat_emoji_atlas(*io.Fonts, *history, name_size, emoji_font, names);
        if (chat_emoji_glyphs_.any()) chat_history_font_ = history;
        if (names) name_emoji_glyphs_ = chat_emoji_glyphs_;
    }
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

bool IngameHud::load_sprite(const std::filesystem::path& rel, Sprite& out, bool killfeed_portrait)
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
    const auto upload = [&](const std::uint8_t* pixels, auto& view) {
        const D3D11_SUBRESOURCE_DATA init{pixels, mip.width * 4, 0};
        ComPtr<ID3D11Texture2D> tex;
        require(device_->CreateTexture2D(&desc, &init, &tex), "Create HUD sprite texture");
        require(device_->CreateShaderResourceView(tex.Get(), nullptr, &view), "Create HUD sprite SRV");
    };
    upload(mip.bytes.data(), out.view);
    (void)killfeed_portrait;
    out.width = mip.width;
    out.height = mip.height;
    return true;
}

void IngameHud::load_sprites()
{
    (void)load_sprite("ui/hud/ammo_icon.png", ammo_icon_);
    (void)load_sprite("ui/hud/assist/icon.png", assist_icon_);
    (void)load_sprite("ui/hud/title/ornament.png", title_ornament_);
    (void)load_sprite("ui/hud/low_state_bg.png", low_state_);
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
    (void)load_sprite("ui/hud/deathmatch/TX_FFA_MiddleOrientation.png", dm_center_frame_);
    (void)load_sprite("ui/hud/deathmatch/TX_ammo_health_container.png", dm_timer_bracket_);
    (void)load_sprite("ui/hud/deathmatch/TX_FFAPC_BG.png", dm_card_background_);
    (void)load_sprite("ui/hud/deathmatch/TX_HUD_CombatReport_BarGradiant.png", dm_card_gradient_);
    (void)load_sprite("ui/hud/deathmatch/TX_Loading_4pixel.png", dm_score_progress_);
    (void)load_sprite("ui/hud/frames/timer_center.png", timer_center_);
    (void)load_sprite("ui/hud/frames/armor_shield_outline.png", armor_shield_outline_);
    (void)load_sprite("ui/hud/frames/armor_shield_fill.png", armor_shield_fill_);
    (void)load_sprite("ui/hud/frames/healthbar.png", healthbar_);
    (void)load_sprite("ui/hud/frames/armor_icon.png", armor_icon_);
    static constexpr std::array<const char*, 9> portrait_names{
        "jett", "neon", "chamber", "reyna", "kayo", "bot", "iso", "raze", "hush"};
    for (std::size_t i = 0; i < portrait_names.size(); ++i) {
        if (!load_sprite(
                std::format("ui/hud/portraits/{}.png", portrait_names[i]),
                portraits_[i]) && i == 8) {
            (void)load_sprite("local/loading/faces/hush.png", portraits_[i]);
        }
    }
    for (std::size_t i = 0; i < kayo_colors_.size(); ++i) {
        (void)load_sprite(agent_portrait_texture("vulcan", static_cast<int>(i)).substr(1), kayo_colors_[i], true);
    }
    (void)load_sprite("ui/hud/frames/weapon_ornament.png", weapon_ornament_);
    (void)load_sprite("ui/hud/frames/scoreboard_backer.png", scoreboard_backer_);
    {
        std::array<std::uint8_t, 256 * 4> plate;
        plate.fill(255);
        for (unsigned x = 0; x < 256; ++x) {
            plate[x * 4 + 3] = static_cast<std::uint8_t>(
                killfeed::plate_alpha((static_cast<float>(x) + .5f) / 256.f) * 255.f + .5f);
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 256;
        desc.Height = desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        const D3D11_SUBRESOURCE_DATA init{plate.data(), static_cast<UINT>(plate.size()), 0};
        ComPtr<ID3D11Texture2D> texture;
        require(device_->CreateTexture2D(&desc, &init, &texture), "Create killfeed plate");
        require(device_->CreateShaderResourceView(texture.Get(), nullptr, &killfeed_plate_.view),
                "Create killfeed plate SRV");
    }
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
    for (const auto& agent : av::net::duel_agents) {
        auto& icons = ability_icons_[agent.id];
        for (std::size_t i = 0; i < ability_icon_slots.size(); ++i)
            (void)load_sprite(ability_icon_path(agent.id, ability_icon_slots[i]), icons[i]);
    }
    auto& raze_icons = ability_icons_.at("raze");
    if (!raze_icons[1].view) (void)load_sprite("local/raze-icons/satchel.png", raze_icons[1]);
    if (!raze_icons[3].view) (void)load_sprite("local/raze-icons/showstopper.png", raze_icons[3]);
}

const IngameHud::Sprite* IngameHud::killfeed_portrait(const std::string& agent, int color)
{
    if (agent.empty()) return nullptr;
    if ((agent == "vulcan" || agent == "kayo") && color >= 0 && color < static_cast<int>(kayo_colors_.size()) &&
        kayo_colors_[static_cast<std::size_t>(color)].view) {
        return &kayo_colors_[static_cast<std::size_t>(color)];
    }
    const std::string id = agent == "vulcan" ? std::string("kayo") : agent;
    auto it = killfeed_portraits_.find(id);
    if (it == killfeed_portraits_.end()) {
        Sprite sprite;
        if (!load_sprite(std::format("ui/hud/killfeed/portraits/{}.png", id), sprite, true)) {
            (void)load_sprite(std::format("ui/hud/portraits/{}.png", id), sprite, true);
        }
        it = killfeed_portraits_.emplace(id, std::move(sprite)).first;
    }
    return it->second.view ? &it->second : nullptr;
}

const IngameHud::Sprite* IngameHud::scoreboard_portrait(const std::string& agent, int color)
{
    if (agent.empty()) return nullptr;
    std::string id = agent;
    std::ranges::transform(id, id.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (id == "vulcan") {
        const auto& sprite = kayo_colors_[std::clamp(color, 0, 7)];
        return sprite.view ? &sprite : nullptr;
    }
    const auto path = agent_portrait_texture(id, color);
    if (path.empty()) return nullptr;
    auto it = scoreboard_portraits_.find(path);
    if (it == scoreboard_portraits_.end()) {
        Sprite sprite;
        (void)load_sprite(path.substr(1), sprite);
        it = scoreboard_portraits_.emplace(path, std::move(sprite)).first;
    }
    return it->second.view ? &it->second : nullptr;
}

// Layout in 1080p pixels from KillCalloutHUDElement, KillFeedRow, KillFeed_Participant and
// WBP_KillFeedRow_Base: rows are 34 high with 5 between them, portraits 68x34, weapon icons fit a
// 130x24 box, headshot and wallbang icons 24x24, names at most 160 wide. The first row starts 66 above
// 15 percent of the screen height. The source blurs the scene behind a row above low UI quality only. The killer sits on the left with the weapon and
// kill icons after the name, the victim mirrored on the right.
static std::string display_player_name(std::string_view name, const ChatEmojiGlyphs& glyphs)
{
    if (glyphs.none()) return std::string(name);
    std::string display;
    while (!name.empty()) {
        const auto before = name;
        char32_t scalar{};
        if (!av::read_player_name_scalar(name, scalar)) break;
        const auto emoji = std::ranges::find(chat_emoji_codepoints, static_cast<int>(scalar));
        if (emoji == chat_emoji_codepoints.end() || !glyphs.test(emoji - chat_emoji_codepoints.begin())) {
            append_chat_literal(display, before.substr(0, before.size() - name.size()));
            continue;
        }
        display += "\xEE\x80";
        display += static_cast<char>(0x80 + (emoji - chat_emoji_codepoints.begin()));
    }
    return display;
}

void IngameHud::draw_killfeed(ImDrawList* dl, ImFont* font, const IngameHudData& data,
                              unsigned width, unsigned height, float scale, double now)
{
    if (data.killfeed.empty() || !font || width == 0 || height == 0) return;
    constexpr float row_h = 34.f, row_gap = 5.f, right_margin = 20.f, anchor_y = .15f, anchor_top = -66.f;
    constexpr float portrait_w = 68.f, name_max = 160.f, text_px = 16.f, name_pad = 5.f, diamond_px = 24.f, diamond_out = 23.f;
    constexpr float arrow_w = 8.f, icon_px = 24.f, icon_pad = 5.f, weapon_max_w = 130.f;
    constexpr std::array<float, 3> self_accent{231.f / 255.f, 236.f / 255.f, 119.f / 255.f};
    const auto tex = [](const Sprite& sprite) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(sprite.view.Get()));
    };
    // Square portraits (Vulcan colors and agents without wide killfeed crops) draw a centered 2:1 band.
    const auto colored_kayo = [&](const std::string& agent, int color) {
        if ((agent == "vulcan" || agent == "kayo") && color >= 0 &&
            color < static_cast<int>(kayo_colors_.size()) &&
            kayo_colors_[static_cast<std::size_t>(color)].view) {
            return true;
        }
        const auto* sprite = killfeed_portrait(agent, color);
        return sprite && sprite->width > 0 && sprite->height > 0 && sprite->width == sprite->height;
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
            auto start = s.size() - 1;
            while (start && (static_cast<unsigned char>(s[start]) & 0xc0) == 0x80) --start;
            s.resize(start);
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
    float row_top = static_cast<float>(height) * anchor_y + anchor_top * scale;
    for (const auto& row : data.killfeed) {
        const float a = row.alpha;
        const float top = row_top + row.rise * scale;
        const float bottom = top + row_h * scale;
        row_top += (row_h + row_gap) * scale;

        const bool same_team = !data.free_for_all &&
            (row.killer_side == KillFeedSide::enemy) == (row.victim_side == KillFeedSide::enemy);
        const auto killer_colors = killfeed_participant_colors(row.killer_side, same_team);
        const auto victim_colors = killfeed_participant_colors(row.victim_side, same_team, true);
        const auto killer_name = fit_name(display_player_name(row.killer_name, name_emoji_glyphs_));
        const auto victim_name = fit_name(display_player_name(row.victim_name, name_emoji_glyphs_));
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
        const float killer_w = (portrait_w + name_pad) * scale + text_width(killer_name) + icons_w;
        const float victim_w = (portrait_w + name_pad) * scale + text_width(victim_name);
        const float arrow = arrow_w * scale;
        const float left = right_edge - (killer_w + arrow + victim_w);
        const float arrow_x = left + killer_w;
        const float victim_x = arrow_x + arrow;
        const int plate_alpha = static_cast<int>(std::clamp(a, 0.f, 1.f) * 255.f + .5f);

        // BGGradient: the participant's primary color, clear at the outer edge. ArrowRight is solid.
        const ImU32 kp = color(killer_colors.primary, a), vp = color(victim_colors.primary, a);
        dl->AddImage(tex(killfeed_plate_), {left, top}, {arrow_x, bottom}, {0, 0}, {1, 1}, kp);
        dl->AddRectFilled({arrow_x, top}, {victim_x, bottom}, vp);
        dl->AddImage(tex(killfeed_plate_), {victim_x, top}, {right_edge, bottom}, {1, 0}, {0, 1}, vp);

        const auto portrait_at = [&](const std::string& agent, int variant, KillFeedSide side,
                                     ImVec2 p0, ImVec2 p1, bool mirrored, std::optional<ImU32> backing) {
            const auto* sprite = killfeed_portrait(agent, variant);
            if (!sprite) return;
            const bool cropped = colored_kayo(agent, variant);
            const ImVec2 uv0{mirrored ? 1.f : 0.f, cropped ? .25f : 0.f};
            const ImVec2 uv1{mirrored ? 0.f : 1.f, cropped ? .75f : 1.f};
            if (backing && sprite->backing) {
                const auto fill = static_cast<ImTextureID>(
                    reinterpret_cast<std::uintptr_t>(sprite->backing.Get()));
                dl->AddImage(fill, p0, p1, uv0, uv1, killfeed_me_border(side) ? color(self_accent, a)
                                                                      : *backing);
            }
            dl->AddImage(tex(*sprite), p0, p1, uv0, uv1, IM_COL32(255, 255, 255, plate_alpha));
        };

        // Self marker: accent bar at the outer edge, top and bottom lines fading inward, diamond.
        const auto marker = [&](bool on_left, float x0, float x1, float y0, float y1, float diamond, float out) {
            const ImU32 on = color(self_accent, a), off = color(self_accent, 0.f);
            const float line = 2.f * scale;
            if (on_left) {
                dl->AddRectFilled({x0, y0}, {x0 + line, y1}, on);
                if (killfeed_gradient_.view) {
                    dl->AddImage(tex(killfeed_gradient_), {x0, y0}, {x1, y0 + line}, {0, 0}, {1, 1}, on);
                    dl->AddImage(tex(killfeed_gradient_), {x0, y1 - line}, {x1, y1}, {0, 0}, {1, 1}, on);
                } else {
                    dl->AddRectFilledMultiColor({x0, y0}, {x1, y0 + line}, on, off, off, on);
                    dl->AddRectFilledMultiColor({x0, y1 - line}, {x1, y1}, on, off, off, on);
                }
            } else {
                dl->AddRectFilled({x1 - line, y0}, {x1, y1}, on);
                if (killfeed_gradient_.view) {
                    dl->AddImage(tex(killfeed_gradient_), {x0, y0}, {x1, y0 + line}, {1, 0}, {0, 1}, on);
                    dl->AddImage(tex(killfeed_gradient_), {x0, y1 - line}, {x1, y1}, {1, 0}, {0, 1}, on);
                } else {
                    dl->AddRectFilledMultiColor({x0, y0}, {x1, y0 + line}, off, on, on, off);
                    dl->AddRectFilledMultiColor({x0, y1 - line}, {x1, y1}, off, on, on, off);
                }
            }
            if (killfeed_me_border_.view) {
                const float d = diamond * scale, cy = (y0 + y1) * .5f;
                const float overhang = out * scale;
                const float dx = on_left ? x0 - overhang : x1 + overhang - d;
                dl->AddImage(tex(killfeed_me_border_), {dx, cy - d * .5f}, {dx + d, cy + d * .5f},
                             on_left ? ImVec2(0.f, 0.f) : ImVec2(1.f, 0.f),
                             on_left ? ImVec2(1.f, 1.f) : ImVec2(0.f, 1.f), on);
            }
        };
        // Killer half: portrait, name, weapon, wallbang, headshot.
        float x = left;
        portrait_at(row.killer_agent, row.killer_color, row.killer_side,
                    {x, top}, {x + portrait_w * scale, bottom}, false, kp);
        x += portrait_w * scale;
        const float text_top = (top + bottom) * .5f - text_px * scale * .5f;
        const auto white = IM_COL32(255, 255, 255, plate_alpha);
        // PlayerNameWidget uses the Med12 style: plain white, no shadow or outline.
        draw_name(*dl, font, text_px * scale, {x, text_top}, white, killer_name, row.killer_gradient,
                  data.chat_view.settings.animate_names != 0, now);
        x += text_width(killer_name) + name_pad * scale;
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
        draw_name(*dl, font, text_px * scale, {victim_x + name_pad * scale, text_top}, white, victim_name,
                  row.victim_gradient, data.chat_view.settings.animate_names != 0, now);
        portrait_at(row.victim_agent, row.victim_color, row.victim_side,
                    {right_edge - portrait_w * scale, top}, {right_edge, bottom}, true, vp);
        if (killfeed_me_border(row.killer_side)) marker(true, left, arrow_x, top, bottom, diamond_px, diamond_out);
        if (killfeed_me_border(row.victim_side)) marker(false, victim_x, right_edge, top, bottom, diamond_px, diamond_out);

        // KillFeed_AssisterPortraits: a strip in the left overhang, level with the row's top. The killer's
        // color fades toward the row, and one border surrounds the strip when the local player assisted.
        if (!row.assisters.empty()) {
            const float step = killfeed::assist_width * scale;
            const float strip_left = left - step * static_cast<float>(row.assisters.size());
            const float strip_bottom = top + killfeed::assist_height * scale;
            dl->AddImage(tex(killfeed_plate_), {strip_left, top}, {left, strip_bottom}, {1, 0}, {0, 1}, kp);
            float assist_x = strip_left;
            for (const auto& assister : row.assisters) {
                portrait_at(assister.agent, assister.color, assister.side,
                            {assist_x, top}, {assist_x + step, strip_bottom}, false, std::nullopt);
                assist_x += step;
            }
            if (std::ranges::any_of(row.assisters, killfeed_me_border, &KillFeedAssister::side))
                marker(true, strip_left, left, top, strip_bottom, 16.f, 11.5f);
        }

        if (const char* label = killfeed::round_kill_numeral(row.round_kill_number); *label) {
            auto* numeral_font = killfeed_numeral_font_ ? killfeed_numeral_font_ : font;
            // KillNumberText sets 10 points and inherits the UTextBlock face.
            const float size = 10.f * (96.f / 72.f) * scale;
            const auto dim = numeral_font->CalcTextSizeA(size, FLT_MAX, 0.f, label);
            // The numeral and flame slots are bottom aligned in the row's left overhang.
            const ImVec2 center{left - std::max(12.f * scale, dim.x * .5f + 3.f * scale),
                                bottom - 8.f * scale};
            const ImVec2 pos{center.x - dim.x * .5f, center.y - dim.y * .5f};
            dl->AddText(numeral_font, size, pos, IM_COL32(255, 255, 255, plate_alpha), label);
        }

        // InAnim: the left participant's primary color fades out.
        if (row.flash > 0.f) {
            dl->AddRectFilled({left, top}, {right_edge, bottom}, color(killer_colors.primary, row.flash * a));
        }
    }
}

void IngameHud::set_map(std::string_view map_id, const av::assets::MapMinimap* drawn)
{
    auto& minimap = minimaps_.front();
    if (minimap.id == map_id) return;
    if (const auto found = std::ranges::find(minimaps_, map_id, &Minimap::id); found != minimaps_.end()) {
        std::rotate(minimaps_.begin(), found, found + 1);
        return;
    }
    std::rotate(minimaps_.begin(), minimaps_.end() - 1, minimaps_.end());
    minimap = {.id = std::string(map_id)};
    if (!supports_minimap(map_id)) {
        return;
    }
    try {
        av::assets::MapMinimap loaded;
        if (!drawn || drawn->map != map_id) {
            const auto pack_path = find_map_pack(root_, map_id);
            if (pack_path.empty()) {
                return;
            }
            loaded = av::assets::map_minimap(av::assets::read_pack(pack_path), minimap.id);
            drawn = &loaded;
        }
        if (const auto& mip = drawn->picture; !mip.bytes.empty()) {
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
            require(device_->CreateShaderResourceView(tex.Get(), nullptr, &minimap.texture),
                    "Create minimap SRV");
        }
        if (!drawn->layout.empty()) {
            const auto json = nlohmann::json::parse(drawn->layout, nullptr, false);
            if (!json.is_discarded() && json.contains("transform")) {
                const auto& t = json["transform"];
                minimap.scale_u = t.value("scaleU", 1.0);
                minimap.offset_u = t.value("offsetU", 0.0);
                minimap.scale_v = t.value("scaleV", 1.0);
                minimap.offset_v = t.value("offsetV", 0.0);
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
                        callout.site[0] = minimap_site_letter(id->get_ref<const std::string&>());
                    }
                    minimap.callouts.push_back(std::move(callout));
                }
            }
        }
    } catch (...) {
        minimap.texture.Reset();
    }
}

void IngameHud::draw_sprite(ID3D11DeviceContext*, const Sprite& sprite,
                            std::array<float, 4> rect_px, unsigned screen_w, unsigned screen_h,
                            std::array<float, 4> tint, float angle_rad, bool flip_x, bool sample_center)
{
    if (!sprite.view || screen_w == 0 || screen_h == 0) return;
    sprite_batch_.append(sprite.view.Get(),
        hud_sprite_instance(rect_px, screen_w, screen_h, tint, angle_rad, flip_x, sample_center));
}

void IngameHud::flush_sprites(ID3D11DeviceContext* ctx)
{
    const auto instances = sprite_batch_.instances();
    const auto runs = sprite_batch_.runs();
    work_stats_.sprite_instances = instances.size();
    work_stats_.sprite_runs = runs.size();
    if (instances.empty()) return;

    bool instanced = instance_layout_ && instance_vs_ && instance_ps_;
    if (instanced && instances.size() > instance_capacity_) {
        const auto limit = static_cast<std::size_t>(std::numeric_limits<UINT>::max()) / sizeof(SpriteConstants);
        if (instances.size() > limit) {
            instanced = false;
        } else {
            const auto capacity = std::min(limit, std::max(instances.size(), std::max<std::size_t>(128, instance_capacity_ * 2)));
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(capacity * sizeof(SpriteConstants));
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ComPtr<ID3D11Buffer> next;
            if (SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &next))) {
                instance_buffer_ = std::move(next);
                instance_capacity_ = capacity;
                sprite_batch_.invalidate_upload();
            } else {
                instanced = false;
            }
        }
    }
    if (instanced) {
        if (sprite_batch_.upload_matches()) {
            ++work_stats_.sprite_upload_reuses;
        } else {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(instance_buffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                std::memcpy(mapped.pData, instances.data(), instances.size_bytes());
                ctx->Unmap(instance_buffer_.Get(), 0);
                sprite_batch_.remember_upload();
                ++work_stats_.sprite_uploads;
            } else {
                sprite_batch_.invalidate_upload();
                instanced = false;
            }
        }
    }

    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    if (instanced) {
        ctx->IASetInputLayout(instance_layout_.Get());
        const UINT stride = sizeof(SpriteConstants), offset = 0;
        ctx->IASetVertexBuffers(0, 1, instance_buffer_.GetAddressOf(), &stride, &offset);
        ctx->VSSetShader(instance_vs_.Get(), nullptr, 0);
        ctx->PSSetShader(instance_ps_.Get(), nullptr, 0);
        for (const auto& run : runs) {
            ctx->PSSetShaderResources(0, 1, &run.texture);
            ctx->DrawInstanced(4, static_cast<UINT>(run.count), 0, static_cast<UINT>(run.first));
            ++work_stats_.sprite_draws;
        }
        // The following ImGui/fullscreen passes expect their own input layout.
        ctx->IASetInputLayout(nullptr);
        ID3D11Buffer* no_buffer = nullptr;
        const UINT zero = 0;
        ctx->IASetVertexBuffers(0, 1, &no_buffer, &zero, &zero);
        return;
    }

    // Legacy fallback (still avoids redundant pipeline and consecutive SRV binds).
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(sprite_vs_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, sprite_cb_.GetAddressOf());
    ctx->PSSetShader(sprite_ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, sprite_cb_.GetAddressOf());
    for (const auto& run : runs) {
        ctx->PSSetShaderResources(0, 1, &run.texture);
        for (std::size_t i = run.first; i < run.first + run.count; ++i) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(ctx->Map(sprite_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) continue;
            std::memcpy(mapped.pData, &instances[i], sizeof(SpriteConstants));
            ctx->Unmap(sprite_cb_.Get(), 0);
            ++work_stats_.sprite_uploads;
            ctx->Draw(4, 0);
            ++work_stats_.sprite_draws;
        }
    }
}

void IngameHud::draw_minimap(ID3D11DeviceContext* ctx, unsigned width, unsigned height,
                             const IngameHudData& data, float scale)
{
    const auto& minimap = minimaps_.front();
    if (!minimap.texture) return;
    // Measured from VALORANT 1440p (MinimapSize=1.2 -> 577px diameter, x=25, y=56 ->
    // 360px diameter at MinimapSize=1.0 on 1080p, x=18, y=42).
    constexpr float minimap_canvas_scale = 360.f / 190.f;
    const float mm_scale = scale * data.minimap_size;
    const float hud_scale = mm_scale * minimap_canvas_scale;
    const float backing_r = 180.f * mm_scale;
    const float map_r = 178.f * mm_scale;
    const float cx_px = 18.f * scale + backing_r;
    const float cy_px = minimap_top(!data.deathmatch_cards.empty()) * scale + backing_r;
    const bool fixed_layout = !data.minimap_centered;
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);

    const float u0 = static_cast<float>(data.player_x * minimap.scale_u + minimap.offset_u);
    const float v0 = static_cast<float>(data.player_z * minimap.scale_v + minimap.offset_v);
    const bool rotates = data.minimap_rotates;
    const float rotation = minimap_rotation(data.player_yaw, rotates,
                                             minimap_quarter_turns(data.map_id));
    const double pixels_per_uv = fixed_layout
        ? 190.0 * minimap_fixed_fraction * hud_scale * data.minimap_zoom / 1.5
        : minimap_centered_pixels_per_meter * data.minimap_zoom * hud_scale / minimap.scale_u;
    const auto facing = project_minimap(data.player_x - std::sin(data.player_yaw),
        data.player_z - std::cos(data.player_yaw), data.player_x, data.player_z,
        data.player_yaw, minimap.scale_u, minimap.scale_v, data.minimap_zoom, rotates,
        hud_scale, minimap_quarter_turns(data.map_id), false);
    const float facing_angle = std::atan2(facing.y, facing.x);
    // Where the player sits relative to the circle centre.
    const auto player_point = fixed_layout
        ? project_minimap_fixed(u0, v0, hud_scale, minimap_quarter_turns(data.map_id), false,
                                data.minimap_zoom, rotates, data.player_yaw)
        : MinimapPoint{};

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
    constants.sight = {constants.scale_uv[0] / static_cast<float>(minimap.scale_u),
                       constants.scale_uv[0] / static_cast<float>(minimap.scale_v),
                       data.player_yaw, minimap_sight_half_angle};
    constants.reach = data.minimap_reach;
    if (minimap_upload_.matches(constants)) {
        ++work_stats_.minimap_upload_reuses;
    } else {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(minimap_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            minimap_upload_.invalidate();
            return;
        }
        std::memcpy(mapped.pData, &constants, sizeof(constants));
        ctx->Unmap(minimap_cb_.Get(), 0);
        minimap_upload_.remember(constants);
        ++work_stats_.minimap_uploads;
    }

    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(minimap_vs_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, minimap_cb_.GetAddressOf());
    ctx->PSSetShader(minimap_ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, minimap_cb_.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, minimap.texture.GetAddressOf());
    ctx->PSSetSamplers(0, 1, minimap_sampler_.GetAddressOf());
    ctx->Draw(4, 0);

}

void IngameHud::draw(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target,
                     unsigned width, unsigned height, const IngameHudData& data,
                     const MatchTitle& title, bool title_visible, double now)
{
    work_stats_ = {};
    sprite_batch_.begin();
    if (width == 0 || height == 0) return;
    const float scale = static_cast<float>(height) / 1080.f;
    const auto title_time = match_title_.update(title.empty() && data.active ? drill_match_title(data) : title, now);
    const bool show_title = title_visible && title_time.has_value();
    if (show_title && title_time->intro == 0.) match_title_started_ = true;
    const auto draw_title = [&](ImDrawList& draw) {
        if (!show_title) return;
        auto* heading = title_font_ ? title_font_ : font_big_ ? font_big_ : ImGui::GetFont();
        auto* detail = roster_medium_ ? roster_medium_ : font_small_ ? font_small_ : ImGui::GetFont();
        draw_match_title(draw, ImGui::GetIO().DisplaySize, scale, *title_time,
                         match_title_.current(), heading, detail,
                         static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(title_ornament_.view.Get())),
                         match_title_label_, match_title_detail_, work_stats_);
    };
    const auto begin_imgui = [&] {
        auto* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(imgui_);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
        io.DeltaTime = 1.f / 60.f;
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        return previous;
    };
    const auto finish_imgui = [](ImGuiContext* previous) {
        ImGui::Render();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ImGui::SetCurrentContext(previous);
    };
    if (!data.active) {
        if (show_title || data.chat_open || !data.chat.empty()) {
            ctx->OMSetRenderTargets(1, &target, nullptr);
            auto* previous = begin_imgui();
            auto& draw = *ImGui::GetForegroundDrawList();
            if (show_title) draw_title(draw);
            auto& font = font_small_ ? *font_small_ : *ImGui::GetFont();
            auto& history = chat_history_font_ ? *chat_history_font_ : font;
            draw_chat(draw, font, history, chat_emoji_glyphs_, data, static_cast<float>(width),
                      static_cast<float>(height), scale, 8.f * scale, chat_render_, now);
            finish_imgui(previous);
        }
        return;
    }
    set_map(data.map_id, data.minimap);
    const auto& minimap = minimaps_.front();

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
    wheel_icons_.clear();
    if (!data.dead && !data.weapons.empty()) {
        wheel_icons_.reserve(data.weapons.size());
        std::vector<WheelSlotInput> inputs;
        inputs.reserve(data.weapons.size());
        for (const auto& slot : data.weapons) {
            const auto* icon = find_weapon_icon(slot.weapon_id);
            wheel_icons_.push_back(icon);
            inputs.push_back({slot.equipped, !slot.skin_name.empty(),
                              icon ? static_cast<float>(icon->width) : 0.f,
                              icon ? static_cast<float>(icon->height) : 0.f});
        }
        wcol = compute_wheel_layout(inputs, width, height, scale,
                                    data.hud_time_seconds - data.last_slot_change_seconds);
    }


    if (!data.dead) {
        if (legacy_ability_layout) {
            draw_sprite(ctx, bottom_separator_,
                        {abilities.row_left, abilities.charge_top, 4.f * abilities.pitch, scale},
                        width, height, {0.90f, 0.93f, 0.95f, 0.44f});
        }

        // Left health outline (TX_bottomhud_outline) and right mirrored ammo outline.
        const float out_w = 206.f * scale;
        const float out_h = 56.f * scale;
        draw_sprite(ctx, bottom_outline_, {bar_left, abilities.outline_top, out_w, out_h},
                    width, height, {0.90f, 0.93f, 0.95f, 0.86f}, 0.f, false);
        draw_sprite(ctx, bottom_outline_, {cx + 216.f * scale, abilities.outline_top, out_w, out_h},
                    width, height, {0.90f, 0.93f, 0.95f, 0.86f}, 0.f, true);
    }

    if (data.deathmatch_mode) {
        const auto layout = deathmatch_top_bar_layout(width, height, data.deathmatch_cards.size());
        const float timer_y = 20.0f * scale;
        const float timer_h = 44.5f * scale;
        const float line_w = 540.0f * scale;
        draw_sprite(ctx, bottom_separator_,
                    {cx - 64.0f * scale - line_w, timer_y - 2.0f * scale, line_w, 1.0f * scale},
                    width, height, {0.96f, 0.97f, 0.98f, 0.42f});
        draw_sprite(ctx, bottom_separator_,
                    {cx + 64.0f * scale, timer_y - 2.0f * scale, line_w, 1.0f * scale},
                    width, height, {0.96f, 0.97f, 0.98f, 0.42f});
        if (dm_center_frame_.view) {
            const float half = std::min(133.f * .8f * scale, layout.center_gap);
            const float frame_y = (540.f + (10.572138f - 128.37196f - 540.f) * .8f) * scale;
            draw_sprite(ctx, dm_center_frame_, {cx - half, frame_y, half, half},
                        width, height, {1.f, 1.f, 1.f, 1.f});
            draw_sprite(ctx, dm_center_frame_, {cx, frame_y, half, half},
                        width, height, {1.f, 1.f, 1.f, 1.f}, 0.f, true);
        }
        if (!data.hide_round_timer) {
            draw_sprite(ctx, timer_center_, {cx - 62.f * scale, timer_y, 124.f * scale, timer_h},
                        width, height, {0.55f, 0.57f, 0.58f, 0.55f});
            if (dm_timer_bracket_.view) {
                const std::array<float, 4> tint{1.f, 1.f, 1.f, .35f};
                draw_sprite(ctx, dm_timer_bracket_, {cx - 62.f * scale, timer_y, 32.f * scale, timer_h},
                            width, height, tint);
                draw_sprite(ctx, dm_timer_bracket_, {cx + 30.f * scale, timer_y, 32.f * scale, timer_h},
                            width, height, tint, 0.f, true);
            }
        }
        const float card_w = layout.card_width();
        const float card_h = layout.card_height();
        const float bar_h = 10.f * layout.unit;
        const float body_h = card_h - bar_h;
        const auto& progress = dm_score_progress_.view ? dm_score_progress_ : bottom_separator_;
        for (std::size_t i = 0; i < data.deathmatch_cards.size(); ++i) {
            const auto& card = data.deathmatch_cards[i];
            const float card_x = layout.card_x(i);
            const auto card_y = layout.y;
            const std::array<float, 4> team_color = card.self
                ? std::array<float, 4>{102.f / 255.f, 194.f / 255.f, 169.f / 255.f, 1.f}
                : std::array<float, 4>{240.f / 255.f, 92.f / 255.f, 86.f / 255.f, 1.f};
            const std::array<float, 4> tint{team_color[0], team_color[1], team_color[2], card.self ? .42f : .32f};
            if (dm_card_background_.view) {
                draw_sprite(ctx, dm_card_background_, {card_x, card_y, card_w, card_h},
                            width, height, {0.f, 0.f, 0.f, .3f});
            } else {
                draw_sprite(ctx, bottom_separator_, {card_x, card_y, card_w, card_h},
                            width, height, {0.07f, 0.09f, 0.12f, 0.78f});
            }
            if (dm_card_gradient_.view) {
                draw_sprite(ctx, dm_card_gradient_, {card_x, card_y, card_w, body_h},
                            width, height, team_color, 0.f, true);
            } else {
                draw_sprite(ctx, bottom_separator_, {card_x, card_y, card_w, body_h},
                            width, height, tint);
            }
            if (const auto* portrait = scoreboard_portrait(card.agent_id, card.color);
                portrait && portrait->view) {
                draw_sprite(ctx, *portrait, {card_x, card_y, body_h, body_h},
                            width, height, {1.f, 1.f, 1.f, 1.f});
            }
            draw_sprite(ctx, progress, {card_x, card_y + body_h, card_w, bar_h},
                        width, height, {0.04f, 0.05f, 0.07f, 0.85f});
            const float pct = std::clamp(
                static_cast<float>(card.kills) / static_cast<float>(std::max(1, data.deathmatch_goal)),
                0.f, 1.f);
            if (pct > 0.f) {
                draw_sprite(ctx, progress, {card_x, card_y + body_h, card_w * pct, bar_h},
                            width, height, team_color);
            }
            draw_sprite(ctx, bottom_separator_, {card_x, card_y + card_h - 3.f * layout.unit,
                                                 card_w, 3.f * layout.unit},
                        width, height, team_color);
        }
    } else if (data.show_round_status) {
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
        if (!data.hide_round_timer) draw_sprite(ctx, timer_center_, {cx - 62.0f * scale, timer_y, 124.0f * scale, timer_h},
                    width, height, {0.55f, 0.57f, 0.58f, 0.55f});

        static constexpr std::array<float, 4> score_tint{0.55f, 0.58f, 0.60f, 0.35f};
        // Preserve the opacity of the old bar interior (separator alpha 128/255).
        static constexpr float bar_opacity = 0.38f * (128.f / 255.f);
        static constexpr std::array<float, 4> ally_tint{0.337f, 0.910f, 0.722f, bar_opacity};
        static constexpr std::array<float, 4> enemy_tint{1.0f, 0.275f, 0.333f, bar_opacity};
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
        draw_sprite(ctx, top_endpoint_, {cx - bar_inner_x - bar_center_w, bar_y, bar_center_w, bar_h},
                    width, height, ally_tint, 0.f, false, true);
        draw_sprite(ctx, top_endpoint_, {cx - bar_inner_x - bar_center_w - endcap_w, bar_y, endcap_w, bar_h},
                    width, height, ally_tint, 0.f, false);
        // Right (enemy) team bar.
        draw_sprite(ctx, top_endpoint_, {cx + bar_inner_x - endcap_w, bar_y, endcap_w, bar_h},
                    width, height, enemy_tint, 0.f, false);
        draw_sprite(ctx, top_endpoint_, {cx + bar_inner_x, bar_y, bar_center_w, bar_h},
                    width, height, enemy_tint, 0.f, false, true);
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
            if (!p.agent_id.empty()) {
                return scoreboard_portrait(p.agent_id, p.color);
            }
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
                            width, height, ptint, 0.f, dir > 0.f);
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
    }

    if (!data.dead) {
        const std::string icon_agent = !data.ability_icon_agent.empty()
            ? data.ability_icon_agent
            : data.agent != av::sim::AgentId::none ? std::string(av::sim::agent_name(data.agent)) : data.self_agent;
        const auto icons = ability_icons_.find(icon_agent);

        for (int i = 0; i < 4; ++i) {
            const auto& slot = data.abilities[i];
            const float slot_cx = abilities.slot_cx(i);

            if (i < 3) {
                const float separator_width = legacy_ability_layout
                    ? abilities.slot - abilities.charge_width + 2.f * scale
                    : abilities.pitch - abilities.slot;
                draw_sprite(ctx, bottom_separator_,
                            {slot_cx + abilities.slot * .5f - (legacy_ability_layout ? scale : 0.f),
                             abilities.divider_y, separator_width, scale},
                            width, height, ability_white);
            }

            if (icons != ability_icons_.end() && icons->second[i].view) {
                const float icon_sz = abilities.icon_size;
                std::array<float, 4> tint{0.62f, 0.66f, 0.70f, 0.38f};
                if (data.abilities_enabled && (slot.active || slot.primed)) {
                    tint = ability_mint;
                } else if (data.abilities_enabled && slot.available && slot.charges > 0) {
                    tint = ability_white;
                }
                draw_sprite(ctx, icons->second[i],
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
                const auto& scol = (slot.active || slot.primed || filled) ? ability_mint : ability_blank;
                draw_sprite(ctx, charge_segs_[segs - 1][s],
                            {slot_cx - abilities.charge_width * .5f, abilities.charge_top,
                             abilities.charge_width, abilities.charge_height},
                            width, height, scol);
            }
        }

        if (!data.hide_ammo && !data.is_melee) {
            draw_sprite(ctx, ammo_icon_,
                        {cx + 367.7f * scale, bottom - 66.f * scale,
                         24.f * scale, 24.f * scale},
                        width, height,
                        std::array<float, 4>{0.92f, 0.94f, 0.97f, 0.92f});
        }
        if (data.health || data.armor) {
            // ArmorHUDElement_CharacterHUD_Standard: the icon sits in a 38 x 38 SizeBox.
            const float shield_sz = 38.f * scale;
            const std::array<float, 4> shield_rect{
                cx - 404.f * scale - shield_sz * .5f,
                bottom - 53.f * scale - shield_sz * .5f,
                shield_sz,
                shield_sz};
            const int armor_val = data.armor.value_or(0);
            const auto type = data.armor ? data.armor_type : IngameHudData::ArmorType::none;
            const bool has_shield_sprites = armor_shield_outline_.view && armor_shield_fill_.view;
            constexpr bool drains = false;
            if (has_shield_sprites && drains) {
            } else if (has_shield_sprites) {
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
            if (const auto* icon = wheel_icons_[i]) {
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

    flush_sprites(ctx);

    // 2. ImGui DrawList pass: crisp chamfered frames, pips, markers, and Bahnschrift readouts.
    auto* previous = begin_imgui();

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
    const auto to_pixel = [width, height](const std::array<float, 2>& ndc) {
        return ImVec2{(ndc[0] + 1) * width * .5f, (1 - ndc[1]) * height * .5f};
    };
    for (std::size_t i = 1; i < data.practice_path.size(); ++i) {
        const auto& from = data.practice_path[i - 1];
        const auto& to = data.practice_path[i];
        if (from && to) dl->AddLine(to_pixel(*from), to_pixel(*to), hud_color(theme::amber), 2 * scale);
    }
    draw_hold_dot(*dl, data, {width * .5f, height * .5f});
    draw_killfeed(dl, roster_medium_ ? roster_medium_ : f_small, data, width, height, scale, now);
    if (data.round_reaction_ms) {
        const auto label = std::format("{} ms", *data.round_reaction_ms);
        const ImVec2 at{width * .5f, 103.f * scale};
        const float half_w = f_med->CalcTextSizeA(18.f * scale, FLT_MAX, 0.f, label.c_str()).x * .5f
            + 14.f * scale;
        dl->AddRectFilled({at.x - half_w, at.y - 15.f * scale},
                          {at.x + half_w, at.y + 15.f * scale},
                          hud_color(theme::panel), 4.f * scale);
        draw_centered_text(dl, f_med, 18.f * scale, at, hud_color(theme::text), label.c_str());
    }
    const float chat_min_top = data.spectator
        ? 8.f * scale + spectator_card_height(scale) + spectator_chat_gap(scale) : 8.f * scale;
    auto& history_font = chat_history_font_ ? *chat_history_font_ : *f_small;
    const float chat_top = draw_chat(*dl, *f_small, history_font, chat_emoji_glyphs_, data,
        static_cast<float>(width), static_cast<float>(height), scale, chat_min_top, chat_render_, now);
    if (data.practice_keys && !data.chat_open && !data.dead) {
        const auto& keys = *data.practice_keys;
        const float font_size = 16.f * scale;
        float y = chat_top - 25.f * scale;
        const auto hint = [&](std::string_view action, std::string_view key) {
            if (key.empty()) return;
            const auto label = std::format("{}  [{}]", action, key);
            const float x = 18.f * scale;
            dl->AddText(f_small, font_size, {x + scale, y + scale}, IM_COL32(0, 0, 0, 230), label.c_str());
            dl->AddText(f_small, font_size, {x, y}, hud_color(theme::text), label.c_str());
            y -= 22.f * scale;
        };
        if (keys.can_hide) hint("Hide key hints", "F10");
        if (keys.can_show_landing) hint(keys.showing_landing ? "Hide Incendiary landing" : "Show Incendiary landing", "F7");
        hint("Save position", keys.save);
        hint("Find Incendiary lineup", keys.find);
    }
    if (data.spectator) {
        const auto& target = *data.spectator;
        const auto box = spectator_card_layout(static_cast<float>(height), scale, chat_top);
        const auto image = [](const Sprite& sprite) {
            return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(sprite.view.Get()));
        };
        const auto* portrait = target.agent_id == "vulcan" && target.color < 0
            ? nullptr : scoreboard_portrait(target.agent_id, target.color);
        if (portrait) {
            const ImVec2 min{box.left, box.top};
            const ImVec2 max{box.left + box.portrait, box.top + box.portrait};
            dl->AddRectFilled(min, max, hud_color(theme::muted, 72));
            dl->AddImage(image(*portrait), min, max);
            dl->AddRect(min, max, hud_color(theme::border, 155));
        }
        const float x = portrait ? box.label_x : box.left;
        const float y = box.top + 20.f * scale;
        const float right = std::min(static_cast<float>(width) - box.left, x + 260.f * scale);
        const auto draw = [&](ImFont* font, float size, ImVec2 at, ImU32 tint, std::string_view value) {
            if (value.empty()) return;
            const auto* end = value.data() + value.size();
            dl->AddText(font, size, {at.x + scale, at.y + scale}, IM_COL32(0, 0, 0, 200), value.data(), end);
            dl->AddText(font, size, at, tint, value.data(), end);
        };
        constexpr auto white = IM_COL32(255, 255, 255, 255);
        constexpr auto muted = IM_COL32(225, 233, 230, 255);
        if (right > x) {
            dl->PushClipRect({x, box.top}, {right, box.top + box.portrait}, true);
            draw(f_med, 18.f * scale, {x, y}, white, target.player_name);
            if (target.can_switch) {
                const float g = scale, gy = y + 22.f * g;
                draw(f_small, 13.f * g, {x, gy - 1.f * g}, muted, "<");
                dl->AddRect({x + 11.f * g, gy}, {x + 20.f * g, gy + 13.f * g},
                            muted, 4.f * g, 0, g);
                dl->AddLine({x + 15.5f * g, gy + 2.f * g},
                            {x + 15.5f * g, gy + 6.f * g}, IM_COL32(120, 239, 217, 255), 1.5f * g);
                draw(f_small, 13.f * g, {x + 23.f * g, gy - 1.f * g}, muted, ">");
                draw(f_small, 11.f * g, {x + 36.f * g, gy}, white, "SWITCH PLAYER");
            }
            dl->PopClipRect();
        }
    }
    if (!data.use_action.empty()) {
        namespace p = use_prompt;
        auto* key_font = use_key_font_ ? use_key_font_ : f_med;
        auto* action_font = roster_medium_ ? roster_medium_ : f_med;
        const float key_px = p::key_font * scale, action_px = p::action_font * scale;
        const auto key_dim = key_font->CalcTextSizeA(key_px, FLT_MAX, 0.f, data.use_key.c_str());
        const auto action_dim = action_font->CalcTextSizeA(action_px, FLT_MAX, 0.f, data.use_action.c_str());
        const auto at = use_prompt_layout(static_cast<float>(width), scale, key_dim.x, action_dim.x);
        const float y = at.center_y, half = p::height * scale * .5f;
        const float side = p::side_width * scale, side_half = p::side_height * scale * .5f;
        const auto ink = rgba_u32(p::ink[0], p::ink[1], p::ink[2], 1);
        const auto bar = rgba_u32(p::ink[0], p::ink[1], p::ink[2], p::side_alpha);
        dl->AddRectFilled({at.left, y - half}, {at.right, y + half},
                          rgba_u32(p::panel[0], p::panel[1], p::panel[2], p::panel_alpha));
        dl->AddRectFilled({at.left, y - side_half}, {at.left + side, y + side_half}, bar);
        dl->AddRectFilled({at.right - side, y - side_half}, {at.right, y + side_half}, bar);
        if (!data.use_key.empty()) {
            const float key_half = p::key_size * scale * .5f, shift = p::key_shift * scale;
            const ImVec2 low{at.key_left, y - key_half}, high{at.key_right, y + key_half};
            dl->AddRectFilled(low, high, rgba_u32(1, 1, 1, p::key_fill_alpha));
            // AddRect centers its stroke, the source border lies inside the key.
            dl->AddRect({low.x + scale * .5f, low.y + scale * .5f}, {high.x - scale * .5f, high.y - scale * .5f},
                        rgba_u32(1, 1, 1, 1), 0.f, 0, scale);
            dl->AddText(key_font, key_px, {(low.x + high.x - key_dim.x) * .5f + shift, y - key_dim.y * .5f + shift},
                        ink, data.use_key.c_str());
        }
        dl->AddText(action_font, action_px, {at.text_left, y - action_dim.y * .5f}, ink, data.use_action.c_str());
    }

    // Minimap markers: agent portraits for the local player and visible enemies.
    if (minimap.texture && !data.blinded) {
        constexpr float minimap_canvas_scale = 360.f / 190.f;
        const float mm_scale = scale * data.minimap_size;
        const float hud_scale = mm_scale * minimap_canvas_scale;
        const float radius_px = 180.f * mm_scale;
        const float mm_cx = 18.f * scale + radius_px;
        const float mm_cy = minimap_top(!data.deathmatch_cards.empty()) * scale + radius_px;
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
                return project_minimap_fixed(x * minimap.scale_u + minimap.offset_u, z * minimap.scale_v + minimap.offset_v,
                    hud_scale, minimap_quarter_turns(data.map_id), clamp,
                    data.minimap_zoom, data.minimap_rotates, data.player_yaw);
            }
            return project_minimap(x, z, data.player_x, data.player_z, data.player_yaw,
                minimap.scale_u, minimap.scale_v, data.minimap_zoom, data.minimap_rotates, hud_scale,
                minimap_quarter_turns(data.map_id), clamp);
        };
        const MinimapCallout* current_callout = nullptr;
        float nearest_distance = std::numeric_limits<float>::infinity();
        for (const auto& callout : minimap.callouts) {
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
            const ImVec2 at(mm_cx, (minimap_top(!data.deathmatch_cards.empty()) - 11.f) * scale);
            draw_centered_text(dl, f_med, 16.f * scale, {at.x + scale, at.y + scale},
                               IM_COL32(12, 16, 22, 235), current_callout->name.c_str());
            draw_centered_text(dl, f_med, 16.f * scale, at,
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
            const float u0 = static_cast<float>(data.player_x * minimap.scale_u + minimap.offset_u);
            const float v0 = static_cast<float>(data.player_z * minimap.scale_v + minimap.offset_v);
            const auto self_point = data.minimap_centered ? MinimapPoint{}
                : project_minimap_fixed(u0, v0, hud_scale, minimap_quarter_turns(data.map_id), false,
                                        data.minimap_zoom, data.minimap_rotates, data.player_yaw);
            const auto facing = project_minimap(data.player_x - std::sin(data.player_yaw),
                data.player_z - std::cos(data.player_yaw), data.player_x, data.player_z,
                data.player_yaw, minimap.scale_u, minimap.scale_v, data.minimap_zoom, data.minimap_rotates,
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
                    : static_cast<float>(190.0 * minimap_fixed_fraction * hud_scale * data.minimap_zoom / 1.5 * minimap.scale_u);
                const float area_px = p.radius_meters * pixels_per_meter;
                dl->AddCircleFilled(pt, area_px, highlight_u32(36), 32);
                dl->AddCircle(pt, area_px * (0.65f + 0.5f * phase), col, 32, 1.5f * scale);
            } else {
                dl->AddCircle(pt, (4.f + 12.f * phase) * scale, col, 24, 1.6f * scale);
            }
        }
        if (data.practice_landing_xz) {
            const auto [x, z] = *data.practice_landing_xz;
            const auto point = project(x, z);
            const ImVec2 at(mm_cx + point.x, mm_cy + point.y);
            dl->AddCircleFilled(at, 5.5f * mm_scale, IM_COL32(10, 12, 16, 200));
            dl->AddCircle(at, 4.f * mm_scale, hud_color(theme::amber), 0, 1.6f * scale);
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
                const auto& agent = m.agent_id.empty() ? data.enemy_agent : m.agent_id;
                const auto color = m.agent_id.empty() ? data.enemy_color : m.agent_color;
                draw_portrait_marker(pt, 9.5f * mm_scale, agent, color,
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
    if (!data.hide_round_timer) {
        const int total_sec = std::max(0, static_cast<int>(std::floor(data.timer_seconds)));
        draw_cached_text(dl, f_med, 28.f * scale, {cx, top_center_y}, IM_COL32(250, 251, 252, 250),
                         false, timer_label_, total_sec,
                         [](int sec) { return std::format("{}:{:02d}", sec / 60, sec % 60); }, work_stats_);
        if (data.deathmatch_phase_label) {
            draw_centered_text(dl, f_med, 16.f * scale, {cx, 76.f * scale},
                               IM_COL32(250, 251, 252, 250), data.deathmatch_phase_label);
        }
    }

    draw_title(*dl);

    if (data.deathmatch_mode) {
        const auto layout = deathmatch_top_bar_layout(width, height, data.deathmatch_cards.size());
        const float unit = layout.unit;
        const float body_h = layout.card_height() - 10.f * unit;
        for (std::size_t i = 0; i < data.deathmatch_cards.size(); ++i) {
            const auto& card = data.deathmatch_cards[i];
            const float card_x = layout.card_x(i);
            const float card_y = layout.y;
            const auto score_text = std::to_string(card.kills);
            draw_centered_text(dl, f_med, 30.f * unit,
                               {card_x + (97.f + 48.22299f * .5f) * unit, card_y + body_h * .5f},
                               IM_COL32(246, 248, 250, 245), score_text.c_str());
            if (card.place >= 1 && card.place <= 3) {
                const ImVec2 center{card_x + layout.card_width() + 4.f * unit, card_y - 8.f * unit};
                const float radius = 10.f * std::sqrt(2.f) * unit;
                dl->AddQuadFilled({center.x, center.y - radius}, {center.x + radius, center.y},
                                  {center.x, center.y + radius}, {center.x - radius, center.y},
                                  IM_COL32(245, 209, 87, 191));
                for (const float x : {-9.f, 9.f}) {
                    for (const float y : {-9.f, 9.f}) {
                        const ImVec2 dot{center.x + x * unit, center.y + y * unit};
                        dl->AddRectFilled({dot.x - unit, dot.y - unit}, {dot.x + unit, dot.y + unit},
                                          IM_COL32(245, 209, 87, 255));
                    }
                }
                const auto place_text = std::to_string(card.place);
                draw_centered_text(dl, title_font_ ? title_font_ : f_med, 14.f * unit,
                                   {center.x, center.y - unit}, IM_COL32(246, 248, 250, 245),
                                   place_text.c_str());
            }
        }
    }

    if (data.show_scores) {
        draw_cached_text(dl, f_med, 22.f * scale, {cx - 145.0f * scale, top_center_y},
                         IM_COL32(246, 248, 250, 245), false, left_score_label_, data.left_score,
                         integer_label, work_stats_);
        draw_cached_text(dl, f_med, 22.f * scale, {cx + 145.0f * scale, top_center_y},
                         IM_COL32(246, 248, 250, 245), false, right_score_label_, data.right_score,
                         integer_label, work_stats_);
    }

    if (!data.dead) {
        // Bottom readouts. UMG points are 4/3 px at 1080p; DIN Next's ascent - descent is one em,
        // so that is also the ImGui size. y values put the baselines where Widget_BottomHUD does.
        constexpr float pt = 4.f / 3.f;
        auto* f_vitals = vitals_big_ ? vitals_big_ : f_big;
        auto* f_armor = vitals_small_ ? vitals_small_ : f_small;
        auto* f_reserve = vitals_reserve_ ? vitals_reserve_ : f_small;
        const float vitals_y = bottom - 50.5f * scale;
        if (data.health) {
            const ImU32 hp_col = *data.health <= 25 ? IM_COL32(255, 86, 98, 255)
                                                    : IM_COL32(246, 248, 250, 250);
            draw_cached_text(dl, f_vitals, 36.f * pt * scale, {cx - 344.f * scale, vitals_y}, hp_col,
                             false, health_label_, std::max(0, *data.health), integer_label, work_stats_);
        }
        // Reyna overheal: health above 100, drawn as a magenta bonus beside the HP value
        // (reyna-hud.mjs .rh-hp b uses #ecc4ff on the same readout). The widget puts it past the shield.
        if (data.overheal > 0.5f) {
            draw_cached_text(dl, f_armor, 14.f * pt * scale, {cx - 440.f * scale, vitals_y},
                             IM_COL32(236, 196, 255, 245), true, overheal_label_,
                             static_cast<int>(std::lround(data.overheal)),
                             [](int value) { return std::format("+{}", value); }, work_stats_);
        }
        // Soul orb count and the soonest expiry, above the ability bar.
        if (data.soul_orbs > 0) {
            const auto orbs = std::format("{} SOUL ORB{}, {:.1f}s", data.soul_orbs,
                                          data.soul_orbs == 1 ? "" : "S",
                                          data.soul_soonest_seconds);
            draw_centered_text(dl, f_small, 12.f * scale,
                               {cx, abilities.icon_cy - (legacy_ability_layout ? 1.f : 2.f) * scale},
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
            const ImU32 ar_col = data.armor && armor_val > 0
                ? IM_COL32(236, 240, 244, 245)
                : IM_COL32(236, 233, 226, 110);
            // ArmorValue: DIN Next Medium 14, centered, padding left 0.4 and top -3 in an overlay.
            draw_cached_text(dl, f_armor, 14.f * pt * scale,
                             {cx - 404.f * scale + 0.2f * scale, bottom - 52.6f * scale}, ar_col, false,
                             armor_label_, armor_val, integer_label, work_stats_);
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
                    const ImU32 pcol = ultimate_pip_color(slot, p);
                    const ImVec2 d[4] = {{px, pip_y - pr}, {px + pr, pip_y}, {px, pip_y + pr}, {px - pr, pip_y}};
                    dl->AddConvexPolyFilled(d, 4, pcol);
                }
            }

            draw_cached_text(dl, f_small, 10.f * scale, {slot_cx, abilities.key_cy},
                             slot.available ? IM_COL32(230, 236, 242, 230) : IM_COL32(160, 168, 178, 120),
                             false, ability_key_labels_[i], slot.key,
                             [](const std::string& key) { return key; }, work_stats_);
        }

        // Right ammo readout.
        if (data.hide_ammo) {
            // A sandboxed HUD owns the ammo readout.
        } else if (data.is_melee) {
            draw_centered_text(dl, f_med, 28.f * scale,
                               {cx + 374.f * scale, readout_y},
                               IM_COL32(220, 226, 232, 210), "--");
        } else {
            const ImU32 mag_col = IM_COL32(246, 248, 250, 250);
            const ImU32 reserve_col = IM_COL32(220, 226, 234, 220);
            // Right aligned in a 70 unit box. Three digits spill both ways to clear the outline and icon.
            const float mag_w = f_vitals->CalcTextSizeA(36.f * pt * scale, FLT_MAX, 0.f,
                                                        std::to_string(std::max(0, data.magazine)).c_str()).x;
            const float mag_right = cx + 367.7f * scale + .5f * std::max(0.f, mag_w - 70.f * scale);
            draw_cached_text(dl, f_vitals, 36.f * pt * scale, {mag_right, vitals_y}, mag_col,
                             true, magazine_label_, std::max(0, data.magazine), integer_label, work_stats_);
            // ReserveAmmo is left aligned after the icon, so it draws without the centring helper.
            const auto reserve = std::to_string(std::max(0, data.reserve));
            const float reserve_px = 16.f * pt * scale;
            const ImVec2 reserve_pos{cx + 392.7f * scale, bottom - 52.3f * scale - reserve_px * .5f};
            dl->AddText(f_reserve, reserve_px, {reserve_pos.x + 1.f, reserve_pos.y + 1.f},
                        IM_COL32(0, 0, 0, 175), reserve.c_str());
            dl->AddText(f_reserve, reserve_px, reserve_pos, reserve_col, reserve.c_str());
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
            const auto* icon = wheel_icons_[i];
            // Unequipped slots with a silhouette don't display their name.
            const auto name_upper = !icon || slot.equipped
                ? upper_ascii(slot.display_name.empty() ? slot.weapon_id : slot.display_name)
                : std::string{};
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
        std::vector<ScoreboardHits::Name> names;
        std::string_view rank_tooltip;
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
                                      ImU32 color, const std::string& value, const NameGradient& gradient = {}) {
            if (value.empty()) return;
            dl->PushClipRect({x, cy - size * 1.5f}, {x_end, cy + size * 1.5f}, true);
            if (gradient[0])
                draw_name(*dl, font, size, {x + unit, cy - size * .55f + unit},
                          color & IM_COL32_A_MASK, value, {});
            draw_name(*dl, font, size, {x, cy - size * .55f}, color, value, gradient, data.chat_view.settings.animate_names != 0, now);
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
        constexpr float name_x = 84.f, name_end = 238.f;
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
            const auto team_tint = [&](ScoreboardTeamTone tone) {
                return tone == ScoreboardTeamTone::ally ? ally_tint
                    : tone == ScoreboardTeamTone::enemy ? enemy_tint : ink;
            };
            if (!team.name.empty()) {
                const float th = team_h * unit;
                dl->AddRectFilled({left, y}, {right, y + th}, rgba(slate, .5f));
                clipped_left(medium, 10.f * pt * unit, px(10), y + th * .5f, px(640), rgba(ink, .85f),
                             upper(team.name));
                if (team.score >= 0) {
                    const auto score = std::to_string(team.score);
                    draw_centered_text(dl, medium, 13.f * pt * unit, {px(ping_cx), y + th * .5f},
                                       rgba(team_tint(team.tone), 1.f), score.c_str());
                }
                y += (team_h + row_gap) * unit;
            }
            for (const auto& row : team.rows) {
                const auto tone = row.tone.value_or(team.tone);
                const auto tint = team_tint(tone);
                const float tint_alpha = tone == ScoreboardTeamTone::ally ? .7f
                    : tone == ScoreboardTeamTone::enemy ? .55f : .35f;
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
                if (const auto* rank = player_rank_icon(row.rank)) {
                    auto [badge, inserted] = scoreboard_rank_icons_.try_emplace(rank->texture);
                    if (inserted)
                        (void)load_sprite(std::format("ui/hud/player-ranks/TX_CompetitiveTier_Large_{}.png",
                                                      rank->texture), badge->second);
                    const auto& icon = badge->second;
                    if (icon.view) {
                        const auto box = player_rank_bounds(left + rh, cy, 34.f * unit, unit,
                                                            icon.width, icon.height);
                        dl->AddImage(image(icon), {box.x, box.y}, {box.x + box.width, box.y + box.height});
                        if (board.pointer) {
                            const float x = board.pointer->x - board.offset_x;
                            const float y = board.pointer->y - board.offset_y;
                            if (x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height)
                                rank_tooltip = rank->label;
                        }
                    }
                }
                if (row.self)
                    dl->AddRect({left, y}, {right, y + rh}, rgba(self_gold, 1.f), 0.f, 0, 1.f);
                else if (row.selected)
                    dl->AddRect({left, y}, {right, y + rh}, rgba(ink, .9f), 0.f, 0, 1.5f * unit);

                const float alpha = row.alive ? 1.f : .8f;
                const ImU32 row_text = rgba(ink, alpha);
                const float name_size = 11.5f * pt * unit;
                if (board.hits && !row.self && row.session)
                    names.push_back({px(name_x), y, px(name_end), y + rh, row.session, row.name});
                const auto rank_color = board.mode == ScoreboardMode::arena ? player_rank_color(row.rank) : 0;
                const auto name_color = rank_color ? rgba(rank_color, alpha) : row_text;
                clipped_left(medium, name_size, px(name_x), cy, px(name_end), name_color,
                             display_player_name(row.name, name_emoji_glyphs_), row.name_gradient);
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
                if (!board.stat_label.empty())
                    draw_centered_text(dl, medium, stat_size, {px(stat_cx), cy}, row_text, row.stat.c_str());

                std::string weapon_id = row.loadout;
                std::ranges::transform(weapon_id, weapon_id.begin(),
                                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto icon = weapon_icons_.find(weapon_id);
                const float box_w = 104.f * unit, box_h = 26.f * unit;
                const float wx = row.armor > 0 ? px(weapon_cx) : px(loadout_cx);
                if (icon != weapon_icons_.end() && icon->second.view && icon->second.height) {
                    const float aspect = static_cast<float>(icon->second.width) /
                                         static_cast<float>(icon->second.height);
                    const float w = std::min(box_w, box_h * aspect);
                    const float h = w / aspect;
                    dl->AddImage(image(icon->second), {wx - w * .5f, cy - h * .5f},
                                 {wx + w * .5f, cy + h * .5f}, {0.f, 0.f}, {1.f, 1.f}, row_text);
                } else if (!row.loadout.empty()) {
                    const float size = 10.f * pt * unit;
                    const float width = regular->CalcTextSizeA(size, FLT_MAX, 0.f, row.loadout.c_str()).x;
                    const float fitted = width > box_w ? size * box_w / width : size;
                    draw_centered_text(dl, regular, fitted, {wx, cy}, row_text, row.loadout.c_str());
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

        if (board.hits) {
            std::scoped_lock lock(board.hits->mutex);
            board.hits->names = std::move(names);
            board.hits->offset_x = board.offset_x;
            board.hits->offset_y = board.offset_y;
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
        if (!rank_tooltip.empty()) {
            const float size = 14.f * scale;
            const float pad = 6.f * scale;
            const char* start = rank_tooltip.data();
            const char* end = start + rank_tooltip.size();
            const float w = regular->CalcTextSizeA(size, FLT_MAX, 0.f, start, end).x + pad * 2.f;
            const float h = size + pad * 2.f;
            const float x = std::clamp(board.pointer->x - board.offset_x + pad, 0.f, std::max(0.f, width - w));
            const float y = std::clamp(board.pointer->y - board.offset_y + pad, 0.f, std::max(0.f, height - h));
            dl->AddRectFilled({x, y}, {x + w, y + h}, rgba(slate, 1.f));
            dl->AddText(regular, size, {x + pad, y + pad}, text, start, end);
        }
    }
    finish_imgui(previous);
}

} // namespace aimval
