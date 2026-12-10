#include "av/sim/drill_body.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <numbers>

namespace {

using namespace av::sim;

const DrillBodies& bodies()
{
    static const auto result = DrillBodies::load(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json");
    return result;
}

// Horizontal offset of the skull capsule from the feet.
Vec3 head_offset(const DrillBodies::Pose& pose)
{
    DrillBodies::Shapes buffer;
    const auto shapes = bodies().place(ActorBody{}, pose, buffer);
    for (std::size_t i = 0; i < shapes.size(); ++i) {
        if (bodies().is_skull(i)) {
            return {shapes[i].center.x - pose.position.x, 0, shapes[i].center.z - pose.position.z};
        }
    }
    FAIL("no skull shape");
    return {};
}

}  // namespace

TEST_CASE("Head capsule offset turns with the actor yaw")
{
    const auto base = head_offset({});
    for (const double yaw : {0.4, 1.3, 2.9, -2.2}) {
        const auto turned = head_offset({{}, yaw});
        // The actor faces (sin yaw, cos yaw); the offset rotates with it.
        const double x = base.x * std::cos(yaw) + base.z * std::sin(yaw);
        const double z = -base.x * std::sin(yaw) + base.z * std::cos(yaw);
        CHECK(turned.x == doctest::Approx(x).epsilon(1e-6).scale(0.1));
        CHECK(turned.z == doctest::Approx(z).epsilon(1e-6).scale(0.1));
    }
}

TEST_CASE("Player hit shapes face where the player looks")
{
    // The head capsule sits on the face side of the feet; a player looking along map_forward
    // (-sin yaw, -cos yaw) must have it ahead of the feet, never behind.
    const auto facing = head_offset({{}, 0.0});
    MESSAGE("head offset at actor yaw 0: x=" << facing.x << " z=" << facing.z);
    for (const double view_yaw : {0.0, 0.7, 2.0, -1.4, 3.0}) {
        const auto pose = DrillBodies::player_pose({0, 0, 0}, view_yaw, 0);
        const auto offset = head_offset(pose);
        const double ahead = offset.x * -std::sin(view_yaw) + offset.z * -std::cos(view_yaw);
        const double base_ahead = facing.z;  // actor yaw 0 faces +z
        // Same side as the actor's own facing: sign of "ahead" matches the sign at yaw 0.
        CHECK((ahead > 0) == (base_ahead > 0));
        CHECK(std::abs(ahead) == doctest::Approx(std::abs(base_ahead)).epsilon(0.05).scale(0.05));
    }
}
