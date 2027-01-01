#include "av/sim/drill_body.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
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

TEST_CASE("DrillBodies keep their rig after a same-size rules edit replaces the cache")
{
    namespace fs = std::filesystem;
    const auto path = fs::path(AV_TEST_SCRATCH) / "body-reload.json";
    fs::create_directories(path.parent_path());
    auto rules = nlohmann::json::parse(std::ifstream(
        fs::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json"));
    const auto write = [&](double radius) {
        rules.at("hitboxes").at("sphereRadius") = radius;
        std::ofstream(path) << rules;
    };
    write(0.41);
    const auto stamp = fs::last_write_time(path);
    const auto size = fs::file_size(path);
    DrillBodies::Shapes before, after;
    const DrillBodies::Pose walk{.walkTime = 0.3, .moving = true};
    REQUIRE(DrillBodies::load(path).place({}, walk, before).size() == before.size());
    const auto repeat = DrillBodies::load(path);
    const auto original = DrillBodies::load_round_rules(path);
    auto expected = rules;
    expected.erase("hitboxes");
    CHECK(original == expected);
    rules.at("combat").at("playerHealth") = 123;
    write(0.42);
    REQUIRE(fs::file_size(path) == size);
    fs::last_write_time(path, stamp);
    const auto updated = DrillBodies::load_round_rules(path);
    CHECK(updated.at("combat").at("playerHealth") == 123);
    const auto changed = DrillBodies::load(path);
    CHECK(DrillBodies::load_round_rules(path) == updated);
    CHECK(original == expected);
    fs::remove(path);
    CHECK_THROWS_AS(DrillBodies::load_round_rules(path), fs::filesystem_error);
    CHECK_THROWS_AS(DrillBodies::load(path), fs::filesystem_error);
    REQUIRE(repeat.place({}, walk, after).size() == before.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        CHECK(before[i].center == after[i].center);
    }
    const ActorBody sphere{.shape = BodyShape::sphere};
    CHECK(repeat.place(sphere, {}, after).front().radius == 0.41);
    CHECK(changed.place(sphere, {}, after).front().radius == 0.42);
}

TEST_CASE("Hitboxes follow new attachment chains and other bones remain queryable")
{
    namespace fs = std::filesystem;
    const auto path = fs::path(AV_TEST_SCRATCH) / "finger-hitbox.json";
    fs::create_directories(path.parent_path());
    auto rules = nlohmann::json::parse(std::ifstream(
        fs::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json"));
    auto& attachment = rules.at("hitboxes").at("attachments").at(0);
    attachment.at("bone") = "L_Index3";
    attachment.at("centerCm") = {0, 0, 0};
    std::ofstream(path) << rules;
    const auto changed = DrillBodies::load(path);
    fs::remove(path);

    DrillBodies::Shapes shapes;
    for (double time : {0.0, 0.35}) {
        const DrillBodies::Pose pose{.pitch = 0.2, .walkTime = time, .moving = true};
        const auto finger = bodies().bone_center({}, pose, "L_Index3");
        REQUIRE(finger.has_value());
        CHECK(changed.place({}, pose, shapes).front().center == *finger);
    }
}

TEST_CASE("Repeated stances preserve exact pitch and apply the current world transform")
{
    ActorBody body{.weapon = "vandal"};
    DrillBodies::Shapes initial, repeated, fresh;
    DrillBodies::Pose pose{.pitch = 0.2};
    REQUIRE(bodies().place(body, pose, initial).size() == initial.size());
    pose.position = {1, 2, -4};
    pose.yaw = 0.75;
    pose.scale = 1.25;
    pose.walkTime = 0.8;
    body.headSize = 0.9;
    // Unknown motions use the same stand clip through the full skeleton path.
    auto fallback = body;
    fallback.motion = "unknown";
    for (double pitch : {0.2, 0.200001, 0.2}) {
        pose.pitch = pitch;
        REQUIRE(bodies().place(body, pose, repeated).size() == repeated.size());
        REQUIRE(bodies().place(fallback, pose, fresh).size() == fresh.size());
        for (std::size_t i = 0; i < repeated.size(); ++i) {
            CHECK(repeated[i].center == fresh[i].center);
            CHECK(repeated[i].orientation == fresh[i].orientation);
            CHECK(repeated[i].radius == fresh[i].radius);
            CHECK(repeated[i].halfLength == fresh[i].halfLength);
            CHECK(repeated[i].halfExtents == fresh[i].halfExtents);
        }
    }
}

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

TEST_CASE("Player pitch tilts head and upper body while clamping and keeping pelvis stationary")
{
    DrillBodies::PlayerMotion flat{};
    const auto flatPose = DrillBodies::player_pose(flat);
    CHECK(flatPose.pitch == 0.0);

    auto down = flat;
    down.pitch = -0.8;
    const auto downPose = DrillBodies::player_pose(down);
    CHECK(downPose.pitch == doctest::Approx(-0.8));

    auto extreme = flat;
    extreme.pitch = -2.5;
    CHECK(DrillBodies::player_pose(extreme).pitch == doctest::Approx(-1.35));

    const ActorBody body{.weapon = std::string("vandal")};
    const auto flatHead = bodies().bone_center(body, flatPose, "Head");
    const auto downHead = bodies().bone_center(body, downPose, "Head");
    const auto flatHand = bodies().bone_center(body, flatPose, "R_Hand");
    const auto downHand = bodies().bone_center(body, downPose, "R_Hand");
    const auto flatPelvis = bodies().bone_center(body, flatPose, "Pelvis");
    const auto downPelvis = bodies().bone_center(body, downPose, "Pelvis");
    REQUIRE(flatHead.has_value());
    REQUIRE(downHead.has_value());
    REQUIRE(flatHand.has_value());
    REQUIRE(downHand.has_value());
    REQUIRE(flatPelvis.has_value());
    REQUIRE(downPelvis.has_value());

    // At viewYaw 0 the player looks along -Z, so looking down pitches the head toward -Z.
    CHECK(downHand->y < flatHand->y);
    CHECK(downHead->z < flatHead->z);
    CHECK(downPelvis->x == doctest::Approx(flatPelvis->x).epsilon(1e-6));
    CHECK(downPelvis->y == doctest::Approx(flatPelvis->y).epsilon(1e-6));
    CHECK(downPelvis->z == doctest::Approx(flatPelvis->z).epsilon(1e-6));
}

TEST_CASE("Compact rendered skulls match corresponding full analytical shapes")
{
    const auto compare = [](const ActorBody& body, const DrillBodies::Pose& pose, bool subsetFirst) {
        DrillBodies::Shapes full, compact;
        const auto skull = [&] { return bodies().place_skulls(body, pose, compact); };
        const auto all = [&] { return bodies().place(body, pose, full); };
        std::span<const HitShape> a, b;
        if (subsetFirst) { b = skull(); a = all(); }
        else { a = all(); b = skull(); }
        REQUIRE(a.size() == DrillBodies::shapeCount);
        std::size_t n = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (a[i].zone != HitZone::head || !bodies().is_skull(i)) continue;
            REQUIRE(n < b.size());
            const auto& x = a[i];
            const auto& y = b[n++];
            CHECK(x.zone == y.zone);
            CHECK(x.kind == y.kind);
            CHECK(x.center == y.center);
            CHECK(x.orientation == y.orientation);
            CHECK(x.radius == y.radius);
            CHECK(x.halfLength == y.halfLength);
            CHECK(x.halfExtents == y.halfExtents);
        }
        CHECK(n == b.size());
        CHECK(n > 0);
        CHECK(n < DrillBodies::shapeCount);
    };
    for (int variant = 0; variant < 3; ++variant) {
        ActorBody body;
        body.headSize = 1.17;
        if (variant) body.weapon = "vandal";
        if (variant == 2) body.weaponPose = "ads";
        for (int i = 0; i < 96; ++i) {
            DrillBodies::Pose pose;
            pose.position = {i * .13, -.7, 2.3};
            pose.yaw = i * .037;
            pose.scale = 1.23;
            pose.pitch = (i % 7 - 3) * .13;
            pose.crouch = (i % 4 == 0) ? 0 : (i % 4 == 1) ? 1 : .4;
            pose.moving = i % 3 != 0;
            pose.running = i % 2 == 0;
            pose.walkTime = i * .041;
            pose.moveDir = i % 2 ? "forward" : "left";
            if (i % 11 == 0) { pose.airPhase = 1; pose.airTime = .12; }
            compare(body, pose, i % 2 == 0);
            compare(body, pose, i % 2 != 0); // exercise separate warm cache and both call orders.
        }
    }
    ActorBody sphere;
    sphere.shape = BodyShape::sphere;
    DrillBodies::Shapes output;
    CHECK(bodies().place_skulls(sphere, {}, output).empty());
    CHECK(bodies().place(sphere, {}, output).size() == 1);
}

TEST_CASE("place_from_bones maps by bone name and scales hit shapes")
{
    DrillBodies::Shapes baseOut, movedOut;
    std::vector<std::string> names = {"Other", "Head", "R_Hand"};
    std::vector<glm::mat4> joints(3, glm::mat4(1.f));
    joints[1][3] = glm::vec4(0.f, 0.f, 150.f, 1.f);
    joints[2][3] = glm::vec4(25.f, 10.f, 110.f, 1.f);
    const glm::mat4 model = glm::scale(glm::mat4(1.f), glm::vec3(0.01f));
    const auto baseShapes = bodies().place_from_bones(joints, model, 1.0, baseOut, names);
    joints[1][3] += glm::vec4(10.f, 20.f, 30.f, 0.f);
    const auto movedShapes = bodies().place_from_bones(joints, model, 1.5, movedOut, names);
    REQUIRE(movedShapes.size() == DrillBodies::shapeCount);
    bool foundSkull = false;
    for (std::size_t i = 0; i < movedShapes.size(); ++i) {
        if (bodies().is_skull(i)) {
            CHECK(movedShapes[i].center.x - baseShapes[i].center.x == doctest::Approx(0.10).epsilon(1e-5));
            CHECK(movedShapes[i].center.y - baseShapes[i].center.y == doctest::Approx(0.20).epsilon(1e-5));
            CHECK(movedShapes[i].center.z - baseShapes[i].center.z == doctest::Approx(0.30).epsilon(1e-5));
            CHECK(movedShapes[i].radius == doctest::Approx(baseShapes[i].radius * 1.5).epsilon(1e-5));
            foundSkull = true;
            break;
        }
    }
    CHECK(foundSkull);
}
