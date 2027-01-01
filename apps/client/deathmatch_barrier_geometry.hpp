#pragma once

#include "av/net/deathmatch_boundary.hpp"
#include "av/net/deathmatch_layout.hpp"

#include <algorithm>
#include <array>
#include <numbers>
#include <vector>

namespace aimval {

inline constexpr double deathmatch_barrier_range = 36.;
inline constexpr double deathmatch_barrier_sagitta = .015;

[[nodiscard]] inline bool deathmatch_barrier_in_range(
    const av::net::DeathmatchBoundary& boundary, const std::array<float, 3>& eye)
{
    return boundary.valid() &&
        std::abs(boundary.range(eye[0], eye[2]) - boundary.radius()) < deathmatch_barrier_range;
}

struct DeathmatchBarrierQuadVertex {
    std::array<float, 3> position;
    std::array<float, 2> uv;
    std::array<float, 2> world_uv;
    std::array<float, 2> size_m;
};

template<class Emit>
void emit_deathmatch_wall_quads(const av::net::DeathmatchWallState& walls, Emit emit)
{
    if (!walls.valid() || !walls.walls) return;
    for (std::size_t i = 0; i < walls.count; ++i) {
        if (!(walls.standing & (std::uint64_t{1} << i))) continue;
        const auto& wall = (*walls.walls)[i];
        const float width_m = static_cast<float>(std::hypot(wall.bx - wall.ax, wall.bz - wall.az));
        const float height_m = static_cast<float>(wall.height);
        const std::array<float, 2> size_m{width_m, height_m};
        const float wu = width_m * 10.f, wv = height_m * 10.f;
        const DeathmatchBarrierQuadVertex a{{float(wall.ax), float(wall.y), float(wall.az)}, {0.f, 1.f}, {0.f, wv}, size_m};
        const DeathmatchBarrierQuadVertex b{{float(wall.bx), float(wall.y), float(wall.bz)}, {1.f, 1.f}, {wu, wv}, size_m};
        const DeathmatchBarrierQuadVertex topA{{float(wall.ax), float(wall.y + wall.height), float(wall.az)}, {0.f, 0.f}, {0.f, 0.f}, size_m};
        const DeathmatchBarrierQuadVertex topB{{float(wall.bx), float(wall.y + wall.height), float(wall.bz)}, {1.f, 0.f}, {wu, 0.f}, size_m};
        for (const auto& vertex : {a, topA, b, b, topA, topB}) emit(vertex);
    }
}

template<class Emit>
void emit_deathmatch_walls(const av::net::DeathmatchWallState& walls, Emit emit)
{
    if (!walls.valid() || !walls.walls) return;
    for (std::size_t i = 0; i < walls.count; ++i) {
        if (!(walls.standing & (std::uint64_t{1} << i))) continue;
        const auto& wall = (*walls.walls)[i];
        const auto band = [&](double low, double high, float alpha) {
            const std::array a{float(wall.ax), float(wall.y + low), float(wall.az)};
            const std::array b{float(wall.bx), float(wall.y + low), float(wall.bz)};
            const std::array topA{a[0], float(wall.y + high), a[2]};
            const std::array topB{b[0], float(wall.y + high), b[2]};
            for (const auto& vertex : {a, topA, b, b, topA, topB}) emit(vertex, alpha);
        };
        band(0.012, 0.06, 0.75f);
        band(0.06, wall.height, 0.30f);
    }
}

class DeathmatchBarrierCircle {
public:
    void update(const av::net::DeathmatchBoundary& boundary) {
        if (boundary_ == boundary) return;
        boundary_ = boundary;
        const auto radius = boundary.radius();
        const auto segment_angle = 2 * std::acos(1 - std::min(1., deathmatch_barrier_sagitta / radius));
        const auto count = std::max(32u, static_cast<unsigned>(std::ceil(2 * std::numbers::pi / segment_angle)));
        ring_.resize(count);
        for (unsigned i = 0; i < count; ++i) {
            const double angle = i * (2 * std::numbers::pi / count);
            ring_[i] = {boundary.center_x() + std::cos(angle) * radius,
                        boundary.center_z() + std::sin(angle) * radius};
        }
    }

    [[nodiscard]] const auto& ring() const { return ring_; }

    template<class Emit>
    void emit(const std::array<float, 3>& eye, Emit emit_vertex) const {
        if (!deathmatch_barrier_in_range(boundary_, eye)) return;
        for (std::size_t i = 0; i < ring_.size(); ++i) {
            const auto& a = ring_[i];
            const auto& b = ring_[(i + 1) % ring_.size()];
            const auto distance = std::hypot((a[0] + b[0]) * .5 - eye[0], (a[1] + b[1]) * .5 - eye[2]);
            if (distance - std::hypot(a[0] - b[0], a[1] - b[1]) * .5 >= deathmatch_barrier_range)
                continue;
            const auto point = [&](const auto& p, float height) {
                return std::array{static_cast<float>(p[0]), eye[1] + height, static_cast<float>(p[1])};
            };
            const auto low_a = point(a, -12.f), high_a = point(a, 12.f);
            const auto low_b = point(b, -12.f), high_b = point(b, 12.f);
            for (const auto& vertex : {low_a, high_a, low_b, low_b, high_a, high_b})
                emit_vertex(vertex);
        }
    }

    template<class Emit>
    void emit_quads(const std::array<float, 3>& eye, Emit emit_vertex) const {
        if (!deathmatch_barrier_in_range(boundary_, eye)) return;
        for (std::size_t i = 0; i < ring_.size(); ++i) {
            const auto& a = ring_[i];
            const auto& b = ring_[(i + 1) % ring_.size()];
            const float width_m = static_cast<float>(std::hypot(a[0] - b[0], a[1] - b[1]));
            const auto distance = std::hypot((a[0] + b[0]) * .5 - eye[0], (a[1] + b[1]) * .5 - eye[2]);
            if (distance - width_m * .5 >= deathmatch_barrier_range)
                continue;
            const std::array<float, 2> size_m{width_m, 24.f};
            const float wu = width_m * 10.f, wv = 240.f;
            const DeathmatchBarrierQuadVertex low_a{{float(a[0]), eye[1] - 12.f, float(a[1])}, {0.f, 1.f}, {0.f, wv}, size_m};
            const DeathmatchBarrierQuadVertex high_a{{float(a[0]), eye[1] + 12.f, float(a[1])}, {0.f, 0.f}, {0.f, 0.f}, size_m};
            const DeathmatchBarrierQuadVertex low_b{{float(b[0]), eye[1] - 12.f, float(b[1])}, {1.f, 1.f}, {wu, wv}, size_m};
            const DeathmatchBarrierQuadVertex high_b{{float(b[0]), eye[1] + 12.f, float(b[1])}, {1.f, 0.f}, {wu, 0.f}, size_m};
            for (const auto& vertex : {low_a, high_a, low_b, low_b, high_a, high_b})
                emit_vertex(vertex);
        }
    }

private:
    av::net::DeathmatchBoundary boundary_{};
    std::vector<std::array<double, 2>> ring_;
};

} // namespace aimval
