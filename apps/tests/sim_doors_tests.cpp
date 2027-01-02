#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include "av/sim/collision.hpp"
#include "av/sim/doors.hpp"
#include "av/sim/hitscan.hpp"

#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <set>
#include <map>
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

TEST_CASE("Map switch press has a short clock shared through existing door state")
{
    auto door = make_sliding();
    door.duration = 5;
    door.resetOnRound = true;
    door.switches = {{0, 1.6, 1}};
    door.switchPress = {{"lever", {0, 1, 0}, 1, .5, 0, true}};
    MapDoors server, joined;
    server.add(door);
    joined.add(door);

    const auto amount = [](const MapDoors& state) {
        const auto& mapDoor = state.doors().front();
        return mapDoor.switch_press_amount(mapDoor.switchPress.front());
    };
    CHECK(amount(server) == 0);
    REQUIRE(server.use({0, 0, 2}, {}).has_value());
    server.update(.25);
    CHECK(amount(server) == doctest::Approx(.5));
    server.update(.25);
    CHECK(amount(server) == doctest::Approx(1));
    joined.apply_state(server.packed_state());
    CHECK(amount(joined) == doctest::Approx(amount(server)).epsilon(.001));
    server.update(.51);
    CHECK(amount(server) == 0);
    REQUIRE(server.use({0, 0, 2}, {}).has_value());
    CHECK(amount(server) == 0);
    CHECK(server.reset_round());
    joined.apply_state(server.packed_state());
    CHECK(amount(joined) == 0);
}

TEST_CASE("A bullet or a melee contact damages a door once and opens collision on break")
{
    const auto rulesDir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto rules = WeaponRules::load(rulesDir / "upstream-weapons.json", rulesDir / "upstream.json");
    const auto& weapon = rules.weapon("vandal");
    const auto amount = weapon_damage(weapon, HitZone::body, 1);
    auto door = make_rotating();
    door.health.maxHealth = amount + 50;
    door.surface = ShotSurface::impenetrable;
    door.health.stages = {{50, "dented"}};
    MapDoors authority, observer;
    authority.add(door);
    observer.add(door);

    CollisionWorld collision;
    ProjectileWorld projectiles;
    authority.write_collision(collision, &projectiles);
    const Vec3 eye{0, 1.6, 1};
    const Vec3 shotDirection{0, 0, -1};
    const Vec3 behind{0, 1.6, -1};
    const HitShape body{HitShapeKind::sphere, HitZone::body, behind, {1, 0, 0, 0}, .25};
    const std::array targets{ShotTarget{1, std::span{&body, 1}}};
    const auto pellet = hitscan(projectiles, rules, weapon, eye, shotDirection, targets);
    REQUIRE(pellet.first);
    CHECK_FALSE(pellet.first->actor);
    REQUIRE(pellet.holes.size() == 1);
    CHECK(pellet.holes[0].door == 1);
    const auto ability = projectiles.raycast_ability(eye, shotDirection, 2);
    REQUIRE(ability);
    CHECK(ability->door == 1);
    auto duplicate = pellet;
    duplicate.holes.push_back(pellet.holes[0]);
    CHECK_FALSE(authority.damage(std::span{&duplicate, 1}));
    CHECK(authority.doors().front().health.health == doctest::Approx(50));
    CHECK(authority.damage_state() == std::vector<std::uint8_t>{1});
    CHECK_FALSE(observer.apply_damage_state(authority.damage_state()));
    CHECK(observer.doors().front().health.stage == 1);
    CHECK_FALSE(projectiles.sight_clear(eye, behind));

    WeaponShot knife;
    knife.origin = eye;
    knife.melee = MeleeAttack::light;
    knife.pellets[0].direction = shotDirection;
    const auto swing = resolve_weapon_shot(projectiles, rules, weapon, knife, {});
    REQUIRE(swing.pellets.size() == 1);
    REQUIRE(swing.pellets[0].holes.size() == 1);
    CHECK(swing.pellets[0].holes[0].door == 1);
    CHECK(authority.damage(swing.pellets));
    const auto start = std::chrono::steady_clock::now();
    authority.write_collision(collision, &projectiles);
    MESSAGE("Synthetic broken door rebuild in microseconds: ",
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
    REQUIRE(observer.apply_damage_state(authority.damage_state()));
    CHECK_FALSE(collision.has_dynamic_triangles());
    CHECK(projectiles.sight_clear(eye, behind));
    const auto next = hitscan(projectiles, rules, weapon, eye, shotDirection, targets);
    REQUIRE(next.first);
    CHECK(next.first->actor == 1);

    REQUIRE(authority.reset_round());
    authority.write_collision(collision, &projectiles);
    CHECK(collision.has_dynamic_triangles());
    CHECK_FALSE(projectiles.sight_clear(eye, behind));
    CHECK(observer.apply_damage_state(authority.damage_state()));
    REQUIRE(authority.set_breakage_enabled(false));
    authority.write_collision(collision, &projectiles);
    CHECK(authority.damage_state().empty());
    CHECK_FALSE(authority.damage(swing.pellets));
    CHECK_FALSE(authority.doors().front().broken());
    // An older client has no such wall, so the server must not block it with one.
    CHECK_FALSE(collision.has_dynamic_triangles());
}

TEST_CASE("Ascent door break rebuilds only dynamic geometry")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto path = root / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!std::filesystem::is_regular_file(path)) return;
    auto collision = CollisionWorld::load_map(path);
    auto projectiles = ProjectileWorld::load_map(path);
    const auto staticCount = collision.triangle_count();
    auto breakable = make_rotating();
    breakable.health.maxHealth = 10;
    MapDoors doors;
    doors.add(std::move(breakable));
    auto neighbour = make_sliding();
    doors.add(std::move(neighbour));
    doors.write_collision(collision, &projectiles);
    REQUIRE(doors.damage(1, 10));
    const auto start = std::chrono::steady_clock::now();
    doors.write_collision(collision, &projectiles);
    const auto micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start);
    MESSAGE("Ascent dynamic door rebuild in microseconds: ", micros.count());
    CHECK(collision.triangle_count() > staticCount);
    CHECK(collision.triangle_count() == staticCount + doors.doors()[1].collision().size());
}

TEST_CASE("Shootable switch stages, toggles once, rearms and resets with the round")
{
    const auto rulesDir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto rules = WeaponRules::load(rulesDir / "upstream-weapons.json", rulesDir / "upstream.json");
    const auto& weapon = rules.weapon("vandal");
    const Vec3 eye{0, 1.6, 1};
    const Vec3 direction{0, 0, -1};
    const auto amount = weapon_damage(weapon, HitZone::body, 1);
    auto door = make_rotating();
    door.shootable = ShootableSwitch{
        .health = DoorHealth{.maxHealth = amount * 2, .stages = {{amount, "dented"}}},
        .mesh = "switch",
        .center = {0, 1.6, .5},
        .half = {.1, .1, .1},
        .timer = 1,
    };
    MapDoors server, replica;
    server.add(door);
    replica.add(door);
    CollisionWorld collision;
    ProjectileWorld projectiles;
    server.write_collision(collision, &projectiles);
    CHECK_FALSE(server.use({0, 0, 1}, {}));
    CHECK_FALSE(collision.ray_blocked(eye, direction, .65));
    const auto hit = hitscan(projectiles, rules, weapon, eye, direction, {});
    REQUIRE(hit.holes.size() == 1);
    REQUIRE(hit.holes[0].door != 0);

    CHECK_FALSE(server.damage(std::span{&hit, 1}));
    CHECK(server.doors().front().shootable->health.stage == 1);
    CHECK_FALSE(replica.apply_damage_state(server.damage_state()));
    CHECK(replica.doors().front().shootable->health.stage == 1);
    REQUIRE(server.damage(std::span{&hit, 1}));
    CHECK(server.doors().front().phase == DoorPhase::opening);
    CHECK(server.doors().front().shootable->health.broken());
    CHECK_FALSE(server.damage(std::span{&hit, 1}));
    REQUIRE(replica.apply_damage_state(server.damage_state()));
    server.write_collision(collision, &projectiles);
    CHECK(projectiles.sight_clear(eye, Vec3{0, 1.6, .3}));
    CHECK(server.update(.5));
    CHECK(server.doors().front().shootable->health.broken());
    CHECK(server.update(.5));
    CHECK_FALSE(server.doors().front().shootable->health.broken());
    server.write_collision(collision, &projectiles);
    CHECK_FALSE(projectiles.sight_clear(eye, Vec3{0, 1.6, .3}));
    REQUIRE(server.reset_round());
    CHECK(server.doors().front().phase == DoorPhase::closed);
    CHECK(replica.apply_damage_state(server.damage_state()));
    CHECK_FALSE(replica.doors().front().shootable->health.broken());
}

TEST_CASE("Extended door motion joins at the third door pose and freezes for older peers")
{
    MapDoors authority, joined;
    for (auto* doors : {&authority, &joined}) {
        for (const auto* id : {"first", "second", "third"}) {
            auto door = make_rotating();
            door.id = id;
            doors->add(door);
        }
    }
    REQUIRE(authority.set_open("third", true));
    REQUIRE(authority.update(.25));
    CHECK(authority.packed_state() == 0);
    REQUIRE(joined.apply_extra_motion_state(authority.extra_motion_state()));
    CHECK(joined.doors()[2].phase == DoorPhase::opening);
    CHECK(joined.doors()[2].progress == doctest::Approx(.25).epsilon(.001));
    REQUIRE(authority.set_breakage_enabled(false));
    CHECK(authority.extra_motion_state().empty());
    CHECK(authority.doors()[2].phase == DoorPhase::closed);
    CHECK_FALSE(authority.set_open("third", true));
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

TEST_CASE("Repeated door loads isolate state and notice edits with unchanged file metadata")
{
    namespace fs = std::filesystem;
    const auto root = fs::path(AV_TEST_SCRATCH) / "door-reload";
    fs::create_directories(root);
    const auto definitions = root / "doors.json";
    const auto collision = root / "collision.json";
    const auto stamp = fs::file_time_type::clock::now();
    const auto write = [&](const fs::path& path, const std::string& bytes) {
        std::ofstream(path, std::ios::binary) << bytes;
        REQUIRE(fs::file_size(path) == bytes.size());
        fs::last_write_time(path, stamp);
    };
    std::string doc = R"({"maps":{
        "a":{"doors":[{"id":"left","kind":"rotate","center":[1,0,0],"name":"panel"}]},
        "b":{"doors":[{"id":"right","kind":"rotate","center":[2,0,0],"name":"panel"}]}}})";
    std::string mesh = R"({"prims":[{"name":"panel","pos":[0,0,0,100,0,0,0,100,0],"idx":[0,1,2]}]})";
    write(definitions, doc);
    write(collision, mesh);
    const auto load = [&](std::string_view map = "a") {
        return MapDoors::load(definitions, map, collision);
    };

    auto first = load();
    REQUIRE(first.set_open("left", true));
    REQUIRE(first.update(1));
    REQUIRE_FALSE(first.transitions().empty());
    auto next = load();
    REQUIRE(next.doors().size() == 1);
    CHECK(next.packed_state() == 0);
    CHECK(next.transitions().empty());
    CHECK(next.doors()[0].radius == doctest::Approx(1));
    REQUIRE(next.set_progress("left", 0.5));
    CHECK(first.doors()[0].progress == 1);
    CHECK(load().packed_state() == 0);

    const auto checkMap = [&](std::string_view map, std::string_view id) {
        for (int i = 0; i < 16; ++i) {
            auto doors = load(map);
            if (doors.packed_state() != 0 || !doors.set_open(id, true, true)) return false;
        }
        return true;
    };
    auto other = std::async(std::launch::async, checkMap, "b", "right");
    CHECK(checkMap("a", "left"));
    CHECK(other.get());

    REQUIRE(load().find("left"));
    doc.replace(doc.find("left"), 4, "gate");
    write(definitions, doc);
    REQUIRE(load().find("gate"));
    mesh.replace(mesh.find("100"), 3, "300");
    write(collision, mesh);
    const auto edited = load();
    REQUIRE(edited.find("gate"));
    CHECK(edited.find("gate")->radius == doctest::Approx(3));

    write(collision, mesh.substr(0, mesh.size() - 1) + "!");
    CHECK_THROWS((void)load());
    CHECK(load("missing").empty());
    fs::remove(collision);
    CHECK(load().empty());
    write(collision, mesh);
    write(definitions, doc.substr(0, doc.size() - 1) + "!");
    CHECK_THROWS((void)load());
    fs::remove(definitions);
    CHECK(load().empty());
    fs::remove(collision);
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
    for (const auto& door : bind.doors()) {
        CHECK(door.sounds[static_cast<std::size_t>(DoorPhase::opening)] == "media/map-doors/bind-open-start.wav");
        CHECK(door.sounds[static_cast<std::size_t>(DoorPhase::open)] == "media/map-doors/bind-open-end.wav");
        CHECK(door.sounds[static_cast<std::size_t>(DoorPhase::closing)] == "media/map-doors/bind-close-start.wav");
        CHECK(door.sounds[static_cast<std::size_t>(DoorPhase::closed)] == "media/map-doors/bind-close-end.wav");
    }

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
    REQUIRE(doors.doors().size() == 3); // two rotating doors, then the breakable wall
    // Door bottoms rest on the floor: actor root Z + 100 cm (switches at Z 150 and 299).
    CHECK(doors.doors()[0].center.y == doctest::Approx(1.5));
    CHECK(doors.doors()[1].center.y == doctest::Approx(3.0));
    CollisionWorld world;
    ProjectileWorld projectiles;
    auto replica = doors;
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& door = doors.doors()[i];
        CAPTURE(door.id);
        REQUIRE(door.kind == DoorKind::rotate);
        REQUIRE(door.switches.size() == 2);
        const Vec3 forward = i == 0 ? Vec3{-1, 0, 0} : Vec3{0, 0, -1};
        const Vec3 aside = i == 0 ? Vec3{0, 0, 1.25} : Vec3{1.25, 0, 0};
        const Vec3 approach = door.center - forward + aside + Vec3{0, 0.95, 0};
        const Vec3 eyeOffset{0, 1.6, 0};
        const Vec3 from = approach + Vec3{0, .75, 0};
        const Vec3 to = from + forward * 2.0;
        doors.write_collision(world, &projectiles);
        CHECK(walk_through(world, approach, forward).hitWall);
        CHECK_FALSE(projectiles.sight_clear(from, to));
        CHECK_FALSE(doors.use(door.center - forward * 2.0, {}));

        for (const double end : {1.0, 0.0}) {
            const auto& button = door.switches[end == 1.0 ? 0 : 1];
            const Vec3 feet = button - eyeOffset;
            CHECK_FALSE(doors.use(feet + Vec3{0, 3, 0}, {}));
            const auto started = doors.use(feet, {});
            REQUIRE(started);
            CHECK(started->id == door.id);
            CHECK_FALSE(doors.use(feet, {}));
            REQUIRE(doors.update(door.duration / 2));
            CHECK(door.openness() == doctest::Approx(0.5));
            replica.apply_state(doors.packed_state());
            CHECK(replica.doors()[i].phase == door.phase);
            CHECK(replica.doors()[i].openness() == doctest::Approx(0.5).epsilon(.001));
            doors.write_collision(world, &projectiles);
            CHECK_FALSE(walk_through(world, approach, forward).hitWall);
            CHECK(projectiles.sight_clear(from, to));
            REQUIRE(doors.update(door.duration / 2));
            CHECK(door.phase == DoorPhase::closed);
            CHECK(door.progress == end);
            CHECK_FALSE(doors.use(feet, {}));
            doors.update(0.11);
            doors.write_collision(world, &projectiles);
            CHECK(walk_through(world, approach, forward).hitWall);
            CHECK_FALSE(projectiles.sight_clear(from, to));
        }
        REQUIRE(doors.use(door.switches.front() - eyeOffset, {}));
        REQUIRE(doors.update(door.duration / 2));
        REQUIRE(doors.reset_round());
        CHECK(door.progress == 0);
        CHECK(door.phase == DoorPhase::closed);
        CHECK(door.switchCooldownRemaining == 0);
    }
}

TEST_CASE("Map switch prompt shows exactly when the use key works")
{
    auto door = make_rotating();
    door.cycle = true;
    door.useDistance = 1.35;
    door.switchCooldown = 10.1;
    door.duration = 10;
    door.switches = {{0, 1.5, 8}, {0, 1.5, -8}};
    door.switchAxes = {{.01, 0, 0}, {-.01, 0, 0}};
    MapDoors doors;
    doors.add(door);
    CHECK_FALSE(doors.switch_in_reach({0, 0, 0}));
    CHECK_FALSE(doors.switch_in_reach({0, 0, 6.5}));
    const auto reached = doors.switch_in_reach({0, 0, -7});
    REQUIRE(reached);
    CHECK(reached->position.z == -8);
    CHECK(reached->axis.x == -.01);
    // Range based: facing away still works.
    REQUIRE(doors.use({0, 0, 7}, {std::numbers::pi, 0}));
    CHECK_FALSE(doors.switch_in_reach({0, 0, 7}));
    CHECK_FALSE(MapDoors::switch_ready(doors.doors()[0]));
    // Another client only receives the packed state.
    MapDoors remote;
    remote.add(door);
    doors.update(1);
    remote.apply_state(doors.packed_state());
    CHECK_FALSE(remote.switch_in_reach({0, 0, 7}));
    doors.update(9);
    CHECK_FALSE(doors.switch_in_reach({0, 0, 7}));
    doors.update(.2);
    CHECK(doors.switch_in_reach({0, 0, 7}));
    CHECK(MapDoors::switch_ready(doors.doors()[0]));
}

TEST_CASE("Ascent doors start open, lift and close from their switches")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto collision = root / ".upstream/open-aim/app/site/aim-maps/ascent.collision.json";
    if (!std::filesystem::exists(collision)) return;
    auto doors = MapDoors::load(root / "data/map-doors.json", "ascent", collision);
    REQUIRE(doors.doors().size() == 5); // two doors, then the window and two walls
    for (const auto& id : {"ascent-a", "ascent-b"}) {
        const auto& door = *doors.find(id);
        CHECK(door.phase == DoorPhase::open);
        // The placed WindowShieldA1 and WindowShieldB1 override the class travel and time.
        CHECK(door.duration == 5);
        // WindowShield's DoorPiece1 uses the armored plate material: bullets never cross it.
        CHECK(door.surface == ShotSurface::impenetrable);
        CHECK(door.parts.front().translation.y == doctest::Approx(door.id == "ascent-a" ? 4.2 : 3.95));
        REQUIRE(door.switches.size() == 1);
        CHECK(door.switchAxes.size() == 1);
        const auto base = door.doorwayCenter - Vec3{0, door.doorwayHalf.y, 0};
        // Clear floor on both sides of a doorway along z.
        CollisionWorld world;
        ProjectileWorld projectiles;
        doors.write_collision(world, &projectiles);
        const auto cross = [&](double side) {
            const Vec3 start = base + (door.doorwayHalf.x < door.doorwayHalf.z ? Vec3{side, 1, 0} : Vec3{0, 1, side});
            return walk_through(world, start, 2.0 * (base + Vec3{0, 1, 0} - start)).hitWall;
        };
        CHECK_FALSE(cross(1.5));
        CHECK_FALSE(cross(-1.5));

        // Source: no damage while fully open, and the lever rests where the last press left it.
        const auto contact = static_cast<std::uint32_t>(&door - doors.doors().data()) + 1;
        CHECK_FALSE(doors.damage(contact, 9999));
        CHECK_FALSE(door.broken());
        CHECK(door.switch_press_amount(door.switchPress.front()) == 0);

        const Vec3 feet = door.switches.front() - Vec3{0, 1.6, 0};
        REQUIRE(doors.use(feet, {}));
        CHECK_FALSE(doors.switch_in_reach(feet));
        doors.update(4.9);
        CHECK(door.phase == DoorPhase::closing);
        CHECK_FALSE(doors.use(feet, {}));
        doors.update(.1);
        CHECK(door.phase == DoorPhase::closed);
        CHECK(door.switch_press_amount(door.switchPress.front()) == 1);
        doors.write_collision(world, &projectiles);
        CHECK(cross(1.5));
        CHECK(cross(-1.5));
        REQUIRE(doors.use(feet, {}));
        doors.update(1);
        CHECK(door.phase == DoorPhase::opening);
        CHECK(doors.reset_round());
        CHECK(door.phase == DoorPhase::open);
        CHECK(door.progress == 1);
        // A client from before these doors must never meet a closed one.
        REQUIRE(doors.set_open(door.id, false, true));
        doors.hold_open(true);
        CHECK(door.phase == DoorPhase::opening);
        CHECK_FALSE(doors.use(feet, {}));
        doors.hold_open(false);
        CHECK(doors.use(feet, {}));
    }
}

TEST_CASE("A switch that needs sight ignores presses through a wall")
{
    auto door = make_rotating();
    door.useDistance = 2;
    door.switchSight = .26;
    door.switches = {{0, 1.6, 8}};
    MapDoors doors;
    doors.add(door);
    ProjectileWorld world;
    CHECK(doors.switch_in_reach({0, 0, 9.5}, &world));
    std::vector<ProjectileTriangle> wall;
    for (const auto& triangle : box_wall({0, 0, 8.7}, 3, .1, 4)) wall.push_back({triangle, ShotSurface::metal});
    world.set_dynamic_triangles(wall);
    CHECK_FALSE(doors.switch_in_reach({0, 0, 9.5}, &world));
    CHECK_FALSE(doors.use({0, 0, 9.5}, {}, &world));
}

TEST_CASE("Doors stop bullets as their own surface class")
{
    for (const auto surface : {ShotSurface::metal, ShotSurface::impenetrable}) {
        auto door = make_rotating();
        door.surface = surface;
        MapDoors doors;
        doors.add(door);
        CollisionWorld world;
        ProjectileWorld projectiles;
        doors.write_collision(world, &projectiles);
        const auto hit = projectiles.crossings({0.5, 1, 5}, {0, 0, -1}, 20);
        REQUIRE_FALSE(hit.empty());
        CHECK(hit.front().surface == surface);
    }
}

TEST_CASE("Map doors and walls stop bullets by their source material")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto rules = WeaponRules::load(root / "data/rulesets/upstream-weapons.json", root / "data/rulesets/upstream.json");
    const auto& weapon = rules.weapon("vandal");
    const auto stub = std::filesystem::temp_directory_path() / "aimval-surface-stub.collision.json";
    std::ofstream(stub) << R"({"prims":[],"sets":{}})";
    // Armored plates stop every bullet. The Ascent window is planks and glass, the other doors are metal.
    for (const auto* map : {"ascent", "juliett", "infinity", "triad", "canyon", "plummet"}) {
        const auto doors = MapDoors::load(root / "data/map-doors.json", map, stub);
        for (const auto& door : doors.doors()) {
            CAPTURE(door.id);
            const auto expected = door.id == "ascent-window" ? ShotSurface::wood
                : door.health.maxHealth > 0 ? ShotSurface::impenetrable : ShotSurface::metal;
            CHECK(door.surface == expected);
            if (door.health.maxHealth == 0) continue;
            MapDoors alone;
            auto closed = door;
            closed.progress = 0;
            closed.phase = DoorPhase::closed;
            alone.add(closed);
            CollisionWorld world;
            ProjectileWorld projectiles;
            alone.write_collision(world, &projectiles);
            const auto shape = alone.doors().front().collision();
            const auto& corner = shape.front()[0];
            Vec3 low{corner.x, corner.y, corner.z}, high = low;
            for (const auto& triangle : shape) for (const auto& v : triangle) {
                low = {std::min<double>(low.x, v.x), std::min<double>(low.y, v.y), std::min<double>(low.z, v.z)};
                high = {std::max<double>(high.x, v.x), std::max<double>(high.y, v.y), std::max<double>(high.z, v.z)};
            }
            const Vec3 center{(low.x + high.x) * .5, (low.y + high.y) * .5, (low.z + high.z) * .5};
            const Vec3 forward = high.x - low.x < high.z - low.z ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
            const auto along = [&](double distance) {
                return Vec3{center.x + forward.x * distance, center.y, center.z + forward.z * distance};
            };
            const HitShape body{HitShapeKind::sphere, HitZone::body, along(3), {1, 0, 0, 0}, .25};
            const std::array targets{ShotTarget{1, std::span{&body, 1}}};
            const auto shot = hitscan(projectiles, rules, weapon, along(-3), forward, targets);
            const auto sides = projectiles.crossings(along(-3), forward, 6);
            REQUIRE_FALSE(sides.empty());
            CHECK(sides.front().entering);
            REQUIRE_FALSE(shot.holes.empty());
            CHECK(shot.holes.front().door == 1);
            REQUIRE(shot.first);
            CHECK(shot.first->actor.has_value() == (expected == ShotSurface::wood));
            const bool broke = alone.damage(std::span{&shot, 1});
            CHECK(broke == (expected == ShotSurface::wood));
        }
    }
    std::filesystem::remove(stub);
}

TEST_CASE("Abyss breakable walls clear the real map from either side")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto map = root / ".upstream/open-aim/base/aim-maps/infinity.collision.json";
    if (!std::filesystem::is_regular_file(map)) {
        MESSAGE("Requires the local Infinity collision and GLB");
        return;
    }
    const auto mapDoors = MapDoors::load(root / "data/map-doors.json", "infinity", map);
    const auto baseWorld = CollisionWorld::load_map(map);
    const auto baseProjectiles = ProjectileWorld::load_map(map);
    const auto rules = WeaponRules::load(root / "data/rulesets/upstream-weapons.json", root / "data/rulesets/upstream.json");
    const auto& weapon = rules.weapon("vandal");
    REQUIRE(mapDoors.doors().size() == 2);
    REQUIRE(mapDoors.keeps_closed_without_breakage());
    for (std::uint32_t index = 0; index < mapDoors.doors().size(); ++index) {
        const auto& wall = mapDoors.doors()[index];
        for (const double side : {-1., 1.}) {
            CAPTURE(wall.id);
            CAPTURE(side);
            auto doors = mapDoors;
            auto world = baseWorld;
            auto projectiles = baseProjectiles;
            doors.write_collision(world, &projectiles);
            const Vec3 normal{0, 0, side};
            const auto start = wall.center - normal * .75;
            const HitShape body{HitShapeKind::sphere, HitZone::body, wall.center + normal * .75,
                                {1, 0, 0, 0}, .20};
            const std::array targets{ShotTarget{1, std::span{&body, 1}}};
            REQUIRE(wall.health.maxHealth == 120.);
            REQUIRE(doors.set_breakage_enabled(false));
            doors.write_collision(world, &projectiles);
            CHECK(doors.damage_state().empty());
            CHECK(walk_through(world, start, normal * .75).hitWall);
            CHECK_FALSE(projectiles.sight_clear(start, body.center));
            CHECK_FALSE(doors.damage(index + 1, wall.health.maxHealth));
            REQUIRE(doors.set_breakage_enabled(true));
            doors.write_collision(world, &projectiles);
            for (int shotNumber = 1; shotNumber <= 3; ++shotNumber) {
                const auto shot = hitscan(projectiles, rules, weapon, start, normal, targets);
                REQUIRE_FALSE(shot.holes.empty());
                CHECK(shot.holes.front().door == index + 1);
                CHECK(shot.holes.front().damage == 40.);
                REQUIRE(shot.first);
                CHECK_FALSE(shot.first->actor.has_value());
                CHECK(doors.damage(std::span{&shot, 1}) == (shotNumber == 3));
            }
            REQUIRE(doors.doors()[index].broken());
            doors.write_collision(world, &projectiles);
            CHECK(projectiles.crossings(start, normal, 1.5).empty());
            const auto shot = hitscan(projectiles, rules, weapon, start, normal, targets);
            REQUIRE(shot.first);
            CHECK(shot.first->actor == 1);
            const auto moved = walk_through(world, start, normal * .75);
            CHECK_FALSE(moved.hitWall);
            CHECK((moved.center.z - wall.center.z) * side > .5);
            REQUIRE(doors.set_breakage_enabled(false));
            doors.write_collision(world, &projectiles);
            CHECK(walk_through(world, start, normal * .75).hitWall);
        }
    }
}

TEST_CASE("Every registry map carries its source map objects and each switch has its door")
{
    // Objects placed in the source level of each map. A map with none still needs its empty row.
    const std::map<std::string, std::set<std::string>> source{
        {"ascent", {"ascent-a", "ascent-b", "ascent-window", "ascent-wall-1", "ascent-wall-2"}},
        {"duality", {"bind-a", "bind-b"}},
        {"jam", {"lotus-a", "lotus-b", "lotus-wall"}},
        {"plummet", {"summit-a", "summit-mid", "summit-b"}},
        {"juliett", {"sunset-b"}},
        {"canyon", {"fracture-a"}},
        {"infinity", {"abyss-wall-1", "abyss-wall-2"}},
        {"triad", {"haven-garage-1", "haven-garage-2", "haven-window"}},
        {"rook", {}}, {"pitt", {}}, {"port", {}}, {"bonsai", {}},
        {"aimrush1", {}}, {"aimrush2", {}}, {"fastreflex", {}}, {"range", {}},
    };
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto read = [](const std::filesystem::path& file) {
        std::ifstream in(file);
        return nlohmann::json::parse(in);
    };
    const auto maps = read(root / "data/maps.json");
    auto registry = maps.at("maps");
    registry.update(maps.at("waitingMaps"));
    const auto definitions = read(root / "data/map-doors.json").at("maps");
    const auto stub = std::filesystem::temp_directory_path() / "aimval-stub.collision.json";
    std::ofstream(stub) << R"({"prims":[],"sets":{}})";
    for (const auto& [map, unused] : registry.items()) {
        CAPTURE(map);
        REQUIRE(source.contains(map));
        std::set<std::string> ids;
        if (definitions.contains(map))
            for (const auto& door : definitions.at(map).at("doors")) ids.insert(door.at("id").get<std::string>());
        CHECK(ids == source.at(map));
        if (ids.empty()) continue;

        // Panels named in the map collision need the downloaded file. Inline ones load anywhere.
        auto collision = root / ".upstream/open-aim/app/site/aim-maps" / (map + ".collision.json");
        const bool local = std::filesystem::is_regular_file(collision);
        if (!local && (map == "duality" || map == "jam")) continue;
        const auto doors = MapDoors::load(root / "data/map-doors.json", map, local ? collision : stub);
        const auto sidecar = root / "private/data/overrides/aim-maps" / (map + ".visual.json");
        std::set<std::string> visuals;
        if (std::filesystem::is_regular_file(sidecar)) {
            const auto rows = read(sidecar);
            for (const auto& row : rows.at("doors")) visuals.insert(row.at("id").get<std::string>());
        }
        for (const auto& door : doors.doors()) {
            CAPTURE(door.id);
            CHECK_FALSE(door.parts.empty());
            if (visuals.empty()) continue;
            CHECK(visuals.contains(door.id));
            for (const auto& press : door.switchPress) CHECK(visuals.contains(press.mesh));
            if (door.shootable) CHECK(visuals.contains(door.shootable->mesh));
            if (!door.switches.empty()) {
                CHECK(visuals.contains(door.id + "-light-ready"));
                CHECK(visuals.contains(door.id + "-light-used"));
            }
        }
        // A switch model, lamp or button that no door drives is an orphan.
        for (const auto& visual : visuals) {
            if (visual.find("-switch") == std::string::npos && visual.find("-light-") == std::string::npos &&
                visual.find("-lever") == std::string::npos) continue;
            CAPTURE(visual);
            CHECK(std::ranges::any_of(doors.doors(), [&](const MapDoor& door) {
                return visual.starts_with(door.id + "-") && (!door.switches.empty() || door.shootable);
            }));
        }
    }
    std::filesystem::remove(stub);

    const std::map<std::string, std::size_t> ropes{
        {"bonsai", 7}, {"port", 5}, {"canyon", 4}, {"infinity", 4}, {"jam", 1}, {"plummet", 1}};
    for (const auto& [map, unused] : registry.items()) {
        CAPTURE(map);
        const auto file = root / "data/overrides/aim-maps" / (map + ".ropes.json");
        const auto count = std::filesystem::is_regular_file(file) ? read(file).at("ropes").size() : 0;
        CHECK(count == (ropes.contains(map) ? ropes.at(map) : 0));
    }
}

TEST_CASE("Damaged doors tell every client how much life they have left")
{
    MapDoor door;
    door.id = "plate";
    door.health.maxHealth = 400;
    door.health.reset();
    MapDoors server, replica;
    server.add(door);
    replica.add(door);
    CHECK(server.doors().front().health.life() == 1);

    CHECK_FALSE(server.damage(1, 1));
    CHECK(server.doors().front().health.life() < 1);
    CHECK_FALSE(server.damage(1, 199));
    CHECK_FALSE(replica.apply_damage_state(server.damage_state()));
    CHECK(replica.doors().front().health.life() == doctest::Approx(.5));
    CHECK_FALSE(server.damage(1, 199.99));
    CHECK_FALSE(replica.apply_damage_state(server.damage_state()));
    CHECK_FALSE(replica.doors().front().broken());
    CHECK(server.damage(1, 1));
    CHECK(replica.apply_damage_state(server.damage_state()));
    CHECK(replica.doors().front().broken());
}
