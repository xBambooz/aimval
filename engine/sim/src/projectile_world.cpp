#include "av/sim/hitscan.hpp"
#include "av/core/json.hpp"
#include "collision_math.hpp"
#include "parallel_build.hpp"
#include "terrain_load.hpp"

#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace av::sim {
namespace {

using collision_math::cross;
using collision_math::dot;
using nlohmann::json;

Vec3 reciprocal_direction(Vec3 direction)
{
    return {direction.x == 0 ? 0.0 : 1 / direction.x,
            direction.y == 0 ? 0.0 : 1 / direction.y,
            direction.z == 0 ? 0.0 : 1 / direction.z};
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3897-3970) @f74986c
bool intersects_bounds(Vec3 origin, Vec3 direction, Vec3 reciprocal, Vec3 low, Vec3 high,
                       double limit)
{
    double enter = 0;
    double exit = limit;
    for (int axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return false;
            }
            continue;
        }
        const double a = (low[axis] - origin[axis]) * reciprocal[axis];
        const double b = (high[axis] - origin[axis]) * reciprocal[axis];
        enter = std::max(enter, std::min(a, b));
        exit = std::min(exit, std::max(a, b));
        if (exit < enter) {
            return false;
        }
    }
    return enter < limit;
}

double bounds_entry(Vec3 origin, Vec3 direction, Vec3 reciprocal, Vec3 low, Vec3 high,
                    double limit)
{
    double enter = 0;
    double exit = limit;
    for (int axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return std::numeric_limits<double>::infinity();
            }
            continue;
        }
        const double a = (low[axis] - origin[axis]) * reciprocal[axis];
        const double b = (high[axis] - origin[axis]) * reciprocal[axis];
        enter = std::max(enter, std::min(a, b));
        exit = std::min(exit, std::max(a, b));
        if (exit < enter) {
            return std::numeric_limits<double>::infinity();
        }
    }
    // Keep boundary ties so a 1-ULP difference between slab entry and triangle distance cannot prune a closer hit.
    return std::isfinite(enter) && enter <= limit ? enter : std::numeric_limits<double>::infinity();
}

std::optional<double> intersect_triangle_distance(Vec3 origin, Vec3 direction, double limit,
                                                  const ProjectileTriangle& face)
{
    const Vec3 a = face.vertices[0];
    const Vec3 ab = Vec3(face.vertices[1]) - a;
    const Vec3 ac = Vec3(face.vertices[2]) - a;
    const Vec3 crossDirection = cross(direction, ac);
    const double determinant = dot(ab, crossDirection);
    if (std::abs(determinant) < 1e-12) {
        return {};
    }
    const double inverse = 1 / determinant;
    const Vec3 relative = origin - a;
    const double u = dot(relative, crossDirection) * inverse;
    if (u < 0 || u > 1) {
        return {};
    }
    const Vec3 crossRelative = cross(relative, ab);
    const double v = dot(direction, crossRelative) * inverse;
    if (v < 0 || u + v > 1) {
        return {};
    }
    const double distance = dot(ac, crossRelative) * inverse;
    if (distance <= 1e-7 || distance >= limit) {
        return {};
    }
    return distance;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3931-3960) @f74986c
std::optional<SurfaceCrossing> intersect_triangle(Vec3 origin, Vec3 direction, double limit,
                                                 const ProjectileTriangle& face,
                                                 std::uint32_t index)
{
    const Vec3 a = face.vertices[0];
    const Vec3 ab = Vec3(face.vertices[1]) - a;
    const Vec3 ac = Vec3(face.vertices[2]) - a;
    const Vec3 crossDirection = cross(direction, ac);
    const double determinant = dot(ab, crossDirection);
    if (std::abs(determinant) < 1e-12) {
        return {};
    }
    const double inverse = 1 / determinant;
    const Vec3 relative = origin - a;
    const double u = dot(relative, crossDirection) * inverse;
    const Vec3 crossRelative = cross(relative, ab);
    const double v = dot(direction, crossRelative) * inverse;
    const double distance = dot(ac, crossRelative) * inverse;
    if (u < 0 || u > 1 || v < 0 || u + v > 1 || distance <= 1e-7 || distance >= limit) {
        return {};
    }
    const Vec3 normal = cross(ab, ac);
    return SurfaceCrossing{distance, face.surface, determinant > 0, index,
                           normal / std::sqrt(collision_math::square_length(normal)), face.object, face.door};
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 42145-42215, 7210-7235) @f74986c
void append_collision_set(std::vector<ProjectileTriangle>& output, const json& map,
                          const json& set, bool isVolume)
{
    const auto indices = set.at("prim").get<std::vector<std::size_t>>();
    const auto matrices = set.at("m").get<std::vector<double>>();
    if (indices.size() != set.at("count").get<std::size_t>() || matrices.size() % 12 != 0
        || matrices.size() / 12 != indices.size()) {
        throw std::runtime_error("Invalid projectile collision set");
    }
    const auto begin = output.size();
    std::size_t dropped = 0;
    for (std::size_t instance = 0; instance < indices.size(); ++instance) {
        const auto& primitive = map.at("prims").at(indices[instance]);
        // Level design grid blocks (SuperGrid_*) in the projectile set are the spawn barrier
        // planes: Corrode has 16 of them, 85 m tall, with no art behind them. The barriers only
        // stop movement while up, so they must never block or wall bang a bullet.
        if (isVolume && primitive.at("name").get<std::string>().starts_with("SuperGrid_")) {
            dropped += primitive.at("tris").get<std::size_t>();
            continue;
        }
        const auto vertices = primitive.at("pos").get<std::vector<double>>();
        const auto triangles = primitive.at("idx").get<std::vector<std::size_t>>();
        if (vertices.size() % 3 != 0 || triangles.size() % 3 != 0
            || triangles.size() / 3 != primitive.at("tris").get<std::size_t>()) {
            throw std::runtime_error("Invalid projectile collision primitive");
        }
        const auto* m = matrices.data() + instance * 12;
        const auto object = static_cast<std::uint32_t>(output.size() + 1);
        const double det = m[0] * (m[5] * m[10] - m[6] * m[9])
            - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
        const std::array<std::size_t, 3> winding{0, det > 0 ? 2u : 1u, det > 0 ? 1u : 2u};
        for (std::size_t i = 0; i < triangles.size(); i += 3) {
            Triangle triangle{};
            for (std::size_t v = 0; v < 3; ++v) {
                const auto index = triangles[i + winding[v]];
                if (index >= vertices.size() / 3) {
                    throw std::runtime_error("Invalid projectile collision vertex index");
                }
                const auto* p = vertices.data() + index * 3;
                for (int axis = 0; axis < 3; ++axis) {
                    const auto* row = m + axis * 4;
                    triangle[v][axis] = static_cast<float>(
                        row[0] * p[0] + row[1] * p[1] + row[2] * p[2] + row[3]);
                }
            }
            output.push_back({triangle, ShotSurface::concrete, isVolume, unknown_step_surface, object});
        }
    }
    if (output.size() - begin + dropped != set.at("tris").get<std::size_t>()) {
        throw std::runtime_error("Projectile collision triangle count mismatch");
    }
}

}

ProjectileWorld::ProjectileWorld(std::span<const ProjectileTriangle> triangles)
    : ProjectileWorld(triangles, false)
{
}

ProjectileWorld::ProjectileWorld(std::span<const ProjectileTriangle> triangles,
                                 bool retainWeaponIgnored)
{
    std::vector<ProjectileTriangle> solid, volumes;
    if (triangles.size() > std::numeric_limits<std::uint32_t>::max() / 2) {
        throw std::invalid_argument("Projectile BVH exceeds 32-bit capacity");
    }
    for (const auto& triangle : triangles) {
        if (triangle.surface == ShotSurface::ignored && (!retainWeaponIgnored || triangle.isVolume)) {
            continue;
        }
        if (triangle.surface > ShotSurface::impenetrable
            || !std::ranges::all_of(triangle.vertices, [](Vec3 v) {
                return collision_math::finite(v);
            })) {
            throw std::invalid_argument("Invalid projectile triangle");
        }
        (triangle.isVolume ? volumes : solid).push_back(triangle);
    }
    bvh_ = make_bvh(std::move(solid));
    if (!volumes.empty()) volumes_ = make_bvh(std::move(volumes));
}

auto ProjectileWorld::make_bvh(std::vector<ProjectileTriangle> triangles)
    -> std::shared_ptr<const Bvh>
{
    auto bvh = std::make_shared<Bvh>();
    auto& [triangles_, order_, nodes_] = *bvh;
    triangles_ = std::move(triangles);
    order_.resize(triangles_.size());
    std::iota(order_.begin(), order_.end(), 0u);
    if (!order_.empty()) {
        build(*bvh, nodes_, 0, static_cast<std::uint32_t>(order_.size()));
    }
    return bvh;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 42340-42369),
// CnrSARj_.js (beautified 553-577) @f74986c
ProjectileWorld ProjectileWorld::load_map(const std::filesystem::path& path,
                                          std::span<const Triangle> blocks)
{
    const auto map = read_json(path);
    if (map.at("space") != "studio-m") {
        throw std::runtime_error("Unsupported projectile collision space in " + path.string());
    }
    constexpr std::string_view suffix = ".collision.json";
    const auto filename = path.filename().string();
    if (!filename.ends_with(suffix)) {
        throw std::invalid_argument("Expected a .collision.json projectile sidecar");
    }
    const auto stem = path.parent_path() / filename.substr(0, filename.size() - suffix.size());
    auto artPath = stem;
    artPath += ".glb";
    std::optional<TerrainArt> art;
    if (std::filesystem::exists(artPath)) {
        art = load_terrain_art(path, map);
    }
    return load_map(path, map, blocks, art ? &*art : nullptr);
}

ProjectileWorld ProjectileWorld::load_map(const std::filesystem::path& path, const json& map,
                                          std::span<const Triangle> blocks, const TerrainArt* art)
{
    if (map.at("space") != "studio-m") {
        throw std::runtime_error("Unsupported projectile collision space in " + path.string());
    }
    constexpr std::string_view suffix = ".collision.json";
    const auto filename = path.filename().string();
    if (!filename.ends_with(suffix)) {
        throw std::invalid_argument("Expected a .collision.json projectile sidecar");
    }
    const auto stem = path.parent_path() / filename.substr(0, filename.size() - suffix.size());
    std::vector<ProjectileTriangle> geometry;
    for (const auto& block : blocks) {
        geometry.push_back({block, ShotSurface::impenetrable});
    }
    if (art) {
        geometry.reserve(geometry.size() + art->triangles.size());
        const auto& surfaces = art->weaponSurfaces.empty() ? art->surfaces : art->weaponSurfaces;
        for (std::size_t i = 0; i < art->triangles.size(); ++i) {
            const auto surface = surfaces.empty() ? ShotSurface::concrete
                : static_cast<ShotSurface>(surfaces[i]);
            geometry.push_back({art->triangles[i], surface, false,
                                i < art->stepSurfaces.size() ? art->stepSurfaces[i]
                                                             : unknown_step_surface,
                                art->projectileObjects[i]});
        }
    } else {
        for (const auto& set : map.value("walkSets", std::vector<std::string>{"pawn", "greybox"})) {
            if (map.at("sets").contains(set)) {
                append_collision_set(geometry, map, map.at("sets").at(set), false);
            }
        }
    }
    if (const auto& sets = map.at("sets"); sets.contains("projectile")) {
        append_collision_set(geometry, map, sets.at("projectile"), true);
    }
    append_collision_set(geometry, map, missing_volumes(map, "projectile"), true);
    // Weapon labels apply to shots. Other ray queries still use the map collision.
    return ProjectileWorld(geometry, art && !art->weaponSurfaces.empty());
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3579-3634) @f74986c
void ProjectileWorld::build(Bvh& bvh, std::vector<Node>& nodes, std::uint32_t first,
                            std::uint32_t last)
{
    const auto& triangles_ = bvh.triangles;
    auto& order_ = bvh.order;
    Node node{triangles_[order_[first]].vertices[0], triangles_[order_[first]].vertices[0],
              first, last, 0};
    for (auto i = first; i < last; ++i) {
        for (const Vec3 point : triangles_[order_[i]].vertices) {
            for (int axis = 0; axis < 3; ++axis) {
                node.low[axis] = std::min(node.low[axis], point[axis]);
                node.high[axis] = std::max(node.high[axis], point[axis]);
            }
        }
    }
    const auto index = nodes.size();
    nodes.push_back(node);
    if (last - first <= 4) {
        return;
    }
    const Vec3 width = node.high - node.low;
    const int axis = width.x > width.y ? (width.x > width.z ? 0 : 2)
                                      : (width.y > width.z ? 1 : 2);
    const double midpoint = (node.low[axis] + node.high[axis]) / 2;
    const auto middle = std::partition(order_.begin() + first, order_.begin() + last,
        [&](std::uint32_t id) {
            const auto& v = triangles_[id].vertices;
            return (static_cast<double>(v[0][axis]) + v[1][axis] + v[2][axis]) / 3 < midpoint;
        });
    auto split = static_cast<std::uint32_t>(middle - order_.begin());
    if (split == first || split == last) {
        split = first + (last - first) / 2;
    }
    if (last - first > parallelSubtree) {
        nodes[index].right = build_halves(nodes,
            [&](auto& half) { build(bvh, half, first, split); },
            [&](auto& half) { build(bvh, half, split, last); });
        return;
    }
    build(bvh, nodes, first, split);
    nodes[index].right = static_cast<std::uint32_t>(nodes.size());
    build(bvh, nodes, split, last);
}

void ProjectileWorld::set_dynamic_triangles(std::span<const ProjectileTriangle> triangles)
{
    dynamic_ = triangles.empty() ? nullptr : std::make_shared<ProjectileWorld>(triangles);
}

ProjectileWorld ProjectileWorld::with_blocks(std::span<const Triangle> blocks) const
{
    std::vector<ProjectileTriangle> solid;
    solid.reserve(blocks.size());
    for (const auto& block : blocks) solid.push_back({block, ShotSurface::impenetrable});
    auto world = *this;
    world.blocks_ = solid.empty() ? nullptr : std::make_shared<ProjectileWorld>(solid);
    return world;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3897-3985) @f74986c
std::vector<SurfaceCrossing> ProjectileWorld::crossings(Vec3 origin, Vec3 direction,
                                                       double limit) const
{
    const auto& [triangles_, order_, nodes_] = *bvh_;
    auto result = dynamic_ ? dynamic_->crossings(origin, direction, limit)
                           : std::vector<SurfaceCrossing>{};
    for (auto& crossing : result) {
        crossing.triangle += static_cast<std::uint32_t>(triangles_.size());
        crossing.object = (crossing.object << 2) | 1;
    }
    // Blocks number before the map, so a block flush with a wall is still crossed first.
    std::uint32_t firstId = 0;
    if (blocks_) {
        firstId = static_cast<std::uint32_t>(blocks_->triangle_count());
        for (auto& crossing : result) crossing.triangle += firstId;
        auto near = blocks_->crossings(origin, direction, limit);
        for (auto& crossing : near) crossing.object = (crossing.object << 2) | 2;
        result.insert(result.end(), near.begin(), near.end());
    }
    const Vec3 reciprocal = reciprocal_direction(direction);
    std::array<std::uint32_t, 128> pending;
    std::size_t size = 0;
    if (!nodes_.empty()) pending[size++] = 0;
    while (size > 0) {
        const auto index = pending[--size];
        const auto& node = nodes_[index];
        if (!intersects_bounds(origin, direction, reciprocal, node.low, node.high, limit)) {
            continue;
        }
        if (node.right != 0) {
            if (size + 2 > pending.size()) {
                throw std::runtime_error("Projectile BVH traversal stack overflow");
            }
            pending[size++] = index + 1;
            pending[size++] = node.right;
        } else {
            for (auto i = node.first; i < node.last; ++i) {
                const auto id = order_[i];
                if (triangles_[id].surface == ShotSurface::ignored) continue;
                if (auto hit = intersect_triangle(origin, direction, limit, triangles_[id],
                                                  firstId + id)) {
                    hit->object <<= 2;
                    result.push_back(*hit);
                }
            }
        }
    }
    std::ranges::sort(result, [](const SurfaceCrossing& a, const SurfaceCrossing& b) {
        return a.distance < b.distance || (a.distance == b.distance && a.triangle < b.triangle);
    });
    return result;
}

// port: app/site/next/js/BiMsX6Xn.js:48 (Al with sightSkip) and OkAdunfX.js:841 at 91eb5be.
std::optional<ProjectileHit> ProjectileWorld::raycast_solid(
    Vec3 origin, Vec3 direction, double limit) const
{
    auto best = dynamic_ ? dynamic_->raycast_solid(origin, direction, limit) : std::nullopt;
    if (blocks_) {
        if (auto hit = blocks_->raycast_solid(origin, direction, best ? best->distance : limit)) {
            best = hit;
        }
    }
    return closest(*bvh_, origin, direction, limit, best);
}

std::optional<ProjectileHit> ProjectileWorld::raycast_ability(
    Vec3 origin, Vec3 direction, double limit) const
{
    const auto best = raycast_solid(origin, direction, limit);
    return volumes_ ? closest(*volumes_, origin, direction, limit, best) : best;
}

std::optional<ProjectileHit> ProjectileWorld::closest(
    const Bvh& bvh, Vec3 origin, Vec3 direction, double limit, std::optional<ProjectileHit> best,
    bool skipIgnored)
{
    const auto& [triangles_, order_, nodes_] = bvh;
    if (nodes_.empty() || limit <= 0.0) return best;
    const Vec3 reciprocal = reciprocal_direction(direction);
    std::array<std::uint32_t, 128> pending;
    std::size_t size = 0;
    pending[size++] = 0;
    double bestLimit = best ? best->distance : limit;
    while (size > 0) {
        const auto index = pending[--size];
        const auto& node = nodes_[index];
        if (!intersects_bounds(origin, direction, reciprocal, node.low, node.high, bestLimit)) {
            continue;
        }
        if (node.right != 0) {
            if (size + 2 > pending.size()) {
                throw std::runtime_error("Projectile BVH traversal stack overflow");
            }
            pending[size++] = index + 1;
            pending[size++] = node.right;
        } else {
            for (auto i = node.first; i < node.last; ++i) {
                const auto id = order_[i];
                const auto& tri = triangles_[id];
                if (skipIgnored && tri.surface == ShotSurface::ignored) continue;
                if (auto hit = intersect_triangle(origin, direction, bestLimit, tri, id)) {
                    bestLimit = hit->distance;
                    best = ProjectileHit{hit->distance, hit->normal, tri.material, tri.door};
                }
            }
        }
    }
    return best;
}

void ProjectileWorld::solid_fan(Vec3 origin, std::span<const Vec3> directions, double limit,
                                std::span<double> distances) const
{
    if (dynamic_) {
        dynamic_->solid_fan(origin, directions, limit, distances);
    } else {
        std::ranges::fill(distances, limit);
    }
    if (blocks_) {
        std::vector<double> near(distances.size());
        blocks_->solid_fan(origin, directions, limit, near);
        std::ranges::transform(distances, near, distances.begin(),
                               [](double a, double b) { return std::min(a, b); });
    }
    const auto& [triangles_, order_, nodes_] = *bvh_;
    if (nodes_.empty() || directions.empty() || limit <= 0.0) {
        return;
    }
    // One walk of the tree serves the whole fan. Each node keeps the run of rays that can touch
    // it, found from the tangents of its corners against the middle ray.
    const Vec3 middle = directions[directions.size() / 2];
    const auto tangent = [&](double x, double z) {
        return (middle.z * x - middle.x * z) / (middle.x * x + middle.z * z);
    };
    std::vector<double> tangents;
    std::vector<Vec3> reciprocals;
    for (const auto& direction : directions) {
        tangents.push_back(tangent(direction.x, direction.z));
        reciprocals.push_back(reciprocal_direction(direction));
    }
    struct Pending {
        std::uint32_t index;
        std::size_t first, last; // rays
        double entry;
    };
    const auto approach = [&](std::uint32_t index, std::size_t first, std::size_t last) {
        const auto& [low, high, unused_first, unused_last, unused_right] = nodes_[index];
        Pending result{index, 0, 0, 0};
        if (origin.y < low.y || origin.y > high.y) {
            return result;
        }
        double from = std::numeric_limits<double>::infinity(), to = -from;
        unsigned behind = 0;
        for (const double x : {low.x - origin.x, high.x - origin.x}) {
            for (const double z : {low.z - origin.z, high.z - origin.z}) {
                if (middle.x * x + middle.z * z <= 0) {
                    ++behind;
                    continue;
                }
                const double t = tangent(x, z);
                from = std::min(from, t);
                to = std::max(to, t);
            }
        }
        if (behind == 4) {
            return result;
        }
        if (!behind) {
            // Room for rounding. Every ray of the run is still tested on its own.
            from -= 1e-9 * (1 + std::abs(from));
            to += 1e-9 * (1 + std::abs(to));
            first = std::max<std::size_t>(first, std::ranges::lower_bound(tangents, from) - tangents.begin());
            last = std::min<std::size_t>(last, std::ranges::upper_bound(tangents, to) - tangents.begin());
        }
        const double x = std::max({low.x - origin.x, origin.x - high.x, 0.0});
        const double z = std::max({low.z - origin.z, origin.z - high.z, 0.0});
        result.entry = std::sqrt(x * x + z * z) * (1 - 1e-9);
        // Rays that already stopped in front of the node drop off both ends of the run.
        while (first < last && distances[first] < result.entry) {
            ++first;
        }
        while (first < last && distances[last - 1] < result.entry) {
            --last;
        }
        result.first = first;
        result.last = std::max(first, last);
        return result;
    };
    std::array<Pending, 128> pending;
    std::size_t size = 0;
    pending[size++] = {0, 0, directions.size(), 0};
    while (size > 0) {
        const auto item = pending[--size];
        const auto& node = nodes_[item.index];
        if (node.right != 0) {
            auto near_child = approach(item.index + 1, item.first, item.last);
            auto far_child = approach(node.right, item.first, item.last);
            if (far_child.entry < near_child.entry) {
                std::swap(near_child, far_child);
            }
            if (size + 2 > pending.size()) {
                throw std::runtime_error("Projectile BVH traversal stack overflow");
            }
            for (const auto& child : {far_child, near_child}) {
                if (child.first < child.last) {
                    pending[size++] = child;
                }
            }
            continue;
        }
        for (auto ray = item.first; ray < item.last; ++ray) {
            auto& distance = distances[ray];
            if (!std::isfinite(bounds_entry(origin, directions[ray], reciprocals[ray], node.low,
                                            node.high, distance))) {
                continue;
            }
            for (auto i = node.first; i < node.last; ++i) {
                const auto& face = triangles_[order_[i]];
                if (const auto hit = intersect_triangle_distance(origin, directions[ray], distance, face)) {
                    distance = *hit;
                }
            }
        }
    }
}

StepSurface ProjectileWorld::material_at(Vec3 point, Vec3 normal) const
{
    const double length = std::sqrt(collision_math::square_length(normal));
    if (!(length > 1e-9)) {
        return unknown_step_surface;
    }
    // Start a little in front of the surface so a point on or just behind it still hits, and
    // look a little past it. A hit point is on the triangle up to quantization of the event.
    constexpr double lead = 0.1, reach = 0.25;
    // The reported normal may face either way, so look from both sides.
    const Vec3 facing = normal / length;
    for (const double side : {1.0, -1.0}) {
        const Vec3 origin = point + facing * (lead * side);
        const Vec3 dir = facing * -side;
        auto best = dynamic_ ? dynamic_->raycast_solid(origin, dir, reach) : std::nullopt;
        if (blocks_) {
            if (auto hit = blocks_->raycast_solid(origin, dir, best ? best->distance : reach)) {
                best = hit;
            }
        }
        const auto hit = closest(*bvh_, origin, dir, reach, best, true);
        if (hit) return hit->material;
    }
    return unknown_step_surface;
}

bool ProjectileWorld::opaque_crossing(Vec3 origin, Vec3 direction, double limit,
                                      std::uint32_t* blocker, ShotSurface transparentThrough) const
{
    const auto& [triangles_, order_, nodes_] = *bvh_;
    if (blocker && *blocker < triangles_.size() && triangles_[*blocker].surface > transparentThrough
        && intersect_triangle(origin, direction, limit, triangles_[*blocker], *blocker)) return true;
    if (dynamic_ && dynamic_->opaque_crossing(origin, direction, limit, nullptr, transparentThrough)) return true;
    if (blocks_ && blocks_->opaque_crossing(origin, direction, limit, nullptr, transparentThrough)) return true;
    if (nodes_.empty()) return false;
    const Vec3 reciprocal = reciprocal_direction(direction);
    std::array<std::uint32_t, 128> pending;
    std::size_t size = 0;
    pending[size++] = 0;
    while (size > 0) {
        const auto index = pending[--size];
        const auto& node = nodes_[index];
        if (!intersects_bounds(origin, direction, reciprocal, node.low, node.high, limit)) {
            continue;
        }
        if (node.right != 0) {
            if (size + 2 > pending.size()) {
                throw std::runtime_error("Projectile BVH traversal stack overflow");
            }
            pending[size++] = index + 1;
            pending[size++] = node.right;
        } else {
            for (auto i = node.first; i < node.last; ++i) {
                const auto id = order_[i];
                if (triangles_[id].surface <= transparentThrough) continue;
                if (!intersect_triangle(origin, direction, limit, triangles_[id], id)) continue;
                if (blocker) *blocker = id;
                return true;
            }
        }
    }
    return false;
}

// port: app/site/next/js/OkAdunfX.js:39 (Fs, offset 7732) at 91eb5be
bool ProjectileWorld::sight_clear(Vec3 from, Vec3 to, double margin) const
{
    if (dynamic_ && !dynamic_->sight_clear(from, to, margin)) return false;
    if (blocks_ && !blocks_->sight_clear(from, to, margin)) return false;
    const auto& [triangles_, order_, nodes_] = *bvh_;
    const Vec3 delta = to - from;
    const double length = std::sqrt(collision_math::square_length(delta));
    const double limit = length - margin;
    if (limit <= 0.0 || nodes_.empty()) {
        return true;
    }
    const Vec3 direction = delta / length;
    const Vec3 reciprocal = reciprocal_direction(direction);
    std::array<std::uint32_t, 128> pending;
    std::size_t size = 0;
    pending[size++] = 0;
    while (size > 0) {
        const auto index = pending[--size];
        const auto& node = nodes_[index];
        if (!intersects_bounds(from, direction, reciprocal, node.low, node.high, limit)) {
            continue;
        }
        if (node.right != 0) {
            if (size + 2 > pending.size()) {
                throw std::runtime_error("Projectile BVH traversal stack overflow");
            }
            pending[size++] = index + 1;
            pending[size++] = node.right;
        } else {
            for (auto i = node.first; i < node.last; ++i) {
                const auto& tri = triangles_[order_[i]];
                if (intersect_triangle(from, direction, limit, tri, order_[i])) {
                    return false;
                }
            }
        }
    }
    return true;
}

}
