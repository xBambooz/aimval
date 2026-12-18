#include "viewmodel.hpp"
#include "agents/kayo_tints.hpp"
#include "av/render/scene_target.hpp"
#include "fpgraph.hpp"
#include "muzzle.hpp"
#include "procedural.hpp"
#include "rig.hpp"
#include "skin_fx.hpp"
#include "vfx/system.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/skin_family.hpp"
#include "av/core/sight.hpp"
#include "av/render/d3d11_renderer.hpp"

#include "../shader_bytecode.hpp"
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <optional>
#include <ranges>
#include <sstream>
#include <unordered_map>

namespace av {
vm::MaterialTrack vm::material_track(const nlohmann::json& data)
{
    MaterialTrack track;
    track.duration = data.at("duration").get<float>();
    const auto& keys = data.at("keys");
    if (!(track.duration > 0) || !std::isfinite(track.duration) || !keys.is_array() || keys.empty()) {
        throw std::runtime_error("Invalid material timeline");
    }
    for (const auto& source : keys) {
        MaterialTrack::Key key{source.at("Time").get<float>(), source.at("Value").get<float>(),
            source.value("ArriveTangent", 0.f), source.value("LeaveTangent", 0.f)};
        const auto mode = source.at("InterpMode").get<std::string>();
        if (mode == "RCIM_Constant") key.mode = MaterialTrack::Key::constant;
        else if (mode == "RCIM_Cubic") key.mode = MaterialTrack::Key::cubic;
        else if (mode != "RCIM_Linear") throw std::runtime_error("Invalid material interpolation");
        if (!std::isfinite(key.time) || !std::isfinite(key.value) || !std::isfinite(key.arrive) ||
            !std::isfinite(key.leave) || (!track.keys.empty() && key.time <= track.keys.back().time)) {
            throw std::runtime_error("Invalid material key");
        }
        track.keys.push_back(key);
    }
    return track;
}

std::optional<float> vm::MaterialTrack::sample(float seconds) const
{
    if (keys.empty() || !(seconds >= 0 && seconds < duration)) return {};
    if (seconds <= keys.front().time) return keys.front().value;
    for (std::size_t i = 1; i < keys.size(); ++i) {
        const auto& a = keys[i - 1];
        const auto& b = keys[i];
        if (seconds >= b.time) continue;
        if (a.mode == Key::constant) return a.value;
        const float span = b.time - a.time;
        const float t = (seconds - a.time) / span;
        if (a.mode == Key::linear) return std::lerp(a.value, b.value, t);
        // Unreal tangents are in units per second.
        return std::lerp(a.value, b.value, t * t * (3 - 2 * t)) +
            span * t * (1 - t) * ((1 - t) * a.leave - t * b.arrive);
    }
    return keys.back().value;
}

namespace {
using Microsoft::WRL::ComPtr;
using nlohmann::json;
using namespace vm;

struct Vertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    std::array<std::uint8_t, 4> joints;
    std::array<std::uint8_t, 4> weights;
    glm::vec4 tangent{0};
};

struct MaterialFade {
    MaterialTrack mask, offset;
    glm::vec4 bounds{}, noise{}, edge{}, emission{};
    float row{};
    std::array<ID3D11ShaderResourceView*, 2> maps{};
};

struct MaterialEffects {
    std::optional<MaterialFade> equip, reload;
    MaterialTrack inspect;
    glm::vec3 inspect_color{};
    glm::vec4 fresnel{};
    ID3D11ShaderResourceView* fresnel_lut{};
};

struct Material {
    std::shared_ptr<MaterialEffects> tracks;
    unsigned sight_slot{};
    std::string name;
    std::array<ID3D11ShaderResourceView*, 6> textures{};
    std::array<ID3D11ShaderResourceView*, 6> valorant_textures{};
    std::array<ID3D11ShaderResourceView*, 2> skin_textures{};
    std::array<ID3D11ShaderResourceView*, 2> valorant_skin_textures{};
    ID3D11ShaderResourceView* arm_mask{nullptr};
    ID3D11ShaderResourceView* valorant_arm_mask{nullptr};
    glm::vec4 arm_mask_info{0};
    glm::vec4 tint{1};
    glm::vec4 values{1, 1, .85f, 0};
    glm::vec4 emissive{0};
    // x = emissive mask source: 0 glow.rgb, 1 AEM green, 2 albedo alpha (Kuronami decals).
    glm::vec4 glow_mask{0};
    // x = Kuronami material mode: 1 standard steel, 2 black steel, 3 standard water, 4 black water.
    glm::vec4 kuronami{0};
    glm::vec4 surface{1, 0, 0, 0};
    // Iridescent body (1P_Iridescence3): diffuse offset, mask contrast, mask intensity. Zero
    // intensity is off.
    glm::vec4 iridescence{0};
    // x = albedo lift, y = albedo floor (upstream skinMaterials albedoLift/albedoFloor).
    glm::vec4 albedo{0};
    glm::vec4 skin_mode{0};
    glm::vec4 skin_params{0};
    glm::vec4 skin_params2{0};
    glm::vec4 skin_color{0};
    glm::vec4 skin_color2{0};
    MaterialTrack midas_scroll_curve, midas_opacity_curve;
    bool transparent{};
    // Upstream's Edge energy overlays draw additively (three.js AdditiveBlending, SrcAlpha/One).
    bool additive{};
};

struct Group {
    unsigned first{};
    unsigned count{};
    Material material;
};

struct Mesh {
    ComPtr<ID3D11Buffer> vertices;
    ComPtr<ID3D11Buffer> indices;
    std::vector<Group> groups;
    bool arms{};
    int component_bone{-1};
};

struct LocalLightConstants {
    glm::vec4 position_radius{0};
    glm::vec4 color{0};
    glm::vec4 direction_outer{0, 0, 0, -1};
    glm::vec4 inner{1, 0, 0, 0};
};

struct Constants {
    std::array<glm::mat4, 256> palette{};
    glm::mat4 projection;
    glm::vec4 tint;
    glm::vec4 material;
    glm::vec4 emissive;
    glm::vec4 glow_mask;
    glm::vec4 kuronami;
    glm::vec4 view_time;
    glm::vec4 surface;
    glm::vec4 iridescence;
    glm::vec4 lighting_flags{0};
    glm::vec4 sun_direction{0.514496f, 0.857493f, 0.0f, 0.0f};
    glm::vec4 sun_color{1.6f, 1.42f, 1.19f, 0.0f};
    glm::vec4 sky_light{0.55f, 0.62f, 0.72f, 0.0f};
    glm::vec4 sky_up{0, 1, 0, 0};
    std::array<float, 16> view_to_world{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::array<float, 16> shadow_matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    glm::vec4 shadow_params{0};
    std::array<LocalLightConstants, 4> locals{};
    glm::vec4 arm_tint{0};
    glm::vec4 arm_mask_info{0};
    glm::vec4 albedo{0};
    glm::vec4 skin_mode{0};
    glm::vec4 skin_params{0};
    glm::vec4 skin_params2{0};
    glm::vec4 skin_color{0};
    glm::vec4 skin_color2{0};
    glm::vec4 ambient_irradiance{0};
    glm::vec4 ambient_sh{0, 0, 0, 1};
    glm::vec4 fade_axis{}, fade_noise{}, fade_clip{}, fade_edge{}, fade_emit{}, fresnel{};
};

static_assert(offsetof(Constants, skin_mode) == 257 * 64 + 41 * 16);
static_assert(sizeof(Constants) == 257 * 64 + 54 * 16);

void require(HRESULT status, const char* action)
{
    if (FAILED(status)) {
        throw std::runtime_error(std::string(action) + " (" + std::to_string(status) + ")");
    }
}

ShaderBlob compile(const char* entry, const char* profile)
{
    static ShaderBytecode bytecode = ShaderBytecode::from_library("viewmodel");
    return bytecode.get(entry, profile);
}

ComPtr<ID3D11Buffer> buffer(ID3D11Device* device, unsigned bytes, unsigned binding,
                             const void* contents = nullptr)
{
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = bytes;
    desc.BindFlags = binding;
    desc.Usage = contents ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA initial{contents, 0, 0};
    ComPtr<ID3D11Buffer> result;
    require(device->CreateBuffer(&desc, contents ? &initial : nullptr, &result),
            "Create viewmodel buffer");
    return result;
}

struct ViewTexture {
    ComPtr<ID3D11ShaderResourceView> legacy;
    ComPtr<ID3D11ShaderResourceView> mipped;

    ID3D11ShaderResourceView* enhanced() const
    {
        return mipped ? mipped.Get() : legacy.Get();
    }
};

float srgb_to_linear(float value)
{
    return value <= .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
}

ViewTexture upload(ID3D11Device* device, const assets::Texture& texture,
                   bool color, bool flip)
{
    if (texture.format != assets::TextureFormat::rgba8 || texture.mips.empty()) {
        throw std::runtime_error("Expected RGBA8 viewmodel texture");
    }
    assets::Texture chain = texture;
    if (flip) {
        for (auto& mip : chain.mips) {
            const unsigned pitch = mip.width * 4;
            std::vector<std::uint8_t> flipped(mip.bytes.size());
            for (unsigned row = 0; row < mip.height; ++row) {
                std::copy_n(mip.bytes.data() + (mip.height - 1 - row) * pitch, pitch,
                            flipped.data() + row * pitch);
            }
            mip.bytes = std::move(flipped);
        }
    }
    const bool build_mips = chain.mips.size() == 1 &&
        (chain.mips.front().width > 1 || chain.mips.front().height > 1);
    if (build_mips) {
        static const auto linear = [] {
            std::array<float, 256> values{};
            for (unsigned i = 0; i < values.size(); ++i) {
                values[i] = srgb_to_linear(i / 255.0f);
            }
            return values;
        }();
        while (chain.mips.back().width > 1 || chain.mips.back().height > 1) {
            const auto& src = chain.mips.back();
            assets::TextureMip dst{std::max(1u, src.width / 2), std::max(1u, src.height / 2), {}};
            dst.bytes.resize(std::size_t{dst.width} * dst.height * 4);
            for (unsigned y = 0; y < dst.height; ++y) {
                const unsigned y0 = y * src.height / dst.height;
                const unsigned y1 = (y + 1) * src.height / dst.height;
                for (unsigned x = 0; x < dst.width; ++x) {
                    const unsigned x0 = x * src.width / dst.width;
                    const unsigned x1 = (x + 1) * src.width / dst.width;
                    const float count = static_cast<float>((x1 - x0) * (y1 - y0));
                    std::array<float, 4> sum{};
                    for (unsigned sy = y0; sy < y1; ++sy) {
                        for (unsigned sx = x0; sx < x1; ++sx) {
                            const auto offset = (std::size_t{sy} * src.width + sx) * 4;
                            for (unsigned c = 0; c < 4; ++c) {
                                const auto sample = src.bytes[offset + c];
                                sum[c] += color && c < 3 ? linear[sample] : sample / 255.0f;
                            }
                        }
                    }
                    const auto offset = (std::size_t{y} * dst.width + x) * 4;
                    for (unsigned c = 0; c < 4; ++c) {
                        float value = sum[c] / count;
                        if (color && c < 3) {
                            value = value <= .0031308f ? value * 12.92f :
                                1.055f * std::pow(value, 1.0f / 2.4f) - .055f;
                        }
                        dst.bytes[offset + c] = static_cast<std::uint8_t>(std::lround(value * 255));
                    }
                }
            }
            chain.mips.push_back(std::move(dst));
        }
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = chain.mips.front().width;
    desc.Height = chain.mips.front().height;
    desc.MipLevels = static_cast<UINT>(chain.mips.size());
    desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    data.reserve(chain.mips.size());
    for (const auto& mip : chain.mips) {
        data.push_back({mip.bytes.data(), mip.width * 4, 0});
    }
    ComPtr<ID3D11Texture2D> gpu;
    require(device->CreateTexture2D(&desc, data.data(), &gpu), "Upload viewmodel texture");
    ViewTexture result;
    require(device->CreateShaderResourceView(gpu.Get(), nullptr, &result.mipped),
            "View viewmodel texture");
    if (build_mips) {
        D3D11_SHADER_RESOURCE_VIEW_DESC legacy_desc{};
        result.mipped->GetDesc(&legacy_desc);
        legacy_desc.Texture2D.MipLevels = 1;
        require(device->CreateShaderResourceView(gpu.Get(), &legacy_desc, &result.legacy),
                "Create legacy viewmodel texture view");
    } else {
        result.legacy = result.mipped;
        result.mipped.Reset();
    }
    return result;
}

glm::vec4 vector4(const json& spec)
{
    const auto values = spec.get<std::array<float, 4>>();
    return {values[0], values[1], values[2], values[3]};
}

const assets::PackedBlob& blob(const assets::Pack& pack, std::string_view name)
{
    const auto found = std::ranges::find(pack.blobs, name, &assets::PackedBlob::name);
    if (found == pack.blobs.end()) {
        throw std::runtime_error("Missing packed viewmodel data: " + std::string(name));
    }
    return *found;
}

json parse(const assets::PackedBlob& source)
{
    const auto* first = reinterpret_cast<const char*>(source.bytes.data());
    return json::parse(first, first + source.bytes.size());
}

struct AnimationPack {
    json manifest;
    std::vector<std::byte> bytes;
};

std::optional<AnimationPack> animation_pack(const assets::Pack& pack, const FileLayers& layers,
                                             const std::string& path)
{
    if (path.empty()) {
        return std::nullopt;
    }
    const auto from_pack = std::ranges::find(pack.blobs, path + ".json",
                                             &assets::PackedBlob::name);
    if (from_pack != pack.blobs.end()) {
        return AnimationPack{parse(*from_pack), blob(pack, path + ".bin").bytes};
    }
    const auto manifest = layers.resolve(path + ".json");
    const auto payload = layers.resolve(path + ".bin");
    if (manifest && payload) {
        return AnimationPack{read_json(*manifest), assets::read_asset_bytes(*payload)};
    }
    return std::nullopt;
}

std::string graph_stem(std::string_view id)
{
    for (const std::string_view gun : {"vandal", "phantom", "guardian", "operator", "sheriff",
                                      "ghost"}) {
        if (id.find(gun) != std::string_view::npos) {
            return gun == "vandal" ? "viewmodel" : std::string(gun);
        }
    }
    return std::string(id);
}

std::string vector_text(glm::vec3 value)
{
    std::ostringstream text;
    text << '[' << std::fixed << std::setprecision(3) << value.x << ',' << value.y << ','
         << value.z << ']';
    return text.str();
}

float angle_degrees(glm::vec3 a, glm::vec3 b)
{
    if (glm::length(a) < 1e-6f || glm::length(b) < 1e-6f) {
        return 0;
    }
    const float cosine = std::clamp(glm::dot(glm::normalize(a), glm::normalize(b)), -1.f, 1.f);
    return glm::degrees(std::acos(cosine));
}

// Prints the animated bone frame and effect placements for AIMVAL_VFX_DIAG. View space is meters,
// the camera at the origin looking down -Z, so more negative Z is further down the barrel.
void write_placement_diag(const char* path, const Rig& gun, const std::vector<glm::mat4>& world,
                          const glm::mat4& mount, const glm::mat4& projection, unsigned width,
                          unsigned height, const std::vector<vfx::Placement>& placements)
{
    if (gun.names.size() != world.size()) {
        return;
    }
    std::ofstream out(path, std::ios::app);
    if (!out) {
        return;
    }
    // View space meters to pixels, the same projection the sprite shader uses.
    const auto project = [&](glm::vec3 point) {
        const auto clip = projection * glm::vec4{point, 1};
        const auto safe = std::abs(clip.w) > 1e-6f ? clip.w : 1e-6f;
        out << '[' << std::fixed << std::setprecision(0) << (clip.x / safe * .5f + .5f) * width
            << ',' << (.5f - clip.y / safe * .5f) * height << ']';
    };
    const auto bone_frame = [&](std::string_view name, glm::mat4& frame) {
        const auto index = gun.index(name);
        if (index < 0) {
            return false;
        }
        frame = mount * world[static_cast<std::size_t>(index)];
        return true;
    };
    glm::mat4 muzzle{1};
    glm::mat4 root{1};
    const bool has_muzzle = bone_frame("Muzzle", muzzle) || bone_frame("MuzzlePoint", muzzle);
    const bool has_root = bone_frame("Root", root);
    const auto muzzle_origin = glm::vec3{muzzle[3]};
    const auto barrel = has_root && has_muzzle
        ? muzzle_origin - glm::vec3{root[3]} : glm::vec3{0};
    out << "diag muzzle_origin=" << vector_text(muzzle_origin) << " root_origin="
        << vector_text(glm::vec3{root[3]}) << " barrel_axis=" << vector_text(barrel) << '\n';
    const std::array<std::string_view, 3> names{"x", "y", "z"};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto axis = glm::normalize(glm::vec3{muzzle[i]});
        out << "diag muzzle_axis_" << names[i] << '=' << vector_text(axis)
            << " barrel_angle=" << std::fixed << std::setprecision(1)
            << angle_degrees(axis, barrel) << '\n';
    }
    for (const auto& placement : placements) {
        const auto delta = placement.center - muzzle_origin;
        out << "diag effect=" << placement.effect << " bone=" << placement.bone
            << " active=" << (placement.active ? 1 : 0) << " life=" << std::fixed
            << std::setprecision(2) << placement.life << " center="
            << vector_text(placement.center) << " long_axis=" << vector_text(placement.long_axis)
            << " delta_from_muzzle=" << vector_text(delta) << " long_axis_barrel_angle="
            << std::setprecision(1) << angle_degrees(placement.long_axis, barrel) << '\n';
        if (!placement.effect.starts_with("muzzle")) {
            continue;
        }
        // Reproduce the shader's billboard so the quad can be compared with the rendered flame.
        // A sprite projects an axis locked long axis into the camera facing plane; a beam does not.
        const auto eye = glm::normalize(placement.center);
        glm::vec3 along{0, 1, 0};
        glm::vec3 across{1, 0, 0};
        if (placement.axis_locked) {
            along = placement.long_axis;
            if (placement.sprite) {
                along = along - eye * glm::dot(along, eye);
                if (glm::length(along) < 1e-3f) {
                    along = glm::cross(glm::vec3{1, 0, 0}, eye);
                }
                along = glm::normalize(along);
            }
            across = glm::normalize(glm::cross(along, eye));
        }
        const auto length = placement.extent.y * .01f;
        const auto width_cm = placement.extent.x * .01f;
        out << "diag quad along=" << vector_text(along) << " across=" << vector_text(across)
            << " corners=";
        if (placement.sprite) {
            // uv (0,0), (1,0), (0,1), (1,1) through the sprite branch of vs_main.
            for (const auto [u, v] : {std::pair{0.f, 0.f}, {1.f, 0.f}, {0.f, 1.f}, {1.f, 1.f}}) {
                project(placement.center + across * (u - .5f) * width_cm +
                        along * (.5f - v + placement.pivot) * length);
                out << ' ';
            }
        } else {
            for (const auto [t, side] : {std::pair{0.f, -.5f}, {1.f, -.5f}, {0.f, .5f},
                                         {1.f, .5f}}) {
                project(placement.center + along * (t - placement.pivot) * length +
                        across * side * width_cm);
                out << ' ';
            }
        }
        out << '\n';
    }
    out.flush();
}

// port: app/site/next/js/DXHU7cEs.js:17 (ve) @f74986c
Mesh mesh(ID3D11Device* device, const json& manifest, std::span<const std::byte> payload,
          const std::string& name, const Rig& rig, bool is_arms,
          const std::vector<Material>& materials)
{
    const auto& spec = manifest.at(name);
    const auto count = spec.at("verts").get<std::size_t>();
    const auto triangles = spec.at("tris").get<std::size_t>();
    if (!count || count > 65536 || triangles > UINT_MAX / (3 * sizeof(std::uint16_t))) {
        throw std::runtime_error("Invalid viewmodel mesh dimensions");
    }
    auto data = section(manifest, payload, name + ".mesh");
    const auto positions = take<glm::vec3>(data, count);
    const auto normals = take<glm::vec3>(data, count);
    const auto uv = take<glm::vec2>(data, count);
    const auto joints = take<std::array<std::uint8_t, 4>>(data, count);
    const auto weights = take<std::array<std::uint8_t, 4>>(data, count);
    const auto indices = take<std::uint16_t>(data, triangles * 3);
    std::vector<glm::vec4> tangents;
    if (spec.contains("tangentOffset")) {
        const auto offset = spec.at("tangentOffset").get<std::size_t>();
        if (offset > payload.size()) {
            throw std::runtime_error("Invalid viewmodel tangent offset");
        }
        auto tangent_data = payload.subspan(offset);
        tangents = take<glm::vec4>(tangent_data, count);
    }
    std::vector<Vertex> vertices;
    vertices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& vertex = vertices.emplace_back(positions[i], normals[i], uv[i],
                                             joints[i], weights[i]);
        if (!tangents.empty()) {
            vertex.tangent = tangents[i];
        }
        for (std::size_t j = 0; j < 4; ++j) {
            if (vertex.weights[j] == 0) {
                vertex.joints[j] = 0;
            } else if (vertex.joints[j] >= rig.bind.size()) {
                throw std::runtime_error("Viewmodel mesh bone outside rig: mesh " + name +
                    " vertex " + std::to_string(i) + " uses bone " +
                    std::to_string(vertex.joints[j]) + " with a " +
                    std::to_string(rig.bind.size()) + " bone skeleton");
            }
        }
    }
    if (indices.empty() || std::ranges::any_of(indices, [count](auto i) { return i >= count; })) {
        throw std::runtime_error("Invalid viewmodel mesh indices");
    }
    Mesh result;
    result.arms = is_arms;
    result.vertices = buffer(device, static_cast<unsigned>(vertices.size() * sizeof(Vertex)),
                             D3D11_BIND_VERTEX_BUFFER, vertices.data());
    result.indices = buffer(device, static_cast<unsigned>(indices.size() * sizeof(std::uint16_t)),
                            D3D11_BIND_INDEX_BUFFER, indices.data());
    if (!spec.contains("groups")) {
        result.groups.push_back({0, static_cast<unsigned>(indices.size()), materials.front()});
    } else {
        for (const auto& group : spec.at("groups")) {
            const auto first = group.at("start").get<unsigned>();
            const auto length = group.at("count").get<unsigned>();
            const auto material = group.at("materialIndex").get<std::size_t>();
            if (first > indices.size() || length > indices.size() - first ||
                material >= materials.size()) {
                throw std::runtime_error("Invalid viewmodel material group");
            }
            result.groups.push_back({first, length, materials[material]});
        }
    }
    return result;
}

glm::vec3 compute_silencer_muzzle_offset(const json& manifest, std::span<const std::byte> payload,
                                         const Rig& arms, const Rig& gun, int gun_bone,
                                         int muzzle_bone, const glm::mat4& camera,
                                         const glm::mat4& attachment)
{
    if (muzzle_bone < 0 || gun_bone < 0 || !manifest.contains("silencer") ||
        !manifest.at("silencer").is_object() ||
        !manifest.at("offsets").contains("silencer.mesh")) {
        return {0.f, 0.f, 0.f};
    }
    const auto& spec = manifest.at("silencer");
    const auto count = spec.at("verts").get<std::size_t>();
    if (!count || count > 65536) {
        return {0.f, 0.f, 0.f};
    }
    auto data = section(manifest, payload, "silencer.mesh");
    const auto positions = take<glm::vec3>(data, count);
    (void)take<glm::vec3>(data, count); // normals
    (void)take<glm::vec2>(data, count); // uv
    const auto joints = take<std::array<std::uint8_t, 4>>(data, count);
    const auto weights = take<std::array<std::uint8_t, 4>>(data, count);

    const auto aw_bind = arms.world(arms.bind);
    const auto gw_bind = gun.world(gun.bind);
    const auto gun_mount_bind = camera * aw_bind[static_cast<std::size_t>(gun_bone)] * attachment;

    std::vector<glm::vec3> view_points;
    view_points.reserve(count);
    float min_z = std::numeric_limits<float>::infinity();
    for (std::size_t i = 0; i < count; ++i) {
        glm::vec4 skinned{0.f};
        float total_w = 0.f;
        for (std::size_t j = 0; j < 4; ++j) {
            const float w = static_cast<float>(weights[i][j]) / 255.f;
            if (w > 0.f && joints[i][j] < gw_bind.size()) {
                skinned += w * (gw_bind[joints[i][j]] * gun.inverse[joints[i][j]] *
                                glm::vec4(positions[i], 1.f));
                total_w += w;
            }
        }
        if (total_w > 0.f) {
            skinned /= total_w;
        } else {
            skinned = gw_bind[static_cast<std::size_t>(muzzle_bone)] * glm::vec4(positions[i], 1.f);
        }
        const auto view_pos = glm::vec3(gun_mount_bind * skinned);
        min_z = std::min(min_z, view_pos.z);
        view_points.push_back(view_pos);
    }
    if (!std::isfinite(min_z)) {
        return {0.f, 0.f, 0.f};
    }
    glm::vec3 sum{0.f};
    std::size_t hits = 0;
    for (const auto& p : view_points) {
        if (p.z <= min_z + 0.001f) {
            sum += p;
            ++hits;
        }
    }
    if (!hits) {
        return {0.f, 0.f, 0.f};
    }
    const glm::vec3 tip_view = sum / static_cast<float>(hits);
    const auto muzzle_world = gun_mount_bind * gw_bind[static_cast<std::size_t>(muzzle_bone)];
    return glm::vec3(glm::inverse(muzzle_world) * glm::vec4(tip_view, 1.f));
}

using ViewTextures = std::unordered_map<std::string, ViewTexture>;

const ViewTexture& texture_from(ID3D11Device* gpu, ViewTextures& textures,
                                const assets::Pack& source_pack, std::string name, bool color,
                                std::array<std::uint8_t, 4> fallback)
{
    const bool has_name = !name.empty();
    if (name.starts_with('/')) {
        name.erase(0, 1);
    } else if (has_name) {
        name.insert(0, "aim-viewmodel/");
    }
    const auto key = has_name ? name + (color ? ":color" : ":linear")
        : std::to_string(fallback[0]) + ":" + std::to_string(fallback[2]);
    if (const auto it = textures.find(key); it != textures.end()) {
        return it->second;
    }
    const auto found = std::ranges::find(source_pack.images, name, &assets::PackedImage::name);
    if (has_name && found == source_pack.images.end()) {
        throw std::runtime_error("Missing packed viewmodel texture: " + name);
    }
    const assets::Texture solid{assets::TextureFormat::rgba8, color,
        {{1, 1, {fallback.begin(), fallback.end()}}}};
    const bool flip = name.starts_with("aim-viewmodel/gaia-vandal-white-") ||
                      name.starts_with("aim-viewmodel/damascus-karambit-");
    return textures.emplace(key, upload(gpu, has_name ? found->texture : solid, color, flip))
        .first->second;
}

std::vector<Material> materials_from(ID3D11Device* gpu, ViewTextures& textures,
                                     const assets::Pack& source_pack, const json& spec,
                                     const json& overrides, bool is_arms = false)
{
    // port: app/site/next/js/DXHU7cEs.js:17 (Re, Be, Ge) @f74986c
    const auto optional_value = []<typename T>(const json& obj, std::string_view key,
                                               T fallback) -> T {
        if (!obj.is_object()) {
            return fallback;
        }
        const auto it = obj.find(key);
        if (it == obj.end() || it->is_null()) {
            return fallback;
        }
        return it->get<T>();
    };
    const auto optional_string = [&](const json& obj, std::string_view key,
                                     std::string fallback = {}) -> std::string {
        return optional_value(obj, key, std::move(fallback));
    };
    const auto optional_bool = [&](const json& obj, std::string_view key, bool fallback) -> bool {
        return optional_value(obj, key, fallback);
    };
    const auto optional_float = [&](const json& obj, std::string_view key, float fallback) -> float {
        return optional_value(obj, key, fallback);
    };
    std::vector<Material> result;
    for (const auto& settings : overrides) {
        Material& mat = result.emplace_back();
        if (settings.contains("materialEffects")) {
            const auto& fx = settings.at("materialEffects");
            auto& tracks = *(mat.tracks = std::make_shared<MaterialEffects>());
            const auto map = [&](const json& name, bool color) {
                return texture_from(gpu, textures, source_pack, name.get<std::string>(), color,
                                    {0, 0, 0, 255}).legacy.Get();
            };
            const auto vec = [](const json& data) {
                const auto v = data.get<std::array<float, 4>>();
                return glm::vec4{v[0], v[1], v[2], v[3]};
            };
            const auto fade = [&](const json& data) {
                MaterialFade f;
                f.mask = material_track(data.at("mask"));
                if (data.contains("offsetTrack")) f.offset = material_track(data.at("offsetTrack"));
                f.bounds = vec(data.at("bounds"));
                f.noise = vec(data.at("noise"));
                f.maps[0] = map(data.at("texture"), false);
                if (data.contains("lut")) {
                    f.maps[1] = map(data.at("lut"), true);
                    f.row = data.at("row").get<float>();
                    f.edge = vec(data.at("edge"));
                    f.emission = vec(data.at("emission"));
                }
                return f;
            };
            if (fx.contains("equip")) tracks.equip = fade(fx.at("equip"));
            if (fx.contains("reload")) tracks.reload = fade(fx.at("reload"));
            if (fx.contains("inspect")) {
                tracks.inspect = material_track(fx.at("inspect"));
                const auto c = fx.at("inspectColor").get<std::array<float, 3>>();
                tracks.inspect_color = {c[0], c[1], c[2]};
            }
            if (fx.contains("fresnel")) {
                tracks.fresnel = vec(fx.at("fresnel"));
                tracks.fresnel_lut = map(fx.at("lut"), true);
            }
        }
        mat.name = optional_string(settings, "name");
        mat.transparent = optional_string(settings, "alphaMode") == "BLEND";
        // Upstream unlitColor: a flat MeshBasicMaterial (toneMapped false) that ignores lighting.
        if (const auto unlit_it = settings.find("unlitColor");
            unlit_it != settings.end() && unlit_it->is_array()) {
            const auto unlit = unlit_it->get<std::array<float, 3>>();
            mat.tint = {unlit[0], unlit[1], unlit[2], 1.f};
            mat.skin_mode.z = 1.f;
            mat.transparent = false;
            continue;
        }
        const auto emit = [&]() -> std::array<float, 3> {
            if (const auto it = settings.find("emissiveFactor");
                it != settings.end() && it->is_array()) {
                return it->get<std::array<float, 3>>();
            }
            if (const auto it = spec.find("emissiveFactor");
                it != spec.end() && it->is_array()) {
                return it->get<std::array<float, 3>>();
            }
            return {0.f, 0.f, 0.f};
        }();
        mat.emissive = {emit[0], emit[1], emit[2], optional_float(settings, "alphaCutoff", 0.f)};
        if (const auto base_it = settings.find("baseColorFactor");
            base_it != settings.end() && !base_it->is_null()) {
            mat.tint = vector4(*base_it);
        }
        mat.values.x = optional_float(settings, "normalScale",
            optional_float(spec, "normalScale", 1.f));
        mat.values.y = optional_float(settings, "normalScaleY",
            optional_float(spec, "normalScaleY", mat.values.x));
        mat.values.z = optional_float(settings, "roughness",
            optional_float(spec, "roughness", is_arms ? .85f : .52f));
        mat.values.w = optional_float(settings, "metalness",
            optional_float(spec, "metalness", is_arms ? 0.f : .15f));
        if (!is_arms) {
            mat.surface.x = settings.empty() ? .45f : 1.f;
            mat.surface.y = .45f;
        }
        const auto maps_it = settings.find("materialMaps");
        const json maps = (maps_it != settings.end() && maps_it->is_object())
            ? *maps_it
            : json::object();
        const auto sigil = settings.find("sigilSurface");
        const bool has_sigil = sigil != settings.end() && sigil->is_object();
        if (has_sigil) {
            mat.surface.w = 1.f;
            const auto gain = sigil->at("emission").get<float>();
            mat.emissive = {gain, gain, gain, mat.emissive.w};
            mat.surface.y = optional_float(settings, "envMapIntensity", .45f);
        }
        // Upstream material calibration: diffuseColor = floor + (1 - floor) * pow(albedo, lift).
        if (const auto lift = settings.find("albedoLift");
            lift != settings.end() && !lift->is_null()) {
            mat.albedo = {optional_float(settings, "albedoLift", 0.f),
                          optional_float(settings, "albedoFloor", 0.f), 0.f, 0.f};
        }
        mat.additive = optional_bool(settings, "additive", false);
        const auto color = optional_string(maps, "map",
            optional_string(settings, "colorMap",
                optional_bool(settings, "baseColorTexture", true)
                    ? optional_string(spec, "texture") : ""));
        const auto normal = optional_string(maps, "normalMap",
            optional_string(settings, "normalMap",
                optional_bool(settings, "normalTexture", true)
                    ? optional_string(spec, "normalTexture") : ""));
        const auto orm = optional_string(maps, "roughnessMap",
            optional_string(settings, "ormMap",
                optional_bool(settings, "ormTexture", true)
                    ? optional_string(spec, "ormTexture") : ""));
        const auto explicit_emissive = optional_string(maps, "emissiveMap",
            optional_bool(settings, "emissiveTexture", true)
                ? optional_string(spec, "emissiveTexture") : "");
        const auto aem = optional_string(maps, "aoMap");
        const auto kuronami = optional_string(settings, "kuronamiMaps");
        mat.kuronami.x = kuronami == "standard-steel" ? 1.f
            : kuronami == "black-steel" ? 2.f
            : kuronami == "standard-water" ? 3.f
            : kuronami == "black-water" ? 4.f : 0.f;
        const bool decal_mask = kuronami == "decal";
        const bool aem_mask = !has_sigil && explicit_emissive.empty() && !decal_mask &&
            !aem.empty() && !kuronami.empty();
        // three.js alphaMap (upstream Edge overlays): a non-color mask that multiplies the
        // material alpha. AimVal samples it through the glow slot and keeps its linear bytes.
        const auto alpha_mask = optional_string(maps, "alphaMap",
            optional_string(settings, "alphaMap"));
        if (!alpha_mask.empty() && mat.additive) {
            // Multiply the whole outgoing color by the mask through alpha, like three.js.
            mat.albedo.z = 1.f;
        }
        const auto glow = has_sigil ? aem
            : !explicit_emissive.empty() ? explicit_emissive
            : !alpha_mask.empty() ? alpha_mask
            : aem_mask ? aem : "";
        if (decal_mask) {
            mat.glow_mask.x = 2.f;
        } else if (aem_mask) {
            mat.glow_mask.x = 1.f;
        }
        const auto team_mask = optional_string(maps, "teamMask",
            optional_string(settings, "teamMask", optional_string(spec, "teamMask")));
        if (!team_mask.empty()) {
            const auto& mask_tex = texture_from(gpu, textures, source_pack, team_mask, false, {0, 0, 0, 255});
            mat.arm_mask = mask_tex.legacy.Get();
            mat.valorant_arm_mask = mask_tex.enhanced();
            const int channel = optional_value(settings, "teamMaskChannel",
                optional_value(spec, "teamMaskChannel", 0));
            mat.arm_mask_info = {static_cast<float>(channel), 1.f, 0.f, 0.f};
        }
        if (const auto iri_it = settings.find("iridescence");
            iri_it != settings.end() && iri_it->is_object()) {
            const auto& iridescence = *iri_it;
            if (optional_value(iridescence, "mode", 1) == 2) {
                mat.iridescence = {optional_float(iridescence, "minU", .77f),
                                   optional_float(iridescence, "maxU", .83f),
                                   optional_float(iridescence, "sheen", .03f), 2.f};
            } else {
                const float intensity = optional_float(iridescence, "intensity", 0.f);
                mat.iridescence = {optional_float(iridescence, "diffuseOffset", 0.f),
                                   optional_float(iridescence, "contrast", 1.f),
                                   intensity, intensity > 0 ? 1.f : 0.f};
            }
        }
        const bool linear_glow = settings.contains("innerGlow") || has_sigil || aem_mask || !alpha_mask.empty() ||
            glow.find("-orm.") != std::string::npos ||
            glow.find("-aem.") != std::string::npos || glow.find("_AEM.") != std::string::npos;
        std::string extra_tex0;
        std::string extra_tex1;
        bool extra_tex0_color{true};
        bool extra_tex1_color{false};
        if (settings.contains("innerGlow")) {
            const auto& inner = settings.at("innerGlow");
            const auto rgb = inner.at("color").get<std::array<float, 3>>();
            const auto brightness = inner.at("brightness").get<float>();
            const auto power = inner.at("power").get<float>();
            if (glow.empty() || !std::isfinite(brightness) || brightness < 0.f ||
                !std::isfinite(power) || power <= 0.f ||
                !std::ranges::all_of(rgb, [](float x) { return std::isfinite(x) && x >= 0.f; })) {
                throw std::runtime_error("Invalid inner glow material: " + mat.name);
            }
            mat.skin_mode.x = 11.f;
            mat.skin_color = {rgb[0], rgb[1], rgb[2], brightness};
            mat.skin_params.x = power;
        } else if (const auto gaia_blue = optional_string(settings, "gaiaBlueFinish"); !gaia_blue.empty()) {
            mat.skin_mode.x = (gaia_blue == "bark") ? 3.f : 4.f;
        } else if (settings.contains("midasEnvironment") &&
                   !settings.at("midasEnvironment").is_null() &&
                   settings.at("midasEnvironment") != false && !glow.empty()) {
            mat.skin_mode.x = 5.f;
        } else if (optional_bool(settings, "midasTrim", false)) {
            mat.skin_mode.x = 6.f;
        } else if (const auto midas_it = settings.find("midasAnimation");
                   midas_it != settings.end() && midas_it->is_object()) {
            const auto& ma = *midas_it;
            const bool is_red = ma.value("kind", std::string{}) == "red";
            mat.skin_mode.x = is_red ? 7.f : 8.f;
            mat.skin_mode.y = 1.f;
            mat.transparent = true;
            extra_tex0 = optional_string(maps, "midasMain");
            extra_tex1 = optional_string(maps, "midasNoise");
            extra_tex0_color = false;
            const auto sp = ma.value("speed", std::array<float, 2>{0.f, 0.f});
            const auto tl = ma.value("tile", std::array<float, 2>{1.f, 1.f});
            mat.skin_params2 = {sp[0], sp[1], tl[0], tl[1]};
            mat.skin_params.z = ma.value("mainPower", 1.f);
            mat.skin_params.w = std::abs(ma.value("noiseStrength", 0.f));
            const auto nsp = ma.value("noiseSpeed", std::array<float, 2>{0.f, 0.f});
            const auto ntl = ma.value("noiseTile", std::array<float, 2>{1.f, 1.f});
            mat.skin_color2 = {nsp[0], nsp[1], ntl[0], ntl[1]};
            mat.skin_color = mat.tint;
            if (const auto c_it = ma.find("curves"); c_it != ma.end() && c_it->is_object()) {
                const auto read_curve = [&](const char* cname, MaterialTrack& dst) {
                    if (const auto k_it = c_it->find(cname); k_it != c_it->end() && k_it->is_array()) {
                        dst.duration = std::numeric_limits<float>::max();
                        for (const auto& pt : *k_it) {
                            dst.keys.push_back({pt.value("Time", 0.f), pt.value("Value", 0.f)});
                        }
                    }
                };
                read_curve("Line Scroll", mat.midas_scroll_curve);
                read_curve("Opacity", mat.midas_opacity_curve);
            }
        } else if (const auto rc_it = settings.find("reconProjectedCamo");
                   rc_it != settings.end() && rc_it->is_object()) {
            const auto& rc = *rc_it;
            mat.skin_mode.x = 9.f;
            const auto mode_s = rc.value("mode", std::string{});
            mat.skin_params.x = mode_s == "darkUpper" ? 2.f : (mode_s == "upper" ? 1.f : 0.f);
            if (mode_s == "darkUpper") {
                mat.skin_params2.x = rc.value("lowerCm", 0.f);
                mat.skin_params2.y = rc.value("upperCm", 0.f);
            } else {
                const auto off = rc.value("offset", std::array<float, 3>{0.f, 0.f, 0.f});
                mat.skin_params2 = {off[0], off[1], off[2], 0.f};
            }
        } else if (const auto ch_it = settings.find("championsSourceSurface");
                   ch_it != settings.end() && ch_it->is_object()) {
            const auto& ch = *ch_it;
            const auto& sc = ch.at("scalars");
            const auto& col = ch.at("colors");
            mat.skin_mode.x = 10.f;
            const float width = sc.value("Color Texture Scale", 27.f);
            const float height = width * sc.value("Ratio Divisor", .25f);
            mat.skin_params2 = {sc.value("Texture Offset U", 0.f), sc.value("Texture Offset V", 0.f),
                                width, height};
            mat.skin_params.w = ch.value("logo", true) ? 1.f : 0.f;
            const auto l_col = col.value("Logo Emissive Color", std::array<float, 3>{1.5f, 1.f, .3f});
            const auto e_col = col.value("Emissive Color", std::array<float, 3>{1.f, .64f, .11f});
            mat.skin_color = {l_col[0], l_col[1], l_col[2], ch.value("mvpLogoIntensity", 8.f)};
            mat.skin_color2 = {e_col[0], e_col[1], e_col[2], sc.value("Emissive Intensity", 0.f)};
            extra_tex0 = optional_string(maps, "championsLogo");
            extra_tex0_color = false;
        }
        const std::array<const ViewTexture*, 6> bound{
            &texture_from(gpu, textures, source_pack, color, true, {255, 255, 255, 255}),
            &texture_from(gpu, textures, source_pack, normal, false, {128, 128, 255, 255}),
            &texture_from(gpu, textures, source_pack, orm, false, {255, 255, 255, 255}),
            &texture_from(gpu, textures, source_pack, glow, !linear_glow, {255, 255, 255, 255}),
            &texture_from(gpu, textures, source_pack, optional_string(maps, "iridescenceMask"), false, {0, 0, 0, 255}),
            &texture_from(gpu, textures, source_pack, optional_string(maps, "iridescenceGradient"), true, {255, 255, 255, 255})};
        for (std::size_t slot = 0; slot < bound.size(); ++slot) {
            mat.textures[slot] = bound[slot]->legacy.Get();
            mat.valorant_textures[slot] = bound[slot]->enhanced();
        }
        const std::array<const ViewTexture*, 2> extra_bound{
            &texture_from(gpu, textures, source_pack, extra_tex0, extra_tex0_color, {0, 0, 0, 255}),
            &texture_from(gpu, textures, source_pack, extra_tex1, extra_tex1_color, {255, 255, 255, 255})};
        for (std::size_t slot = 0; slot < extra_bound.size(); ++slot) {
            mat.skin_textures[slot] = extra_bound[slot]->legacy.Get();
            mat.valorant_skin_textures[slot] = extra_bound[slot]->enhanced();
        }
    }
    return result;
}

// Collection sights: the folding optical device upstream mounts on the gun's Reflex bone.
// port: app/site/aim-ads/reflex/device-runtime.mjs:4 (ah, inline device tracks) @91eb5be
struct SightTrack {
    std::size_t count{};
    float duration{};
    std::vector<int> bones;
    std::vector<float> values;

    [[nodiscard]] bool empty() const
    {
        return bones.empty() || count == 0;
    }

    void sample(float time, Pose& pose) const
    {
        if (empty()) {
            return;
        }
        const auto [a, b, alpha] = frames(time, duration, count, false);
        for (std::size_t i = 0; i < bones.size(); ++i) {
            if (bones[i] < 0) {
                continue;
            }
            const auto* x = values.data() + (a * bones.size() + i) * 7;
            const auto* y = values.data() + (b * bones.size() + i) * 7;
            auto& out = pose[static_cast<std::size_t>(bones[i])];
            out.position = glm::mix(glm::vec3{x[0], x[1], x[2]},
                                   glm::vec3{y[0], y[1], y[2]}, alpha);
            auto from = glm::quat{x[6], x[3], x[4], x[5]};
            auto to = glm::quat{y[6], y[3], y[4], y[5]};
            // three.js slerpQuaternions walks the short arc; flip the target when the dot is
            // negative so a sign-flipped export does not spin the wing the long way.
            if (glm::dot(from, to) < 0.f) {
                to = -to;
            }
            out.rotation = glm::normalize(glm::slerp(from, to, alpha));
        }
    }
};

std::optional<SightTrack> read_sight_track(const json& anim, const Rig& rig)
{
    if (!anim.is_object() || !anim.contains("tracks")) {
        return std::nullopt;
    }
    const auto count = anim.at("frames").get<std::size_t>();
    if (!count) {
        return std::nullopt;
    }
    SightTrack track;
    track.count = count;
    track.duration = anim.value("duration", 0.f);
    const auto& tracks = anim.at("tracks");
    track.bones.assign(rig.bind.size(), -1);
    std::vector<int> slots(rig.bind.size(), -1);
    for (std::size_t i = 0; i < rig.bind.size(); ++i) {
        if (tracks.contains(rig.names[i])) {
            track.bones[i] = static_cast<int>(i);
            slots[i] = static_cast<int>(i);
        }
    }
    track.values.assign(count * track.bones.size() * 7, 0.f);
    for (std::size_t i = 0; i < rig.bind.size(); ++i) {
        if (slots[i] < 0) {
            continue;
        }
        const auto& frames_json = tracks.at(rig.names[i]);
        // Each track is one flat array of `frames` seven-float samples.
        if (frames_json.size() != count * 7) {
            throw std::runtime_error("Sight animation frame count mismatch");
        }
        for (std::size_t f = 0; f < count; ++f) {
            auto* out = track.values.data() + (f * track.bones.size() + i) * 7;
            for (std::size_t c = 0; c < 7; ++c) {
                out[c] = frames_json.at(f * 7 + c).get<float>();
            }
        }
    }
    return track;
}

struct SightData {
    av::sight::Route route;
    Rig rig;
    std::string socket_name;
    int socket{-1};
    unsigned vertices{};
    glm::vec3 bind_min{};
    glm::vec3 bind_max{};
    glm::vec3 glow_center{};
    float montage_open{};
    float montage_close{};
    std::optional<SightTrack> open;
    std::optional<SightTrack> idle;
    std::optional<SightTrack> close;
    std::optional<Pose> open_pose;
    glm::vec3 tritium{1.f};
    glm::vec3 reticle_color{1.f};
    std::vector<ViewTexture> views;
    Mesh body;
    Mesh glow;
    Mesh reticle;
    Mesh ring;
    // Gaia crystal reticle (Lens) and wing projectors (R_Wing, L_Wing), bone local geometry,
    // plus Primordium fiery Lens reticle.
    struct Effect {
        Mesh mesh;
        int bone{-1};
        bool projector{};
        bool primordium{};
        float delay{};
        float lifetime{};
        int loops{};
        float kind{};
    };
    std::vector<Effect> effects;
};

ViewTexture sight_view(ID3D11Device* gpu, const assets::Pack* source, const std::string& name,
                       bool color)
{
    if (name.empty()) {
        assets::Texture solid;
        solid.format = assets::TextureFormat::rgba8;
        solid.srgb = color;
        solid.mips.push_back({1, 1, {255, 255, 255, 255}});
        return upload(gpu, solid, color, false);
    }
    if (source) {
        const auto found = std::ranges::find(source->images, name, &assets::PackedImage::name);
        if (found != source->images.end()) {
            return upload(gpu, found->texture, color, false);
        }
    }
    throw std::runtime_error("Missing packed sight texture " + name);
}

// Builds the device mesh from the manifest's own vertex layout (one bone per vertex, float
// attributes), which differs from the viewmodel `<part>.mesh` layout.
Mesh sight_mesh(ID3D11Device* gpu, const json& device, std::span<const std::byte> bin,
                const std::vector<Group>& groups)
{
    const auto count = device.at("vertices").get<std::size_t>();
    const auto indices_count = device.at("indices").get<std::size_t>();
    if (!count || count > 65536 || !indices_count ||
        indices_count > UINT_MAX / sizeof(std::uint16_t)) {
        throw std::runtime_error("Invalid sight mesh dimensions");
    }
    const auto& offsets = device.at("offsets");
    const auto section = [&](const char* key, std::size_t bytes) {
        const auto start = offsets.at(key).get<std::size_t>();
        if (start > bin.size() || bytes > bin.size() - start) {
            throw std::runtime_error(std::string("Invalid sight mesh range ") + key);
        }
        return bin.subspan(start, bytes);
    };
    auto positions = section("pos", count * sizeof(glm::vec3));
    auto normals = section("nrm", count * sizeof(glm::vec3));
    auto uvs = section("uv", count * sizeof(glm::vec2));
    auto bones = section("bone", count);
    auto indices = section("idx", indices_count * sizeof(std::uint16_t));
    const auto pos = take<glm::vec3>(positions, count);
    const auto nrm = take<glm::vec3>(normals, count);
    const auto uv = take<glm::vec2>(uvs, count);
    const auto joint = take<std::uint8_t>(bones, count);
    auto index = take<std::uint16_t>(indices, indices_count);
    std::vector<Vertex> vertices;
    vertices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& vertex = vertices.emplace_back(pos[i], nrm[i], uv[i],
            std::array<std::uint8_t, 4>{joint[i], 0, 0, 0},
            std::array<std::uint8_t, 4>{255, 0, 0, 0});
        (void)vertex;
    }
    if (std::ranges::any_of(index, [count](auto i) { return i >= count; })) {
        throw std::runtime_error("Invalid sight mesh indices");
    }
    Mesh result;
    result.vertices = buffer(gpu, static_cast<unsigned>(vertices.size() * sizeof(Vertex)),
                             D3D11_BIND_VERTEX_BUFFER, vertices.data());
    result.indices = buffer(gpu, static_cast<unsigned>(index.size() * sizeof(std::uint16_t)),
                            D3D11_BIND_INDEX_BUFFER, index.data());
    result.groups = groups;
    return result;
}

// Kuronami's lens reticle is a plane on the Lens bone (app/site/aim-ads/reflex/kuronami-runtime.mjs:74).
Mesh sight_reticle(ID3D11Device* gpu, const json& data, int lens, const Material& material)
{
    const auto width = data.at("reticle").at("width").get<float>();
    const auto height = data.at("reticle").at("height").get<float>();
    const auto offset_y = data.at("reticle").value("offsetY", 0.f);
    const std::array<glm::vec3, 4> pos{
        glm::vec3{-width * .5f, offset_y - height * .5f, 0.f},
        glm::vec3{width * .5f, offset_y - height * .5f, 0.f},
        glm::vec3{width * .5f, offset_y + height * .5f, 0.f},
        glm::vec3{-width * .5f, offset_y + height * .5f, 0.f}};
    // The three.js plane's v axis is flipped by the material's repeat.y = -1, offset.y = 1.
    const std::array<glm::vec2, 4> uv{glm::vec2{0.f, 1.f}, glm::vec2{1.f, 1.f},
                                      glm::vec2{1.f, 0.f}, glm::vec2{0.f, 0.f}};
    std::vector<Vertex> vertices;
    vertices.reserve(4);
    for (std::size_t i = 0; i < 4; ++i) {
        vertices.emplace_back(pos[i], glm::vec3{0.f, 0.f, 1.f}, uv[i],
            std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(std::max(lens, 0)), 0, 0, 0},
            std::array<std::uint8_t, 4>{255, 0, 0, 0});
    }
    const std::array<std::uint16_t, 6> index{0, 1, 2, 0, 2, 3};
    Mesh mesh;
    mesh.vertices = buffer(gpu, static_cast<unsigned>(vertices.size() * sizeof(Vertex)),
                           D3D11_BIND_VERTEX_BUFFER, vertices.data());
    mesh.indices = buffer(gpu, static_cast<unsigned>(index.size() * sizeof(std::uint16_t)),
                          D3D11_BIND_INDEX_BUFFER, index.data());
    mesh.groups.push_back({0, static_cast<unsigned>(index.size()), material});
    return mesh;
}

// The base red dot's holo reticle is a Niagara system upstream (ADS_Base_ProjectionPannel_VFX on
// the Lens bone, DXBC materials), which this engine does not run. This stands in for it: a thin
// ring broken at the four compass points with a centre dot, as a mask for the Lens plane.
assets::Texture red_dot_reticle_mask()
{
    constexpr unsigned size = 256;
    assets::Texture texture;
    texture.format = assets::TextureFormat::rgba8;
    texture.srgb = false;
    assets::TextureMip mip;
    mip.width = size;
    mip.height = size;
    mip.bytes.assign(static_cast<std::size_t>(size) * size * 4, 0);
    constexpr float pi = 3.14159265358979f;
    for (unsigned y = 0; y < size; ++y) {
        for (unsigned x = 0; x < size; ++x) {
            const float dx = (static_cast<float>(x) + .5f) / size * 2.f - 1.f;
            const float dy = (static_cast<float>(y) + .5f) / size * 2.f - 1.f;
            const float radius = std::sqrt(dx * dx + dy * dy);
            const float angle = std::atan2(dy, dx);
            // Four gaps of 18 degrees centred on the axes.
            const float quarter = std::fmod(std::abs(angle) + pi * .25f, pi * .5f) - pi * .25f;
            const bool gap = std::abs(quarter) > pi * .25f - pi * .05f;
            float mask = 0.f;
            if (!gap) {
                mask = std::clamp(1.f - std::abs(radius - .9f) / .035f, 0.f, 1.f);
            }
            mask = std::max(mask, std::clamp(1.f - radius / .045f, 0.f, 1.f));
            const auto value = static_cast<std::uint8_t>(std::lround(mask * 255.f));
            auto* texel = mip.bytes.data() + (static_cast<std::size_t>(y) * size + x) * 4;
            texel[0] = texel[1] = texel[2] = texel[3] = value;
        }
    }
    texture.mips.push_back(std::move(mip));
    return texture;
}

// port: app/site/next/js/CnrSARj_.js Cw (aimFxRotation) with the Y reflection that
// app/site/aim-ads/reflex/gaia-runtime.mjs:95 wraps around it @e2f5531
glm::mat3 fx_rotation(float roll, float pitch, float yaw)
{
    constexpr float rad = 3.14159265358979f / 180.f;
    const float q = std::sin(pitch * rad);
    const float i = std::cos(pitch * rad);
    const float e = std::sin(yaw * rad);
    const float p = std::cos(yaw * rad);
    const float o = std::sin(roll * rad);
    const float f = std::cos(roll * rad);
    const float m[3][3] = {{i * p, i * e, q},
                           {o * q * p - f * e, o * q * e + f * p, -o * i},
                           {-(f * q * p + o * e), p * o - f * q * e, f * i}};
    constexpr float s[3] = {1.f, -1.f, 1.f};
    glm::mat3 result{1.f};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            // three's Matrix4.set rows are the transpose of m, then S * M * S.
            result[c][r] = s[r] * m[c][r] * s[c];
        }
    }
    return result;
}

// One Gaia effect mesh: positions are rotated into the bone's space on the CPU and skinned to
// that single bone, so the sight draws with palette = device_world * bone_world.
Mesh gaia_effect_mesh(ID3D11Device* gpu, const json& spec, const glm::mat3& rotation, int bone,
                      const Material& material, const glm::vec3& offset = glm::vec3{0.f})
{
    const auto position = spec.at("position").get<std::vector<float>>();
    const auto uv = spec.at("uv").get<std::vector<float>>();
    const auto index = spec.at("index").get<std::vector<std::uint16_t>>();
    const auto count = position.size() / 3;
    if (!count || uv.size() != count * 2 || index.empty() || index.size() % 3 != 0 ||
        std::ranges::any_of(index, [count](auto i) { return i >= count; })) {
        throw std::runtime_error("Invalid Gaia sight effect mesh");
    }
    std::vector<Vertex> vertices;
    vertices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const glm::vec3 p{position[i * 3], position[i * 3 + 1], position[i * 3 + 2]};
        vertices.emplace_back(rotation * p + offset, glm::vec3{0.f, 0.f, 1.f},
            glm::vec2{uv[i * 2], uv[i * 2 + 1]},
            std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(std::max(bone, 0)), 0, 0, 0},
            std::array<std::uint8_t, 4>{255, 0, 0, 0});
    }
    Mesh mesh;
    mesh.vertices = buffer(gpu, static_cast<unsigned>(vertices.size() * sizeof(Vertex)),
                           D3D11_BIND_VERTEX_BUFFER, vertices.data());
    mesh.indices = buffer(gpu, static_cast<unsigned>(index.size() * sizeof(std::uint16_t)),
                          D3D11_BIND_INDEX_BUFFER, index.data());
    mesh.groups.push_back({0, static_cast<unsigned>(index.size()), material});
    return mesh;
}

Mesh primordium_effect_mesh(ID3D11Device* gpu, const json& spec, const glm::mat4& transform,
                            int bone, const Material& material)
{
    const auto position = spec.at("position").get<std::vector<float>>();
    const auto uv = spec.at("uv").get<std::vector<float>>();
    const auto index = spec.at("index").get<std::vector<std::uint16_t>>();
    const auto count = position.size() / 3;
    if (!count || uv.size() != count * 2 || index.empty() || index.size() % 3 != 0 ||
        std::ranges::any_of(index, [count](auto i) { return i >= count; })) {
        throw std::runtime_error("Invalid Primordium sight effect mesh");
    }
    std::vector<float> color;
    if (spec.contains("color") && spec.at("color").is_array()) {
        color = spec.at("color").get<std::vector<float>>();
    }
    float peak = 1.f;
    for (const float c : color) {
        peak = std::max(peak, c);
    }
    const float color_scale = peak > 1.f ? 1.f / 255.f : 1.f;
    std::vector<Vertex> vertices;
    vertices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const glm::vec3 p = glm::vec3(transform * glm::vec4{
            position[i * 3], position[i * 3 + 1], position[i * 3 + 2], 1.f});
        const float alpha = (i * 4 + 3 < color.size()) ? color[i * 4 + 3] * color_scale : 1.f;
        vertices.emplace_back(p, glm::vec3{0.f, 0.f, 1.f},
            glm::vec2{uv[i * 2], uv[i * 2 + 1]},
            std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(std::max(bone, 0)), 0, 0, 0},
            std::array<std::uint8_t, 4>{255, 0, 0, 0},
            glm::vec4{1.f, 0.f, 0.f, alpha});
    }
    Mesh mesh;
    mesh.vertices = buffer(gpu, static_cast<unsigned>(vertices.size() * sizeof(Vertex)),
                           D3D11_BIND_VERTEX_BUFFER, vertices.data());
    mesh.indices = buffer(gpu, static_cast<unsigned>(index.size() * sizeof(std::uint16_t)),
                          D3D11_BIND_INDEX_BUFFER, index.data());
    mesh.groups.push_back({0, static_cast<unsigned>(index.size()), material});
    return mesh;
}

// Loads a routed sight device from its packed device files (content/sights/<id>.pack).
std::optional<SightData> load_sight(ID3D11Device* gpu, const assets::Pack& pack,
                                    const assets::Pack* sight_pack, av::sight::Route route)
{
    std::vector<std::byte> json_bytes;
    std::vector<std::byte> bin_bytes;
    const auto read = [&](const std::string& name, std::vector<std::byte>& out) {
        if (sight_pack) {
            const auto packed = std::ranges::find(sight_pack->blobs, name, &assets::PackedBlob::name);
            if (packed != sight_pack->blobs.end()) {
                out = packed->bytes;
                return true;
            }
        }
        const auto local = std::ranges::find(pack.blobs, name, &assets::PackedBlob::name);
        if (local != pack.blobs.end()) {
            out = local->bytes;
            return true;
        }
        return false;
    };
    if (!read(route.manifest + ".json", json_bytes) || !read(route.binary, bin_bytes)) {
        return std::nullopt;
    }
    const auto* first = reinterpret_cast<const char*>(json_bytes.data());
    const auto data = json::parse(first, first + json_bytes.size());
    const auto& device = data.at("device");
    SightData sight;
    sight.route = std::move(route);
    sight.rig = read_rig(device.at("bones"));
    sight.socket_name = data.value("socket", std::string{});
    if (sight.socket_name.empty()) {
        throw std::runtime_error("Sight manifest has no socket bone");
    }
    sight.vertices = static_cast<unsigned>(device.at("vertices").get<std::size_t>());
    {
        const auto start = device.at("offsets").at("pos").get<std::size_t>();
        const auto bytes = static_cast<std::size_t>(sight.vertices) * sizeof(glm::vec3);
        if (start > bin_bytes.size() || bytes > bin_bytes.size() - start) {
            throw std::runtime_error("Invalid sight position range");
        }
        sight.bind_min = glm::vec3{std::numeric_limits<float>::max()};
        sight.bind_max = glm::vec3{std::numeric_limits<float>::lowest()};
        std::vector<glm::vec3> positions(sight.vertices);
        for (unsigned i = 0; i < sight.vertices; ++i) {
            glm::vec3 p{};
            std::memcpy(&p, bin_bytes.data() + start + static_cast<std::size_t>(i) * sizeof(glm::vec3),
                        sizeof(glm::vec3));
            positions[i] = p;
            sight.bind_min = glm::min(sight.bind_min, p);
            sight.bind_max = glm::max(sight.bind_max, p);
        }
        sight.glow_center = (sight.bind_min + sight.bind_max) * .5f;
        const auto index_offset = device.at("offsets").at("idx").get<std::size_t>();
        const auto index_count = device.at("indices").get<std::size_t>();
        if (index_offset <= bin_bytes.size() && index_count <= bin_bytes.size() - index_offset &&
            index_count % sizeof(std::uint16_t) == 0) {
            std::vector<std::uint16_t> indices(index_count / sizeof(std::uint16_t));
            std::memcpy(indices.data(), bin_bytes.data() + index_offset, index_count);
            for (const auto& group : device.at("groups")) {
                const auto role = group.value("role", group.value("material", std::string{"body"}));
                if (role != "tritium" && role != "emissive") {
                    continue;
                }
                const auto first = group.at("start").get<std::size_t>();
                const auto count = group.at("count").get<std::size_t>();
                glm::vec3 sum{};
                std::size_t used = 0;
                for (std::size_t k = first; k < first + count && k < indices.size(); ++k) {
                    if (indices[k] < positions.size()) {
                        sum += positions[indices[k]];
                        ++used;
                    }
                }
                if (used) {
                    sight.glow_center = sum / static_cast<float>(used);
                }
                break;
            }
        }
    }
    const auto montages = data.value("montages", json::object());
    sight.montage_open = montages.value("open", json::object()).value("duration", 0.f);
    sight.montage_close = montages.value("close", json::object()).value("duration", 0.f);
    const auto anims = data.value("anims", json::object());
    sight.open = read_sight_track(anims.value("open", json::object()), sight.rig);
    sight.idle = read_sight_track(anims.value("openIdle", json::object()), sight.rig);
    sight.close = read_sight_track(anims.value("close", json::object()), sight.rig);
    if (data.contains("openPose") && data.at("openPose").is_array()) {
        Pose pose = sight.rig.bind;
        const auto& rows = data.at("openPose");
        if (rows.size() == pose.size()) {
            for (std::size_t i = 0; i < pose.size(); ++i) {
                const auto row = rows.at(i).get<std::array<float, 7>>();
                pose[i].position = {row[0], row[1], row[2]};
                pose[i].rotation = glm::normalize(glm::quat{row[6], row[3], row[4], row[5]});
            }
        }
        sight.open_pose = std::move(pose);
    }
    if (data.contains("tritium")) {
        const auto& tritium = data.at("tritium");
        const auto b = tritium.at("colorB").get<std::array<float, 3>>();
        sight.tritium = {b[0], b[1], b[2]};
    }
    const auto variant = data.value("variants", json::object());
    if (variant.contains(sight.route.variant)) {
        const auto& entry = variant.at(sight.route.variant);
        if (entry.contains("reticleColor")) {
            const auto c = entry.at("reticleColor").get<std::array<float, 3>>();
            sight.reticle_color = {c[0], c[1], c[2]};
        }
    }
    // Materials. The shared red dot embeds its body map in the device binary; skin rigs carry
    // per variant maps beside the manifest.
    sight.views.reserve(8);
    const auto white = sight_view(gpu, sight_pack, {}, false);
    sight.views.push_back(white);
    auto color_view = white;
    auto normal_view = white;
    auto orm_view = white;
    auto emissive_view = white;
    if (!sight.route.body_texture.empty()) {
        color_view = sight_view(gpu, sight_pack, sight.route.body_texture, true);
        sight.views.push_back(color_view);
    } else if (device.contains("texture")) {
        const auto& spec = device.at("texture");
        const auto offset = spec.at("offset").get<std::size_t>();
        const auto length = spec.at("byteLength").get<std::size_t>();
        if (offset > bin_bytes.size() || length > bin_bytes.size() - offset) {
            throw std::runtime_error("Invalid sight texture range");
        }
        const auto bytes = std::span<const std::byte>(bin_bytes).subspan(offset, length);
        assets::Texture embedded = assets::decode_image(bytes,
            spec.value("mime", std::string{"image/png"}), assets::ImageUsage::color);
        ViewTexture view = upload(gpu, embedded, true, false);
        sight.views.push_back(std::move(view));
        color_view = sight.views.back();
    }
    if (!sight.route.orm_texture.empty()) {
        orm_view = sight_view(gpu, sight_pack, sight.route.orm_texture, false);
        sight.views.push_back(orm_view);
    }
    if (!sight.route.normal_texture.empty()) {
        normal_view = sight_view(gpu, sight_pack, sight.route.normal_texture, false);
        sight.views.push_back(normal_view);
    }
    if (!sight.route.emissive_texture.empty()) {
        emissive_view = sight_view(gpu, sight_pack, sight.route.emissive_texture, true);
        sight.views.push_back(emissive_view);
    }
    const auto bind_views = [&](Material& material, const ViewTexture& color,
                                const ViewTexture& normal, const ViewTexture& orm,
                                const ViewTexture& glow) {
        const std::array<const ViewTexture*, 6> bound{
            &color, &normal, &orm, &glow, &white, &white};
        for (std::size_t slot = 0; slot < bound.size(); ++slot) {
            material.textures[slot] = bound[slot]->legacy.Get();
            material.valorant_textures[slot] = bound[slot]->enhanced();
        }
    };
    float roughness = .52f;
    float metalness = .15f;
    switch (sight.route.device) {
    case av::sight::Device::gaia: roughness = .35f; metalness = .2f; break;
    case av::sight::Device::prime:
    case av::sight::Device::rogue:
    case av::sight::Device::champions: roughness = 1.f; metalness = 1.f; break;
    case av::sight::Device::evori: roughness = 1.f; metalness = .25f; break;
    case av::sight::Device::oni: roughness = .8f; metalness = .3f; break;
    case av::sight::Device::kuronami:
    case av::sight::Device::primordium:
    case av::sight::Device::mystbloom:
    case av::sight::Device::blackthorn:
    case av::sight::Device::forsaken: roughness = 1.f; metalness = 1.f; break;
    default: break;
    }
    Material body;
    body.values = {1.f, 1.f, roughness, metalness};
    body.surface = {1.f, 0.f, 0.f, 0.f};
    if (sight.route.device == av::sight::Device::primordium &&
        variant.contains(sight.route.variant) &&
        variant.at(sight.route.variant).contains("emission")) {
        const auto e = variant.at(sight.route.variant).at("emission").get<std::array<float, 3>>();
        body.emissive = {e[0], e[1], e[2], 0.f};
        bind_views(body, color_view, normal_view, orm_view, emissive_view);
    } else {
        bind_views(body, color_view, normal_view, orm_view, white);
    }
    // Blackthorn's thorn parts carry their own maps; every other device has none.
    Material thorns = body;
    thorns.sight_slot = 1;
    if (!sight.route.thorns_texture.empty()) {
        const auto thorns_color = sight_view(gpu, sight_pack, sight.route.thorns_texture, true);
        const auto thorns_normal = sight_view(gpu, sight_pack, sight.route.thorns_normal_texture, false);
        const auto thorns_orm = sight_view(gpu, sight_pack, sight.route.thorns_orm_texture, false);
        sight.views.push_back(thorns_color);
        sight.views.push_back(thorns_normal);
        sight.views.push_back(thorns_orm);
        bind_views(thorns, thorns_color, thorns_normal, thorns_orm, white);
    }
    Material glass = body;
    glass.transparent = true;
    glass.tint = {0.f, 0.f, 0.f, .35f};
    glass.values = {1.f, 1.f, .08f, .1f};
    Material glow;
    glow.surface = {1.f, 0.f, 0.f, 0.f};
    glow.emissive = {sight.tritium.x, sight.tritium.y, sight.tritium.z, 0.f};
    bind_views(glow, white, white, white, emissive_view);
    std::vector<Group> body_groups;
    std::vector<Group> glow_groups;
    for (const auto& group : device.at("groups")) {
        const auto role = group.value("role", group.value("material", std::string{"body"}));
        const Group entry{group.at("start").get<unsigned>(),
                          group.at("count").get<unsigned>(), {}};
        if (role == "tritium" || role == "emissive") {
            auto material = glow;
            glow_groups.push_back({entry.first, entry.count, material});
        } else if (role == "thorns") {
            body_groups.push_back({entry.first, entry.count, thorns});
        } else if (role == "glass") {
            body_groups.push_back({entry.first, entry.count, glass});
        } else if (role == "lens") {
            auto lens = glass;
            if (variant.contains(sight.route.variant) &&
                variant.at(sight.route.variant).contains("lensColor")) {
                const auto c = variant.at(sight.route.variant)
                    .at("lensColor").get<std::array<float, 3>>();
                lens.tint = {c[0], c[1], c[2], .35f};
            }
            body_groups.push_back({entry.first, entry.count, lens});
        } else {
            body_groups.push_back({entry.first, entry.count, body});
        }
    }
    if (!body_groups.empty()) {
        sight.body = sight_mesh(gpu, device, bin_bytes, body_groups);
    }
    if (!glow_groups.empty()) {
        sight.glow = sight_mesh(gpu, device, bin_bytes, glow_groups);
    }
    if (sight.route.device == av::sight::Device::primordium &&
        !sight.route.reticle_texture.empty() && !sight.route.fire_texture.empty() &&
        !sight.route.smoke_texture.empty() && !sight.route.flow_texture.empty() &&
        data.contains("effects") && variant.contains(sight.route.variant)) {
        // port: app/site/aim-ads/reflex/primordium-runtime.mjs createPrimordiumReflex
        const auto& effects = data.at("effects");
        const auto& entry = variant.at(sight.route.variant);
        const ViewTexture mask = sight_view(gpu, sight_pack, sight.route.reticle_texture, false);
        const ViewTexture smoke = sight_view(gpu, sight_pack, sight.route.smoke_texture, false);
        const ViewTexture flow = sight_view(gpu, sight_pack, sight.route.flow_texture, false);
        const ViewTexture fire = sight_view(gpu, sight_pack, sight.route.fire_texture, false);
        sight.views.push_back(mask);
        sight.views.push_back(smoke);
        sight.views.push_back(flow);
        sight.views.push_back(fire);
        const std::array<const ViewTexture*, 6> bound{
            &sight.views[sight.views.size() - 4],
            &sight.views[sight.views.size() - 3],
            &sight.views[sight.views.size() - 2],
            &sight.views[sight.views.size() - 1],
            &white, &white};
        for (const auto& attach : entry.at("attach")) {
            const auto bone_name = attach.at("bone").get<std::string>();
            // Lens carries the outer ADS ring; Root carries the inner fiery flame panels.
            // The wing projector beams (R_Wing, L_Wing) stay omitted.
            if (bone_name != "Lens" && bone_name != "Root") {
                continue;
            }
            const float kind = bone_name == "Lens" ? 0.f : 1.f;
            const int bone = sight.rig.index(bone_name);
            if (bone < 0) {
                continue;
            }
            const auto& arot = attach.at("rotation");
            const auto& aloc = attach.value("location", json::object());
            glm::mat4 group_mat{fx_rotation(arot.value("Roll", 0.f), arot.value("Pitch", 0.f),
                                            arot.value("Yaw", 0.f))};
            group_mat[3] = {aloc.value("X", 0.f), -aloc.value("Y", 0.f), aloc.value("Z", 0.f), 1.f};
            for (const auto& spec : attach.at("emitters")) {
                const auto mesh_key = spec.at("mesh").get<std::string>();
                if (!effects.contains(mesh_key)) {
                    continue;
                }
                const auto size = spec.at("size").get<std::array<float, 3>>();
                const auto loc = spec.at("location").get<std::array<float, 3>>();
                const auto& origin = spec.value("origin", json::object());
                const auto mrot = spec.at("meshRotation").get<std::array<float, 3>>();
                const auto col = spec.at("color").get<std::array<float, 3>>();
                glm::mat4 obj_rot{fx_rotation(mrot[0] * 360.f, mrot[1] * 360.f, mrot[2] * 360.f)};
                glm::mat4 obj_mat = glm::translate(glm::mat4{1.f},
                    {loc[0] + origin.value("X", 0.f), -loc[1] - origin.value("Y", 0.f),
                     loc[2] + origin.value("Z", 0.f)}) *
                    obj_rot * glm::scale(glm::mat4{1.f}, {size[0], size[1], size[2]});
                Material material;
                material.values = {kind, 0.f, 0.f, 0.f};
                material.surface = {1.f, 0.f, 0.f, 0.f};
                material.emissive = {col[0], col[1], col[2], 0.f};
                for (std::size_t slot = 0; slot < bound.size(); ++slot) {
                    material.textures[slot] = bound[slot]->legacy.Get();
                    material.valorant_textures[slot] = bound[slot]->enhanced();
                }
                sight.effects.push_back({
                    primordium_effect_mesh(gpu, effects.at(mesh_key), group_mat * obj_mat, bone, material),
                    bone, false, true, spec.value("delay", 0.f), spec.value("lifetime", 0.f),
                    spec.value("loops", 1), kind});
            }
        }
    } else if (!sight.route.reticle_texture.empty() && data.contains("reticle")) {
        ViewTexture reticle = sight_view(gpu, sight_pack, sight.route.reticle_texture, true);
        sight.views.push_back(reticle);
        Material material = glow;
        material.emissive = {sight.reticle_color.x, sight.reticle_color.y,
                             sight.reticle_color.z, 0.f};
        const std::array<const ViewTexture*, 6> bound{
            &sight.views.back(), &white, &white, &sight.views.back(), &white, &white};
        for (std::size_t slot = 0; slot < bound.size(); ++slot) {
            material.textures[slot] = bound[slot]->legacy.Get();
            material.valorant_textures[slot] = bound[slot]->enhanced();
        }
        const auto lens = sight.rig.index("Lens");
        if (lens >= 0) {
            sight.reticle = sight_reticle(gpu, data, lens, material);
        }
    }
    if (const auto lens = sight.rig.index("Lens");
        av::sight::lens_holo_reticle(sight.route.device) && sight.reticle.groups.empty() &&
        lens >= 0) {
        sight.views.push_back(upload(gpu, red_dot_reticle_mask(), false, false));
        Material material = glow;
        material.emissive = {1.f, .13f, .08f, 0.f};
        const std::array<const ViewTexture*, 6> bound{
            &sight.views.back(), &white, &white, &sight.views.back(), &white, &white};
        for (std::size_t slot = 0; slot < bound.size(); ++slot) {
            material.textures[slot] = bound[slot]->legacy.Get();
            material.valorant_textures[slot] = bound[slot]->enhanced();
        }
        constexpr float diameter = 4.f;
        const json plane{{"reticle", {{"width", diameter}, {"height", diameter}}}};
        sight.reticle = sight_reticle(gpu, plane, lens, material);
    }
    if (const auto lens = sight.rig.index("Lens"); !sight.route.ring_texture.empty() && lens >= 0) {
        // port: app/site/aim-ads/reflex/oni-runtime.mjs addRing @e2f5531
        sight.views.push_back(sight_view(gpu, sight_pack, sight.route.ring_texture, false));
        Material material = glow;
        const std::array<float, 3> hue =
            sight.route.variant == "blue" ? std::array{.35f, 1.f, .892f}
            : sight.route.variant == "orange" ? std::array{1.f, .3625f, .15f}
            : sight.route.variant == "purple" ? std::array{.15f, .15f, 1.f}
                                              : std::array{1.f, .783f, .35f};
        material.emissive = {hue[0], hue[1], hue[2], 0.f};
        material.textures[0] = sight.views.back().legacy.Get();
        material.valorant_textures[0] = sight.views.back().enhanced();
        constexpr float width = 4.55f;
        const json plane{{"reticle", {{"width", width}, {"height", width}}}};
        sight.ring = sight_reticle(gpu, plane, lens, material);
    }
    if (!sight.route.projector_texture.empty() && data.contains("effects") &&
        data.at("effects").contains("attach") && variant.contains(sight.route.variant)) {
        // port: app/site/aim-ads/reflex/gaia-runtime.mjs createSkinReflex @e2f5531
        const auto& effects = data.at("effects");
        const auto& entry = variant.at(sight.route.variant);
        const auto hue = [&](const char* key) {
            auto c = entry.at(key).get<std::array<float, 3>>();
            const float peak = std::max({c[0], c[1], c[2], 1e-6f});
            return glm::vec3{c[0] / peak, c[1] / peak, c[2] / peak};
        };
        const ViewTexture mask = sight_view(gpu, sight_pack, sight.route.projector_texture, false);
        sight.views.push_back(mask);
        // Fallen's core frame is a mesh with its own alpha (T_Fallen_ADS_core), named by "mask".
        const ViewTexture reticle_mask = sight.route.reticle_texture.empty()
            ? mask : sight_view(gpu, sight_pack, sight.route.reticle_texture, false);
        sight.views.push_back(reticle_mask);
        const auto& attach = effects.at("attach");
        for (std::size_t i = 0; i < attach.size(); ++i) {
            const int bone = sight.rig.index(attach[i].at("bone").get<std::string>());
            if (bone < 0) {
                continue;
            }
            // Gaia lists its crystal first and its wing projectors after; a rig that wants only
            // projectors (Blackthorn) names each effect's kind instead.
            const bool projector = attach[i].contains("kind")
                ? attach[i].at("kind").get<std::string>() == "projector" : i > 0;
            const auto color = hue(projector ? "projectorColor" : "color");
            Material material;
            material.surface = {1.f, 0.f, 0.f, 0.f};
            material.emissive = {color.x, color.y, color.z, 0.f};
            const ViewTexture* alpha = attach[i].value("mask", std::string{}) == "reticle"
                ? &reticle_mask : &mask;
            const std::array<const ViewTexture*, 6> bound{alpha, &white, &white, &white, &white,
                                                          &white};
            for (std::size_t slot = 0; slot < bound.size(); ++slot) {
                material.textures[slot] = bound[slot]->legacy.Get();
                material.valorant_textures[slot] = bound[slot]->enhanced();
            }
            const auto& rotation = attach[i].at("rotation");
            const auto matrix = fx_rotation(rotation.at("Roll").get<float>(),
                                            rotation.at("Pitch").get<float>(),
                                            rotation.at("Yaw").get<float>());
            glm::vec3 offset{0.f};
            if (attach[i].contains("location")) {
                const auto& place = attach[i].at("location");
                // The manifest mirrors Y like the rest of the rig (see the Primordium emitters).
                offset = {place.value("X", 0.f), -place.value("Y", 0.f), place.value("Z", 0.f)};
            }
            // An entry may name its own mesh (Fallen's left and right wing rays differ).
            const auto mesh_key = attach[i].value("mesh", std::string{projector ? "projector" : "sight"});
            sight.effects.push_back({gaia_effect_mesh(gpu, effects.at(mesh_key),
                                                      matrix, bone, material, offset),
                                     bone, projector});
        }
    }
    return sight;
}

// Dev aid: AIMVAL_SIGHT_DIAG=<path> records the loaded device, its bones and its projected
// bounds so a missing sight in a capture can be diagnosed from numbers instead of pixels.
void sight_diag(std::string_view line)
{
    const auto* path = std::getenv("AIMVAL_SIGHT_DIAG");
    if (!path || !*path) {
        return;
    }
    std::ofstream file(path, std::ios::app);
    file << line << '\n';
}

const char* sight_device_name(av::sight::Device device)
{
    switch (device) {
    case av::sight::Device::red_dot: return "red-dot";
    case av::sight::Device::gaia: return "gaia";
    case av::sight::Device::prime: return "prime";
    case av::sight::Device::kuronami: return "kuronami";
    case av::sight::Device::primordium: return "primordium";
    case av::sight::Device::rogue: return "rogue";
    case av::sight::Device::evori: return "evori";
    case av::sight::Device::oni: return "oni";
    case av::sight::Device::champions: return "champions";
    case av::sight::Device::mystbloom: return "mystbloom";
    case av::sight::Device::blackthorn: return "blackthorn";
    case av::sight::Device::forsaken: return "forsaken";
    default: return "none";
    }
}

}

#ifndef AV_COMPETITIVE_LOW_LEGACY_LIGHTING
#define AV_COMPETITIVE_LOW_LEGACY_LIGHTING 0
#endif

struct Viewmodel::Impl {
    bool preserve_legacy_ambient{};
    struct EvaluatedPose {
        std::vector<glm::mat4> aw;
        std::vector<glm::mat4> kaw;
        std::vector<glm::mat4> gw;
        std::vector<glm::mat4> sw;
        glm::mat4 mount{1};
        glm::mat4 gun_mount{1};
        float ads{};
        float inspect_progress{-1};
        float inspect_seconds{-1};
        float post_equip_seconds{-1};
        bool idle{};
        bool sight_visible{};
        bool sight_open{};
        bool visual_kunai{};
    };

    struct KayoArms {
        ComPtr<ID3D11Device> device;
        Rig rig;
        Mesh mesh;
        ViewTextures textures;
    };

    // port: app/site/next/js/DXHU7cEs.js:5 (bo, melee montage pack) @91eb5be
    struct MeleeMontage {
        Clip arms;
        std::optional<Clip> gun;
        float duration{};
        float blend_in{};
        float blend_out{};
        bool looping{};
    };

    struct Champions2021 {
        bool mvp{};
        float inspect_duration{};
        std::vector<float> envelope;
        float rate{60.f};
        float beat{};
        float last_time{-1.f};
    };

    // port: app/site/aim-viewmodel/support-grip.mjs @e2f5531
    struct SupportGrip {
        float forward{};
        float side{};
        float up{};
        float equip_start{.93f};
        float equip_contact{1.f};
        int clavicle{-1};
    };

    // port: app/site/aim-viewmodel/recon-grip.mjs @e2f5531
    struct ReconGrip {
        int clavicle{-1};
        int gun_root{-1};
        glm::mat4 reference{1};
        std::vector<int> branch_bones;
        std::vector<Bone> branch_idle;
        float weight{1.f};
        float last_time{-1.f};
    };

    // port: app/site/aim-viewmodel/naru-kami.mjs:10-82 and DXHU7cEs.js:14,109,239 @91eb5be
    struct NaruKami {
        int kunai_bone{-1};
        int katana_bone{-1};
        int root_bone{-1};
        bool start_kunai{false};
        float swap_kunai{.55f};
        float swap_katana{1.22f};
        std::optional<glm::quat> katana_root_flip;
        Clip kunai_idle;
        std::optional<MeleeMontage> to_kunai;
        std::optional<MeleeMontage> to_katana;
        std::optional<MeleeMontage> kunai_inspect;
        std::vector<MeleeMontage> kunai_attacks;
        std::optional<MeleeMontage> kunai_heavy;
    };

    Impl(ID3D11Device* device, const std::filesystem::path& file,
         const std::filesystem::path& root, std::string_view id);
    void prepare(const ViewmodelInput& input);
    void load_kayo_arms();
    void draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
              unsigned width, unsigned height, const ViewmodelInput& input);
    void resize(unsigned width, unsigned height, unsigned samples);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11PixelShader> emissive_ps;
    ComPtr<ID3D11PixelShader> ring_ps;
    ComPtr<ID3D11PixelShader> gaia_sight_ps;
    ComPtr<ID3D11PixelShader> gaia_projector_ps;
    ComPtr<ID3D11PixelShader> primordium_sight_ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11SamplerState> clamped;
    ComPtr<ID3D11SamplerState> valorant_sampler;
    ComPtr<ID3D11SamplerState> valorant_clamped;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11BlendState> premultiplied_blend;
    ComPtr<ID3D11BlendState> additive_blend;
    ComPtr<ID3D11BlendState> alpha_additive_blend;
    ComPtr<ID3D11DepthStencilState> blend_depth;
    ComPtr<ID3D11DepthStencilView> depth;
    unsigned width{};
    unsigned height{};
    unsigned samples{};
    unsigned anisotropy{};
    glm::mat4 camera;
    glm::mat4 attachment;
    float ads_x{};
    float hip_y{};
    float ads_y{};
    int attach_bone{};
    glm::vec3 movement_pivot{};
    glm::vec3 punch_pivot{};
    bool scale_fire_to_interval{};
    std::vector<int> gun_idle_pins;
    std::optional<Pose> gun_idle_pins_pose;
    int muzzle_bone_{-1};
    glm::vec3 muzzle_local_offset_{0.f};
    std::optional<EvaluatedPose> prepared_;
    std::optional<std::array<float, 3>> muzzle_view_pos_;
    std::vector<std::array<float, 3>> gun_bone_view_positions_;
    struct GunBuddy {
        Rig rig;
        Mesh mesh;
        ViewTextures textures;
        glm::mat4 offset{1};
    };
    int buddy_socket{-1};
    glm::mat4 buddy_socket_local{1};
    std::string buddy_weapon;
    std::vector<glm::vec3> buddy_gun_positions;
    std::vector<std::filesystem::path> buddy_pack_dirs;
    std::string buddy_id;
    std::optional<GunBuddy> buddy;
    void load_buddy(const std::string& id);
    Rig arms;
    Rig gun;
    ArmIkRig ik;
    FpGraphState graph_state;
    ReloadBlend reload_blend;
    GunMotionTuning tuning;
    MeleeAirborneState melee_airborne;
    float breath_blend{0.f};
    float last_seconds{-1.f};
    float last_equip_seconds{-1.f};
    bool equip_ads_cut{};
    std::unordered_map<std::string, Clip> clips;
    std::optional<FpGraph> graph;
    std::optional<FpGraph> locomotion;
    std::optional<SightData> sight;
    av::sight::OpenState sight_open;
    std::optional<MeleeMontage> melee_inspect;
    std::vector<MeleeMontage> melee_attacks;
    std::optional<MeleeMontage> melee_heavy;
    std::optional<NaruKami> naru;
    std::unique_ptr<NaruKamiFx> naru_fx;
    std::unique_ptr<av::vm::SkinFx> skin_fx;
    std::optional<SupportGrip> support_grip;
    std::optional<ReconGrip> recon_grip;
    std::optional<Champions2021> champions_2021;
    std::optional<PackedClip> arm_equip;
    std::optional<PackedClip> gun_equip;
    std::vector<Mesh> meshes;
    ViewTextures textures;
    std::unique_ptr<vfx::System> effects;
    std::unique_ptr<MuzzleFlash> muzzle;
    ComPtr<ID3D11DepthStencilState> muzzle_mask, muzzle_mask_alpha;
    std::optional<vfx::MuzzleSpec> muzzle_spec_;
    std::optional<av::agents::KayoTintTable> tints;
    std::array<std::filesystem::path, 4> kayo_pack_candidates;
    bool kayo_load_attempted{};
    std::shared_ptr<const KayoArms> kayo_arms;
    std::vector<int> kayo_bone_map;
};

void Viewmodel::Impl::load_kayo_arms()
{
    kayo_load_attempted = true;
    std::error_code error;
    for (const auto& candidate : kayo_pack_candidates) {
        if (candidate.empty() || !std::filesystem::is_regular_file(candidate, error)) {
            continue;
        }
        const auto canonical = std::filesystem::weakly_canonical(candidate, error);
        const auto& path = error ? candidate : canonical;
        try {
            // Share uploads while a viewmodel owns them. Static storage must not keep a
            // D3D device alive past renderer and latency shutdown.
            static std::mutex cache_mutex;
            static std::unordered_map<ID3D11Device*, std::unordered_map<
                std::filesystem::path, std::weak_ptr<const KayoArms>>> cache;
            const std::lock_guard lock(cache_mutex);
            auto& cached = cache[device.Get()][path];
            kayo_arms = cached.lock();
            if (!kayo_arms) {
                auto loaded = std::make_shared<KayoArms>();
                loaded->device = device;
                const auto pack = assets::read_pack(path);
                const auto stem = "aim-viewmodel/" + candidate.stem().string();
                const auto manifest = parse(blob(pack, stem + ".json"));
                const auto& spec = manifest.at("arms");
                loaded->rig = read_rig(spec.at("skeleton"));
                const auto materials = materials_from(device.Get(), loaded->textures, pack, spec,
                                                      json::array({json::object()}), true);
                loaded->mesh = mesh(device.Get(), manifest, blob(pack, stem + ".bin").bytes,
                                    "arms", loaded->rig, true, materials);
                kayo_arms = std::move(loaded);
                cached = kayo_arms;
            }
            kayo_bone_map = map_arm_bones(kayo_arms->rig, arms);
            return;
        } catch (const std::exception& exception) {
            kayo_arms.reset();
            av::log(LogLevel::warning, std::string("KAY/O arms unavailable: ") + exception.what());
        }
    }
}

Viewmodel::Impl::Impl(ID3D11Device* gpu, const std::filesystem::path& file,
                      const std::filesystem::path& root, std::string_view id)
    : device(gpu)
{
    preserve_legacy_ambient = id.starts_with("prelude-chaos") || id.starts_with("prelude-to-chaos") || id.starts_with("demonstone");
    const bool trace_buy = std::getenv("AIMVAL_TEST_BUY_SCRIPT") != nullptr;
    auto phase_start = trace_buy ? std::chrono::steady_clock::now()
                                 : std::chrono::steady_clock::time_point{};
    const auto trace_phase = [&](const char* phase) {
        if (!trace_buy) return;
        const auto now = std::chrono::steady_clock::now();
        av::log(av::LogLevel::info, std::format("Buy viewmodel {} {} {:.1f} ms", id, phase,
            std::chrono::duration<double, std::milli>(now - phase_start).count()));
        phase_start = now;
    };
    if (av::agents::find_kayo_tints_file(root)) {
        tints = av::agents::load_kayo_tints(root);
    }
    const auto pack = assets::read_pack(file);
    const auto stem = "aim-viewmodel/" + std::string(id);
    auto manifest = parse(blob(pack, stem + ".json"));
    const auto& payload = blob(pack, stem + ".bin").bytes;
    trace_phase("read_pack");
    if (payload.size() == 1205380 &&
        (id == "vct-2026-sigil-green" || id == "vct-2026-sigil-purple-red")) {
        // These f74986c binaries omit the gun tangent and aura blocks listed in the manifest.
        auto& offsets = manifest.at("offsets");
        const auto arms_start = offsets.at("arms.mesh").at(0).get<std::size_t>();
        const auto omitted = offsets.at("gun.tangents").at(1).get<std::size_t>() +
                             offsets.at("gunAura.mesh").at(1).get<std::size_t>();
        offsets.erase("gun.tangents");
        offsets.erase("gunAura.mesh");
        manifest.at("gun").erase("tangentOffset");
        for (auto& range : offsets) {
            const auto start = range.at(0).get<std::size_t>();
            if (start >= arms_start) {
                range.at(0) = start - omitted;
            }
        }
    }
    const auto& gun_spec = manifest.at("gun");
    arms = read_rig(manifest.at("arms").at("skeleton"));
    gun = read_rig(gun_spec.at("skeleton"));
    if (const int socket = gun.index("Gun_Buddy"); socket >= 0) {
        buddy_socket = socket;
        const auto& b = gun.bind[static_cast<std::size_t>(socket)];
        buddy_socket_local = glm::translate(glm::mat4{1}, b.position) * glm::mat4_cast(b.rotation) *
            glm::scale(glm::mat4{1}, b.scale);
        // gun-buddy.mjs weaponOf: family from the gun texture or the skin id.
        auto lower = [](std::string text) {
            std::ranges::transform(text, text.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        };
        const auto texture_name = lower(gun_spec.value("texture", std::string{}));
        const auto skin_name = lower(manifest.contains("skin") && manifest.at("skin").is_object()
            ? manifest.at("skin").value("id", std::string{}) : std::string{});
        for (const auto* family : {"classic", "ghost", "bandit", "warden", "stinger", "spectre",
                 "bucky", "judge", "bulldog", "guardian", "phantom", "marshal", "outlaw", "ares",
                 "odin", "vandal", "sheriff", "operator", "shorty"}) {
            if (texture_name.find(family) != std::string::npos ||
                skin_name.find(family) != std::string::npos) {
                buddy_weapon = family;
                break;
            }
        }
        buddy_pack_dirs = {file.parent_path().parent_path() / "buddies",
            pack_root(root) / "buddies", root / "content" / "buddies",
            root / "content-src" / "packs" / "buddies"};
        const bool has_buddy_pack = std::ranges::any_of(buddy_pack_dirs, [](const auto& dir) {
            std::error_code error;
            return std::filesystem::is_regular_file(dir / "immortal.pack", error) ||
                std::filesystem::is_regular_file(dir / "radiant.pack", error);
        });
        try {
            if (has_buddy_pack) {
                const auto& offsets = manifest.at("offsets");
                auto gun_data = section(manifest, payload,
                    offsets.contains("gun.mesh") ? "gun.mesh" : "gun");
                buddy_gun_positions = take<glm::vec3>(gun_data, gun_spec.at("verts").get<std::size_t>());
            }
        } catch (const std::exception&) {
            buddy_gun_positions.clear();
        }
    }
    ik = find_arm_ik_rig(arms);
    const auto& attach = manifest.at("attach");
    attach_bone = arms.index(attach.at("bone").get<std::string>());
    if (attach_bone < 0) {
        throw std::runtime_error("Missing viewmodel attachment bone");
    }
    muzzle_bone_ = gun.index("Muzzle");
    if (muzzle_bone_ < 0) {
        muzzle_bone_ = gun.index("MuzzlePoint");
    }
    // port: app/site/next/js/DXHU7cEs.js:17 (ro) @f74986c
    const auto point = manifest.at("camera").get<std::array<float, 3>>();
    camera = glm::mat4_cast(quaternion(vector4(manifest.at("toViewQuat")))) *
        glm::scale(glm::mat4{1}, glm::vec3{.01f}) *
        glm::translate(glm::mat4{1}, -glm::vec3{point[0], point[1], point[2]});
    attachment = glm::mat4_cast(quaternion(vector4(attach.at("q"))));
    if (id.starts_with("vct-2026-sigil")) {
        // Flip the Sigil knife 180 degrees around Z so the handle stays seated in the hand
        // and the blade edge faces forward.
        attachment = glm::rotate(attachment, glm::pi<float>(), {0.f, 0.f, 1.f});
    }
    muzzle_local_offset_ = compute_silencer_muzzle_offset(
        manifest, payload, arms, gun, attach_bone, muzzle_bone_, camera, attachment);
    scale_fire_to_interval = manifest.value("scaleFireToInterval", false);
    if (const auto pins = manifest.find("gunIdlePins");
        pins != manifest.end() && pins->is_array()) {
        for (const auto& pin : *pins) {
            if (!pin.is_string()) {
                continue;
            }
            const int bone = gun.index(pin.get<std::string>());
            if (bone >= 0) {
                gun_idle_pins.push_back(bone);
            }
        }
    }
    for (const auto& [key, spec] : manifest.at("anims").items()) {
        if (spec.at("bones").empty()) {
            continue;
        }
        const auto skeleton = spec.value("rig", key.starts_with("arms") ? "arms" : "gun");
        clips.emplace(key, read_clip(spec, section(manifest, payload, key + ".anim"),
                                     skeleton == "arms" ? arms : gun));
    }
    if (id == "viewmodel" || id == "default-vandal" || id == "phantom") {
        // port: app/site/aim-viewmodel/native-held-rifles.mjs @e2f5531
        const std::string family = (id == "phantom") ? "phantom" : "vandal";
        const std::string expected_idle = (family == "vandal")
            ? "FP_Core_AK_S0_IdlePose" : "FP_Core_Carbine_S0_IdlePose";
        const auto& anims_json = manifest.at("anims");
        const std::string own_idle = anims_json.contains("armsIdle")
            ? anims_json.at("armsIdle").value("source", std::string{}) : std::string{};
        if (own_idle.empty() || own_idle == expected_idle) {
            const auto native_src = animation_pack(pack, FileLayers::from_content(root),
                "aim-viewmodel/native-held-rifles");
            if (native_src) {
                const auto& n_clips = native_src->manifest.at("clips");
                if (n_clips.contains(family)) {
                    const auto& c = n_clips.at(family);
                    const auto& spec = c.contains("spec") ? c.at("spec") : c;
                    clips["armsIdle"] = read_clip(spec,
                        section(native_src->manifest, native_src->bytes, family + ".anim"), arms);
                }
            }
        }
    }
    if (!clips.contains("armsInspect") && arms.names.size() == 104 &&
        (id == "viewmodel" || id.find("vandal") != std::string::npos)) {
        const auto layers = FileLayers::from_content(root);
        auto inspect_src = animation_pack(pack, layers, "aim-viewmodel/champions-vandal-mvp");
        if (!inspect_src) {
            std::optional<std::filesystem::path> pack_path;
            for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
                std::error_code ec;
                const auto direct = av::pack_root(dir) / "viewmodels/champions-vandal-mvp.pack";
                if (std::filesystem::is_regular_file(direct, ec)) {
                    pack_path = direct;
                    break;
                }
                if (auto resolved = FileLayers::from_content(dir).resolve(
                        "content/viewmodels/champions-vandal-mvp.pack")) {
                    pack_path = *resolved;
                    break;
                }
                if (dir == dir.root_path()) {
                    break;
                }
            }
            if (pack_path) {
                const auto src_pack = assets::read_pack(*pack_path);
                const std::string stem = "aim-viewmodel/champions-vandal-mvp";
                const auto m = std::ranges::find(src_pack.blobs, stem + ".json",
                                                 &assets::PackedBlob::name);
                const auto b = std::ranges::find(src_pack.blobs, stem + ".bin",
                                                 &assets::PackedBlob::name);
                if (m != src_pack.blobs.end() && b != src_pack.blobs.end()) {
                    inspect_src = AnimationPack{parse(*m), b->bytes};
                }
            }
        }
        if (inspect_src && inspect_src->manifest.contains("anims") &&
            inspect_src->manifest.at("anims").contains("armsInspect")) {
            const auto& spec = inspect_src->manifest.at("anims").at("armsInspect");
            clips.emplace("armsInspect", read_clip(spec,
                section(inspect_src->manifest, inspect_src->bytes, "armsInspect.anim"), arms));
        }
    }
    if (!gun_idle_pins.empty()) {
        Pose pins_pose = gun.bind;
        if (const auto clip = clips.find("gunIdle"); clip != clips.end()) {
            clip->second.sample(0.f, false, pins_pose);
        }
        gun_idle_pins_pose = std::move(pins_pose);
    }
    auto idle_arms = arms.bind;
    if (const auto clip = clips.find("armsIdle"); clip != clips.end()) {
        clip->second.sample(0, false, idle_arms);
    }
    const auto idle_world = arms.world(idle_arms);
    {
        const int clavicle = arms.index("L_Clavicle");
        if (clavicle >= 0 && arms.parents[static_cast<std::size_t>(clavicle)] >= 0) {
            auto make_grip = [&](float f, float s, float u, float es = .93f, float ec = 1.f) {
                support_grip = SupportGrip{f, s, u, es, ec, clavicle};
            };
            if (id.starts_with("kuronami-vandal-")) make_grip(.8f, 0.f, 2.2f, .90f, .95f);
            else if (id.starts_with("gaia-vandal-")) make_grip(.4f, 0.f, 1.9f);
            else if (id.starts_with("rgx-vandal-")) make_grip(.35f, -.95f, 1.8f);
            else if (id == "champions-vandal" || id == "champions-vandal-mvp") make_grip(.35f, -.70f, 1.65f);
            else if (id == "prime-vandal" || id == "prime-vandal-orange" ||
                     id == "prime-vandal-blue" || id == "prime-vandal-yellow") make_grip(.35f, -.95f, .6f);
            else if (id == "evori-vandal-pink") make_grip(.35f, -.95f, 3.f);
            else if (id == "singularity-vandal") make_grip(0.f, 0.f, 3.f);
            else if (id.starts_with("solarstride-vandal-")) make_grip(0.f, 0.f, 2.2f);
            else if (id == "primordium-vandal" || id == "primordium-vandal-cobalt") make_grip(0.f, 0.f, 1.9f);
        }
        if (id == "recon-phantom" || id == "recon-phantom-red") {
            const auto& anims_json = manifest.at("anims");
            const std::string idle_src = anims_json.contains("armsIdle")
                ? anims_json.at("armsIdle").value("source", std::string{}) : std::string{};
            const int gun_root = gun.index("Root");
            if (clavicle >= 0 && gun_root >= 0 && arms.parents[static_cast<std::size_t>(clavicle)] >= 0 &&
                idle_src == "FP_Core_Carbine_SpecOps_IdlePose_Foregrip02_Verticle") {
                ReconGrip rg;
                rg.clavicle = clavicle;
                rg.gun_root = gun_root;
                auto idle_gun_pose = gun.bind;
                if (const auto clip = clips.find("gunIdle"); clip != clips.end()) {
                    clip->second.sample(0, false, idle_gun_pose);
                }
                const auto gun_root_world = idle_world[static_cast<std::size_t>(attach_bone)] *
                    attachment * gun.world(idle_gun_pose)[static_cast<std::size_t>(gun_root)];
                rg.reference = glm::inverse(gun_root_world) * idle_world[static_cast<std::size_t>(clavicle)];
                rg.branch_bones.push_back(clavicle);
                rg.branch_idle.push_back(idle_arms[static_cast<std::size_t>(clavicle)]);
                for (std::size_t idx = 0; idx < rg.branch_bones.size(); ++idx) {
                    const int parent = rg.branch_bones[idx];
                    for (std::size_t b = 0; b < arms.parents.size(); ++b) {
                        if (arms.parents[b] == parent) {
                            rg.branch_bones.push_back(static_cast<int>(b));
                            rg.branch_idle.push_back(idle_arms[b]);
                        }
                    }
                }
                recon_grip = std::move(rg);
            }
        }
    }
    punch_pivot = glm::vec3(idle_world[attach_bone][3]);
    movement_pivot = ik.wgo >= 0 ? glm::vec3(idle_world[ik.wgo][3]) : punch_pivot;
    if (const auto clip = clips.find("armsAds"); clip != clips.end()) {
        auto pose = idle_arms;
        clip->second.sample(0, false, pose);
        ads_x = -(camera * arms.world(pose)[attach_bone])[3].x;
    }
    if (const auto offset = manifest.find("viewOffsetCm"); offset != manifest.end()) {
        hip_y = offset->value("hipY", 0.f) / 100;
        ads_y = offset->value("adsY", 0.f) / 100;
    }
    const auto layers = FileLayers::from_content(root);
    const auto weapon = graph_stem(id);
    tuning = gun_motion_tuning(weapon);
    const auto graph_paths = read_json(root / "data/render/viewmodel-graphs.json");
    const auto load_graph = [&](const char* key, const char* extension, bool loco) {
        auto path = graph_paths.at(key).value(weapon, "");
        if (path.empty()) {
            return std::optional<FpGraph>{};
        }
        const auto local = std::ranges::find_if(pack.blobs, [&](const auto& input) {
            return input.name.starts_with(stem + extension) && input.name.ends_with(".json");
        });
        if (local != pack.blobs.end()) {
            path = local->name.substr(0, local->name.size() - 5);
        }
        if (const auto source = animation_pack(pack, layers, path)) {
            return std::optional<FpGraph>(std::in_place, source->manifest, source->bytes,
                                          arms, loco);
        }
        return std::optional<FpGraph>{};
    };
    graph = load_graph("ads", ".fpgraph.", false);
    locomotion = load_graph("locomotion", ".loco.", true);
    // Collection sights: pick the device for the skin, then load its manifest, mesh and maps.
    // port: app/site/aim-ads/reflex/gaia-runtime.mjs:13 and DXHU7cEs.js:32 @91eb5be
    {
        const auto skin = manifest.contains("skin") && manifest.at("skin").is_object()
            ? manifest.at("skin").value("id", std::string{}) : std::string{};
        const auto sight_route = av::sight::route(weapon, skin,
            gun_spec.value("texture", std::string{}), graph.has_value());
        if (sight_route.device != av::sight::Device::none) {
            try {
                // The device files live in their own pack beside the viewmodel packs
                // (content/sights/<device>.pack), like the KAY/O arms pack.
                const auto sight_pack_name = av::sight::pack_id(sight_route) + ".pack";
                std::optional<assets::Pack> sight_pack;
                for (const auto& candidate : {
                         file.parent_path().parent_path() / "sights" / sight_pack_name,
                         pack_root(root) / "sights" / sight_pack_name,
                         root / "content" / "sights" / sight_pack_name,
                         root / "content-src" / "packs" / "sights" / sight_pack_name,
                         root / "content-src" / "sights" / sight_pack_name}) {
                    std::error_code error;
                    if (std::filesystem::is_regular_file(candidate, error)) {
                        sight_pack = assets::read_pack(candidate);
                        break;
                    }
                }
                if (!sight_pack) {
                    av::log(LogLevel::warning, "Sight pack missing: " + sight_pack_name);
                }
                sight = load_sight(gpu, pack, sight_pack ? &*sight_pack : nullptr, sight_route);
                if (sight) {
                    sight->socket = gun.index(sight->socket_name);
                    if (sight->socket < 0) {
                        av::log(LogLevel::warning, "Sight socket " + sight->socket_name +
                            " missing on " + std::string(id));
                        sight.reset();
                    }
                }
            } catch (const std::exception& exception) {
                av::log(LogLevel::warning, std::string("Sight unavailable: ") + exception.what());
            }
            if (sight) {
                // port: app/site/next/js/DXHU7cEs.js:182 (__aimSightPhysical). Upstream puts the
                // camera on the device's ScopeTarget bone for the aimed pose, so every gun with a
                // sight device lines its lens up with the crosshair. The aimed pose alone leaves
                // each gun wherever its own grip height puts it (Guardian sat 0.34 low).
                auto ads_arms = idle_arms;
                if (const auto clip = clips.find("armsAds"); clip != clips.end()) {
                    clip->second.sample(0, false, ads_arms);
                }
                auto rest_gun = gun.bind;
                if (const auto clip = clips.find("gunIdle"); clip != clips.end()) {
                    clip->second.sample(0, false, rest_gun);
                }
                auto device_pose = sight->rig.bind;
                if (sight->open_pose) {
                    device_pose = *sight->open_pose;
                } else if (sight->idle) {
                    sight->idle->sample(0.f, device_pose);
                }
                const auto target_bone = sight->rig.index("ScopeTarget");
                const int gun_bone = ik.wgo >= 0 ? ik.wgo : attach_bone;
                if (target_bone >= 0 && gun_bone >= 0) {
                    const auto device = camera * arms.world(ads_arms)[
                            static_cast<std::size_t>(gun_bone)] * attachment *
                        gun.world(rest_gun)[static_cast<std::size_t>(sight->socket)] *
                        glm::translate(glm::mat4{1}, {0.f, 0.f, sight->route.mount_z});
                    const auto target = device *
                        sight->rig.world(device_pose)[static_cast<std::size_t>(target_bone)][3];
                    ads_x = -target.x;
                    ads_y = -target.y;
                }
            }
            std::ostringstream diag;
            diag << "load id=" << id << " weapon=" << weapon << " skin=" << skin
                 << " device=" << sight_device_name(sight_route.device)
                 << " manifest=" << sight_route.manifest << " visible="
                 << sight_route.mesh_visible;
            if (sight) {
                diag << " socket=" << sight->socket_name << " socket_index=" << sight->socket
                     << " bones=" << sight->rig.bind.size() << " verts=" << sight->vertices
                     << " bind_min=" << sight->bind_min.x << ',' << sight->bind_min.y << ','
                     << sight->bind_min.z << " bind_max=" << sight->bind_max.x << ','
                     << sight->bind_max.y << ',' << sight->bind_max.z
                     << " body_groups=" << sight->body.groups.size()
                     << " glow_groups=" << sight->glow.groups.size()
                     << " reticle_groups=" << sight->reticle.groups.size()
                     << " open_pose=" << (sight->open_pose ? 1 : 0)
                     << " tracks=" << (sight->open ? static_cast<int>(sight->open->bones.size()) : -1)
                     << ',' << (sight->idle ? static_cast<int>(sight->idle->bones.size()) : -1)
                     << ',' << (sight->close ? static_cast<int>(sight->close->bones.size()) : -1)
                     << " montages=" << sight->montage_open << ',' << sight->montage_close;
            } else {
                diag << " sight=null";
            }
            if (const auto clip = clips.find("armsAds"); clip != clips.end()) {
                auto ads_arms = idle_arms;
                clip->second.sample(0, false, ads_arms);
                const auto ads_p = (camera * arms.world(ads_arms)[attach_bone])[3];
                const auto idle_p = (camera * idle_world[attach_bone])[3];
                diag << " attach_idle=" << idle_p.x << ',' << idle_p.y << ',' << idle_p.z
                     << " attach_ads=" << ads_p.x << ',' << ads_p.y << ',' << ads_p.z;
            }
            diag << " ads_x=" << ads_x << " ads_y=" << ads_y << " hip_y=" << hip_y
                 << " view_offset=" << manifest.contains("viewOffsetCm")
                 << " ads_clip=" << clips.contains("armsAds");
            {
                const auto bind_world = gun.world(gun.bind);
                for (std::size_t i = 0; i < gun.names.size(); ++i) {
                    const auto& name = gun.names[i];
                    if (name.find("Reflex") != std::string::npos ||
                        name.find("Scope") != std::string::npos ||
                        name.find("ight") != std::string::npos || name.find("ADS") != std::string::npos ||
                        name.find("Muzzle") != std::string::npos) {
                        diag << " bone[" << name << "]=" << bind_world[i][3].x << ','
                             << bind_world[i][3].y << ',' << bind_world[i][3].z;
                    }
                }
            }
            sight_diag(diag.str());
        }
    }
    auto equip = animation_pack(pack, layers, stem + ".equip");
    if (const std::string family(av::skin::shared_stem(id)); !equip && family != id) {
        equip = animation_pack(pack, layers, "aim-viewmodel/" + family + ".equip");
    }
    if (!equip && weapon != id) {
        equip = animation_pack(pack, layers, "aim-viewmodel/" + weapon + ".equip");
    }
    if (equip) {
        if (equip->manifest.contains("arms")) {
            arm_equip = read_packed_clip(equip->manifest, equip->bytes, "arms",
                                         equip->manifest.at("arms"), arms, false);
        }
        if (equip->manifest.contains("gun")) {
            gun_equip = read_packed_clip(equip->manifest, equip->bytes, "gun",
                                         equip->manifest.at("gun"), gun, false);
        }
    }
    // port: app/site/aim-viewmodel/naru-kami.mjs:10-27 @91eb5be
    if (const auto spec_it = manifest.find("naruKami");
        spec_it != manifest.end() && spec_it->is_object()) {
        const auto& spec = *spec_it;
        const auto& bones_spec = spec.at("bones");
        const int kunai_bone = gun.index(bones_spec.at("kunai").get<std::string>());
        const int katana_bone = gun.index(bones_spec.at("katana").get<std::string>());
        if (kunai_bone >= 0 && katana_bone >= 0) {
            NaruKami loaded;
            loaded.kunai_bone = kunai_bone;
            loaded.katana_bone = katana_bone;
            loaded.root_bone = gun.index("Root");
            loaded.start_kunai = spec.value("start", std::string{"katana"}) == "kunai";
            if (const auto swap_it = spec.find("swap");
                swap_it != spec.end() && swap_it->is_object()) {
                loaded.swap_kunai = swap_it->value("kunai", .55f);
                loaded.swap_katana = swap_it->value("katana", 1.22f);
            }
            if (const auto flip_it = spec.find("katanaRootFlip");
                flip_it != spec.end() && flip_it->is_array()) {
                loaded.katana_root_flip = quaternion(vector4(*flip_it));
            }
            loaded.kunai_idle = read_clip(spec.at("kunaiIdle"),
                section(manifest, payload, "kunaiIdle.anim"), arms);
            naru = std::move(loaded);
            // port: app/site/aim-viewmodel/naru-kami.mjs:39 @91eb5be
            if (const auto fx_stem = spec.value("fx", std::string{}); !fx_stem.empty()) {
                const auto skin_id = manifest.contains("skin") && manifest["skin"].is_object()
                    ? manifest["skin"].value("id", std::string{id})
                    : std::string{id};
                const auto has_inline = std::ranges::any_of(pack.blobs, [&](const auto& b) {
                    return b.name == "aim-viewmodel/" + fx_stem + ".json";
                });
                if (has_inline) {
                    naru_fx = std::make_unique<NaruKamiFx>(gpu, pack, fx_stem, skin_id);
                } else {
                    const std::array<std::filesystem::path, 2> candidates{
                        file.parent_path() / (fx_stem + ".pack"),
                        pack_root(root) / "viewmodels" / (fx_stem + ".pack"),
                    };
                    std::error_code ec;
                    for (const auto& candidate : candidates) {
                        if (!candidate.empty() && std::filesystem::is_regular_file(candidate, ec)) {
                            const auto fx_pack = assets::read_pack(candidate);
                            naru_fx = std::make_unique<NaruKamiFx>(gpu, fx_pack, fx_stem, skin_id);
                            break;
                        }
                    }
                }
            }
        }
    }
    // port: app/site/next/js/DXHU7cEs.js:5 (Nt and bo, melee montages) @91eb5be
    if (const auto motion = av::melee::motion_stem(id); !motion.empty()) {
        if (const auto source = animation_pack(pack, layers, "aim-viewmodel/" + motion)) {
            const auto& montages = source->manifest.value("montages", json::object());
            const auto load_montage = [&](const char* name, std::optional<MeleeMontage>& target) {
                const auto found = montages.find(name);
                if (found == montages.end()) return;
                const auto& spec = *found;
                MeleeMontage loaded;
                loaded.duration = spec.value("length", spec.value("duration", 0.f));
                loaded.blend_in = spec.value("blendIn", 0.f);
                loaded.blend_out = spec.value("blendOut", 0.f);
                loaded.looping = spec.contains("loopStart");
                loaded.arms = read_montage_clip(source->manifest, source->bytes, name,
                                                spec, arms);
                if (spec.contains("gun")) {
                    loaded.gun = read_montage_clip(source->manifest, source->bytes,
                                                   std::string(name) + ".gun", spec.at("gun"), gun);
                }
                if (loaded.duration > 0.f) {
                    target = std::move(loaded);
                }
            };
            load_montage("inspect", melee_inspect);
            for (unsigned i = 1; i <= 7; ++i) {
                const auto name = "attack" + std::to_string(i);
                std::optional<MeleeMontage> attack;
                load_montage(name.c_str(), attack);
                if (attack) melee_attacks.push_back(std::move(*attack));
            }
            load_montage("heavy", melee_heavy);
            if (naru) {
                // port: app/site/next/js/DXHU7cEs.js:14,109 and naru-kami.mjs:28-37 @91eb5be
                load_montage("toKunai", naru->to_kunai);
                load_montage("toKatana", naru->to_katana);
                load_montage("kunaiInspect", naru->kunai_inspect);
                for (unsigned i = 1; i <= 7; ++i) {
                    const auto name = "kunaiAttack" + std::to_string(i);
                    std::optional<MeleeMontage> attack;
                    load_montage(name.c_str(), attack);
                    if (attack) naru->kunai_attacks.push_back(std::move(*attack));
                }
                load_montage("kunaiHeavy", naru->kunai_heavy);
            }
        }
    }

    const auto texture = [&](std::string name, bool color,
                             std::array<std::uint8_t, 4> fallback) -> const ViewTexture& {
        return texture_from(gpu, textures, pack, std::move(name), color, fallback);
    };

    const auto materials = [&](const json& spec, const json& overrides, bool is_arms = false) {
        return materials_from(gpu, textures, pack, spec, overrides, is_arms);
    };
    const json default_material = json::array({json::object()});
    const auto arm_materials = materials(manifest.at("arms"), default_material, true);
    const auto gun_materials = materials(gun_spec, manifest.value("skinMaterials", default_material));
    meshes.push_back(mesh(gpu, manifest, payload, "arms", arms, true, arm_materials));
    const auto kayo_name = graph_paths.value("kayo_arms", std::string{"kayo-player-arms"});
    if (!kayo_name.empty()) {
        const auto filename = kayo_name + ".pack";
        kayo_pack_candidates = {file.parent_path() / filename,
            pack_root(root) / "viewmodels" / filename,
            root / "content-src" / "packs" / "viewmodels" / filename,
            root / "content-src" / "viewmodels" / filename};
    }
    for (const std::string part :
         {"gun", "magazine", "magazineSpare", "redDot", "scope", "silencer", "bullets",
          "scopeGlass"}) {
        // A routed skeletal sight replaces the skin's static red dot mesh, so it is not drawn twice.
        if (part == "redDot" && sight && sight->route.mesh_visible) {
            if (manifest.contains("redDotMaterials") && manifest.contains(part) &&
                std::ranges::any_of(manifest.at("redDotMaterials"), [](const json& m) {
                    return m.contains("materialEffects");
                })) {
                const auto slots = materials(manifest.at(part), manifest.at("redDotMaterials"));
                for (auto& group : sight->body.groups) {
                    const auto slot = group.material.sight_slot;
                    if (slot < slots.size() && slots[slot].tracks && !group.material.transparent) {
                        group.material = slots[slot];
                    }
                }
            }
            continue;
        }
        if (manifest.contains(part) && manifest.at(part).is_object() &&
            manifest.at("offsets").contains(part + ".mesh")) {
            const auto& spec = manifest.at(part);
            auto parts = gun_materials;
            if (part == "scopeGlass" && id != "rogue-operator") {
                // port: app/site/next/js/DXHU7cEs.js:17 (ro scopeGlass) @f74986c
                const auto linear = [](float channel) {
                    const auto srgb = channel / 255;
                    return srgb <= .04045f ? srgb / 12.92f
                                           : std::pow((srgb + .055f) / 1.055f, 2.4f);
                };
                const json glass{{"baseColorFactor", {linear(11), linear(16), linear(22), .55f}},
                                 {"roughness", .1f}, {"metalness", .6f}, {"alphaMode", "BLEND"}};
                parts = materials(json::object(), json::array({glass}));
            } else if (part != "gun" && spec.contains("texture")) {
                // A part whose groups index past one material (Smite Ghost's silencer uses
                // slot 2) indexes the skin's material table with its own diffuse map.
                const auto groups = spec.value("groups", json::array());
                const bool indexed = std::ranges::any_of(groups, [](const json& group) {
                    return group.value("materialIndex", 0) > 0;
                });
                parts = materials(spec, manifest.value(part + "Materials",
                    indexed ? manifest.value("skinMaterials", default_material)
                            : default_material));
            }
            meshes.push_back(mesh(gpu, manifest, payload, part, gun, false, parts));
            if (spec.contains("componentBone")) {
                meshes.back().component_bone = gun.index(spec.at("componentBone").get<std::string>());
                if (meshes.back().component_bone < 0) throw std::runtime_error("Unknown material component bone");
            }
        }
    }
    if (const auto sfx_it = manifest.find("skinFx"); sfx_it != manifest.end() && sfx_it->is_object()) {
        const auto mod = sfx_it->value("module", std::string{});
        if (mod == "untoned-fx.mjs") {
            for (auto& m : meshes) {
                if (m.arms) continue;
                for (auto& g : m.groups) {
                    g.material.skin_mode.y = 1.f;
                }
            }
        } else if (mod == "soulstrife-fx.mjs") {
            const float metal = sfx_it->value("metalness", .35f);
            const float strength = sfx_it->value("strength", 1.f);
            const auto tint_v = sfx_it->value("tint", std::array<float, 3>{.78f, .86f, 1.f});
            const auto noise_file = sfx_it->value("noise", std::string{"solarstride-fx-t-noise-1-003.png"});
            const auto& noise_tex = texture_from(gpu, textures, pack, noise_file, false, {128, 128, 128, 255});
            for (auto& m : meshes) {
                if (m.arms) continue;
                for (auto& g : m.groups) {
                    g.material.skin_mode.y = 1.f;
                    g.material.values.w = metal;
                    g.material.values.z = std::max(g.material.values.z * .9f, .35f);
                    if (g.material.textures[3] != nullptr) {
                        g.material.skin_mode.x = 2.f;
                        g.material.skin_params.x = strength;
                        g.material.skin_color = {tint_v[0], tint_v[1], tint_v[2], 1.f};
                        g.material.skin_textures[0] = noise_tex.legacy.Get();
                        g.material.valorant_skin_textures[0] = noise_tex.enhanced();
                    }
                }
            }
        }
    }
    if (const auto ch_it = manifest.find("champions2021"); ch_it != manifest.end() && ch_it->is_object()) {
        Champions2021 ch;
        ch.mvp = ch_it->value("mvp", false);
        ch.inspect_duration = ch_it->value("inspectDuration", 0.f);
        if (const auto env_it = ch_it->find("musicEnvelope"); env_it != ch_it->end() && env_it->is_object()) {
            ch.rate = env_it->value("rate", 60.f);
            if (env_it->contains("values") && env_it->at("values").is_array()) {
                ch.envelope = env_it->at("values").get<std::vector<float>>();
            }
        }
        champions_2021 = std::move(ch);
    }
    skin_fx = av::vm::SkinFx::create(gpu, pack, root, id, manifest, payload, arms, gun);

    trace_phase("meshes_textures");
    // Skin effects (docs/SKINS_VFX.md): skins listed in data/skins/registry.json bring a descriptor
    // and the meshes the importer packed next to the viewmodel.
    std::string weapon_key(id);
    if (weapon_key == "viewmodel" || weapon_key == "default-vandal") {
        weapon_key = "vandal";
    } else if (weapon_key.starts_with("default-")) {
        weapon_key.erase(0, 8);
    }
    const auto registry_path = root / "data/skins/registry.json";
    bool skin_muzzle_flash = false;
    if (std::filesystem::is_regular_file(registry_path)) {
        const auto registry = read_json(registry_path);
        if (const auto entry = vfx::find_skin(registry, id)) {
            if (registry.contains("skins") && registry.at("skins").is_array()) {
                for (const auto& skin : registry.at("skins")) {
                    if (skin.value("family", std::string{}) == entry->family &&
                        skin.contains("weapon") && skin.at("weapon").is_string()) {
                        weapon_key = skin.at("weapon").get<std::string>();
                        break;
                    }
                }
            }
            if (!entry->vfx.empty() && std::filesystem::is_regular_file(root / entry->vfx)) {
                auto descriptor = vfx::parse_descriptor(read_json(root / entry->vfx), entry->chroma);
                const auto at_muzzle = [](const vfx::Effect& effect) {
                    return effect.bone == "Muzzle" || effect.bone == "MuzzlePoint";
                };
                // A descriptor with "muzzleFlash": "skin" keeps its own muzzle fire effects and
                // replaces the stock flash; otherwise the stock flash draws in their place.
                skin_muzzle_flash = descriptor.own_muzzle_flash;
                if (!skin_muzzle_flash) {
                    std::erase_if(descriptor.effects, [&](const vfx::Effect& effect) {
                        return at_muzzle(effect) && (effect.on_fire || effect.on_heavy_fire) &&
                            !(effect.on_idle || effect.on_ads || effect.on_equip ||
                              effect.on_reload || effect.on_inspect);
                    });
                    for (auto& effect : descriptor.effects | std::views::filter(at_muzzle)) {
                        effect.on_fire = false;
                        effect.on_heavy_fire = false;
                    }
                }
                effects = std::make_unique<vfx::System>(gpu, std::move(descriptor),
                    parse(blob(pack, stem + ".vfx.json")), blob(pack, stem + ".vfx.bin").bytes,
                    [&](const std::string& name, bool color) {
                        return texture(name, color, {255, 255, 255, 255}).legacy.Get();
                    });
            }
        }
    }
    const auto muzzle_path = root / "data/weapons/muzzle.json";
    if (std::filesystem::is_regular_file(muzzle_path)) {
        muzzle_spec_ = vfx::find_muzzle_spec(read_json(muzzle_path), weapon_key);
    }
    if (muzzle_bone_ >= 0 && !skin_muzzle_flash) {
        const auto layers = FileLayers::upward(root);
        muzzle = MuzzleFlash::load(gpu, root, weapon_key,
            [&](const std::string& name, bool color) -> ID3D11ShaderResourceView* {
                const auto key = "upstream:" + name + (color ? ":color" : ":linear");
                if (const auto it = textures.find(key); it != textures.end()) {
                    return it->second.legacy.Get();
                }
                const auto file = layers.resolve(std::filesystem::path("aim-viewmodel") / name);
                if (!file) return nullptr;
                const auto bytes = assets::read_asset_bytes(*file);
                const auto decoded = assets::decode_image(bytes, name,
                    color ? assets::ImageUsage::color : assets::ImageUsage::linear);
                return textures.emplace(key, upload(gpu, decoded, color, false))
                    .first->second.legacy.Get();
            });
    }

    trace_phase("effects");
    const auto vertex = compile("vs_main", "vs_5_0");
    const auto pixel = compile("ps_main", "ps_5_0");
    const auto emissive_pixel = compile("ps_emissive", "ps_5_0");
    require(gpu->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(),
                                   nullptr, &vs), "Create viewmodel vertex shader");
    require(gpu->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(),
                                  nullptr, &ps), "Create viewmodel pixel shader");
    require(gpu->CreatePixelShader(emissive_pixel->GetBufferPointer(),
                                   emissive_pixel->GetBufferSize(), nullptr, &emissive_ps),
            "Create viewmodel emissive shader");
    const auto ring_pixel = compile("ps_ads_ring", "ps_5_0");
    require(gpu->CreatePixelShader(ring_pixel->GetBufferPointer(), ring_pixel->GetBufferSize(),
                                   nullptr, &ring_ps),
            "Create viewmodel sight ring shader");
    const std::pair<const char*, ComPtr<ID3D11PixelShader>*> gaia_shaders[] = {
        {"ps_gaia_sight", std::addressof(gaia_sight_ps)},
        {"ps_gaia_projector", std::addressof(gaia_projector_ps)},
        {"ps_primordium_sight", std::addressof(primordium_sight_ps)}};
    for (const auto& [entry, shader_out] : gaia_shaders) {
        const auto gaia_pixel = compile(entry, "ps_5_0");
        require(gpu->CreatePixelShader(gaia_pixel->GetBufferPointer(),
                                       gaia_pixel->GetBufferSize(), nullptr,
                                       shader_out->GetAddressOf()),
                "Create viewmodel Gaia sight shader");
    }
    trace_phase("shaders");
    constexpr D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position)},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal)},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv)},
        {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, offsetof(Vertex, joints)},
        {"BLENDWEIGHT", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Vertex, weights)},
        {"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, tangent)},
    };
    require(gpu->CreateInputLayout(elements, static_cast<UINT>(std::size(elements)),
        vertex->GetBufferPointer(), vertex->GetBufferSize(), &layout), "Create viewmodel layout");
    constants = buffer(gpu, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
    D3D11_SAMPLER_DESC sampling{};
    sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampling.MaxLOD = D3D11_FLOAT32_MAX;
    require(gpu->CreateSamplerState(&sampling, &sampler), "Create viewmodel sampler");
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    require(gpu->CreateSamplerState(&sampling, &clamped), "Create viewmodel clamp sampler");
    sampling.Filter = D3D11_FILTER_ANISOTROPIC;
    sampling.MaxAnisotropy = D3D11_REQ_MAXANISOTROPY;
    sampling.MipLODBias = -.5f;
    require(gpu->CreateSamplerState(&sampling, &valorant_clamped),
            "Create viewmodel detail clamp sampler");
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    require(gpu->CreateSamplerState(&sampling, &valorant_sampler),
            "Create viewmodel detail sampler");
    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = true;
    rasterizer.MultisampleEnable = true;
    require(gpu->CreateRasterizerState(&rasterizer, &raster), "Create viewmodel rasterizer");
    D3D11_BLEND_DESC blending{};
    auto& target = blending.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require(gpu->CreateBlendState(&blending, &blend), "Create viewmodel transparency");
    // Gaia sight: the shader outputs premultiplied color, the wing projector adds on top.
    target.SrcBlend = D3D11_BLEND_ONE;
    require(gpu->CreateBlendState(&blending, &premultiplied_blend), "Create Gaia sight blend");
    target.DestBlend = D3D11_BLEND_ONE;
    require(gpu->CreateBlendState(&blending, &additive_blend), "Create Gaia projector blend");
    // Upstream's Edge energy overlays use three.js AdditiveBlending, which without
    // premultiplied alpha is gl.blendFunc(SRC_ALPHA, ONE) on color and alpha.
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_ONE;
    require(gpu->CreateBlendState(&blending, &alpha_additive_blend),
            "Create viewmodel additive overlay blend");
    D3D11_DEPTH_STENCIL_DESC alpha_depth{};
    alpha_depth.DepthEnable = true;
    alpha_depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    alpha_depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    require(gpu->CreateDepthStencilState(&alpha_depth, &blend_depth), "Create viewmodel glass depth");
    if (muzzle) {
        auto mask = alpha_depth;
        mask.StencilEnable = true;
        mask.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
        mask.FrontFace = mask.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
                                         D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
        require(gpu->CreateDepthStencilState(&mask, &muzzle_mask_alpha), "Create muzzle glass mask");
        mask.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        mask.DepthFunc = D3D11_COMPARISON_LESS;
        require(gpu->CreateDepthStencilState(&mask, &muzzle_mask), "Create muzzle viewmodel mask");
    }
}

void Viewmodel::Impl::resize(unsigned w, unsigned h, unsigned aa)
{
    if (depth && w == width && h == height && aa == samples) {
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = 1;
    desc.SampleDesc.Count = aa;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> texture;
    require(device->CreateTexture2D(&desc, nullptr, &texture), "Create viewmodel depth texture");
    require(device->CreateDepthStencilView(texture.Get(), nullptr, depth.ReleaseAndGetAddressOf()),
            "Create viewmodel depth view");
    width = w;
    height = h;
    samples = aa;
}

void Viewmodel::Impl::load_buddy(const std::string& id)
{
    buddy_id = id;
    buddy.reset();
    if ((id != "immortal" && id != "radiant") || buddy_socket < 0) {
        return;
    }
    try {
        std::optional<assets::Pack> pack;
        std::error_code error;
        for (const auto& dir : buddy_pack_dirs) {
            const auto candidate = dir / (id + ".pack");
            if (std::filesystem::is_regular_file(candidate, error)) {
                pack = assets::read_pack(candidate);
                break;
            }
        }
        if (!pack) {
            av::log(LogLevel::warning, "Gun buddy pack missing: " + id);
            return;
        }
        const auto stem = "aim-viewmodel/gun-buddy-" + id;
        auto data = parse(blob(*pack, stem + ".json"));
        const auto& bin = blob(*pack, stem + ".bin").bytes;
        // The buddy export lists only the mesh start ("mesh": [0]); section() needs [start, size].
        if (auto& range = data.at("offsets").at("mesh"); range.size() == 1) {
            const auto start = range.at(0).get<std::size_t>();
            if (start > bin.size()) throw std::runtime_error("Gun buddy mesh offset outside payload");
            range.push_back(bin.size() - start);
        }
        data.at("offsets")["mesh.mesh"] = data.at("offsets").at("mesh");
        // Material slots: pbr body, additive glow ring, masked coin decal (gun-buddy.mjs build).
        json overrides = json::array();
        for (const auto& slot : data.at("materials")) {
            const auto type = slot.value("type", std::string{"pbr"});
            const auto tint = slot.contains("tint") ? slot.at("tint") : json::array({1, 1, 1});
            const json color = json::array({tint.at(0), tint.at(1), tint.at(2), 1});
            if (type == "glow") {
                overrides.push_back({{"name", "buddy:glow"}, {"unlitColor", tint}, {"additive", true}});
            } else if (type == "decal") {
                const auto map = slot.value("color", std::string{});
                overrides.push_back({{"name", "buddy:decal"}, {"colorMap", map},
                    {"materialMaps", {{"alphaMap", map}}}, {"alphaCutoff", .4f},
                    {"baseColorFactor", color}, {"roughness", .4f}, {"metalness", .6f}});
            } else {
                // The MRS texture packs metal/rough/spec, so web binds it only as rough/metal maps.
                overrides.push_back({{"name", "buddy:body"}, {"colorMap", slot.value("color", std::string{})},
                    {"normalMap", slot.value("normal", std::string{})},
                    {"ormMap", slot.value("orm", std::string{})}, {"baseColorFactor", color},
                    {"roughness", .3f}, {"metalness", .3f}, {"envMapIntensity", 1.5f}});
            }
        }
        auto& b = buddy.emplace();
        b.rig = read_rig(data.at("skeleton"));
        const auto mats = materials_from(device.Get(), b.textures, *pack, json::object(), overrides);
        b.mesh = mesh(device.Get(), data, bin, "mesh", b.rig, false, mats);

        // ATTACH: 90 degree twist around the socket's vertical axis so the coin faces the camera.
        const glm::quat attach_q = quaternion({0.f, 0.f, -0.70710678f, 0.70710678f});
        static const std::unordered_map<std::string_view, glm::vec3> weapon_offsets{
            {"classic", {1, 0, 0}}, {"bandit", {1, 0, 0}}, {"ghost", {0, 1, 0}},
            {"stinger", {0, .5f, 0}}, {"spectre", {0, .5f, 0}}, {"bucky", {0, 1, 0}},
            {"judge", {0, 1.5f, 0}}, {"bulldog", {0, 1, 0}}, {"guardian", {0, 1.5f, 0}},
            {"phantom", {0, .5f, 0}}, {"marshal", {0, 1, 0}}, {"outlaw", {0, 1.5f, 0}},
            {"ares", {0, .5f, 0}}, {"odin", {0, 1.5f, 0}}};
        const auto woff_it = weapon_offsets.find(buddy_weapon);
        const glm::vec3 woff = woff_it == weapon_offsets.end() ? glm::vec3{0} : woff_it->second;

        // clearanceOffset: push the charm out of skins whose body is wider than the base gun.
        glm::vec3 extra{0};
        auto buddy_data = section(data, bin, "mesh");
        const auto buddy_positions =
            take<glm::vec3>(buddy_data, data.at("mesh").at("verts").get<std::size_t>());
        if (!buddy_gun_positions.empty()) {
            const auto socket_world = gun.world(gun.bind)[static_cast<std::size_t>(buddy_socket)];
            const glm::vec3 sp{socket_world[3]};
            const glm::quat sq = glm::normalize(glm::quat_cast(glm::mat3(socket_world)));
            const glm::vec3 off_pos = sp + sq * woff;
            const glm::quat off_q = sq * attach_q;
            glm::vec3 bmn{std::numeric_limits<float>::max()}, bmx{-std::numeric_limits<float>::max()};
            for (const auto& v : buddy_positions) {
                const auto w = off_pos + off_q * v;
                bmn = glm::min(bmn, w);
                bmx = glm::max(bmx, w);
            }
            float lmin = std::numeric_limits<float>::max(), lmax = -lmin;
            for (const auto& g : buddy_gun_positions) {
                const float dx = g.x - sp.x, dz = g.z - sp.z;
                if (dx * dx + dz * dz > 36.f) continue;
                lmin = std::min(lmin, g.y);
                lmax = std::max(lmax, g.y);
            }
            const float sign = lmin <= lmax ? (sp.y >= (lmin + lmax) * .5f ? 1.f : -1.f) : 1.f;
            const float pad = .5f;
            float surf = sign > 0 ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            bool found = false;
            for (const auto& g : buddy_gun_positions) {
                if (g.x < bmn.x - pad || g.x > bmx.x + pad || g.z < bmn.z - pad || g.z > bmx.z + pad) continue;
                if (sign > 0 ? g.y > surf : g.y < surf) surf = g.y;
                found = true;
            }
            if (found) {
                const float margin = .6f;
                const float inner = sign > 0 ? bmn.y : bmx.y;
                const float push = sign > 0 ? surf + margin - inner : inner - (surf - margin);
                if (push > .0001f) {
                    extra = glm::inverse(sq) * glm::vec3{0, sign, 0} * push;
                }
            }
        }
        b.offset = glm::translate(glm::mat4{1}, woff + extra) * glm::mat4_cast(attach_q);
    } catch (const std::exception& exception) {
        buddy.reset();
        av::log(LogLevel::warning, "Gun buddy " + id + " unavailable: " + exception.what());
    }
}

void Viewmodel::Impl::prepare(const ViewmodelInput& input)
{
    if (input.gun_buddy != buddy_id) load_buddy(input.gun_buddy);
    Pose a = arms.bind;
    Pose g = gun.bind;
    const auto sample = [&](const char* key, float time, bool loop, Pose& out) {
        const auto it = clips.find(key);
        if (it != clips.end()) {
            it->second.sample(time, loop, out);
        }
    };
    const auto pin_gun_idle = [&](Pose& pose) {
        if (!gun_idle_pins_pose) {
            return;
        }
        for (const int bone : gun_idle_pins) {
            if (bone >= 0 && static_cast<std::size_t>(bone) < pose.size()) {
                pose[static_cast<std::size_t>(bone)] =
                    (*gun_idle_pins_pose)[static_cast<std::size_t>(bone)];
            }
        }
    };

    bool visual_kunai = false;
    if (naru) {
        // port: app/site/aim-viewmodel/naru-kami.mjs:41-53 (formAt) @91eb5be
        if (input.melee_transform) {
            const float swap_delay = input.melee_from_kunai ? naru->swap_kunai : naru->swap_katana;
            visual_kunai = input.inspect_seconds >= swap_delay
                ? input.melee_kunai : input.melee_from_kunai;
        } else {
            visual_kunai = input.melee_kunai;
        }
        if (input.equip_seconds >= 0.f &&
            (input.inspect_seconds < 0.f || input.equip_seconds < input.inspect_seconds)) {
            visual_kunai = naru->start_kunai;
        }
    }
    // port: app/site/aim-viewmodel/naru-kami.mjs:24-27 (idle wrapper) @91eb5be
    if (naru && visual_kunai) {
        naru->kunai_idle.sample(0, false, a);
    } else {
        sample("armsIdle", 0, false, a);
    }
    // Idle loops for skins that ship an animated idle (orb and turbine); one frame clips stay still.
    sample("gunIdle", input.seconds, true, g);
    if (const auto evori_it = clips.find("evoriAds"); evori_it != clips.end() && input.ads > 0.f) {
        evori_it->second.sample(std::clamp(input.ads, 0.f, 1.f) * evori_it->second.duration, false, g);
    }
    const Pose idle_gun = g;
    const auto ads = std::clamp(input.ads, 0.f, 1.f);
    Pose ads_pose;
    if (ads > 0 && clips.contains("armsAds")) {
        ads_pose = a;
        sample("armsAds", 0, false, ads_pose);
    }
    const auto equipping = [&](const auto& clip) {
        return clip && input.equip_seconds * clip->rate < clip->tracks.duration;
    };
    const auto playing = [&](const char* arms_key, const char* gun_key, float seconds) {
        const auto active = [&](const char* name) {
            const auto clip = clips.find(name);
            return clip != clips.end() && seconds < clip->second.duration;
        };
        return seconds >= 0 && (active(arms_key) || active(gun_key));
    };
    const bool is_melee = input.is_melee || (!input.native_graph_frame && !graph && !locomotion);
    const bool shot_since_equip = input.fire_seconds >= 0 && input.fire_seconds <= input.equip_seconds;
    const bool inspect_since_equip = input.inspect_seconds >= 0 && input.inspect_seconds <= input.equip_seconds;
    const bool equip_active = input.equip_seconds >= 0 && !shot_since_equip &&
        (equipping(arm_equip) || equipping(gun_equip));
    // ADS ends the draw pose: the sim zooms during equip, so the gun must follow the zoom into
    // the ADS placement instead of staying in the draw clip until it finishes.
    const bool equip_restarted = input.equip_seconds < last_equip_seconds;
    if (equip_restarted) equip_ads_cut = false;
    last_equip_seconds = input.equip_seconds;
    if (equip_active && ads > 0.f) equip_ads_cut = true;
    const bool equip = equip_active && !inspect_since_equip && !equip_ads_cut;
    const bool reload = input.reload_seconds >= 0 &&
        ((clips.contains("armsReload") && clips.contains("gunReload")) ||
         playing("armsReload", "gunReload", input.reload_seconds));
    const auto inspect_clip = clips.find("armsInspect");
    const bool clip_inspect = !equip && !reload && ads <= 0.f && inspect_clip != clips.end() &&
        input.inspect_seconds >= 0 && input.inspect_seconds < inspect_clip->second.duration &&
        !(input.fire_seconds >= 0 && input.fire_seconds <= input.inspect_seconds);
    // port: app/site/next/js/DXHU7cEs.js:5 (br, inspecting condition) and 109 (pick) @91eb5be
    const MeleeMontage* active_inspect = melee_inspect ? &*melee_inspect : nullptr;
    const std::vector<MeleeMontage>* active_attacks = &melee_attacks;
    const MeleeMontage* active_heavy = melee_heavy ? &*melee_heavy : nullptr;
    if (naru) {
        if (input.melee_transform) {
            active_inspect = input.melee_kunai
                ? (naru->to_kunai ? &*naru->to_kunai : nullptr)
                : (naru->to_katana ? &*naru->to_katana : nullptr);
        } else if (input.melee_kunai) {
            active_inspect = naru->kunai_inspect ? &*naru->kunai_inspect : nullptr;
        }
        if (input.melee_kunai && !naru->kunai_attacks.empty()) {
            active_attacks = &naru->kunai_attacks;
        }
        if (input.melee_kunai) {
            active_heavy = naru->kunai_heavy ? &*naru->kunai_heavy : nullptr;
        }
    }
    const bool melee_inspecting = active_inspect &&
        av::melee::inspect_running(input.inspect_seconds, active_inspect->duration,
            input.fire_seconds, input.reload_seconds, input.equip_seconds, input.ads,
            active_inspect->looping);
    const bool inspect = melee_inspecting || clip_inspect;
    // DXHU7cEs.js:40,133-141 @91eb5be (bb, __aimFrame and __aimGunParent).
    const bool native_frame = input.native_graph_frame && graph && ik.wgo >= 0 &&
        !is_melee && !equip && !reload && !inspect;
    if (native_frame && !ads_pose.empty()) blend_pose(a, ads_pose, ads);
    const bool first_frame = last_seconds < 0.f || input.seconds < last_seconds;
    const float dt = !first_frame
        ? std::min(0.1f, input.seconds - last_seconds) : 0.f;
    last_seconds = input.seconds;
    const float raw_speed = std::hypot(input.forward_speed, input.right_speed);
    const float speed_mps = raw_speed > 1e-5f ? raw_speed : input.moving * input.run_speed;
    if (input.warmup_seconds > 0.f) {
        // Capture aid: settle the state tracks so the first drawn frame shows the target pose.
        for (float t = 0.f; t < input.warmup_seconds; t += 1.f / 60.f) {
            graph_state.update(1.f / 60.f, speed_mps, input.run_speed, input.grounded,
                               input.crouch_alpha);
        }
    }
    graph_state.update(dt, speed_mps, input.run_speed, input.grounded, input.crouch_alpha);
    const auto recoil = procedural_recoil_kick(input.fire_seconds, input.recoil_pitch,
                                               input.recoil_yaw, input.firing_error,
                                               input.fire_tick, input.left_handed,
                                               tuning.kick_distance);
    const float fallback_envelope = fallback_fire_envelope(input.fire_seconds, input.fire_burst_span,
        input.fire_burst_index > 0 ? input.fire_interval_seconds : 0.f);
    if (is_melee) {
        melee_airborne.update(dt, input.grounded, input.vertical_speed);
    } else {
        melee_airborne.reset();
    }

    const auto moving = std::clamp(input.moving, 0.f, 1.f);
    const float mirror = input.left_handed ? -1.f : 1.f;
    const glm::vec2 aim_primary{mirror * input.aim_yaw, input.aim_pitch};
    const glm::vec2 aim_secondary{mirror * input.aim_yaw2, input.aim_pitch2};
    // port: app/site/aim-ads/graph-runtime.mjs (_n.pose: locomotion weight
    // 1 - locoKickScale * kick, __aimAdsMovementGain, secondaryAlpha 1 - 0.8 zoomed) @f74986c
    const auto apply_layers = [&](const FpGraph& layer) {
        layer.apply(a, arms, input.seconds, moving, ads, aim_primary, &graph_state,
                    recoil.loco_scale * (1.f + 2.f * ads * moving), aim_secondary,
                    1.f - .8f * ads);
    };
    const bool animated = input.seconds > 0 || input.moving > 0 || input.aim_yaw ||
        input.aim_pitch || !input.grounded || input.crouch_alpha > 0 ||
        graph_state.land_blend > 0;
    const bool gun_firing = [&] {
        const auto clip = clips.find("gunFire");
        return input.fire_seconds >= 0 && clip != clips.end() &&
            input.fire_seconds < clip->second.duration;
    }();
    const auto fire_time = [&](const char* key) {
        const auto clip = clips.find(key);
        return scale_fire_to_interval && input.fire_interval_seconds > 0.f && clip != clips.end()
            ? input.fire_seconds * clip->second.duration / input.fire_interval_seconds
            : input.fire_seconds;
    };
    const bool alt_fire = is_melee && input.fire_heavy && clips.contains("armsFireAlt");
    const char* arms_fire = alt_fire ? "armsFireAlt" : "armsFire";
    const char* gun_fire = alt_fire ? "gunFireAlt" : "gunFire";
    const bool swing = playing(arms_fire, gun_fire, input.fire_seconds);
    const auto* selected_melee = input.melee_heavy ?
        active_heavy :
        (active_attacks->empty() ? nullptr :
            &(*active_attacks)[input.melee_combo % active_attacks->size()]);
    const bool melee_swinging = !reload && !equip && !alt_fire && !melee_inspecting &&
        is_melee && selected_melee && input.fire_seconds >= 0.f &&
        input.fire_seconds < selected_melee->duration;
    if (reload) {
        sample("armsReload", input.reload_seconds, false, a);
        sample("gunReload", input.reload_seconds, false, g);
    } else if (equip) {
        if (arm_equip) {
            apply_equip(a, *arm_equip, input.equip_seconds);
        }
        if (gun_equip) {
            apply_equip(g, *gun_equip, input.equip_seconds);
        }
    } else if (alt_fire && swing) {
        sample(arms_fire, fire_time(arms_fire), false, a);
        sample(gun_fire, fire_time(gun_fire), false, g);
    } else if (melee_inspecting || melee_swinging) {
        if (equip_active && inspect_since_equip) {
            if (arm_equip) apply_equip(a, *arm_equip, input.equip_seconds);
            if (gun_equip) apply_equip(g, *gun_equip, input.equip_seconds);
        }
        const auto& montage = melee_inspecting ? *active_inspect : *selected_melee;
        const float elapsed = melee_inspecting ? input.inspect_seconds : input.fire_seconds;
        const auto weight = av::melee::montage_weight(elapsed,
            montage.duration, montage.blend_in, montage.blend_out, montage.looping);
        if (weight > 0.f) {
            auto arms_target = a;
            montage.arms.sample(elapsed, false, arms_target);
            blend_pose(a, arms_target, weight);
            if (montage.gun) {
                auto gun_target = g;
                montage.gun->sample(elapsed, false, gun_target);
                blend_pose(g, gun_target, weight);
            }
        }
    } else if (inspect) {
        if (equip_active && inspect_since_equip) {
            if (arm_equip) apply_equip(a, *arm_equip, input.equip_seconds);
            if (gun_equip) apply_equip(g, *gun_equip, input.equip_seconds);
        }
        const float weight = std::clamp(std::min(input.inspect_seconds / .2f,
            (inspect_clip->second.duration - input.inspect_seconds) / .2f), 0.f, 1.f);
        auto arms_target = a;
        auto gun_target = g;
        sample("armsInspect", input.inspect_seconds, false, arms_target);
        sample("gunInspect", input.inspect_seconds, false, gun_target);
        blend_pose(a, arms_target, weight);
        blend_pose(g, gun_target, weight);
    } else if (native_frame && graph->has_fire() && (animated || input.fire_seconds >= 0)) {
        // The graph's fire montage is additive and blends out, so bob and aim sway keep running
        // through a spray instead of switching off for every shot.
        if (input.fire_seconds >= 0) {
            graph->apply_fire(a, arms, input.fire_seconds, tuning.fire_blend_in,
                              tuning.fire_blend_out);
        }
        apply_layers(*graph);
        if (gun_firing) {
            sample("gunFire", fire_time("gunFire"), false, g);
            pin_gun_idle(g);
        }
    } else if (swing) {
        sample(arms_fire, fire_time(arms_fire), false, a);
        sample(gun_fire, fire_time(gun_fire), false, g);
        if (std::string_view(gun_fire) == "gunFire") {
            pin_gun_idle(g);
        }
    } else if (animated) {
        if (native_frame) {
            apply_layers(*graph);
        } else if (!locomotion && moving > 0) {
            // port: app/site/next/js/DXHU7cEs.js:17 (fe, additive walk) @f74986c
            const auto walk = clips.find("armsWalk");
            if (walk != clips.end()) {
                auto start = a;
                auto current = a;
                walk->second.sample(0, true, start);
                walk->second.sample(input.seconds, true, current);
                for (std::size_t i = 0; i < a.size(); ++i) {
                    a[i].position += (current[i].position - start[i].position) * moving;
                    a[i].rotation *= glm::slerp(glm::quat{1, 0, 0, 0},
                        glm::conjugate(start[i].rotation) * current[i].rotation, moving);
                }
            }
        }
    }

    // DXHU7cEs.js:148,158 @91eb5be (bm, _t, bN). Reload and equip retain the loco layer.
    if (!native_frame && locomotion && !is_melee && !inspect) {
        locomotion->apply(a, arms, input.seconds, moving, 0.f, {}, &graph_state,
                          1.f - .6f * fallback_envelope);
    }
    const float slot_ads = equip || reload || (!native_frame && ads_pose.empty()) ? 0.f : ads;
    if (!native_frame && slot_ads > 0) blend_pose(a, ads_pose, slot_ads);

    glm::mat4 rig_motion{1};
    if (native_frame) {
        const auto lean = procedural_lean(input.forward_speed, input.right_speed,
                                          input.left_handed, input.zoomable);
        const auto lower = procedural_lower(speed_mps, input.run_speed, input.zoomable, ads);
        apply_wgo_procedural(a, arms, ik, lean, lower, recoil, ads);
    } else if (!is_melee) {
        const auto lean = locomotion ? procedural_lean(input.forward_speed, input.right_speed,
            input.left_handed, input.zoomable) : ProceduralOffset{};
        // Ft and qt use the upstream movement table's unscaled run speed (DXHU7cEs.js:22 @91eb5be).
        const auto lower = locomotion ? procedural_lower(speed_mps, 6.75f, input.zoomable,
            0.f) : ProceduralOffset{};
        rig_motion = fallback_rig_motion(movement_pivot, punch_pivot, lean, lower, 1.f - ads,
                                         fallback_envelope, input.fire_burst_index);
    }
    const auto clip_seconds = [](const std::optional<PackedClip>& clip) {
        return clip && clip->rate > 0.f ? clip->tracks.duration / clip->rate : 0.f;
    };
    const float equip_duration = std::max(clip_seconds(arm_equip), clip_seconds(gun_equip));
    const bool active_gunfire = !is_melee && input.fire_seconds >= 0.f &&
        (recoil.kick_alpha > 0.f || fallback_envelope > 0.f);
    EvaluatedPose pose;
    pose.idle = !equip && !reload && !inspect && !swing && !gun_firing &&
        !melee_swinging && !active_gunfire;
    // Both clients clear reload_seconds at the simulation boundary. Blend after
    // locomotion and IK so the switch back to the native graph is continuous.
    using Phase = ReloadBlend::Phase;
    const bool resume_idle = pose.idle && !first_frame && !equip_restarted &&
        ads <= 0.f && input.warmup_seconds <= 0.f;
    reload_blend.update(input.seconds, reload ? Phase::reload :
        (resume_idle ? Phase::idle : Phase::interrupt), a, g, rig_motion);
    if (effects) {
        // Animated idle bones (orb and turbine) keep looping through the entire fade.
        for (const auto& name : effects->idle_bones()) {
            if (const auto bone = gun.index(name); bone >= 0) {
                g[static_cast<std::size_t>(bone)] = idle_gun[static_cast<std::size_t>(bone)];
            }
        }
    }
    if (pose.idle && equip_duration > 0.f && input.equip_seconds >= equip_duration &&
        !shot_since_equip) {
        pose.post_equip_seconds = input.equip_seconds - equip_duration;
    }
    const float breath_target = pose.idle
        ? std::clamp(1.f - moving, 0.f, 1.f) * std::clamp(1.f - ads, 0.f, 1.f)
        : 0.f;
    // Leaving idle drops the sway at once, so shots, equips and reloads keep the exact
    // upstream poses; only the return to idle fades in.
    if (first_frame || input.warmup_seconds > 0.f || !pose.idle) {
        breath_blend = breath_target;
    } else if (dt > 0.f) {
        const float tau = breath_target > breath_blend ? 0.25f : 0.08f;
        breath_blend += (breath_target - breath_blend) * (1.f - std::exp(-dt / tau));
    }
    pose.inspect_seconds = inspect || inspect_clip == clips.end() ? input.inspect_seconds : -1.f;
    if (inspect && inspect_clip != clips.end()) {
        pose.inspect_progress = input.inspect_seconds / inspect_clip->second.duration;
    }
    if (recon_grip) {
        auto& rg = *recon_grip;
        const float r_dt = (rg.last_time < 0.f || input.seconds < rg.last_time)
            ? 0.f : std::min(0.05f, input.seconds - rg.last_time);
        rg.last_time = input.seconds;
        if (!reload) {
            rg.weight = std::min(1.f, rg.weight + r_dt / 0.10f);
        } else {
            rg.weight = std::min(rg.weight, std::max(0.f, 1.f - input.reload_seconds / 0.08f));
        }
        if (rg.weight > 0.f) {
            const auto aw_now = arms.world(a);
            const auto gw_now = gun.world(g);
            const int parent_idx = arms.parents[static_cast<std::size_t>(rg.clavicle)];
            const glm::mat4 gun_world = aw_now[static_cast<std::size_t>(attach_bone)] *
                attachment * gw_now[static_cast<std::size_t>(rg.gun_root)];
            const glm::mat4 local = glm::inverse(aw_now[static_cast<std::size_t>(parent_idx)]) *
                gun_world * rg.reference;
            const glm::vec3 p(local[3]);
            const glm::vec3 s(glm::length(glm::vec3(local[0])),
                              glm::length(glm::vec3(local[1])),
                              glm::length(glm::vec3(local[2])));
            glm::mat3 rot_m(1.f);
            if (s.x > 1e-6f) rot_m[0] = glm::vec3(local[0]) / s.x;
            if (s.y > 1e-6f) rot_m[1] = glm::vec3(local[1]) / s.y;
            if (s.z > 1e-6f) rot_m[2] = glm::vec3(local[2]) / s.z;
            const glm::quat q = glm::normalize(glm::quat_cast(rot_m));
            auto& root_b = a[static_cast<std::size_t>(rg.clavicle)];
            root_b.position = glm::mix(root_b.position, p, rg.weight);
            root_b.rotation = glm::slerp(root_b.rotation, q, rg.weight);
            root_b.scale = glm::mix(root_b.scale, s, rg.weight);
            for (std::size_t i = 1; i < rg.branch_bones.size(); ++i) {
                auto& child = a[static_cast<std::size_t>(rg.branch_bones[i])];
                const auto& ref_b = rg.branch_idle[i];
                child.position = glm::mix(child.position, ref_b.position, rg.weight);
                child.rotation = glm::slerp(child.rotation, ref_b.rotation, rg.weight);
                child.scale = glm::mix(child.scale, ref_b.scale, rg.weight);
            }
        }
    }
    if (support_grip && support_grip->clavicle >= 0) {
        const auto smooth = [](float v) {
            const float t = std::clamp(v, 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        };
        const auto& sg = *support_grip;
        const float equip_w = equip
            ? smooth((input.equip_seconds - sg.equip_start) / (sg.equip_contact - sg.equip_start))
            : 1.f;
        const auto r_clip = clips.find("armsReload");
        const float r_dur = r_clip != clips.end() ? r_clip->second.duration : 0.f;
        const float reload_w = (reload && r_dur > 0.f)
            ? 1.f - smooth(input.reload_seconds / 0.14f) *
                    smooth((r_dur - input.reload_seconds) / 0.14f)
            : 1.f;
        const float inspect_w = (inspect && inspect_clip != clips.end())
            ? std::clamp(std::min(input.inspect_seconds / 0.2f,
                (inspect_clip->second.duration - input.inspect_seconds) / 0.2f), 0.f, 1.f)
            : 0.f;
        const float weight = equip_w * reload_w * (1.f - smooth(inspect_w));
        if (weight > 0.f) {
            const auto aw_now = arms.world(a);
            const int parent_idx = arms.parents[static_cast<std::size_t>(sg.clavicle)];
            const glm::mat4 parent_from_gun =
                glm::inverse(aw_now[static_cast<std::size_t>(parent_idx)]) *
                (aw_now[static_cast<std::size_t>(attach_bone)] * attachment);
            const glm::vec3 offset = glm::mat3(parent_from_gun) *
                glm::vec3(sg.forward, sg.side, sg.up + 1.25f * ads) * weight;
            a[static_cast<std::size_t>(sg.clavicle)].position += offset;
        }
    }
    pose.aw = arms.world(a);
    if (input.kayo_arms_enabled && input.team_tint >= 0) {
        if (!kayo_load_attempted) {
            load_kayo_arms();
        }
        if (kayo_arms) {
            const auto ka_pose = remap_arm_pose(kayo_arms->rig, arms, a, kayo_bone_map);
            pose.kaw = kayo_arms->rig.world(ka_pose);
        }
    }
    if (naru) {
        // port: app/site/aim-viewmodel/naru-kami.mjs:60-73 @91eb5be
        if (!visual_kunai && naru->katana_root_flip && naru->root_bone >= 0) {
            g[static_cast<std::size_t>(naru->root_bone)].rotation *= *naru->katana_root_flip;
        }
        g[static_cast<std::size_t>(naru->kunai_bone)].scale =
            glm::vec3{visual_kunai ? 1.f : 1e-4f};
        g[static_cast<std::size_t>(naru->katana_bone)].scale =
            glm::vec3{visual_kunai ? 1e-4f : 1.f};
    }
    pose.gw = gun.world(g);
    const auto offset = glm::translate(glm::mat4{1},
        {ads_x * slot_ads, glm::mix(hip_y, ads_y, slot_ads), 0});
    const auto melee_xform = is_melee
        ? glm::translate(glm::mat4{1}, {0.f, melee_airborne.lift(), 0.f}) *
          glm::rotate(glm::mat4{1}, melee_airborne.pitch(), {1.f, 0.f, 0.f})
        : glm::mat4{1};
    const auto breath = procedural_idle_breathing(input.seconds, breath_blend);
    const auto gun_pivot = glm::vec3(offset * camera * glm::vec4(movement_pivot, 1.f));
    const glm::quat breath_q{glm::radians(
        glm::vec3{breath.pitch_deg, breath.yaw_deg, breath.roll_deg})};
    glm::mat4 breath_xform = glm::mat4_cast(breath_q);
    breath_xform[3] = glm::vec4(
        gun_pivot - breath_q * gun_pivot + breath.translation_rig, 1.f);
    pose.mount = glm::scale(glm::mat4{1}, glm::vec3{input.left_handed ? -1.f : 1.f, 1, 1}) *
        melee_xform * breath_xform * offset * camera * rig_motion;
    if (native_frame && ads > 1e-5f) {
        // DXHU7cEs.js __aimPlacement: the gun turns toward where the bullet goes and kicks back.
        pose.mount = ads_placement(tuning, {ads, input.recoil_pitch, input.recoil_yaw,
            input.cam_recoil_pitch, input.cam_recoil_yaw, input.cam_follow_pitch,
            input.cam_follow_yaw, input.zoom_scale, input.fire_seconds,
            input.fire_cycle_seconds}) * pose.mount;
    }
    // Reload uses the authored socket. Native idle can use a different parent,
    // so fading just the local poses would still leave a one-frame mount jump.
    const auto& socket = pose.aw[static_cast<std::size_t>(attach_bone)];
    const auto parent = native_frame && ik.wgo != attach_bone
        ? reload_blend.blend_socket(pose.aw[static_cast<std::size_t>(ik.wgo)], socket)
        : socket;
    pose.gun_mount = pose.mount * parent * attachment;
    pose.ads = ads;
    if (sight) {
        sight_open.update(ads, input.seconds);
        auto device_pose = sight->rig.bind;
        if (sight->open_pose) {
            if (sight_open.open) {
                device_pose = *sight->open_pose;
            }
        } else if (!sight_open.open) {
            const auto fold = av::sight::fold(input.seconds, false, -1.f, sight_open.close_at,
                                              sight->montage_open, sight->montage_close);
            if (fold.clip == av::sight::Fold::Clip::close && sight->close) {
                sight->close->sample(fold.time, device_pose);
            }
        } else if (sight->open) {
            const auto fold = av::sight::fold(input.seconds, true, sight_open.open_at, -1.f,
                                              sight->montage_open, sight->montage_close);
            if (fold.clip == av::sight::Fold::Clip::open) {
                sight->open->sample(fold.time, device_pose);
            } else if (sight->idle) {
                sight->idle->sample(0.f, device_pose);
            }
        }
        pose.sw = sight->rig.world(device_pose);
        pose.sight_visible = sight->route.mesh_visible;
        pose.sight_open = sight_open.open;
    }
    pose.visual_kunai = visual_kunai;
    if (muzzle_bone_ >= 0 && static_cast<std::size_t>(muzzle_bone_) < pose.gw.size()) {
        const auto p = glm::vec3(pose.gun_mount *
            pose.gw[static_cast<std::size_t>(muzzle_bone_)] *
            glm::vec4(muzzle_local_offset_, 1.f));
        muzzle_view_pos_ = {p.x, p.y, p.z};
    } else {
        muzzle_view_pos_.reset();
    }
    gun_bone_view_positions_.clear();
    gun_bone_view_positions_.reserve(pose.gw.size());
    for (const auto& bone : pose.gw) {
        const auto p = glm::vec3(pose.gun_mount * bone[3]);
        gun_bone_view_positions_.push_back({p.x, p.y, p.z});
    }
    prepared_ = std::move(pose);
}

void Viewmodel::Impl::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                           unsigned w, unsigned h, const ViewmodelInput& input)
{
    resize(w, h, target_samples(target));
    if (anisotropy != input.anisotropy) {
        set_texture_filter(device.Get(), sampler, input.anisotropy);
        set_texture_filter(device.Get(), clamped, input.anisotropy);
        anisotropy = input.anisotropy;
    }
    if (!prepared_) {
        prepare(input);
    }
    const auto pose = std::move(*prepared_);
    prepared_.reset();
    const auto& aw = pose.aw;
    const auto& kaw = pose.kaw;
    const auto& gw = pose.gw;
    const auto& mount = pose.mount;
    if (effects) {
        effects->update_materials(input.seconds, pose.idle, pose.inspect_progress,
                                  pose.post_equip_seconds);
    }
    const auto group_emission = [&](const Mesh& m, const Group& group) {
        glm::vec4 emission = group.material.emissive;
        if (effects && !m.arms) {
            const auto strength = effects->material_strength(group.material.name);
            emission = {glm::vec3(emission) * strength, emission.w};
        }
        return emission;
    };
    const auto& gun_mount = pose.gun_mount;
    const float ads = pose.ads;
    constexpr float reference_aspect = 16.f / 9;
    const auto aspect = static_cast<float>(w) / static_cast<float>(h);
    const auto fov = glm::radians(std::clamp(input.fov_horizontal, 10.f, 170.f));
    const auto vertical = 2 * std::atan(std::tan(fov * .5f) / reference_aspect);
    Constants cb{};
    cb.projection = glm::perspectiveRH_ZO(vertical, aspect, .01f, 20.f);
    if (input.valorant_lighting) {
        const auto& ml = input.map_lighting;
        const bool has_shadow = ml.valid && ml.shadow_view && ml.shadow_sampler;
        cb.lighting_flags = {1.f, ml.valid ? static_cast<float>(ml.local_count) : 0.f,
                             has_shadow ? 1.f : 0.f, 0.f};
        cb.sun_direction = {ml.sun_direction[0], ml.sun_direction[1], ml.sun_direction[2], 0.f};
        cb.sun_color = {ml.sun_color[0], ml.sun_color[1], ml.sun_color[2], 0.f};
        cb.sky_light = {ml.sky_color[0], ml.sky_color[1], ml.sky_color[2], 0.f};
        cb.sky_up = {ml.sky_up[0], ml.sky_up[1], ml.sky_up[2], 0.f};
        cb.view_to_world = ml.view_to_world;
        cb.shadow_matrix = ml.shadow_matrix;
        cb.shadow_params = {ml.shadow_params[0], ml.shadow_params[1], ml.shadow_params[2], 0.f};
        cb.ambient_irradiance = {ml.ambient_irradiance[0], ml.ambient_irradiance[1],
                                 ml.ambient_irradiance[2], ml.ambient_valid ? 1.f : 0.f};
        cb.ambient_sh = {ml.ambient_sh[0], ml.ambient_sh[1], ml.ambient_sh[2], ml.ambient_l0};
#if !AV_COMPETITIVE_LOW_LEGACY_LIGHTING
        if (!preserve_legacy_ambient && ml.spatial_ambient.valid) {
            const auto& p = ml.spatial_ambient;
            cb.ambient_irradiance = {p.irradiance[0], p.irradiance[1], p.irradiance[2], 1.f};
            cb.ambient_sh = {p.directional[0], p.directional[1], p.directional[2], p.l0};
        }
#endif
        for (unsigned i = 0; i < ml.local_count && i < cb.locals.size(); ++i) {
            const auto& src = ml.locals[i];
            cb.locals[i].position_radius = {src.position[0], src.position[1], src.position[2],
                                            src.inv_radius2};
            cb.locals[i].color = {src.color[0], src.color[1], src.color[2], 0.f};
            cb.locals[i].direction_outer = {src.direction[0], src.direction[1], src.direction[2],
                                            src.outer_cos};
            cb.locals[i].inner = {src.inner_cos, 0.f, 0.f, 0.f};
        }
    }

    context->OMSetRenderTargets(1, &target, depth.Get());
    context->OMSetDepthStencilState(nullptr, 0);
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster.Get());
    context->IASetInputLayout(layout.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs.Get(), nullptr, 0);
    context->PSSetShader(ps.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
    const std::array<ID3D11SamplerState*, 3> samplers{
        input.valorant_lighting ? valorant_sampler.Get() : sampler.Get(),
        input.valorant_lighting ? valorant_clamped.Get() : clamped.Get(),
        input.valorant_lighting ? input.map_lighting.shadow_sampler : nullptr};
    context->PSSetSamplers(0, 3, samplers.data());
    ID3D11ShaderResourceView* shadow_srv =
        input.valorant_lighting ? input.map_lighting.shadow_view : nullptr;
    context->PSSetShaderResources(6, 1, &shadow_srv);
    const auto apply_arm_tint_and_mask = [&](const Mesh& active_mesh, const Group& group) {
        cb.arm_tint = {0, 0, 0, 0};
        cb.arm_mask_info = active_mesh.arms ? group.material.arm_mask_info : glm::vec4{0};
        if (active_mesh.arms && input.tint_enabled && input.team_tint >= 0 && tints) {
            if (const auto* team = tints->find_team(input.team_tint)) {
                cb.arm_tint = {team->tint_1p[0], team->tint_1p[1], team->tint_1p[2], 1.f};
            }
        }
        ID3D11ShaderResourceView* mask_srv =
            input.valorant_lighting ? group.material.valorant_arm_mask : group.material.arm_mask;
        context->PSSetShaderResources(7, 1, &mask_srv);
    };
    if (champions_2021) {
        auto& ch = *champions_2021;
        const float ch_dt = (ch.last_time < 0.f || input.seconds < ch.last_time)
            ? 0.f : std::min(0.1f, input.seconds - ch.last_time);
        ch.last_time = input.seconds;
        const bool inspecting = input.inspect_seconds >= 0.f &&
            (ch.inspect_duration <= 0.f || input.inspect_seconds < ch.inspect_duration) &&
            input.ads <= 0.f && input.reload_seconds < 0.f;
        if (inspecting && !ch.envelope.empty()) {
            const std::size_t idx = static_cast<std::size_t>(input.inspect_seconds * ch.rate) % ch.envelope.size();
            const float target_b = ch.envelope[idx];
            const float k = target_b > ch.beat ? 512.f : 10.f;
            ch.beat += (target_b - ch.beat) * (1.f - std::exp(-ch_dt * k));
        } else {
            ch.beat = 0.f;
        }
    }
    const auto model_depth = [&](bool transparent) {
        return muzzle ? (transparent ? muzzle_mask_alpha.Get() : muzzle_mask.Get())
                      : (transparent ? blend_depth.Get() : nullptr);
    };
    const auto bind_material_effects = [&](const Material& mat, int bone) {
        cb.fade_axis = glm::vec4{0};
        cb.fresnel = glm::vec4{0};
        if (!mat.tracks) return;
        const auto& fx = *mat.tracks;
        if (fx.fresnel_lut) {
            cb.fresnel = fx.fresnel;
            context->PSSetShaderResources(12, 1, &fx.fresnel_lut);
        }
        if (input.reload_seconds < 0 && input.ads <= 0) {
            if (const auto intensity = fx.inspect.sample(input.inspect_seconds)) {
                cb.emissive = {fx.inspect_color * *intensity, cb.emissive.w};
            }
        }
        const bool reload = input.reload_seconds >= 0;
        const auto& fade = reload ? fx.reload : fx.equip;
        if (!fade) return;
        const float age = reload ? input.reload_seconds : input.equip_seconds;
        const auto mask = fade->mask.sample(age);
        if (!mask || *mask >= .999f) return;
        // Camera-relative view position to component X in the imported rig's centimetres.
        auto component = glm::mat3(gun_mount);
        if (bone >= 0) component *= glm::mat3(gw[static_cast<std::size_t>(bone)]);
        const auto axis = glm::transpose(glm::inverse(component))[0];
        cb.fade_axis = {axis, fade->maps[1] ? 2.f : 1.f};
        cb.fade_noise = {fade->noise.x / static_cast<float>(w), fade->noise.y / static_cast<float>(h),
                         fade->noise.z, fade->offset.sample(age).value_or(fade->noise.w)};
        cb.fade_clip = {std::lerp(fade->bounds.x, fade->bounds.y, *mask),
                        fade->bounds.z, fade->bounds.w, fade->row};
        cb.fade_edge = fade->edge;
        cb.fade_emit = fade->emission;
        context->PSSetShaderResources(10, 2, fade->maps.data());
    };
    for (const auto& m : meshes) {
        const bool use_kayo = m.arms && kayo_arms && input.kayo_arms_enabled &&
            input.team_tint >= 0 && !kaw.empty();
        const auto& active_mesh = use_kayo ? kayo_arms->mesh : m;
        const auto& rig = use_kayo ? kayo_arms->rig : (m.arms ? arms : gun);
        const auto& world = use_kayo ? kaw : (m.arms ? aw : gw);
        const auto& origin = m.arms ? mount : gun_mount;
        for (std::size_t i = 0; i < world.size(); ++i) {
            cb.palette[i] = origin * world[i] * rig.inverse[i];
        }
        const UINT stride = sizeof(Vertex);
        const UINT offset = 0;
        context->IASetVertexBuffers(0, 1, active_mesh.vertices.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(active_mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
        for (const auto& group : active_mesh.groups) {
            const auto transparent = group.material.transparent;
            context->OMSetBlendState(transparent
                    ? (group.material.additive ? alpha_additive_blend.Get() : blend.Get())
                    : nullptr,
                nullptr, UINT_MAX);
            context->OMSetDepthStencilState(model_depth(transparent), 1);
            cb.tint = group.material.tint;
            cb.material = group.material.values;
            cb.emissive = group_emission(active_mesh, group);
            cb.glow_mask = group.material.glow_mask;
            cb.kuronami = group.material.kuronami;
            cb.view_time = {input.seconds, 0.f, 0.f, 0.f};
            cb.surface = group.material.surface;
            cb.surface.z = effects ? 1.f : 0.f;
            cb.iridescence = group.material.iridescence;
            cb.albedo = group.material.albedo;
            cb.skin_mode = group.material.skin_mode;
            cb.skin_params = group.material.skin_params;
            cb.skin_params2 = group.material.skin_params2;
            cb.skin_color = group.material.skin_color;
            cb.skin_color2 = group.material.skin_color2;
            if (cb.skin_mode.x > 6.5f && cb.skin_mode.x < 8.5f) {
                const float eq_age = input.equip_seconds >= 0.f ? input.equip_seconds : 1e6f;
                cb.skin_params.x = group.material.midas_scroll_curve.sample(eq_age).value_or(cb.skin_params.x);
                cb.skin_params.y = group.material.midas_opacity_curve.sample(eq_age).value_or(1.f);
            } else if (cb.skin_mode.x > 9.5f && cb.skin_mode.x < 10.5f && champions_2021) {
                cb.skin_params.x = champions_2021->mvp ? 1.f : 0.f;
                const bool inspecting = input.inspect_seconds >= 0.f &&
                    (champions_2021->inspect_duration <= 0.f ||
                     input.inspect_seconds < champions_2021->inspect_duration) &&
                    input.ads <= 0.f && input.reload_seconds < 0.f;
                cb.skin_params.y = inspecting && champions_2021->inspect_duration > 0.f
                    ? std::clamp(std::min(input.inspect_seconds / .25f,
                        (champions_2021->inspect_duration - input.inspect_seconds) / .2f), 0.f, 1.f)
                    : 0.f;
                cb.skin_params.z = champions_2021->beat;
            }
            apply_arm_tint_and_mask(active_mesh, group);
            bind_material_effects(group.material, active_mesh.component_bone);
            context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
            const auto& bound_textures =
                input.valorant_lighting ? group.material.valorant_textures : group.material.textures;
            context->PSSetShaderResources(0, 6, bound_textures.data());
            const auto& bound_skin = input.valorant_lighting
                ? group.material.valorant_skin_textures : group.material.skin_textures;
            context->PSSetShaderResources(8, 2, bound_skin.data());
            context->DrawIndexed(group.count, group.first, 0);
        }
    }
    if (buddy && !input.is_melee && buddy_socket >= 0 &&
        static_cast<std::size_t>(buddy_socket) < gun.parents.size() &&
        static_cast<std::size_t>(buddy_socket) < gw.size() &&
        std::ranges::any_of(meshes, [](const Mesh& mesh) { return !mesh.arms; })) {
        const auto& bd = *buddy;
        const auto count = bd.rig.bind.size();
        const int parent = gun.parents[static_cast<std::size_t>(buddy_socket)];
        if (count > 0 && count <= cb.palette.size() && bd.rig.inverse.size() == count &&
            bd.rig.parents.size() == count && (parent < 0 || static_cast<std::size_t>(parent) < gw.size())) {
            const auto parent_world = parent >= 0 ? gw[static_cast<std::size_t>(parent)] : glm::mat4{1};
            const auto origin = gun_mount * parent_world * buddy_socket_local * bd.offset;
            auto bpose = bd.rig.bind;
            bpose[0].rotation *= glm::angleAxis(std::sin(input.seconds * 1.6f) * .06f, glm::vec3{1, 0, 0});
            if (count > 2) bpose[2].rotation *= glm::angleAxis(input.seconds, glm::vec3{0, 0, 1});
            const auto world = bd.rig.world(bpose);
            for (std::size_t i = 0; i < count; ++i) cb.palette[i] = origin * world[i] * bd.rig.inverse[i];
            const UINT stride = sizeof(Vertex), offset = 0;
            context->IASetVertexBuffers(0, 1, bd.mesh.vertices.GetAddressOf(), &stride, &offset);
            context->IASetIndexBuffer(bd.mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
            context->PSSetShader(ps.Get(), nullptr, 0);
            for (const auto& group : bd.mesh.groups) {
                const bool transparent = group.material.transparent;
                context->OMSetBlendState(transparent ? (group.material.additive ? alpha_additive_blend.Get() : blend.Get()) : nullptr, nullptr, UINT_MAX);
                context->OMSetDepthStencilState(model_depth(transparent), 1);
                cb.tint = group.material.tint;
                cb.material = group.material.values;
                cb.emissive = group.material.emissive;
                cb.glow_mask = {0.f, 0.f, 0.f, 0.f};
                cb.kuronami = {0.f, 0.f, 0.f, 0.f};
                cb.view_time = {input.seconds, 0.f, 0.f, 0.f};
                cb.surface = group.material.surface;
                cb.surface.z = group.material.tracks ? 0.f : 1.f;
                cb.iridescence = {0.f, 0.f, 0.f, 0.f};
                cb.albedo = group.material.albedo;
                cb.arm_tint = {0.f, 0.f, 0.f, 0.f};
                cb.arm_mask_info = {0.f, 0.f, 0.f, 0.f};
                cb.skin_mode = {0.f, 0.f, 0.f, 0.f};
                cb.skin_params = group.material.skin_params;
                cb.skin_params2 = group.material.skin_params2;
                cb.skin_color = group.material.skin_color;
                cb.skin_color2 = group.material.skin_color2;
                bind_material_effects(group.material, buddy_socket);
                context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
                const auto& textures = input.valorant_lighting ? group.material.valorant_textures : group.material.textures;
                context->PSSetShaderResources(0, 6, textures.data());
                ID3D11ShaderResourceView* no_skin[2]{};
                context->PSSetShaderResources(8, 2, no_skin);
                context->DrawIndexed(group.count, group.first, 0);
            }
        }
    }
    // Collection sights: the device hangs off the gun's Reflex socket and folds with ADS.
    // port: app/site/next/js/DXHU7cEs.js:35,182 and device-runtime.mjs:4 @91eb5be
    if (sight && pose.sight_visible && !pose.sw.empty() &&
        sight->socket >= 0 && static_cast<std::size_t>(sight->socket) < gw.size()) {
        const glm::mat4 device_mount = gun_mount *
            gw[static_cast<std::size_t>(sight->socket)] *
            glm::translate(glm::mat4{1}, {0.f, 0.f, sight->route.mount_z});
        const glm::mat4& device_world = device_mount;
        if (std::getenv("AIMVAL_SIGHT_DIAG") && *std::getenv("AIMVAL_SIGHT_DIAG")) {
            glm::vec3 ndc_min{std::numeric_limits<float>::max()};
            glm::vec3 ndc_max{std::numeric_limits<float>::lowest()};
            float min_w = std::numeric_limits<float>::max();
            for (int corner = 0; corner < 8; ++corner) {
                const glm::vec3 local{(corner & 1) ? sight->bind_max.x : sight->bind_min.x,
                                      (corner & 2) ? sight->bind_max.y : sight->bind_min.y,
                                      (corner & 4) ? sight->bind_max.z : sight->bind_min.z};
                const auto clip = cb.projection * device_world * glm::vec4{local, 1.f};
                min_w = std::min(min_w, clip.w);
                const auto ndc = glm::vec3{clip} / (clip.w == 0.f ? 1.f : clip.w);
                ndc_min = glm::min(ndc_min, ndc);
                ndc_max = glm::max(ndc_max, ndc);
            }
            std::ostringstream diag;
            diag << "draw device=" << sight_device_name(sight->route.device)
                 << " open=" << pose.sight_open << " mount_z=" << sight->route.mount_z
                 << " socket_world=" << (gun_mount * gw[static_cast<std::size_t>(sight->socket)])[3].x
                 << ',' << (gun_mount * gw[static_cast<std::size_t>(sight->socket)])[3].y
                 << ',' << (gun_mount * gw[static_cast<std::size_t>(sight->socket)])[3].z
                 << " root_world=" << device_mount[3].x << ',' << device_mount[3].y << ','
                 << device_mount[3].z << " ndc_min=" << ndc_min.x << ',' << ndc_min.y << ','
                 << ndc_min.z << " ndc_max=" << ndc_max.x << ',' << ndc_max.y << ','
                 << ndc_max.z << " min_w=" << min_w;
            for (const char* bone_name : {"Reflex", "Muzzle"}) {
                if (const auto bone = gun.index(bone_name); bone >= 0 &&
                    static_cast<std::size_t>(bone) < gw.size()) {
                    const auto clip = cb.projection * gun_mount *
                        gw[static_cast<std::size_t>(bone)][3];
                    if (std::abs(clip.w) > 1e-6f) {
                        diag << ' ' << bone_name << "_ndc=" << clip.x / clip.w << ','
                             << clip.y / clip.w;
                    }
                }
            }
            if (!pose.sw.empty()) {
                const auto lens = sight->rig.index("Lens");
                diag << " seconds=" << input.seconds << " bind0=" << pose.sw[0][3].x << ','
                     << pose.sw[0][3].y << ',' << pose.sw[0][3].z;
                if (lens >= 0) {
                    diag << " lens=" << pose.sw[static_cast<std::size_t>(lens)][3].x << ','
                         << pose.sw[static_cast<std::size_t>(lens)][3].y << ','
                         << pose.sw[static_cast<std::size_t>(lens)][3].z;
                    const auto clip = cb.projection * device_world *
                        pose.sw[static_cast<std::size_t>(lens)][3];
                    if (std::abs(clip.w) > 1e-6f) {
                        diag << " lens_ndc=" << clip.x / clip.w << ',' << clip.y / clip.w
                             << ',' << clip.z / clip.w;
                    }
                }
                if (const auto target = sight->rig.index("ScopeTarget"); target >= 0) {
                    const auto clip = cb.projection * device_world *
                        pose.sw[static_cast<std::size_t>(target)][3];
                    if (std::abs(clip.w) > 1e-6f) {
                        diag << " target_ndc=" << clip.x / clip.w << ',' << clip.y / clip.w;
                    }
                }
                const auto wing = device_world * pose.sw[2] * sight->rig.inverse[2];
                diag << " wing_x=" << wing[0][0] << ',' << wing[0][1] << ',' << wing[0][2];
                const auto glow_clip = cb.projection * device_world *
                    glm::vec4{sight->glow_center, 1.f};
                if (std::abs(glow_clip.w) > 1e-6f) {
                    diag << " glow_ndc=" << glow_clip.x / glow_clip.w << ','
                         << glow_clip.y / glow_clip.w << ',' << glow_clip.z / glow_clip.w;
                }
            }
            sight_diag(diag.str());
        }
        const auto palette_count = std::min(pose.sw.size(), cb.palette.size());
        for (std::size_t i = 0; i < palette_count; ++i) {
            cb.palette[i] = device_world * pose.sw[i] * sight->rig.inverse[i];
        }
        const auto bind_sight = [&](const Mesh& mesh) {
            const UINT stride = sizeof(Vertex);
            const UINT offset = 0;
            context->IASetVertexBuffers(0, 1, mesh.vertices.GetAddressOf(), &stride, &offset);
            context->IASetIndexBuffer(mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
        };
        const auto draw_group = [&](const Group& group, bool emissive_pass,
                                    ID3D11PixelShader* shader = nullptr,
                                    ID3D11BlendState* state = nullptr,
                                    float time_override = -1.f) {
            if (emissive_pass) {
                context->PSSetShader(shader ? shader : emissive_ps.Get(), nullptr, 0);
                context->OMSetBlendState(state ? state : blend.Get(), nullptr, UINT_MAX);
                context->OMSetDepthStencilState(blend_depth.Get(), 0);
                cb.emissive = {group.material.emissive.x, group.material.emissive.y,
                               group.material.emissive.z,
                               shader ? group.material.emissive.w : 0.f};
            } else {
                context->PSSetShader(ps.Get(), nullptr, 0);
                context->OMSetBlendState(group.material.transparent ? blend.Get() : nullptr,
                                         nullptr, UINT_MAX);
                context->OMSetDepthStencilState(model_depth(group.material.transparent), 1);
                cb.emissive = group.material.emissive;
            }
            cb.tint = group.material.tint;
            cb.material = group.material.values;
            cb.glow_mask = {0.f, 0.f, 0.f, 0.f};
            cb.kuronami = {0.f, 0.f, 0.f, 0.f};
            cb.view_time = {time_override >= 0.f ? time_override : input.seconds, 0.f, 0.f, 0.f};
            cb.surface = group.material.surface;
            cb.surface.z = group.material.tracks ? 0.f : 1.f;
            cb.iridescence = {0.f, 0.f, 0.f, 0.f};
            cb.arm_tint = {0.f, 0.f, 0.f, 0.f};
            cb.arm_mask_info = {0.f, 0.f, 0.f, 0.f};
            cb.skin_mode = {0.f, 0.f, 0.f, 0.f};
            bind_material_effects(group.material, sight->socket);
            context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
            const auto& bound_textures = input.valorant_lighting
                ? group.material.valorant_textures : group.material.textures;
            context->PSSetShaderResources(0, 6, bound_textures.data());
            context->DrawIndexed(group.count, group.first, 0);
        };
        if (!sight->body.groups.empty()) {
            bind_sight(sight->body);
            for (const auto& group : sight->body.groups) {
                draw_group(group, false);
            }
        }
        if (!sight->glow.groups.empty()) {
            bind_sight(sight->glow);
            for (const auto& group : sight->glow.groups) {
                draw_group(group, true);
            }
        }
        if (!sight->reticle.groups.empty() && pose.sight_open) {
            bind_sight(sight->reticle);
            // The emissive pass writes alpha 0, so the default alpha blend would draw nothing;
            // the shared red dot holo mask is additive like its upstream projector.
            const bool holo = av::sight::lens_holo_reticle(sight->route.device);
            // The mask is authored in Lens bone space, so skin it without the inverse bind.
            const auto lens = static_cast<std::size_t>(sight->rig.index("Lens"));
            const auto saved = holo && lens < cb.palette.size()
                ? std::optional<glm::mat4>{cb.palette[lens]} : std::nullopt;
            if (saved) {
                // Slide the mask along the Lens plane to where the eye ray through ScopeTarget
                // crosses it, so the ring stays centred on the aim line.
                const auto lens_world = device_world * pose.sw[lens];
                glm::vec2 slide{0.f};
                if (const auto target = sight->rig.index("ScopeTarget"); target >= 0) {
                    const auto eye = glm::vec3(glm::inverse(lens_world) * glm::vec4{0, 0, 0, 1});
                    const auto aim = glm::vec3(glm::inverse(pose.sw[lens]) *
                        pose.sw[static_cast<std::size_t>(target)][3]);
                    if (std::abs(aim.z - eye.z) > 1e-4f) {
                        const float along = -eye.z / (aim.z - eye.z);
                        slide = glm::vec2(eye) + along * (glm::vec2(aim) - glm::vec2(eye));
                    }
                }
                cb.palette[lens] = lens_world * glm::translate(glm::mat4{1}, {slide, 0.f});
            }
            for (const auto& group : sight->reticle.groups) {
                draw_group(group, true, nullptr, holo ? additive_blend.Get() : nullptr);
            }
            if (saved) {
                cb.palette[lens] = *saved;
            }
        }
        // The ring fades in over .12 s, .15 s after the sight starts to open.
        const float ring_fade = pose.sight_open
            ? std::clamp((input.seconds - sight_open.open_at - .15f) / .12f, 0.f, 1.f) : 0.f;
        if (!sight->ring.groups.empty() && ring_fade > 0.f) {
            bind_sight(sight->ring);
            for (const auto& group : sight->ring.groups) {
                auto faded = group;
                faded.material.emissive.w = ring_fade;
                draw_group(faded, true, ring_ps.Get());
            }
        }
        // Gaia crystal reticle and wing projectors fade in over .25 s after the aim opens,
        // and Primordium's fiery Lens reticle fades in over .08 s after its emitter delay.
        if (!sight->effects.empty() && pose.sight_open) {
            const float elapsed = sight_open.open_at >= 0.f
                ? std::max(0.f, input.seconds - sight_open.open_at) : 0.f;
            const float gaia = av::sight::gaia_fade(sight_open.open_at, input.seconds);
            for (const auto& effect : sight->effects) {
                const auto bone = static_cast<std::size_t>(effect.bone);
                if (bone >= pose.sw.size() || bone >= cb.palette.size()) {
                    continue;
                }
                float fade = gaia;
                if (effect.primordium) {
                    const float local = elapsed - effect.delay;
                    const bool ended = effect.loops == 1 && effect.lifetime > 0.f &&
                        local >= effect.lifetime;
                    fade = !ended ? std::clamp(local / .08f, 0.f, 1.f) : 0.f;
                }
                if (fade <= 0.f) {
                    continue;
                }
                const auto saved = cb.palette[bone];
                cb.palette[bone] = device_world * pose.sw[bone];
                bind_sight(effect.mesh);
                for (const auto& group : effect.mesh.groups) {
                    auto faded = group;
                    faded.material.emissive.w = fade;
                    if (effect.primordium) {
                        draw_group(faded, true, primordium_sight_ps.Get(), blend.Get(), elapsed);
                    } else {
                        draw_group(faded, true,
                                   effect.projector ? gaia_projector_ps.Get() : gaia_sight_ps.Get(),
                                   effect.projector ? additive_blend.Get() : premultiplied_blend.Get());
                    }
                }
                cb.palette[bone] = saved;
            }
        }
        context->PSSetShader(ps.Get(), nullptr, 0);
    }
    if (naru_fx) {
        const bool use_kayo_arms = kayo_arms && input.kayo_arms_enabled &&
            input.team_tint >= 0 && !kaw.empty();
        const auto& arms_rig_ref = use_kayo_arms ? kayo_arms->rig : arms;
        const auto& arms_world_ref = use_kayo_arms ? kaw : aw;
        const NaruKamiFrame fx_frame{
            cb.projection,
            mount,
            gun_mount,
            gun.names,
            gw,
            arms_rig_ref.names,
            arms_world_ref,
            input.seconds,
            input.equip_seconds,
            input.inspect_seconds,
            input.fire_seconds,
            input.fire_tick,
            pose.visual_kunai,
            input.melee_kunai,
            input.melee_transform,
            input.melee_from_kunai,
            true,
        };
        naru_fx->draw(context, target, fx_frame);
    }
    if (skin_fx) {
        av::vm::SkinFxFrame sf;
        sf.seconds = input.seconds;
        sf.ads = pose.ads;
        sf.fire_seconds = input.fire_seconds;
        sf.reload_seconds = input.reload_seconds;
        sf.equip_seconds = input.equip_seconds;
        sf.inspect_seconds = input.inspect_seconds;
        sf.is_inspecting = (pose.inspect_seconds >= 0.f);
        sf.is_reloading = (input.reload_seconds >= 0.f);
        sf.melee_heavy = input.melee_heavy;
        sf.melee_combo = input.melee_combo;
        skin_fx->draw(context, cb.projection, gun_mount, gw, aw, sf);
        if (effects) {
            // The HDR mesh pass below uses the model layout and constants again.
            context->RSSetState(raster.Get());
            context->IASetInputLayout(layout.Get());
            context->VSSetShader(vs.Get(), nullptr, 0);
            context->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
            context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
            context->PSSetSamplers(0, 3, samplers.data());
        }
    }
    if (effects) {
        effects->begin_hdr(context, target, depth.Get());
        context->PSSetShader(emissive_ps.Get(), nullptr, 0);
        context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        context->OMSetDepthStencilState(blend_depth.Get(), 0);
        for (const auto& m : meshes) {
            const bool use_kayo = m.arms && kayo_arms && input.kayo_arms_enabled &&
                input.team_tint >= 0 && !kaw.empty();
            const auto& active_mesh = use_kayo ? kayo_arms->mesh : m;
            const auto emits = [](const Group& g) {
                return !g.material.transparent &&
                    (g.material.tracks || g.material.emissive.x > 0 || g.material.emissive.y > 0 ||
                     g.material.emissive.z > 0);
            };
            if (!std::ranges::any_of(active_mesh.groups, emits)) {
                continue;
            }
            const auto& rig = use_kayo ? kayo_arms->rig : (m.arms ? arms : gun);
            const auto& world = use_kayo ? kaw : (m.arms ? aw : gw);
            const auto& origin = m.arms ? mount : gun_mount;
            for (std::size_t i = 0; i < world.size(); ++i) {
                cb.palette[i] = origin * world[i] * rig.inverse[i];
            }
            const UINT stride = sizeof(Vertex);
            const UINT offset = 0;
            context->IASetVertexBuffers(0, 1, active_mesh.vertices.GetAddressOf(), &stride, &offset);
            context->IASetIndexBuffer(active_mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
            for (const auto& group : active_mesh.groups) {
                if (!emits(group)) {
                    continue;
                }
                cb.tint = group.material.tint;
                cb.material = group.material.values;
                cb.emissive = group_emission(active_mesh, group);
                cb.glow_mask = group.material.glow_mask;
                cb.kuronami = group.material.kuronami;
                cb.view_time = {input.seconds, 0.f, 0.f, 0.f};
                cb.surface = group.material.surface;
                cb.iridescence = group.material.iridescence;
                apply_arm_tint_and_mask(active_mesh, group);
                bind_material_effects(group.material, active_mesh.component_bone);
                context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
                const auto& bound_textures =
                    input.valorant_lighting ? group.material.valorant_textures : group.material.textures;
                context->PSSetShaderResources(0, 6, bound_textures.data());
                context->DrawIndexed(group.count, group.first, 0);
            }
        }
        const std::vector<glm::mat4> gun_bones(gw.begin(), gw.end());
        const bool use_kayo_arms = kayo_arms && input.kayo_arms_enabled &&
            input.team_tint >= 0 && !kaw.empty();
        const auto& arms_rig_ref = use_kayo_arms ? kayo_arms->rig : arms;
        const auto& arms_world_ref = use_kayo_arms ? kaw : aw;
        const std::vector<glm::mat4> arms_bones(arms_world_ref.begin(), arms_world_ref.end());
        std::optional<glm::vec3> muzzle_override;
        if (muzzle_spec_) {
            muzzle_override = vfx::blend_muzzle_point(*muzzle_spec_, ads, input.left_handed);
        }
        const float muzzle_ads_scale = glm::mix(1.f, 0.35f, ads);
        const vfx::Frame effect_frame{cb.projection, gun_mount, gun.names, gun_bones,
                                      input.seconds, input.fire_seconds, input.equip_seconds,
                                      input.reload_seconds, pose.inspect_seconds, ads,
                                      mount, arms_rig_ref.names, arms_bones,
                                      input.fire_heavy || input.melee_heavy,
                                      muzzle_override, muzzle_ads_scale, input.melee_combo};
        // Dev aid: AIMVAL_VFX_DIAG=<path> prints the animated Muzzle frame next to every effect's
        // resolved center and long axis at the captured fire time, so a muzzle offset can be measured
        // instead of guessed.
        if (const auto* path = std::getenv("AIMVAL_VFX_DIAG"); path && *path) {
            static bool written = false;
            if (!written) {
                written = true;
                write_placement_diag(path, gun, gw, gun_mount, cb.projection, w, h,
                                     effects->placements(effect_frame));
            }
        }
        effects->draw(context, effect_frame);
    }
    if (muzzle) {
        muzzle->draw(context, target, depth.Get(), w, h, input,
                     gun_mount * gw[static_cast<std::size_t>(muzzle_bone_)], muzzle_local_offset_);
    }
    ID3D11ShaderResourceView* null_shadow = nullptr;
    context->PSSetShaderResources(6, 1, &null_shadow);
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->OMSetDepthStencilState(nullptr, 0);
}

Viewmodel::Viewmodel(ID3D11Device* device, const std::filesystem::path& pack,
                     const std::filesystem::path& root, std::string_view id)
    : impl_(std::make_unique<Impl>(device, pack, root, id))
{
}

Viewmodel::~Viewmodel() = default;

void Viewmodel::prepare(const ViewmodelInput& input)
{
    impl_->prepare(input);
}

std::optional<std::array<float, 3>> Viewmodel::muzzle_view_position() const
{
    return impl_->muzzle_view_pos_;
}

std::optional<std::array<float, 3>> Viewmodel::gun_bone_view_position(
    std::string_view bone) const
{
    const int index = impl_->gun.index(bone);
    if (index < 0 || static_cast<std::size_t>(index) >= impl_->gun_bone_view_positions_.size()) {
        return std::nullopt;
    }
    return impl_->gun_bone_view_positions_[static_cast<std::size_t>(index)];
}

bool Viewmodel::has_inspect() const
{
    return impl_->clips.contains("armsInspect");
}

std::optional<Viewmodel::SightInfo> Viewmodel::sight_info() const
{
    if (!impl_->sight) {
        return std::nullopt;
    }
    SightInfo info;
    info.device = sight_device_name(impl_->sight->route.device);
    info.socket = impl_->sight->socket_name;
    info.vertices = impl_->sight->vertices;
    info.open = impl_->sight_open.open;
    info.visible = impl_->sight->route.mesh_visible;
    info.reticle = !impl_->sight->reticle.groups.empty() || !impl_->sight->effects.empty();
    return info;
}

const NaruKamiSnapshot* Viewmodel::naru_fx_snapshot() const
{
    return impl_->naru_fx ? &impl_->naru_fx->last_snapshot() : nullptr;
}

void Viewmodel::prepare(ID3D11RenderTargetView* target, unsigned width, unsigned height)
{
    impl_->resize(width, height, target_samples(target));
    if (impl_->effects) impl_->effects->prepare(target);
}

void Viewmodel::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                     unsigned width, unsigned height, const ViewmodelInput& input)
{
    if (width && height) {
        impl_->draw(context, target, width, height, input);
    }
}

}
