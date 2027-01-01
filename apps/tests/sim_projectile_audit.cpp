#include "av/core/json.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/throws.hpp"
#include "drill_runtime.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace av::sim;

const auto mapsDir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / ".upstream/open-aim/app/site/aim-maps";

struct VolumeReport {
    std::size_t instance = 0;
    std::string name;
    Vec3 low{1e9, 1e9, 1e9}, high{-1e9, -1e9, -1e9};
    std::size_t triangles = 0;
    std::size_t backed = 0;
    double nearest = 99; // Smallest tested reach (m) at which art was found, 99 when none within 2 m.
};

// A volume triangle is backed when visible map art lies within `reach` of its centroid along
// the triangle normal or an axis. A volume with no backed triangle floats in open air.
std::vector<VolumeReport> audit_volumes(const std::string& id, double reach)
{
    const auto path = mapsDir / (id + ".collision.json");
    const auto world = ProjectileWorld::load_map(path);
    const auto map = av::read_json(path);
    const auto& set = map.at("sets").at("projectile");
    const auto prims = set.at("prim").get<std::vector<std::size_t>>();
    std::vector<VolumeReport> reports(prims.size());
    std::vector<std::size_t> owner;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        const auto& prim = map.at("prims").at(prims[i]);
        reports[i].instance = i;
        reports[i].name = prim.at("name");
        if (reports[i].name.starts_with("SuperGrid_")) continue; // spawn barriers
        owner.insert(owner.end(), prim.at("tris").get<std::size_t>(), i);
    }
    const auto triangles = world.ability_volumes();
    std::cout << "AUDIT " << id << " art=" << world.triangles().size() << " volumeTriangles=" << owner.size() << "\n";
    REQUIRE(triangles.size() == owner.size());
    for (std::size_t t = 0; t < owner.size(); ++t) {
        const auto& tri = triangles[t];
        auto& report = reports[owner[t]];
        const Vec3 a{tri.vertices[0]}, b{tri.vertices[1]}, c{tri.vertices[2]};
        const Vec3 centroid = (a + b + c) / 3.0;
        const Vec3 normal = glm::normalize(glm::cross(b - a, c - a));
        for (const auto& vertex : tri.vertices) {
            for (int axis = 0; axis < 3; ++axis) {
                report.low[axis] = std::min(report.low[axis], static_cast<double>(vertex[axis]));
                report.high[axis] = std::max(report.high[axis], static_cast<double>(vertex[axis]));
            }
        }
        ++report.triangles;
        bool backed = false;
        for (const Vec3 direction : {normal, -normal, Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0},
                                     Vec3{0, -1, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
            if (world.raycast_solid(centroid, direction, reach)) {
                backed = true;
                break;
            }
        }
        report.backed += backed ? 1 : 0;
        if (!backed) {
            for (const double wider : {0.25, 0.5, 1.0, 2.0}) {
                bool near = false;
                for (const Vec3 direction : {normal, -normal, Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0},
                                             Vec3{0, -1, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
                    near = near || world.raycast_solid(centroid, direction, wider);
                }
                if (near) {
                    report.nearest = std::min(report.nearest, wider);
                    break;
                }
            }
        }
    }
    return reports;
}

}

// Run with AIMVAL_AUDIT_VOLUMES=rook,jam,triad (map ids). Prints each projectile volume instance
// with no visible art nearby. Skipped when the variable is unset.
TEST_CASE("projectile volume audit lists invisible volumes")
{
    const char* ids = std::getenv("AIMVAL_AUDIT_VOLUMES");
    if (!ids) return;
    std::string list = ids;
    for (std::size_t at = 0; at < list.size();) {
        const auto end = std::min(list.find(',', at), list.size());
        const auto id = list.substr(at, end - at);
        at = end + 1;
        if (!std::filesystem::exists(mapsDir / (id + ".collision.json"))) continue;
        const auto reports = audit_volumes(id, 0.1);
        std::size_t floating = 0, partly = 0;
        for (const auto& r : reports) {
            if (r.backed == 0) ++floating;
            else if (r.backed * 2 < r.triangles) ++partly;
        }
        std::cout << "AUDIT " << id << " volumes=" << reports.size() << " floating=" << floating
                  << " partly=" << partly << "\n";
        for (const auto& r : reports) {
            if (r.backed * 2 >= r.triangles) continue;
            std::cout << "AUDIT " << id << " #" << r.instance << " " << r.name << " near=" << r.nearest << " backed=" << r.backed << "/" << r.triangles
                      << " low=(" << r.low.x << "," << r.low.y << "," << r.low.z << ") high=("
                      << r.high.x << "," << r.high.y << "," << r.high.z << ")\n";
        }
    }
}

TEST_CASE("Ability volumes stop ability projectiles and never bullets, sight or blasts")
{
    for (const std::string id : {"ascent", "canyon"}) {
        const auto path = mapsDir / (id + ".collision.json");
        if (!std::filesystem::exists(path) || !std::filesystem::exists(mapsDir / (id + ".glb"))) continue;
        CAPTURE(id);
        const auto world = ProjectileWorld::load_map(path);
        CHECK(std::ranges::none_of(world.triangles(), &ProjectileTriangle::isVolume));
        std::size_t open = 0;
        for (const auto& tri : world.ability_volumes()) {
            const Vec3 a{tri.vertices[0]}, b{tri.vertices[1]}, c{tri.vertices[2]};
            const Vec3 cross = glm::cross(b - a, c - a);
            if (glm::length(cross) < 1e-6) continue;
            const Vec3 normal = glm::normalize(cross);
            const Vec3 from = (a + b + c) / 3.0 + normal * 0.05;
            const auto ability = world.raycast_ability(from, -normal, 0.1);
            REQUIRE(ability);
            CHECK(ability->distance < 0.0501);
            // Where no art stands at the face, everything but the ability passes.
            if (world.raycast_solid(from, -normal, 0.1)) continue;
            ++open;
            CHECK(world.crossings(from, -normal, 0.1).empty());
            CHECK(world.sight_clear(from, from - normal * 0.1, 0));
            CHECK_FALSE(world.opaque_crossing(from, -normal, 0.1));
        }
        MESSAGE(id << " open volume triangles: " << open << " of " << world.ability_volumes().size());
        CHECK(open > 100);
    }
}

TEST_CASE("Corrode spawn barrier planes do not block or wall bang bullets")
{
    const auto path = mapsDir / "rook.collision.json";
    if (!std::filesystem::exists(path) || !std::filesystem::exists(mapsDir / "rook.glb")) return;
    const auto world = ProjectileWorld::load_map(path);
    // Instance 94 was a 0.15 m thick, 85 m tall plane at x 0.63 to 0.78, z -133.7 to -21.3 with no
    // art within 2 m. A bullet crossing it at z -80 now finds nothing.
    CHECK(world.crossings({-1.5, 20.0, -80.0}, {1, 0, 0}, 4.0).empty());
    // The same for instance 89 (x 11.70 to 11.85, z 32.1 to 144.7).
    CHECK(world.crossings({10.0, 20.0, 90.0}, {1, 0, 0}, 4.0).empty());
    // A real wall still blocks: instance 12 stays, and art at the map edge is untouched.
    CHECK(world.triangle_count() > 2000000);
}

TEST_CASE("Opaque crossing matches the crossing list for glass, volumes and walls")
{
    const auto wall = [](double z, ShotSurface surface, bool volume = false) {
        return ProjectileTriangle{{{{-5, -5, z}, {5, -5, z}, {0, 5, z}}}, surface, volume};
    };
    const std::array faces{wall(2, ShotSurface::glass), wall(4, ShotSurface::free, true),
                           wall(6, ShotSurface::ignored), wall(8, ShotSurface::wood)};
    const ProjectileWorld world(faces);
    for (const double limit : {1.0, 3.0, 7.0, 9.0, 20.0}) {
        const auto list = world.crossings({0, 0, 0}, {0, 0, 1}, limit);
        const bool opaque = std::ranges::any_of(list, [](const SurfaceCrossing& hit) {
            return hit.surface > ShotSurface::glass;
        });
        CHECK(world.opaque_crossing({0, 0, 0}, {0, 0, 1}, limit) == opaque);
        CHECK(opaque == (limit > 8));
        // Any remembered triangle, even glass or one from another map, gives the same answer.
        for (const std::uint32_t remembered : {0u, 2u, 3u, 99u}) {
            auto blocker = remembered;
            CHECK(world.opaque_crossing({0, 0, 0}, {0, 0, 1}, limit, &blocker) == opaque);
            if (!opaque) CHECK(blocker == remembered);
        }
    }
    CHECK_FALSE(world.opaque_crossing({0, 0, 0}, {0, 0, -1}, 20));
}

TEST_CASE("Drill shooters recheck glass cover when the player or a door moves")
{
    using namespace av::sim::drill_detail;
    const auto wall = [](float z, ShotSurface surface) {
        return ProjectileTriangle{{{{-1, -1, z}, {1, -1, z}, {0, 1, z}}}, surface};
    };
    const std::array faces{wall(1, ShotSurface::free), wall(2, ShotSurface::ignored),
                           wall(4, ShotSurface::glass)};
    ProjectileWorld world(faces);
    const CollisionWorld collision;
    const auto rules = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto weapons = WeaponRules::load(rules / "upstream-weapons.json", rules / "upstream.json");
    Settings settings{};
    settings.minTargetDistance = 0.05;
    Frame frame{0, 0, {}, settings, collision, world, world, weapons, {}, false, {}};
    SceneActor actor;
    Bot bot;
    bot.actor = &actor;
    ShooterBehavior shooter;
    shooter.maxRangeM = 60;
    shooter.reaction = {1, 1};
    const auto sees = [&](double z) {
        ++frame.tick;
        frame.eye = {0, 0, z};
        update_shooter(bot, shooter, frame);
        return bot.seenTick == frame.tick;
    };
    CHECK_FALSE(sees(6));
    CHECK_FALSE(sees(5));
    CHECK(sees(4.05));
    const std::array door{wall(3, ShotSurface::glass)};
    world.set_dynamic_triangles(door);
    CHECK_FALSE(sees(4));
    world.set_dynamic_triangles({});
    CHECK(sees(4));
}

TEST_CASE("ability throws bounce with the remaining flight time")
{
    av::sim::ThrowFlight flight{{0, 1, 0}, {2, -2, 0}, 0, 0.5, 0.25};
    const av::sim::ThrowRay floor = [](av::sim::Vec3 from, av::sim::Vec3 direction, double limit)
        -> std::optional<av::sim::ThrowHit> {
        if (direction.y >= 0) return {};
        const double distance = -from.y / direction.y;
        if (distance > limit) return {};
        return av::sim::ThrowHit{distance, {0, 1, 0}, {}};
    };
    int contacts = 0;
    CHECK(av::sim::step_throw(flight, 1, floor, [&](const av::sim::ThrowHit&, av::sim::Vec3 point, double elapsed) {
        ++contacts;
        CHECK(point.y == doctest::Approx(0));
        CHECK(elapsed == doctest::Approx(0.5).epsilon(0.001));
        return true;
    }));
    CHECK(contacts == 1);
    CHECK(flight.velocity.x == doctest::Approx(1.5));
    CHECK(flight.velocity.y == doctest::Approx(1));
    CHECK(flight.position.x == doctest::Approx(1.75).epsilon(0.002));
    CHECK(flight.position.y == doctest::Approx(0.5).epsilon(0.002));
    flight.position.y = 1;
    flight.velocity.y = -2;
    CHECK_FALSE(av::sim::step_throw(flight, 1, floor, [](const auto&, auto) { return false; }));
    CHECK(flight.position.y == doctest::Approx(0).epsilon(0.002));
}

TEST_CASE("incendiary preview settles after bouncing on the projectile world")
{
    const ProjectileTriangle floor{
        Triangle{{{-100, 0, 100}, {100, 0, 100}, {0, 0, -500}}},
        ShotSurface::concrete};
    const ProjectileWorld world(std::span{&floor, 1});
    const auto path = incendiary_path({0, 1.74, 0}, {}, world);
    REQUIRE(path.landing);
    REQUIRE_FALSE(path.bounces.empty());
    REQUIRE(path.times.size() == path.points.size());
    CHECK(path.times.front() == 0);
    CHECK(std::ranges::is_sorted(path.times));
    CHECK(path.times.back() == path.seconds);
    const auto firstBounce = std::ranges::find(path.points, path.bounces.front());
    REQUIRE(firstBounce != path.points.end());
    const double bounceTime = path.times[static_cast<std::size_t>(firstBounce - path.points.begin())];
    // A fractional tick distinguishes the contact timestamp from the normal 128 Hz samples.
    CHECK(std::abs(bounceTime / tick_seconds - std::round(bounceTime / tick_seconds)) > 1e-6);
    CHECK(path.points.front().y == doctest::Approx(1.82));
    CHECK(path.points.back().z == doctest::Approx(path.landing->z));
    CHECK(path.landing->y == doctest::Approx(0));
    CHECK(path.landing->z < path.bounces.front().z);
    CHECK(path.seconds < 10);

    const auto empty = incendiary_path({0, 1.74, 0}, {}, ProjectileWorld{});
    CHECK_FALSE(empty.landing);
    CHECK(empty.bounces.empty());
    REQUIRE(empty.times.size() == empty.points.size());
    CHECK(empty.times.back() == empty.seconds);
    CHECK(empty.seconds <= 10);
}
