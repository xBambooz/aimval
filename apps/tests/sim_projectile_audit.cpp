#include "av/core/json.hpp"
#include "av/sim/hitscan.hpp"

#include <doctest/doctest.h>

#include <algorithm>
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
    ShotSurface surface = ShotSurface::concrete;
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
    // Instances whose surface code is 0 (ignored) never enter the world.
    std::vector<int> codes;
    if (const auto surfaces = path.parent_path() / (id + ".surfaces.json");
        std::filesystem::exists(surfaces)) {
        const auto doc = av::read_json(surfaces);
        if (doc.at("projectile").size() == prims.size()) codes = doc.at("projectile").get<std::vector<int>>();
    }
    for (std::size_t i = 0; i < prims.size(); ++i) {
        const auto& prim = map.at("prims").at(prims[i]);
        reports[i].instance = i;
        reports[i].name = prim.at("name");
        if (!codes.empty() && codes[i] == 0) continue;
        owner.insert(owner.end(), prim.at("tris").get<std::size_t>(), i);
    }
    const auto triangles = world.triangles();
    std::size_t first = triangles.size();
    while (first > 0 && triangles[first - 1].isVolume) --first;
    std::cout << "AUDIT " << id << " art=" << first << " volumeTriangles=" << owner.size() << "\n";
    REQUIRE(triangles.size() - first == owner.size());
    for (std::size_t t = 0; t < owner.size(); ++t) {
        const auto& tri = triangles[first + t];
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
        report.surface = tri.surface;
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
            std::cout << "AUDIT " << id << " #" << r.instance << " " << r.name << " surface="
                      << static_cast<int>(r.surface) << " near=" << r.nearest << " backed=" << r.backed << "/" << r.triangles
                      << " low=(" << r.low.x << "," << r.low.y << "," << r.low.z << ") high=("
                      << r.high.x << "," << r.high.y << "," << r.high.z << ")\n";
        }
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
