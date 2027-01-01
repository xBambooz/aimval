#include "av/render/static_map.hpp"

#include "map_data.hpp"
#include <engine/render/src/map_depth_layer.hpp>
#include "map_pvs.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <ranges>
#include <set>

namespace av {
namespace {

using namespace map_detail;
using Float3 = std::array<float, 3>;

constexpr float bin_size = 4;
constexpr float eye_height = 1.6f;
constexpr float headroom = 1.7f;
constexpr float floor_slope = .7f;

struct Triangle {
    Float3 a;
    Float3 b;
    Float3 c;
};

struct Hit {
    float y{};
    bool floor{};
};

class FloorGrid {
public:
    explicit FloorGrid(const Geometry& geometry)
    {
        lo_ = {1e30f, 1e30f};
        std::array<float, 2> hi{-1e30f, -1e30f};
        for (const auto& vertex : geometry.vertices) {
            lo_[0] = std::min(lo_[0], vertex.surface.position[0]);
            lo_[1] = std::min(lo_[1], vertex.surface.position[2]);
            hi[0] = std::max(hi[0], vertex.surface.position[0]);
            hi[1] = std::max(hi[1], vertex.surface.position[2]);
        }
        width_ = static_cast<int>((hi[0] - lo_[0]) / bin_size) + 1;
        depth_ = static_cast<int>((hi[1] - lo_[1]) / bin_size) + 1;
        bins_.resize(static_cast<std::size_t>(width_) * depth_);
        for (std::size_t i = 0; i + 2 < geometry.indices.size(); i += 3) {
            const auto position = [&](std::size_t k) {
                return geometry.vertices[geometry.indices[i + k]].surface.position;
            };
            const Triangle triangle{position(0), position(1), position(2)};
            const auto index = static_cast<unsigned>(triangles_.size());
            triangles_.push_back(triangle);
            const auto low = [&](unsigned axis) {
                return std::min({triangle.a[axis], triangle.b[axis], triangle.c[axis]});
            };
            const auto high = [&](unsigned axis) {
                return std::max({triangle.a[axis], triangle.b[axis], triangle.c[axis]});
            };
            for (int z = cell(low(2), lo_[1], depth_); z <= cell(high(2), lo_[1], depth_); ++z) {
                for (int x = cell(low(0), lo_[0], width_); x <= cell(high(0), lo_[0], width_);
                     ++x) {
                    bins_[static_cast<std::size_t>(z) * width_ + x].push_back(index);
                }
            }
        }
    }

    // Every surface crossing the vertical line through (x, z), floors flagged by slope.
    [[nodiscard]] std::vector<Hit> cast(float x, float z) const
    {
        std::vector<Hit> hits;
        const int bx = cell(x, lo_[0], width_);
        const int bz = cell(z, lo_[1], depth_);
        for (const auto index : bins_[static_cast<std::size_t>(bz) * width_ + bx]) {
            const auto& t = triangles_[index];
            const float d = (t.b[2] - t.c[2]) * (t.a[0] - t.c[0]) +
                            (t.c[0] - t.b[0]) * (t.a[2] - t.c[2]);
            if (std::abs(d) < 1e-9f) {
                continue;
            }
            const float u = ((t.b[2] - t.c[2]) * (x - t.c[0]) +
                             (t.c[0] - t.b[0]) * (z - t.c[2])) / d;
            const float v = ((t.c[2] - t.a[2]) * (x - t.c[0]) +
                             (t.a[0] - t.c[0]) * (z - t.c[2])) / d;
            if (u < 0 || v < 0 || u + v > 1) {
                continue;
            }
            const std::array e1{t.b[0] - t.a[0], t.b[1] - t.a[1], t.b[2] - t.a[2]};
            const std::array e2{t.c[0] - t.a[0], t.c[1] - t.a[1], t.c[2] - t.a[2]};
            const std::array n{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                               e1[0] * e2[1] - e1[1] * e2[0]};
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            hits.push_back({u * t.a[1] + v * t.b[1] + (1 - u - v) * t.c[1],
                            length > 0 && std::abs(n[1]) / length > floor_slope});
        }
        return hits;
    }

    [[nodiscard]] bool contains(float x, float z) const
    {
        return x >= lo_[0] && z >= lo_[1] && x < lo_[0] + width_ * bin_size &&
               z < lo_[1] + depth_ * bin_size;
    }

private:
    static int cell(float value, float origin, int count)
    {
        return std::clamp(static_cast<int>(std::floor((value - origin) / bin_size)), 0, count - 1);
    }

    std::array<float, 2> lo_{};
    int width_{};
    int depth_{};
    std::vector<Triangle> triangles_;
    std::vector<std::vector<unsigned>> bins_;
};

}

std::vector<std::array<float, 3>> sample_pvs_eyes(const std::filesystem::path& path,
                                                   unsigned count)
{
    const auto id = path.stem().string();
    const auto pack = assets::read_pack(path);
    const auto lightmap = map_json(pack, id + ".lightmaps.json");
    const auto pvs_data = map_json(pack, id + ".pvs.json");
    const auto geometry = build_geometry(pack.scene, lightmap, pvs_data);
    const Pvs pvs(pvs_data);
    // Only interior cells: the eight horizontal neighbours are baked too, so the sample is
    // not decided by the one cell dilation at the edge of the baked region.
    const auto all_keys = pvs.keys();
    const std::set<std::array<int, 3>> baked(all_keys.begin(), all_keys.end());
    std::vector<std::array<int, 3>> keys;
    for (const auto& key : all_keys) {
        bool interior = true;
        for (int x = -1; x <= 1 && interior; ++x) {
            for (int z = -1; z <= 1 && interior; ++z) {
                interior = baked.contains({key[0] + x, key[1], key[2] + z});
            }
        }
        if (interior) {
            keys.push_back(key);
        }
    }
    const FloorGrid grid(geometry);
    std::mt19937 random(0x5eed);
    std::vector<Float3> result;
    for (unsigned attempt = 0; attempt < count * 400 && result.size() < count; ++attempt) {
        if (keys.empty()) {
            break;
        }
        const auto& key = keys[random() % keys.size()];
        const auto unit = [&] { return static_cast<float>(random() % 10000) / 10000; };
        const float x = (static_cast<float>(key[0]) + unit()) * pvs.cell();
        const float z = (static_cast<float>(key[2]) + unit()) * pvs.cell();
        if (!grid.contains(x, z)) {
            continue;
        }
        const float low = static_cast<float>(key[1]) * pvs.layer() + pvs.eye_offset();
        const float high = low + pvs.layer();
        const auto hits = grid.cast(x, z);
        float best = -1e30f;
        for (const auto& hit : hits) {
            const float eye = hit.y + eye_height;
            if (!hit.floor || eye < low || eye >= high || hit.y <= best) {
                continue;
            }
            const bool blocked = std::ranges::any_of(hits, [&](const Hit& other) {
                return other.y > hit.y + .1f && other.y < hit.y + headroom;
            });
            if (!blocked) {
                best = hit.y;
            }
        }
        if (best > -1e29f) {
            result.push_back({x, best + eye_height, z});
        }
    }
    return result;
}


std::string audit_map_overlaps(const std::filesystem::path& path, std::string_view source_filter)
{
    const auto id = path.stem().string();
    const auto pack = assets::read_pack(path);
    const auto lightmap = map_json(pack, id + ".lightmaps.json");
    const auto pvs_data = map_json(pack, id + ".pvs.json");
    std::vector<std::pair<unsigned, std::string>> sources;
    const auto geometry = build_geometry(pack.scene, lightmap, pvs_data, true,
                                         optional_map_json(pack, id + ".detail.json"),
                                         optional_map_json(pack, id + ".vcolors.json"),
                                         optional_map_json(pack, id + ".paint.json"),
                                         source_filter.empty() ? nullptr : &sources);
    std::vector<bool> source_matches(sources.size());
    for (const auto part : source_filter | std::views::split(',')) {
        const std::string_view token(part.begin(), part.end());
        if (token.empty()) continue;
        for (std::size_t i = 0; i < sources.size(); ++i) {
            if (sources[i].second.find(token) != std::string::npos) source_matches[i] = true;
        }
    }
    struct Tri {
        Float3 a, b, c, n;
        float d;
        unsigned batch;
        float area;
        unsigned source;
    };
    std::vector<Tri> tris;
    unsigned source = 0;
    for (unsigned b = 0; b < geometry.batches.size(); ++b) {
        const auto& batch = geometry.batches[b];
        for (unsigned i = batch.start; i + 2 < batch.start + batch.count; i += 3) {
            const auto p = [&](unsigned k) { return geometry.vertices[geometry.indices[i + k]].surface.position; };
            while (source + 1 < sources.size() && sources[source + 1].first <= i) ++source;
            Tri t{p(0), p(1), p(2), {}, 0, b, 0, source};
            const std::array e1{t.b[0] - t.a[0], t.b[1] - t.a[1], t.b[2] - t.a[2]};
            const std::array e2{t.c[0] - t.a[0], t.c[1] - t.a[1], t.c[2] - t.a[2]};
            Float3 n{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                     e1[0] * e2[1] - e1[1] * e2[0]};
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len < 1e-8f) continue;
            t.area = len / 2;
            for (auto& v : n) v /= len;
            t.n = n;
            t.d = n[0] * t.a[0] + n[1] * t.a[1] + n[2] * t.a[2];
            tris.push_back(t);
        }
    }
    constexpr float cell = 3;
    std::map<std::array<int, 3>, std::vector<unsigned>> grid;
    const auto key = [&](const Float3& p) {
        return std::array<int, 3>{static_cast<int>(std::floor(p[0] / cell)),
                                  static_cast<int>(std::floor(p[1] / cell)),
                                  static_cast<int>(std::floor(p[2] / cell))};
    };
    const auto centroid = [](const Tri& t) {
        return Float3{(t.a[0] + t.b[0] + t.c[0]) / 3, (t.a[1] + t.b[1] + t.c[1]) / 3,
                      (t.a[2] + t.b[2] + t.c[2]) / 3};
    };
    for (unsigned i = 0; i < tris.size(); ++i) grid[key(centroid(tris[i]))].push_back(i);
    // Centroid of one triangle inside the other, measured in the other's plane.
    const auto inside = [](const Tri& t, const Float3& p) {
        const auto sub = [](const Float3& x, const Float3& y) {
            return Float3{x[0] - y[0], x[1] - y[1], x[2] - y[2]};
        };
        const auto cross = [](const Float3& x, const Float3& y) {
            return Float3{x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2],
                          x[0] * y[1] - x[1] * y[0]};
        };
        const auto dot = [](const Float3& x, const Float3& y) {
            return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
        };
        const auto s0 = dot(cross(sub(t.b, t.a), sub(p, t.a)), t.n);
        const auto s1 = dot(cross(sub(t.c, t.b), sub(p, t.b)), t.n);
        const auto s2 = dot(cross(sub(t.a, t.c), sub(p, t.c)), t.n);
        return (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
    };
    unsigned exact = 0, near_pairs = 0, same_material = 0, flat_close = 0;
    unsigned coplanar = 0, tied_before = 0, tied_after = 0;
    std::map<std::pair<std::string, std::string>, unsigned> by_material;
    std::vector<std::string> samples;
    std::map<std::pair<unsigned, unsigned>, std::pair<float, std::string>> source_pairs;
    const auto material_alpha = [&](unsigned batch) {
        const auto m = geometry.batches[batch].material;
        return m < pack.scene.materials.size() ? pack.scene.materials[m].alpha_mode
                                               : assets::AlphaMode::opaque;
    };
    const auto material_name = [&](unsigned batch) {
        const auto m = geometry.batches[batch].material;
        return m < pack.scene.materials.size() ? pack.scene.materials[m].name : std::string("?");
    };
    for (unsigned i = 0; i < tris.size(); ++i) {
        const auto& t = tris[i];
        const auto c = centroid(t);
        const auto k = key(c);
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dz = -1; dz <= 1; ++dz) {
                    const auto found = grid.find({k[0] + dx, k[1] + dy, k[2] + dz});
                    if (found == grid.end()) continue;
                    for (const auto j : found->second) {
                        if (j <= i) continue;
                        const auto& o = tris[j];
                        const bool selected = !sources.empty() &&
                            (source_matches[t.source] || source_matches[o.source]);
                        if (o.batch == t.batch && (!selected || o.source == t.source)) continue;
                        const float dotn = t.n[0] * o.n[0] + t.n[1] * o.n[1] + t.n[2] * o.n[2];
                        if (dotn < .9995f) continue;
                        const auto oc = centroid(o);
                        const float dist = std::abs(t.n[0] * oc[0] + t.n[1] * oc[1] + t.n[2] * oc[2] - t.d);
                        if (dist > .02f) continue;
                        if (!inside(t, oc) && !inside(o, c)) continue;
                        const auto ma = material_name(t.batch);
                        const auto mb = material_name(o.batch);
                        if (selected) {
                            auto [it, inserted] = source_pairs.try_emplace(std::minmax(t.source, o.source));
                            auto& [gap, line] = it->second;
                            if (inserted || dist < gap) {
                                const auto& a = geometry.batches[t.batch];
                                const auto& b = geometry.batches[o.batch];
                                char detail[200];
                                std::snprintf(detail, sizeof detail,
                                    " at (%.3f %.3f %.3f), gap %.4f m, bias %u/%u vs %u/%u",
                                    c[0], c[1], c[2], dist, a.depth, a.slope, b.depth, b.slope);
                                gap = dist;
                                line = sources[t.source].second + " | " + ma + " vs " +
                                       sources[o.source].second + " | " + mb + detail;
                            }
                        }
                        if (o.batch == t.batch) continue;
                        (dist < .002f ? exact : near_pairs)++;
                        if (dist < .0015f && std::abs(t.n[1]) > .9f) ++flat_close;
                        if (ma == mb) ++same_material;
                        // A pair ties in the depth test when both sit on the same plane within
                        // 4 mm and share a depth layer. Two blended layers never write depth.
                        if (dist < .004f) {
                            ++coplanar;
                            const auto am = surface_alpha(ma, material_alpha(t.batch));
                            const auto bm = surface_alpha(mb, material_alpha(o.batch));
                            const bool both_blend = am == assets::AlphaMode::blend &&
                                                    bm == assets::AlphaMode::blend;
                            if (!both_blend && legacy_depth_state(ma) == legacy_depth_state(mb))
                                ++tied_before;
                            const auto& a = geometry.batches[t.batch];
                            const auto& b = geometry.batches[o.batch];
                            if (!both_blend && a.depth == b.depth && a.slope == b.slope) {
                                ++tied_after;
                                ++by_material[{std::min(ma, mb), std::max(ma, mb)}];
                            }
                        }
                        if (samples.size() < 12 && dist < .002f) {
                            char text[200];
                            std::snprintf(text, sizeof text, "  at (%.2f %.2f %.2f) %s vs %s",
                                          c[0], c[1], c[2], ma.c_str(), mb.c_str());
                            samples.push_back(text);
                        }
                    }
                }
    }
    std::string report = id + ": triangles " + std::to_string(tris.size()) + ", exact coplanar pairs " +
                         std::to_string(exact) + ", within 2 cm " + std::to_string(near_pairs) +
                         ", same material " + std::to_string(same_material) +
                         ", flat pairs under 1.5 mm " + std::to_string(flat_close) +
                         "\n  coplanar within 4 mm " + std::to_string(coplanar) +
                         ", tied in depth before " + std::to_string(tied_before) +
                         ", tied now " + std::to_string(tied_after) + "\n";
    std::vector<std::pair<unsigned, std::pair<std::string, std::string>>> top;
    for (const auto& [names, count] : by_material) top.push_back({count, names});
    std::ranges::sort(top, std::greater{});
    for (std::size_t i = 0; i < std::min<std::size_t>(top.size(), 40); ++i) {
        report += "  " + std::to_string(top[i].first) + " x " + top[i].second.first + " | " + top[i].second.second + "\n";
    }
    for (const auto& line : samples) report += line + "\n";
    for (const auto& [pair, sample] : source_pairs) report += "  " + sample.second + "\n";
    return report;
}

}
