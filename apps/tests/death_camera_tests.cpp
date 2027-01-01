#include "../client/death_camera.hpp"
#include "../client/drill_session.hpp"

#include "av/core/json.hpp"
#include "av/render/static_map.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <numbers>

TEST_CASE("Death camera skip exposes the result on the lethal tick")
{
    using namespace av::sim;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    DrillFile file;
    file.item.shareCode = "aimval-arena";
    file.doc = parse_scene_doc(av::read_json(root / "data/drills/arena.json"), "arena.json");
    file.doc.rules.playerDeath = "endRound";
    file.doc.spawners = {file.doc.spawners[1]};
    auto& spawn = file.doc.spawners.front();
    spawn.position.y = 0;
    spawn.faceTarget = true;
    auto& actor = file.doc.actors.front();
    actor.body.shape = BodyShape::humanoid;
    actor.body.weapon = "vandal";
    ShooterBehavior shooter;
    shooter.difficulty = "hard";
    shooter.aimErrorDeg = 0;
    shooter.maxRangeM = 40;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});

    aimval::PlayerSettings player{};
    player.skip_death_cam = true;
    player.binds = av::read_json(root / "data/input/default-binds.json");
    aimval::DrillSession session(root, file, 8, CollisionWorld(drill_blocks(file.doc, false)),
                                 ProjectileWorld{}, ProjectileWorld{}, "jett", "valorant",
                                 {.own_drill = true});
    session.apply_input({}, player, {});
    for (int tick = 0; tick < 10 * tick_rate && !session.result().complete; ++tick)
        session.advance(tick_seconds, nullptr);
    REQUIRE(session.result().playerDied);
    const auto frame = session.presentation();
    REQUIRE(frame.result);
    CHECK(frame.result->stats.playerDied);
    CHECK_FALSE(frame.death_age);
    CHECK(frame.fade == 0.0);
}

TEST_CASE("Death camera path starts at the live camera with zero roll")
{
    const aimval::DeathCameraInput in{
        {1.5f, 2.0f, -3.5f},
        0.7f,
        0.12f,
        103.f,
        0.0,
        0.0,
        0.0,
        std::numeric_limits<float>::infinity(),
    };
    const auto cam = aimval::death_camera_pose(in);
    CHECK(cam.eye[0] == doctest::Approx(1.5f));
    CHECK(cam.eye[1] == doctest::Approx(2.0f));
    CHECK(cam.eye[2] == doctest::Approx(-3.5f));
    CHECK(cam.yaw == doctest::Approx(0.7f));
    CHECK(cam.pitch == doctest::Approx(0.12f));
    CHECK(cam.fov_16_9 == doctest::Approx(103.f));
    CHECK(cam.roll == 0.f);
}

TEST_CASE("Death camera ends 2.5 m back and 0.5 m up pitched down toward the death spot")
{
    const std::array<float, 3> death_eye{4.0f, 1.8f, -2.0f};
    const float yaw = 0.85f;
    const auto fwd = av::map_forward(yaw, 0.f);
    for (const double age : {1.0, 5.0}) {
        const auto cam = aimval::death_camera_pose({
            death_eye,
            yaw,
            0.25f,
            103.f,
            age,
            0.0,
            0.0,
            std::numeric_limits<float>::infinity(),
        });
        CHECK(cam.eye[0] == doctest::Approx(death_eye[0] - 2.5f * fwd[0]).epsilon(0.001));
        CHECK(cam.eye[1] == doctest::Approx(death_eye[1] + 0.5f).epsilon(0.001));
        CHECK(cam.eye[2] == doctest::Approx(death_eye[2] - 2.5f * fwd[2]).epsilon(0.001));
        CHECK(cam.yaw == doctest::Approx(yaw));
        CHECK(cam.pitch * (180.0f / std::numbers::pi_v<float>) == doctest::Approx(-21.8).epsilon(0.2));
        CHECK(cam.roll == 0.f);
    }
}

TEST_CASE("Death camera ease-out cubic grows monotonically and hits 0.875 at half duration")
{
    auto length = [](const std::array<float, 3>& v) {
        return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    };
    const float full_length = std::sqrt(2.5f * 2.5f + 0.5f * 0.5f);
    const auto mid = aimval::death_camera_offset(0.3f, 0.5);
    CHECK(length(mid) / full_length == doctest::Approx(0.875));

    float previous = -1.f;
    for (int i = 0; i <= 10; ++i) {
        const double age = i * 0.1;
        const float len = length(aimval::death_camera_offset(0.3f, age));
        CHECK(len > previous);
        previous = len;
    }
}

TEST_CASE("Death camera layers client mouse look and clamps pitch to 80 degrees")
{
    constexpr double deg_to_rad = std::numbers::pi / 180.0;
    const auto cam = aimval::death_camera_pose({
        {0.f, 1.6f, 0.f},
        0.4f,
        0.1f,
        103.f,
        1.0,
        30.0,
        -90.0,
        std::numeric_limits<float>::infinity(),
    });
    CHECK(cam.yaw == doctest::Approx(0.4 + 30.0 * deg_to_rad));
    CHECK(cam.pitch == doctest::Approx(-80.0 * deg_to_rad));
    CHECK(cam.roll == 0.f);
}

TEST_CASE("Death camera clamps eye travel to collision allowed length")
{
    const std::array<float, 3> death_eye{-1.0f, 1.7f, 3.0f};
    const auto cam = aimval::death_camera_pose({
        death_eye,
        -0.5f,
        0.0f,
        103.f,
        1.0,
        0.0,
        0.0,
        0.8f,
    });
    const auto dx = cam.eye[0] - death_eye[0];
    const auto dy = cam.eye[1] - death_eye[1];
    const auto dz = cam.eye[2] - death_eye[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    CHECK(dist == doctest::Approx(0.8f).epsilon(0.001));

    const auto desired = aimval::death_camera_offset(-0.5f, 1.0);
    const float desired_len = std::sqrt(
        desired[0] * desired[0] + desired[1] * desired[1] + desired[2] * desired[2]);
    CHECK(dx / dist == doctest::Approx(desired[0] / desired_len));
    CHECK(dy / dist == doctest::Approx(desired[1] / desired_len));
    CHECK(dz / dist == doctest::Approx(desired[2] / desired_len));
}
