#include <doctest/doctest.h>

#include "av/sim/collision.hpp"
#include "av/sim/doors.hpp"

#include <cmath>
#include <filesystem>
#include <numbers>

namespace {

using namespace av::sim;

// A thin box wall centred on the vertical axis at (pivotX, groundY, pivotZ), long along x.
std::vector<Triangle> box_wall(Vec3 pivot, double halfLength, double halfThickness,
                               double height)
{
    const Vec3 a{pivot.x - halfLength, pivot.y, pivot.z - halfThickness};
    const Vec3 b{pivot.x + halfLength, pivot.y, pivot.z - halfThickness};
    const Vec3 c{pivot.x + halfLength, pivot.y, pivot.z + halfThickness};
    const Vec3 d{pivot.x - halfLength, pivot.y, pivot.z + halfThickness};
    const auto quad = [](std::vector<Triangle>& out, Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3) {
        out.push_back({p0, p1, p2});
        out.push_back({p0, p2, p3});
    };
    std::vector<Triangle> out;
    const double top = pivot.y + height;
    quad(out, {a.x, a.y, a.z}, {b.x, b.y, b.z}, {b.x, top, b.z}, {a.x, top, a.z});
    quad(out, {c.x, a.y, c.z}, {d.x, d.y, d.z}, {d.x, top, d.z}, {c.x, top, c.z});
    quad(out, {d.x, a.y, d.z}, {a.x, a.y, a.z}, {a.x, top, a.z}, {d.x, top, d.z});
    quad(out, {b.x, a.y, b.z}, {c.x, a.y, c.z}, {c.x, top, c.z}, {b.x, top, b.z});
    return out;
}

CollisionResult walk_through(const CollisionWorld& world, Vec3 center, Vec3 direction)
{
    const Capsule capsule{0.3, 0.9, 0.3, 0.7};
    CollisionResult result{center};
    for (int tick = 0; tick < 64; ++tick) {
        result = world.move(result.center, direction / 32.0, capsule, false);
        if (result.hitWall) break;
    }
    return result;
}

MapDoor make_rotating()
{
    MapDoor door;
    door.id = "test-rotate";
    door.kind = DoorKind::rotate;
    door.duration = 1.0;
    door.useDistance = 4.0;
    door.center = {0, 0, 0};
    door.angle = std::numbers::pi / 2;
    door.radius = 3.0;
    DoorPart part;
    part.closed = box_wall({0, 0, 0}, 3.0, 0.1, 4.0);
    door.parts.push_back(std::move(part));
    return door;
}

MapDoor make_sliding()
{
    MapDoor door;
    door.id = "test-slide";
    door.kind = DoorKind::slide;
    door.duration = 0.5;
    door.useDistance = 3.0;
    door.center = {0, 0, 0};
    door.radius = 1.5;
    DoorPart left, right;
    left.closed = box_wall({-1.5, 0, 0}, 1.5, 0.1, 3.0);
    left.translation = {-1.5, 0, 0};
    right.closed = box_wall({1.5, 0, 0}, 1.5, 0.1, 3.0);
    right.translation = {1.5, 0, 0};
    door.parts.push_back(std::move(left));
    door.parts.push_back(std::move(right));
    return door;
}

} // namespace

TEST_CASE("Map door state machine opens, closes and reverses")
{
    MapDoors doors;
    doors.add(make_sliding());
    REQUIRE(doors.doors().size() == 1);
    CHECK(doors.doors()[0].phase == DoorPhase::closed);

    const auto started = doors.use({0, 0, 2}, {0, 0});
    REQUIRE(started.has_value());
    CHECK(started->open);
    CHECK(doors.doors()[0].phase == DoorPhase::opening);
    CHECK(doors.update(0.25));
    CHECK(doors.doors()[0].progress == doctest::Approx(0.5));
    CHECK(doors.transitions().empty());
    CHECK(doors.update(0.25));
    CHECK(doors.doors()[0].phase == DoorPhase::open);
    REQUIRE(doors.transitions().size() == 1);
    CHECK(doors.transitions()[0].open);

    const auto closed = doors.use({0, 0, 2}, {0, 0});
    REQUIRE(closed.has_value());
    CHECK_FALSE(closed->open);
    CHECK(doors.update(0.1)); // closing
    const auto reversed = doors.use({0, 0, 2}, {0, 0});
    REQUIRE(reversed.has_value());
    CHECK(reversed->open);
    CHECK(doors.doors()[0].phase == DoorPhase::opening);
}

TEST_CASE("Map door use respects reach and facing")
{
    MapDoors doors;
    doors.add(make_rotating());
    CHECK_FALSE(doors.use({10, 0, 0}, {0, 0}).has_value());
    // Looking away from the door outside the short radius does not trigger.
    CHECK_FALSE(doors.use({0, 0, 3.5}, {std::numbers::pi, 0}).has_value());
    // Facing the door within reach triggers it (yaw 0 faces -z).
    CHECK(doors.use({0, 0, 3}, {0, 0}).has_value());
}

TEST_CASE("Map door slide collision follows the open amount")
{
    MapDoors doors;
    doors.add(make_sliding());
    CollisionWorld world;
    doors.write_collision(world);
    REQUIRE(world.triangle_count() > 0);
    // Closed: a ray through the centre hits the paired panels.
    CHECK(world.ray_blocked({0, 1.5, 3}, {0, 0, -1}, 5.0));
    CHECK(world.ray_hit({0, 1.5, 3}, {0, 0, -1}, 5.0).has_value());

    const auto blocked = walk_through(world, {0, 0.95, 1}, {0, 0, -1});
    CHECK(blocked.hitWall);
    CHECK(blocked.center.z > 0.3);

    REQUIRE(doors.use({0, 0, 2}, {0, 0}));
    REQUIRE(doors.update(0.5));
    doors.write_collision(world);
    const auto clear = walk_through(world, {0, 0.95, 1}, {0, 0, -1});
    CHECK_FALSE(clear.hitWall);
    CHECK(clear.center.z == doctest::Approx(-1));
    // Open: panels moved apart along x, so the centre line is clear but the sides block.
    CHECK_FALSE(world.ray_blocked({0, 1.5, 3}, {0, 0, -1}, 5.0));
    CHECK(world.ray_blocked({-3, 1.5, 3}, {0, 0, -1}, 5.0));
}

TEST_CASE("Map door rotation carries collision through the swing")
{
    MapDoors doors;
    doors.add(make_rotating());
    CollisionWorld world;
    doors.write_collision(world);
    // Closed slab lies along x: at x=2 a ray along z hits it, at z=2 a ray along x misses.
    CHECK(world.ray_blocked({2, 1.5, 3}, {0, 0, -1}, 5.0));
    CHECK_FALSE(world.ray_blocked({5, 1.5, 2}, {-1, 0, 0}, 10.0));

    REQUIRE(doors.use({0, 0, 3}, {0, 0}));
    CHECK(doors.update(0.5));
    CHECK(doors.doors()[0].progress == doctest::Approx(0.5));
    doors.write_collision(world);
    // At 45 degrees the slab lies on the diagonal, so both probe rays hit it.
    CHECK(world.ray_blocked({2, 1.5, 3}, {0, 0, -1}, 5.0));
    CHECK(world.ray_blocked({5, 1.5, 2}, {-1, 0, 0}, 10.0));

    REQUIRE(doors.update(0.5));
    doors.write_collision(world);
    // Fully rotated 90 degrees: slab lies along z, so the probes swap.
    CHECK_FALSE(world.ray_blocked({2, 1.5, 3}, {0, 0, -1}, 5.0));
    CHECK(world.ray_blocked({5, 1.5, 2}, {-1, 0, 0}, 10.0));
}

TEST_CASE("Bind door definitions load from the export collision")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto definitions = root / "data" / "map-doors.json";
    const auto bindPath = root / ".upstream/open-aim/app/site/aim-maps/duality.collision.json";
    if (!std::filesystem::exists(bindPath)) return;
    auto bind = MapDoors::load(definitions, "duality", bindPath);
    REQUIRE(bind.doors().size() == 2);
    CHECK(bind.doors()[0].id == "bind-a");
    CHECK(bind.doors()[0].kind == DoorKind::slide);
    CHECK(bind.doors()[0].center.z == doctest::Approx(-76.4).epsilon(0.05));
    CHECK(bind.doors()[0].center.x == doctest::Approx(50.4).epsilon(0.1));
    CHECK(bind.doors()[1].center.x == doctest::Approx(-24.65).epsilon(0.1));
    CHECK(bind.doors()[1].center.z == doctest::Approx(-89.0).epsilon(0.1));

    CollisionWorld world;
    for (const auto& door : bind.doors()) {
        bind.write_collision(world);
        const Vec3 approach = door.center + Vec3{1, -1, 0};
        const auto blocked = walk_through(world, approach, {-1, 0, 0});
        CAPTURE(door.id);
        CHECK(blocked.hitWall);
        CHECK(blocked.center.x > door.center.x);
        REQUIRE(bind.set_open(door.id, true, true));
        bind.write_collision(world);
        const auto cleared = walk_through(world, approach, {-1, 0, 0});
        CHECK_FALSE(cleared.hitWall);
        CHECK(cleared.center.x < door.center.x);
    }
}

TEST_CASE("Bind automatic doors stay open for any overlapping player and close after three seconds")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto collision = root / ".upstream/open-aim/app/site/aim-maps/duality.collision.json";
    if (!std::filesystem::is_regular_file(collision)) return;
    auto doors = MapDoors::load(root / "data/map-doors.json", "duality", collision);
    REQUIRE(doors.doors().size() == 2);
    const Capsule capsule{0.3, 0.9, 0.3, 0.7};
    for (const auto& door : doors.doors()) {
        CAPTURE(door.id);
        REQUIRE(door.triggerCenter);
        const auto inside = *door.triggerCenter - Vec3{0, capsule.halfHeight, 0};
        const auto outside = inside + Vec3{door.triggerHalf.x + capsule.radius + 0.01, 0, 0};
        const std::array players{outside, inside};
        doors.update_proximity(1, std::span{players}.first(1), capsule);
        CHECK(door.phase == DoorPhase::closed);
        doors.update_proximity(0, players, capsule);
        CHECK(door.phase == DoorPhase::opening);
        REQUIRE(doors.update(0.3));
        CHECK(door.phase == DoorPhase::open);
        doors.update_proximity(4, players, capsule);
        CHECK(door.phase == DoorPhase::open);
        doors.update_proximity(2, {}, capsule);
        CHECK(door.phase == DoorPhase::open);
        const auto doorway = door.doorwayCenter - Vec3{0, capsule.halfHeight, 0};
        doors.update_proximity(1, std::span{&doorway, 1}, capsule);
        CHECK(door.phase == DoorPhase::open);
        doors.update_proximity(3, {}, capsule);
        CHECK(door.phase == DoorPhase::closing);
        REQUIRE(doors.update(0.3));
        CHECK(door.phase == DoorPhase::closed);
        doors.update_proximity(0.49, players, capsule);
        CHECK(door.phase == DoorPhase::closed);
        doors.update_proximity(0.02, players, capsule);
        CHECK(door.phase == DoorPhase::opening);
        REQUIRE(doors.set_open(door.id, false, true));
    }
}

TEST_CASE("Lotus door blocks a player until the middle of each rotation")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto collision = root / ".upstream/open-aim/app/site/aim-maps/jam.collision.json";
    if (!std::filesystem::exists(collision)) return;
    auto doors = MapDoors::load(root / "data/map-doors.json", "jam", collision);
    REQUIRE(doors.doors().size() == 2);
    // Door bottoms rest on the floor: actor root Z + 100 cm (switches at Z 150 and 299).
    CHECK(doors.doors()[0].center.y == doctest::Approx(1.5));
    CHECK(doors.doors()[1].center.y == doctest::Approx(3.0));
    CollisionWorld world;
    for (std::size_t i = 0; i < doors.doors().size(); ++i) {
        const auto& door = doors.doors()[i];
        CAPTURE(door.id);
        REQUIRE(door.kind == DoorKind::rotate);
        const Vec3 forward = i == 0 ? Vec3{-1, 0, 0} : Vec3{0, 0, -1};
        const Vec3 aside = i == 0 ? Vec3{0, 0, 1.25} : Vec3{1.25, 0, 0};
        const Vec3 approach = door.center - forward + aside + Vec3{0, 0.95, 0};
        const Vec3 feet = door.center - forward * 3.0;
        const ViewAngles view{i == 0 ? std::numbers::pi / 2 : 0.0, 0};
        doors.write_collision(world);
        CHECK(walk_through(world, approach, forward).hitWall);

        for (const double end : {1.0, 0.0}) {
            REQUIRE(doors.use(feet, view));
            CHECK_FALSE(doors.use(feet, view));
            REQUIRE(doors.update(door.duration / 2));
            CHECK(door.openness() == doctest::Approx(0.5));
            doors.write_collision(world);
            CHECK_FALSE(walk_through(world, approach, forward).hitWall);
            REQUIRE(doors.update(door.duration / 2));
            CHECK(door.phase == DoorPhase::closed);
            CHECK(door.progress == end);
            doors.write_collision(world);
            CHECK(walk_through(world, approach, forward).hitWall);
        }
    }
}
