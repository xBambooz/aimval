#pragma once

#include "av/sim/movement.hpp"

#include <array>
#include <cmath>
#include <glm/geometric.hpp>
#include <optional>

namespace aimval {

// Returns extra travel in metres, or an unknown path if no clear bend was found.
template<class Blocked>
std::optional<double> footstep_path_difference(av::sim::Vec3 eye, av::sim::Vec3 source,
                                               bool direct_blocked, const Blocked& blocked)
{
    const auto delta = source - eye;
    const double direct = glm::length(delta);
    if (!direct_blocked || direct == 0) return 0.0;
    const auto direction = delta / direct;
    const auto axis = std::abs(direction.y) < .99 ? av::sim::Vec3{0, 1, 0} : av::sim::Vec3{1, 0, 0};
    const auto side = glm::normalize(glm::cross(direction, axis));
    const auto up = glm::cross(side, direction);
    const auto midpoint = eye + delta * .5;
    const std::array bends{side, -side, up, -up};
    // shortcut: up to 32 traces through single bends, use acoustic map data for multi-bend routes.
    for (const double offset : {1., 2., 4., 8.}) {
        for (const auto bend_direction : bends) {
            const auto bend = midpoint + bend_direction * offset;
            // Cross the bend by 1 mm so rays that exclude endpoints still see a wall at the joint.
            const auto eye_end = bend + glm::normalize(bend - eye) * .001;
            const auto source_end = bend + glm::normalize(bend - source) * .001;
            if (!blocked(eye, eye_end) && !blocked(source, source_end))
                return 2.0 * std::hypot(direct * .5, offset) - direct;
        }
    }
    return std::nullopt;
}

}
