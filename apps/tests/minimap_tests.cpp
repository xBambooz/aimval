#include "../client/kill_banner_math.hpp"
#include "../client/minimap_math.hpp"
#include "av/sim/hitscan.hpp"
#include <doctest/doctest.h>

using namespace aimval;

TEST_CASE("Minimap sight fans hit the nearest thin wall across the yaw wrap")
{
    using namespace av::sim;
    const auto wall = [](double z) {
        return ProjectileTriangle{{{{-15, -10, z}, {15, -10, z}, {0, 20, z}}}, ShotSurface::concrete};
    };
    const std::array triangles{wall(5), wall(2)};
    const ProjectileWorld world(triangles);
    const auto cast = [&](const auto& directions, float limit, auto& distances) {
        world.solid_fan({0, 1, 0}, directions, limit, distances);
    };
    const auto positive = minimap_sight(std::numbers::pi_v<float>, cast);
    const auto negative = minimap_sight(-std::numbers::pi_v<float>, cast);
    for (std::size_t i = 0; i < positive.size(); ++i) {
        CHECK(positive[i] == doctest::Approx(negative[i]));
        CHECK(positive[i] < 3);
    }
    CHECK(positive[positive.size() / 2] == doctest::Approx(2).epsilon(.001));
}

TEST_CASE("Minimap sight reuses only the same eye, yaw and solid geometry")
{
    using namespace av::sim;
    CHECK_FALSE(supports_minimap(""));
    CHECK_FALSE(supports_minimap("range"));
    CHECK(supports_minimap("ascent"));
    ProjectileWorld world;
    const Vec3 eye{0, 1, 0};
    const MinimapSightCache cache(world, eye, 0.f);
    CHECK(cache.matches(world, eye, 0.f));
    CHECK_FALSE(cache.matches(world, {0, 1.01, 0}, 0.f));
    CHECK_FALSE(cache.matches(world, eye, .001f));
    CHECK_FALSE(cache.matches(ProjectileWorld{}, eye, 0.f));
    const Triangle wall{{{-15, -10, -2}, {15, -10, -2}, {0, 20, -2}}};
    CHECK_FALSE(cache.matches(world.with_blocks({&wall, 1}), eye, 0.f));
    const std::array door{ProjectileTriangle{wall, ShotSurface::concrete}};
    world.set_dynamic_triangles(door);
    CHECK_FALSE(cache.matches(world, eye, 0.f));
    const MinimapSightCache closed(world, eye, 0.f);
    CHECK(closed.reach[minimap_sight_samples / 2] == doctest::Approx(2).epsilon(.001));
    world.set_dynamic_triangles({});
    CHECK_FALSE(closed.matches(world, eye, 0.f));
    CHECK(cache.matches(world, eye, 0.f));
}

TEST_CASE("Minimap player stays at the centre")
{
    const auto p = project_minimap(12, -8, 12, -8, .7f, .007, .007);
    CHECK(p.x == doctest::Approx(0));
    CHECK(p.y == doctest::Approx(0));
    CHECK_FALSE(p.clamped);
}

TEST_CASE("Minimap zoom widens coverage and clamps distant markers")
{
    const auto near = project_minimap(10, 0, 0, 0, 0, .007, .014);
    CHECK(near.x == doctest::Approx(13.5));
    const auto p = project_minimap(100, 100, 0, 0, 0, .007, .007);
    CHECK(p.clamped);
    CHECK(std::hypot(p.x, p.y) == doctest::Approx(95 - 13));
    CHECK(p.x == doctest::Approx(p.y));
    const auto scaled = project_minimap(100, 100, 0, 0, 0, .007, .007,
                                         1.5f, false, 2.f);
    CHECK(std::hypot(scaled.x, scaled.y) == doctest::Approx(164));
}

TEST_CASE("Minimap rotation puts straight ahead straight up")
{
    for (const float yaw : {0.f, .7f, 1.9f, -2.4f}) {
        const auto p = project_minimap(-10 * std::sin(yaw), -10 * std::cos(yaw),
                                      0, 0, yaw, .007, .007, 1.5f, true);
        CHECK(p.x == doctest::Approx(0).epsilon(.00001));
        CHECK(p.y == doctest::Approx(-13.5));
    }
}

TEST_CASE("Minimap north follows the upstream map image rotation")
{
    CHECK(minimap_quarter_turns("ascent") == 1);
    CHECK(minimap_quarter_turns("port") == 0);
    const auto p = project_minimap(10, 0, 0, 0, 1.f, .007, .007,
                                  1.5f, false, 1.f, 1);
    CHECK(p.x == doctest::Approx(0).epsilon(.00001));
    CHECK(p.y == doctest::Approx(13.5));
}

TEST_CASE("Kill banner pips spread evenly with the newest at the top")
{
    const auto one = kill_pip_slots(1, 100.f);
    REQUIRE(one.size() == 1);
    CHECK(one[0].x == doctest::Approx(0).epsilon(1e-4).scale(100));
    CHECK(one[0].y == doctest::Approx(-100));
    CHECK(one[0].rotation == doctest::Approx(-2 * std::numbers::pi_v<float>));

    const auto two = kill_pip_slots(2, 100.f);
    REQUIRE(two.size() == 2);
    CHECK(two[0].x == doctest::Approx(100));
    CHECK(two[1].x == doctest::Approx(-100));
    CHECK(two[0].y == doctest::Approx(0).epsilon(1e-4).scale(100));

    for (unsigned n = 3; n <= 5; ++n) {
        const auto slots = kill_pip_slots(n, 100.f);
        REQUIRE(slots.size() == n);
        CHECK(slots.back().x == doctest::Approx(0).epsilon(1e-4).scale(100));
        CHECK(slots.back().y == doctest::Approx(-100));
        float sum_x = 0, sum_y = 0;
        for (const auto& slot : slots) {
            CHECK(std::hypot(slot.x, slot.y) == doctest::Approx(100));
            sum_x += slot.x;
            sum_y += slot.y;
        }
        CHECK(sum_x == doctest::Approx(0).epsilon(1e-3).scale(100));
        CHECK(sum_y == doctest::Approx(0).epsilon(1e-3).scale(100));
    }
}

TEST_CASE("Kill banner wheel spins one slice back below five kills and twice around from five")
{
    CHECK(kill_wheel_spin(1, 1.) == 0.f);
    CHECK(kill_wheel_spin(3, 0.) == 0.f);
    CHECK(kill_wheel_spin(3, .1) == doctest::Approx(1 - std::exp(-.8)));
    CHECK(kill_wheel_spin(3, 2.) == 1.f);
    CHECK(kill_wheel_spin(5, .2) == doctest::Approx(-10 * (1 - std::exp(-1.))));
    CHECK(kill_wheel_spin(5, 3.) == -10.f);
}

TEST_CASE("Kill banner flipbooks skip lead blanks and hold each image for its run")
{
    CHECK(flipbook_frame(0., 40, 2, 20, 2) == -1);
    CHECK(flipbook_frame(2. / 40, 40, 2, 20, 2) == 0);
    CHECK(flipbook_frame(5. / 40, 40, 2, 20, 2) == 1);
    CHECK(flipbook_frame(41.5 / 40, 40, 2, 20, 2) == 19);
    CHECK(flipbook_frame(42.5 / 40, 40, 2, 20, 2) == -1);
    CHECK(flipbook_frame(42.5 / 40, 40, 2, 20, 2, true) == 19);
}

TEST_CASE("Kill banner shows each kill once even though the session lists every kill each frame")
{
    std::size_t seen = 0;
    CHECK(first_unseen_kill(seen, 0) == 0);
    CHECK(first_unseen_kill(seen, 1) == 0);
    CHECK(first_unseen_kill(seen, 1) == 1);
    CHECK(first_unseen_kill(seen, 3) == 1);
    CHECK(first_unseen_kill(seen, 3) == 3);
    CHECK(first_unseen_kill(seen, 0) == 0);
    CHECK(first_unseen_kill(seen, 1) == 0);
}

TEST_CASE("Kill banner resets when a replay restarts its clock or kill list")
{
    CHECK(kill_banner_restart(30., 0., 1, 0));
    CHECK(kill_banner_restart(30., 1., 1, 1));
    CHECK(kill_banner_restart(30., 30., 2, 0));
    CHECK_FALSE(kill_banner_restart(30., 31., 1, 1));
}

TEST_CASE("Fixed minimap layout puts the map centre at the circle centre")
{
    using namespace aimval;
    const auto c = project_minimap_fixed(.5, .5);
    CHECK(c.x == doctest::Approx(0));
    CHECK(c.y == doctest::Approx(0));
    const auto e = project_minimap_fixed(1.0, .5, 1.f, 0, false);
    CHECK(e.x == doctest::Approx(83.6));
    CHECK(e.y == doctest::Approx(0).epsilon(.001));
    const auto zoomed = project_minimap_fixed(.75, .5, 1.f, 0, false, 3.f);
    CHECK(zoomed.x == doctest::Approx(e.x));
    const auto far = project_minimap_fixed(5, .5);
    CHECK(far.clamped);
    CHECK(far.x == doctest::Approx(190 / 2.f - 13.f));
}
