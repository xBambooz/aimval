#include "av/core/step_surface.hpp"
#include "av/sim/step_surface_map.hpp"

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

TEST_CASE("Step surface map skips walls, ignored triangles and unknown surfaces")
{
    const auto grass = step_surface_from_name("Grass");
    std::vector<Triangle> triangles = floor_quad(0, 2, 0, 2, 0);
    std::vector<StepSurface> surfaces{unknown_step_surface, unknown_step_surface};
    // A wall facing x, a floor the pawn ignores, and a floor with an unknown surface.
    triangles.push_back({{{1, 0, 0}, {1, 3, 0}, {1, 0, 2}}});
    surfaces.push_back(grass);
    const auto ignored = floor_quad(10, 12, 0, 2, 0);
    triangles.insert(triangles.end(), ignored.begin(), ignored.end());
    surfaces.insert(surfaces.end(), 2, grass);
    std::vector<std::uint8_t> ignore(triangles.size(), 0);
    ignore[3] = ignore[4] = 1;
    const StepSurfaceMap map(triangles, surfaces, ignore);

    CHECK(map.empty());
    CHECK(map.at({0.5, 0, 0.5}) == unknown_step_surface);
    CHECK(map.at({11, 0, 1}) == unknown_step_surface);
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
