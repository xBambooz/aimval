#pragma once

#include "av/core/step_surface.hpp"
#include "av/sim/collision.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace av::sim {

// Footstep surface of a map GLB material name from data/footstep-materials.json, or
// unknown_step_surface when the material has none.
[[nodiscard]] StepSurface step_surface_for_material(std::string_view material);

// Footstep surface lookup under a point. It holds the upward facing art triangles that carry a
// surface id, indexed by a horizontal grid (y is up). Impact audio can reuse at() on a hit point.
class StepSurfaceMap {
public:
    StepSurfaceMap() = default;
    // surfaces[i] and ignorePawn[i] describe triangles[i]. Triangles the pawn ignores, steep
    // triangles and triangles without a surface are left out. Empty spans mean none carry one.
    StepSurfaceMap(std::span<const Triangle> triangles, std::span<const StepSurface> surfaces,
                   std::span<const std::uint8_t> ignorePawn = {});

    // Surface of the highest triangle under feet within [feet.y - below, feet.y + above], or
    // unknown_step_surface. The window above lets a shallow water sheet win over the floor.
    [[nodiscard]] StepSurface at(Vec3 feet, double below = 0.6, double above = 0.5) const;
    [[nodiscard]] bool empty() const noexcept { return triangles_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return triangles_.size(); }

private:
    struct Entry {
        Triangle vertices;
        StepSurface surface;
    };
    static constexpr double cell = 4.0;
    [[nodiscard]] static std::int64_t key(std::int32_t x, std::int32_t z) noexcept
    {
        return (static_cast<std::int64_t>(x) << 32) ^ static_cast<std::uint32_t>(z);
    }

    std::vector<Entry> triangles_;
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> cells_;
};

}
