#include <doctest/doctest.h>

#include "av/core/json.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/drill_round.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/movement.hpp"
#include "terrain_load.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numbers>
#include <random>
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

TEST_CASE("Cached capsule snaps match the BVH fallback exactly")
{
    auto triangles = floor();
    const CollisionWorld cached(triangles);
    // Fill the 256 nearby slots inside the search padding but beyond the capsule.
    for (int i = 0; i < 129; ++i) {
        quad(triangles, {.44f, 0, -1}, {.44f, 0, 1}, {.44f, 2, 1}, {.44f, 2, -1});
    }
    const CollisionWorld fallback(triangles);
    const Vec3 center{0, 1.08, .25};
    const auto expected = fallback.move(center, {}, capsule, true);
    const auto actual = cached.move(center, {}, capsule, true);
    REQUIRE(expected.grounded);
    CHECK(actual.grounded == expected.grounded);
    CHECK(actual.center == expected.center);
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

    const auto falling = world.move({-0.43, 0.9801, 0}, {0.21, -0.01, 0}, capsule, false);
    CHECK(falling.center.y < 1.0);
    CHECK(falling.center.x < -0.35);
}

TEST_CASE("Capsule falls past the outer edge of a box")
{
    auto triangles = floor();
    quad(triangles, {-2, 0, -2}, {0, 0, -2}, {0, 1, -2}, {-2, 1, -2});
    quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, 1, 2}, {0, 1, -2});
    quad(triangles, {-2, 1, -2}, {-2, 1, 2}, {0, 1, 2}, {0, 1, -2});
    const CollisionWorld world(triangles);
    const auto edge = world.move({0.39, 1.9801, 0}, {}, capsule, true);
    REQUIRE(edge.grounded);
    CHECK(edge.center.y == doctest::Approx(1.9801));
    const auto beyond = world.move(edge.center, {0.04, 0, 0}, capsule, true);
    CHECK_FALSE(beyond.grounded);

    auto position = beyond.center;
    for (int tick = 0; tick < 64; ++tick) {
        position = world.move(position, {0, -0.025, 0}, capsule, false).center;
    }
    CHECK(position.y == doctest::Approx(0.9801));
}

TEST_CASE("Unwalkable terrain blocks a fall without grounding the player")
{
    const auto file = std::filesystem::path(AV_TEST_SCRATCH) / "blocked-floor.collision.json";
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << R"({
        "space":"studio-m",
        "prims":[{"pos":[-3,0,-3,0,0,3,3,0,-3],"idx":[0,1,2],"tris":1}],
        "sets":{"pawn":{"count":1,"prim":[0],"m":[1,0,0,0,0,1,0,0,0,0,1,0],"tris":1}}
    })";
    auto world = CollisionWorld::load(file);
    std::filesystem::remove(file);
    const Vec3 start{0, 1, 0}, drop{0, -0.05, 0};
    REQUIRE(world.move(start, drop, capsule, false).grounded);
    world.set_terrain_unwalkable(std::array<std::uint8_t, 1>{1});
    const auto hit = world.with_blocks({}).move(start, drop, capsule, false);
    CHECK_FALSE(hit.grounded);
    CHECK(hit.center.y >= capsule.halfHeight);
    CHECK(hit.slideNormal.y == doctest::Approx(1));
    CHECK(world.floor_distance(start, 2, 0.7, true) == 2);
    CHECK(world.terrain_triangles(true).empty());

    const auto rules = MovementRules::load_ruleset(
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets", "valorant");
    PlayerState player;
    player.grounded = false;
    MovementInput input;
    input.strafe = 1;
    const MovementModifiers trapped{.weaponRunSpeed = 5.4, .forceVelocity = true};
    for (int tick = 0; tick < tick_rate / 2; ++tick) {
        CHECK_FALSE(player.grounded);
        rules.step(player, input, world, trapped);
    }
    REQUIRE(player.grounded);
    input.jump = true;
    rules.step(player, input, world, trapped);
    CHECK(player.velocity.y > 0);
}

TEST_CASE("Flat foot catches a level ledge during a fall and releases past its edge")
{
    auto triangles = floor();
    quad(triangles, {-2, 0, -2}, {-2, 2, -2}, {0, 2, -2}, {0, 0, -2});
    quad(triangles, {0, 0, -2}, {0, 2, -2}, {0, 2, 2}, {0, 0, 2});
    quad(triangles, {-2, 2, -2}, {-2, 2, 2}, {0, 2, 2}, {0, 2, -2});
    const CollisionWorld world(triangles);
    const double standing = 2 + capsule.halfHeight + 0.0001;
    const auto caught = world.move({0.35, standing - 0.18, 0}, {0, -0.025, 0}, capsule, false);
    REQUIRE(caught.grounded);
    CHECK(caught.center.x == doctest::Approx(0.35));
    CHECK(caught.center.y == doctest::Approx(standing));
    for (const double offset : {0.05, 0.35, 0.415, 0.419, 0.45}) {
        CAPTURE(offset);
        CollisionResult state{{offset, standing + 0.2, 0}};
        for (int tick = 0; tick < 128 && !state.grounded; ++tick) {
            state = world.move(state.center, {0, -0.025, 0}, capsule, false);
        }
        REQUIRE(state.grounded);
        const double expected = offset <= 0.415 ? standing : capsule.halfHeight + 0.0001;
        CHECK(state.center.y == doctest::Approx(expected));
    }

    CollisionResult state{{-0.5, standing, 0}};
    state.grounded = true;
    double lastGrounded = state.center.x;
    for (int tick = 0; tick < 100 && state.grounded; ++tick) {
        lastGrounded = state.center.x;
        CHECK(state.center.y == doctest::Approx(standing).epsilon(1e-6));
        state = world.move(state.center, {0.02, 0, 0}, capsule, true);
    }
    CHECK_FALSE(state.grounded);
    CHECK(lastGrounded > 0.37);
    CHECK(lastGrounded < capsule.radius);
}

TEST_CASE("A landing beside a wall resolves both the wall and the ledge")
{
    std::vector<Triangle> triangles;
    quad(triangles, {-2, 2, -2}, {-2, 2, 2}, {0, 2, 2}, {0, 2, -2});
    quad(triangles, {-2, 1, 0}, {2, 1, 0}, {2, 5, 0}, {-2, 5, 0});
    const CollisionWorld world(triangles);
    const auto landed = world.move({0.35, 2.8, 0.43}, {0, -0.025, -0.04}, capsule, false);
    CHECK(landed.grounded);
    CHECK(landed.hitWall);
    CHECK(landed.center.z >= capsule.radius);
    CHECK(landed.center.y == doctest::Approx(2.9801));
}

TEST_CASE("A sloped ceiling gives the jump a downward contact normal")
{
    std::vector<Triangle> triangles;
    quad(triangles, {-2, 1.1f, -2}, {2, 3.1f, -2}, {2, 3.1f, 2}, {-2, 1.1f, 2});
    const CollisionWorld world(triangles);
    const auto jump = world.move({0, 0.9801, 0}, {0, 0.2, 0}, capsule, false);
    REQUIRE(jump.hitCeiling);
    CHECK(jump.ceilingNormal.y == doctest::Approx(-1 / std::sqrt(1.25)));
}

TEST_CASE("A low ceiling blocks a jump and prevents a lifted step")
{
    auto triangles = floor();
    quad(triangles, {-3, 2.1f, -3}, {3, 2.1f, -3}, {3, 2.1f, 3}, {-3, 2.1f, 3});
    quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, 0.44f, 2}, {0, 0.44f, -2});
    quad(triangles, {0, 0.44f, -2}, {0, 0.44f, 2}, {2, 0.44f, 2}, {2, 0.44f, -2});
    const CollisionWorld world(triangles);
    const auto jump = world.move({-1, 0.9801, 0}, {0, 0.2, 0}, capsule, false);
    CHECK(jump.hitCeiling);
    CHECK_FALSE(jump.grounded);
    CHECK(jump.center.y + capsule.halfHeight < 2.1);

    const auto blocked = world.move({-0.43, 0.9801, 0}, {0.21, 0, 0}, capsule, true);
    CHECK(blocked.grounded);
    CHECK(blocked.hitWall);
    CHECK(blocked.center.y == doctest::Approx(0.9801));
    CHECK(blocked.center.x < -0.35);
}

TEST_CASE("Flat foot keeps its rounded height along a walkable ramp")
{
    std::vector<Triangle> triangles;
    quad(triangles, {-2, 0, -3}, {-2, 0, 3}, {4, 3, 3}, {4, 3, -3});
    const CollisionWorld world(triangles);
    const auto falling = world.move({0, 2.16, 0}, {0, -0.02, 0}, capsule, false);
    CHECK_FALSE(falling.grounded);
    CHECK(falling.center.y == doctest::Approx(2.14));
    const auto settled = world.move({0, 2.1, 0}, {}, capsule, true);
    REQUIRE(settled.grounded);
    const double roundedHeight = 1 + capsule.halfHeight + capsule.radius * (std::sqrt(1.25) - 1);
    CHECK(settled.center.y == doctest::Approx(roundedHeight).epsilon(0.0002));
    auto state = settled;
    for (int tick = 0; tick < 60; ++tick) {
        const auto next = world.move(state.center, {5.4 / 128, 0, 0}, capsule, true);
        REQUIRE(next.grounded);
        CHECK(next.center.y - state.center.y == doctest::Approx(2.7 / 128).epsilon(0.01));
        state = next;
    }
}

TEST_CASE("Capsule stays grounded down a flight of 20 cm stairs")
{
    std::vector<Triangle> triangles;
    for (int step = 0; step <= 10; ++step) {
        const float left = 0.3f * step;
        const float top = 0.2f * (10 - step);
        const float right = step < 10 ? left + 0.3f : left + 2.f;
        quad(triangles, {left, top, -2}, {left, top, 2}, {right, top, 2}, {right, top, -2});
        if (step > 0) {
            quad(triangles, {left, top, -2}, {left, top, 2},
                 {left, top + 0.2f, 2}, {left, top + 0.2f, -2});
        }
    }
    const CollisionWorld world(triangles);
    CollisionResult state{{0.1, 2 + capsule.halfHeight + 0.0001, 0}};
    state.grounded = true;
    for (int tick = 0; tick < 85; ++tick) {
        CAPTURE(tick);
        const auto next = world.move(state.center, {5.4 / 128, 0, 0}, capsule, state.grounded);
        CHECK(next.grounded);
        CHECK(next.center.y <= state.center.y + 0.001);
        state = next;
    }
    CHECK(state.center.x > 3.65);
    CHECK(state.center.y == doctest::Approx(0.9801));
}

TEST_CASE("Capsule stays grounded across a gap narrower than its diameter")
{
    auto triangles = floor();
    quad(triangles, {-2, 1, -2}, {-2, 1, 2}, {0, 1, 2}, {0, 1, -2});
    quad(triangles, {0.7f, 1, -2}, {0.7f, 1, 2}, {2, 1, 2}, {2, 1, -2});
    quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, 1, 2}, {0, 1, -2});
    quad(triangles, {0.7f, 0, 2}, {0.7f, 0, -2}, {0.7f, 1, -2}, {0.7f, 1, 2});
    const CollisionWorld world(triangles);
    Vec3 position(-0.2, 1.9801, 0);
    for (int tick = 0; tick < 26; ++tick) {
        CAPTURE(tick);
        const auto next = world.move(position, {5.4 / 128, 0, 0}, capsule, true);
        CHECK(next.grounded);
        CHECK(next.center.y == doctest::Approx(1.9801));
        position = next.center;
    }
    CHECK(position.x > 0.85);
}

TEST_CASE("Capsule steps onto a narrow tread beyond the forward floor probe")
{
    auto triangles = floor();
    quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, 0.44, 2}, {0, 0.44, -2});
    quad(triangles, {0, 0.44, -2}, {0, 0.44, 2}, {0.025, 0.44, 2}, {0.025, 0.44, -2});
    const CollisionWorld world(triangles);
    const auto step = world.move({-0.43, 0.9801, 0}, {0.21, 0, 0}, capsule, true);
    CHECK(step.grounded);
    CHECK(step.center.x == doctest::Approx(-0.22));
    CHECK(step.center.y > 1.3);
}

TEST_CASE("Capsule steps onto a low tread at walking tick distances")
{
    for (const float height : {0.44f, 0.46f, 1.0f}) {
        CAPTURE(height);
        auto triangles = floor();
        quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, height, 2}, {0, height, -2});
        quad(triangles, {0, height, -2}, {0, height, 2}, {2, height, 2}, {2, height, -2});
        const CollisionWorld world(triangles);
        CollisionResult state{{-0.5, capsule.halfHeight + 0.0001, 0}};
        state.grounded = true;
        for (int tick = 0; tick < 40; ++tick) {
            state = world.move(state.center, {5.4 / 128, 0, 0}, capsule, state.grounded);
            REQUIRE(state.grounded);
        }
        const bool withinStep = height <= capsule.stepHeight;
        CHECK(state.center.y == doctest::Approx(capsule.halfHeight + 0.0001
            + (withinStep ? height : 0)));
        CHECK(state.hitWall == !withinStep);
        if (withinStep) {
            CHECK(state.center.x > 1.0);
        } else {
            CHECK(state.center.x == doctest::Approx(-0.4201));
        }
    }
}

TEST_CASE("Capsule steps onto an inclined tread with a low leading edge")
{
    auto triangles = floor();
    quad(triangles, {0, 0, -2}, {0, 0, 2}, {0, 0.42f, 2}, {0, 0.42f, -2});
    quad(triangles, {0, 0.42f, -2}, {0, 0.42f, 2}, {2, 0.55f, 2}, {2, 0.55f, -2});
    const CollisionWorld world(triangles);
    CollisionResult state{{-0.5, capsule.halfHeight + 0.0001, 0}};
    state.grounded = true;
    for (int tick = 0; tick < 40; ++tick) {
        state = world.move(state.center, {5.4 / 128, 0, 0}, capsule, state.grounded);
        REQUIRE(state.grounded);
    }
    CHECK(state.center.x > 1.0);
    CHECK(state.center.y > capsule.halfHeight + capsule.stepHeight);
    CHECK_FALSE(state.hitWall);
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

    // Only an ability projectile stops at the volume, and it still finds the walls.
    CHECK(world.crossings({0.0, 1.0, 0.0}, {0.0, 0.0, -1.0}, 2.5).empty());
    CHECK(world.raycast_ability({0.0, 1.0, 0.0}, {0.0, 0.0, -1.0}, 10.0)->distance == doctest::Approx(1.0));
    CHECK(world.raycast_ability({0.0, 1.0, -2.0}, {0.0, 0.0, -1.0}, 10.0)->distance == doctest::Approx(1.0));
    CHECK(world.with_blocks({}).raycast_ability({0.0, 1.0, 0.0}, {0.0, 0.0, -1.0}, 2.5).has_value());
}

TEST_CASE("ProjectileWorld solid_fan matches raycast_solid exactly")
{
    std::mt19937_64 rng(0x5A17D157u);
    std::uniform_real_distribution<float> pos(-25.f, 25.f);
    std::uniform_real_distribution<float> size(0.5f, 4.f);
    std::uniform_real_distribution<double> dirDist(-1.0, 1.0);
    std::uniform_real_distribution<double> originDist(-30.0, 30.0);
    std::uniform_real_distribution<double> limitDist(0.5, 80.0);
    std::bernoulli_distribution volumeDist(0.2);

    std::vector<ProjectileTriangle> tris;
    // Shared-edge coplanar wall grid and duplicate coplanar overlaps.
    for (int gx = -10; gx < 10; ++gx) {
        for (int gy = -2; gy < 4; ++gy) {
            const float x0 = gx * 2.f, x1 = x0 + 2.f;
            const float y0 = gy * 2.f, y1 = y0 + 2.f;
            const float z = 6.f;
            tris.push_back({Triangle{{glm::vec3{x0, y0, z}, glm::vec3{x1, y0, z}, glm::vec3{x1, y1, z}}},
                            ShotSurface::concrete, false});
            tris.push_back({Triangle{{glm::vec3{x0, y0, z}, glm::vec3{x1, y1, z}, glm::vec3{x0, y1, z}}},
                            ShotSurface::concrete, (gx + gy) % 5 == 0});
            if ((gx + gy) % 4 == 0) {
                tris.push_back({Triangle{{glm::vec3{x0, y0, z}, glm::vec3{x1, y0, z}, glm::vec3{x0, y1, z}}},
                                ShotSurface::wood, false});
            }
        }
    }
    // Seeded random triangles including volume triangles.
    for (int i = 0; i < 1800; ++i) {
        const glm::vec3 base{pos(rng), pos(rng) * 0.25f, pos(rng)};
        const glm::vec3 b = base + glm::vec3{size(rng), size(rng) - 2.f, size(rng) - 2.f};
        const glm::vec3 c = base + glm::vec3{size(rng) - 2.f, size(rng), size(rng) - 2.f};
        const bool vol = volumeDist(rng);
        tris.push_back({Triangle{{base, b, c}}, vol ? ShotSurface::free : ShotSurface::concrete, vol});
    }

    ProjectileWorld world(tris);
    std::vector<ProjectileTriangle> dynamicTris;
    for (int i = 0; i < 160; ++i) {
        const glm::vec3 base{pos(rng), pos(rng) * 0.25f, pos(rng)};
        const glm::vec3 b = base + glm::vec3{size(rng), size(rng) - 2.f, size(rng) - 2.f};
        const glm::vec3 c = base + glm::vec3{size(rng) - 2.f, size(rng), size(rng) - 2.f};
        const bool vol = volumeDist(rng);
        dynamicTris.push_back({Triangle{{base, b, c}}, vol ? ShotSurface::free : ShotSurface::metal, vol});
    }

    const auto check_fans = [&](const ProjectileWorld& w) {
        std::size_t hits = 0;
        std::size_t misses = 0;
        std::array<Vec3, 128> directions;
        std::array<double, 128> distances;
        for (int i = 0; i < 400; ++i) {
            // Mix origins inside the geometry box and outside it, and headings along the axes.
            const Vec3 origin = (i % 2 == 0)
                ? Vec3{originDist(rng) * 0.5, originDist(rng) * 0.1, originDist(rng) * 0.5}
                : Vec3{originDist(rng), originDist(rng) * 0.25, originDist(rng)};
            const double yaw = i % 5 == 0 ? (i / 5 % 4) * std::numbers::pi / 2
                                          : dirDist(rng) * std::numbers::pi;
            const double half = i % 7 == 0 ? 1.5 : 0.65;
            for (std::size_t k = 0; k < directions.size(); ++k) {
                const double angle = yaw + std::lerp(-half, half, k / 127.0);
                directions[k] = {-std::sin(angle), 0.0, -std::cos(angle)};
            }
            const double limit = (i % 20 == 0)
                ? std::numeric_limits<double>::infinity()
                : (i % 40 == 1 ? 0.0 : limitDist(rng));
            w.solid_fan(origin, directions, limit, distances);
            for (std::size_t k = 0; k < directions.size(); ++k) {
                const auto hit = w.raycast_solid(origin, directions[k], limit);
                REQUIRE(distances[k] == (hit ? hit->distance : limit));
                ++(hit ? hits : misses);
            }
        }
        CHECK(hits > 1000);
        CHECK(misses > 1000);
    };

    check_fans(world);
    world.set_dynamic_triangles(dynamicTris);
    check_fans(world);
}

TEST_CASE("Loading both map worlds together matches loading them apart")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!std::filesystem::exists(path)) {
        return;
    }
    const auto worlds = load_map_worlds(path);
    const auto collision = CollisionWorld::load_map(path);
    const auto projectiles = ProjectileWorld::load_map(path);
    CHECK(worlds.collision.triangle_count() == collision.triangle_count());
    CHECK(worlds.collision.terrain_triangles() == collision.terrain_triangles());
    CHECK(worlds.collision.ropes().size() == collision.ropes().size());
    CHECK(std::ranges::equal(worlds.projectiles.triangles(), projectiles.triangles(),
        [](const auto& a, const auto& b) {
            return a.vertices == b.vertices && a.surface == b.surface && a.material == b.material;
        }));
    CHECK(worlds.projectiles.ability_volumes().size() == projectiles.ability_volumes().size());
}

TEST_CASE("A second drill on a map gets the same worlds as a fresh load")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!std::filesystem::exists(path)) {
        return;
    }
    const std::vector<Triangle> blocks{{Vec3{0, 50, 0}, Vec3{0, 50, 1}, Vec3{1, 50, 0}}};
    const auto first = load_drill_map_worlds(path, {}, {}, 0.7);
    const auto second = load_drill_map_worlds(path, blocks, blocks, 0.7);
    const auto fresh = load_map_worlds(path, blocks, blocks);
    CHECK(second.collision.triangle_count() == fresh.collision.triangle_count());
    CHECK(second.collision.terrain_triangles() == fresh.collision.terrain_triangles());
    CHECK(second.collision.ropes().size() == fresh.collision.ropes().size());
    CHECK(second.collision.ray_hit({.2, 51, .2}, {0, -1, 0}, 2));
    CHECK(second.projectiles.triangle_count() == fresh.projectiles.triangle_count());
    CHECK(second.ground.triangle_count() == first.ground.triangle_count() + 1);

    // Rays through the block and the map below it answer as if both shared one tree.
    for (const Vec3 to : {Vec3{.2, -20, .2}, Vec3{30, -5, 40}, Vec3{-40, 0, 25}, Vec3{.3, 60, .3}}) {
        const Vec3 from{.2, 51, .2};
        const double length = glm::length(to - from);
        const Vec3 direction = (to - from) / length;
        const auto a = second.projectiles.crossings(from, direction, length);
        const auto b = fresh.projectiles.crossings(from, direction, length);
        CHECK(std::ranges::equal(a, b, [](const auto& x, const auto& y) {
            return x.distance == y.distance && x.surface == y.surface && x.triangle == y.triangle;
        }));
        const auto hit = second.projectiles.raycast_solid(from, direction, length);
        const auto expected = fresh.projectiles.raycast_solid(from, direction, length);
        CHECK(hit.has_value() == expected.has_value());
        if (hit && expected) CHECK(hit->distance == expected->distance);
        CHECK(second.projectiles.sight_clear(from, to) == fresh.projectiles.sight_clear(from, to));
        CHECK(second.projectiles.opaque_crossing(from, direction, length)
              == fresh.projectiles.opaque_crossing(from, direction, length));
        const std::vector<Vec3> fan{glm::normalize(Vec3{direction.x + .1, 0, direction.z})};
        std::vector<double> near(1), wanted(1);
        second.projectiles.solid_fan(from, fan, 50, near);
        fresh.projectiles.solid_fan(from, fan, 50, wanted);
        CHECK(near == wanted);
    }
    CHECK(second.projectiles.raycast_solid({.2, 51, .2}, {0, -1, 0}, 2).has_value());

    // Blocks and doors from one drill must not reach the next.
    auto door = load_drill_map_worlds(path, blocks, blocks, 0.7);
    door.collision.set_dynamic_triangles(blocks);
    const auto again = load_drill_map_worlds(path, {}, {}, 0.7);
    CHECK(!again.collision.has_dynamic_triangles());
    CHECK(!again.collision.ray_hit({.2, 51, .2}, {0, -1, 0}, 2));
    CHECK(again.projectiles.triangle_count() == first.projectiles.triangle_count());

    auto duel = load_client_map_worlds(path);
#if defined(_WIN32) && __has_include(<xxhash.h>)
    CHECK(duel.projectiles.triangles().data() == first.projectiles.triangles().data());
#endif
    CHECK(duel.projectiles.triangle_count() == first.projectiles.triangle_count());
    CHECK(!duel.collision.has_dynamic_triangles());
    CHECK(!duel.collision.ray_hit({.2, 51, .2}, {0, -1, 0}, 2));
    duel.collision.set_dynamic_triangles(blocks);
    const std::vector<ProjectileTriangle> cover{{blocks.front(), ShotSurface::impenetrable}};
    duel.projectiles.set_dynamic_triangles(cover);
    REQUIRE(duel.projectiles.raycast_solid({.2, 51, .2}, {0, -1, 0}, 2));
    const auto rejoined = load_client_map_worlds(path);
    CHECK(!rejoined.collision.has_dynamic_triangles());
    CHECK(!rejoined.projectiles.raycast_solid({.2, 51, .2}, {0, -1, 0}, 2));
}

TEST_CASE("Client terrain checks rope overrides even when the timestamp is unchanged")
{
    namespace fs = std::filesystem;
    const auto maps = fs::path(AV_TEST_SOURCE_ROOT) / ".upstream/open-aim/app/site/aim-maps";
    if (!fs::exists(maps / "aimrush2.collision.json")) return;
    const auto root = fs::path(AV_TEST_SCRATCH) / "client-terrain";
    const auto path = root / "aim-maps/test.collision.json";
    const auto ropes = root / "data/overrides/aim-maps/test.ropes.json";
    // A directory in a nearer override layer must not hide the actual rope file.
    fs::create_directories(path.parent_path() / "data/overrides/aim-maps/test.ropes.json");
    fs::create_directories(path.parent_path());
    fs::create_directories(ropes.parent_path());
    fs::copy_file(maps / "aimrush2.collision.json", path, fs::copy_options::overwrite_existing);
    fs::copy_file(maps / "aimrush2.glb", path.parent_path() / "test.glb",
                  fs::copy_options::overwrite_existing);
    std::ofstream(ropes) << R"({"ropes":[{"points":[[0,0,0],[1,1,1]]}]})";
    const auto drill = load_drill_map_worlds(path, {}, {}, 0.7);
    REQUIRE(drill.collision.ropes().size() == 1);
#if defined(_WIN32) && __has_include(<xxhash.h>)
    CHECK(load_client_map_worlds(path).projectiles.triangles().data()
          == drill.projectiles.triangles().data());
#endif
    const auto stamp = fs::last_write_time(ropes);
    std::ofstream(ropes) << R"({"ropes":[{"points":[[0,0,0],[2,2,2]]}]})";
    fs::last_write_time(ropes, stamp);
    const auto edited = load_client_map_worlds(path);
    REQUIRE(edited.collision.ropes().size() == 1);
    CHECK(edited.collision.ropes()[0].points.back().x == 2);
    fs::remove(ropes);
    CHECK(load_client_map_worlds(path).collision.ropes().empty());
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

TEST_CASE("Every map has the game's missing walls and its fall volumes")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto maps = root / ".upstream/open-aim";
    if (!std::filesystem::exists(maps / "app/site/aim-maps/jam.collision.json")) {
        MESSAGE("Map walls not exercised: missing ", maps.string());
        return;
    }
    const auto rules = av::read_json(root / "data/map_volumes.json");
    for (const std::string name : {"ascent", "bonsai", "canyon", "duality", "infinity", "jam", "juliett",
                                   "pitt", "plummet", "port", "rook", "triad"}) {
        CAPTURE(name);
        const auto file = maps / (name == "infinity" ? "base" : "app/site") / "aim-maps" / (name + ".collision.json");
        const auto doc = av::read_json(file);
        if (rules.contains(name)) {
            for (const auto& [set, rule] : rules.at(name).items()) {
                CAPTURE(set);
                // Zero means the map file changed: rerun private/pipeline/maps/missing_volumes.py.
                CHECK(missing_volumes(doc, set).at("count") == rule.at("add").size());
            }
        }
        const auto kill = doc.at("sets").find("kill");
        if (kill == doc.at("sets").end()) continue;
        const auto world = CollisionWorld::load(file);
        const auto& pos = doc.at("prims").at(kill->at("prim").at(0).get<std::size_t>()).at("pos");
        Vec3 low{1e9, 1e9, 1e9}, high{-1e9, -1e9, -1e9}, center;
        for (std::size_t i = 0; i < pos.size(); ++i) {
            const int axis = static_cast<int>(i % 3);
            low[axis] = std::min(low[axis], pos[i].get<double>());
            high[axis] = std::max(high[axis], pos[i].get<double>());
        }
        const Vec3 middle = (low + high) / 2.0;
        for (int row = 0; row < 3; ++row) {
            const auto at = [&](int column) { return kill->at("m").at(row * 4 + column).get<double>(); };
            center[row] = at(0) * middle.x + at(1) * middle.y + at(2) * middle.z + at(3);
        }
        CHECK(world.in_kill_volume(center));
    }

    // Lotus, near the rotating door by A: this rock wall used to let you walk through and fall forever.
    const auto world = CollisionWorld::load_map(maps / "app/site/aim-maps/jam.collision.json");
    const auto movement = MovementRules::load_ruleset(root / "data/rulesets", "valorant");
    PlayerState player;
    player.position = {-21.5, 1.51, -56};
    player.view.yaw = -std::numbers::pi / 2;
    for (int tick = 0; tick < 200; ++tick) {
        movement.step(player, {1, 0, player.view, false, false, false}, world,
                      MovementModifiers{movement.weapon_run_speed("vandal")});
    }
    CAPTURE(player.position.x);
    CHECK(player.position.x > -21.4);
    CHECK(player.position.x < -20);
    CHECK(player.grounded);
    CHECK_FALSE(player.inKillVolume);
}

TEST_CASE("Lotus C Mound can be crossed from C Lobby without jumping")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto map = root / ".upstream/open-aim/app/site/aim-maps/jam.collision.json";
    if (!std::filesystem::exists(map)) {
        MESSAGE("Lotus route not exercised: missing ", map.string());
        return;
    }
    const auto world = CollisionWorld::load_map(map);
    const auto rules = MovementRules::load_ruleset(root / "data/rulesets", "valorant");
    const MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    PlayerState player;
    player.position = {-24.5, 1.51, -35};
    const MovementInput input{1, 0, player.view, false, false, false};
    double highest = player.position.y;
    for (int tick = 0; tick < 350; ++tick) {
        rules.step(player, input, world, modifiers);
        highest = std::max(highest, player.position.y);
    }
    CHECK(highest > 3.5);
    CHECK(player.position.z < -45);
    CHECK(player.grounded);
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

TEST_CASE("Map collision sidecar honors per-node noCollision and ignorePawn lists")
{
    const auto dir = std::filesystem::temp_directory_path() / "aimval-test-ignore-pawn";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::array<float, 9> verts{0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    const std::array<std::uint16_t, 3> idx{0, 1, 2};
    std::vector<std::uint8_t> bin(verts.size() * sizeof(float) + idx.size() * sizeof(std::uint16_t));
    std::memcpy(bin.data(), verts.data(), verts.size() * sizeof(float));
    std::memcpy(bin.data() + verts.size() * sizeof(float), idx.data(), idx.size() * sizeof(std::uint16_t));
    while (bin.size() % 4 != 0) bin.push_back(0);
    const nlohmann::json gltf = {
        {"asset", {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", {{{"nodes", {0, 1, 2}}}}},
        {"nodes", {
            {{"name", "MeshNoColl__c0#0"}, {"mesh", 0}},
            {{"name", "MeshIgnPawn__c1#1"}, {"mesh", 0}, {"translation", {2, 0, 0}}},
            {{"name", "MeshSolid__c2#2"}, {"mesh", 0}, {"translation", {4, 0, 0}}},
        }},
        {"meshes", {{{"name", "tri"}, {"primitives", {{{"attributes", {{"POSITION", 0}}}, {"indices", 1}, {"mode", 4}}}}}}},
        {"accessors", {
            {{"bufferView", 0}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}, {"min", {0, 0, 0}}, {"max", {1, 1, 0}}},
            {{"bufferView", 1}, {"componentType", 5123}, {"count", 3}, {"type", "SCALAR"}},
        }},
        {"bufferViews", {
            {{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}},
            {{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 6}},
        }},
        {"buffers", {{{"byteLength", bin.size()}}}},
    };
    auto jsonBytes = gltf.dump();
    while (jsonBytes.size() % 4 != 0) jsonBytes.push_back(' ');
    const std::uint32_t jLen = static_cast<std::uint32_t>(jsonBytes.size());
    const std::uint32_t bLen = static_cast<std::uint32_t>(bin.size());
    const std::uint32_t total = 12 + 8 + jLen + 8 + bLen;
    {
        std::ofstream out(dir / "testmap.glb", std::ios::binary);
        const auto u32 = [&](std::uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
        out.write("glTF", 4); u32(2); u32(total);
        u32(jLen); u32(0x4E4F534A); out.write(jsonBytes.data(), jsonBytes.size());
        u32(bLen); u32(0x004E4942); out.write(reinterpret_cast<const char*>(bin.data()), bin.size());
    }
    const nlohmann::json colDoc = {
        {"map", "testmap"}, {"space", "studio-m"},
        {"prims", nlohmann::json::array()},
        {"sets", {{"pawn", {{"prim", nlohmann::json::array()}, {"m", nlohmann::json::array()}, {"count", 0}, {"tris", 0}}},
                  {"projectile", {{"prim", nlohmann::json::array()}, {"m", nlohmann::json::array()}, {"count", 0}, {"tris", 0}}}}},
        {"noCollision", {"MeshNoColl__c0"}},
        {"ignorePawn", {"MeshIgnPawn__c1"}},
    };
    std::ofstream(dir / "testmap.collision.json") << colDoc.dump();
    const auto art = load_terrain_art(dir / "testmap.collision.json", colDoc, false);
    REQUIRE(art.triangles.size() == 2);
    REQUIRE(art.ignorePawn.size() == 2);
    CHECK(art.ignorePawn[0] == 1);
    CHECK(art.ignorePawn[1] == 0);
    const auto pawn = filter_terrain_art({}, art.triangles, art.surfaces, 2.0, 0.3, art.ignorePawn);
    CHECK(pawn.size() == 1);
    const auto bullets = ProjectileWorld::load_map(dir / "testmap.collision.json");
    CHECK_FALSE(bullets.raycast_solid({.2, .2, 1}, {0, 0, -1}, 2));
    CHECK(bullets.raycast_solid({2.2, .2, 1}, {0, 0, -1}, 2));
    CHECK(bullets.raycast_solid({4.2, .2, 1}, {0, 0, -1}, 2));
    std::filesystem::remove_all(dir);
}
