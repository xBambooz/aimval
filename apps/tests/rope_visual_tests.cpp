#include "rope_visual.hpp"

#include <array>

#include <glm/geometric.hpp>
#include <doctest/doctest.h>

TEST_CASE("Map rope visual resamples, keeps anchors and sways with time")
{
    av::sim::MapRope rope;
    rope.points = {{0, 0, 0}, {0, 0, 9}};
    const std::span<const av::sim::Vec3> no_hands;
    const auto first = aimval::deform_rope(rope, no_hands, 0);
    REQUIRE(first.size() > 20);
    CHECK(glm::length(first.front() - rope.points.front()) < 1e-9);
    CHECK(glm::length(first.back() - rope.points.back()) < 1e-9);
    const auto later = aimval::deform_rope(rope, no_hands, 1.3);
    REQUIRE(later.size() == first.size());
    const auto middle = first.size() / 2;
    CHECK(glm::length(later[middle] - first[middle]) > 1e-4);
}

TEST_CASE("Map rope visual bends toward a climber hand with falloff")
{
    av::sim::MapRope rope;
    rope.points = {{0, 0, 0}, {0, 0, 10}};
    const auto straight = aimval::deform_rope(rope, {}, 0);
    const std::array hand{av::sim::Vec3{0.8, 0, 5}};
    const auto held = aimval::deform_rope(rope, hand, 0);
    REQUIRE(held.size() == straight.size());
    auto nearest = std::size_t{};
    auto best = 1e9;
    for (std::size_t i = 0; i < straight.size(); ++i) {
        const auto distance = glm::length(straight[i] - hand.front());
        if (distance < best) {
            best = distance;
            nearest = i;
        }
    }
    CHECK(glm::length(held[nearest] - hand.front()) < best - .1);
    CHECK(glm::length(held.front() - rope.points.front()) < 1e-9);
    CHECK(glm::length(held.back() - rope.points.back()) < 1e-9);
}
