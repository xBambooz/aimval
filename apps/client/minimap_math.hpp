#pragma once

#include "av/sim/hitscan.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string_view>

#include <glm/vec3.hpp>

namespace aimval {

inline bool supports_minimap(std::string_view map)
{
    return !map.empty() && map != "range";
}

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

// The fixed view fits the map texture inside the circle at the default zoom.
inline constexpr float minimap_fixed_fraction = .88f;
inline constexpr float minimap_centered_pixels_per_meter = .9f;
// shortcut: blockers narrower than one ray interval can be missed, use a swept sector query if needed.
inline constexpr std::size_t minimap_sight_samples = 128;
inline constexpr float minimap_sight_half_angle = .65f;
inline constexpr float minimap_sight_range = 100.f;
using MinimapSight = std::array<float, minimap_sight_samples>;

// Fan(directions, limit, distances) casts all the rays from the player's eye.
template<class Fan>
MinimapSight minimap_sight(float yaw, Fan&& fan)
{
    std::array<glm::dvec3, minimap_sight_samples> directions;
    std::array<double, minimap_sight_samples> distances;
    for (std::size_t i = 0; i < directions.size(); ++i) {
        const auto fraction = static_cast<float>(i) / static_cast<float>(directions.size() - 1);
        const double angle = yaw + std::lerp(-minimap_sight_half_angle, minimap_sight_half_angle, fraction);
        directions[i] = {-std::sin(angle), 0, -std::cos(angle)};
    }
    fan(directions, minimap_sight_range, distances);
    MinimapSight reach{};
    std::ranges::transform(distances, reach.begin(), [](double d) { return static_cast<float>(d); });
    return reach;
}

struct MinimapSightCache {
    av::sim::ProjectileWorld world;
    av::sim::Vec3 eye;
    float yaw;
    MinimapSight reach;

    MinimapSightCache(const av::sim::ProjectileWorld& solid, av::sim::Vec3 origin, float angle)
        : world(solid), eye(origin), yaw(angle),
          reach(minimap_sight(angle, [&](const auto& directions, float limit, auto& distances) {
              solid.solid_fan(origin, directions, limit, distances);
          })) {}

    bool matches(const av::sim::ProjectileWorld& solid, av::sim::Vec3 origin, float angle) const
    {
        return eye == origin && yaw == angle && world.shares_solid_geometry(solid);
    }
};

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
    const double pixels_per_uv = minimap_centered_pixels_per_meter * zoom * hud_scale / scale_u;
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
