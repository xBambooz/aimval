#include "map_data.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <numbers>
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
};

// openVaim app/site/next/js/BiMsX6Xn.js:4178-4190,4213 (f74986c), XP, jP and iA.
Placement placement(const assets::Scene& scene, unsigned node, const json& metadata)
{
    if (metadata.is_null() || !metadata.contains("inst")) {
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
                    return {it->at("a").get<int>(), it->at("cs").get<Float2>(),
                            it->at("cb").get<Float2>()};
                }
                break;
            }
        }
        node = source.parent;
    }
    return {};
}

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

struct Instance {
    const assets::Primitive* primitive;
    XMFLOAT4X4 world;
    Placement lightmap;
    std::string name;
    float determinant;
    // Depth first scene order of the node and primitive, like Three.js traversal.
    std::uint64_t order;
};

// Depth first order of every node, roots in listed order, children by node index.
std::vector<unsigned> scene_order(const assets::Scene& scene)
{
    std::vector<std::vector<unsigned>> kids(scene.nodes.size());
    std::vector<unsigned> roots = scene.roots;
    for (unsigned id = 0; id < scene.nodes.size(); ++id) {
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

void append_geometry(Geometry& output, Batch& batch, const Instance& instance)
{
    const auto& primitive = *instance.primitive;
    const auto matrix = XMLoadFloat4x4(&instance.world);
    const auto normals = XMMatrixTranspose(XMMatrixInverse(nullptr, matrix));
    const bool mirrored = instance.determinant < 0;
    const auto base = static_cast<unsigned>(output.vertices.size());
    for (auto vertex : primitive.vertices) {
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
        const auto& lm = instance.lightmap;
        output.vertices.push_back({vertex, {vertex.uv1[0] * lm.scale[0] + lm.offset[0],
                                            vertex.uv1[1] * lm.scale[1] + lm.offset[1]}});
    }
    const auto old_end = output.indices.size();
    for (const auto index : primitive.indices) {
        output.indices.push_back(base + index);
    }
    if (mirrored) {
        for (auto i = old_end; i + 2 < output.indices.size(); i += 3) {
            std::swap(output.indices[i + 1], output.indices[i + 2]);
        }
    }
    BoundingBox bounds;
    const auto& pos = output.vertices[base].surface.position;
    XMFLOAT3 first{pos[0], pos[1], pos[2]};
    auto low = XMLoadFloat3(&first);
    auto high = low;
    for (auto i = static_cast<std::size_t>(base) + 1; i < output.vertices.size(); ++i) {
        const auto& v = output.vertices[i].surface.position;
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
    batch.count += static_cast<unsigned>(output.indices.size() - old_end);
}

Float3 color(const json& value)
{
    const auto rgb = value.get<Float3>();
    return {srgb_to_linear(rgb[0] / 255), srgb_to_linear(rgb[1] / 255),
            srgb_to_linear(rgb[2] / 255)};
}

}

json map_json(const assets::Pack& pack, const std::string& name)
{
    const auto it = std::ranges::find(pack.blobs, "aim-maps/" + name, &assets::PackedBlob::name);
    if (it == pack.blobs.end()) {
        throw std::runtime_error("Map pack is missing " + name);
    }
    const auto* bytes = reinterpret_cast<const char*>(it->bytes.data());
    return json::parse(bytes, bytes + it->bytes.size());
}

const assets::Texture* find_image(const assets::Pack& pack, const std::string& name)
{
    const auto it = std::ranges::find(pack.images, "aim-maps/" + name, &assets::PackedImage::name);
    return it == pack.images.end() ? nullptr : &it->texture;
}

std::string ao_image_name(std::string irr_name)
{
    const auto dot = irr_name.find_last_of('.');
    if (dot == std::string::npos) {
        return irr_name + ".ao.png";
    }
    return irr_name.substr(0, dot) + ".ao.png";
}

std::vector<Atlas> read_atlases(const assets::Pack& pack, const json& metadata)
{
    if (!metadata.is_object() || !metadata.contains("atlases") ||
        !metadata.at("atlases").is_object()) {
        return {};
    }
    const auto& atlases = metadata.at("atlases");
    std::vector<Atlas> result(atlases.size());
    for (auto& atlas : result) {
        atlas.fallback_reason = "missing_atlas_metadata";
    }
    for (const auto& [id, atlas] : atlases.items()) {
        // Legacy packs use dense decimal atlas IDs. Never remap sparse or malformed IDs.
        if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos) continue;
        std::size_t index{};
        try { index = std::stoul(id); }
        catch (const std::exception&) { continue; }
        if (index >= result.size() || std::to_string(index) != id) continue;
        auto& dest = result[index];
        try {
            const auto irr_name = atlas.at("irr").get<std::string>();
            dest = {find_image(pack, irr_name),
                    find_image(pack, atlas.at("sh").get<std::string>()),
                    nullptr,
                    atlas.contains("K") ? atlas.at("K").get<float>() : metadata.at("K").get<float>(),
                    metadata.at("shRange").get<float>(),
                    metadata.at("shL0").get<float>(),
                    metadata.value("encoding", "") == "packed-exponent-alpha-v1"};
            dest.ao = find_image(pack, ao_image_name(irr_name));
            if (!dest.irradiance || !dest.sh) {
                dest.fallback_reason = "missing_atlas_texture";
            } else if (!std::isfinite(dest.k) || dest.k <= 0 ||
                       !std::isfinite(dest.range) || dest.range < 0 ||
                       !std::isfinite(dest.l0) || dest.l0 <= 0) {
                dest.fallback_reason = "invalid_atlas_coefficients";
            } else if (dest.irradiance->mips.empty() || dest.sh->mips.empty() ||
                       !dest.irradiance->mips.front().width || !dest.irradiance->mips.front().height ||
                       !dest.sh->mips.front().width || !dest.sh->mips.front().height) {
                dest.fallback_reason = "invalid_atlas_dimensions";
            }
        } catch (const json::exception&) {
            dest = {};
            dest.fallback_reason = "invalid_atlas_metadata";
        }
    }
    return result;
}

assets::Texture prefilter_lightmap_charts(const assets::Texture& source, const json& metadata,
                                          int atlas, bool srgb, int max_radius)
{
    assets::Texture result = source;
    if (result.format != assets::TextureFormat::rgba8 || result.mips.empty()) {
        return result;
    }
    auto& mip = result.mips.front();
    const int width = static_cast<int>(mip.width);
    const int height = static_cast<int>(mip.height);
    if (width < 2 || height < 2 ||
        mip.bytes.size() != static_cast<std::size_t>(width) * height * 4 ||
        !metadata.is_object() || !metadata.contains("inst") || !metadata.at("inst").is_object()) {
        return result;
    }
    std::set<std::tuple<int, int, int, int>> seen;
    for (const auto& [key, inst] : metadata.at("inst").items()) {
        (void)key;
        if (!inst.is_object() || inst.value("a", -1) != atlas ||
            !inst.contains("cs") || !inst.contains("cb")) {
            continue;
        }
        int x{}, y{}, w{}, h{};
        try {
            const auto cs = inst.at("cs").get<std::array<float, 2>>();
            const auto cb = inst.at("cb").get<std::array<float, 2>>();
            x = static_cast<int>(std::lround(cb[0] * width));
            y = static_cast<int>(std::lround(cb[1] * height));
            w = static_cast<int>(std::lround(cs[0] * width));
            h = static_cast<int>(std::lround(cs[1] * height));
        } catch (const json::exception&) {
            continue;
        }
        if (w < 2 || h < 2 || x < 0 || y < 0 || x + w > width || y + h > height ||
            !seen.emplace(x, y, w, h).second) {
            continue;
        }
        const int radius = std::clamp(std::min(w, h) / 4, 1, max_radius);
        const auto to_linear = [&](std::uint8_t value) {
            if (!srgb) {
                return static_cast<float>(value);
            }
            const float c = value / 255.0f;
            const float linear = c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
            return linear * 255.0f;
        };
        const auto from_linear = [&](float value) {
            value = std::clamp(value, 0.0f, 255.0f);
            if (!srgb) {
                return static_cast<std::uint8_t>(std::lround(value));
            }
            const float c = value / 255.0f;
            const float encoded = c <= .0031308f ? c * 12.92f
                                                 : 1.055f * std::pow(c, 1.0f / 2.4f) - .055f;
            return static_cast<std::uint8_t>(std::clamp(
                static_cast<int>(std::lround(encoded * 255.0f)), 0, 255));
        };
        const auto sample = [&](int px, int py, int channel) {
            return to_linear(mip.bytes[(static_cast<std::size_t>(y + py) * width + x + px) * 4 +
                                       channel]);
        };
        // Keep alpha untouched: in packed atlases it stores the log2 K exponent, not color.
        std::vector<float> rows(static_cast<std::size_t>(w) * h * 3);
        for (int row = 0; row < h; ++row) {
            for (int channel = 0; channel < 3; ++channel) {
                int low = 0;
                int high = std::min(w - 1, radius);
                float sum = 0;
                for (int col = low; col <= high; ++col) {
                    sum += sample(col, row, channel);
                }
                for (int col = 0; col < w; ++col) {
                    rows[(static_cast<std::size_t>(row) * w + col) * 3 + channel] =
                        sum / static_cast<float>(high - low + 1);
                    const int remove = col - radius;
                    if (remove >= 0) {
                        sum -= sample(remove, row, channel);
                    }
                    const int add = col + radius + 1;
                    if (add < w) {
                        sum += sample(add, row, channel);
                    }
                    low = std::max(0, col + 1 - radius);
                    high = std::min(w - 1, col + 1 + radius);
                }
            }
        }
        for (int col = 0; col < w; ++col) {
            for (int channel = 0; channel < 3; ++channel) {
                int low = 0;
                int high = std::min(h - 1, radius);
                float sum = 0;
                for (int row = low; row <= high; ++row) {
                    sum += rows[(static_cast<std::size_t>(row) * w + col) * 3 + channel];
                }
                for (int row = 0; row < h; ++row) {
                    const auto value = from_linear(
                        sum / static_cast<float>(high - low + 1));
                    mip.bytes[(static_cast<std::size_t>(y + row) * width + x + col) * 4 +
                              channel] = value;
                    const int remove = row - radius;
                    if (remove >= 0) {
                        sum -= rows[(static_cast<std::size_t>(remove) * w + col) * 3 + channel];
                    }
                    const int add = row + radius + 1;
                    if (add < h) {
                        sum += rows[(static_cast<std::size_t>(add) * w + col) * 3 + channel];
                    }
                    low = std::max(0, row + 1 - radius);
                    high = std::min(h - 1, row + 1 + radius);
                }
            }
        }
    }
    return result;
}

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
struct DuplicateGroup {
    BoundingBox box;
    std::vector<std::size_t> members;
};

constexpr float duplicate_tolerance = .02f;

std::string_view duplicate_mesh_name(std::string_view name)
{
    return name.substr(0, std::min(name.find("__c"), name.rfind('#')));
}

bool matching_lightmap_surface(const Instance& receiver, const Instance& donor, unsigned axis,
                               const Float2& uv_tolerance)
{
    // The exports can pack and reorder the same vertices independently. Match world-space
    // triangles and their UVs before reusing a chart on the retained draw geometry.
    const auto triangles = [axis](const Instance& instance) {
        struct Corner { Float3 position; Float2 uv; };
        struct Triangle { float center; std::array<Corner, 3> corners; };
        std::vector<Triangle> result;
        const auto& primitive = *instance.primitive;
        result.reserve(primitive.indices.size() / 3);
        const auto world = XMLoadFloat4x4(&instance.world);
        for (std::size_t i = 0; i + 2 < primitive.indices.size(); i += 3) {
            Triangle triangle{};
            for (unsigned k = 0; k < 3; ++k) {
                auto vertex = primitive.vertices[primitive.indices[i + k]];
                transform_vector(vertex.position, [&](FXMVECTOR point) {
                    return XMVector3TransformCoord(point, world);
                });
                triangle.corners[k] = {vertex.position, vertex.uv1};
                triangle.center += vertex.position[axis] / 3;
            }
            result.push_back(triangle);
        }
        return result;
    };
    const auto source = triangles(receiver);
    auto candidates = triangles(donor);
    if (source.size() != candidates.size()) {
        return false;
    }
    using Triangle = decltype(candidates)::value_type;
    std::ranges::sort(candidates, {}, &Triangle::center);
    std::vector<bool> matched(candidates.size());
    for (const auto& triangle : source) {
        const auto start = std::ranges::lower_bound(candidates, triangle.center - duplicate_tolerance,
                                                    {}, &Triangle::center);
        const auto same_corner = [&](const auto& a, const auto& b) {
            return std::abs(a.position[0] - b.position[0]) <= duplicate_tolerance &&
                   std::abs(a.position[1] - b.position[1]) <= duplicate_tolerance &&
                   std::abs(a.position[2] - b.position[2]) <= duplicate_tolerance &&
                   std::abs(a.uv[0] - b.uv[0]) <= uv_tolerance[0] &&
                   std::abs(a.uv[1] - b.uv[1]) <= uv_tolerance[1];
        };
        bool found = false;
        for (auto it = start; it != candidates.end() &&
             it->center <= triangle.center + duplicate_tolerance; ++it) {
            const auto index = static_cast<std::size_t>(it - candidates.begin());
            if (matched[index]) continue;
            std::array order{0u, 1u, 2u};
            do {
                found = same_corner(triangle.corners[0], it->corners[order[0]]) &&
                        same_corner(triangle.corners[1], it->corners[order[1]]) &&
                        same_corner(triangle.corners[2], it->corners[order[2]]);
            } while (!found && std::next_permutation(order.begin(), order.end()));
            if (found) {
                matched[index] = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

void drop_legacy_duplicates(const assets::Scene& scene,
                            std::vector<std::pair<std::tuple<unsigned, unsigned, int, bool>,
                                                  Instance>>& instances,
                            const json& metadata)
{
    std::map<std::string, std::vector<DuplicateGroup>> groups;
    for (std::size_t i = 0; i < instances.size(); ++i) {
        const auto& instance = instances[i].second;
        const auto box = instance_bounds(instance);
        const auto material = instance.primitive->material;
        const std::string name = material < scene.materials.size()
            ? scene.materials[material].name : std::string{};
        if (name.empty()) {
            continue;
        }
        auto& candidates = groups[name];
        const auto same_bounds = [&](const BoundingBox& other) {
            return std::abs(box.Center.x - other.Center.x) <= duplicate_tolerance &&
                   std::abs(box.Center.y - other.Center.y) <= duplicate_tolerance &&
                   std::abs(box.Center.z - other.Center.z) <= duplicate_tolerance &&
                   std::abs(box.Extents.x - other.Extents.x) <= duplicate_tolerance &&
                   std::abs(box.Extents.y - other.Extents.y) <= duplicate_tolerance &&
                   std::abs(box.Extents.z - other.Extents.z) <= duplicate_tolerance;
        };
        const auto found = std::ranges::find_if(candidates,
            [&](const DuplicateGroup& group) { return same_bounds(group.box); });
        if (found == candidates.end()) {
            candidates.push_back({box, {i}});
        } else {
            found->members.push_back(i);
        }
    }
    std::vector<bool> drop(instances.size(), false);
    const bool charts_rebaked = metadata.contains(duplicate_lightmap_charts) &&
                                metadata.at(duplicate_lightmap_charts) == true;
    const auto atlases = metadata.find("atlases");
    for (const auto& family : groups | std::views::values) {
        for (const auto& group : family) {
            if (group.members.size() < 2) {
                continue;
            }
            const bool current = std::ranges::any_of(group.members, [&](std::size_t index) {
                return instances[index].second.name.find("__c") == std::string::npos;
            });
            if (!current) {
                continue;
            }
            const auto& extents = group.box.Extents;
            const unsigned axis = extents.x >= std::max(extents.y, extents.z) ? 0 :
                                  extents.y >= extents.z ? 1 : 2;
            for (const auto index : group.members) {
                auto& receiver = instances[index].second;
                if (!charts_rebaked || receiver.name.find("__c") != std::string::npos ||
                    receiver.lightmap.atlas < 0 ||
                    atlases == metadata.end() || !atlases->is_object()) {
                    continue;
                }
                const auto atlas = atlases->find(std::to_string(receiver.lightmap.atlas));
                if (atlas == atlases->end() || !atlas->is_object()) continue;
                const auto width = atlas->value("w", 0);
                const auto height = atlas->value("h", 0);
                if (width <= 0 || height <= 0) continue;
                for (const auto member : group.members) {
                    const auto& donor = instances[member].second;
                    const auto& from = donor.lightmap;
                    const auto& to = receiver.lightmap;
                    if (donor.name.find("__c") == std::string::npos || from.atlas != to.atlas ||
                        from.scale[0] <= to.scale[0] || from.scale[1] <= to.scale[1] ||
                        duplicate_mesh_name(donor.name) != duplicate_mesh_name(receiver.name)) {
                        continue;
                    }
                    if (matching_lightmap_surface(receiver, donor, axis,
                            {.5f / (width * from.scale[0]), .5f / (height * from.scale[1])})) {
                        receiver.lightmap = from;
                    }
                }
            }
            for (const auto index : group.members) {
                drop[index] = instances[index].second.name.find("__c") != std::string::npos;
            }
        }
    }
    std::vector<std::pair<std::tuple<unsigned, unsigned, int, bool>, Instance>> kept;
    kept.reserve(instances.size());
    for (std::size_t i = 0; i < instances.size(); ++i) {
        if (!drop[i]) {
            kept.push_back(std::move(instances[i]));
        }
    }
    instances = std::move(kept);
}

// openVaim app/site/next/js/BiMsX6Xn.js:4221 (f74986c), bF: meshes whose tops sit at the same
// height (rounded to 1 mm) and whose footprints overlap are coplanar layers, such as paint,
// trim and blend overlays on a floor. Biggest footprint first, each overlapping layer is lifted
// 2 mm per layer index so the depth test has a gap to resolve instead of a tie.
constexpr float layer_lift = .002f;
constexpr float layer_key_step = .001f;

void fan_overlapping_layers(std::vector<std::pair<std::tuple<unsigned, unsigned, int, bool>,
                                                  Instance>>& instances)
{
    struct Entry {
        std::size_t index;
        BoundingBox box;
        float area;
    };
    std::map<long long, std::vector<Entry>> by_height;
    for (std::size_t i = 0; i < instances.size(); ++i) {
        const auto box = instance_bounds(instances[i].second);
        const float top = box.Center.y + box.Extents.y;
        if (!std::isfinite(top)) {
            continue;
        }
        by_height[std::llround(top / layer_key_step)].push_back(
            {i, box, 4 * box.Extents.x * box.Extents.z});
    }
    for (auto& [height, family] : by_height) {
        if (family.size() < 2) {
            continue;
        }
        std::ranges::sort(family, [&](const Entry& a, const Entry& b) {
            if (a.area != b.area) {
                return a.area > b.area;
            }
            return instances[a.index].second.name < instances[b.index].second.name;
        });
        std::vector<unsigned> layer(family.size(), 0);
        for (std::size_t a = 1; a < family.size(); ++a) {
            std::set<unsigned> taken;
            for (std::size_t l = 0; l < a; ++l) {
                const auto& u = family[a].box;
                const auto& v = family[l].box;
                if (u.Center.x - u.Extents.x <= v.Center.x + v.Extents.x &&
                    u.Center.x + u.Extents.x >= v.Center.x - v.Extents.x &&
                    u.Center.z - u.Extents.z <= v.Center.z + v.Extents.z &&
                    u.Center.z + u.Extents.z >= v.Center.z - v.Extents.z) {
                    taken.insert(layer[l]);
                }
            }
            unsigned next = 0;
            while (taken.contains(next)) {
                ++next;
            }
            layer[a] = next;
            if (next != 0) {
                instances[family[a].index].second.world._42 += static_cast<float>(next) * layer_lift;
            }
        }
    }
}

Geometry build_geometry(const assets::Scene& scene, const json& metadata, const json& pvs,
                        bool remove_details)
{
    // openVaim app/site/next/js/BiMsX6Xn.js:4221 (f74986c), uF and pU.
    using SourceKey = std::tuple<unsigned, unsigned, int, bool>;
    std::vector<std::pair<SourceKey, Instance>> instances;
    std::map<SourceKey, std::vector<Instance>> source_batches;
    std::vector<unsigned> children(scene.nodes.size());
    for (const auto& node : scene.nodes) {
        if (node.parent < children.size()) {
            ++children[node.parent];
        }
    }
    const auto dfs = scene_order(scene);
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
            if (remove_details && !(mesh.primitives.size() == 1 && children[id]) &&
                disposable_name(detail_name(scene, mesh, id, mesh.primitives.size() > 1)) &&
                world_sphere_radius(primitive, matrix) <= 2.5f) {
                continue;
            }
            instances.emplace_back(SourceKey{node.mesh, i, lm.atlas, determinant < 0},
                                   Instance{&primitive, matrix, lm, batch_name(scene, id),
                                            determinant,
                                            static_cast<std::uint64_t>(dfs[id]) * 4096 + i});
        }
    }
    drop_legacy_duplicates(scene, instances, metadata);
    fan_overlapping_layers(instances);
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
    using DrawKey = std::tuple<unsigned, int, int, int, int, unsigned>;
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
            const DrawKey draw{material, instance.lightmap.atlas, cell(world._41),
                               cell(world._42), cell(world._43), bit};
            auto& entry = draws[draw];
            entry.instances.push_back(&instance);
            if (object_complete) {
                entry.object_bits.push_back(pvs_object_bits.at(instance.name));
                // Vista geometry and the Canyon ceiling light can extend beyond the views
                // covered by their object bake. Keep the ceiling light match to its family.
                if (instance.name.starts_with("Vista_") ||
                    instance.name.starts_with("FactoryInterior_0_CeilingLight")) {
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
    for (auto& [key, draw] : draws) {
        const auto [material, atlas, x, y, z, bits] = key;
        const auto& instances = draw.instances;
        Batch batch;
        batch.material = material;
        batch.atlas = atlas;
        batch.start = static_cast<unsigned>(result.indices.size());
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
            batch.door = door_of(first.name);
        }
        for (const auto* instance : instances) {
            append_geometry(result, batch, *instance);
        }
        result.batches.push_back(std::move(batch));
    }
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

// openVaim app/site/next/js/BiMsX6Xn.js:4164,4221 (f74986c), dL, HF, zF and VF.
Lighting read_lighting(const json& metadata)
{
    constexpr float radians = std::numbers::pi_v<float> / 180;
    Lighting result;
    result.sun.direction = {0.25f, 0.8660254f, 0.4330127f};
    result.sun.color = color({255, 227, 198});
    result.sun.intensity = 2.24f;
    result.sky.color = color({249, 252, 255});
    result.sky.intensity = .93f;
    float sun_source_intensity = 0;
    bool found_sky = false;
    for (const auto& src : metadata.at("lights")) {
        if (!src.at("affectsWorld").get<bool>() || !src.at("visible").get<bool>()) {
            continue;
        }
        const auto kind = src.at("kind").get<std::string>();
        const auto loc = src.at("loc").get<Float3>();
        const auto rot = src.at("rot").get<Float3>();
        const float pitch = rot[0] * radians;
        const float yaw = rot[1] * radians;
        Light light;
        light.position = {loc[1] * .01f, loc[2] * .01f, -loc[0] * .01f};
        light.direction = {-std::cos(pitch) * std::sin(yaw), -std::sin(pitch),
                           std::cos(pitch) * std::cos(yaw)};
        light.color = color(src.at("color"));
        light.intensity = src.at("intensity").get<float>();
        // Some maps keep a dim editor directional beside the real sun (Ascent: intensity 1
        // pointing up, listed before the intensity 7 sun), so the brightest one wins.
        if (kind == "directional" && light.intensity > sun_source_intensity) {
            sun_source_intensity = light.intensity;
            light.intensity *= .45f;
            result.sun = light;
            result.sun_static = src.value("mobility", std::string{"EComponentMobility::Static"}) ==
                "EComponentMobility::Static";
            result.bake_sun_shadows = !result.sun_static && src.value("castShadows", true);
        } else if (kind == "sky" && !found_sky) {
            light.intensity *= .5f * .45f;
            result.sky = light;
            found_sky = true;
        } else if ((kind == "point" || kind == "spot" || kind == "rect") && light.intensity > 0) {
            light.radius = src.at("radius").get<float>() * .01f;
            if (light.radius <= 0) {
                light.radius = 20;
            }
            light.spot = kind == "spot";
            if (light.spot) {
                const float cone = std::clamp(src.at("outerCone").get<float>() * radians, .05f,
                                              std::numbers::pi_v<float> / 2 - .01f);
                light.outer = std::cos(cone);
                light.inner = std::cos(std::clamp(src.at("innerCone").get<float>() * radians,
                                                  0.0f, cone));
            }
            result.locals.push_back(light);
        }
    }
    const auto& fogs = metadata.at("fogs");
    if (!fogs.empty()) {
        const auto& fog = fogs.front();
        result.fog_color = fog.at("color").get<Float3>();
        result.fog_density = fog.at("density").get<float>();
        result.fog_start = fog.at("startDistance").get<float>() * .01f;
        result.fog_opacity = fog.at("maxOpacity").get<float>();
    }
    return result;
}

}
}
