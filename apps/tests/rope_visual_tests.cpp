#include "rope_visual.hpp"

#include <doctest/doctest.h>

TEST_CASE("Map rope bends only near a local hand after the authored delay")
{
    av::sim::MapRope rope;
    rope.points = {{0, 0, 0}, {0, 0, 10}};
    const av::sim::Vec3 hand{.5, 0, 5};
    CHECK(aimval::deform_rope(rope, hand, 1).radius == 0);

    rope.bend = av::sim::MapRope::Bend{"cable", 2, .25, {}};
    CHECK(aimval::deform_rope(rope, {}, 1).radius == 0);
    CHECK(aimval::deform_rope(rope, hand, .24).radius == 0);
    const auto held = aimval::deform_rope(rope, hand, .25);
    CHECK((held.center == av::sim::Vec3{0, 0, 5}));
    CHECK(held.displacement.x == doctest::Approx(.375));
    CHECK(held.radius == 2);
    CHECK(aimval::deform_rope(rope, hand, 10).displacement == held.displacement);
    CHECK(aimval::deform_rope(rope, av::sim::Vec3{.5, 0, .2}, 1).radius == doctest::Approx(.2));
    CHECK(aimval::deform_rope(rope, av::sim::Vec3{3, 0, 5}, 1).radius == 0);
}
