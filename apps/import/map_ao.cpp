#include "map_ao.hpp"

#include "av/core/json.hpp"

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>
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
Vec3 operator*(float s, Vec3 a) { return a * s; }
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

Vec3 transform_point(Vec3 p, const std::array<float, 16>& world)
{
    DirectX::XMFLOAT4X4 matrix(world.data());
    DirectX::XMFLOAT3 result;
    DirectX::XMStoreFloat3(&result, DirectX::XMVector3TransformCoord(
        DirectX::XMVectorSet(p.x, p.y, p.z, 1.0f), DirectX::XMLoadFloat4x4(&matrix)));
    return {result.x, result.y, result.z};
}

Vec3 transform_normal(Vec3 n, const std::array<float, 16>& world)
{
    DirectX::XMFLOAT4X4 matrix(world.data());
    const auto m = DirectX::XMLoadFloat4x4(&matrix);
    const auto normals = DirectX::XMMatrixTranspose(DirectX::XMMatrixInverse(nullptr, m));
    DirectX::XMFLOAT3 result;
    DirectX::XMStoreFloat3(&result, DirectX::XMVector3Normalize(
        DirectX::XMVector3TransformNormal(DirectX::XMVectorSet(n.x, n.y, n.z, 0.0f), normals)));
    return {result.x, result.y, result.z};
}

struct Placement {
    int atlas{-1};
    float scale_x{1}, scale_y{1};
    float offset_x{}, offset_y{};
};

// Same lookup as map_data.cpp placement: the nearest ancestor name ending in #<digits>.
Placement placement(const assets::Scene& scene, unsigned node, const json& metadata)
{
    if (!metadata.is_object() || !metadata.contains("inst") ||
        !metadata.at("inst").is_object()) {
        return {};
    }
    const auto& table = metadata.at("inst");
    for (int depth = 0; node < scene.nodes.size() && depth < 8; ++depth) {
        const auto& source = scene.nodes[node];
        const auto hash = source.name.rfind('#');
        if (hash != std::string::npos && hash + 1 < source.name.size()) {
            const auto id = source.name.substr(hash + 1);
            if (id.find_first_not_of("0123456789") == std::string::npos) {
                const auto it = table.find(id);
                if (it != table.end()) {
                    Placement result;
                    result.atlas = it->at("a").get<int>();
                    const auto cs = it->at("cs").get<std::array<float, 2>>();
                    const auto cb = it->at("cb").get<std::array<float, 2>>();
                    result.scale_x = cs[0];
                    result.scale_y = cs[1];
                    result.offset_x = cb[0];
                    result.offset_y = cb[1];
                    return result;
                }
                break;
            }
        }
        node = source.parent;
    }
    return {};
}

std::string lower(std::string text)
{
    std::ranges::transform(text, text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

bool disposable_name(const std::string& name)
{
    constexpr std::array decoration{"grass_", "papers_", "trashground_", "clothes_", "clothing_",
        "vegetation_", "plant_", "plants_", "foliage_", "plushie_", "book_", "books_",
        "bottle_", "bottles_", "scrolls_"};
    constexpr std::array keep{"wall", "hedge", "trunk", "tree", "collision", "barrier", "cover",
        "platform", "groundchunk", "climb", "rope", "clothesrack", "coatrack", "shelf",
        "shelves", "planter", "pot_", "potted_", "container"};
    const auto text = lower(name);
    return std::ranges::any_of(decoration, [&](const char* prefix) {
               return text.starts_with(prefix);
           }) &&
           !std::ranges::any_of(keep, [&](const char* part) {
               return text.find(part) != std::string::npos;
           });
}

float world_sphere_radius(const assets::Primitive& primitive, const DirectX::XMFLOAT4X4& world)
{
    Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
             std::numeric_limits<float>::max()};
    Vec3 high{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
              std::numeric_limits<float>::lowest()};
    for (const auto& vertex : primitive.vertices) {
        const Vec3 p{vertex.position[0], vertex.position[1], vertex.position[2]};
        low.x = std::min(low.x, p.x); low.y = std::min(low.y, p.y); low.z = std::min(low.z, p.z);
        high.x = std::max(high.x, p.x); high.y = std::max(high.y, p.y); high.z = std::max(high.z, p.z);
    }
    const Vec3 center{(low.x + high.x) * .5f, (low.y + high.y) * .5f, (low.z + high.z) * .5f};
    float radius2 = 0;
    for (const auto& vertex : primitive.vertices) {
        const float dx = vertex.position[0] - center.x;
        const float dy = vertex.position[1] - center.y;
        const float dz = vertex.position[2] - center.z;
        radius2 = std::max(radius2, dx * dx + dy * dy + dz * dz);
    }
    const float scale2 = std::max({
        world._11 * world._11 + world._12 * world._12 + world._13 * world._13,
        world._21 * world._21 + world._22 * world._22 + world._23 * world._23,
        world._31 * world._31 + world._32 * world._32 + world._33 * world._33});
    return std::sqrt(radius2 * scale2);
}

std::string detail_name(const assets::Scene& scene, const assets::Mesh& mesh, unsigned node,
                        bool several)
{
    for (auto id = node; id < scene.nodes.size(); id = scene.nodes[id].parent) {
        if (scene.nodes[id].name.find('#') != std::string::npos) {
            return scene.nodes[id].name;
        }
    }
    return several || scene.nodes[node].name.empty() ? mesh.name : scene.nodes[node].name;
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

    [[nodiscard]] bool occluded(Vec3 origin, Vec3 direction, float reach) const
    {
        if (nodes_.empty()) {
            return false;
        }
        const Vec3 inv{1.0f / direction.x, 1.0f / direction.y, 1.0f / direction.z};
        std::array<std::uint32_t, 64> stack;
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const auto& node = nodes_[stack[--top]];
            float tmin = 0.0f;
            float tmax = reach;
            bool hit = true;
            for (int axis = 0; axis < 3; ++axis) {
                const float o = axis == 0 ? origin.x : axis == 1 ? origin.y : origin.z;
                const float lo = axis == 0 ? node.min.x : axis == 1 ? node.min.y : node.min.z;
                const float hi = axis == 0 ? node.max.x : axis == 1 ? node.max.y : node.max.z;
                const float d = axis == 0 ? inv.x : axis == 1 ? inv.y : inv.z;
                if (std::abs(d) < 1e-12f) {
                    if (o < lo || o > hi) {
                        hit = false;
                        break;
                    }
                    continue;
                }
                float t0 = (lo - o) * d;
                float t1 = (hi - o) * d;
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
                    if (std::abs(det) < 1e-9f) {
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
                        return true;
                    }
                }
            } else {
                /*if (top + 2 > stack.size()) throw std::runtime_error("AO BVH stack overflow");*/
                stack[top++] = node.left;
                stack[top++] = node.right;
            }
        }
        return false;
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
};

struct AoTarget {
    std::uint32_t width{};
    std::uint32_t height{};
    std::string image_name;
    std::vector<std::uint8_t> pixels;   // RGBA8, default white
    std::vector<std::int32_t> slot;     // task index per texel, -1 when uncovered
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
        target.slot.assign(static_cast<std::size_t>(target.width) * target.height, -1);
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

    std::vector<SurfaceTask> tasks;
    tasks.reserve(1 << 20);
    std::vector<RawTri> raw_tris;
    raw_tris.reserve(1 << 20);

    std::vector<unsigned> children(pack.scene.nodes.size(), 0);
    for (const auto& node : pack.scene.nodes) {
        if (node.parent < children.size()) {
            ++children[node.parent];
        }
    }

    for (unsigned id = 0; id < pack.scene.nodes.size(); ++id) {
        const auto& node = pack.scene.nodes[id];
        if (node.mesh >= pack.scene.meshes.size()) {
            continue;
        }
        const auto lm = placement(pack.scene, id, metadata);
        const auto& mesh = pack.scene.meshes[node.mesh];
        DirectX::XMFLOAT4X4 matrix;
        std::memcpy(matrix.m, node.world.data(), sizeof(matrix.m));
        if (DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(
                DirectX::XMLoadFloat4x4(&matrix))) == 0.0f) {
            continue;
        }
        auto* target = lm.atlas >= 0 && lm.atlas < atlas_count
            ? targets[static_cast<std::size_t>(lm.atlas)] : nullptr;
        for (const auto& primitive : mesh.primitives) {
            if (primitive.mode != 4 || primitive.indices.empty() || primitive.vertices.empty()) {
                continue;
            }
            if (std::ranges::any_of(primitive.vertices, [](const auto& v) {
                    return !std::isfinite(v.position[0] + v.position[1] + v.position[2]);
                })) {
                continue;
            }
            // Only opaque render geometry occludes and receives baked AO. Decals, glass and
            // alpha blended cards should not darken or be darkened as solid surfaces.
            if (primitive.material < pack.scene.materials.size() &&
                pack.scene.materials[primitive.material].alpha_mode != assets::AlphaMode::opaque) {
                continue;
            }
            if (!(mesh.primitives.size() == 1 && children[id]) &&
                disposable_name(detail_name(pack.scene, mesh, id, mesh.primitives.size() > 1)) &&
                world_sphere_radius(primitive, matrix) <= 2.5f) {
                continue;
            }
            const auto& verts = primitive.vertices;
            std::vector<Vec3> positions(verts.size());
            std::vector<Vec3> normals(verts.size());
            for (std::size_t i = 0; i < verts.size(); ++i) {
                positions[i] = transform_point({verts[i].position[0], verts[i].position[1],
                    verts[i].position[2]}, node.world);
                normals[i] = transform_normal({verts[i].normal[0], verts[i].normal[1],
                    verts[i].normal[2]}, node.world);
            }
            for (std::size_t i = 0; i + 2 < primitive.indices.size(); i += 3) {
                const auto ia = primitive.indices[i];
                const auto ib = primitive.indices[i + 1];
                const auto ic = primitive.indices[i + 2];
                if (ia >= positions.size() || ib >= positions.size() || ic >= positions.size()) {
                    continue;
                }
                const Vec3 a = positions[ia], b = positions[ib], c = positions[ic];
                if (!finite(a) || !finite(b) || !finite(c)) {
                    continue;
                }
                raw_tris.push_back({a, b, c, (a + b + c) * (1.0f / 3.0f)});

                if (!target) {
                    continue;
                }
                const auto uv_a = verts[ia].uv1, uv_b = verts[ib].uv1, uv_c = verts[ic].uv1;
                const float ax = (uv_a[0] * lm.scale_x + lm.offset_x) * target->width;
                const float ay = (uv_a[1] * lm.scale_y + lm.offset_y) * target->height;
                const float bx = (uv_b[0] * lm.scale_x + lm.offset_x) * target->width;
                const float by = (uv_b[1] * lm.scale_y + lm.offset_y) * target->height;
                const float cx = (uv_c[0] * lm.scale_x + lm.offset_x) * target->width;
                const float cy = (uv_c[1] * lm.scale_y + lm.offset_y) * target->height;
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
                const Vec3 na = length(normals[ia]) > .5f ? normals[ia] : face;
                const Vec3 nb = length(normals[ib]) > .5f ? normals[ib] : face;
                const Vec3 nc = length(normals[ic]) > .5f ? normals[ic] : face;
                const auto target_index = target_map[static_cast<std::size_t>(lm.atlas)];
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
                        if (target->slot[pixel] >= 0) {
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
                        target->slot[pixel] = static_cast<std::int32_t>(tasks.size());
                        tasks.push_back({p, n, static_cast<std::uint32_t>(pixel), target_index});
                    }
                }
            }
        }
    }

    Bvh bvh;
    bvh.build(std::move(raw_tris));

    // Cosine weighted hemisphere directions, rotated per texel to break up banding.
    constexpr int ray_count = 48;
    constexpr float reach = 0.9f;
    constexpr float normal_bias = 0.01f;
    constexpr float ao_floor = 0.25f;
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
                    const Vec3 n = normalize(task.normal);
                    const Vec3 origin = task.position + n * normal_bias;
                    const Vec3 up = std::abs(n.y) < .95f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
                    const Vec3 tangent = normalize(cross(up, n));
                    const Vec3 bitangent = cross(n, tangent);
                    const std::uint32_t seed = hash_u32(task.pixel * 0x9e3779b9U ^
                        (static_cast<std::uint32_t>(task.target) << 24));
                    const float angle = static_cast<float>(seed & 0xffff) *
                        (2.0f * std::numbers::pi_v<float> / 65536.0f);
                    const float cs = std::cos(angle), sn = std::sin(angle);
                    int hits = 0;
                    for (int r = 0; r < ray_count; ++r) {
                        const auto& ray = rays[static_cast<std::size_t>(r)];
                        const float rx = ray.x * cs - ray.z * sn;
                        const float rz = ray.x * sn + ray.z * cs;
                        const Vec3 direction = tangent * rx + bitangent * rz + n * ray.y;
                        if (bvh.occluded(origin, direction, reach)) {
                            ++hits;
                        }
                    }
                    const float visibility = 1.0f - static_cast<float>(hits) /
                                                       static_cast<float>(ray_count);
                    const float ao = std::clamp(ao_floor + (1.0f - ao_floor) * visibility,
                                                 0.0f, 1.0f);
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

    // Pad each covered island by two texels so bilinear sampling at island edges does not
    // blend in the white uncovered background.
    for (auto& [index, target] : targets_by_atlas) {
        (void)index;
        const std::size_t count = static_cast<std::size_t>(target.width) * target.height;
        std::vector<std::uint8_t> filled(count, 0);
        for (std::size_t i = 0; i < count; ++i) {
            filled[i] = target.slot[i] >= 0 ? 1 : 0;
        }
        for (int pass = 0; pass < 2; ++pass) {
            auto next_filled = filled;
            for (std::uint32_t y = 0; y < target.height; ++y) {
                for (std::uint32_t x = 0; x < target.width; ++x) {
                    const auto at = static_cast<std::size_t>(y) * target.width + x;
                    if (filled[at]) {
                        continue;
                    }
                    unsigned sum[3]{};
                    unsigned n = 0;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            const int nx = static_cast<int>(x) + dx;
                            const int ny = static_cast<int>(y) + dy;
                            if (nx < 0 || ny < 0 || nx >= static_cast<int>(target.width) ||
                                ny >= static_cast<int>(target.height)) continue;
                            const auto near = static_cast<std::size_t>(ny) * target.width + nx;
                            if (!filled[near]) continue;
                            sum[0] += target.pixels[near * 4 + 0];
                            sum[1] += target.pixels[near * 4 + 1];
                            sum[2] += target.pixels[near * 4 + 2];
                            ++n;
                        }
                    }
                    if (n > 0) {
                        target.pixels[at * 4 + 0] = static_cast<std::uint8_t>(sum[0] / n);
                        target.pixels[at * 4 + 1] = static_cast<std::uint8_t>(sum[1] / n);
                        target.pixels[at * 4 + 2] = static_cast<std::uint8_t>(sum[2] / n);
                        target.pixels[at * 4 + 3] = 255;
                        next_filled[at] = 1;
                    }
                }
            }
            filled = std::move(next_filled);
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
