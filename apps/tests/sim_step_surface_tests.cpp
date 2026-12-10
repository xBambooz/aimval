#include "av/core/step_surface.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/step_surface_map.hpp"

#include <cstdio>
#include <format>
#include <filesystem>
#include <string>

#include <doctest/doctest.h>

using namespace av;
using namespace av::sim;

namespace {

// Two triangles covering the square [x0, x1] by [z0, z1] at height y (y is up).
std::vector<Triangle> floor_quad(float x0, float x1, float z0, float z1, float y)
{
    return {Triangle{{{x0, y, z0}, {x0, y, z1}, {x1, y, z0}}},
            Triangle{{{x1, y, z0}, {x0, y, z1}, {x1, y, z1}}}};
}

}

TEST_CASE("Step surface names round trip and unknown ids name the default")
{
    for (StepSurface id = 1; id < step_surface_names.size(); ++id) {
        CHECK(step_surface_from_name(step_surface_name(id)) == id);
    }
    CHECK(step_surface_from_name("Water") != unknown_step_surface);
    CHECK(step_surface_from_name("NotASurface") == unknown_step_surface);
    CHECK(step_surface_name(unknown_step_surface) == default_step_surface_name);
    CHECK(step_surface_name(255) == default_step_surface_name);
    CHECK(step_surface_from_name(default_step_surface_name) != unknown_step_surface);
}

TEST_CASE("Map GLB materials resolve to the surface of their physical material")
{
    CHECK(step_surface_for_material("Water_M0_Pond_MI") == step_surface_from_name("Water"));
    CHECK(step_surface_for_material("Puddle_2_M0_MI") == step_surface_from_name("Water"));
    CHECK(step_surface_for_material("Stone_M0_JamBrickA_MI") == step_surface_from_name("Concrete"));
    CHECK(step_surface_for_material("Mud_M0_MI") == step_surface_from_name("Mud"));
    CHECK(step_surface_for_material("No_Such_Material_MI") == unknown_step_surface);
    CHECK(step_surface_for_material("") == unknown_step_surface);
}

TEST_CASE("Step surface map returns the surface under the feet and unknown elsewhere")
{
    const auto concrete = step_surface_from_name("Concrete");
    const auto water = step_surface_from_name("Water");
    auto triangles = floor_quad(0, 8, 0, 8, 0);
    std::vector<StepSurface> surfaces(2, concrete);
    const auto sheet = floor_quad(2, 4, 2, 4, 0.1f);
    triangles.insert(triangles.end(), sheet.begin(), sheet.end());
    surfaces.insert(surfaces.end(), 2, water);
    const StepSurfaceMap map(triangles, surfaces);

    CHECK(map.size() == 4);
    // Stone away from the sheet, water on it: the highest surface in the window wins.
    CHECK(map.at({6.5, 0, 6.5}) == concrete);
    CHECK(map.at({3, 0, 3}) == water);
    CHECK(map.at({3, 0.1, 3}) == water);
    // Nothing under a point outside every triangle, or far above or below the surface.
    CHECK(map.at({20, 0, 20}) == unknown_step_surface);
    CHECK(map.at({6.5, 5, 6.5}) == unknown_step_surface);
    CHECK(map.at({6.5, -5, 6.5}) == unknown_step_surface);
    CHECK(StepSurfaceMap{}.at({0, 0, 0}) == unknown_step_surface);
}

TEST_CASE("Step surface map skips walls and unknown surfaces but keeps pawn ignored art")
{
    const auto grass = step_surface_from_name("Grass");
    std::vector<Triangle> triangles = floor_quad(0, 2, 0, 2, 0);
    std::vector<StepSurface> surfaces{unknown_step_surface, unknown_step_surface};
    // A wall facing x, a floor the pawn collision ignores (still art to stand on), and floors
    // with an unknown surface.
    triangles.push_back({{{1, 0, 0}, {1, 3, 0}, {1, 0, 2}}});
    surfaces.push_back(grass);
    const auto ignored = floor_quad(10, 12, 0, 2, 0);
    triangles.insert(triangles.end(), ignored.begin(), ignored.end());
    surfaces.insert(surfaces.end(), 2, grass);
    const StepSurfaceMap map(triangles, surfaces);

    CHECK(map.size() == 2);
    CHECK(map.at({0.5, 0, 0.5}) == unknown_step_surface);
    CHECK(map.at({1, 1, 1}) == unknown_step_surface);
    CHECK(map.at({11, 0, 1}) == grass);
    // Mismatched surface spans carry no data rather than guessing.
    CHECK(StepSurfaceMap(triangles, std::span<const StepSurface>(surfaces).first(2)).empty());
}

TEST_CASE("Step surface map handles triangles that span grid cells and negative coordinates")
{
    const auto sand = step_surface_from_name("Sand");
    const auto triangles = floor_quad(-30, 30, -30, 30, 1.5f);
    const std::vector<StepSurface> surfaces(2, sand);
    const StepSurfaceMap map(triangles, surfaces);
    CHECK(map.at({-25.5, 1.5, 17.25}) == sand);
    CHECK(map.at({29.9, 1.4, -29.9}) == sand);
    CHECK(map.at({30.5, 1.5, 0}) == unknown_step_surface);
}


TEST_CASE("Lotus C site water steps as Water and the stone beside it as Concrete")
{
    // Real upstream Lotus collision and art, the same files the client loads at runtime.
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/jam.collision.json";
    if (!std::filesystem::exists(path)) return;
    const auto world = CollisionWorld::load_map(path);
    const auto water = step_surface_from_name("Water");
    const auto concrete = step_surface_from_name("Concrete");
    REQUIRE(water != unknown_step_surface);

    // The C site pool (Jam_Water_CSite_FloorBlendMoss_MI sheet, floor at y 1.0) and the paved
    // floor east of it. The Duel spawn at -37, 1.0, -52.26 stands in the water.
    CHECK(world.step_surface({-45, 1.0, -52}) == water);
    CHECK(world.step_surface({-52, 1.0, -48}) == water);
    CHECK(world.step_surface({-33, 1.0, -52}) == concrete);
    CHECK(world.step_surface({-30, 1.0, -48}) == concrete);

    // A walk east along z -52: water, one crossing, then stone and never water again.
    std::string path_log;
    bool left_water = false;
    int crossings = 0;
    for (double x = -48; x <= -28; x += 1) {
        const auto surface = world.step_surface({x, 1.0, -52});
        path_log += std::format(" {:.0f}={}", x, step_surface_name(surface));
        if (surface == water) {
            CHECK_FALSE(left_water);
        } else if (!left_water) {
            left_water = true;
            ++crossings;
        }
    }
    std::printf("Lotus walk east along z -52:%s\n", path_log.c_str());
    CHECK(crossings == 1);
    // Far above or below the floor nothing matches.
    CHECK(world.step_surface({-45, 40.0, -52}) == unknown_step_surface);
}

TEST_CASE("Bullet impacts resolve the material of the triangle that was hit")
{
    const auto glass = step_surface_from_name("Glass");
    const auto metal = step_surface_from_name("Metal");
    REQUIRE(glass != unknown_step_surface);
    // A glass pane at x 5 and a metal wall behind it at x 9, both facing the shooter at the origin.
    const std::vector<ProjectileTriangle> walls{
        {Triangle{{{5, -2, -2}, {5, 2, -2}, {5, -2, 2}}}, ShotSurface::glass, false, glass},
        {Triangle{{{5, 2, -2}, {5, 2, 2}, {5, -2, 2}}}, ShotSurface::glass, false, glass},
        {Triangle{{{9, -2, -2}, {9, 2, -2}, {9, -2, 2}}}, ShotSurface::metal, false, metal},
        {Triangle{{{9, 2, -2}, {9, 2, 2}, {9, -2, 2}}}, ShotSurface::metal, false, metal}};
    const ProjectileWorld world(walls);

    const auto pane = world.raycast_solid({0, 0, 0}, {1, 0, 0});
    REQUIRE(pane);
    CHECK(pane->material == glass);
    const Vec3 point{5, 0, 0};
    CHECK(world.material_at(point, pane->normal) == glass);
    // The normal may face either way, and a hit point a few millimeters off the surface still counts.
    CHECK(world.material_at(point, -pane->normal) == glass);
    CHECK(world.material_at({5.004, 0.3, 0.1}, {-1, 0, 0}) == glass);
    CHECK(world.material_at({9, 0, 0}, {-1, 0, 0}) == metal);
    // Open air, a zero normal and a surface far from the point have no material.
    CHECK(world.material_at({2, 0, 0}, {-1, 0, 0}) == unknown_step_surface);
    CHECK(world.material_at(point, {0, 0, 0}) == unknown_step_surface);
    CHECK(world.material_at({7, 0, 0}, {-1, 0, 0}) == unknown_step_surface);
}

TEST_CASE("Lotus shots into the C site water resolve Water and into stone resolve Concrete")
{
    // Real upstream Lotus collision and art: the world a bullet hits, with the material of each triangle.
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT)
        / ".upstream/open-aim/app/site/aim-maps/jam.collision.json";
    if (!std::filesystem::exists(path)) return;
    const auto world = ProjectileWorld::load_map(path);
    const auto water = step_surface_from_name("Water");
    const auto concrete = step_surface_from_name("Concrete");

    std::string log;
    const auto shoot = [&](Vec3 origin, Vec3 direction) {
        const auto hit = world.raycast_solid(origin, direction);
        if (!hit) return unknown_step_surface;
        const auto point = origin + direction * hit->distance;
        const auto surface = world.material_at(point, hit->normal);
        log += std::format(" ({:.1f},{:.1f},{:.1f})->{} hit.y={:.2f} direct={}", origin.x, origin.y,
                           origin.z, step_surface_name(surface), point.y, step_surface_name(hit->material));
        return surface;
    };
    // Straight down into the pool (the sheet is at y 1.0) and into the paved floor east of it.
    CHECK(shoot({-45, 4, -52}, {0, -1, 0}) == water);
    CHECK(shoot({-52, 4, -48}, {0, -1, 0}) == water);
    CHECK(shoot({-33, 4, -52}, {0, -1, 0}) == concrete);
    CHECK(shoot({-30, 4, -48}, {0, -1, 0}) == concrete);
    // A slanted shot, as from a player standing at the pool edge.
    CHECK(shoot({-33, 2.5, -52}, glm::normalize(Vec3{-1, -0.35, 0})) == water);
    std::printf("Lotus impact rays:%s\n", log.c_str());
}
