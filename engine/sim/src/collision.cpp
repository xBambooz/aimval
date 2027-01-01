#include "av/sim/collision.hpp"
#include "av/sim/studio.hpp"
#include "collision_math.hpp"
#include "parallel_build.hpp"

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace av::sim {

namespace {

using collision_math::cross;
using collision_math::dot;
using collision_math::square_length;

constexpr Vec3 up{0, 1, 0};
constexpr double separation = 1e-4;
constexpr double supportPadding = 0.01;
constexpr double stepProbeAhead = 0.05;
constexpr double stepProbeBelow = 0.02;
constexpr double stepWallNormal = 0.05;
constexpr double maxSlopeContactRadius = 0.75;
constexpr int depenetrationAttempts = 4;
constexpr int snapAttempts = 10;
constexpr double levelNormal = 0.9986;
constexpr double edgeTolerance = 0.0015;
// Room for the depenetration pushes after a ground snap. A probe outside the box searches the tree.
constexpr double nearbyPadding = 0.03;
// Far above rounding error, so the triangle box test never rejects a contact.
constexpr double cullMargin = 1e-6;

// The float box that accepts exactly the stored float bounds that the double box accepts.
struct FloatBox {
    glm::vec3 min, max;

    FloatBox(Vec3 low, Vec3 high) : min(low), max(high)
    {
        constexpr float infinity = std::numeric_limits<float>::infinity();
        for (int axis = 0; axis < 3; ++axis) {
            if (min[axis] < low[axis]) min[axis] = std::nextafter(min[axis], infinity);
            if (max[axis] > high[axis]) max[axis] = std::nextafter(max[axis], -infinity);
        }
    }
    bool operator()(const auto& b) const
    {
        return b.min.x <= max.x && b.max.x >= min.x && b.min.y <= max.y
            && b.max.y >= min.y && b.min.z <= max.z && b.max.z >= min.z;
    }
};

}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3570-3654) @f74986c
CollisionWorld::Tree::Tree(std::vector<Triangle> source) : triangles(std::move(source))
{
    if (triangles.empty()) {
        return;
    }
    if (triangles.size() > std::numeric_limits<std::uint32_t>::max() / 2) {
        throw std::invalid_argument("Collision BVH exceeds 32-bit index capacity");
    }
    order.resize(triangles.size());
    std::iota(order.begin(), order.end(), std::uint32_t{0});
    nodes.reserve(triangles.size() / 2 + 1);
    std::vector<Vec3> centroids;
    centroids.reserve(triangles.size());
    for (const auto& tri : triangles) {
        for (Vec3 point : tri) {
            if (!collision_math::finite(point)) {
                throw std::invalid_argument("Nonfinite collision triangle");
            }
        }
        centroids.push_back((Vec3(tri[0]) + Vec3(tri[1]) + Vec3(tri[2])) / 3.0);
    }
    build(nodes, 0, triangles.size(), centroids);
    std::vector<Triangle> sorted;
    sorted.reserve(triangles.size());
    for (const auto i : order) sorted.push_back(triangles[i]);
    triangles = std::move(sorted);
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3579-3634) @f74986c
void CollisionWorld::Tree::build(std::vector<Node>& output, std::size_t first, std::size_t end,
                                 std::span<const Vec3> centroids)
{
    const auto& vertex = triangles[order[first]][0];
    Bounds bounds{vertex, vertex};
    for (auto i = first; i < end; ++i) {
        for (const auto& point : triangles[order[i]]) {
            for (int axis = 0; axis < 3; ++axis) {
                bounds.min[axis] = std::min(bounds.min[axis], point[axis]);
                bounds.max[axis] = std::max(bounds.max[axis], point[axis]);
            }
        }
    }
    const std::size_t index = output.size();
    output.push_back({bounds, static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(end)});
    constexpr std::size_t leafLimit = 4;
    if (end - first > leafLimit) {
        const Vec3 width = Vec3(bounds.max) - Vec3(bounds.min);
        const int axis = width.x > width.y ? (width.x > width.z ? 0 : 2)
                                          : (width.y > width.z ? 1 : 2);
        const double midpoint = (static_cast<double>(bounds.min[axis]) + bounds.max[axis]) / 2;
        auto split = first;
        auto right = end;
        while (split < right) {
            if (centroids[order[split]][axis] < midpoint) {
                ++split;
            } else {
                --right;
                std::swap(order[split], order[right]);
            }
        }
        if (split == first || split == end) {
            split = first + (end - first) / 2;
        }
        if (end - first > parallelSubtree) {
            output[index].right = build_halves(output,
                [&](auto& half) { build(half, first, split, centroids); },
                [&](auto& half) { build(half, split, end, centroids); });
            return;
        }
        build(output, first, split, centroids);
        output[index].right = static_cast<std::uint32_t>(output.size());
        build(output, split, end, centroids);
    }
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3698-3790, 4410-4479) @f74986c
bool CollisionWorld::Tree::traverse(const auto& overlaps, auto&& visit) const
{
    if (nodes.empty()) {
        return false;
    }
    std::array<std::size_t, 128> stack;
    std::size_t size = 0;
    stack[size++] = 0;
    while (size > 0) {
        const auto i = stack[--size];
        const Node& node = nodes[i];
        if (!overlaps(node.bounds)) {
            continue;
        }
        if (node.right != 0) {
            if (size + 2 > stack.size()) {
                throw std::runtime_error("Collision BVH traversal stack overflow");
            }
            stack[size++] = i + 1;
            stack[size++] = node.right;
            continue;
        }
        for (auto j = node.first; j < node.end; ++j) {
            if (visit(triangles[j])) {
                return true;
            }
        }
    }
    return false;
}

CollisionWorld::CollisionWorld(std::span<const Triangle> blocks)
    : blocks_(std::make_shared<const Tree>(std::vector<Triangle>(blocks.begin(), blocks.end()))),
      terrain_(std::make_shared<const Tree>(std::vector<Triangle>{})),
      dynamic_(std::vector<Triangle>{})
{
}

CollisionWorld CollisionWorld::with_blocks(std::span<const Triangle> blocks) const
{
    auto world = *this;
    world.blocks_ = std::make_shared<const Tree>(std::vector<Triangle>(blocks.begin(), blocks.end()));
    return world;
}

void CollisionWorld::set_dynamic_triangles(std::vector<Triangle> triangles)
{
    dynamic_ = Tree(std::move(triangles));
}

std::size_t CollisionWorld::triangle_count() const
{
    return blocks_->triangles.size() + terrain_->triangles.size() + dynamic_.triangles.size();
}

std::vector<Triangle> CollisionWorld::terrain_triangles(bool walkableOnly) const
{
    std::vector<Triangle> source(terrain_->triangles.size());
    for (std::size_t i = 0; i < source.size(); ++i) source[terrain_->order[i]] = terrain_->triangles[i];
    if (walkableOnly && unwalkable_) {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < source.size(); ++i) {
            if (i < unwalkable_->size() && (*unwalkable_)[i]) continue;
            if (kept != i) source[kept] = source[i];
            ++kept;
        }
        source.resize(kept);
    }
    return source;
}

void CollisionWorld::set_terrain_unwalkable(std::span<const std::uint8_t> flags)
{
    const auto source = flags.first(std::min(flags.size(), terrain_->triangles.size()));
    unwalkable_ = source.empty() ? nullptr
        : std::make_shared<const std::vector<std::uint8_t>>(source.begin(), source.end());
}

bool CollisionWorld::unwalkable(const Triangle& triangle) const
{
    if (!unwalkable_) return false;
    const auto* first = terrain_->triangles.data();
    const std::less<const Triangle*> before;
    if (before(&triangle, first) || !before(&triangle, first + terrain_->triangles.size())) return false;
    const auto source = terrain_->order[static_cast<std::size_t>(&triangle - first)];
    return source < unwalkable_->size() && (*unwalkable_)[source] != 0;
}

void CollisionWorld::cover(Vec3 min, Vec3 max, Nearby& nearby) const
{
    if (nearby.contains(min, max)) return;
    nearby.min = min - nearbyPadding;
    nearby.max = max + nearbyPadding;
    nearby.count = 0;
    nearby.lastHit = nullptr;
    const FloatBox overlaps(nearby.min, nearby.max);
    const FloatBox touches(nearby.min - cullMargin, nearby.max + cullMargin);
    nearby.usable = true;
    for (const auto* tree : {blocks_.get(), terrain_.get(), &dynamic_}) {
        if (tree->traverse(overlaps, [&](const Triangle& tri) {
                const Bounds bounds{glm::min(glm::min(tri[0], tri[1]), tri[2]),
                                    glm::max(glm::max(tri[0], tri[1]), tri[2])};
                if (!touches(bounds)) return false;
                if (nearby.count == nearby.items.size()) return true;
                nearby.items[nearby.count++] = {bounds, &tri};
                return false;
            })) {
            nearby.usable = false;
            return;
        }
    }
}

// Port: app/studio/map-data.js:54-70, 90-104, 396-439, 518-548, 574-576 @91eb5be.
StudioLevels CollisionWorld::studio_levels(std::vector<Triangle> walls,
    std::vector<Triangle> solids, std::vector<Triangle> volumes, std::vector<Triangle> nav)
{
    constexpr double navLift = 0.07;
    const auto isFloor = [](const Triangle& tri) {
        const Vec3 face = cross(Vec3(tri[1]) - Vec3(tri[0]), Vec3(tri[2]) - Vec3(tri[0]));
        return face.y > 0.55 * std::sqrt(square_length(face));
    };
    const auto tooLarge = [](const Triangle& t) {
        const auto cells = [](float a, float b, float c) {
            return std::floor(std::max({a, b, c}) / 2.0)
                - std::floor(std::min({a, b, c}) / 2.0) + 1.0;
        };
        return cells(t[0].x, t[1].x, t[2].x) * cells(t[0].z, t[1].z, t[2].z) > 4000;
    };
    const auto surfaces = [isFloor](const Tree& tree, double x, double z) {
        std::vector<std::pair<double, bool>> hits;
        tree.traverse([&](const Bounds& b) {
            return b.min.x <= x && x <= b.max.x && b.min.z <= z && z <= b.max.z;
        }, [&](const Triangle& tri) {
            const Vec3 a(tri[0]), b(tri[1]), c(tri[2]);
            const Vec3 normal = cross(b - a, c - a);
            if (std::abs(normal.y) >= 1e-9) {
                const Vec3 fromC{x - c.x, 0, z - c.z};
                const double u = cross(fromC, b - c).y / normal.y;
                const double v = cross(a - c, fromC).y / normal.y;
                const double w = 1 - u - v;
                if (std::min({u, v, w}) >= -1e-6) {
                    hits.emplace_back(u * a.y + v * b.y + w * c.y, isFloor(tri));
                }
            }
            return false;
        });
        std::ranges::sort(hits);
        return hits;
    };

    std::erase_if(nav, tooLarge);
    auto navTree = std::make_shared<Tree>(std::move(nav));
    static constexpr std::array nearRing{
        glm::dvec2{0, 0}, glm::dvec2{1.5, 0}, glm::dvec2{-1.5, 0},
        glm::dvec2{0, 1.5}, glm::dvec2{0, -1.5}, glm::dvec2{3, 0}, glm::dvec2{-3, 0},
        glm::dvec2{0, 3}, glm::dvec2{0, -3}, glm::dvec2{2.1, 2.1},
        glm::dvec2{-2.1, 2.1}, glm::dvec2{2.1, -2.1}, glm::dvec2{-2.1, -2.1}};
    for (auto& t : volumes) {
        if (isFloor(t)) {
            const Vec3 a(t[0]), b(t[1]), c(t[2]), center = (a + b + c) / 3.0;
            const double highest = std::max({a.y, b.y, c.y});
            const double span = std::max({std::abs(a.x - b.x), std::abs(a.x - c.x),
                                          std::abs(a.z - b.z), std::abs(a.z - c.z)});
            const bool nearNav = span < 60 && std::ranges::any_of(nearRing, [&](const auto& off) {
                return std::ranges::any_of(surfaces(*navTree, center.x + off.x, center.z + off.y),
                    [&](const auto& hit) {
                        const double diff = highest - (hit.first - navLift);
                        return diff > -0.5 && diff <= 6.0;
                    });
            });
            if (!nearNav) {
                // Still a ceiling for the headroom test.
                std::swap(t[1], t[2]);
            }
        }
        solids.push_back(t);
    }
    std::erase_if(solids, tooLarge);
    std::erase_if(walls, [&](const Triangle& tri) { return isFloor(tri) || tooLarge(tri); });
    auto solidTree = std::make_shared<Tree>(std::move(solids));
    auto wallTree = std::make_shared<Tree>(std::move(walls));
    return {
        [surfaces, navTree, solidTree](double x, double z) {
            std::vector<double> levels;
            for (const auto& [y, floor] : surfaces(*navTree, x, z)) {
                levels.push_back(y - navLift);
            }
            const auto hits = surfaces(*solidTree, x, z);
            for (const auto& [y, floor] : hits) {
                if (!floor) {
                    continue;
                }
                const auto above = std::ranges::upper_bound(hits, y + 0.05, {},
                    &std::pair<double, bool>::first);
                if (above == hits.end() || above->first - y >= 1.9) {
                    levels.push_back(y);
                }
            }
            std::ranges::sort(levels);
            std::vector<double> merged;
            for (const double y : levels) {
                const double rounded = std::floor(y * 100 + 0.5) / 100;
                if (merged.empty() || rounded - merged.back() > 0.4) {
                    merged.push_back(rounded);
                } else {
                    merged.back() = rounded;
                }
            }
            return merged;
        },
        [wallTree](double ax, double ay, double az, double bx, double by, double bz) {
            const Vec3 a{ax, ay, az}, b{bx, by, bz};
            return wallTree->traverse([&](const Bounds& bound) {
                return bound.min.x <= std::max(ax, bx) && bound.max.x >= std::min(ax, bx)
                    && bound.min.y <= std::max(ay, by) && bound.max.y >= std::min(ay, by)
                    && bound.min.z <= std::max(az, bz) && bound.max.z >= std::min(az, bz);
            }, [&](const Triangle& tri) {
                const double t = collision_math::ray_triangle(a, b - a, tri, 1e-12);
                return t >= 0 && t <= 1;
            });
        }};
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 4306-4481) @f74986c
bool CollisionWorld::query_capsule(Vec3 center, double radius, double halfSegment,
                                    Contacts* contacts, std::size_t& count,
                                    Nearby* nearby) const
{
    const Vec3 bottom = center - up * halfSegment;
    const Vec3 top = center + up * halfSegment;
    const Vec3 min = bottom - Vec3(radius);
    const Vec3 max = top + Vec3(radius);
    const auto visit = [&](const Triangle& tri) {
        const Vec3 a(tri[0]);
        const Vec3 face = cross(Vec3(tri[1]) - a, Vec3(tri[2]) - a);
        if (collision_math::outside_plane(bottom, top, radius, a, face)) {
            return false;
        }
        const auto closest = collision_math::closest_segment_triangle(
            bottom, top, tri, contacts ? 0 : radius * radius);
        if (closest.squared >= radius * radius) {
            return false;
        }
        if (!contacts) {
            return true;
        }

        const double distance = std::sqrt(closest.squared);
        const double faceLength = std::sqrt(square_length(face));
        const Vec3 faceNormal = face / (faceLength != 0 ? faceLength : 1);
        const Vec3 normal = distance > 1e-9
            ? (closest.segmentPoint - closest.trianglePoint) / distance : faceNormal;
        const Vec3 delta = closest.trianglePoint - center;
        (*contacts)[count++] = {
            normal, radius - (distance > 1e-9 ? distance : 0), std::abs(faceNormal.y),
            std::sqrt(delta.x * delta.x + delta.z * delta.z),
            closest.segmentPoint.y - bottom.y <= 1e-6, closest.trianglePoint.y, unwalkable(tri)
        };
        return count == contacts->size();
    };
    if (nearby && nearby->contains(min, max)) {
        // Overlap probes of one snap mostly hit the same floor triangle.
        if (!contacts && nearby->lastHit && visit(*nearby->lastHit)) return true;
        const FloatBox touches(min - cullMargin, max + cullMargin);
        for (const auto& item : std::span(nearby->items).first(nearby->count)) {
            if (!touches(item.bounds) || !visit(*item.triangle)) continue;
            nearby->lastHit = item.triangle;
            return true;
        }
        return false;
    }
    const FloatBox overlaps(min, max);
    return blocks_->traverse(overlaps, visit) || terrain_->traverse(overlaps, visit) ||
        dynamic_.traverse(overlaps, visit);
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 3660-3790) @f74986c
double CollisionWorld::floor_hit(Vec3 origin, double reach, double minNormal, bool flatFoot, bool* slope) const
{
    const auto overlaps = [&](const Bounds& b) {
        return b.min.x < origin.x && origin.x < b.max.x && b.min.z < origin.z
            && origin.z < b.max.z && b.min.y <= origin.y && origin.y - b.max.y < reach;
    };
    const auto visit = [&](const Triangle& tri) {
        if (flatFoot && unwalkable(tri)) return false;
        const double t = collision_math::ray_triangle(origin, -up, tri, 1e-12);
        if (t > 1e-7 && t < reach) {
            const Vec3 a(tri[0]);
            const Vec3 face = cross(Vec3(tri[1]) - a, Vec3(tri[2]) - a);
            const double length = std::sqrt(square_length(face));
            if (length >= 1e-18 && std::abs(face.y) / length >= minNormal) {
                reach = t;
                if (slope) *slope = std::abs(face.y) < length * levelNormal;
            }
        }
        return false;
    };
    blocks_->traverse(overlaps, visit);
    terrain_->traverse(overlaps, visit);
    dynamic_.traverse(overlaps, visit);
    return reach;
}

// port: app/site/next/js/BiMsX6Xn.js:48 (Al / ls raycast) @91eb5be
std::optional<double> CollisionWorld::ray_hit(Vec3 origin, Vec3 direction, double maxDistance,
                                              double minAbsNy) const
{
    const bool vertical = direction.x == 0.0 && direction.z == 0.0;
    double bestT = maxDistance;
    bool hit = false;
    const auto overlaps = [&](const Bounds& b) {
        if (vertical) {
            if (!(b.min.x < origin.x && origin.x < b.max.x
                  && b.min.z < origin.z && origin.z < b.max.z)) {
                return false;
            }
            if (direction.y == 0.0) {
                return false;
            }
            const double invY = 1.0 / direction.y;
            const double g0 = (b.min.y - origin.y) * invY;
            const double g1 = (b.max.y - origin.y) * invY;
            const double enter = std::min(g0, g1);
            const double exit = std::max(g0, g1);
            return exit >= std::max(enter, 0.0) && enter < bestT;
        }
        double enter = 0.0;
        double exit = bestT;
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0.0) {
                if (origin[axis] < b.min[axis] || origin[axis] > b.max[axis]) {
                    return false;
                }
                continue;
            }
            const double inv = 1.0 / direction[axis];
            const double t0 = (b.min[axis] - origin[axis]) * inv;
            const double t1 = (b.max[axis] - origin[axis]) * inv;
            enter = std::max(enter, std::min(t0, t1));
            exit = std::min(exit, std::max(t0, t1));
            if (exit < enter) {
                return false;
            }
        }
        return exit >= std::max(enter, 0.0) && enter < bestT;
    };
    const auto visit = [&](const Triangle& tri) {
        const double t = collision_math::ray_triangle(origin, direction, tri, 1e-12);
        if (t <= 1e-7 || t >= bestT) {
            return false;
        }
        if (minAbsNy > -std::numeric_limits<double>::infinity()) {
            const Vec3 a(tri[0]);
            const Vec3 face = cross(Vec3(tri[1]) - a, Vec3(tri[2]) - a);
            const double length = std::sqrt(square_length(face));
            if (length < 1e-18 || std::abs(face.y) / length < minAbsNy) {
                return false;
            }
        }
        bestT = t;
        hit = true;
        return false;
    };
    blocks_->traverse(overlaps, visit);
    terrain_->traverse(overlaps, visit);
    dynamic_.traverse(overlaps, visit);
    return hit ? std::optional(bestT) : std::nullopt;
}

// port: app/site/next/js/BiMsX6Xn.js:48 (Al early-out wall check) @91eb5be
bool CollisionWorld::ray_blocked(Vec3 origin, Vec3 direction, double maxDistance) const
{
    const auto overlaps = [&](const Bounds& b) {
        double enter = 0.0;
        double exit = maxDistance;
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0.0) {
                if (origin[axis] < b.min[axis] || origin[axis] > b.max[axis]) {
                    return false;
                }
                continue;
            }
            const double inv = 1.0 / direction[axis];
            const double t0 = (b.min[axis] - origin[axis]) * inv;
            const double t1 = (b.max[axis] - origin[axis]) * inv;
            enter = std::max(enter, std::min(t0, t1));
            exit = std::min(exit, std::max(t0, t1));
            if (exit < enter) {
                return false;
            }
        }
        return exit >= std::max(enter, 0.0) && enter < maxDistance;
    };
    const auto visit = [&](const Triangle& tri) {
        const double t = collision_math::ray_triangle(origin, direction, tri, 1e-12);
        return t > 1e-7 && t < maxDistance;
    };
    return blocks_->traverse(overlaps, visit) || terrain_->traverse(overlaps, visit) ||
        dynamic_.traverse(overlaps, visit);
}

bool CollisionWorld::overlaps_capsule(Vec3 center, double radius, double halfSegment) const
{
    std::size_t unused = 0;
    return query_capsule(center, radius, halfSegment, nullptr, unused);
}

bool CollisionWorld::sweep_wall_capsule(Vec3 center, Vec3 horizontal, double radius,
                                        double halfSegment, double walkableNormal) const
{
    horizontal.y = 0;
    const Vec3 end = center + horizontal;
    const Vec3 extent{radius, radius + halfSegment, radius};
    const FloatBox overlaps(glm::min(center, end) - extent, glm::max(center, end) + extent);
    const Vec3 bottom = center - up * halfSegment, top = center + up * halfSegment;
    const std::array<Vec3, 4> corners{bottom, top, top + horizontal, bottom + horizontal};
    const Triangle first{glm::vec3(corners[0]), glm::vec3(corners[1]), glm::vec3(corners[2])};
    const Triangle second{glm::vec3(corners[0]), glm::vec3(corners[2]), glm::vec3(corners[3])};
    const double limit = radius * radius;
    const auto visit = [&](const Triangle& tri) {
        const Vec3 a(tri[0]), b(tri[1]), c(tri[2]);
        const Vec3 normal = cross(b - a, c - a);
        const double normalSquared = square_length(normal);
        if (normalSquared <= 1e-24 || normal.y * normal.y >=
            walkableNormal * walkableNormal * normalSquared) return false;
        // A sweep of the capsule's axis is a quad. Its distance to the
        // wall triangle is found by testing the edges of both polygons.
        for (std::size_t i = 0; i < corners.size(); ++i) {
            if (collision_math::closest_segment_triangle(corners[i], corners[(i + 1) % corners.size()],
                                                          tri, limit).squared <= limit) return true;
        }
        for (std::size_t i = 0; i < tri.size(); ++i) {
            const Vec3 from(tri[i]), to(tri[(i + 1) % tri.size()]);
            if (collision_math::closest_segment_triangle(from, to, first, limit).squared <= limit ||
                collision_math::closest_segment_triangle(from, to, second, limit).squared <= limit) return true;
        }
        return false;
    };
    return blocks_->traverse(overlaps, visit) || terrain_->traverse(overlaps, visit) ||
        dynamic_.traverse(overlaps, visit);
}

std::optional<double> CollisionWorld::flat_floor(Vec3 feet, double low, double high,
                                                const Capsule& capsule, Nearby& nearby,
                                                bool inclined) const
{
    const Vec3 min(feet.x - capsule.radius, low, feet.z - capsule.radius);
    const Vec3 max(feet.x + capsule.radius, high, feet.z + capsule.radius);
    const FloatBox overlaps(min, max);
    constexpr double diagonal = 0.7071067811865476;
    const double halfWidth = std::max(0.0, capsule.radius - (capsule.flatFoot ? edgeTolerance : 0)) * diagonal;
    std::optional<double> floor;
    // Unreal's flat-base floor check tries an inscribed box at 45 degrees, then axis aligned.
    for (const bool rotated : {true, false}) {
        const auto visit = [&](const Triangle& tri) {
            if (capsule.flatFoot && unwalkable(tri)) return false;
            if (!capsule.flatFoot && !inclined) {
                const auto [bottom, top] = std::ranges::minmax(tri, {}, &glm::vec3::y);
                if (top.y - bottom.y > separation) return false;
            }
            const Vec3 normal = cross(Vec3(tri[1]) - Vec3(tri[0]), Vec3(tri[2]) - Vec3(tri[0]));
            if (square_length(normal) <= 1e-24 ||
                std::abs(normal.y) < std::sqrt(square_length(normal)) * (inclined || !capsule.flatFoot ? capsule.walkableNormal : levelNormal)) {
                return false;
            }

            std::array<Vec3, 7> points;
            std::size_t count = 3;
            for (std::size_t i = 0; i < count; ++i) {
                const Vec3 point = Vec3(tri[i]) - Vec3(feet.x, 0, feet.z);
                points[i] = rotated ? Vec3((point.x + point.z) * diagonal, point.y,
                                          (point.z - point.x) * diagonal) : point;
            }
            // Use the height inside the footprint so distant ramp vertices cannot set the rise.
            for (const int axis : {0, 2}) {
                for (const double side : {-1., 1.}) {
                    std::array<Vec3, 7> clipped;
                    std::size_t clippedCount = 0;
                    for (std::size_t i = 0; i < count; ++i) {
                        const Vec3 a = points[i];
                        const Vec3 b = points[(i + 1) % count];
                        const double from = halfWidth - side * a[axis];
                        const double to = halfWidth - side * b[axis];
                        if (from >= 0) clipped[clippedCount++] = a;
                        if ((from < 0 && to > 0) || (from > 0 && to < 0)) {
                            clipped[clippedCount++] = a + (b - a) * (from / (from - to));
                        }
                    }
                    if (clippedCount == 0) return false;
                    std::copy_n(clipped.begin(), clippedCount, points.begin());
                    count = clippedCount;
                }
            }
            const double height = std::ranges::max(std::span(points).first(count), {}, &Vec3::y).y;
            if (height >= low && height <= high && (!floor || height > *floor)) floor = height;
            return false;
        };
        if (nearby.contains(min, max)) {
            for (const auto& item : std::span(nearby.items).first(nearby.count)) {
                if (overlaps(item.bounds)) visit(*item.triangle);
            }
        } else {
            blocks_->traverse(overlaps, visit);
            terrain_->traverse(overlaps, visit);
            dynamic_.traverse(overlaps, visit);
        }
        if (floor && !capsule.flatFoot) break;
    }
    return floor;
}

bool CollisionWorld::Contact::supports(const Capsule& capsule) const
{
    if (!atFoot || faceY < capsule.walkableNormal || normal.y <= 0) return false;
    return (!capsule.flatFoot || !unwalkable) && normal.y >= capsule.walkableNormal
        && faceDistance <= capsule.radius * maxSlopeContactRadius;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 4523-4569) @f74986c
CollisionResult CollisionWorld::depenetrate(Vec3 center, const Capsule& capsule,
                                            Nearby* nearby) const
{
    CollisionResult result{center};
    Contacts contacts;
    for (int i = 0; i < depenetrationAttempts; ++i) {
        std::size_t count = 0;
        query_capsule(result.center, capsule.radius, capsule.halfHeight - capsule.radius,
                      &contacts, count, nearby);
        const Contact* deepest = nullptr;
        for (const auto& c : std::span(contacts).first(count)) {
            result.grounded |= capsule.flatFoot ? c.supports(capsule)
                : c.faceY >= capsule.walkableNormal && c.atFoot && c.normal.y > 0;
            if (capsule.flatFoot && c.unwalkable && c.atFoot && c.normal.y > stepWallNormal) {
                result.slideNormal += c.normal * c.depth;
            }
            if (c.normal.y < capsule.walkableNormal) {
                result.hitWall = true;
                result.wallNormal += c.normal * c.depth;
            }
            if (c.depth > (deepest ? deepest->depth : 0)) {
                deepest = &c;
            }
        }
        if (!deepest) {
            break;
        }
        const double push = deepest->depth + separation;
        const Vec3 normal = deepest->normal;
        // Only a downward correction can stop a jump. Ignore rounding at wall seams.
        if (!capsule.flatFoot) result.hitCeiling |= normal.y < -1e-6;
        else if (!deepest->atFoot && normal.y < -stepWallNormal) {
            result.ceilingNormal += normal * deepest->depth;
        }
        if (capsule.flatFoot && deepest->unwalkable && deepest->atFoot && normal.y > stepWallNormal) {
            result.center += normal * push;
        } else if (normal.y >= capsule.walkableNormal && deepest->atFoot
            && deepest->faceDistance <= capsule.radius * maxSlopeContactRadius) {
            result.center.y += push / normal.y;
        } else {
            result.center += Vec3(normal.x, std::min(normal.y, 0.0), normal.z) * push;
        }
    }
    const double length = std::sqrt(square_length(result.wallNormal));
    result.wallNormal = length > 1e-9 ? result.wallNormal / length : Vec3(0);
    const double ceilingLength = std::sqrt(square_length(result.ceilingNormal));
    if (ceilingLength > 1e-9) {
        result.ceilingNormal /= ceilingLength;
        result.hitCeiling = true;
    }
    const double slideLength = std::sqrt(square_length(result.slideNormal));
    if (slideLength > 1e-9) result.slideNormal /= slideLength;
    return result;
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 4570-4584) @f74986c
CollisionResult CollisionWorld::snap_down(Vec3 center, const Capsule& capsule, double reach,
                                          Nearby& nearby) const
{
    const Vec3 extent(capsule.radius, capsule.halfHeight, capsule.radius);
    cover(center - up * reach - extent, center + extent, nearby);
    const auto overlaps = [&](double drop) {
        std::size_t unused = 0;
        return query_capsule(center - up * drop, capsule.radius,
                             capsule.halfHeight - capsule.radius, nullptr, unused, &nearby);
    };
    double bottom = reach;
    if (overlaps(bottom)) {
        double top = 0;
        for (int i = 0; i < snapAttempts; ++i) {
            const double middle = (top + bottom) / 2;
            if (overlaps(middle)) {
                bottom = middle;
            } else {
                top = middle;
            }
        }
    }
    return depenetrate(center - up * bottom, capsule, &nearby);
}

// port: app/site/next/js/BiMsX6Xn.js (beautified 4607-4691) @f74986c
CollisionResult CollisionWorld::move(Vec3 center, Vec3 displacement, const Capsule& capsule,
                                     bool snapToGround) const
{
    const bool rising = displacement.y > 0;
    const Vec3 extent(capsule.radius, capsule.halfHeight, capsule.radius);
    const Vec3 target = center + displacement;
    Nearby nearby;
    cover(target - extent - up * (snapToGround && !rising ? capsule.stepHeight : 0.0),
          target + extent, nearby);
    // Resolve a falling foot against a level ledge before the rounded cap pushes it sideways.
    const auto slope_under = [&](Vec3 at) {
        bool slope = false;
        floor_hit(at, capsule.halfHeight + capsule.stepHeight, capsule.walkableNormal, true, &slope);
        return slope;
    };
    if (capsule.flatFoot && !rising) {
        const double segment = capsule.halfHeight - capsule.radius;
        Contacts contacts;
        std::size_t count = 0;
        query_capsule(target, capsule.radius, segment, &contacts, count, &nearby);
        std::optional<double> top;
        const bool slope = count && slope_under(target);
        for (const auto& c : std::span(contacts).first(count)) {
            if (!c.atFoot || c.unwalkable || c.faceY < levelNormal || c.normal.y <= 1e-4
                || c.faceDistance > capsule.radius - edgeTolerance
                || (slope && c.normal.y >= capsule.walkableNormal)) continue;
            top = std::max(top.value_or(c.pointY), c.pointY);
        }
        if (top) {
            // Crossing a riser sideways is a step, not a landing.
            if (*top > center.y - capsule.halfHeight + supportPadding &&
                (displacement.x != 0 || displacement.z != 0) &&
                !flat_floor(center - up * capsule.halfHeight, *top - supportPadding,
                            *top + supportPadding, capsule, nearby, false)) top.reset();
        }
        if (top) {
            auto landed = depenetrate({target.x, *top + capsule.halfHeight + separation, target.z}, capsule);
            const Vec3 feet = landed.center - up * capsule.halfHeight;
            const auto floor = flat_floor(feet, *top - supportPadding, *top + supportPadding,
                                          capsule, nearby, false);
            if (floor && !landed.hitCeiling) {
                landed.center.y = *floor + capsule.halfHeight + separation;
                if (!overlaps_capsule(landed.center, capsule.radius, segment)) {
                    landed.grounded = true;
                    landed.slideNormal = Vec3(0);
                    return landed;
                }
            }
        }
    }
    auto result = depenetrate(target, capsule, &nearby);
    const auto initial = result;
    const auto has_support = [&](Vec3 position, bool allowSlopeEdges = false) {
        Contacts contacts;
        std::size_t count = 0;
        query_capsule(position, capsule.radius + supportPadding, capsule.halfHeight - capsule.radius,
                      &contacts, count, &nearby);
        const auto touching = std::span(contacts).first(count);
        if (std::ranges::any_of(touching, [&](const Contact& c) { return c.supports(capsule); })) {
            return true;
        }
        // A sloped seam carries the foot while a walkable surface remains underneath.
        if (!capsule.flatFoot || !allowSlopeEdges || !std::ranges::any_of(touching, [&](const Contact& c) {
                return c.atFoot && !c.unwalkable && c.normal.y > 0
                    && c.faceY >= capsule.walkableNormal && c.faceY < levelNormal;
            })) return false;
        const double reach = capsule.halfHeight + capsule.stepHeight;
        return floor_hit(position, reach, capsule.walkableNormal, true) < reach;
    };
    const Vec3 horizontal(displacement.x, 0, displacement.z);
    const double distance = std::sqrt(square_length(horizontal));
    const auto floor_ahead = [&] {
        Vec3 origin = center + (horizontal / distance) * (capsule.radius + stepProbeAhead);
        const double feet = center.y - capsule.halfHeight;
        origin.y = feet + capsule.stepHeight;
        const double reach = capsule.stepHeight + stepProbeBelow;
        const double hit = floor_hit(origin, reach, capsule.walkableNormal, capsule.flatFoot);
        return hit < reach && origin.y - hit > feet + separation;
    };
    const double progress = dot(result.center - center, horizontal);
    bool stepped = false;
    // Try the lifted route when a narrow tread stops the capsule between floor probes.
    if (snapToGround && !rising && result.hitWall && distance > 1e-12
        && (progress < 0.25 * distance * distance
            || floor_ahead() || result.wallNormal.y > stepWallNormal)) {
        const auto lifted = depenetrate(center + up * capsule.stepHeight, capsule);
        if (!lifted.hitWall) {
            const auto advanced = depenetrate(lifted.center + horizontal, capsule);
            auto landed = snap_down(advanced.center, capsule, capsule.stepHeight, nearby);
            bool supported = landed.grounded && has_support(landed.center);
            // The rounded capsule can meet a tread before its foot contact can support it.
            // Rock beside the route is not a tread to climb.
            if (!supported && !advanced.hitWall && !advanced.hitCeiling && !landed.hitCeiling
                && floor_ahead()) {
                const Vec3 feet = advanced.center - up * capsule.halfHeight;
                const double low = center.y - capsule.halfHeight + separation;
                const double high = center.y - capsule.halfHeight + capsule.stepHeight;
                if (const auto floor = flat_floor(feet, low, high, capsule, nearby, true)) {
                    Vec3 flat = advanced.center;
                    flat.y = *floor + capsule.halfHeight + separation;
                    if (!overlaps_capsule(flat, capsule.radius, capsule.halfHeight - capsule.radius)) {
                        landed.center = flat;
                        supported = true;
                    }
                }
            }
            if (!advanced.hitCeiling && !landed.hitCeiling && supported
                && landed.center.y > center.y + separation
                && landed.center.y <= center.y + capsule.stepHeight + separation
                && dot(landed.center - center, horizontal) > progress) {
                result = landed;
                stepped = true;
            }
        }
    }
    if (!result.grounded && snapToGround && !rising) {
        const auto snapped = snap_down(result.center, capsule, capsule.stepHeight, nearby);
        if ((capsule.flatFoot ? !snapped.hitCeiling : snapped.grounded) && has_support(snapped.center, true)) {
            result = snapped;
        }
    }
    // Contacts used to resolve walls may no longer touch the settled capsule.
    result.grounded = stepped || (!rising && has_support(result.center, snapToGround));
    if (!rising && !stepped) {
        const Vec3 feet = result.center - up * capsule.halfHeight;
        const double low = snapToGround ? target.y - capsule.halfHeight - capsule.stepHeight
                                       : target.y - capsule.halfHeight;
        const double high = center.y - capsule.halfHeight + supportPadding;
        if (!result.grounded || (feet.y < high - supportPadding && (!capsule.flatFoot || !slope_under(result.center)))) {
            // A capsule already resting on a slope keeps its rounded contact height.
            if (const auto floor = flat_floor(feet, low, high, capsule, nearby, !capsule.flatFoot && !result.grounded)) {
                Vec3 supported = result.center;
                supported.y = *floor + capsule.halfHeight + separation;
                if ((!result.grounded || supported.y > result.center.y + separation) &&
                    !overlaps_capsule(supported, capsule.radius, capsule.halfHeight - capsule.radius)) {
                    result.center = supported;
                    result.grounded = true;
                }
            }
        }
    }
    if (stepped) {
        result.hitWall = false;
        result.wallNormal = Vec3(0);
    } else if (!result.hitWall) {
        result.hitWall = initial.hitWall;
        result.wallNormal = initial.wallNormal;
    }
    if (result.grounded) result.slideNormal = Vec3(0);
    return result;
}

}
