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
inline void append_map_emitter(const MapEmitter&, unsigned, float, float,
                               const Point&, const Point&, std::vector<MapDraw>&) {}

inline void sort_map_draws(std::vector<MapDraw>&) {}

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

inline ParticleDraw prepare_particle(const ParticleInput&) { return {}; }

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
