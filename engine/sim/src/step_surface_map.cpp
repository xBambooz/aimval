#include "av/sim/step_surface_map.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/geometric.hpp>

namespace av::sim {

namespace {

// Walkable enough to be stood on. Walls and ceilings never decide a footstep.
constexpr double min_up = 0.3;

}

StepSurfaceMap::StepSurfaceMap(std::span<const Triangle> triangles,
                               std::span<const StepSurface> surfaces,
                               std::span<const std::uint8_t> ignorePawn)
{
    if (surfaces.size() != triangles.size()) return;
    for (std::size_t i = 0; i < triangles.size(); ++i) {
        if (surfaces[i] == unknown_step_surface || (i < ignorePawn.size() && ignorePawn[i])) continue;
        const auto& t = triangles[i];
        const auto normal = glm::cross(glm::dvec3(t[1] - t[0]), glm::dvec3(t[2] - t[0]));
        const auto length = glm::length(normal);
        if (!(length > 1e-12) || std::abs(normal.y) / length < min_up) continue;
        const auto index = static_cast<std::uint32_t>(triangles_.size());
        triangles_.push_back({t, surfaces[i]});
        const auto lo = [&](int axis) {
            return std::min({t[0][axis], t[1][axis], t[2][axis]});
        };
        const auto hi = [&](int axis) {
            return std::max({t[0][axis], t[1][axis], t[2][axis]});
        };
        const auto x0 = static_cast<std::int32_t>(std::floor(lo(0) / cell));
        const auto x1 = static_cast<std::int32_t>(std::floor(hi(0) / cell));
        const auto z0 = static_cast<std::int32_t>(std::floor(lo(2) / cell));
        const auto z1 = static_cast<std::int32_t>(std::floor(hi(2) / cell));
        for (auto x = x0; x <= x1; ++x) {
            for (auto z = z0; z <= z1; ++z) cells_[key(x, z)].push_back(index);
        }
    }
}

StepSurface StepSurfaceMap::at(Vec3 feet, double below, double above) const
{
    const auto found = cells_.find(key(static_cast<std::int32_t>(std::floor(feet.x / cell)),
                                       static_cast<std::int32_t>(std::floor(feet.z / cell))));
    if (found == cells_.end()) return unknown_step_surface;
    StepSurface result = unknown_step_surface;
    double best = -std::numeric_limits<double>::infinity();
    for (const auto index : found->second) {
        const auto& v = triangles_[index].vertices;
        // Barycentric coordinates in the horizontal plane, then the height of the plane there.
        const double ax = v[0].x, az = v[0].z;
        const double bx = v[1].x - ax, bz = v[1].z - az;
        const double cx = v[2].x - ax, cz = v[2].z - az;
        const double det = bx * cz - bz * cx;
        if (std::abs(det) < 1e-12) continue;
        const double px = feet.x - ax, pz = feet.z - az;
        const double u = (px * cz - pz * cx) / det;
        const double w = (bx * pz - bz * px) / det;
        constexpr double edge = 1e-6;
        if (u < -edge || w < -edge || u + w > 1 + edge) continue;
        const double y = v[0].y + u * (v[1].y - v[0].y) + w * (v[2].y - v[0].y);
        if (y < feet.y - below || y > feet.y + above || y <= best) continue;
        best = y;
        result = triangles_[index].surface;
    }
    return result;
}

}
