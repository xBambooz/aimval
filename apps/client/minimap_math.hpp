#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>

namespace aimval {

// openVaim Dc2Dm9E6.js: Gs, qs, ip, sp; OkAdunfX.js:950: v(), N(), f().
inline int minimap_quarter_turns(std::string_view map)
{
    return map == "ascent" || map == "bonsai" || map == "triad" ||
           map == "infinity" || map == "rook" ? 1 : 0;
}

struct MinimapPoint {
    float x{}, y{}; // Pixels relative to the player at the canvas centre.
    bool clamped{};
};

inline float minimap_rotation(float yaw, bool rotates, int quarter_turns)
{
    return rotates ? yaw : quarter_turns * std::numbers::pi_v<float> * .5f;
}

// Not centered (VALORANT Keep Player Centered off), openVaim OkAdunfX.js:950: the whole map
// fills 80% of the 190 px canvas and every point sits at its own map coordinate. u and v are the
// point's map texture coordinates; the result is relative to the circle centre.
inline constexpr float minimap_fixed_fraction = .8f;

inline MinimapPoint project_minimap_fixed(double u, double v, float hud_scale = 1.f,
                                          int quarter_turns = 0, bool clamp_marker = true,
                                          float zoom = 1.5f, bool rotates = false, float yaw = 0.f)
{
    const float size = 190.f * minimap_fixed_fraction * hud_scale * zoom / 1.5f;
    const float du = static_cast<float>(u - .5) * size;
    const float dv = static_cast<float>(v - .5) * size;
    const float angle = minimap_rotation(yaw, rotates, quarter_turns);
    MinimapPoint p{du * std::cos(angle) - dv * std::sin(angle),
                   du * std::sin(angle) + dv * std::cos(angle)};
    const float distance = std::hypot(p.x, p.y);
    const float edge = (190.f / 2.f - 13.f) * hud_scale;
    p.clamped = clamp_marker && distance > edge;
    if (p.clamped) {
        const float ratio = edge / std::max(distance, 1.f);
        p.x *= ratio;
        p.y *= ratio;
    }
    return p;
}

inline MinimapPoint project_minimap(float x, float z, float player_x, float player_z,
                                   float yaw, double scale_u, double scale_v,
                                   float zoom = 1.5f, bool rotates = false,
                                   float hud_scale = 1.f, int quarter_turns = 0,
                                   bool clamp_marker = true)
{
    // ue = LO * zoom * D / (scaleU * B), X = ue * B, LO = 1.5.
    // Offsets and image width cancel in the centred projection.
    const double pixels_per_uv = 1.5 * zoom * hud_scale / scale_u;
    const float u = static_cast<float>((x - player_x) * scale_u * pixels_per_uv);
    const float v = static_cast<float>((z - player_z) * scale_v * pixels_per_uv);
    const float angle = minimap_rotation(yaw, rotates, quarter_turns);
    MinimapPoint p{u * std::cos(angle) - v * std::sin(angle),
                   u * std::sin(angle) + v * std::cos(angle)};
    const float distance = std::hypot(p.x, p.y);
    const float edge = (190.f / 2.f - 13.f) * hud_scale;
    p.clamped = clamp_marker && distance > edge;
    if (p.clamped) {
        const float ratio = edge / std::max(distance, 1.f);
        p.x *= ratio;
        p.y *= ratio;
    }
    return p;
}

} // namespace aimval
