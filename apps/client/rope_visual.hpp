#pragma once

#include "av/sim/collision.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

namespace aimval {

// A map rope resampled into short pieces, bent toward each climber's hands and given a slow
// idle sway that is zero at both anchors. A rider leaning off the cable pulls only the nearby
// section, so the far end stays on its anchor.
inline std::vector<av::sim::Vec3> deform_rope(const av::sim::MapRope& rope,
                                              std::span<const av::sim::Vec3> hands,
                                              double seconds)
{
    std::vector<av::sim::Vec3> out;
    if (rope.points.size() < 2) return out;
    constexpr double piece = .4;
    std::vector<av::sim::Vec3> base;
    base.push_back(rope.points.front());
    for (std::size_t i = 0; i + 1 < rope.points.size(); ++i) {
        const av::sim::Vec3 a = rope.points[i], b = rope.points[i + 1];
        const double length = glm::length(b - a);
        if (length < 1e-6) continue;
        const auto count = std::max<std::size_t>(1, std::size_t(std::ceil(length / piece)));
        for (std::size_t k = 1; k <= count; ++k) {
            base.push_back(a + (b - a) * (static_cast<double>(k) / static_cast<double>(count)));
        }
    }
    if (base.size() < 2) return out;
    std::vector<double> along(base.size());
    for (std::size_t i = 1; i < base.size(); ++i) {
        along[i] = along[i - 1] + glm::length(base[i] - base[i - 1]);
    }
    const double total = std::max(along.back(), 1e-6);
    out.reserve(base.size());
    for (std::size_t i = 0; i < base.size(); ++i) {
        av::sim::Vec3 point = base[i];
        const auto previous = base[i > 0 ? i - 1 : 0];
        const auto next = base[i + 1 < base.size() ? i + 1 : base.size() - 1];
        auto tangent = next - previous;
        tangent = glm::length(tangent) > 1e-9 ? glm::normalize(tangent) : av::sim::Vec3{0, 1, 0};
        auto side = glm::cross(tangent, av::sim::Vec3{0, 1, 0});
        side = glm::length(side) > 1e-9 ? glm::normalize(side) : av::sim::Vec3{1, 0, 0};
        const double u = along[i] / total;
        const double anchored = std::sin(std::numbers::pi * u);
        point += side * (std::sin(seconds * 1.7 + u * 5.3) * .05 * anchored);
        point += av::sim::Vec3{0, 1, 0} * (std::sin(seconds * 1.3 + u * 3.1) * .035 * anchored);
        for (const auto& hand : hands) {
            constexpr double reach = 1.8;
            const double distance = glm::length(point - hand);
            if (distance >= reach) continue;
            const double x = 1 - distance / reach;
            const double weight = x * x * (3 - 2 * x) * .85;
            point += (hand - point) * weight;
        }
        out.push_back(point);
    }
    return out;
}

} // namespace aimval
