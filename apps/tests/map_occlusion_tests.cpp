#include "../../engine/render/src/map_occlusion.hpp"


#include <doctest/doctest.h>

namespace {

using av::map_detail::Geometry;
using av::map_detail::MapOccluders;

// A wall in the plane z, facing the eye at the origin that looks down negative z.
void add_wall(Geometry& geometry, float x0, float x1, float y0, float y1, float z)
{
    const auto first = static_cast<unsigned>(geometry.vertices.size());
    for (const auto& [x, y] : {std::pair{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}) {
        Geometry::Vertex vertex{};
        vertex.surface.position = {x, y, z};
        geometry.vertices.push_back(vertex);
    }
    av::map_detail::Batch batch;
    batch.start = static_cast<unsigned>(geometry.indices.size());
    for (const unsigned corner : {0u, 1u, 2u, 0u, 2u, 3u}) {
        geometry.indices.push_back(first + corner);
    }
    batch.count = 6;
    geometry.batches.push_back(batch);
}

MapOccluders draw(const Geometry& geometry, bool two_sided = false,
                  std::array<float, 3> eye = {}, float facing = 1,
                  unsigned workers = 0, unsigned samples = 1)
{
    MapOccluders occluders;
    occluders.build(geometry, workers);
    // Every face gets its first try within 64 frames.
    for (unsigned frame = 0; occluders.ready() && frame < 64; ++frame) {
        occluders.begin({.eye = eye, .right = {facing, 0, 0}, .up = {0, 1, 0},
                         .forward = {0, 0, -facing}, .tan_x = 16.f / 9, .tan_y = 1,
                         .near_plane = .1f, .width = 1280, .height = 720,
                         .samples = samples});
        for (unsigned i = 0; i < geometry.batches.size(); ++i) {
            occluders.add(i, {{0, 0, -10}, {40, 30, 0}}, two_sided);
        }
        occluders.cull(0, [](std::size_t, std::size_t) {});
    }
    return occluders;
}

DirectX::BoundingBox box(float x, float y, float z, float extent)
{
    return {{x, y, z}, {extent, extent, extent}};
}

}

TEST_CASE("Map occlusion hides only what a wall covers completely")
{
    Geometry geometry;
    add_wall(geometry, -4, 4, -3, 3, -10);
    const auto occluders = draw(geometry);
    if (!occluders.ready()) {
        MESSAGE("Skipped map occlusion check: this processor has no AVX2");
        return;
    }
    CHECK(occluders.hidden(box(0, 0, -15, 1)));
    CHECK(occluders.hidden(box(3, 2, -12, .5f)));
    // In front, through, beside, above and around the eye.
    CHECK_FALSE(occluders.hidden(box(0, 0, -5, .5f)));
    CHECK_FALSE(occluders.hidden(box(0, 0, -10, .5f)));
    CHECK_FALSE(occluders.hidden(box(8, 0, -15, 1)));
    CHECK_FALSE(occluders.hidden(box(5.9f, 0, -15, .2f)));
    CHECK_FALSE(occluders.hidden(box(0, 5, -15, 1)));
    CHECK_FALSE(occluders.hidden(box(0, 0, 0, 1)));
    // A decal on the wall wins the depth test through its bias.
    CHECK_FALSE(occluders.hidden({{0, 0, -10.002f}, {1, 1, 0}}));
}

TEST_CASE("Map occlusion keeps what shows through a gap between walls")
{
    // One pixel is about 2.8 cm at ten metres here.
    Geometry gap;
    add_wall(gap, -9, 0, -3, 3, -10);
    add_wall(gap, .06f, 9, -3, 3, -10);
    const auto open = draw(gap);
    if (!open.ready()) {
        return;
    }
    CHECK_FALSE(open.hidden(box(0, 0, -15, 1)));
    CHECK(open.hidden(box(3, 0, -15, 1)));

    Geometry closed;
    add_wall(closed, -9, 0, -3, 3, -10);
    add_wall(closed, 0, 9, -3, 3, -10);
    CHECK(draw(closed).hidden(box(0, 0, -15, 1)));

    // Screen bands on worker threads give the same answers.
    CHECK(draw(closed, false, {}, 1, 3).hidden(box(0, 0, -15, 1)));
    CHECK_FALSE(draw(gap, false, {}, 1, 3).hidden(box(0, 0, -15, 1)));
}

TEST_CASE("Map occlusion keeps what single samples of a pixel show")
{
    // The gap misses every pixel centre, but not the outer samples of 4x MSAA.
    Geometry crack;
    add_wall(crack, -9, .002f, -3, 3, -10);
    add_wall(crack, .010f, 9, -3, 3, -10);
    const auto occluders = draw(crack);
    if (!occluders.ready()) {
        return;
    }
    CHECK(occluders.hidden(box(0, 0, -15, 1)));
    CHECK_FALSE(draw(crack, false, {}, 1, 0, 4).hidden(box(0, 0, -15, 1)));
    CHECK(draw(crack, false, {}, 1, 0, 4).hidden(box(3, 0, -15, 1)));
}

TEST_CASE("Map occlusion keeps what shows beside a bent or dented wall")
{
    // Four corners that are not flat stay two triangles, and a dent is not filled in.
    Geometry dent;
    add_wall(dent, -4, 4, -3, 3, -10);
    dent.vertices[1].surface.position = {-1, 0, -10};
    const auto occluders = draw(dent);
    if (!occluders.ready()) {
        return;
    }
    CHECK_FALSE(occluders.hidden(box(3, -2, -15, .2f)));
    CHECK_FALSE(occluders.hidden(box(1, -3, -15, .2f)));

    Geometry bent;
    add_wall(bent, -4, 4, -3, 3, -10);
    bent.vertices[3].surface.position = {-4, 3, -20};
    const auto far_corner = draw(bent);
    CHECK_FALSE(far_corner.hidden(box(-3, 2, -12, .2f)));
    CHECK(far_corner.hidden(box(3, -2, -12, .2f)));
}

TEST_CASE("Map occlusion follows wall sides and the near plane")
{
    Geometry geometry;
    add_wall(geometry, -40, 40, -30, 30, -10);
    if (!draw(geometry).ready()) {
        return;
    }
    // From behind, a one sided wall is not drawn at all.
    const std::array<float, 3> behind{0, 0, -30};
    CHECK_FALSE(draw(geometry, false, behind, -1).hidden(box(0, 0, 5, 1)));
    CHECK(draw(geometry, true, behind, -1).hidden(box(0, 0, 5, 1)));

    // A floor under the eye crosses the near plane and still hides the cellar.
    Geometry floor;
    add_wall(floor, -40, 40, -30, 30, 0);
    for (auto& vertex : floor.vertices) {
        auto& p = vertex.surface.position;
        p = {p[0], -1.7f, -p[1]};
    }
    const auto cellar = draw(floor);
    CHECK(cellar.hidden(box(0, -5, -12, 1)));
    CHECK_FALSE(cellar.hidden(box(0, -1, -12, 1)));
}

