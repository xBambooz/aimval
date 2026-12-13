#include "av/sim/drill_body.hpp"

#include <doctest/doctest.h>

#include <algorithm>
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

namespace {

double distance(const Vec3& a, const Vec3& b)
{
    const double dx = a.x - b.x;
    const double dy = a.y - b.y;
    const double dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

}  // namespace

TEST_CASE("Animated player shapes stay on their bones") {
    const ActorBody body{.weapon = std::string("vandal")};
    const auto stand = DrillBodies::player_pose(DrillBodies::PlayerMotion{});
    DrillBodies::Shapes standBuffer;
    const auto standShapes = bodies().place(body, stand, standBuffer);
    std::array<double, DrillBodies::shapeCount> attached{};
    for (std::size_t i = 0; i < standShapes.size(); ++i) {
        const auto bone = bodies().bone_center(body, stand, bodies().shape_bone(i));
        REQUIRE(bone.has_value());
        attached[i] = distance(standShapes[i].center, *bone);
    }

    struct State {
        const char* name;
        DrillBodies::PlayerMotion motion;
    };
    const std::array states{
        State{"walk", {Vec3{}, Vec3{0, 0, 2.97}, 0.0, 0.0, true, 0.0}},
        State{"strafe", {Vec3{}, Vec3{2.97, 0, 0}, 0.0, 0.0, true, 0.0}},
        State{"run", {Vec3{}, Vec3{0, 0, 5.4}, 0.0, 0.0, true, 0.0}},
        State{"crouchWalk", {Vec3{}, Vec3{0, 0, 1.62}, 0.0, 1.0, true, 0.0}},
        State{"jump", {Vec3{}, Vec3{0.5, 3.5, 1.0}, 0.0, 0.0, false, 0.0}},
        State{"fall", {Vec3{}, Vec3{0.5, -3.5, 1.0}, 0.0, 0.0, false, 0.0}},
    };
    // Head, torso, limbs.
    std::array<double, 3> oldMax{}, newMax{};
    for (const auto& state : states) {
        for (const double seconds : {0.1, 0.3, 0.5, 0.7}) {
            auto motion = state.motion;
            motion.seconds = seconds;
            const auto animatedPose = DrillBodies::player_pose(motion);
            const auto staticPose =
                DrillBodies::player_pose(motion.feet, motion.viewYaw, motion.crouch);
            DrillBodies::Shapes animatedBuffer;
            DrillBodies::Shapes staticBuffer;
            const auto animated = bodies().place(body, animatedPose, animatedBuffer);
            const auto statics = bodies().place(body, staticPose, staticBuffer);
            for (std::size_t i = 0; i < animated.size(); ++i) {
                const auto bone = bodies().bone_center(body, animatedPose, bodies().shape_bone(i));
                REQUIRE(bone.has_value());
                const auto gap = [&](const HitShape& shape) {
                    return std::max(0.0, distance(shape.center, *bone) - attached[i]);
                };
                const double oldGap = gap(statics[i]);
                const double newGap = gap(animated[i]);
                int group = 1;
                const auto name = bodies().shape_bone(i);
                if (animated[i].zone == HitZone::head) {
                    group = 0;
                } else if (name.starts_with("L_") || name.starts_with("R_")) {
                    for (const std::string_view part : {"Hip", "Knee", "Foot", "Toe", "Shoulder",
                                                        "Elbow", "Hand", "Thumb", "Index",
                                                        "Middle", "Pinky", "Ring"}) {
                        if (name.find(part) != name.npos) {
                            group = 2;
                            break;
                        }
                    }
                }
                oldMax[group] = std::max(oldMax[group], oldGap);
                newMax[group] = std::max(newMax[group], newGap);
            }
        }
    }
    MESSAGE("largest shape to bone gap (m), static -> animated: head "
        << oldMax[0] << " -> " << newMax[0] << ", torso " << oldMax[1] << " -> "
        << newMax[1] << ", limbs " << oldMax[2] << " -> " << newMax[2]);
    for (const std::size_t group : {0u, 1u, 2u}) {
        CHECK(newMax[group] < 0.02);
    }
}

TEST_CASE("Animated walk head shape stays on the head bone")
{
    const DrillBodies::PlayerMotion walk{Vec3{}, Vec3{0, 0, 3.0}, 0.0, 0.0, true, 0.0};
    const auto sample = [walk](double seconds, Vec3& skull, Vec3& head) {
        auto motion = walk;
        motion.seconds = seconds;
        const auto pose = DrillBodies::player_pose(motion);
        DrillBodies::Shapes buffer;
        const auto shapes = bodies().place(ActorBody{}, pose, buffer);
        const auto bone = bodies().bone_center(ActorBody{}, pose, "Head");
        REQUIRE(bone.has_value());
        head = *bone;
        skull = {};
        bool found = false;
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            if (bodies().is_skull(i)) {
                skull = shapes[i].center;
                found = true;
                break;
            }
        }
        REQUIRE(found);
    };

    Vec3 skull, head;
    sample(0.05, skull, head);
    const Vec3 start = skull;
    const double attached = distance(skull, head);
    double moved = 0;
    double drift = 0;
    for (const double seconds : {0.2, 0.4, 0.6, 0.8}) {
        CAPTURE(seconds);
        sample(seconds, skull, head);
        moved = std::max(moved, distance(skull, start));
        drift = std::max(drift, std::abs(distance(skull, head) - attached));
    }
    MESSAGE("walk head travel " << moved << " m, offset drift " << drift << " m");
    CHECK(moved > 0.01);  // The head shape follows the walk clip, not a static pose.
    CHECK(drift < 0.02);  // And stays on the head bone within 2 cm.
}

TEST_CASE("DrillBodies scratch reuse matches fresh place output across pose variants")
{
    const auto check_equal = [](const HitShape& a, const HitShape& b) {
        CHECK(a.kind == b.kind);
        CHECK(a.zone == b.zone);
        CHECK(a.center.x == b.center.x);
        CHECK(a.center.y == b.center.y);
        CHECK(a.center.z == b.center.z);
        CHECK(a.orientation.w == b.orientation.w);
        CHECK(a.orientation.x == b.orientation.x);
        CHECK(a.orientation.y == b.orientation.y);
        CHECK(a.orientation.z == b.orientation.z);
        CHECK(a.radius == b.radius);
        CHECK(a.halfLength == b.halfLength);
        CHECK(a.halfExtents.x == b.halfExtents.x);
        CHECK(a.halfExtents.y == b.halfExtents.y);
        CHECK(a.halfExtents.z == b.halfExtents.z);
    };

    struct Case {
        const char* label;
        ActorBody body;
        DrillBodies::Pose pose;
    };

    const ActorBody unarmed{};
    const ActorBody vandal{.weapon = std::string("vandal")};
    const ActorBody vandalAds{.weapon = std::string("vandal"), .weaponPose = std::string("ads")};
    const ActorBody sphere{.shape = BodyShape::sphere, .headSize = 0.5};

    DrillBodies::Pose standPose{{1.0, 0.2, -5.0}, 0.7, 1.0, 0.0};
    standPose.walkTime = 0.42;
    auto crouchMidPose = standPose;
    crouchMidPose.crouch = 0.5;
    auto crouchPose = standPose;
    crouchPose.crouch = 1.0;
    auto walkPose = standPose;
    walkPose.moving = true;
    walkPose.velocity = {1.5, 0.0, 2.5};
    walkPose.hasVelocity = true;
    auto runPose = walkPose;
    runPose.running = true;
    runPose.velocity = {0.0, 0.0, 5.4};
    auto jumpPose = standPose;
    jumpPose.airPhase = 1;
    jumpPose.airTime = 0.15;
    auto fallPose = standPose;
    fallPose.airPhase = 2;
    fallPose.airTime = 0.25;
    auto pitchPose = standPose;
    pitchPose.pitch = -0.35;

    const std::array cases{
        Case{"unarmed_stand", unarmed, standPose},
        Case{"vandal_crouch_mid", vandal, crouchMidPose},
        Case{"vandal_ads_crouch", vandalAds, crouchPose},
        Case{"vandal_walk", vandal, walkPose},
        Case{"vandal_ads_run", vandalAds, runPose},
        Case{"vandal_jump", vandal, jumpPose},
        Case{"vandal_fall", vandal, fallPose},
        Case{"vandal_pitch", vandal, pitchPose},
        Case{"sphere", sphere, standPose},
        Case{"unarmed_walk_after_sphere", unarmed, walkPose},
    };

    DrillBodies::Scratch reusedScratch;
    for (const auto& entry : cases) {
        CAPTURE(entry.label);
        DrillBodies::Scratch freshScratch;
        DrillBodies::Shapes freshBuf, reusedBuf, defaultBuf;
        const auto fresh = bodies().place(entry.body, entry.pose, freshBuf, freshScratch);
        const auto reused = bodies().place(entry.body, entry.pose, reusedBuf, reusedScratch);
        const auto fallback = bodies().place(entry.body, entry.pose, defaultBuf);
        REQUIRE(fresh.size() == reused.size());
        REQUIRE(fresh.size() == fallback.size());
        for (std::size_t i = 0; i < fresh.size(); ++i) {
            check_equal(fresh[i], reused[i]);
            check_equal(fresh[i], fallback[i]);
        }
    }
}
