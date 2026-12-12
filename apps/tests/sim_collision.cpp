#include <doctest/doctest.h>

#include "av/sim/collision.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/movement.hpp"

#include <cmath>
#include <filesystem>
#include <numbers>
#include <vector>

namespace {

using namespace av::sim;

const Capsule capsule{0.42, 0.98, 0.45, std::cos(44.765 * std::numbers::pi / 180)};

void quad(std::vector<Triangle>& triangles, glm::vec3 a, glm::vec3 b,
          glm::vec3 c, glm::vec3 d)
{
    triangles.push_back({a, b, c});
    triangles.push_back({a, c, d});
}

std::vector<Triangle> floor()
{
    std::vector<Triangle> triangles;
    quad(triangles, {-3, 0, -3}, {-3, 0, 3}, {3, 0, 3}, {3, 0, -3});
    return triangles;
}

}

TEST_CASE("Capsule snaps down and clears its grounded flag on upward motion")
{
    const CollisionWorld world(floor());
    const auto snapped = world.move({0, 1.08, 0}, {}, capsule, true);
    CHECK(snapped.grounded);
    CHECK(snapped.center.y == doctest::Approx(0.9801));
    const auto jumps = world.move(snapped.center, {0, 0.01, 0}, capsule, true);
    CHECK_FALSE(jumps.grounded);
    CHECK(jumps.center.y == doctest::Approx(0.9901));
}

TEST_CASE("Capsule advances along a wall and returns an outward normal")
{
    auto triangles = floor();
    quad(triangles, {0, 0, -3}, {0, 0, 3}, {0, 3, 3}, {0, 3, -3});
    const CollisionWorld world(triangles);
    const auto hit = world.move({-0.43, 0.9801, 1}, {0.04, 0, 0.1}, capsule, true);
    CHECK(hit.grounded);
    CHECK(hit.hitWall);
    CHECK(hit.wallNormal.x == doctest::Approx(-1));
    CHECK(hit.center.x == doctest::Approx(-0.4201));
    CHECK(hit.center.z == doctest::Approx(1.1));
}

TEST_CASE("Capsule takes a step only when the lifted route advances")
{
    auto triangles = floor();
    quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, 0.25f, 2}, {0, 0.25f, -2});
    quad(triangles, {0, 0.25f, -2}, {0, 0.25f, 2}, {2, 0.25f, 2}, {2, 0.25f, -2});
    const CollisionWorld world(triangles);
    const auto step = world.move({-0.43, 0.9801, 0}, {0.21, 0, 0}, capsule, true);
    CHECK(step.grounded);
    CHECK_FALSE(step.hitWall);
    CHECK(step.center.x == doctest::Approx(-0.22));
    CHECK(step.center.y > 1.1);
}

TEST_CASE("ProjectileWorld raycast_solid returns closest non-volume hit within limit")
{
    std::vector<ProjectileTriangle> tris;
    // Volume triangle (sightSkip) at z = -1.
    tris.push_back({Triangle{{glm::vec3{-2.f, 0.f, -1.f}, glm::vec3{2.f, 0.f, -1.f}, glm::vec3{0.f, 3.f, -1.f}}},
                    ShotSurface::free, true});
    // Far solid wall at z = -5.
    tris.push_back({Triangle{{glm::vec3{-2.f, 0.f, -5.f}, glm::vec3{2.f, 0.f, -5.f}, glm::vec3{0.f, 3.f, -5.f}}},
                    ShotSurface::concrete, false});
    // Near solid wall at z = -3.
    tris.push_back({Triangle{{glm::vec3{-2.f, 0.f, -3.f}, glm::vec3{2.f, 0.f, -3.f}, glm::vec3{0.f, 3.f, -3.f}}},
                    ShotSurface::concrete, false});

    const ProjectileWorld world(tris);
    const auto hit = world.raycast_solid({0.0, 1.0, 0.0}, {0.0, 0.0, -1.0}, 10.0);
    REQUIRE(hit.has_value());
    CHECK(hit->distance == doctest::Approx(3.0));
    CHECK(std::abs(hit->normal.z) == doctest::Approx(1.0));

    CHECK_FALSE(world.raycast_solid({0.0, 1.0, 0.0}, {0.0, 0.0, -1.0}, 2.5).has_value());
}

TEST_CASE("Ascent Fish_0 decor meshes do not lift player capsule during movement")
{
    const auto ascentPath = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!std::filesystem::exists(ascentPath)) {
        return;
    }
    const auto world = CollisionWorld::load_map(ascentPath);
    const auto rules = MovementRules::load_ruleset(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets", "valorant");
    PlayerState player;
    player.position = {-56.51, 1.0, 18.8};
    player.grounded = true;
    PlayerInput input;
    input.moveAxes = {127, 0};
    double maxY = player.position.y;
    for (int tick = 0; tick < 128; ++tick) {
        rules.step(player, input, world, {});
        maxY = std::max(maxY, player.position.y);
    }
    CHECK(maxY <= 1.005);
}

TEST_CASE("Ascent Tree to Window grass supports the player")
{
    const auto ascentPath = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!std::filesystem::exists(ascentPath)) {
        return;
    }
    const auto world = CollisionWorld::load_map(ascentPath, {}, true);
    const auto rules = MovementRules::load(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream.json");
    PlayerState player;
    player.position = {-71, 5.52987, -41};
    player.view.yaw = std::numbers::pi / 2;
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    const MovementInput input{1, 0, player.view, false, false, false};
    for (int tick = 0; tick < 160; ++tick) {
        rules.step(player, input, world, modifiers);
        CHECK(player.position.y > 5.4);
    }
    CHECK(player.position.x < -74);
}

TEST_CASE("Haven Rocks_2_GroundAlphaB instances use the mesh's IgnoreOnlyPawn profile")
{
    const auto havenPath = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/triad.collision.json";
    if (!std::filesystem::exists(havenPath)) {
        return;
    }
    // Walking forward from the back of C site over the ground rocks lifted the pawn 0.168 m with
    // the rules that skipped instanced meshes (rises are walked with the same movement rules).
    const auto world = CollisionWorld::load_map(havenPath);
    const auto rules = MovementRules::load_ruleset(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets", "valorant");
    PlayerState player;
    player.position = {-96.5, 2.01, 31.5};
    player.grounded = true;
    PlayerInput input;
    input.moveAxes = {127, 0};
    double maxY = player.position.y;
    for (int tick = 0; tick < 40; ++tick) {
        rules.step(player, input, world, {});
        maxY = std::max(maxY, player.position.y);
    }
    CHECK(maxY <= 2.02);
}
