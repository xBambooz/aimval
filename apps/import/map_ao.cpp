#include "map_ao.hpp"

#include "src/map_data.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace av::import {
namespace {

using nlohmann::json;

struct Vec3 {
    float x{}, y{}, z{};
};

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 normalize(Vec3 a)
{
    const float len = length(a);
    return len > 1e-12f ? a * (1.0f / len) : Vec3{};
}

bool finite(Vec3 a)
{
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
}

struct RawTri {
    Vec3 v0, v1, v2;
    Vec3 centroid;
};

struct BvhNode {
    Vec3 min, max;
    std::uint32_t left{};
    std::uint32_t right{};
    std::uint32_t begin{};
    std::uint32_t count{};
};

class Bvh {
public:
    void build(std::vector<RawTri> tris)
    {
        triangles_ = std::move(tris);
        if (triangles_.empty()) {
            return;
        }
        order_.resize(triangles_.size());
        for (std::uint32_t i = 0; i < triangles_.size(); ++i) {
            order_[i] = i;
        }
        nodes_.reserve(triangles_.size() / 2);
        build_node(0, static_cast<std::uint32_t>(triangles_.size()));
    }

    [[nodiscard]] float hit_distance(Vec3 origin, Vec3 direction, float reach) const
    {
        if (nodes_.empty()) {
            return reach;
        }
        const float origins[]{origin.x, origin.y, origin.z};
        const float directions[]{direction.x, direction.y, direction.z};
        const float inverse[]{1.0f / direction.x, 1.0f / direction.y, 1.0f / direction.z};
        std::array<std::uint32_t, 64> stack;
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const auto& node = nodes_[stack[--top]];
            float tmin = 0.0f;
            float tmax = reach;
            bool hit = true;
            for (int axis = 0; axis < 3; ++axis) {
                const float o = origins[axis];
                const float lo = axis == 0 ? node.min.x : axis == 1 ? node.min.y : node.min.z;
                const float hi = axis == 0 ? node.max.x : axis == 1 ? node.max.y : node.max.z;
                if (std::abs(directions[axis]) < 1e-12f) {
                    if (o < lo || o > hi) {
                        hit = false;
                        break;
                    }
                    continue;
                }
                float t0 = (lo - o) * inverse[axis];
                float t1 = (hi - o) * inverse[axis];
                if (t0 > t1) {
                    std::swap(t0, t1);
                }
                tmin = std::max(tmin, t0);
                tmax = std::min(tmax, t1);
                if (tmin > tmax) {
                    hit = false;
                    break;
                }
            }
            if (!hit) {
                continue;
            }
            if (node.count > 0) {
                for (std::uint32_t i = 0; i < node.count; ++i) {
                    const auto& tri = triangles_[order_[node.begin + i]];
                    const Vec3 e1 = tri.v1 - tri.v0;
                    const Vec3 e2 = tri.v2 - tri.v0;
                    const Vec3 pvec = cross(direction, e2);
                    const float det = dot(e1, pvec);
                    // Backfaces of overlapping render layers can sit just above a wall
                    // and otherwise darken its entire face.
                    if (det < 1e-9f) {
                        continue;
                    }
                    const float inv_det = 1.0f / det;
                    const Vec3 tvec = origin - tri.v0;
                    const float u = dot(tvec, pvec) * inv_det;
                    if (u < -1e-5f || u > 1.0f + 1e-5f) {
                        continue;
                    }
                    const Vec3 qvec = cross(tvec, e1);
                    const float v = dot(direction, qvec) * inv_det;
                    if (v < -1e-5f || u + v > 1.0f + 1e-5f) {
                        continue;
                    }
                    const float t = dot(e2, qvec) * inv_det;
                    if (t > 0.001f && t < reach) {
                        reach = t;
                    }
                }
            } else {
                // A balanced BVH over 32-bit triangle indices fits in this stack.
                stack[top++] = node.left;
                stack[top++] = node.right;
            }
        }
        return reach;
    }

private:
    std::uint32_t build_node(std::uint32_t begin, std::uint32_t end)
    {
        nodes_.emplace_back();
        const std::uint32_t index = static_cast<std::uint32_t>(nodes_.size() - 1);
        Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                 std::numeric_limits<float>::max()};
        Vec3 high{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                  std::numeric_limits<float>::lowest()};
        Vec3 centroid_low = low, centroid_high = high;
        for (std::uint32_t i = begin; i < end; ++i) {
            const auto& tri = triangles_[order_[i]];
            auto expand = [](Vec3& lo, Vec3& hi, Vec3 p) {
                lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); lo.z = std::min(lo.z, p.z);
                hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); hi.z = std::max(hi.z, p.z);
            };
            expand(low, high, tri.v0);
            expand(low, high, tri.v1);
            expand(low, high, tri.v2);
            expand(centroid_low, centroid_high, tri.centroid);
        }
        nodes_[index].min = low;
        nodes_[index].max = high;
        const std::uint32_t count = end - begin;
        if (count <= 4) {
            nodes_[index].begin = begin;
            nodes_[index].count = count;
            return index;
        }
        const Vec3 extent = centroid_high - centroid_low;
        int axis = 0;
        if (extent.y > extent.x) axis = 1;
        if ((axis == 0 ? extent.x : axis == 1 ? extent.y : extent.z) < extent.z) axis = 2;
        const std::uint32_t mid = begin + count / 2;
        std::nth_element(order_.begin() + begin, order_.begin() + mid, order_.begin() + end,
            [&](std::uint32_t a, std::uint32_t b) {
                const float va = axis == 0 ? triangles_[a].centroid.x :
                    axis == 1 ? triangles_[a].centroid.y : triangles_[a].centroid.z;
                const float vb = axis == 0 ? triangles_[b].centroid.x :
                    axis == 1 ? triangles_[b].centroid.y : triangles_[b].centroid.z;
                return va < vb;
            });
        const std::uint32_t left = build_node(begin, mid);
        const std::uint32_t right = build_node(mid, end);
        nodes_[index].left = left;
        nodes_[index].right = right;
        nodes_[index].count = 0;
        return index;
    }

    std::vector<RawTri> triangles_;
    std::vector<BvhNode> nodes_;
    std::vector<std::uint32_t> order_;
};

struct SurfaceTask {
    Vec3 position;
    Vec3 normal;
    std::uint32_t pixel;  // y * width + x
    std::uint16_t target;
    float texel;  // world size of one atlas texel, in meters
};

struct AoTarget {
    std::uint32_t width{};
    std::uint32_t height{};
    std::string image_name;
    std::vector<std::uint8_t> pixels;   // RGBA8, default white
    std::vector<std::uint8_t> coverage;
    std::set<std::array<int, 4>> charts; // x0, y0, x1, y1
};

std::string ao_image_name(std::string irr_name)
{
    if (irr_name.starts_with("aim-maps/")) {
        irr_name = irr_name.substr(9);
    }
    const auto dot = irr_name.find_last_of('.');
    if (dot == std::string::npos) {
        return irr_name + ".ao.png";
    }
    return irr_name.substr(0, dot) + ".ao.png";
}

std::uint32_t hash_u32(std::uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352dU;
    value ^= value >> 15;
    value *= 0x846ca68bU;
    value ^= value >> 16;
    return value;
}

float radical_inverse_vdc(std::uint32_t bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555U) << 1) | ((bits & 0xAAAAAAAAU) >> 1);
    bits = ((bits & 0x33333333U) << 2) | ((bits & 0xCCCCCCCCU) >> 2);
    bits = ((bits & 0x0F0F0F0FU) << 4) | ((bits & 0xF0F0F0F0U) >> 4);
    bits = ((bits & 0x00FF00FFU) << 8) | ((bits & 0xFF00FF00U) >> 8);
    return static_cast<float>(bits) * 2.3283064365386963e-10f;
}

} // namespace

void bake_map_ao(assets::Pack& pack)
{
    const auto lightmaps = std::ranges::find_if(pack.blobs, [](const assets::PackedBlob& blob) {
        return blob.name.find("aim-maps/") == 0 && blob.name.ends_with(".lightmaps.json");
    });
    if (lightmaps == pack.blobs.end()) {
        return;
    }
    const auto* text = reinterpret_cast<const char*>(lightmaps->bytes.data());
    const auto metadata = json::parse(text, text + lightmaps->bytes.size());
    if (!metadata.is_object() || !metadata.contains("atlases") ||
        !metadata.at("atlases").is_object() || metadata.at("atlases").empty()) {
        return;
    }

    std::map<int, AoTarget> targets_by_atlas;
    for (const auto& [key, atlas] : metadata.at("atlases").items()) {
        if (key.empty() || key.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        int index = 0;
        try {
            index = std::stoi(key);
        } catch (const std::exception&) {
            continue;
        }
        if (!atlas.is_object() || !atlas.contains("irr") || !atlas.contains("w") ||
            !atlas.contains("h")) {
            continue;
        }
        AoTarget target;
        target.width = atlas.at("w").get<std::uint32_t>();
        target.height = atlas.at("h").get<std::uint32_t>();
        if (target.width == 0 || target.height == 0 ||
            target.width > 16384 || target.height > 16384) {
            continue;
        }
        target.image_name = "aim-maps/" + ao_image_name(atlas.at("irr").get<std::string>());
        target.pixels.assign(static_cast<std::size_t>(target.width) * target.height * 4, 255);
        target.coverage.resize(static_cast<std::size_t>(target.width) * target.height);
        targets_by_atlas.emplace(index, std::move(target));
    }
    if (targets_by_atlas.empty()) {
        return;
    }

    // Dense target indexing matches map_data.cpp read_atlases.
    const int atlas_count = targets_by_atlas.rbegin()->first + 1;
    std::vector<AoTarget*> targets(static_cast<std::size_t>(atlas_count), nullptr);
    std::vector<std::uint16_t> target_map(static_cast<std::size_t>(atlas_count),
                                          std::numeric_limits<std::uint16_t>::max());
    for (auto& [index, target] : targets_by_atlas) {
        if (index >= 0 && index < atlas_count) {
            targets[static_cast<std::size_t>(index)] = &target;
            target_map[static_cast<std::size_t>(index)] =
                static_cast<std::uint16_t>(index);
        }
    }
    if (metadata.contains("inst") && metadata.at("inst").is_object()) {
        for (const auto& instance : metadata.at("inst")) {
            auto target = targets_by_atlas.find(instance.at("a").get<int>());
            if (target == targets_by_atlas.end()) {
                continue;
            }
            auto& atlas = target->second;
            const auto scale = instance.at("cs").get<std::array<float, 2>>();
            const auto offset = instance.at("cb").get<std::array<float, 2>>();
            const int x0 = static_cast<int>(std::lround(offset[0] * atlas.width));
            const int y0 = static_cast<int>(std::lround(offset[1] * atlas.height));
            const int x1 = x0 + static_cast<int>(std::lround(scale[0] * atlas.width));
            const int y1 = y0 + static_cast<int>(std::lround(scale[1] * atlas.height));
            if (x0 >= 0 && y0 >= 0 && x1 <= static_cast<int>(atlas.width) &&
                y1 <= static_cast<int>(atlas.height) && x0 < x1 && y0 < y1) {
                atlas.charts.insert({x0, y0, x1, y1});
            }
        }
    }

    std::vector<SurfaceTask> tasks;
    tasks.reserve(1 << 20);
    std::vector<RawTri> raw_tris;
    raw_tris.reserve(1 << 20);

    const auto geometry = map_detail::build_geometry(pack.scene, metadata, {});
    for (const auto& batch : geometry.batches) {
        if (batch.material < pack.scene.materials.size() &&
            pack.scene.materials[batch.material].alpha_mode != assets::AlphaMode::opaque) {
            continue;
        }
        auto* target = batch.atlas >= 0 && batch.atlas < atlas_count
            ? targets[static_cast<std::size_t>(batch.atlas)] : nullptr;
        const auto point = [](const auto& v) { return Vec3{v[0], v[1], v[2]}; };
        for (unsigned i = batch.start; i + 2 < batch.start + batch.count; i += 3) {
            const auto& va = geometry.vertices[geometry.indices[i]];
            const auto& vb = geometry.vertices[geometry.indices[i + 1]];
            const auto& vc = geometry.vertices[geometry.indices[i + 2]];
            const Vec3 a = point(va.surface.position);
            const Vec3 b = point(vb.surface.position);
            const Vec3 c = point(vc.surface.position);
            if (!finite(a) || !finite(b) || !finite(c) ||
                length(cross(b - a, c - a)) < 1e-9f) {
                continue;
            }
            raw_tris.push_back({a, b, c, (a + b + c) * (1.0f / 3.0f)});
            if (!target) {
                continue;
            }
            const float ax = va.light_uv[0] * target->width;
            const float ay = va.light_uv[1] * target->height;
            const float bx = vb.light_uv[0] * target->width;
            const float by = vb.light_uv[1] * target->height;
            const float cx = vc.light_uv[0] * target->width;
            const float cy = vc.light_uv[1] * target->height;
            const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (!std::isfinite(area) || std::abs(area) < 1e-6f) {
                continue;
            }
            const float min_x = std::min({ax, bx, cx});
            const float max_x = std::max({ax, bx, cx});
            const float min_y = std::min({ay, by, cy});
            const float max_y = std::max({ay, by, cy});
            const int x0 = std::max(0, static_cast<int>(std::ceil(min_x - 0.5f)));
            const int x1 = std::min(static_cast<int>(target->width) - 1,
                                    static_cast<int>(std::floor(max_x - 0.5f)));
            const int y0 = std::max(0, static_cast<int>(std::ceil(min_y - 0.5f)));
            const int y1 = std::min(static_cast<int>(target->height) - 1,
                                    static_cast<int>(std::floor(max_y - 0.5f)));
            if (x0 > x1 || y0 > y1) {
                continue;
            }
            // Face normal fallback when vertex normals are missing or cancel.
            const Vec3 face = normalize(cross(b - a, c - a));
            const Vec3 na = length(point(va.surface.normal)) > .5f ? point(va.surface.normal) : face;
            const Vec3 nb = length(point(vb.surface.normal)) > .5f ? point(vb.surface.normal) : face;
            const Vec3 nc = length(point(vc.surface.normal)) > .5f ? point(vc.surface.normal) : face;
            const auto target_index = target_map[static_cast<std::size_t>(batch.atlas)];
            const float texel = std::sqrt(length(cross(b - a, c - a)) / std::abs(area));
            for (int y = y0; y <= y1; ++y) {
                const float py = static_cast<float>(y) + 0.5f;
                for (int x = x0; x <= x1; ++x) {
                    const float px = static_cast<float>(x) + 0.5f;
                    const float w0 = ((bx - px) * (cy - py) - (by - py) * (cx - px)) / area;
                    const float w1 = ((cx - px) * (ay - py) - (cy - py) * (ax - px)) / area;
                    const float w2 = 1.0f - w0 - w1;
                    if (w0 < -0.001f || w1 < -0.001f || w2 < -0.001f) {
                        continue;
                    }
                    const auto pixel = static_cast<std::size_t>(y) * target->width +
                                       static_cast<std::size_t>(x);
                    if (target->coverage[pixel]) {
                        continue;
                    }
                    Vec3 n = normalize(na * w0 + nb * w1 + nc * w2);
                    if (!finite(n) || length(n) < .5f) {
                        n = face;
                    }
                    if (length(n) < .5f) {
                        continue;
                    }
                    const Vec3 p = a * w0 + b * w1 + c * w2;
                    target->coverage[pixel] = 1;
                    tasks.push_back({p, n, static_cast<std::uint32_t>(pixel), target_index, texel});
                }
            }
        }
    }

    Bvh bvh;
    bvh.build(std::move(raw_tris));

    // Cosine weighted hemisphere directions, rotated per texel to break up banding.
    // Bind atlas texels average 0.29 m and reach 0.5 m on floors, so the texel nearest a
    // join sits 0.14 to 0.25 m from it and a fixed 0.5 m reach left it at 0.92 to 0.97.
    // Coarse texels get a reach of three texels and a stronger falloff, which keeps that
    // texel near 0.78. Texels under 0.1 m, most of Haven, keep the original short bake.
    constexpr int ray_count = 48;
    constexpr float min_reach = 0.5f;
    constexpr float max_reach = 1.5f;
    constexpr float reach_texels = 3.0f;
    constexpr float normal_bias = 0.01f;
    std::array<Vec3, ray_count> rays;
    for (int i = 0; i < ray_count; ++i) {
        const float u1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(ray_count);
        const float u2 = radical_inverse_vdc(static_cast<std::uint32_t>(i));
        const float r = std::sqrt(u1);
        const float phi = 2.0f * std::numbers::pi_v<float> * u2;
        rays[static_cast<std::size_t>(i)] = {r * std::cos(phi), std::sqrt(std::max(0.0f, 1.0f - u1)),
                                             r * std::sin(phi)};
    }

    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned thread_count = std::clamp(hardware == 0 ? 4u : hardware, 1u, 16u);
    std::atomic<std::size_t> next{0};
    constexpr std::size_t chunk = 128;
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (unsigned t = 0; t < thread_count; ++t) {
        workers.emplace_back([&] {
            for (;;) {
                const std::size_t begin = next.fetch_add(chunk);
                if (begin >= tasks.size()) {
                    return;
                }
                const std::size_t end = std::min(tasks.size(), begin + chunk);
                for (std::size_t i = begin; i < end; ++i) {
                    const auto& task = tasks[i];
                    const Vec3 n = task.normal;
                    const float reach = std::clamp(task.texel * reach_texels, min_reach, max_reach);
                    const float coarse = std::clamp((task.texel - 0.1f) / 0.15f, 0.0f, 1.0f);
                    const float strength = .55f + .2f * coarse;
                    const float falloff = 1.0f - .5f * coarse;
                    const Vec3 origin = task.position + n * normal_bias;
                    const Vec3 up = std::abs(n.y) < .95f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
                    const Vec3 tangent = normalize(cross(up, n));
                    const Vec3 bitangent = cross(n, tangent);
                    const std::uint32_t seed = hash_u32(task.pixel * 0x9e3779b9U ^
                        (static_cast<std::uint32_t>(task.target) << 24));
                    const float angle = static_cast<float>(seed & 0xffff) *
                        (2.0f * std::numbers::pi_v<float> / 65536.0f);
                    const float cs = std::cos(angle), sn = std::sin(angle);
                    float occlusion = 0;
                    for (int r = 0; r < ray_count; ++r) {
                        const auto& ray = rays[static_cast<std::size_t>(r)];
                        const float rx = ray.x * cs - ray.z * sn;
                        const float rz = ray.x * sn + ray.z * cs;
                        const Vec3 direction = tangent * rx + bitangent * rz + n * ray.y;
                        const float distance = bvh.hit_distance(origin, direction, reach);
                        occlusion += std::pow(1.0f - distance / reach, falloff);
                    }
                    const float ao = 1.0f - strength * occlusion / ray_count;
                    const auto value = static_cast<std::uint8_t>(std::lround(ao * 255.0f));
                    auto& target = *targets[task.target];
                    const auto offset = static_cast<std::size_t>(task.pixel) * 4;
                    target.pixels[offset + 0] = value;
                    target.pixels[offset + 1] = value;
                    target.pixels[offset + 2] = value;
                    target.pixels[offset + 3] = 255;
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    // Extend covered islands within their instance rectangles for bilinear sampling.
    // Filtering the AO values themselves would widen the short contact bands.
    for (auto& [index, target] : targets_by_atlas) {
        (void)index;
        for (const auto& [x0, y0, x1, y1] : target.charts) {
            for (std::uint8_t pass = 1; pass <= 2; ++pass) {
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const auto at = static_cast<std::size_t>(y) * target.width + x;
                        if (target.coverage[at]) {
                            continue;
                        }
                        unsigned sum = 0;
                        unsigned n = 0;
                        for (int dy = -1; dy <= 1; ++dy) {
                            for (int dx = -1; dx <= 1; ++dx) {
                                const int nx = x + dx;
                                const int ny = y + dy;
                                if (nx < x0 || ny < y0 || nx >= x1 || ny >= y1) continue;
                                const auto neighbor = static_cast<std::size_t>(ny) * target.width + nx;
                                const auto coverage = target.coverage[neighbor];
                                if (!coverage || coverage > pass) continue;
                                sum += target.pixels[neighbor * 4];
                                ++n;
                            }
                        }
                        if (n > 0) {
                            const auto value = static_cast<std::uint8_t>(sum / n);
                            std::fill_n(target.pixels.begin() + at * 4, 3, value);
                            target.coverage[at] = pass + 1;
                        }
                    }
                }
            }
        }
        if (const char* dump = std::getenv("AIMVAL_AO_DUMP"); dump && *dump) {
            const auto name = target.image_name.substr(target.image_name.find_last_of('/') + 1);
            std::string path = std::string(dump) + "/" + name + ".ppm";
            if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
                std::fprintf(file, "P6\n%u %u\n255\n", target.width, target.height);
                for (std::size_t i = 0; i < target.pixels.size(); i += 4) {
                    std::fwrite(&target.pixels[i], 1, 3, file);
                }
                std::fclose(file);
            }
        }
        assets::Texture texture;
        texture.format = assets::TextureFormat::rgba8;
        texture.srgb = false;
        assets::TextureMip mip;
        mip.width = target.width;
        mip.height = target.height;
        mip.bytes = std::move(target.pixels);
        texture.mips.push_back(std::move(mip));
        pack.images.push_back({target.image_name, std::move(texture)});
        std::cout << "Baked AO " << target.image_name << " " << target.width << "x"
                  << target.height << " from " << tasks.size() << " texels in "
                  << pack.scene.meshes.size() << " meshes" << std::endl;
    }
}

} // namespace av::import
