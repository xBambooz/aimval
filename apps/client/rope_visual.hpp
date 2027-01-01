#pragma once

#include "av/sim/collision.hpp"

#include <glm/geometric.hpp>
#include <algorithm>

namespace aimval {

struct RopeBend {
    av::sim::Vec3 center{};
    av::sim::Vec3 displacement{};
    double radius = 0;
};

inline RopeBend deform_rope(const av::sim::MapRope& rope,
                            std::optional<av::sim::Vec3> local_hand, double attached_seconds)
{
    if (!rope.bend || !local_hand || rope.points.size() < 2 ||
        attached_seconds < rope.bend->startTime) return {};

    const auto hand = *local_hand;
    auto center = rope.points.front();
    double nearest = glm::length(hand - center);
    for (std::size_t i = 1; i < rope.points.size(); ++i) {
        const auto a = rope.points[i - 1];
        const auto segment = rope.points[i] - a;
        const double length_squared = glm::dot(segment, segment);
        if (length_squared <= 0) continue;
        const auto point = a + segment * std::clamp(glm::dot(hand - a, segment) / length_squared, 0.0, 1.0);
        const double distance = glm::length(hand - point);
        if (distance < nearest) {
            nearest = distance;
            center = point;
        }
    }
    const double radius = std::min({rope.bend->distance, glm::length(center - rope.points.front()),
                                    glm::length(center - rope.points.back())});
    if (radius <= 0 || nearest <= 0 || nearest >= rope.bend->distance) return {};
    return {center, (hand - center) * (1 - nearest / rope.bend->distance), radius};
}

} // namespace aimval
