#include "../client/minimap_math.hpp"
#include <doctest/doctest.h>

using namespace aimval;

TEST_CASE("Minimap player stays at the centre")
{
    const auto p = project_minimap(12, -8, 12, -8, .7f, .007, .007);
    CHECK(p.x == doctest::Approx(0));
    CHECK(p.y == doctest::Approx(0));
    CHECK_FALSE(p.clamped);
}

TEST_CASE("Minimap zoom and edge clamp match openVaim")
{
    const auto near = project_minimap(10, 0, 0, 0, 0, .007, .014);
    CHECK(near.x == doctest::Approx(22.5));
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
        CHECK(p.y == doctest::Approx(-22.5));
    }
}

TEST_CASE("Minimap north follows the upstream map image rotation")
{
    CHECK(minimap_quarter_turns("ascent") == 1);
    CHECK(minimap_quarter_turns("port") == 0);
    const auto p = project_minimap(10, 0, 0, 0, 1.f, .007, .007,
                                  1.5f, false, 1.f, 1);
    CHECK(p.x == doctest::Approx(0).epsilon(.00001));
    CHECK(p.y == doctest::Approx(22.5));
}
