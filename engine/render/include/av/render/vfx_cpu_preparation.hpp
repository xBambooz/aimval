#pragma once

#include "av/render/spatial_lighting.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace av::vfx_cpu {

// Pure CPU preparation. Call on the owner in serial mode, or use disjoint
// emitter/particle ranges with immutable frame inputs and job-private outputs.
// No resources, context, RNG, or mutable scene state may enter a worker.
using Point = std::array<float, 3>;
struct MapEmitter {
    Point position{}, velocity{};
    float rate{}, lifetime{};
    bool card{};
    Point spread{};
};
struct MapDraw {
    Point position;
    float age{}, depth{};
    unsigned emitter{};
};

// Inputs come from the existing validated map sidecar. Preserve float
// iteration and emission order, including equal-depth ties. The caller
// clears output on the owner and concatenates contiguous ranges in order.
inline void append_map_emitter(const MapEmitter& data, unsigned index,
                               float seconds, float density, const Point& eye,
                               const Point& forward, std::vector<MapDraw>& out)
{
    if (!(density > 0)) return;
    const auto append = [&](float age, float birth) {
        MapDraw draw{data.position, age, 0, index};
        // Stable per particle offset: the birth time hashes to the same point every frame.
        const float key = birth * 12.9898f + static_cast<float>(index) * 78.233f;
        for (std::size_t axis = 0; axis < draw.position.size(); ++axis) {
            if (data.spread[axis] != 0) {
                const float h = std::sin(key + static_cast<float>(axis) * 37.719f) * 43758.5453f;
                draw.position[axis] += data.spread[axis] * (2 * (h - std::floor(h)) - 1);
            }
            draw.position[axis] += data.velocity[axis] * age;
            draw.depth += (draw.position[axis] - eye[axis]) * forward[axis];
        }
        out.push_back(draw);
    };
    if (data.card) {
        append(0, 0);
    } else {
        const float period = 1 / (data.rate * (std::min)(density, 1.0f));
        const float first_age = std::fmod(seconds, period);
        for (float age = first_age; age < data.lifetime; age += period)
            append(age, std::round((seconds - age) / period));
    }
}

inline void sort_map_draws(std::vector<MapDraw>& draws)
{
    std::stable_sort(draws.begin(), draws.end(), [](const MapDraw& a, const MapDraw& b) {
        return a.depth > b.depth;
    });
}

// Ground shadow caster metadata, not cascade culling. Preserve the original
// inclusive 64 m boundary and instance order; GPU buffer management stays put.
inline std::optional<std::array<float, 4>> ground_caster(
    const Point& p, float scale, bool corpse_puck, const Point& eye)
{
    if (corpse_puck) return std::nullopt;
    const float dx = p[0] - eye[0], dy = p[1] - eye[1], dz = p[2] - eye[2];
    if (dx * dx + dy * dy + dz * dz > 64 * 64) return std::nullopt;
    return std::array<float, 4>{p[0], p[1], p[2], scale};
}

struct ParticleInput {
    Point position{}, velocity{};
    float age{}, life{}, gravity{}, size0{}, size1{};
    std::array<float, 4> tint{};
    float spin{}, spin_rate{}, seed{};
    int mode{};
};
struct ParticleDraw {
    Point position{};
    std::array<float, 4> tint{};
    float size{}, spin{}, life{}, seed{};
};

inline ParticleDraw prepare_particle(const ParticleInput& p)
{
    const float u01 = p.life > 0.f ? std::clamp(p.age / p.life, 0.f, 1.f) : 1.f;
    return {
        {p.position[0] + p.velocity[0] * p.age,
         p.position[1] + p.velocity[1] * p.age + .5f * p.gravity * p.age * p.age,
         p.position[2] + p.velocity[2] * p.age},
        {p.tint[0], p.tint[1], p.tint[2],
         p.tint[3] * (p.mode == 4 ? 1.f : (1.f - u01) * (1.f - u01))},
        p.size0 + (p.size1 - p.size0) * u01,
        p.spin + p.spin_rate * p.age, p.mode == 4 ? 1.f - u01 : 1.f,
        p.mode == 4 ? p.seed : 0.f
    };
}

// A range is independently computable only when the index has been frozen
// and visibility is safe for concurrent queries (including captured objects).
// This is deliberately not a scheduler; the owner supplies equal-size,
// disjoint spans and validates the Phase 00 generation after all jobs join.
// No partial result should be published following cancellation.
template<class Visible>
inline void sample_lighting_range(const SpatialLightingIndex& index,
                                  std::span<const Point> positions,
                                  std::span<SpatialLightingSample> output,
                                  Visible&& visible)
{
    // The contract requires equal sizes; no writes on mismatch.
    if (positions.size() != output.size()) return;
    for (std::size_t i = 0; i < positions.size(); ++i)
        output[i] = index.sample(positions[i], visible);
}

} // namespace av::vfx_cpu
