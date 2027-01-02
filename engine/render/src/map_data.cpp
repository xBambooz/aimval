#include "map_data.hpp"

#include "map_overlap.hpp"

#include <simdjson.h>

#include <algorithm>
#include <cmath>
#include <execution>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <set>
#include <numbers>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace av {

std::array<float, 3> map_forward(float yaw, float pitch)
{
    return {-std::sin(yaw) * std::cos(pitch), std::sin(pitch),
            -std::cos(yaw) * std::cos(pitch)};
}

namespace map_detail {
namespace {

using Float2 = std::array<float, 2>;
using Float3 = std::array<float, 3>;
using Float4 = std::array<float, 4>;

template<std::size_t N, typename Transform>
void transform_vector(std::array<float, N>& value, Transform transform)
{
    XMFLOAT3 result;
    XMStoreFloat3(&result, transform(XMVectorSet(value[0], value[1], value[2], 0)));
    std::copy_n(&result.x, 3, value.begin());
}

struct Placement {
    int atlas{-1};
    Float2 scale{1, 1};
    Float2 offset{};
    bool repacked{};
};

#include <engine/render/src/map_lightmap_placement.inc>

std::string batch_name(const assets::Scene& scene, unsigned node)
{
    const auto& name = scene.nodes[node].name;
    while (node < scene.nodes.size()) {
        const auto& current = scene.nodes[node];
        if (current.name.find('#') != std::string::npos) {
            return current.name;
        }
        node = current.parent;
    }
    return name;
}

std::string lower(std::string text)
{
    std::ranges::transform(text, text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

// openVaim app/site/local/map-performance-detail.mjs:3-4,8-11 (f74986c), DECORATION, KEEP
// and isDisposableMapDetail. The default load removes small decoration meshes.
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

// Three.js Sphere.applyMatrix4 on a geometry bounding sphere: box centre, farthest vertex,
// scaled by the largest column length of the world matrix.
float world_sphere_radius(const assets::Primitive& primitive, const XMFLOAT4X4& world)
{
    Float3 low{1e30f, 1e30f, 1e30f};
    Float3 high{-1e30f, -1e30f, -1e30f};
    for (const auto& vertex : primitive.vertices) {
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], vertex.position[axis]);
            high[axis] = std::max(high[axis], vertex.position[axis]);
        }
    }
    const Float3 center{(low[0] + high[0]) / 2, (low[1] + high[1]) / 2, (low[2] + high[2]) / 2};
    float radius2 = 0;
    for (const auto& vertex : primitive.vertices) {
        float d2 = 0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float d = vertex.position[axis] - center[axis];
            d2 += d * d;
        }
        radius2 = std::max(radius2, d2);
    }
    const float scale2 = std::max({
        world._11 * world._11 + world._12 * world._12 + world._13 * world._13,
        world._21 * world._21 + world._22 * world._22 + world._23 * world._23,
        world._31 * world._31 + world._32 * world._32 + world._33 * world._33});
    return std::sqrt(radius2 * scale2);
}

// The Three.js object name used by the detail filter: the nearest named lightmap instance
// (a name with #), else the node name for one primitive or the mesh name for several.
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

struct VColorEntry;

struct Instance {
    const assets::Primitive* primitive;
    XMFLOAT4X4 world;
    Placement lightmap;
    std::string name;
    float determinant;
    // Depth first scene order of the node and primitive, like Three.js traversal.
    std::uint64_t order;
    std::uint8_t layer{};
    // Keeps overlapping copies of one material in separate draws, which can have their own depth.
    unsigned split{};
    const VColorEntry* colors{};
    bool missing_paint{};
    std::uint32_t node{};
};

// Depth first order of every node, roots in listed order, children by node index.
std::vector<unsigned> scene_order(const assets::Scene& scene)
{
    std::vector<std::vector<unsigned>> kids(scene.nodes.size());
    std::vector<unsigned> roots = scene.roots;
    // Parent lookups also run on nodes outside the listed roots. Check each chain once.
    std::vector<unsigned> visited(scene.nodes.size(), assets::no_index);
    for (unsigned id = 0; id < scene.nodes.size(); ++id) {
        auto node = id;
        while (node < visited.size() && visited[node] == assets::no_index) {
            visited[node] = id;
            node = scene.nodes[node].parent;
        }
        if (node < visited.size() && visited[node] == id) {
            throw std::runtime_error("Map node parent cycle");
        }
        const auto parent = scene.nodes[id].parent;
        if (parent < kids.size()) {
            kids[parent].push_back(id);
        } else if (scene.roots.empty()) {
            roots.push_back(id);
        }
    }
    std::vector<unsigned> order(scene.nodes.size());
    unsigned next = 0;
    std::vector<unsigned> stack(roots.rbegin(), roots.rend());
    while (!stack.empty()) {
        const auto id = stack.back();
        stack.pop_back();
        if (id >= order.size()) {
            continue;
        }
        order[id] = next++;
        stack.insert(stack.end(), kids[id].rbegin(), kids[id].rend());
    }
    return order;
}

std::string batch_key(const std::string& name, const std::string& material,
                      std::size_t instances, std::size_t triangles)
{
    return (instances > 1 ? "al-batch:" : "") + name + '|' + material + '|' +
           std::to_string(instances) + '|' + std::to_string(triangles);
}

std::string base_detail_key(const std::string& name)
{
    auto text = lower(name);
    if (const auto hash = text.find('#'); hash != std::string::npos) {
        text.resize(hash);
    }
    if (const auto dup = text.find("__"); dup != std::string::npos) {
        text.resize(dup);
    }
    return text;
}

struct DetailFilter {
    std::unordered_set<std::string> keep;
    std::unordered_set<std::string> drop;
    std::unordered_map<std::string, bool> instance_keep;
    std::unordered_set<std::string> hidden;
};

DetailFilter parse_detail_filter(const json& manifest)
{
    DetailFilter filter;
    if (!manifest.is_object() || !manifest.contains("mode") || manifest.at("mode") != "dm_low") {
        return filter;
    }
    auto read_list = [](const json& obj, const char* key, std::unordered_set<std::string>& out) {
        if (!obj.contains(key) || !obj.at(key).is_array()) {
            return;
        }
        for (const auto& entry : obj.at(key)) {
            if (entry.is_string()) {
                out.insert(base_detail_key(entry.get<std::string>()));
            }
        }
    };
    read_list(manifest, "keep", filter.keep);
    read_list(manifest, "drop", filter.drop);
    if (manifest.contains("version") && manifest.at("version") == 2 &&
        manifest.contains("instances") && manifest.at("instances").is_object()) {
        for (const auto& [name, visibility] : manifest.at("instances").items()) {
            if (visibility == "hidden") {
                filter.hidden.insert(name);
            }
            if (!name.empty() && (visibility == "keep" || visibility == "drop")) {
                filter.instance_keep.emplace(name, visibility == "keep");
            }
        }
    }
    return filter;
}

struct VColorEntry {
    struct Point {
        Float3 pos;
        Float4 color;
        // Base UV, light UV and normal, written only where points share a position but not a color.
        std::optional<std::array<float, 7>> face{};
    };
    struct CellKey {
        int x, y, z;
        bool operator==(const CellKey&) const = default;
    };
    struct CellHash {
        std::size_t operator()(const CellKey& k) const noexcept
        {
            return (static_cast<std::size_t>(k.x) * 73856093u) ^
                   (static_cast<std::size_t>(k.y) * 19349663u) ^
                   (static_cast<std::size_t>(k.z) * 83492791u);
        }
    };
    bool by_points{};
    float cell_size{0.05f};
    float tol2{0.0025f};
    std::vector<Float4> array;
    std::vector<Point> points;
    std::unordered_map<CellKey, std::vector<std::size_t>, CellHash> grid;

    CellKey cell_of(const Float3& p) const
    {
        return {static_cast<int>(std::floor(p[0] / cell_size)),
                static_cast<int>(std::floor(p[1] / cell_size)),
                static_cast<int>(std::floor(p[2] / cell_size))};
    }

    bool lookup_point(const Float3& p, Float4& out) const
    {
        const auto c = cell_of(p);
        float best_d2 = tol2;
        float conflict_d2 = std::numeric_limits<float>::infinity();
        bool found = false;
        constexpr float tie_d2 = 1e-8f;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    const auto it = grid.find({c.x + dx, c.y + dy, c.z + dz});
                    if (it == grid.end()) {
                        continue;
                    }
                    for (const auto idx : it->second) {
                        const auto& pt = points[idx];
                        const float d0 = p[0] - pt.pos[0];
                        const float d1 = p[1] - pt.pos[1];
                        const float d2 = p[2] - pt.pos[2];
                        const float dist2 = d0 * d0 + d1 * d1 + d2 * d2;
                        if (dist2 > tol2) {
                            continue;
                        }
                        if (!found || dist2 < best_d2) {
                            if (found && pt.color != out) {
                                conflict_d2 = best_d2;
                            }
                            best_d2 = dist2;
                            out = pt.color;
                            found = true;
                        } else if (pt.color != out) {
                            conflict_d2 = std::min(conflict_d2, dist2);
                        }
                    }
                }
            }
        }
        return found && conflict_d2 - best_d2 > tie_d2;
    }
};

struct InstanceVColors {
    std::unordered_map<std::string, VColorEntry> by_name;

    const VColorEntry* find(const std::string& name, bool exact_vertex_order) const
    {
        if (by_name.empty()) {
            return nullptr;
        }
        if (const auto it = by_name.find(name); it != by_name.end()) {
            return it->second.by_points || exact_vertex_order ? &it->second : nullptr;
        }
        if (const auto it = by_name.find(base_detail_key(name)); it != by_name.end()) {
            return it->second.by_points ? &it->second : nullptr;
        }
        return nullptr;
    }
};


InstanceVColors parse_instance_vcolors(const json& data)
{
    InstanceVColors table;
    if (!data.is_object() || !data.contains("instances") || !data.at("instances").is_object()) {
        return table;
    }
    const float tol = std::clamp(data.value("tolerance", 0.05f), 0.005f, 1.0f);
    for (const auto& [name, spec] : data.at("instances").items()) {
        if (!spec.is_object()) {
            continue;
        }
        VColorEntry entry;
        entry.cell_size = tol;
        entry.tol2 = tol * tol;
        const auto mode = spec.value("mode", std::string{"world_points"});
        if (mode == "vertex_array" && spec.contains("colors") && spec.at("colors").is_array()) {
            entry.by_points = false;
            for (const auto& c : spec.at("colors")) {
                if (c.is_array() && c.size() >= 4) {
                    entry.array.push_back({c[0].get<float>(), c[1].get<float>(),
                                           c[2].get<float>(), c[3].get<float>()});
                }
            }
            if (!entry.array.empty()) {
                table.by_name.emplace(name, std::move(entry));
            }
        } else if (mode == "world_points" && spec.contains("points") &&
                   spec.at("points").is_array()) {
            entry.by_points = true;
            for (const auto& pt : spec.at("points")) {
                if (pt.is_array() && pt.size() >= 7) {
                    VColorEntry::Point item{
                        {pt[0].get<float>(), pt[1].get<float>(), pt[2].get<float>()},
                        {pt[3].get<float>(), pt[4].get<float>(),
                         pt[5].get<float>(), pt[6].get<float>()}};
                    if (pt.size() >= 14) {
                        auto& face = item.face.emplace();
                        for (std::size_t i = 0; i < face.size(); ++i) face[i] = pt[7 + i].get<float>();
                    }
                    const auto idx = entry.points.size();
                    entry.points.push_back(item);
                    entry.grid[entry.cell_of(item.pos)].push_back(idx);
                }
            }
            if (!entry.points.empty()) {
                table.by_name.emplace(name, std::move(entry));
            }
        }
    }
    return table;
}

void write_geometry(Geometry& output, std::size_t base, Batch& batch, const Instance& instance,
                     bool apply_vcolors,
                     const VColorEntry* paint, bool use_paint, [[maybe_unused]] bool layer_tint,
                     const OpenEdges* open_edges)
{
    const auto& primitive = *instance.primitive;
    const auto matrix = XMLoadFloat4x4(&instance.world);
    const auto normals = XMMatrixTranspose(XMMatrixInverse(nullptr, matrix));
    const bool mirrored = instance.determinant < 0;
    auto vertices = std::span(output.vertices).subspan(base, primitive.vertices.size());
    const auto* color_override = apply_vcolors ? instance.colors : nullptr;
    for (std::size_t vi = 0; vi < primitive.vertices.size(); ++vi) {
        auto vertex = primitive.vertices[vi];
        transform_vector(vertex.position, [&](FXMVECTOR value) {
            return XMVector3TransformCoord(value, matrix);
        });
        transform_vector(vertex.normal, [&](FXMVECTOR value) {
            return XMVector3Normalize(XMVector3TransformNormal(value, normals));
        });
        transform_vector(vertex.tangent, [&](FXMVECTOR value) {
            return XMVector3Normalize(XMVector3TransformNormal(value, matrix));
        });
        if (mirrored) {
            vertex.tangent[3] = -vertex.tangent[3];
        }
        if (color_override) {
            if (!color_override->by_points &&
                color_override->array.size() == primitive.vertices.size()) {
                vertex.color = color_override->array[vi];
            } else if (color_override->by_points) {
                Float4 matched{};
                if (color_override->lookup_point(vertex.position, matched)) {
                    vertex.color = matched;
                }
            }
        }

        vertices[vi] = {vertex, atlas_uv(instance.lightmap, vertex.uv1)};
    }
    std::fill_n(output.layers.begin() + base, vertices.size(), instance.layer);
    if (open_edges) {
        extend_open_edges(vertices, *open_edges);
    }
    auto indices = std::span(output.indices).subspan(batch.start + batch.count, primitive.indices.size());
    std::ranges::transform(primitive.indices, indices.begin(), [base](unsigned index) {
        return static_cast<unsigned>(base) + index;
    });
    if (mirrored) {
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            std::swap(indices[i + 1], indices[i + 2]);
        }
    }
    BoundingBox bounds;
    const auto& pos = vertices.front().surface.position;
    XMFLOAT3 first{pos[0], pos[1], pos[2]};
    auto low = XMLoadFloat3(&first);
    auto high = low;
    for (std::size_t i = 1; i < vertices.size(); ++i) {
        const auto& v = vertices[i].surface.position;
        const auto point = XMVectorSet(v[0], v[1], v[2], 0);
        low = XMVectorMin(low, point);
        high = XMVectorMax(high, point);
    }
    BoundingBox::CreateFromPoints(bounds, low, high);
    if (batch.count == 0) {
        batch.box = bounds;
    } else {
        BoundingBox::CreateMerged(batch.box, batch.box, bounds);
    }
    batch.count += static_cast<unsigned>(indices.size());
}

Float3 color(const json& value)
{
    const auto rgb = value.get<Float3>();
    return {srgb_to_linear(rgb[0] / 255), srgb_to_linear(rgb[1] / 255),
            srgb_to_linear(rgb[2] / 255)};
}

}

namespace {

// Builds the same document as json::parse. The top levels can hold millions of values, so their
// members convert in parallel.
json to_json(const simdjson::dom::element& value, unsigned depth = 0)
{
    using Type = simdjson::dom::element_type;
    const auto convert = [&](const auto& members, auto& out, const auto& member) {
        out.resize(members.size());
        const auto step = [&](const auto& entry) { return to_json(member(entry), depth + 1); };
        if (depth < 2) {
            std::transform(std::execution::par, members.begin(), members.end(), out.begin(), step);
        } else {
            std::ranges::transform(members, out.begin(), step);
        }
    };
    switch (value.type()) {
    case Type::OBJECT: {
        std::vector<simdjson::dom::key_value_pair> members;
        // A copy, the result only lives until the end of its line.
        const simdjson::dom::object object = value.get_object().value_unsafe();
        for (const auto member : object) members.push_back(member);
        std::vector<json> values;
        convert(members, values, [](const auto& entry) { return entry.value; });
        json out = json::object();
        for (std::size_t i = 0; i < members.size(); ++i) {
            out[std::string(members[i].key)] = std::move(values[i]);
        }
        return out;
    }
    case Type::ARRAY: {
        const auto items = value.get_array().value_unsafe();
        const std::vector<simdjson::dom::element> members(items.begin(), items.end());
        json::array_t out;
        convert(members, out, [](const auto& entry) { return entry; });
        return out;
    }
    case Type::INT64: {
        // json::parse keeps every number without a sign unsigned.
        const auto number = value.get_int64().value_unsafe();
        return number < 0 ? json(number) : json(static_cast<std::uint64_t>(number));
    }
    case Type::UINT64: return value.get_uint64().value_unsafe();
    case Type::DOUBLE: return value.get_double().value_unsafe();
    case Type::STRING: return std::string(value.get_string().value_unsafe());
    case Type::BOOL: return value.get_bool().value_unsafe();
    default: return nullptr;
    }
}

json parse_blob(const assets::PackedBlob& blob)
{
    const auto* bytes = reinterpret_cast<const char*>(blob.bytes.data());
    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(bytes, blob.bytes.size()).get(root) == simdjson::SUCCESS) return to_json(root);
    // Reports what is wrong, and reads the few numbers simdjson refuses.
    return json::parse(bytes, bytes + blob.bytes.size());
}

}

json map_json(const assets::Pack& pack, const std::string& name)
{
    const auto it = std::ranges::find(pack.blobs, "aim-maps/" + name, &assets::PackedBlob::name);
    if (it == pack.blobs.end()) {
        throw std::runtime_error("Map pack is missing " + name);
    }
    return parse_blob(*it);
}

json optional_map_json(const assets::Pack& pack, const std::string& name)
{
    const auto it = std::ranges::find(pack.blobs, "aim-maps/" + name, &assets::PackedBlob::name);
    if (it == pack.blobs.end()) {
        return json{};
    }
    return parse_blob(*it);
}

const assets::Texture* find_image(const assets::Pack& pack, const std::string& name)
{
    const auto it = std::ranges::find(pack.images, "aim-maps/" + name, &assets::PackedImage::name);
    return it == pack.images.end() ? nullptr : &it->texture;
}

#include <engine/render/src/map_atlases.inc>

BoundingBox instance_bounds(const Instance& instance)
{
    XMVECTOR low{}, high{};
    bool first = true;
    const auto world = XMLoadFloat4x4(&instance.world);
    for (const auto& vertex : instance.primitive->vertices) {
        const auto& position = vertex.position;
        const auto point = XMVector3TransformCoord(
            XMVectorSet(position[0], position[1], position[2], 1), world);
        if (first) {
            low = high = point;
            first = false;
        } else {
            low = XMVectorMin(low, point);
            high = XMVectorMax(high, point);
        }
    }
    BoundingBox box;
    BoundingBox::CreateFromPoints(box, low, high);
    return box;
}

// The pack carries legacy and current copies of some map meshes at the same bounds,
// with different baked lightmaps and tinted vertex colors. Drawing both makes them z-fight
// into a dotted pattern on flat walls, so a legacy copy is dropped when a current copy of
// the same material occupies the same bounds. See openVaim app/site/next/js/BiMsX6Xn.js:4221
// (f74986c), bF, which fans overlapping meshes apart instead.


Geometry build_geometry(const assets::Scene& scene, const json& metadata, const json& pvs,
                        bool remove_details, const json& detail_manifest,
                        const json& instance_vcolors, const json& paint,
                        std::vector<std::pair<unsigned, std::string>>* sources, bool resolve_depth_order,
                        std::string_view map_id)
{
    const auto detail_filter = parse_detail_filter(detail_manifest);
    auto layers_parse = std::async(std::launch::async, parse_instance_vcolors, std::cref(paint));
    const auto vcolors = parse_instance_vcolors(instance_vcolors);
    const auto layers = layers_parse.get();
    // openVaim app/site/next/js/BiMsX6Xn.js:4221 (f74986c), uF and pU.
    using SourceKey = std::tuple<unsigned, unsigned, int, bool>;
    std::vector<std::pair<SourceKey, Instance>> instances;
    std::map<SourceKey, std::vector<Instance>> source_batches;
    std::vector<unsigned> children(scene.nodes.size());
    std::unordered_map<std::string_view, unsigned> name_counts;
    for (const auto& node : scene.nodes) {
        ++name_counts[node.name];
        if (node.parent < children.size()) {
            ++children[node.parent];
        }
    }
    const auto dfs = scene_order(scene);
    // Validate local indices before duplicate detection and batching can cross mesh boundaries.
    for (const auto& mesh : scene.meshes) {
        for (const auto& primitive : mesh.primitives) {
            if (primitive.mode != 4) continue;
            if (primitive.indices.size() % 3 != 0 ||
                std::ranges::any_of(primitive.indices, [&](auto index) {
                    return index >= primitive.vertices.size();
                })) {
                throw std::runtime_error("Invalid map triangle indices");
            }
        }
    }
    for (unsigned id = 0; id < scene.nodes.size(); ++id) {
        const auto& node = scene.nodes[id];
        if (node.mesh >= scene.meshes.size()) {
            continue;
        }
        const auto lm = placement(scene, id, metadata);
        XMFLOAT4X4 matrix(node.world.data());
        const float determinant = XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&matrix)));
        if (determinant == 0) {
            continue;
        }
        const auto& mesh = scene.meshes[node.mesh];
        const bool unique_name = !node.name.empty() && name_counts.at(node.name) == 1;
        if (unique_name && detail_filter.hidden.contains(node.name)) {
            continue;
        }
        const bool missing_paint = node.extras.find("neutral-missing-component-paint") != std::string::npos;
        const auto visibility = remove_details && unique_name
            ? detail_filter.instance_keep.find(node.name) : detail_filter.instance_keep.end();
        if (visibility != detail_filter.instance_keep.end() && !visibility->second) {
            continue;
        }
        auto name = batch_name(scene, id);
        const bool unique_order = unique_name && mesh.primitives.size() == 1;
        const auto* batch_colors = vcolors.find(name, unique_order && name == node.name);
        for (unsigned i = 0; i < mesh.primitives.size(); ++i) {
            const auto& primitive = mesh.primitives[i];
            if (primitive.mode != 4 || primitive.indices.empty() || primitive.vertices.empty()) {
                continue;
            }
            // openVaim 1.5.0 aimrush1 has primitives whose positions are NaN (their glTF
            // bounds were written as null). three.js draws nothing for them, so skip them.
            if (std::ranges::any_of(primitive.vertices, [](const auto& v) {
                    return !std::isfinite(v.position[0] + v.position[1] + v.position[2]);
                })) {
                continue;
            }
            if (remove_details && visibility == detail_filter.instance_keep.end() &&
                !(mesh.primitives.size() == 1 && children[id])) {
                const auto dname = detail_name(scene, mesh, id, mesh.primitives.size() > 1);
                const auto dkey = base_detail_key(dname);
                if (detail_filter.drop.contains(dkey)) {
                    continue;
                }
                const bool explicit_keep = detail_filter.keep.contains(dkey);
                if (!explicit_keep && disposable_name(dname) &&
                    world_sphere_radius(primitive, matrix) <= 2.5f) {
                    continue;
                }
            }
            const auto* colors = batch_colors;
            instances.emplace_back(SourceKey{node.mesh, i, lm.atlas, determinant < 0},
                                   Instance{&primitive, matrix, lm, name,
                                            determinant,
                                            static_cast<std::uint64_t>(dfs[id]) * 4096 + i,
                                            0, 0, colors, missing_paint, id});
        }
    }
    for (auto& [key, instance] : instances) {
        source_batches[key].push_back(std::move(instance));
    }

    // openVaim app/site/next/js/BiMsX6Xn.js:4221 (f74986c), mU: a group takes every baked index
    // that shares its name, material, instance count and triangle count.
    // Maps without a bake (openVaim 1.5.0 aimrush1, aimrush2, fastreflex) ship null.
    // The importer appends the per-object bake after those merged bits ("batchBits" splits the
    // two sets). Upstream merges instances into texture array clusters and adds material variant
    // suffixes, so only 163 of 357 merged names match an AimVal group and 88.7 percent of map
    // triangles never received bits. Use object bits for fully covered groups, and keep the
    // merged batch bits as a fallback for groups with missing source nodes.
    std::unordered_map<std::string, std::vector<unsigned>> pvs_indices;
    std::unordered_map<std::string, unsigned> pvs_object_bits;
    std::unordered_map<std::string, std::vector<unsigned>> pvs_objects;
    unsigned pvs_batch_count = 0;
    unsigned pvs_batch_bits = 0;
    if (!pvs.is_null()) {
        const auto& pvs_batches = pvs.at("batches");
        pvs_batch_count = static_cast<unsigned>(pvs_batches.size());
        pvs_batch_bits = pvs.value("batchBits", pvs_batch_count);
        pvs_batch_bits = std::min(pvs_batch_bits, pvs_batch_count);
        for (unsigned i = 0; i < pvs_batch_bits; ++i) {
            pvs_indices[pvs_batches[i].get<std::string>()].push_back(i);
        }
        for (unsigned i = pvs_batch_bits; i < pvs_batch_count; ++i) {
            pvs_object_bits.emplace(pvs_batches[i].get<std::string>(), i);
        }
        if (pvs.contains("objects") && pvs.at("objects").is_object()) {
            for (const auto& [name, list] : pvs.at("objects").items()) {
                std::vector<unsigned> indices;
                indices.reserve(list.size());
                for (const auto& value : list) {
                    indices.push_back(value.get<unsigned>());
                }
                pvs_objects.emplace(name, std::move(indices));
            }
        }
    }
    std::vector<bool> pvs_used(pvs_batch_bits, false);

    // Keep material draws local enough that frustum culling can reject offscreen geometry.
    constexpr float batch_cell = 18;
    // Object-backed groups can share a local draw if it carries the union of their bits.
    // Keep fallback and untracked groups separate so they cannot widen that union.
    using DrawKey = std::tuple<unsigned, int, int, int, int, unsigned, bool, unsigned, std::string>;
    struct Draw {
        std::vector<const Instance*> instances;
        std::vector<unsigned> object_bits;
    };
    std::map<DrawKey, Draw> draws;
    constexpr unsigned untracked = assets::no_index;
    constexpr unsigned object_tracked = untracked - 1;
    std::vector<const std::vector<unsigned>*> index_lists;
    std::map<std::vector<unsigned>, std::size_t> list_ids;

    // openVaim app/site/next/js/BiMsX6Xn.js:4221 (f74986c), fF and uF: groups are keyed by
    // geometry, material, mirroring and atlas in scene order. Two or more instances keep their
    // own name. Single instances that share a material and atlas merge under one name.
    struct Group {
        const std::vector<Instance>* instances;
        const Instance* first;
    };
    std::vector<Group> groups;
    for (const auto& entry : source_batches) {
        const auto& instances = entry.second;
        groups.push_back({&instances, &*std::ranges::min_element(instances, {},
                                                                 &Instance::order)});
    }
    std::ranges::sort(groups, {}, [](const Group& group) { return group.first->order; });
    const auto material_of = [&](const Group& group) {
        const auto index = group.first->primitive->material;
        return index < scene.materials.size() ? scene.materials[index] : assets::Material{};
    };
    std::map<const Group*, std::string> pvs_names;
    std::map<const Group*, std::vector<unsigned>> group_indices;
    std::map<std::tuple<unsigned, int, std::string>, std::vector<const Group*>> singles;
    const auto door_of = [](const std::string& name) -> std::string {
        constexpr std::string_view prefix = "AimValDoor:";
        if (!name.starts_with(prefix)) return {};
        const auto end = name.find(':', prefix.size());
        return name.substr(prefix.size(), end == std::string::npos
            ? std::string::npos : end - prefix.size());
    };
    for (const auto& group : groups) {
        const auto& primitive = *group.first->primitive;
        if (group.instances->size() > 1) {
            pvs_names[&group] = batch_key(group.first->name, material_of(group).name,
                                          group.instances->size(), primitive.indices.size() / 3);
        } else {
            singles[{primitive.material, group.first->lightmap.atlas,
                     door_of(group.first->name)}].push_back(&group);
        }
    }
    for (const auto& [bucket, members] : singles) {
        const auto& lead = *members.front();
        std::size_t triangles = 0;
        for (const auto* member : members) {
            triangles += member->first->primitive->indices.size() / 3;
        }
        const auto name = material_of(lead).name;
        const auto text = members.size() > 1
            ? "al-merged:" + lead.first->name + '|' + name + "|1|" + std::to_string(triangles)
            : lead.first->name + '|' + name + "|1|" + std::to_string(triangles);
        for (const auto* member : members) {
            pvs_names[member] = text;
        }
    }
    for (const auto& group : groups) {
        const auto& instances = *group.instances;
        std::vector<unsigned> indices;
        if (const auto match = pvs_indices.find(pvs_names.at(&group));
            match != pvs_indices.end()) {
            indices = match->second;
        }
        // A partial object list could hide a visible instance omitted from the bake.
        std::vector<unsigned> object_indices;
        bool object_complete = true;
        for (const auto& instance : instances) {
            if (const auto found = pvs_object_bits.find(instance.name);
                found != pvs_object_bits.end()) {
                object_indices.push_back(found->second);
            } else {
                object_complete = false;
                break;
            }
        }
        if (object_complete) {
            indices = std::move(object_indices);
        }
        std::ranges::sort(indices);
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
        for (const auto index : indices) {
            if (index < pvs_used.size()) {
                pvs_used[index] = true;
            }
        }
        auto& stored = group_indices[&group] = std::move(indices);
        unsigned bit = untracked;
        if (object_complete) {
            bit = object_tracked;
        } else if (!stored.empty()) {
            // Groups with the same set share one id so they still merge into one draw; groups
            // with different sets never share an id even when their first index is equal.
            const auto [entry, inserted] = list_ids.try_emplace(stored, index_lists.size());
            if (inserted) {
                index_lists.push_back(&stored);
            }
            bit = static_cast<unsigned>(entry->second);
        }
        const auto& primitive = *group.first->primitive;
        const auto material = primitive.material;
        for (const auto& instance : instances) {
            const auto& world = instance.world;
            const auto cell = [](float value) { return static_cast<int>(std::floor(value /
                                                                                   batch_cell)); };
            // Foliage can share a material with other geometry. Keep its bake normal policy
            // separate even when the material, atlas and PVS bits match.
            const auto name = instance.lightmap.atlas >= 0 ? lower(instance.name) : std::string{};
            const bool foliage = name.starts_with("foliage_") || name.starts_with("grass_") ||
                name.starts_with("plant_") || name.starts_with("plants_") ||
                name.starts_with("vegetation_") || name.starts_with("tree_");
            // Infinity's recessed light #1132 has a proven bake false negative: restoring
            // this object alone restores both mismatched native reference images exactly.
            // Keep only this object/material untracked until a conservative bake replaces it.
            const bool known_pvs_miss = map_id == "infinity" &&
                instance.name == "Light_1_Recessed_Circle#1132" &&
                material < scene.materials.size() &&
                scene.materials[material].name == "Light_1_M0_Recessed_Circle_MI";
            const auto instance_bit = known_pvs_miss ? untracked : bit;
            const DrawKey draw{material, instance.lightmap.atlas, cell(world._41),
                               cell(world._42), cell(world._43), instance_bit, foliage,
                               instance.split, door_of(instance.name)};
            auto& entry = draws[draw];
            entry.instances.push_back(&instance);
            if (instance_bit == object_tracked) {
                entry.object_bits.push_back(pvs_object_bits.at(instance.name));
                // Large architectural shells/roofs and the named outliers have visible surfaces
                // outside their coarse object bake coverage. The merged 1 m bake covers those
                // distant views without widening every small prop's mask.
                if (world_sphere_radius(*instance.primitive, instance.world) >= 15.0f ||
                    instance.name.starts_with("Vista_") ||
                    instance.name.starts_with("FactoryInterior_0_CeilingLight") ||
                    instance.name == "Kingdom_3_ConstructionBarrier__c2686#2686" ||
                    instance.name == "Kingdom_0_WallPanelTopA__c3356#3356" ||
                    instance.name == "KingdomTech_7_ConveyorTableCurve__c3272#3272" ||
                    instance.name == "Shell_5_MidWindowRoom__c2294#2294" ||
                    instance.name == "Light_Fluor_Flat_Hang__c2221#2221") {
                    if (const auto fallback = pvs_objects.find(instance.name);
                        fallback != pvs_objects.end()) {
                        entry.object_bits.insert(entry.object_bits.end(), fallback->second.begin(),
                                                 fallback->second.end());
                    }
                }
            }
        }
    }

    Geometry result;
    std::unordered_map<const assets::Primitive*, OpenEdges> open_edges;
    {
        std::vector<std::vector<OpenEdges>> found(scene.meshes.size());
        std::transform(std::execution::par, scene.meshes.begin(), scene.meshes.end(),
                       found.begin(), find_open_edges);
        for (std::size_t m = 0; m < found.size(); ++m) {
            for (std::size_t i = 0; i < found[m].size(); ++i) {
                open_edges.emplace(&scene.meshes[m].primitives[i], std::move(found[m][i]));
            }
        }
    }
    // Assign disjoint final ranges in draw order before any worker writes to them.
    struct Part {
        const DrawKey& key;
        Draw& draw;
        Batch& batch;
        std::size_t vertex;
    };
    std::vector<Part> parts;
    parts.reserve(draws.size());
    result.batches.reserve(draws.size());
    std::size_t vertex_count = 0;
    std::size_t index_count = 0;
    for (auto& [key, draw] : draws) {
        auto& batch = result.batches.emplace_back();
        batch.start = static_cast<unsigned>(index_count);
        parts.push_back({key, draw, batch, vertex_count});
        for (const auto* instance : draw.instances) {
            if (sources) sources->emplace_back(static_cast<unsigned>(index_count), instance->name);
            vertex_count += instance->primitive->vertices.size();
            index_count += instance->primitive->indices.size();
        }
    }
    if (vertex_count > std::numeric_limits<unsigned>::max() ||
        index_count > std::numeric_limits<unsigned>::max()) {
        throw std::length_error("Map geometry exceeds 32-bit draw limits");
    }
    result.vertices.resize(vertex_count);
    result.layers.resize(vertex_count);
    result.indices.resize(index_count);
    std::for_each(std::execution::par, parts.begin(), parts.end(), [&](Part& part) {
        const auto& [material, atlas, x, y, z, bits, foliage, split, door] = part.key;
        auto& draw = part.draw;
        const auto& instances = draw.instances;
        auto& batch = part.batch;
        batch.material = material;
        batch.atlas = atlas;
        batch.foliage = foliage;
        if (bits == object_tracked) {
            auto& indices = draw.object_bits;
            std::ranges::sort(indices);
            indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
            batch.pvs_bits = std::move(indices);
        } else if (bits != untracked) {
            batch.pvs_bits = *index_lists.at(bits);
        }
        {
            const auto& first = *instances.front();
            const auto id = first.primitive->material;
            batch.label = first.name + " | " +
                (id < scene.materials.size() ? scene.materials[id].name : std::string{"none"});
            batch.door = door;
        }
        const bool apply_vcolors = material >= scene.materials.size() ||
            scene.materials[material].name.find("__vc") == std::string::npos;
        const bool opaque = material >= scene.materials.size() ||
            scene.materials[material].alpha_mode == assets::AlphaMode::opaque;
        const VColorEntry* layer = nullptr;
        const bool use_paint = material < scene.materials.size() &&
            scene.materials[material].extras.find("\"paintBlend\"") != std::string::npos;
        const bool layer_tint = use_paint &&
            scene.materials[material].extras.find("\"layerVertexTint\"") != std::string::npos;
        if (use_paint) {
            const auto& name = scene.materials[material].name;
            layer = layers.find(name.ends_with("__A") ? name.substr(0, name.size() - 3) : name, false);
        }
        auto base = part.vertex;
        batch.overlay_uv_color = layer != nullptr && !layer_tint;
        for (const auto* instance : instances) {
            write_geometry(result, base, batch, *instance, apply_vcolors, layer, use_paint,
                           layer_tint, opaque ? &open_edges.at(instance->primitive) : nullptr);
            base += instance->primitive->vertices.size();
        }
    });
    if (resolve_depth_order) order_overlaps(result, scene);
    result.pvs_total = pvs_batch_count;
    std::set<std::string> baked_only;
    std::set<std::string> group_only;
    if (!pvs.is_null()) {
        const auto& pvs_batches = pvs.at("batches");
        for (unsigned i = 0; i < pvs_batch_bits; ++i) {
            if (i >= pvs_used.size() || !pvs_used[i]) {
                baked_only.insert(pvs_batches[i].get<std::string>());
            }
        }
    }
    for (const auto& [group, name] : pvs_names) {
        if (group_indices.at(group).empty()) group_only.insert(name);
    }
    // Object bits: an unused baked object is a node this scene no longer draws, so the batch
    // names that no group used are what --verify-pvs reports.
    result.pvs_unmatched = static_cast<unsigned>(baked_only.size());
    result.pvs_baked_only.assign(baked_only.begin(), baked_only.end());
    result.pvs_group_only.assign(group_only.begin(), group_only.end());
    return result;
}

float srgb_to_linear(float value)
{
    return value < 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

#include <engine/render/src/map_lighting_parse.inc>

}
}
