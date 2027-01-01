// Millions of small steps per map. Unoptimized, they add over a minute to a Debug map load.
#pragma runtime_checks("", off)
#pragma optimize("gt", on)

#include "map_overlap.hpp"

#include <engine/render/src/map_depth_layer.hpp>

#include <algorithm>
#include <cmath>
#include <execution>
#include <map>
#include <ranges>

namespace av::map_detail {
namespace {

using Float3 = std::array<float, 3>;

Float3 sub(const Float3& a, const Float3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Float3 add(const Float3& a, const Float3& b, float scale)
{
    return {a[0] + b[0] * scale, a[1] + b[1] * scale, a[2] + b[2] * scale};
}
float dot(const Float3& a, const Float3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Float3 cross(const Float3& a, const Float3& b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

constexpr float min_area = 1e-4f;
// Closer surfaces count as one plane, where only layers and material names can pick a winner.
constexpr float tie_gap = 0.0002f;
constexpr float cell_size = 1.0f;
// The center of a triangle and a point towards each corner.
constexpr float samples[4][2]{{1 / 3.f, 1 / 3.f}, {1 / 6.f, 1 / 6.f},
                              {2 / 3.f, 1 / 6.f}, {1 / 6.f, 2 / 3.f}};
constexpr float normal_bins = 4.0f;
constexpr float normal_slack = 0.02f;
// Depth steps between two surfaces with a real gap. One step can be lost to interpolation.
constexpr int front_steps = 2;
// One whole layer, with its slope bias, is enough to separate two surfaces on one plane.
constexpr int tie_steps = depth_sub_count;
// Coplanar pieces that only their layer separates.
constexpr int layer_steps = 4;

struct Triangle {
    Float3 a, ab, ac, normal;
    float area{};
    unsigned batch{};
    unsigned layer{};
};

struct CellEntry {
    std::uint64_t key;
    unsigned triangle;
    auto operator<=>(const CellEntry&) const = default;
};

std::uint64_t cell_key(const std::array<int, 3>& cell, const std::array<int, 3>& bin)
{
    std::uint64_t key = 0;
    for (const int value : cell) key = key << 16 | static_cast<std::uint16_t>(value);
    for (const int value : bin) key = key << 4 | static_cast<unsigned>(value + 4);
    return key;
}

int cell_of(float value) { return static_cast<int>(std::floor(value / cell_size)); }
int bin_of(float value) { return static_cast<int>(std::lround(value * normal_bins)); }

struct Vote {
    unsigned a;
    unsigned b;
    float a_front;
    float b_front;
    float tie;
    // Part of the tie area where one side is on a higher layer.
    float a_layer;
    float b_layer;
};

// The front batch must draw at least `steps` depth states above the back batch.
struct Order {
    unsigned back;
    unsigned front;
    int steps;
    float area;
    bool fallback{};
};

struct Overlaps {
    std::vector<Vote> votes;
    // Area of each batch that a surface of a lower name layer hides.
    std::vector<float> covered;
};

Overlaps find_overlaps(const std::vector<Triangle>& triangles, const std::vector<int>& states)
{
    // Only cells that hold a sample are ever looked up. Walking those instead of the whole box
    // keeps a kilometer of backdrop from visiting billions of empty cells.
    using Cell = std::array<int, 3>;
    std::vector<Cell> cells;
    cells.reserve(triangles.size());
    for (const auto& t : triangles) {
        for (const auto& sample : samples) {
            const auto point = add(add(t.a, t.ab, sample[0]), t.ac, sample[1]);
            const Cell cell{cell_of(point[0]), cell_of(point[1]), cell_of(point[2])};
            if (cells.empty() || cells.back() != cell) cells.push_back(cell);
        }
    }
    // Plain pointers skip the checked iterators of a Debug build.
    const auto* const first_cell = cells.data();
    std::sort(std::execution::par, cells.data(), cells.data() + cells.size());
    const auto* const last_cell = std::unique(cells.data(), cells.data() + cells.size());

    constexpr std::size_t group = 256;
    std::vector<std::size_t> groups;
    for (std::size_t i = 0; i < triangles.size(); i += group) groups.push_back(i);
    std::vector<std::vector<CellEntry>> found(groups.size());
    std::for_each(std::execution::par, groups.begin(), groups.end(), [&](std::size_t start) {
        auto& part = found[start / group];
        const auto end = std::min(triangles.size(), start + group);
        for (auto id = start; id < end; ++id) {
            const auto& t = triangles[id];
            Cell low;
            Cell high;
            for (int axis = 0; axis < 3; ++axis) {
                const auto [least, most] = std::minmax({t.a[axis], t.a[axis] + t.ab[axis],
                                                        t.a[axis] + t.ac[axis]});
                low[axis] = cell_of(least - depth_overlap_gap);
                high[axis] = cell_of(most + depth_overlap_gap);
            }
            const std::array bin{bin_of(t.normal[0]), bin_of(t.normal[1]), bin_of(t.normal[2])};
            const float reach = depth_overlap_gap + cell_size * 0.5f * (std::abs(t.normal[0]) +
                                                                        std::abs(t.normal[1]) +
                                                                        std::abs(t.normal[2]));
            const auto visit = [&](const Cell& cell) {
                const Float3 center{(cell[0] + 0.5f) * cell_size, (cell[1] + 0.5f) * cell_size,
                                    (cell[2] + 0.5f) * cell_size};
                if (std::abs(dot(sub(center, t.a), t.normal)) <= reach) {
                    part.push_back({cell_key(cell, bin), static_cast<unsigned>(id)});
                }
            };
            const auto size = [&](int axis) { return double(high[axis]) - low[axis] + 1; };
            if (size(0) * size(1) * size(2) <= 512) {
                for (int x = low[0]; x <= high[0]; ++x) {
                    for (int y = low[1]; y <= high[1]; ++y) {
                        for (int z = low[2]; z <= high[2]; ++z) visit({x, y, z});
                    }
                }
                continue;
            }
            // The cells are sorted, so jump over each row that lies outside the box.
            for (auto it = std::lower_bound(first_cell, last_cell, low);
                 it != last_cell && (*it)[0] <= high[0];) {
                const auto [x, y, z] = *it;
                if (y > high[1]) {
                    it = std::lower_bound(it, last_cell, Cell{x + 1, low[1], low[2]});
                } else if (y < low[1]) {
                    it = std::lower_bound(it, last_cell, Cell{x, low[1], low[2]});
                } else if (z > high[2]) {
                    it = std::lower_bound(it, last_cell, Cell{x, y + 1, low[2]});
                } else if (z < low[2]) {
                    it = std::lower_bound(it, last_cell, Cell{x, y, low[2]});
                } else {
                    visit(*it++);
                }
            }
        }
    });
    std::vector<CellEntry> entries;
    std::size_t entry_count = 0;
    for (const auto& part : found) entry_count += part.size();
    entries.reserve(entry_count);
    for (auto& part : found) {
        entries.insert(entries.end(), part.begin(), part.end());
        part = {};
    }
    const auto* const first = entries.data();
    const auto* const last = first + entries.size();
    std::sort(std::execution::par, entries.data(), entries.data() + entries.size());

    constexpr std::size_t chunk = 4096;
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < triangles.size(); i += chunk) starts.push_back(i);
    std::vector<std::vector<Vote>> parts(starts.size());
    std::vector<std::map<unsigned, float>> hidden(starts.size());
    const auto layer = [&](const Triangle& t) { return states[t.batch] / int{depth_sub_count}; };
    std::for_each(std::execution::par, starts.begin(), starts.end(), [&](std::size_t start) {
        std::map<std::pair<unsigned, unsigned>, Vote> votes;
        const auto end = std::min(triangles.size(), start + chunk);
        for (auto id = start; id < end; ++id) {
            const auto& t = triangles[id];
            std::array<std::array<int, 2>, 3> bins;
            for (int axis = 0; axis < 3; ++axis) {
                bins[axis] = {bin_of(t.normal[axis] - normal_slack),
                              bin_of(t.normal[axis] + normal_slack)};
            }
            for (const auto& sample : samples) {
                bool covered = false;
                const auto point = add(add(t.a, t.ab, sample[0]), t.ac, sample[1]);
                const std::array cell{cell_of(point[0]), cell_of(point[1]), cell_of(point[2])};
                for (int x = bins[0][0]; x <= bins[0][1]; ++x) {
                    for (int y = bins[1][0]; y <= bins[1][1]; ++y) {
                        for (int z = bins[2][0]; z <= bins[2][1]; ++z) {
                            const auto key = cell_key(cell, {x, y, z});
                            for (auto it = std::lower_bound(first, last, CellEntry{key, 0});
                                 it != last && it->key == key; ++it) {
                                const auto& other = triangles[it->triangle];
                                if (other.batch == t.batch ||
                                    dot(other.normal, t.normal) < 0.9998f) continue;
                                const auto offset = sub(point, other.a);
                                const float height = dot(offset, other.normal);
                                if (std::abs(height) > depth_overlap_gap) continue;
                                const auto normal = cross(other.ab, other.ac);
                                const float scale = 1 / dot(normal, normal);
                                const float u = dot(cross(offset, other.ac), normal) * scale;
                                const float v = dot(cross(other.ab, offset), normal) * scale;
                                if (u < 0 || v < 0 || u + v > 1) continue;
                                const auto [a, b] = std::minmax(t.batch, other.batch);
                                auto& vote = votes.try_emplace({a, b}, Vote{a, b}).first->second;
                                const float area = std::min(t.area / 4, other.area);
                                (std::abs(height) < tie_gap ? vote.tie
                                 : (height > 0) == (t.batch == a) ? vote.a_front
                                                                  : vote.b_front) += area;
                                if (std::abs(height) < tie_gap && t.layer != other.layer) {
                                    ((t.layer > other.layer) == (t.batch == a)
                                         ? vote.a_layer : vote.b_layer) += area;
                                }
                                covered |= height <= -tie_gap && layer(other) < layer(t);
                            }
                        }
                    }
                }
                if (covered) hidden[start / chunk][t.batch] += t.area / 4;
            }
        }
        auto& part = parts[start / chunk];
        for (const auto& entry : votes) part.push_back(entry.second);
    });
    std::map<std::pair<unsigned, unsigned>, Vote> merged;
    for (const auto& part : parts) {
        for (const auto& vote : part) {
            auto& total = merged.try_emplace({vote.a, vote.b}, Vote{vote.a, vote.b}).first->second;
            total.a_front += vote.a_front;
            total.b_front += vote.b_front;
            total.tie += vote.tie;
            total.a_layer += vote.a_layer;
            total.b_layer += vote.b_layer;
        }
    }
    Overlaps result;
    for (const auto& entry : merged) result.votes.push_back(entry.second);
    result.covered.resize(states.size());
    for (const auto& part : hidden) {
        for (const auto& [batch, area] : part) result.covered[batch] += area;
    }
    return result;
}

}

std::vector<OpenEdges> find_open_edges(const assets::Mesh& mesh)
{
    struct Point {
        Float3 position;
        unsigned primitive;
        unsigned vertex;
        auto operator<=>(const Point&) const = default;
    };
    struct Edge {
        std::uint64_t key;
        unsigned primitive;
        std::array<unsigned, 3> corners;
    };
    const auto& primitives = mesh.primitives;
    std::vector<Point> points;
    std::vector<std::vector<unsigned>> places(primitives.size());
    std::vector<OpenEdges> result(primitives.size());
    for (unsigned p = 0; p < primitives.size(); ++p) {
        const auto& vertices = primitives[p].vertices;
        for (unsigned v = 0; v < vertices.size(); ++v) {
            points.push_back({vertices[v].position, p, v});
        }
        places[p].resize(vertices.size());
        result[p].weld.resize(vertices.size());
    }
    std::sort(points.data(), points.data() + points.size());
    unsigned place = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& at = points[i];
        const bool same = i && at.position == points[i - 1].position;
        if (!same) place = static_cast<unsigned>(i);
        places[at.primitive][at.vertex] = place;
        result[at.primitive].weld[at.vertex] = same && at.primitive == points[i - 1].primitive
            ? result[at.primitive].weld[points[i - 1].vertex] : at.vertex;
    }
    std::vector<Edge> edges;
    for (unsigned p = 0; p < primitives.size(); ++p) {
        const auto& indices = primitives[p].indices;
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            std::array<unsigned, 3> corner;
            for (int c = 0; c < 3; ++c) corner[c] = result[p].weld[indices[i + c]];
            if (corner[0] == corner[1] || corner[1] == corner[2] || corner[2] == corner[0]) continue;
            for (int c = 0; c < 3; ++c) {
                const auto a = corner[c];
                const auto b = corner[(c + 1) % 3];
                const auto [low, high] = std::minmax(places[p][a], places[p][b]);
                edges.push_back({std::uint64_t{low} << 32 | high, p, {a, b, corner[(c + 2) % 3]}});
            }
        }
    }
    std::sort(edges.data(), edges.data() + edges.size(),
              [](const Edge& a, const Edge& b) { return a.key < b.key; });
    for (std::size_t i = 0; i < edges.size();) {
        auto next = i + 1;
        while (next < edges.size() && edges[next].key == edges[i].key) ++next;
        if (next == i + 1) result[edges[i].primitive].edges.push_back(edges[i].corners);
        i = next;
    }
    return result;
}

void extend_open_edges(std::span<Geometry::Vertex> vertices, const OpenEdges& open)
{
    if (open.edges.empty()) return;
    std::vector<Float3> moves(vertices.size());
    for (const auto& [a, b, c] : open.edges) {
        const auto& start = vertices[a].surface.position;
        const auto edge = sub(vertices[b].surface.position, start);
        const auto back = sub(start, vertices[c].surface.position);
        const float length = dot(edge, edge);
        if (length <= 0) continue;
        const auto out = add(back, edge, -dot(back, edge) / length);
        const float height = std::sqrt(dot(out, out));
        // A sliver has no reliable outward direction.
        if (height < seam_overlap) continue;
        const auto direction = add({}, out, 1 / height);
        for (const auto corner : {a, b}) {
            auto& move = moves[corner];
            move = add(move, direction, std::max(0.f, seam_overlap - dot(move, direction)));
        }
    }
    for (auto& move : moves) {
        const float length = std::sqrt(dot(move, move));
        if (length > 2 * seam_overlap) move = add({}, move, 2 * seam_overlap / length);
    }
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        auto& position = vertices[i].surface.position;
        position = add(position, moves[open.weld[i]], 1);
    }
}

void order_overlaps(Geometry& geometry, const assets::Scene& scene)
{
    auto& batches = geometry.batches;
    std::vector<int> states;
    for (const auto& batch : batches) {
        const auto material = batch.material < scene.materials.size()
            ? scene.materials[batch.material] : assets::Material{};
        states.push_back(static_cast<int>(depth_state(material.name, material.alpha_mode,
                                                      static_cast<unsigned>(batch.atlas + 1))));
    }
    std::vector<float> areas(batches.size());
    std::vector<Triangle> triangles;
    triangles.reserve(geometry.indices.size() / 3);
    for (unsigned id = 0; id < batches.size(); ++id) {
        const auto& batch = batches[id];
        for (auto i = batch.start; i + 2 < batch.start + batch.count; i += 3) {
            const auto corner = [&](unsigned c) {
                return geometry.vertices[geometry.indices[i + c]].surface.position;
            };
            Triangle t{corner(0), sub(corner(1), corner(0)), sub(corner(2), corner(0)), {}, 0, id,
                       geometry.layers[geometry.indices[i]]};
            const auto normal = cross(t.ab, t.ac);
            const float length = std::sqrt(dot(normal, normal));
            t.area = length / 2;
            if (!(t.area >= min_area)) continue;
            t.normal = add({}, normal, 1 / length);
            areas[id] += t.area;
            triangles.push_back(t);
        }
    }

    std::vector<Order> orders;
    const auto overlaps = find_overlaps(triangles, states);
    // Some decals and floor paint sit just behind their floor and only show because their name
    // lifts them. Geometry would hide most of such a batch, so its name keeps the order.
    const auto lifted = [&](unsigned batch) {
        return overlaps.covered[batch] > areas[batch] / 2;
    };
    for (const auto& vote : overlaps.votes) {
        const bool a_wins = vote.a_front >= vote.b_front;
        const float gap_area = std::abs(vote.a_front - vote.b_front);
        auto back = a_wins ? vote.b : vote.a;
        auto front = a_wins ? vote.a : vote.b;
        const int named = states[front] - states[back];
        constexpr int sub = depth_sub_count;
        const bool below = states[front] / sub < states[back] / sub;
        if (gap_area > 0 && below && lifted(back)) {
            orders.push_back({front, back, std::min(-named, tie_steps), gap_area});
        } else if (gap_area > 0 && (named >= 0 || gap_area >= vote.tie)) {
            orders.push_back({back, front, vote.tie > 0 ? std::clamp(named, front_steps, tie_steps)
                                                        : front_steps, gap_area});
        } else if (vote.a_layer != vote.b_layer) {
            const bool a_above = vote.a_layer > vote.b_layer;
            back = a_above ? vote.b : vote.a;
            front = a_above ? vote.a : vote.b;
            orders.push_back({back, front, std::clamp(states[front] - states[back], layer_steps,
                                                      tie_steps), vote.tie});
        } else if (vote.tie > 0 && named != 0) {
            if (named < 0) std::swap(back, front);
            orders.push_back({back, front, std::min(std::abs(named), tie_steps), vote.tie});
        }
    }
    // Resolve geometry and material orders by area before adding stable draw-order ties.
    // An order that would close a circle is dropped.
    std::ranges::stable_sort(orders, std::ranges::greater{}, [](const Order& order) {
        return std::pair{!order.fallback, order.area};
    });
    std::vector<std::vector<unsigned>> fronts(batches.size());
    std::vector<unsigned> seen(batches.size());
    std::vector<unsigned> pending;
    unsigned stamp = 0;
    std::erase_if(orders, [&](const Order& order) {
        ++stamp;
        pending.assign(1, order.front);
        seen[order.front] = stamp;
        while (!pending.empty()) {
            const auto at = pending.back();
            pending.pop_back();
            if (at == order.back) return true;
            for (const auto next : fronts[at]) {
                if (seen[next] != stamp) {
                    seen[next] = stamp;
                    pending.push_back(next);
                }
            }
        }
        fronts[order.back].push_back(order.front);
        return false;
    });
    // A slope bias pulls a surface through the edges of its neighbors, so never add one. A back
    // gives its slope up instead when the front has less.
    std::vector<unsigned> slopes;
    for (const int state : states) slopes.push_back(state / depth_sub_count);
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& order : orders) {
            if (slopes[order.back] > slopes[order.front]) {
                slopes[order.back] = slopes[order.front];
                changed = true;
            }
        }
    }
    // Lower the backs first so the bias stays small, then raise the fronts that still need it.
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& order : orders) {
            const int limit = std::max(0, states[order.front] - order.steps);
            if (states[order.back] > limit) states[order.back] = limit, changed = true;
        }
    }
    constexpr int top = depth_state_count - 1;
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& order : orders) {
            const int least = std::min(top, states[order.back] + order.steps);
            if (states[order.front] < least) states[order.front] = least, changed = true;
        }
    }
    for (unsigned i = 0; i < batches.size(); ++i) {
        batches[i].depth = static_cast<unsigned>(states[i]);
        batches[i].slope = slopes[i];
    }
}

}
