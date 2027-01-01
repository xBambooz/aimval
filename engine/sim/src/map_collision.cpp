#include "av/sim/collision.hpp"
#include "av/sim/step_surface_map.hpp"
#include "av/sim/studio.hpp"
#include "av/core/json.hpp"
#include "collision_math.hpp"
#include "terrain_load.hpp"

#include <stdexcept>
#include <string>
#include <utility>

namespace av::sim {

namespace {

using nlohmann::json;

// port: app/site/next/js/BiMsX6Xn.js (beautified 42145-42193) @f74986c
std::vector<Triangle> expand_primitive(const json& primitive, const double* m)
{
    const auto pos = primitive.at("pos").get<std::vector<double>>();
    const auto idx = primitive.at("idx").get<std::vector<std::size_t>>();
    if (pos.size() % 3 != 0 || idx.size() % 3 != 0
        || idx.size() / 3 != primitive.at("tris").get<std::size_t>()) {
        throw std::runtime_error("Invalid collision primitive");
    }
    const double determinant = m[0] * (m[5] * m[10] - m[6] * m[9])
        - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    const std::array<std::size_t, 3> winding{0, determinant > 0 ? 2u : 1u,
                                              determinant > 0 ? 1u : 2u};
    std::vector<Triangle> triangles;
    triangles.reserve(idx.size() / 3);
    for (std::size_t i = 0; i < idx.size(); i += 3) {
        Triangle triangle{};
        for (std::size_t v = 0; v < 3; ++v) {
            const auto index = idx[i + winding[v]];
            if (index >= pos.size() / 3) {
                throw std::runtime_error("Collision vertex index out of range");
            }
            const auto* p = pos.data() + 3 * index;
            for (int axis = 0; axis < 3; ++axis) {
                const auto* row = m + 4 * axis;
                triangle[v][axis] = static_cast<float>(
                    row[0] * p[0] + row[1] * p[1] + row[2] * p[2] + row[3]);
            }
            if (!collision_math::finite(Vec3(triangle[v]))) {
                throw std::runtime_error("Nonfinite transformed collision vertex");
            }
        }
        triangles.push_back(triangle);
    }
    return triangles;
}

bool primitive_name_contains(const json& primitive, std::string_view filter)
{
    const auto name = primitive.value("name", std::string{});
    return !std::ranges::search(name, filter, {}, [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    }).empty();
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 42145-42215) @f74986c
void expand_set(const json& doc, const json& set, const std::string& name, auto&& consume,
                std::string_view name_filter = {})
{
    const auto prim = set.at("prim").get<std::vector<std::size_t>>();
    const auto matrices = set.at("m").get<std::vector<double>>();
    if (prim.size() != set.at("count").get<std::size_t>()
        || matrices.size() % 12 != 0 || matrices.size() / 12 != prim.size()) {
        throw std::runtime_error("Invalid collision set " + name);
    }
    std::size_t count = 0;
    for (std::size_t i = 0; i < prim.size(); ++i) {
        const auto& primitive = doc.at("prims").at(prim[i]);
        if (!name_filter.empty() && !primitive_name_contains(primitive, name_filter)) {
            count += primitive.at("tris").get<std::size_t>();
            continue;
        }
        auto triangles = expand_primitive(primitive, matrices.data() + i * 12);
        count += triangles.size();
        consume(std::move(triangles), primitive);
    }
    if (count != set.at("tris").get<std::size_t>()) {
        throw std::runtime_error("Collision triangle count mismatch in set " + name);
    }
}

void expand_set(const json& doc, const std::string& name, auto&& consume,
                std::string_view name_filter = {})
{
    expand_set(doc, doc.at("sets").at(name), name, consume, name_filter);
}

}

// Port: app/studio/map-data.js:81-111, 513-516 @91eb5be.
StudioLevels CollisionWorld::load_studio_levels(const std::filesystem::path& file)
{
    const auto doc = read_json(file);
    if (doc.at("space") != "studio-m") {
        throw std::runtime_error("Unsupported map collision space in " + file.string());
    }
    std::vector<Triangle> walls, solids, volumes, nav;
    const auto append = [](auto& dest, const auto& tris) {
        dest.insert(dest.end(), tris.begin(), tris.end());
    };
    const auto& sets = doc.at("sets");
    if (sets.contains("gameplay")) {
        expand_set(doc, "gameplay", [&](const auto& tris, const auto&) { append(nav, tris); },
                   "navmesh");
    }
    const auto addSolid = [&](const auto& tris, const json& primitive) {
        append(!nav.empty() && primitive_name_contains(primitive, "volume") ? volumes : solids, tris);
    };
    for (const auto& set : doc.value("walkSets", std::vector<std::string>{"pawn"})) {
        if (sets.contains(set)) {
            expand_set(doc, set, [&](const auto& tris, const json& primitive) {
                append(walls, tris);
                addSolid(tris, primitive);
            });
        }
    }
    if (sets.contains("greybox")) {
        expand_set(doc, "greybox", addSolid);
    }
    return studio_levels(std::move(walls), std::move(solids), std::move(volumes), std::move(nav));
}

CollisionWorld CollisionWorld::load(const std::filesystem::path& file,
                                    std::span<const Triangle> blocks,
                                    const std::filesystem::path& ropeOverride)
{
    return load(file, blocks, false, true, ropeOverride);
}

CollisionWorld CollisionWorld::load_map(const std::filesystem::path& file,
                                        std::span<const Triangle> blocks, bool decorFilter,
                                        const std::filesystem::path& ropeOverride)
{
    return load(file, blocks, true, decorFilter, ropeOverride);
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 42340-42370) @f74986c
CollisionWorld CollisionWorld::load(const std::filesystem::path& file,
                                    std::span<const Triangle> blocks, bool withArt,
                                    bool decorFilter, const std::filesystem::path& ropeOverride)
{
    const auto doc = read_json(file);
    if (doc.at("space") != "studio-m") {
        throw std::runtime_error("Unsupported map collision space in " + file.string());
    }
    std::optional<TerrainArt> art;
    if (withArt) {
        art = load_terrain_art(file, doc, decorFilter, ropeOverride);
    }
    return load(file, doc, blocks, art ? &*art : nullptr, ropeOverride);
}

CollisionWorld CollisionWorld::load(const std::filesystem::path& file, const json& doc,
                                    std::span<const Triangle> blocks, const TerrainArt* art,
                                    const std::filesystem::path& ropeOverride)
{
    if (doc.at("space") != "studio-m") {
        throw std::runtime_error("Unsupported map collision space in " + file.string());
    }
    CollisionWorld world(blocks);
    std::vector<Triangle> terrain;
    std::vector<std::uint8_t> unwalkable;
    const auto pawn = !art || art->decorFilter ? unwalkable_pawn(doc) : std::vector<std::uint8_t>{};
    std::size_t instance = 0;
    for (const auto& set : doc.value("walkSets", std::vector<std::string>{"pawn"})) {
        expand_set(doc, set, [&](std::vector<Triangle> triangles, [[maybe_unused]] const auto& primitive) {
            if (instance < pawn.size()) {
                unwalkable.insert(unwalkable.end(), triangles.size(), pawn[instance++]);
            }
            terrain.insert(terrain.end(), triangles.begin(), triangles.end());
        });
    }
    expand_set(doc, missing_volumes(doc, "pawn"), "added pawn", [&](const auto& triangles, const auto&) {
        terrain.insert(terrain.end(), triangles.begin(), triangles.end());
        if (!pawn.empty()) unwalkable.insert(unwalkable.end(), triangles.size(), 0);
    });
    if (art) {
        const double clearance = std::max(0.2, doc.value("slopeClearanceUp", 0.35));
        const double margin = std::max(0.0, doc.value("slopeEdgeMargin", 0.1));
        auto solid = filter_terrain_art(terrain, art->triangles, art->surfaces,
                                        clearance, margin, art->ignorePawn);
        if (!art->slick.empty()) {
            // Filtering splits triangles. Filter each group against the same pawn base.
            auto slick = filter_terrain_art(terrain, art->slick, art->slickSurfaces, clearance, margin);
            unwalkable.resize(solid.size());
            solid.insert(solid.end(), slick.begin() + static_cast<std::ptrdiff_t>(terrain.size()), slick.end());
            unwalkable.resize(solid.size(), 1);
        }
        terrain = std::move(solid);
    }
    auto ropePath = file;
    constexpr std::string_view suffix = ".collision.json";
    const auto name = file.filename().string();
    if (!ropeOverride.empty()) {
        // Explicit content-layer input has precedence over collision-relative fallback.
        if (!std::filesystem::is_regular_file(ropeOverride))
            throw std::runtime_error("Missing configured map rope sidecar: " + ropeOverride.string());
        ropePath = ropeOverride;
    } else if (name.ends_with(suffix)) {
        ropePath = file.parent_path()
            / (name.substr(0, name.size() - suffix.size()) + ".ropes.json");
        // Collision and rope sidecars can come from different content layers.
        if (file.parent_path().filename() == "aim-maps") {
            for (auto dir = file.parent_path(); !dir.empty(); dir = dir.parent_path()) {
                const auto overridePath = dir / "data/overrides/aim-maps" / ropePath.filename();
                if (std::filesystem::is_regular_file(overridePath)) {
                    ropePath = overridePath;
                    break;
                }
                if (dir == dir.root_path()) break;
            }
        }
    }
    if (std::filesystem::exists(ropePath)) {
        const auto ropeDoc = read_json(ropePath);
        if (ropeDoc.contains("ropes") && ropeDoc["ropes"].is_array()) {
            for (const auto& entry : ropeDoc["ropes"]) {
                if (!entry.contains("points") || !entry["points"].is_array()) {
                    continue;
                }
                MapRope rope;
                rope.automatic = entry.value("auto", false);
                for (const auto& pt : entry["points"]) {
                    if (pt.is_array() && pt.size() >= 3) {
                        rope.points.push_back(
                            {pt[0].get<double>(), pt[1].get<double>(), pt[2].get<double>()});
                    }
                }
                if (entry.contains("label") && entry["label"].is_string()) {
                    rope.label = entry["label"].get<std::string>();
                }
                if (entry.contains("interactionPoints") && entry["interactionPoints"].is_array()) {
                    for (const auto& pt : entry["interactionPoints"]) {
                        if (pt.is_array() && pt.size() >= 3) {
                            rope.usePath.push_back(
                                {pt[0].get<double>(), pt[1].get<double>(), pt[2].get<double>()});
                        }
                    }
                }
                if (entry.contains("tuning") && entry["tuning"].is_object()) {
                    const auto& tuning = entry["tuning"];
                    rope.runSpeed = tuning.value("runSpeed", rope.runSpeed);
                    rope.walkSpeed = tuning.value("walkSpeed", rope.walkSpeed);
                    rope.accel = tuning.value("accelerationForce", rope.accel);
                    rope.braking = tuning.value("brakingForce", rope.braking);
                    rope.lateral = tuning.value("lateralForce", rope.lateral);
                    rope.useDistance = tuning.value("useDistance", rope.useDistance);
                    rope.minAttachSeconds = tuning.value("minimumAttachTime", rope.minAttachSeconds);
                    rope.minDetachSeconds = tuning.value("minimumDetachTime", rope.minDetachSeconds);
                    rope.detachAnywhere = tuning.value("allowDetachAnywhere", rope.detachAnywhere);
                }
                if (const auto bend = entry.find("bend"); bend != entry.end()) {
                    const auto offset = bend->at("offset").get<std::array<double, 3>>();
                    MapRope::Bend visual{
                        .mesh = bend->at("mesh").get<std::string>(),
                        .distance = bend->at("distance").get<double>(),
                        .startTime = bend->at("startTime").get<double>(),
                        .offset = {offset[0], offset[1], offset[2]},
                    };
                    if (visual.mesh.empty() || visual.mesh.find(':') != std::string::npos ||
                        !std::isfinite(visual.distance) || visual.distance <= 0 ||
                        !std::isfinite(visual.startTime) || visual.startTime < 0 ||
                        !std::ranges::all_of(offset, [](double value) { return std::isfinite(value); })) {
                        throw std::runtime_error("Invalid bend for rope " + rope.label);
                    }
                    rope.bend = std::move(visual);
                }
                if (entry.contains("attachVolume") && entry["attachVolume"].is_object()) {
                    const auto& volume = entry["attachVolume"];
                    auto& target = rope.attachVolume;
                    if (volume.contains("center") && volume["center"].is_array()) {
                        const auto& c = volume["center"];
                        if (c.size() >= 3) target.center = {c[0].get<double>(), c[1].get<double>(),
                                                            c[2].get<double>()};
                    }
                    if (volume.contains("half") && volume["half"].is_array()) {
                        const auto& h = volume["half"];
                        if (h.size() >= 3) target.half = {h[0].get<double>(), h[1].get<double>(),
                                                          h[2].get<double>()};
                    }
                    if (volume.contains("axes") && volume["axes"].is_array()) {
                        const auto& axes = volume["axes"];
                        if (axes.size() >= 3) {
                            for (std::size_t axis = 0; axis < 3; ++axis) {
                                const auto& row = axes[axis];
                                if (row.is_array() && row.size() >= 3) {
                                    target.axes[axis] = {row[0].get<double>(), row[1].get<double>(),
                                                         row[2].get<double>()};
                                }
                            }
                        }
                    }
                    target.valid = true;
                }
                if (rope.points.size() >= 2) {
                    world.ropes_.push_back(std::move(rope));
                }
            }
        }
    }
    world.terrain_ = std::make_shared<const Tree>(std::move(terrain));
    world.set_terrain_unwalkable(unwalkable);
    if (art && art->stepSurfaces.size() == art->triangles.size()) {
        auto surfaces = std::make_shared<StepSurfaceMap>(art->triangles, art->stepSurfaces);
        if (!surfaces->empty()) world.stepSurfaces_ = std::move(surfaces);
    }

    // Most exported maps carry a "kill" set without listing it in killSets.
    std::vector<std::string> killSets;
    if (doc.contains("killSets")) killSets = doc.at("killSets").get<std::vector<std::string>>();
    else if (doc.at("sets").contains("kill")) killSets.emplace_back("kill");
    for (const auto& set : killSets) {
        expand_set(doc, set, [&](std::vector<Triangle> triangles, const auto&) {
            if (triangles.empty()) {
                return;
            }
            Bounds bounds{triangles.front()[0], triangles.front()[0]};
            for (const auto& tri : triangles) {
                for (const auto& point : tri) {
                    for (int axis = 0; axis < 3; ++axis) {
                        bounds.min[axis] = std::min(bounds.min[axis], point[axis]);
                        bounds.max[axis] = std::max(bounds.max[axis], point[axis]);
                    }
                }
            }
            world.killVolumes_.push_back({bounds, std::move(triangles)});
        });
    }
    return world;
}

StepSurface CollisionWorld::step_surface(Vec3 feet) const
{
    return stepSurfaces_ ? stepSurfaces_->at(feet) : unknown_step_surface;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 42223-42269) @f74986c
bool CollisionWorld::in_kill_volume(Vec3 feet) const
{
    constexpr Vec3 ray{0.2873, 0.9219, 0.2601};
    for (const auto& volume : killVolumes_) {
        const auto& [min, max] = volume.bounds;
        if (feet.x < min.x || feet.y < min.y || feet.z < min.z
            || feet.x > max.x || feet.y > max.y || feet.z > max.z) {
            continue;
        }
        bool inside = false;
        for (const auto& triangle : volume.triangles) {
            if (collision_math::ray_triangle(feet, ray, triangle, 1e-12) > 0) {
                inside = !inside;
            }
        }
        if (inside) {
            return true;
        }
    }
    return false;
}

}
