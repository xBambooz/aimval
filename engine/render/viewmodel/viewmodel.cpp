#include "viewmodel.hpp"
#include "accessory_tail.hpp"
#include "accessory_body.hpp"
#include "vfx/descriptor.hpp"
#include "av/core/buddies.hpp"
#include "av/core/gun_buddy.hpp"
#include "pendulum.hpp"
#include "viewmodel_palette_state.hpp"
#include "legacy_player_arms.hpp"
#include "ability_montage.hpp"
#include "agents/kayo_tints.hpp"
#include "av/render/scene_target.hpp"
#include "fpgraph.hpp"
#include "muzzle.hpp"
#include "procedural.hpp"
#include "rig.hpp"
#include "skin_fx.hpp"
#include "zoom_anim.hpp"
#include "vfx/system.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/skin_family.hpp"
#include "av/core/tour_de_force_presentation.hpp"
#include "av/core/sight.hpp"
#include "av/render/d3d11_renderer.hpp"


#include "../shader_bytecode.hpp"
#include "../texture_upload_cache.hpp"
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <cmath>
#include <cstdlib>
#include <random>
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
#include <engine/render/viewmodel/viewmodel_material_tracks.inc>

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
    glm::vec2 uv1{0};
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
    std::string name;
    std::array<ID3D11ShaderResourceView*, 6> textures{};
    std::array<ID3D11ShaderResourceView*, 6> valorant_textures{};
    std::array<ID3D11ShaderResourceView*, 2> skin_textures{};
    std::array<ID3D11ShaderResourceView*, 2> valorant_skin_textures{};
    std::array<ID3D11ShaderResourceView*, 2> material_ao{};
    ID3D11ShaderResourceView* arm_mask{nullptr};
    ID3D11ShaderResourceView* valorant_arm_mask{nullptr};
    glm::vec4 arm_mask_info{0};
    glm::vec4 tint{1};
    glm::vec4 values{1, 1, .85f, 0};
    glm::vec4 emissive{0};
    glm::vec2 emission_pulse{1, 0}; // strongest gain and cycles per second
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
    bool cull_back_faces{};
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
    bool packed_spare_magazine{};
};

struct LocalLightConstants {
    glm::vec4 position_radius{0};
    glm::vec4 color{0};
    glm::vec4 direction_outer{0, 0, 0, -1};
    glm::vec4 inner{1, 0, 0, 0};
};

using Palette = std::array<glm::mat4, 256>;
static_assert(sizeof(Palette) == 16384);

struct Constants {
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
    std::array<std::array<float, 4>, 9> volume_sh{};
    glm::vec4 mn_state{0};
    glm::vec4 mn_action{0};
    glm::vec4 mn_times{0};
    glm::vec4 mn_event{0};
    glm::vec4 mn_shots{0};
};

static_assert(offsetof(Constants, skin_mode) == 64 + 41 * 16);
static_assert(sizeof(Constants) == 64 + 68 * 16);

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
    std::shared_ptr<const ViewTexture> shared_upload;

    ID3D11ShaderResourceView* enhanced() const
    {
        return mipped ? mipped.Get() : legacy.Get();
    }
};

ViewTexture upload_texture(ID3D11Device* device, const assets::Texture& texture,
                           bool color, bool flip)
{
    using Format = assets::TextureFormat;
    const bool bc7 = texture.format == Format::bc7;
    if ((!bc7 && texture.format != Format::rgba8) || texture.mips.empty()) {
        throw std::runtime_error("Expected RGBA8 or BC7 viewmodel texture");
    }
    const auto bc7_format = color ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    UINT support = 0;
    const bool decode = bc7 && (flip || FAILED(device->CheckFormatSupport(bc7_format, &support)) ||
                               !(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE));
    const bool build_mips = !bc7 && texture.mips.size() == 1 &&
        (texture.mips.front().width > 1 || texture.mips.front().height > 1);
    assets::Texture chain;
    if (decode) {
        chain = assets::decode_bc7(texture);
    } else if (flip || build_mips) {
        chain = texture;
    }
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
    if (build_mips) {
        chain.srgb = color;
        assets::complete_rgba8_mips(chain);
    }
    const bool native_bc7 = bc7 && !decode;
    const auto& mips = decode || flip || build_mips ? chain.mips : texture.mips;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = mips.front().width;
    desc.Height = mips.front().height;
    desc.MipLevels = static_cast<UINT>(mips.size());
    desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = native_bc7 ? bc7_format :
        (color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    data.reserve(mips.size());
    for (const auto& mip : mips) {
        const UINT pitch = native_bc7 ? assets::bc7_row_pitch(mip) : mip.width * 4;
        data.push_back({mip.bytes.data(), pitch, 0});
    }
    ComPtr<ID3D11Texture2D> gpu;
    require(device->CreateTexture2D(&desc, data.data(), &gpu), "Upload viewmodel texture");
    ViewTexture result;
    require(device->CreateShaderResourceView(gpu.Get(), nullptr, &result.mipped),
            "View viewmodel texture");
    if (build_mips || (bc7 && mips.size() > 1)) {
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

ViewTexture upload(ID3D11Device* device, const assets::Texture& texture,
                   bool color, bool flip)
{
    auto shared = reuse_texture_upload<ViewTexture>(device, texture, color, flip,
        [&] { return upload_texture(device, texture, color, flip); });
    return {shared->legacy, shared->mipped, std::move(shared)};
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

bool is_descendant_bone(const Rig& rig, int bone, int ancestor)
{
    if (bone < 0 || ancestor < 0) {
        return false;
    }
    for (int cur = bone; cur >= 0; cur = rig.parents[static_cast<std::size_t>(cur)]) {
        if (cur == ancestor) {
            return true;
        }
    }
    return false;
}


std::string graph_stem(std::string_view id)
{
    if (id.ends_with("-bandit") || id.find("-bandit-") != std::string_view::npos) {
        return "bandit";
    }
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
    std::vector<glm::vec2> uv1;
    if (manifest.at("offsets").contains(name + ".uv1")) {
        auto uv1_data = section(manifest, payload, name + ".uv1");
        uv1 = take<glm::vec2>(uv1_data, count);
    }
    std::vector<Vertex> vertices;
    vertices.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& vertex = vertices.emplace_back(positions[i], normals[i], uv[i],
                                             joints[i], weights[i]);
        if (!tangents.empty()) {
            vertex.tangent = tangents[i];
        }
        if (!uv1.empty()) vertex.uv1 = uv1[i];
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
    const auto key = (has_name ? name : std::string(1, '\0') +
        std::string(reinterpret_cast<const char*>(fallback.data()), fallback.size())) +
        (color ? ":color" : ":linear");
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

#include <engine/render/viewmodel/viewmodel_material.inc>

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
    bool tritium_mark{};
    bool generic_reticle{};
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
        bool red_dot{};
        // Skin hologram layers grow from a scale and fade in over their first life, about their own frame.
        glm::vec3 grow_from{1.f};
        float grow_rate{};
        float fade_rate{};
        glm::mat4 frame{1.f};
    };
    std::vector<Effect> effects;
};

ViewTexture sight_view(ID3D11Device* gpu, const assets::Pack* source, const std::string& name,
                       bool color, std::array<std::uint8_t, 4> fallback = {255, 255, 255, 255})
{
    if (name.empty()) {
        assets::Texture solid;
        solid.format = assets::TextureFormat::rgba8;
        solid.srgb = color;
        solid.mips.push_back({1, 1, {fallback[0], fallback[1], fallback[2], fallback[3]}});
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

Mesh sight_reticle(ID3D11Device* gpu, float width, float height, float offset_y, int lens,
                   const Material& material)
{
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

// The generic Lens mask leaves the aiming point to the HUD crosshair.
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
    const auto variant_material = variant.value(std::string{sight.route.variant}, json::object());
    const bool has_reticle_color = variant_material.contains("reticleColor");
    if (has_reticle_color) {
        const auto c = variant_material.at("reticleColor").get<std::array<float, 3>>();
        sight.reticle_color = {c[0], c[1], c[2]};
    }
    // Materials. The shared red dot embeds its body map in the device binary; skin rigs carry
    // per variant maps beside the manifest.
    sight.views.reserve(12);
    const auto white = sight_view(gpu, sight_pack, {}, false);
    const auto flat_normal = sight_view(gpu, sight_pack, {}, false, {128, 128, 255, 255});
    sight.views.push_back(white);
    sight.views.push_back(flat_normal);
    auto color_view = white;
    auto normal_view = flat_normal;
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
    body.surface = {1.f, .45f, 0.f, 0.f};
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
    if (!sight.route.thorns_texture.empty()) {
        const auto thorns_color = sight_view(gpu, sight_pack, sight.route.thorns_texture, true);
        const auto thorns_normal = sight_view(gpu, sight_pack, sight.route.thorns_normal_texture, false, {128, 128, 255, 255});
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
    if (variant_material.contains("lensColor")) {
        const auto c = variant_material.at("lensColor").get<std::array<float, 3>>();
        glass.tint = {c[0], c[1], c[2], glass.tint.w};
    }
    Material glow;
    glow.surface = {1.f, .45f, 0.f, 0.f};
    glow.emissive = {sight.tritium.x, sight.tritium.y, sight.tritium.z, 0.f};
    bind_views(glow, white, flat_normal, white, emissive_view);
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
        } else if (role == "glass" || role == "lens") {
            body_groups.push_back({entry.first, entry.count, glass});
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
        ViewTexture reticle = sight_view(gpu, sight_pack, sight.route.reticle_texture, false);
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
            const auto& plane = data.at("reticle");
            auto width = plane.at("width").get<float>();
            auto height = plane.at("height").get<float>();
            sight.reticle = sight_reticle(gpu, width, height, plane.value("offsetY", 0.f),
                                          lens, material);
        }
    }
    if (const auto lens = sight.rig.index("Lens");
        av::sight::lens_holo_reticle(sight.route.device) && sight.reticle.groups.empty() &&
        sight.effects.empty() && lens >= 0) {
        sight.views.push_back(upload(gpu, red_dot_reticle_mask(), false, false));
        Material material = glow;
        const auto color = has_reticle_color ? sight.reticle_color : glm::vec3{1.f, .13f, .08f};
        material.emissive = {color.x, color.y, color.z, 0.f};
        const std::array<const ViewTexture*, 6> bound{
            &sight.views.back(), &white, &white, &sight.views.back(), &white, &white};
        for (std::size_t slot = 0; slot < bound.size(); ++slot) {
            material.textures[slot] = bound[slot]->legacy.Get();
            material.valorant_textures[slot] = bound[slot]->enhanced();
        }
        constexpr float diameter = 4.f;
        sight.reticle = sight_reticle(gpu, diameter, diameter, 0.f, lens, material);
        sight.generic_reticle = true;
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
        sight.ring = sight_reticle(gpu, 4.55f, 4.55f, 0.f, lens, material);
    }
    if (!sight.route.projector_texture.empty() && data.contains("effects") &&
        data.at("effects").contains("attach") && variant.contains(sight.route.variant)) {
        // port: app/site/aim-ads/reflex/gaia-runtime.mjs createSkinReflex @e2f5531
        const auto& effects = data.at("effects");
        const auto& entry = variant.at(sight.route.variant);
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
            const auto color = entry.at(projector ? "projectorColor" : "color")
                .get<std::array<float, 3>>();
            Material material;
            material.surface = {1.f, 0.f, 0.f, 0.f};
            material.emissive = {color[0], color[1], color[2], 0.f};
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

namespace {
struct ArmAccessoryPlane {
    std::size_t bone;
    glm::vec3 point, normal;
};

struct ArmAccessoryBody {
    AccessoryBody spec;
    glm::mat4 joint{1};
    std::optional<std::size_t> driver;
};

struct ArmAccessory {
    std::size_t bone;
    AccessoryTailSpec physics;
    std::optional<ArmAccessoryBody> body;
    glm::vec3 forward{0}, planar{0};
    glm::vec2 world_damping;
    std::vector<ArmAccessoryPlane> contacts;
    std::vector<std::size_t> children;
};

ArmAccessoryBody read_arm_accessory_body(const json& data, const Rig& rig)
{
    const auto vec = [](const json& j) {
        const auto v = j.get<std::array<float, 3>>();
        return glm::vec3{v[0], v[1], v[2]};
    };
    const glm::vec3 mirror{1, -1, 1};
    ArmAccessoryBody body;
    auto& spec = body.spec;
    const auto xyz_min = vec(data.at("linearMin")) * mirror;
    const auto xyz_max = vec(data.at("linearMax")) * mirror;
    spec.linear_min = glm::min(xyz_min, xyz_max);
    spec.linear_max = glm::max(xyz_min, xyz_max);
    const auto angles_min = glm::radians(vec(data.at("angularMin"))) * -mirror;
    const auto angles_max = glm::radians(vec(data.at("angularMax"))) * -mirror;
    spec.angular_min = glm::min(angles_min, angles_max);
    spec.angular_max = glm::max(angles_min, angles_max);
    spec.angular_damping = data.value("angularDamping", accessory_buddy_damping);
    spec.linear_damping = data.value("linearDamping", accessory_buddy_damping);
    spec.linear_spring = data.value("linearSpring", 0.f);
    spec.angular_spring = data.value("angularSpring", 0.f);
    spec.gravity_scale = data.value("gravityScale", 1.f);
    spec.cone = data.value("cone", false);
    if (const auto target = data.find("angularTarget"); target != data.end()) {
        const auto direction = vec(*target) * mirror;
        if (glm::dot(direction, direction) > 0) {
            const glm::vec3 axis{-1, 0, 0};
            spec.angular_target = accessory_angular_displacement(
                accessory_rotation(axis, glm::normalize(direction)));
        }
    }
    glm::mat3 inertia{0};
    if (const auto capsule = data.find("capsule"); capsule != data.end()) {
        const auto radius = capsule->at("radius").get<float>();
        const auto length = capsule->at("length").get<float>();
        if (!(radius > 0) || !(length >= 0)) throw std::runtime_error("Invalid accessory capsule");
        const float radius2 = radius * radius;
        const float spheres = (4.f * radius / 3.f) / (length + 4.f * radius / 3.f);
        const float axial = glm::mix(radius2 / 2.f, 2.f * radius2 / 5.f, spheres);
        const float across = glm::mix(radius2 / 4.f + length * length / 12.f,
            2.f * radius2 / 5.f + length * length / 4.f + 3.f * length * radius / 8.f, spheres);
        const auto rotator = vec(capsule->at("rotation"));
        const auto axis = mirror * (vfx::unreal_rotator(rotator.x, rotator.y, rotator.z) * glm::vec3{0, 0, 1});
        inertia = glm::mat3{across} + (axial - across) * glm::outerProduct(axis, axis);
        spec.center = vec(capsule->at("center")) * mirror;
        const auto& joint = data.at("parentJoint");
        const int parent = rig.index(joint.at("bone").get<std::string>());
        if (parent < 0) throw std::runtime_error("Missing accessory constraint parent");
        body.driver = static_cast<std::size_t>(parent);
        const auto x = glm::normalize(vec(joint.at("primary")) * mirror);
        const auto z = glm::normalize(glm::cross(x, vec(joint.at("secondary")) * mirror));
        body.joint = glm::mat4{glm::mat3{x, glm::cross(z, x), z}};
        body.joint[3] = glm::vec4(vec(joint.at("point")) * mirror, 1);
    } else {
        const auto extents = vec(data.at("extents"));
        if (glm::any(glm::lessThanEqual(extents, glm::vec3{0})))
            throw std::runtime_error("Invalid accessory box");
        // A uniform box's principal moments per unit mass use the two transverse dimensions.
        for (int axis = 0; axis < 3; ++axis) {
            const auto a = extents[(axis + 1) % 3];
            const auto b = extents[(axis + 2) % 3];
            inertia[axis][axis] = (a * a + b * b) / 12.f;
        }
        const auto pivot = vec(data.at("jointOffset")) * mirror;
        body.joint[3] = glm::vec4(pivot, 1);
        spec.center = -pivot;
    }
    const auto center = spec.center;
    spec.inverse_inertia = glm::inverse(inertia +
        glm::mat3{glm::dot(center, center)} - glm::outerProduct(center, center));
    return body;
}

std::vector<ArmAccessory> load_arm_accessories(const std::filesystem::path& root,
    std::string_view pack, const Rig& rig)
{
    const auto path = root / "data/render/arm-accessories.json";
    if (!std::filesystem::is_regular_file(path)) return {};
    const auto data = read_json(path);
    const auto config = data.find(pack);
    if (config == data.end()) return {};

    const auto vec3 = [](const json& value) {
        const auto xyz = value.get<std::array<float, 3>>();
        return glm::vec3{xyz[0], xyz[1], xyz[2]};
    };
    const auto bone_index = [&](const json& value) {
        const auto index = rig.index(value.get<std::string>());
        if (index < 0) throw std::runtime_error("Accessory references a missing arm bone");
        return static_cast<std::size_t>(index);
    };
    std::vector<ArmAccessory> accessories;
    for (const auto& item : *config) {
        auto& accessory = accessories.emplace_back();
        accessory.bone = bone_index(item.at("bone"));
        if (item.contains("body")) {
            accessory.body = read_arm_accessory_body(item.at("body"), rig);
        } else {
            const auto damping = item.at("worldDamping").get<std::array<float, 2>>();
            accessory.physics = {item.at("length").get<float>(), item.at("damping").get<float>(),
                item.at("stiffness").get<float>(), glm::radians(item.at("angle").get<float>()),
                item.at("radius").get<float>(), 1. / item.at("hz").get<double>(),
                vec3(item.at("gravity")) * glm::vec3{1, -1, 1}};
            accessory.forward = vec3(item.at("forward"));
            if (item.contains("planarAxis")) accessory.planar = vec3(item.at("planarAxis"));
            accessory.world_damping = {damping[0], damping[1]};
            if (!(accessory.physics.length > 0) || !(accessory.physics.step > 0) ||
                accessory.physics.step < .001 || accessory.physics.step > 1 ||
                glm::dot(accessory.forward, accessory.forward) < 1e-6f) {
                throw std::runtime_error("Invalid first-person accessory settings");
            }
            for (const auto& contact : item.value("planes", json::array())) {
                const auto roll_pitch_yaw = vec3(contact.at("rotation"));
                const auto rotation = vfx::unreal_rotator(roll_pitch_yaw.x, roll_pitch_yaw.y, roll_pitch_yaw.z);
                const glm::vec3 mirror{1, -1, 1};
                accessory.contacts.push_back({bone_index(contact.at("bone")),
                    mirror * vec3(contact.at("position")),
                    mirror * (rotation * glm::vec3{0, 0, 1})});
            }
        }
        for (std::size_t id = accessory.bone + 1; id < rig.parents.size(); ++id) {
            for (int parent = rig.parents[id]; parent >= 0; parent = rig.parents[static_cast<std::size_t>(parent)]) {
                if (static_cast<std::size_t>(parent) != accessory.bone) continue;
                accessory.children.push_back(id);
                break;
            }
        }
    }
    return accessories;
}
} // namespace

struct Viewmodel::Impl {
    bool preserve_legacy_ambient{};
    struct EvaluatedPose {
        std::vector<glm::mat4> aw;
        std::vector<glm::mat4> kaw;
        std::vector<glm::mat4> gw;
        std::vector<glm::mat4> sw;
        glm::mat4 mount{1};
        glm::mat4 gun_mount{1};
        glm::quat buddy_rotation{1, 0, 0, 0};
        float ads{};
        float inspect_progress{-1};
        float inspect_seconds{-1};
        float post_equip_seconds{-1};
        bool idle{};
        bool acting{};
        vfx::Frame::Action action{};
        bool sight_visible{};
        bool sight_open{};
        std::optional<std::array<float, 3>> sight_target;
        // How far the gun sits from its settled aimed placement, in view space.
        glm::mat4 sight_motion{1};
        bool visual_kunai{};
        // The playing ability montage. Null: the equipped item has the hands.
        const void* ability{};
        std::vector<glm::mat4> prop;
        glm::mat4 prop_mount{1};
    };

    struct KayoArms {
        ComPtr<ID3D11Device> device;
        Rig rig;
        // Loops on bones only this agent has, such as Hush's dice. The weapon pose keeps the hands.
        std::optional<Clip> accessory_idle;
        std::vector<ArmAccessory> accessories;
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
        float loop_start{-1.f};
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
    void warm_appearance(const ViewmodelInput& input);
    std::string resolve_arms_pack(const ViewmodelInput& input) const;
    void load_kayo_arms(std::string_view pack_name);
    // The ability clips, montage table and held prop of one agent, bound to one hand skeleton.
    struct AbilitySet {
        MontageTable montages;
        std::map<std::string, PackedClip, std::less<>> hands, props;
        ViewTextures textures;
        std::optional<Mesh> prop;
        Rig prop_rig;
        std::string prop_socket;
        glm::quat prop_rotation{1, 0, 0, 0};
    };
    const AbilitySet* ability_set(const std::string& agent, const Rig& hands);
    std::array<std::filesystem::path, 6> arms_pack_candidates(const std::string& filename) const;
    void pose_ability(const ViewmodelInput& input, const Rig& hands_rig, Pose& hands,
                      EvaluatedPose& pose);
    void report_ability_notifies(const ViewmodelInput& input, const Rig& hands_rig,
                                 EvaluatedPose& pose);
    void draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
              unsigned width, unsigned height, const ViewmodelInput& input);
    void resize(unsigned width, unsigned height, unsigned samples);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11PixelShader> emissive_ps;
    ComPtr<ID3D11PixelShader> emissive_hdr_ps;
    ComPtr<ID3D11PixelShader> ring_ps;
    ComPtr<ID3D11PixelShader> gaia_sight_ps;
    ComPtr<ID3D11PixelShader> gaia_projector_ps;
    ComPtr<ID3D11PixelShader> primordium_sight_ps;
    ComPtr<ID3D11PixelShader> red_dot_sight_ps;
    ComPtr<ID3D11BlendState> screen_blend;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants, pose_buffer;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11SamplerState> clamped;
    ComPtr<ID3D11SamplerState> valorant_sampler;
    ComPtr<ID3D11SamplerState> valorant_clamped;
    ComPtr<ID3D11RasterizerState> raster, raster_cull_back, raster_cull_back_mirrored;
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
    glm::mat4 equip_socket_correction{1};
    float ads_x{};
    float hip_y{};
    float ads_y{};
    int attach_bone{};
    bool attach_under_wgo{};
    glm::vec3 movement_pivot{};
    glm::vec3 punch_pivot{};
    bool scale_fire_to_interval{};
    std::vector<int> gun_idle_pins;
    std::vector<int> looping_gun_idle_bones;
    std::optional<Pose> gun_idle_pins_pose;
    int muzzle_bone_{-1};
    glm::vec3 muzzle_local_offset_{0.f};
    std::optional<EvaluatedPose> prepared_;
    std::optional<std::array<float, 3>> muzzle_view_pos_;
    std::vector<std::array<float, 3>> gun_bone_view_positions_;
    std::vector<vm::AbilityNotify> ability_notifies_;
    // Kept after draw() so ability_socket() can follow the last posed hands.
    std::vector<glm::mat4> socket_hands_, socket_prop_;
    glm::mat4 socket_mount_{1}, socket_prop_mount_{1};
    Rig socket_hands_rig_, socket_prop_rig_;
    std::uint32_t ability_serial_{};
    float ability_reported_{-1.f};
    [[nodiscard]] std::optional<std::array<float, 16>> ability_socket(std::string_view name) const;
    struct GunBuddy {
        Rig rig;
        Mesh mesh;
        ViewTextures textures;
        glm::mat4 offset{1};
        std::vector<float> midnight_part_ids;
        glm::vec2 midnight_z_range{-5.4f, 0.1f};
        glm::vec3 midnight_heart_center{0.f, 0.f, -2.5f};
    };
    int buddy_parent{-1};
    glm::mat4 buddy_socket_local{1};
    std::filesystem::path buddy_directory;
    std::string buddy_skin;
    std::optional<GunBuddy> buddy_mount;
    int buddy_ring{-1};
    glm::mat4 buddy_ring_bind{1};
    vm::PendulumBody buddy_body;
    vm::PendulumState buddy_motion;
    glm::dvec3 buddy_eye{};
    float buddy_equip{-1.f}, buddy_round{-1.f};
    bool buddy_spawn{}, buddy_left{};
    std::string buddy_id;
    std::shared_ptr<const GunBuddy> buddy;
    // Only the two supported buddy IDs can populate this per-model cache.
    std::map<std::string, std::shared_ptr<const GunBuddy>, std::less<>> warmed_buddies;
    void load_buddy(const std::string& id);
    void load_midnight_buddy();
    int midnight_style{-1};
    std::vector<float> midnight_part_ids;
    glm::vec2 midnight_z_range{-5.4f, 0.1f};
    glm::vec3 midnight_heart_center{0.f, 0.f, -2.5f};
    int mj_socket{-1};
    glm::mat4 mj_socket_local{1};
    std::string mj_weapon;
    std::vector<glm::vec3> mj_gun_positions;
    std::vector<std::filesystem::path> mj_pack_dirs;
    Rig arms;
    Rig gun;
    ArmIkRig ik;
    FpGraphState graph_state;
    ReloadBlend idle_handoff;
    GunMotionTuning tuning;
    GunMotionTuning legacy_tuning;
    MeleeAirborneState melee_airborne;
    std::unordered_map<std::string, LayerMute> layer_mutes;
    float breath_blend{0.f};
    float last_seconds{-1.f};
    float last_equip_seconds{-1.f};
    float last_sight_ads{};
    bool sight_closing{};
    bool equip_ads_cut{};
    ZoomTransition zoom;
    bool full_pose_arms_fire{};
    float zoom_in_blend_out{}, zoom_out_blend_out{};
    std::unordered_map<std::string, Clip> clips;
    std::optional<FpGraph> graph;
    std::optional<FpGraph> locomotion;
    std::optional<SightData> sight;
    bool authored_ads_reticle{};
    av::sight::OpenState sight_open;
    std::optional<MeleeMontage> melee_inspect;
    std::vector<MeleeMontage> melee_attacks;
    std::optional<MeleeMontage> melee_heavy;
    std::optional<NaruKami> naru;
    std::unique_ptr<NaruKamiFx> naru_fx;
    std::unique_ptr<av::vm::SkinFx> skin_fx;
    std::optional<ReconGrip> recon_grip;
    std::optional<Champions2021> champions_2021;
    bool tour_intro_ready{};
    std::optional<PackedClip> arm_equip;
    std::optional<PackedClip> gun_equip;
    struct GripVariant {
        std::optional<Mesh> attachment;
        std::unordered_map<std::string, Clip> clips;
        std::optional<PackedClip> arm_equip, gun_equip;
    };
    std::vector<GripVariant> grip_variants;
    std::size_t active_grip{};
    int forced_grip{-1};
    std::mt19937 grip_rng{std::random_device{}()};
    std::vector<Mesh> meshes;
    ViewTextures textures;
    std::unique_ptr<vfx::System> effects;
    std::unique_ptr<MuzzleFlash> muzzle;
    std::optional<Mesh> shell_mesh; // One lit casing, skinned to bone 0.
    ComPtr<ID3D11DepthStencilState> muzzle_mask, muzzle_mask_alpha;
    std::optional<vfx::MuzzleSpec> muzzle_spec_;
    std::optional<av::agents::KayoTintTable> tints;
    std::filesystem::path arms_file_dir;
    std::filesystem::path arms_asset_root;
    std::string kayo_default_pack;
    std::string loaded_arms_pack;
    std::shared_ptr<const KayoArms> kayo_arms;
    std::vector<int> kayo_bone_map;
    std::vector<AccessoryTailState> arm_accessories;
    std::vector<AccessoryBodyState> arm_bodies;
    AccessoryLifecycle accessory_lifecycle;
    glm::mat3 accessory_camera{1};
    std::vector<AccessoryPlane> accessory_contacts;
    void animate_arm_accessories(const ViewmodelInput& input, const glm::mat4& mount,
                                 std::vector<glm::mat4>& world);
    // Kept for the viewmodel's life: notifies hand out views into the tables.
    std::map<std::string, std::unique_ptr<AbilitySet>, std::less<>> ability_sets;
};

std::string Viewmodel::Impl::resolve_arms_pack(const ViewmodelInput& input) const
{
    if (!input.arms_agent.empty()) {
        if (input.arms_agent == "vulcan") {
            return input.kayo_arms_enabled ? kayo_default_pack : std::string{};
        }
        if (input.arms_agent == "kayo") {
            return "kayo-standard-player-arms";
        }
        return input.arms_agent + "-player-arms";
    }
    if (input.kayo_arms_enabled && input.team_tint >= 0) {
        return kayo_default_pack;
    }
    return {};
}

#include <engine/render/viewmodel/viewmodel_ability.inc>

void Viewmodel::Impl::animate_arm_accessories(const ViewmodelInput& input, const glm::mat4& mount,
                                               std::vector<glm::mat4>& world)
{
    const auto look = map_forward(input.world_camera.yaw, input.world_camera.pitch);
    const glm::vec3 forward{look[0], look[1], look[2]};
    const glm::vec3 right{std::cos(input.world_camera.yaw), 0, -std::sin(input.world_camera.yaw)};
    const auto up = glm::cross(right, forward);
    const auto view_axes = glm::mat3{right, up, -forward} *
        glm::mat3_cast(glm::angleAxis(-input.world_camera.roll, glm::vec3{0, 0, 1}));
    const auto view_to_world = view_axes * glm::mat3(camera) * 100.f;
    const glm::vec3 eye{input.world_camera.eye[0], input.world_camera.eye[1], input.world_camera.eye[2]};
    const auto delta_translation = glm::transpose(view_to_world) * (accessory_lifecycle.eye - eye) * 100.f;
    const auto delta_rotation = glm::normalize(glm::quat_cast(glm::transpose(view_to_world) * accessory_camera));
    const bool reset = accessory_lifecycle.begin(eye, input.equip_seconds, input.round_start_seconds,
                                                 input.spawn_protected, input.left_handed);
    accessory_camera = view_to_world;

    for (std::size_t i = 0; i < arm_accessories.size(); ++i) {
        const auto& settings = kayo_arms->accessories[i];
        auto& bone = world[settings.bone];
        if (const auto& body = settings.body) {
            const auto joint = (body->driver ? world[*body->driver] : bone) * body->joint;
            const auto view_joint = mount * joint;
            const auto x = glm::normalize(view_axes * glm::vec3(view_joint[0])) *
                (input.left_handed ? -1.f : 1.f);
            const auto z = glm::normalize(view_axes * glm::vec3(view_joint[2]));
            const auto y = glm::normalize(glm::cross(z, x));
            const auto rotation = glm::normalize(glm::quat_cast(glm::mat3{glm::cross(y, z), y, z}));
            const auto point = (eye + view_axes * glm::vec3(view_joint[3])) * 100.f;
            auto result = step_accessory_body(arm_bodies[i], body->spec, point, rotation, input.seconds, reset);
            if (input.left_handed) {
                result.translation.x = -result.translation.x;
                result.angles.y = -result.angles.y;
                result.angles.z = -result.angles.z;
            }
            auto local = glm::mat4_cast(glm::quat(result.angles));
            local[3] = glm::vec4(result.translation, 1);
            const auto movement = joint * local * glm::inverse(joint);
            bone = movement * bone;
            for (const auto child : settings.children) world[child] = movement * world[child];
            continue;
        }
        if (reset) arm_accessories[i] = {};
        const auto axis = glm::normalize(glm::mat3(bone) * settings.forward);
        const glm::vec3 pivot{bone[3]};
        glm::vec3 normal{0};
        if (glm::dot(settings.planar, settings.planar) > 0)
            normal = glm::normalize(glm::mat3(bone) * settings.planar);
        accessory_contacts.clear();
        for (const auto& plane : settings.contacts) {
            const auto& driver = world[plane.bone];
            accessory_contacts.push_back({glm::vec3(driver * glm::vec4(plane.point, 1)),
                glm::normalize(glm::mat3(driver) * plane.normal)});
        }
        const auto rotation = glm::slerp(glm::quat{1, 0, 0, 0}, delta_rotation,
                                        1 - settings.world_damping.y);
        const auto tail = step_accessory_tail(arm_accessories[i], settings.physics, pivot, axis,
            input.seconds, delta_translation * (1 - settings.world_damping.x), rotation, normal,
            accessory_contacts);
        auto movement = glm::mat4_cast(accessory_rotation(axis, tail));
        movement[3] = glm::vec4(pivot - glm::mat3(movement) * pivot, 1);
        bone = movement * bone;
        for (const auto child : settings.children) world[child] = movement * world[child];
    }
}

void Viewmodel::Impl::load_kayo_arms(std::string_view pack_name)
{
    loaded_arms_pack = std::string(pack_name);
    kayo_arms.reset();
    kayo_bone_map.clear();
    arm_accessories.clear();
    arm_bodies.clear();
    accessory_lifecycle.active = false;
    if (pack_name.empty()) {
        return;
    }
    const auto filename = std::string(pack_name) + ".pack";
    std::error_code error;
    for (const auto& candidate : arms_pack_candidates(filename)) {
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
            {
                const std::lock_guard lock(cache_mutex);
                kayo_arms = cache[device.Get()][path].lock();
            }
            if (!kayo_arms) {
                auto loaded = std::make_shared<KayoArms>();
                loaded->device = device;
                const auto pack = assets::read_pack(path);
                const auto stem = "aim-viewmodel/" + candidate.stem().string();
                auto manifest = parse(blob(pack, stem + ".json"));
                const auto& payload = blob(pack, stem + ".bin").bytes;
                const auto& spec = manifest.at("arms");
                // Older arm-only exports use one contiguous mesh without an offsets
                // table. Normalize only an exact, otherwise unambiguous byte layout;
                // leave all explicit/malformed ranges to the ordinary strict loader.
                if (!manifest.contains("offsets") &&
                    !spec.contains("tangentOffset") &&
                    spec.at("verts").is_number_integer() && spec.at("tris").is_number_integer() &&
                    implicit_legacy_arm_mesh(candidate.stem().string(),
                        spec.at("verts").get<std::uint64_t>(), spec.at("tris").get<std::uint64_t>(),
                        payload.size())) {
                    manifest["offsets"] = json{{"arms.mesh", {0, payload.size()}}};
                }
                loaded->rig = read_rig(spec.at("skeleton"));
                loaded->accessory_idle = read_accessory_idle(manifest, payload, loaded->rig);
                loaded->accessories = load_arm_accessories(arms_asset_root, pack_name, loaded->rig);
                const auto slots = spec.value("materials", json::array({json::object()}));
                if (!slots.is_array() || slots.empty() ||
                    !std::ranges::all_of(slots, [](const auto& slot) { return slot.is_object(); })) {
                    throw std::runtime_error("Invalid first-person arm material slots");
                }
                const auto materials = materials_from(device.Get(), loaded->textures, pack, spec, slots, true);
                loaded->mesh = mesh(device.Get(), manifest, payload,
                                    "arms", loaded->rig, true, materials);
                // Unrelated arm packs must not wait for file I/O or D3D texture creation.
                // Recheck the weak entry since another worker can have completed this pack.
                const std::lock_guard lock(cache_mutex);
                auto& cached = cache[device.Get()][path];
                kayo_arms = cached.lock();
                if (!kayo_arms) {
                    kayo_arms = std::move(loaded);
                    cached = kayo_arms;
                }
            }
            kayo_bone_map = map_arm_bones(kayo_arms->rig, arms);
            arm_accessories.resize(kayo_arms->accessories.size());
            arm_bodies.resize(kayo_arms->accessories.size());
            return;
        } catch (const std::exception& exception) {
            kayo_arms.reset();
            av::log(LogLevel::warning,
                    "Agent 1P arms unavailable (" + std::string(pack_name) + "): " + exception.what());
        }
    }
    av::log(LogLevel::warning, "Using weapon arms as fallback for " + filename);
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
        mj_socket = socket;
        const auto& b = gun.bind[static_cast<std::size_t>(socket)];
        mj_socket_local = glm::translate(glm::mat4{1}, b.position) * glm::mat4_cast(b.rotation) *
            glm::scale(glm::mat4{1}, b.scale);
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
                mj_weapon = family;
                break;
            }
        }
        mj_pack_dirs = {file.parent_path().parent_path() / "buddies",
            pack_root(root) / "buddies", root / "content" / "buddies",
            root / "content-src" / "packs" / "buddies"};
        const bool has_buddy_pack = std::ranges::any_of(mj_pack_dirs, [](const auto& dir) {
            std::error_code error;
            return std::filesystem::is_regular_file(dir / "immortal.pack", error) ||
                std::filesystem::is_regular_file(dir / "radiant.pack", error) ||
                std::filesystem::is_regular_file(dir / "midnight.pack", error);
        });
        try {
            if (has_buddy_pack) {
                const auto& offsets = manifest.at("offsets");
                auto gun_data = section(manifest, payload,
                    offsets.contains("gun.mesh") ? "gun.mesh" : "gun");
                mj_gun_positions = take<glm::vec3>(gun_data, gun_spec.at("verts").get<std::size_t>());
            }
        } catch (const std::exception&) {
            mj_gun_positions.clear();
        }
    }
    if (gun.index("Gun_Buddy") >= 0) {
        buddy_skin = id;
        const auto relative = std::filesystem::path("buddies/mounts.json");
        if (const auto table = FileLayers::from_content(root).resolve(relative)) {
            buddy_directory = table->parent_path();
        } else {
            buddy_directory = pack_root(root) / relative.parent_path();
        }
    }
    ik = find_arm_ik_rig(arms);
    const auto& attach = manifest.at("attach");
    const auto attach_name = attach.at("bone").get<std::string>();
    attach_bone = arms.index(attach_name);
    if (attach_bone < 0) {
        throw std::runtime_error("Missing viewmodel attachment bone");
    }
    // VALORANT 13.09 FP_Core_Skeleton WeaponPoint socket attaches to R_WeaponMaster
    // (MasterWeapon -> WeaponGameOverride -> R_WeaponMaster).
    if (attach_name == "MasterWeapon") {
        const int rwm = arms.index("R_WeaponMaster");
        if (rwm >= 0 && is_descendant_bone(arms, rwm, ik.wgo)) {
            attach_bone = rwm;
        }
    }
    attach_under_wgo = is_descendant_bone(arms, attach_bone, ik.wgo);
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
        if (key == "gunIdle" && spec.contains("keepDuringActions")) {
            for (const auto& name : spec.at("keepDuringActions").get<std::vector<std::string>>()) {
                const int bone = gun.index(name);
                if (bone >= 0) looping_gun_idle_bones.push_back(bone);
            }
        }
        const auto skeleton = spec.value("rig", key.starts_with("arms") ? "arms" : "gun");
        clips.emplace(key, read_clip(spec, section(manifest, payload, key + ".anim"),
                                     skeleton == "arms" ? arms : gun));
        if (spec.contains("disable")) {
            layer_mutes.emplace(key, LayerMute::read(spec));
        }
    }
    // Zoom montages a stock pack lacks come from <gun>.zoom (private/pipeline/zoom-clips.cjs).
    auto zoom_sources = manifest.at("anims");
    if (const auto extra = animation_pack(pack, FileLayers::from_content(root),
                                          "aim-viewmodel/" + graph_stem(id) + ".zoom")) {
        for (const auto& [key, spec] : extra->manifest.at("anims").items()) {
            if (clips.emplace(key, read_clip(spec, section(extra->manifest, extra->bytes, key + ".anim"),
                                             arms)).second) {
                zoom_sources[key] = spec;
            }
        }
    }
    const auto anim_source = [&](const char* key) {
        return zoom_sources.contains(key) ? zoom_sources.at(key).value("source", std::string{}) : std::string{};
    };
    full_pose_arms_fire = full_pose_fire(anim_source("armsFire"));
    zoom_in_blend_out = zoom_blend_out(anim_source("armsAdsIn"));
    zoom_out_blend_out = zoom_blend_out(anim_source("armsAdsOut"));
    const auto rifle_stem = graph_stem(id);
    if (rifle_stem == "viewmodel" || rifle_stem == "phantom") {
        // port: app/site/aim-viewmodel/native-held-rifles.mjs @e2f5531
        const std::string family = (rifle_stem == "phantom") ? "phantom" : "vandal";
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
    const auto& idle_socket = idle_world[attach_bone];
    if (ik.wgo >= 0 && !attach_under_wgo && std::abs(glm::determinant(idle_socket)) > 1e-8f) {
        equip_socket_correction = glm::inverse(idle_socket) * idle_world[ik.wgo];
    }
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
    legacy_tuning = gun_motion_tuning(weapon, true);
    const auto graph_paths = [&] {
        return read_json(root / "data/render/viewmodel-graphs.json");
    }();
    const auto load_graph = [&](const char* key, const char* extension, bool loco) {
        const auto& paths = graph_paths.at(key);
        auto base_weapon = weapon;
        if (loco && !paths.contains(weapon)) {
            for (const auto& [base, route] : paths.items()) {
                if (route.get_ref<const std::string&>().ends_with(".loco.jump") &&
                    (id.ends_with("-" + base) || id.find("-" + base + "-") != std::string_view::npos)) {
                    base_weapon = base;
                    break;
                }
            }
        }
        const auto stock = paths.value(base_weapon, "");
        auto path = stock;
        const bool has_override = !path.empty() && id == base_weapon &&
            layers.resolve(path + ".json") && layers.resolve(path + ".bin");
        if (!has_override) {
            const auto local = std::ranges::find_if(pack.blobs, [&](const auto& input) {
                return input.name.starts_with(stem + extension) && input.name.ends_with(".json");
            });
            if (local != pack.blobs.end()) {
                path = local->name.substr(0, local->name.size() - 5);
            }
        }
        if (path.empty()) {
            return std::optional<FpGraph>{};
        }
        if (const auto source = animation_pack(pack, layers, path)) {
            std::optional<FpGraph> result(std::in_place, source->manifest, source->bytes, arms, loco);
            if (loco && id != base_weapon && path != stock && stock.ends_with(".loco.jump")) {
                if (const auto base = animation_pack(pack, layers, stock)) {
                    result->inherit_airborne(FpGraph(base->manifest, base->bytes, arms, true));
                }
            }
            return result;
        }
        return std::optional<FpGraph>{};
    };
    graph = load_graph("ads", ".fpgraph.", false);
    locomotion = load_graph("locomotion", ".loco.", true);
    if (locomotion) {
        graph_state.crouch_in_length = locomotion->slot_length("crouchInAdd");
        graph_state.crouch_out_length = locomotion->slot_length("crouchOutAdd");
    }
    // Collection sights: pick the device for the skin, then load its manifest, mesh and maps.
    // port: app/site/aim-ads/reflex/gaia-runtime.mjs:13 and DXHU7cEs.js:32 @91eb5be
    {
        const auto skin = manifest.contains("skin") && manifest.at("skin").is_object()
            ? manifest.at("skin").value("id", std::string{}) : std::string{};
        const bool native_sight_mesh = gun.index("Sight_ScopeTarget") >= 0 ||
            (manifest.contains("redDot") && manifest.at("offsets").contains("redDot.mesh")) ||
            (weapon == "guardian" && skin == "prime-guardian" &&
             manifest.contains("scope") && manifest.at("offsets").contains("scope.mesh"));
        const auto sight_route = av::sight::route(weapon, skin,
            gun_spec.value("texture", std::string{}), graph.has_value(), native_sight_mesh);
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
                const auto ads_clip = clips.find("armsAds");
                if (ads_clip != clips.end()) {
                    ads_clip->second.sample(0, false, ads_arms);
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
                const int gun_bone = (ik.wgo >= 0 && !attach_under_wgo) ? ik.wgo : attach_bone;
                if (target_bone >= 0 && gun_bone >= 0) {
                    const auto hand = camera * arms.world(ads_arms)[static_cast<std::size_t>(gun_bone)];
                    const auto device = hand * attachment *
                        gun.world(rest_gun)[static_cast<std::size_t>(sight->socket)] *
                        glm::translate(glm::mat4{1}, {0.f, 0.f, sight->route.mount_z});
                    const auto target_frame = device *
                        sight->rig.world(device_pose)[static_cast<std::size_t>(target_bone)];
                    const auto target = target_frame[3];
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
    if (id == "tourdeforce" && manifest.contains("anims")) {
        const auto& anims = manifest.at("anims");
        tour_intro_ready = anims.contains("armsReload") && anims.contains("gunReload") &&
            anims.at("armsReload").value("source", std::string{}) == "FP_Deadeye_S0_X_Ultimate_Equip" &&
            anims.at("gunReload").value("source", std::string{}) == "AB_Deadeye_S0_X_Ultimate_Equip";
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
            layer_mutes.insert_or_assign("equip", LayerMute::read(equip->manifest.at("arms")));
        }
        if (equip->manifest.contains("gun")) {
            gun_equip = read_packed_clip(equip->manifest, equip->bytes, "gun",
                                         equip->manifest.at("gun"), gun, false);
        }
        if (id == "tourdeforce" && arm_equip && gun_equip) {
            const auto montage = [](const json& spec) {
                return spec.value("sourceMontage",spec.value("source",std::string{}));
            };
            if (const auto clock = av::source_tour_fast_equip_clock(
                    equip->manifest.value("sourceVersion",std::string{}),
                    montage(equip->manifest.at("arms")), montage(equip->manifest.at("gun")),
                    arm_equip->tracks.duration,gun_equip->tracks.duration,
                    arm_equip->rate,gun_equip->rate)) {
                arm_equip->equip_section_end = gun_equip->equip_section_end = clock->section_end;
                arm_equip->blend_out = clock->arms_blend_out;
            }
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
                loaded.loop_start = spec.value("loopStart", -1.f);
                loaded.looping = loaded.loop_start >= 0.f && loaded.loop_start < loaded.duration;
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
    arms_file_dir = file.parent_path();
    arms_asset_root = root;
    kayo_default_pack = graph_paths.value("kayo_arms", std::string{"kayo-player-arms"});
    for (const std::string part :
         {"gun", "magazine", "magazineSpare", "redDot", "scope", "silencer", "bullets",
          "scopeGlass"}) {
        // A routed skeletal sight replaces the skin's static red dot mesh, so it is not drawn twice.
        if (part == "redDot" && sight && sight->route.mesh_visible) {
            continue;
        }
        if (manifest.contains(part) && manifest.at(part).is_object() &&
            manifest.at("offsets").contains(part + ".mesh")) {
            if (part == "grip" && manifest.contains("gripVariants") && manifest.at("gripVariants").is_array() &&
                !manifest.at("gripVariants").empty()) {
                continue;
            }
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
            } else if (part != "gun" && (spec.contains("texture") ||
                       (part == "redDot" && manifest.contains("redDotMaterials")))) {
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
            meshes.back().packed_spare_magazine = part == "magazineSpare";
            if (spec.contains("componentBone")) {
                meshes.back().component_bone = gun.index(spec.at("componentBone").get<std::string>());
                if (meshes.back().component_bone < 0) throw std::runtime_error("Unknown material component bone");
            }
        }
    }
    if (const auto gv_it = manifest.find("gripVariants"); gv_it != manifest.end() && gv_it->is_array()) {
        for (const auto& entry : *gv_it) {
            if (!entry.is_object()) continue;
            GripVariant gv;
            const auto part = entry.value("part", std::string{});
            if (!part.empty() && manifest.contains(part) && manifest.at(part).is_object() &&
                manifest.at("offsets").contains(part + ".mesh")) {
                gv.attachment = mesh(gpu, manifest, payload, part, gun, false, gun_materials);
                const auto& spec = manifest.at(part);
                if (spec.contains("componentBone")) {
                    gv.attachment->component_bone = gun.index(spec.at("componentBone").get<std::string>());
                    if (gv.attachment->component_bone < 0) throw std::runtime_error("Unknown material component bone");
                }
            }
            if (const auto anims_it = entry.find("anims"); anims_it != entry.end() && anims_it->is_object()) {
                for (const auto& [anim_key, spec] : anims_it->items()) {
                    const auto sec_name = spec.value("section", anim_key);
                    if (!manifest.at("offsets").contains(sec_name + ".anim")) continue;
                    const bool is_arms = anim_key.starts_with("arms");
                    auto clip = read_clip(spec, section(manifest, payload, sec_name + ".anim"), is_arms ? arms : gun);
                    if (anim_key == "armsEquip") {
                        PackedClip pc;
                        pc.tracks = std::move(clip);
                        gv.arm_equip = std::move(pc);
                    } else if (anim_key == "gunEquip") {
                        PackedClip pc;
                        pc.tracks = std::move(clip);
                        gv.gun_equip = std::move(pc);
                    } else {
                        gv.clips.emplace(anim_key, std::move(clip));
                    }
                }
            }
            grip_variants.push_back(std::move(gv));
        }
        if (const auto* env = std::getenv("AIMVAL_GRIP"); env && *env && !grip_variants.empty()) {
            const int idx = std::atoi(env);
            if (idx >= 0) {
                forced_grip = std::min(idx, static_cast<int>(grip_variants.size()) - 1);
                active_grip = static_cast<std::size_t>(forced_grip);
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

    skin_fx = av::vm::SkinFx::create(gpu, pack, root, id, manifest, payload, arms, gun);

    trace_phase("meshes_textures");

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
    const auto emissive_hdr_pixel = compile("ps_emissive_hdr", "ps_5_0");
    require(gpu->CreatePixelShader(emissive_hdr_pixel->GetBufferPointer(),
                                   emissive_hdr_pixel->GetBufferSize(), nullptr, &emissive_hdr_ps),
            "Create viewmodel HDR emissive shader");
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
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv1)},
    };
    require(gpu->CreateInputLayout(elements, static_cast<UINT>(std::size(elements)),
        vertex->GetBufferPointer(), vertex->GetBufferSize(), &layout), "Create viewmodel layout");
    pose_buffer = buffer(gpu, sizeof(Palette), D3D11_BIND_CONSTANT_BUFFER);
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
    rasterizer.CullMode = D3D11_CULL_BACK;
    rasterizer.FrontCounterClockwise = true;
    require(gpu->CreateRasterizerState(&rasterizer, &raster_cull_back),
            "Create one-sided viewmodel rasterizer");
    rasterizer.FrontCounterClockwise = false;
    require(gpu->CreateRasterizerState(&rasterizer, &raster_cull_back_mirrored),
            "Create mirrored one-sided viewmodel rasterizer");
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
    target.DestBlend = D3D11_BLEND_INV_SRC_COLOR;
    require(gpu->CreateBlendState(&blending, &screen_blend), "Create sight glow blend");
    target.DestBlend = D3D11_BLEND_ONE;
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

void Viewmodel::Impl::load_midnight_buddy()
{
    if (mj_socket < 0) return;
    const std::string asset_id = "midnight";
    if (const auto it = warmed_buddies.find(asset_id); it != warmed_buddies.end()) {
        buddy = it->second;
        midnight_part_ids = it->second->midnight_part_ids;
        midnight_z_range = it->second->midnight_z_range;
        midnight_heart_center = it->second->midnight_heart_center;
        return;
    }
    try {
        std::optional<assets::Pack> pack;
        std::error_code error;
        for (const auto& dir : mj_pack_dirs) {
            const auto candidate = dir / (asset_id + ".pack");
            if (std::filesystem::is_regular_file(candidate, error)) {
                pack = assets::read_pack(candidate);
                break;
            }
        }
        if (!pack) {
            av::log(LogLevel::warning, "Gun buddy pack missing: " + asset_id);
            return;
        }
        const auto stem = "aim-viewmodel/gun-buddy-" + asset_id;
        auto data = parse(blob(*pack, stem + ".json"));
        const auto& bin = blob(*pack, stem + ".bin").bytes;
        
        if (auto& range = data.at("offsets").at("mesh"); range.size() == 1) {
            const auto start = range.at(0).get<std::size_t>();
            if (start > bin.size()) throw std::runtime_error("Gun buddy mesh offset outside payload");
            range.push_back(bin.size() - start);
        }
        data.at("offsets")["mesh.mesh"] = data.at("offsets").at("mesh");
        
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
                json mat = {{"name", slot.value("name", std::string{"buddy:body"})},
                    {"colorMap", slot.value("color", std::string{})},
                    {"normalMap", slot.value("normal", std::string{})},
                    {"ormMap", slot.value("orm", std::string{})},
                    {"baseColorFactor", color},
                    {"roughness", slot.value("roughness", .3f)},
                    {"metalness", slot.value("metalness", .3f)},
                    {"envMapIntensity", slot.value("envMapIntensity", 1.5f)}};
                if (const auto em = slot.value("emissive", std::string{}); !em.empty()) {
                    mat["emissiveMap"] = em;
                    mat["materialMaps"] = {{"emissiveMap", em}};
                    mat["emissiveFactor"] = slot.value("emissiveFactor", json::array({1.f, 1.f, 1.f}));
                }
                if (slot.contains("alphaMode")) mat["alphaMode"] = slot.at("alphaMode");
                if (slot.contains("alphaCutoff")) mat["alphaCutoff"] = slot.at("alphaCutoff");
                overrides.push_back(std::move(mat));
                if (asset_id == "midnight") {
                    const auto part = slot.value("part", std::string{"clasp"});
                    float pid = 0.f;
                    if (part == "bezel") pid = 1.f;
                    else if (part == "crystal") pid = 2.f;
                    else if (part == "waves") pid = 3.f;
                    else if (part == "glass") pid = 4.f;
                    else if (part == "shards") pid = 5.f;
                    else if (part == "heart_bezel") pid = 6.f;
                    else if (part == "chevron") pid = 7.f;
                    midnight_part_ids.push_back(pid);
                }
            }
        }
        auto loaded = std::make_shared<GunBuddy>();
        auto& b = *loaded;
        b.rig = read_rig(data.at("skeleton"));
        const auto mats = materials_from(device.Get(), b.textures, *pack, json::object(), overrides);
        b.mesh = mesh(device.Get(), data, bin, "mesh", b.rig, false, mats);
        if (asset_id == "midnight" && data.contains("midnightMeta") && data.at("midnightMeta").is_object()) {
            const auto& mm = data.at("midnightMeta");
            midnight_z_range = {mm.value("crystalZMin", -5.4f), mm.value("crystalZMax", 0.1f)};
            if (mm.contains("heartCenter") && mm.at("heartCenter").is_array() && mm.at("heartCenter").size() >= 3) {
                midnight_heart_center = {mm.at("heartCenter").at(0).get<float>(),
                    mm.at("heartCenter").at(1).get<float>(), mm.at("heartCenter").at(2).get<float>()};
            }
        }

        
        const glm::quat attach_q = quaternion({0.f, 0.f, -0.70710678f, 0.70710678f});
        static const std::unordered_map<std::string_view, glm::vec3> weapon_offsets{
            {"classic", {1, 0, 0}}, {"bandit", {1, 0, 0}}, {"ghost", {0, 1, 0}},
            {"stinger", {0, .5f, 0}}, {"spectre", {0, .5f, 0}}, {"bucky", {0, 1, 0}},
            {"judge", {0, 1.5f, 0}}, {"bulldog", {0, 1, 0}}, {"guardian", {0, 1.5f, 0}},
            {"phantom", {0, .5f, 0}}, {"marshal", {0, 1, 0}}, {"outlaw", {0, 1.5f, 0}},
            {"ares", {0, .5f, 0}}, {"odin", {0, 1.5f, 0}}};
        const auto woff_it = weapon_offsets.find(mj_weapon);
        const glm::vec3 woff = woff_it == weapon_offsets.end() ? glm::vec3{0} : woff_it->second;

        
        glm::vec3 extra{0};
        auto buddy_data = section(data, bin, "mesh");
        const auto buddy_positions =
            take<glm::vec3>(buddy_data, data.at("mesh").at("verts").get<std::size_t>());
        if (!mj_gun_positions.empty()) {
            const auto socket_world = gun.world(gun.bind)[static_cast<std::size_t>(mj_socket)];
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
            for (const auto& g : mj_gun_positions) {
                const float dx = g.x - sp.x, dz = g.z - sp.z;
                if (dx * dx + dz * dz > 36.f) continue;
                lmin = std::min(lmin, g.y);
                lmax = std::max(lmax, g.y);
            }
            const float sign = lmin <= lmax ? (sp.y >= (lmin + lmax) * .5f ? 1.f : -1.f) : 1.f;
            const float pad = .5f;
            float surf = sign > 0 ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            bool found = false;
            for (const auto& g : mj_gun_positions) {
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
        b.midnight_part_ids = midnight_part_ids;
        b.midnight_z_range = midnight_z_range;
        b.midnight_heart_center = midnight_heart_center;
        buddy = std::move(loaded);
        warmed_buddies.emplace(asset_id, buddy);
    } catch (const std::exception& exception) {
        buddy.reset();
        av::log(LogLevel::warning, "Gun buddy " + asset_id + " unavailable: " + exception.what());
    }
}

void Viewmodel::Impl::load_buddy(const std::string& id)
{
    buddy_id = id;
    buddy.reset();
    buddy_motion = {};
    midnight_style = av::midnight_jade_style(id);
    if (midnight_style == 0) {
        if (const char* env = std::getenv("AIMVAL_MIDNIGHT_STYLE")) {
            const std::string_view v(env);
            midnight_style = v == "original" ? 1 : v == "red" ? 2 : v == "purple" ? 3 : v == "purple-aura" ? 4 : 0;
        }
    }
    midnight_part_ids.clear();
    midnight_z_range = {-5.4f, 0.1f};
    midnight_heart_center = {0.f, 0.f, -2.5f};
    if (midnight_style >= 0) {
        load_midnight_buddy();
        return;
    }
    const auto* definition = find_buddy(id);
    if (!definition || !definition->has_model() || buddy_skin.empty()) return;
    if (const auto it = warmed_buddies.find(id); it != warmed_buddies.end()) {
        buddy = it->second;
        return;
    }
    try {
        const auto table = read_json(buddy_directory / "mounts.json");
        const auto load = [&](const json& entry) {
            const auto safe_path = [&](const std::string& filename) {
                if (filename.empty() || filename.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyz0123456789-_.") != std::string::npos ||
                    filename == "." || filename == "..") {
                    throw std::runtime_error("Invalid gun buddy asset filename");
                }
                return buddy_directory / filename;
            };
            GunBuddy model;
            const auto mesh_id = entry.at("mesh").get<std::string>();
            const auto data = read_json(safe_path(mesh_id + ".json"));
            const auto bin = assets::read_asset_bytes(safe_path(mesh_id + ".bin"));
            model.rig = read_rig(data.at("skeleton"));
            const auto& overrides = entry.at("materials");
            assets::Pack images;
            for (const auto& slot : overrides) {
                for (const auto& [key, usage] : {
                        std::pair{"colorMap", assets::ImageUsage::color},
                        std::pair{"normalMap", assets::ImageUsage::normal},
                        std::pair{"ormMap", assets::ImageUsage::linear},
                        std::pair{"emissiveMap", assets::ImageUsage::color}}) {
                    auto filename = slot.value(key, std::string{});
                    if (filename.empty() && slot.contains("materialMaps"))
                        filename = slot.at("materialMaps").value(key, std::string{});
                    const auto name = "aim-viewmodel/" + filename;
                    if (filename.empty() ||
                        std::ranges::find(images.images, name, &assets::PackedImage::name) !=
                            images.images.end()) continue;
                    auto image = assets::decode_image(assets::read_asset_bytes(safe_path(filename)),
                        filename, filename.ends_with("-aem.png") ? assets::ImageUsage::linear : usage);
                    assets::complete_rgba8_mips(image);
                    images.images.push_back({name, std::move(image)});
                }
            }
            const auto mats = materials_from(device.Get(), model.textures, images, json::object(), overrides);
            model.mesh = mesh(device.Get(), data, bin, "mesh", model.rig, false, mats);
            return model;
        };
        if (!buddy_mount) {
            const auto& row = table.at("skins").at(buddy_skin);
            const int parent = gun.index(row.at("parent").get<std::string>());
            if (parent < 0) throw std::runtime_error("Gun buddy socket parent is missing");
            const auto position = row.at("position").get<std::array<float, 3>>();
            const auto rotation = row.at("rotation").get<std::array<float, 4>>();
            const auto scale = row.at("scale").get<std::array<float, 3>>();
            auto mount = load(row);
            const int ring = mount.rig.index("Ring");
            if (ring < 0) throw std::runtime_error("Gun buddy mount Ring is missing");
            const auto& limits = table.at("limits");
            buddy_body.limits = glm::radians(glm::vec2{
                limits.at("swingDegrees").get<float>(), limits.at("twistDegrees").get<float>()});
            buddy_body.damping = limits.at("angularDamping").get<float>();
            if (!std::isfinite(buddy_body.limits.x) || buddy_body.limits.x < 0 ||
                !std::isfinite(buddy_body.limits.y) || buddy_body.limits.y < 0 ||
                !std::isfinite(buddy_body.damping) || buddy_body.damping < 0) {
                throw std::runtime_error("Invalid gun buddy swing limits");
            }
            if (limits.contains("centerMetres") || limits.contains("inertiaPerMass")) {
                buddy_body.center = limits.at("centerMetres").get<float>();
                const auto tensor = limits.at("inertiaPerMass").get<std::array<std::array<float, 3>, 3>>();
                for (int column = 0; column < 3; ++column) {
                    for (int row = 0; row < 3; ++row) {
                        if (!std::isfinite(tensor[column][row]) || tensor[column][row] != tensor[row][column]) {
                            throw std::runtime_error("Invalid gun buddy inertia tensor");
                        }
                        buddy_body.inertia[column][row] = tensor[column][row];
                    }
                }
                const auto& inertia = buddy_body.inertia;
                if (!std::isfinite(buddy_body.center) || buddy_body.center <= 0 || inertia[0][0] <= 0 ||
                    inertia[0][0] * inertia[1][1] <= inertia[0][1] * inertia[1][0] ||
                    glm::determinant(inertia) <= 0) {
                    throw std::runtime_error("Invalid gun buddy mass properties");
                }
            } else {
                av::log(LogLevel::warning, "Gun buddy mount needs an updated physics export for " + buddy_skin);
            }
            buddy_parent = parent;
            buddy_ring = ring;
            buddy_ring_bind = mount.rig.world(mount.rig.bind)[static_cast<std::size_t>(ring)];
            buddy_socket_local = glm::translate(glm::mat4{1}, {position[0], position[1], position[2]}) *
                glm::mat4_cast(quaternion({rotation[0], rotation[1], rotation[2], rotation[3]})) *
                glm::scale(glm::mat4{1}, {scale[0], scale[1], scale[2]});
            buddy_mount = std::move(mount);
        }
        auto loaded = std::make_shared<GunBuddy>(load(table.at("charms").at(id)));
        buddy = std::move(loaded);
        warmed_buddies.emplace(id, buddy);
    } catch (const std::exception& exception) {
        buddy.reset();
        av::log(LogLevel::warning, "Gun buddy " + id + " on " + buddy_skin + " unavailable: " + exception.what());
    }
}

void Viewmodel::Impl::warm_appearance(const ViewmodelInput& input)
{
    // Called before publication on the model-loading worker. Fallback remains in
    // prepare() for an appearance change on an already-installed viewmodel.
    if (preserve_legacy_ambient) return;
    if (input.gun_buddy != buddy_id) {
        load_buddy(input.gun_buddy);
        // A failed preload must not suppress the original first-use attempt.
        if (!buddy) buddy_id.clear();
    }
    const auto wanted_arms = resolve_arms_pack(input);
    if (!wanted_arms.empty() && wanted_arms != loaded_arms_pack) {
        load_kayo_arms(wanted_arms);
        if (!kayo_arms) loaded_arms_pack.clear();
    }
}

void Viewmodel::Impl::prepare(const ViewmodelInput& input)
{
    if (input.gun_buddy != buddy_id) load_buddy(input.gun_buddy);
    Pose a = arms.bind;
    Pose g = gun.bind;
    const auto find_clip = [&](const char* key) -> const Clip* {
        if (active_grip < grip_variants.size()) {
            const auto& ov = grip_variants[active_grip].clips;
            if (const auto it = ov.find(key); it != ov.end()) return &it->second;
        }
        const auto it = clips.find(key);
        return it != clips.end() ? &it->second : nullptr;
    };
    const auto sample = [&](const char* key, float time, bool loop, Pose& out) {
        if (const auto* clip = find_clip(key)) {
            clip->sample(time, loop, out);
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
    const float idle_seconds = input.seconds;
    sample("gunIdle", idle_seconds, true, g);
    const Pose looping_idle = looping_gun_idle_bones.empty() ? Pose{} : g;
    if (const auto evori_it = clips.find("evoriAds"); evori_it != clips.end() && input.ads > 0.f) {
        evori_it->second.sample(std::clamp(input.ads, 0.f, 1.f) * evori_it->second.duration, false, g);
    }
    const Pose idle_gun = g;
    const Pose idle_arms_now = a;
    const auto ads = std::clamp(input.ads, 0.f, 1.f);
    zoom.update(ads, input.seconds);
    Pose ads_pose;
    if (ads > 0 && clips.contains("armsAds")) {
        ads_pose = a;
        sample("armsAds", 0, false, ads_pose);
    }
    const auto equipping = [&](const auto& clip) {
        return clip && input.equip_seconds < av::packed_equip_seconds(
            clip->tracks.duration,clip->rate,clip->equip_section_end);
    };
    const auto playing = [&](const char* arms_key, const char* gun_key, float seconds) {
        const auto active = [&](const char* name) {
            const auto* clip = find_clip(name);
            return clip && seconds < clip->duration;
        };
        return seconds >= 0 && (active(arms_key) || active(gun_key));
    };
    const bool equip_restarted = input.equip_seconds < last_equip_seconds;
    if (equip_restarted) {
        equip_ads_cut = false;
        if (input.equip_seconds >= 0.f && grip_variants.size() > 1 && forced_grip < 0) {
            active_grip = grip_rng() % grip_variants.size();
        }
    }
    const auto& cur_arm_equip = (active_grip < grip_variants.size() && grip_variants[active_grip].arm_equip)
        ? grip_variants[active_grip].arm_equip : arm_equip;
    const auto& cur_gun_equip = (active_grip < grip_variants.size() && grip_variants[active_grip].gun_equip)
        ? grip_variants[active_grip].gun_equip : gun_equip;
    const bool is_melee = input.is_melee || (!input.native_graph_frame && !graph && !locomotion);
    const bool shot_since_equip = input.fire_seconds >= 0 && input.fire_seconds <= input.equip_seconds;
    const bool inspect_since_equip = input.inspect_seconds >= 0 && input.inspect_seconds <= input.equip_seconds;
    const bool tour_intro = input.tourdeforce_initial_equip && tour_intro_ready &&
        find_clip("armsReload") && find_clip("gunReload");
    const bool equip_active = input.equip_seconds >= 0 && !shot_since_equip &&
        (tour_intro ? playing("armsReload", "gunReload", input.equip_seconds) :
                      equipping(cur_arm_equip) || equipping(cur_gun_equip));
    // ADS ends the draw pose: the sim zooms during equip, so the gun must follow the zoom into
    // the ADS placement instead of staying in the draw clip until it finishes.
    last_equip_seconds = input.equip_seconds;
    if (equip_active && ads > 0.f) equip_ads_cut = true;
    const bool equip = equip_active && !inspect_since_equip && !equip_ads_cut;
    const bool reload = input.reload_seconds >= 0 &&
        ((find_clip("armsReload") && find_clip("gunReload")) ||
         playing("armsReload", "gunReload", input.reload_seconds));
    const auto* inspect_clip = find_clip("armsInspect");
    const bool clip_inspect_loops = inspect_clip && inspect_clip->loop_start >= 0.f &&
        inspect_clip->loop_start < inspect_clip->duration;
    const bool clip_inspect = !equip && !reload && ads <= 0.f && inspect_clip &&
        input.inspect_seconds >= 0 && (clip_inspect_loops || input.inspect_seconds < inspect_clip->duration) &&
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
    const bool native_rig = input.native_graph_frame && graph && ik.wgo >= 0 && !is_melee;
    const bool native_frame = native_rig && !equip && !reload && !inspect;
    const bool native_equip = native_rig && equip;
    if (native_frame && !ads_pose.empty()) blend_pose(a, ads_pose, ads);
    // Guns with authored zoom montages (Odin, Headhunter, Tour de Force) play them in real time.
    // A later shot takes the montage slot.
    const auto zoom_montage = [&] {
        const char* suffix = zoom.zoomed ? "In" : "Out";
        const auto arm_key = std::string("armsAds") + suffix;
        const auto* arm_clip = find_clip(arm_key.c_str());
        const float t = input.seconds - zoom.started;
        if (!arm_clip || zoom.started < 0.f || t >= arm_clip->duration ||
            (input.fire_seconds >= 0.f && input.fire_seconds <= t)) return;
        const float blend = zoom.zoomed ? zoom_in_blend_out : zoom_out_blend_out;
        const float weight = blend > 0.f ? std::clamp((arm_clip->duration - t) / blend, 0.f, 1.f) : 1.f;
        auto arms_target = a;
        sample(arm_key.c_str(), t, false, arms_target);
        blend_pose(a, arms_target, weight);
        const auto gun_key = std::string("gunAds") + suffix;
        if (find_clip(gun_key.c_str())) {
            auto gun_target = g;
            sample(gun_key.c_str(), t, false, gun_target);
            blend_pose(g, gun_target, weight);
        }
    };
    if (native_frame) zoom_montage();
    const bool first_frame = last_seconds < 0.f || input.seconds < last_seconds;
    const float elapsed = input.seconds - last_seconds;
    const float dt = !first_frame
        ? std::min(0.1f, elapsed) : 0.f;
    last_seconds = input.seconds;
    const float raw_speed = std::hypot(input.forward_speed, input.right_speed);
    const float speed_mps = raw_speed > 1e-5f ? raw_speed : input.moving * input.run_speed;
    const float graph_dt = graph_state.begin_frame(first_frame ? -1.f : elapsed,
                                                  equip_restarted, input.grounded);
    if (input.warmup_seconds > 0.f) {
        // Capture aid: settle the state tracks so the first drawn frame shows the target pose.
        for (float t = 0.f; t < input.warmup_seconds; t += 1.f / 60.f) {
            graph_state.update(1.f / 60.f, speed_mps, input.run_speed, input.grounded,
                               input.crouch_alpha);
        }
    }
    graph_state.update(graph_dt, speed_mps, input.run_speed, input.grounded, input.crouch_alpha);
    const auto recoil = procedural_recoil_kick(input.fire_seconds, input.recoil_pitch,
                                               input.recoil_yaw, input.firing_error,
                                               input.fire_tick, input.left_handed,
                                               tuning.kick_distance);
    const float fallback_envelope = fallback_fire_envelope(input.fire_seconds, input.fire_burst_span,
        input.fire_burst_index > 0 ? input.fire_interval_seconds : 0.f);
    // The movement layer carries the authored jump, landing and breathing of an imported knife.
    const bool melee_layer = is_melee && locomotion;
    if (is_melee && !melee_layer) {
        melee_airborne.update(dt, input.grounded, input.vertical_speed);
    } else {
        melee_airborne.reset();
    }

    const auto moving = std::clamp(input.moving, 0.f, 1.f);
    const float mirror = input.left_handed ? -1.f : 1.f;
    const glm::vec2 aim_primary{mirror * input.aim_yaw, input.aim_pitch};
    const glm::vec2 aim_secondary{mirror * input.aim_yaw2, input.aim_pitch2};
    std::optional<WristGrip> held_grip;
    const auto remember_held_grip = [&] {
        if (!is_melee && !equip && !reload && !inspect && ik.valid()) {
            // Keep the authored grip when the weapon and arms move independently.
            const int weapon_bone = native_frame && !attach_under_wgo ? ik.wgo : attach_bone;
            Pose grip_pose;
            if (!native_frame && !ads_pose.empty()) {
                // The fallback path blends the ADS pose after locomotion.
                grip_pose = a;
                blend_pose(grip_pose, ads_pose, ads);
            }
            held_grip = sample_wrist_grip(grip_pose.empty() ? a : grip_pose, arms, ik, weapon_bone);
        }
    };
    // port: app/site/aim-ads/graph-runtime.mjs (_n.pose: locomotion weight
    // 1 - locoKickScale * kick, __aimAdsMovementGain, secondaryAlpha 1 - 0.8 zoomed) @f74986c
    const auto apply_layers = [&](const FpGraph& layer) {
        remember_held_grip();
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
    constexpr std::array combo_arms{"armsFire", "armsFire2", "armsFire3", "armsFire4",
                                    "armsFire5", "armsFire6", "armsFire7"};
    constexpr std::array combo_weapon{"gunFire", "gunFire2", "gunFire3", "gunFire4",
                                      "gunFire5", "gunFire6", "gunFire7"};
    const auto combo = input.melee_combo;
    if (is_melee && !input.fire_heavy && combo < combo_arms.size() &&
        clips.contains(combo_arms[combo])) {
        arms_fire = combo_arms[combo];
        gun_fire = combo_weapon[combo];
    }
    const bool swing = playing(arms_fire, gun_fire, input.fire_seconds);
    const auto* selected_melee = input.melee_heavy ?
        active_heavy :
        (active_attacks->empty() ? nullptr :
            &(*active_attacks)[input.melee_combo % active_attacks->size()]);
    const bool melee_swinging = !reload && !equip && !alt_fire && !melee_inspecting &&
        is_melee && selected_melee && input.fire_seconds >= 0.f &&
        input.fire_seconds < selected_melee->duration;
    float inspect_weight = 0.f;
    if (reload) {
        sample("armsReload", input.reload_seconds, false, a);
        sample("gunReload", input.reload_seconds, false, g);
    } else if (equip) {
        const float fallback_blend_out = native_equip ? action_handoff_seconds : 0.f;
        if (tour_intro) {
            sample("armsReload", input.equip_seconds, false, a);
            sample("gunReload", input.equip_seconds, false, g);
        } else if (cur_arm_equip) {
            apply_equip(a, *cur_arm_equip, input.equip_seconds, fallback_blend_out);
        }
        if (!tour_intro && cur_gun_equip) {
            apply_equip(g, *cur_gun_equip, input.equip_seconds, fallback_blend_out);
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
            const auto sample_time = av::melee::montage_time(elapsed, montage.duration,
                montage.loop_start, montage.looping);
            auto arms_target = a;
            montage.arms.sample(sample_time, false, arms_target);
            blend_pose(a, arms_target, weight);
            if (montage.gun) {
                auto gun_target = g;
                montage.gun->sample(sample_time, false, gun_target);
                blend_pose(g, gun_target, weight);
            }
        }
    } else if (inspect) {
        if (equip_active && inspect_since_equip) {
            if (cur_arm_equip) apply_equip(a, *cur_arm_equip, input.equip_seconds);
            if (cur_gun_equip) apply_equip(g, *cur_gun_equip, input.equip_seconds);
        }
        inspect_weight = av::melee::montage_weight(input.inspect_seconds,
            inspect_clip->duration, .2f, .2f, clip_inspect_loops);
        const auto sample_time = av::melee::montage_time(input.inspect_seconds,
            inspect_clip->duration, inspect_clip->loop_start, clip_inspect_loops);
        auto arms_target = a;
        auto gun_target = g;
        sample("armsInspect", sample_time, false, arms_target);
        sample("gunInspect", sample_time, false, gun_target);
        blend_pose(a, arms_target, inspect_weight);
        blend_pose(g, gun_target, inspect_weight);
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
    } else if (animated || native_frame) { // Native graph layers apply at time zero too.
        if (native_frame) {
            apply_layers(*graph);
        } else if (!locomotion && moving > 0) {
            // port: app/site/next/js/DXHU7cEs.js:17 (fe, additive walk) @f74986c
            const auto walk = clips.find("armsWalk");
            if (walk != clips.end()) {
                remember_held_grip();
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

#include <engine/render/viewmodel/viewmodel_sight_animation.inc>

    // Reload, equip and inspect also keep the look up/down aim layer. Without it the gun slides
    // in the hand when the action hands over to idle anywhere but a level view.
    glm::mat4 equip_socket_delta{1};
    if (native_equip) {
        if (!attach_under_wgo) {
            const auto authored = arms.world(a);
            const auto& wgo = authored[ik.wgo];
            if (std::abs(glm::determinant(wgo)) > 1e-8f) {
                equip_socket_delta = glm::inverse(wgo) * authored[attach_bone] * equip_socket_correction;
            }
        }
        apply_layers(*graph);
    } else if (native_rig && (reload || inspect)) {
        graph->apply(a, arms, input.seconds, moving, 0.f, aim_primary, &graph_state,
                     1.f - .6f * fallback_envelope, aim_secondary);
    } else if (!native_frame && locomotion && !is_melee && !inspect) {
        remember_held_grip();
        locomotion->apply(a, arms, input.seconds, moving, 0.f, {}, &graph_state,
                          1.f - .6f * fallback_envelope);
    }
    if (melee_layer) {
        // FP_Core_AnimGraph: movement and aim layers go over the montage slots, and only guns lean
        // or lower (GetProceduralMovementValues returns 0 for anything that is not a Gun_C).
        const auto muted = [&](const char* name, float seconds, float weight) {
            const auto mute = layer_mutes.find(name);
            return mute == layer_mutes.end() ? glm::vec2{} : weight * glm::vec2{
                LayerMute::at(mute->second.additive, seconds, mute->second.duration),
                LayerMute::at(mute->second.spring, seconds, mute->second.duration)};
        };
        const auto mute = equip ? muted("equip", input.equip_seconds, 1.f)
            : inspect ? muted("armsInspect", input.inspect_seconds, inspect_weight)
            : swing ? muted(arms_fire, input.fire_seconds, 1.f) : glm::vec2{};
        locomotion->apply(a, arms, input.seconds, moving, 0.f, aim_primary, &graph_state,
                          1.f - mute.x, aim_secondary, 1.f - mute.y, 1.f - mute.y);
    }
    const float slot_ads = equip || reload || (!native_frame && ads_pose.empty()) ? 0.f : ads;
    if (!native_frame && slot_ads > 0) {
        // The aimed pose replaces the hip pose, not the shot: the fire clip carries over.
        auto aimed = ads_pose;
        if (!is_melee && !inspect && playing("armsFire", "gunFire", input.fire_seconds)) {
            if (const auto* own = find_clip("armsAdsFire"); own && input.fire_seconds < own->duration) {
                sample("armsAdsFire", fire_time("armsAdsFire"), false, aimed);
                if (find_clip("gunAdsFire")) {
                    auto aimed_gun = g;
                    sample("gunAdsFire", fire_time("gunAdsFire"), false, aimed_gun);
                    blend_pose(g, aimed_gun, slot_ads);
                }
            } else {
                auto fired = idle_arms_now;
                sample("armsFire", fire_time("armsFire"), false, fired);
                if (full_pose_arms_fire) aimed = std::move(fired);
                else add_fire_delta(aimed, idle_arms_now, fired);
            }
        }
        blend_pose(a, aimed, slot_ads);
    }
    if (!native_frame && !equip && !reload && !inspect) zoom_montage();

    glm::mat4 rig_motion{1};
    if (native_frame || native_equip) {
        const auto lean = procedural_lean(input.forward_speed, input.right_speed,
                                          input.left_handed, input.zoomable);
        const auto lower = procedural_lower(speed_mps, input.run_speed, input.zoomable, ads);
        apply_wgo_procedural(a, arms, ik, lean, lower, recoil, ads,
                             held_grip ? &*held_grip : nullptr);
    } else if (!is_melee) {
        if (held_grip) apply_wgo_procedural(a, arms, ik, {}, {}, {}, ads, &*held_grip);
        const auto lean = locomotion ? procedural_lean(input.forward_speed, input.right_speed,
            input.left_handed, input.zoomable) : ProceduralOffset{};
        // Ft and qt use the upstream movement table's unscaled run speed (DXHU7cEs.js:22 @91eb5be).
        const auto lower = locomotion ? procedural_lower(speed_mps, 6.75f, input.zoomable,
            0.f) : ProceduralOffset{};
        rig_motion = fallback_rig_motion(movement_pivot, punch_pivot, lean, lower, 1.f - ads,
                                         fallback_envelope, input.fire_burst_index);
    }
    const auto clip_seconds = [](const std::optional<PackedClip>& clip) {
        return clip ? av::packed_equip_seconds(clip->tracks.duration,clip->rate,clip->equip_section_end) : 0.f;
    };
    const float equip_duration = tour_intro ?
        std::max(find_clip("armsReload")->duration, find_clip("gunReload")->duration) :
        std::max(clip_seconds(cur_arm_equip), clip_seconds(cur_gun_equip));
    const bool active_gunfire = !is_melee && input.fire_seconds >= 0.f &&
        (recoil.kick_alpha > 0.f || fallback_envelope > 0.f);
    EvaluatedPose pose;
    pose.acting = equip || reload || inspect || melee_swinging || (is_melee && swing);
    using Action = vfx::Frame::Action;
    pose.action = equip ? Action::equip : reload ? Action::reload : inspect ? Action::inspect : Action::none;
    pose.idle = !pose.acting && !swing && !gun_firing && !active_gunfire;
    // The action and idle paths can use different poses, motion and gun parents.
    // Preserve the final action frame after locomotion and IK, then fade into live idle.
    using Phase = ReloadBlend::Phase;
    const bool resume_idle = pose.idle && !first_frame && !equip_restarted &&
        ads <= 0.f && input.warmup_seconds <= 0.f;
    const bool authored_action = reload || (equip && !native_equip) || clip_inspect;
    idle_handoff.update(input.seconds, authored_action ? Phase::reload :
        (resume_idle ? Phase::idle : Phase::interrupt), a, g, rig_motion);
    if (effects) {
        // Animated idle bones (orb and turbine) keep looping through the entire fade.
        for (const auto& name : effects->idle_bones()) {
            if (const auto bone = gun.index(name); bone >= 0) {
                g[static_cast<std::size_t>(bone)] = idle_gun[static_cast<std::size_t>(bone)];
            }
        }
    }
    for (const int bone : looping_gun_idle_bones) {
        g[static_cast<std::size_t>(bone)] = looping_idle[static_cast<std::size_t>(bone)];
    }
    if (pose.idle && equip_duration > 0.f && input.equip_seconds >= equip_duration &&
        !shot_since_equip) {
        pose.post_equip_seconds = input.equip_seconds - equip_duration;
    }
    const float breath_target = pose.idle && !melee_layer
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
    pose.inspect_seconds = inspect || (!inspect_clip && !active_inspect) ? input.inspect_seconds : -1.f;
    if (melee_inspecting) {
        pose.inspect_progress = av::melee::montage_time(input.inspect_seconds,
            active_inspect->duration, active_inspect->loop_start, active_inspect->looping) /
            active_inspect->duration;
    } else if (clip_inspect) {
        pose.inspect_progress = av::melee::montage_time(input.inspect_seconds,
            inspect_clip->duration, inspect_clip->loop_start, clip_inspect_loops) /
            inspect_clip->duration;
    }
    if (recon_grip) {
        auto& rg = *recon_grip;
        const float r_dt = (rg.last_time < 0.f || input.seconds < rg.last_time)
            ? 0.f : std::min(0.05f, input.seconds - rg.last_time);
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
        rg.last_time = input.seconds;
    }
    const auto wanted_arms = resolve_arms_pack(input);
    if (!wanted_arms.empty() && wanted_arms != loaded_arms_pack) {
        load_kayo_arms(wanted_arms);
    }
    if (!wanted_arms.empty() && kayo_arms) {
        auto ka_pose = remap_arm_pose(kayo_arms->rig, arms, a, kayo_bone_map);
        if (kayo_arms->accessory_idle) kayo_arms->accessory_idle->sample(input.seconds, true, ka_pose);
        pose_ability(input, kayo_arms->rig, ka_pose, pose);
        pose.kaw = kayo_arms->rig.world(ka_pose);
    } else {
        pose_ability(input, arms, a, pose);
    }
    pose.aw = arms.world(a);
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
    if (input.preview) {
        if (const int spare = gun.index("Magazine_Extra"); spare >= 0) g[spare].scale = glm::vec3{0};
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
    // A packed ADS pose can use the same procedural kick without a first-person graph.
    const bool fallback_ads = !input.capture_legacy_ads && input.native_graph_frame &&
        input.zoomable && !is_melee && !ads_pose.empty() && !equip && !reload && !inspect;
    if ((native_frame || fallback_ads) && ads > 1e-5f) {
        // DXHU7cEs.js __aimPlacement: the gun turns toward where the bullet goes and kicks back.
        const auto& placement_tuning = input.capture_legacy_ads ? legacy_tuning : tuning;
        pose.mount = ads_placement(placement_tuning, {ads, input.recoil_pitch, input.recoil_yaw,
            input.cam_recoil_pitch, input.cam_recoil_yaw, input.cam_follow_pitch,
            input.cam_follow_yaw, input.zoom_scale, input.fire_seconds,
            input.fire_cycle_seconds}) * pose.mount;
    }
    const auto& socket = pose.aw[static_cast<std::size_t>(attach_bone)];
    auto parent = socket;
    if (native_equip && !attach_under_wgo) {
        // Preserve the draw socket's animation with the same neutral placement as idle.
        parent = pose.aw[static_cast<std::size_t>(ik.wgo)] * equip_socket_delta;
    } else if (native_frame && !attach_under_wgo) {
        parent = idle_handoff.blend_socket(pose.aw[static_cast<std::size_t>(ik.wgo)], socket);
    }
    pose.gun_mount = input.preview ? input.preview->model_to_view : pose.mount * parent * attachment;
    if (skin_fx && !ads_pose.empty() && !pose.gw.empty()) {
        const auto rest = glm::scale(glm::mat4{1}, glm::vec3{input.left_handed ? -1.f : 1.f, 1, 1}) *
            glm::translate(glm::mat4{1}, {ads_x, ads_y, 0}) * camera *
            arms.world(ads_pose)[static_cast<std::size_t>(attach_bone)] * attachment *
            gun.world(idle_gun).front();
        if (std::abs(glm::determinant(rest)) > 1e-8f) {
            pose.sight_motion = pose.gun_mount * pose.gw.front() * glm::inverse(rest);
        }
    }
    pose.ads = ads;
    if (pose.ability) {
        // Ability hands sit at the hip placement: no aim, recoil, breathing or item motion.
        pose.mount = glm::scale(glm::mat4{1}, glm::vec3{input.left_handed ? -1.f : 1.f, 1, 1}) *
            glm::translate(glm::mat4{1}, {0.f, hip_y, 0.f}) * camera;
    }
    if (sight) {
        if (first_frame) sight_open = {}; // A reused gun must not carry the last run's sight.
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
        if (const auto target_bone = sight->rig.index("ScopeTarget"); target_bone >= 0) {
            auto target = pose.gun_mount * pose.gw[static_cast<std::size_t>(sight->socket)] *
                glm::translate(glm::mat4{1}, {0.f, 0.f, sight->route.mount_z}) *
                pose.sw[static_cast<std::size_t>(target_bone)][3];
            pose.sight_target = std::array{target.x, target.y, target.z};
        }
    }
    if (!pose.kaw.empty() && !arm_accessories.empty()) animate_arm_accessories(input, pose.mount, pose.kaw);
    else accessory_lifecycle.active = false;
    pose.visual_kunai = visual_kunai;
    {
        const bool agent = !pose.kaw.empty();
        const Rig& hands_rig = agent ? kayo_arms->rig : arms;
        report_ability_notifies(input, hands_rig, pose);
    }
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
    if (pose.ability) {
        pose.sight_visible = false;
        pose.sight_open = false;
        muzzle_view_pos_.reset();
        gun_bone_view_positions_.clear();
    }
    if (!pose.ability && buddy && buddy_mount && !input.is_melee && buddy_parent >= 0 &&
        static_cast<std::size_t>(buddy_parent) < pose.gw.size()) {
        const auto ring = pose.gun_mount * pose.gw[static_cast<std::size_t>(buddy_parent)] *
                          buddy_socket_local * buddy_ring_bind;
        const auto& cam = input.world_camera;
        const glm::vec3 right{std::cos(cam.yaw), 0, -std::sin(cam.yaw)};
        const auto f = map_forward(cam.yaw, cam.pitch);
        const glm::vec3 forward{f[0], f[1], f[2]};
        const glm::mat3 camera_basis{right, glm::cross(right, forward), -forward};
        const auto camera_to_world = camera_basis *
            glm::mat3_cast(glm::angleAxis(-cam.roll, glm::vec3{0, 0, 1}));
        const glm::dvec3 eye{cam.eye[0], cam.eye[1], cam.eye[2]};
        const auto x = camera_to_world * glm::vec3(ring[0]) * (input.left_handed ? -1.f : 1.f);
        const auto z = glm::normalize(camera_to_world * glm::vec3(ring[2]));
        const auto y = glm::normalize(glm::cross(z, x));
        const auto rotation = glm::normalize(glm::quat_cast(glm::mat3{glm::cross(y, z), y, z}));
        const vm::PendulumMount mount{eye + glm::dvec3(camera_to_world * glm::vec3(ring[3])), rotation};
        // Match the drill camera's cutoff for a discontinuous player position.
        constexpr double camera_cut_metres = 1.5;
        const bool reset = input.equip_seconds < buddy_equip || input.round_start_seconds < buddy_round ||
                           (input.spawn_protected && !buddy_spawn) || input.left_handed != buddy_left ||
                           glm::distance(eye, buddy_eye) > camera_cut_metres;
        constexpr glm::vec3 gravity{0, -9.80665f, 0};
        auto angles = buddy_body.center > 0
            ? vm::step_pendulum(buddy_motion, buddy_body, mount, input.buddy_seconds, gravity, reset)
            : vm::pendulum_rest(buddy_body, rotation, gravity);
        if (input.left_handed) angles.y = -angles.y;
        pose.buddy_rotation = vm::pendulum_rotation(angles);
        buddy_eye = eye;
        buddy_equip = input.equip_seconds;
        buddy_round = input.round_start_seconds;
        buddy_spawn = input.spawn_protected;
        buddy_left = input.left_handed;
    } else {
        buddy_motion = {};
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
        const auto& pulse = group.material.emission_pulse;
        const float beat = std::clamp(std::sin(input.seconds * glm::two_pi<float>() * pulse.y) + 1.f, 0.f, 1.f);
        emission = {glm::vec3(emission) * std::lerp(1.f, pulse.x, beat), emission.w};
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
    const float fov_aspect = input.preview ? aspect : std::min(aspect, reference_aspect);
    const auto vertical = 2 * std::atan(std::tan(fov * .5f) / fov_aspect);
    Palette palette{};
    const auto upload_pose = [&] {
        context->UpdateSubresource(pose_buffer.Get(), 0, nullptr, palette.data(), 0, 0);
    };
    Constants cb{};
    cb.projection = glm::perspectiveRH_ZO(vertical, aspect, .01f, input.preview ? 15.f : 20.f);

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
    const auto bind_model_constants = [&] {
        context->VSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->VSSetConstantBuffers(2, 1, pose_buffer.GetAddressOf());
        context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
    };
    bind_model_constants();
    const std::array<ID3D11SamplerState*, 3> samplers{
        input.valorant_lighting ? valorant_sampler.Get() : sampler.Get(),
        input.valorant_lighting ? valorant_clamped.Get() : clamped.Get(),
        input.valorant_lighting ? input.map_lighting.shadow_sampler : nullptr};
    context->PSSetSamplers(0, 3, samplers.data());
    ID3D11ShaderResourceView* shadow_srv =
        input.valorant_lighting ? input.map_lighting.shadow_view : nullptr;
    context->PSSetShaderResources(6, 1, &shadow_srv);
#include <engine/render/viewmodel/viewmodel_arm_shading.inc>

    const auto model_depth = [&](bool transparent) {
        return muzzle_mask ? (transparent ? muzzle_mask_alpha.Get() : muzzle_mask.Get())
                      : (transparent ? blend_depth.Get() : nullptr);
    };
#include <engine/render/viewmodel/viewmodel_material_effect_bind.inc>

    const bool custom_arms_active = kayo_arms && !kaw.empty() && !resolve_arms_pack(input).empty();
    const bool hide_equippable = pose.ability != nullptr;
    const auto one_sided = input.left_handed ? raster_cull_back_mirrored.Get() : raster_cull_back.Get();
    auto* active_raster = raster.Get();
    const auto set_viewmodel_raster = [&](ID3D11RasterizerState* state) {
        if (state != active_raster) {
            context->RSSetState(state);
            active_raster = state;
        }
    };
    vm::MeshPaletteState mesh_palette;
    const auto draw_mesh = [&](const Mesh& m) {
        if (input.preview && (m.arms || m.packed_spare_magazine)) return;
        if (hide_equippable && !m.arms) return;
        const bool use_kayo = m.arms && custom_arms_active;
        const auto& active_mesh = use_kayo ? kayo_arms->mesh : m;
        const auto& rig = use_kayo ? kayo_arms->rig : (m.arms ? arms : gun);
        const auto& world = use_kayo ? kaw : (m.arms ? aw : gw);
        const auto& origin = m.arms ? mount : gun_mount;
        auto kind = use_kayo ? vm::MeshPaletteKind::custom_arms
                            : m.arms ? vm::MeshPaletteKind::arms : vm::MeshPaletteKind::gun;
        if (mesh_palette.needs_upload(kind) || preserve_legacy_ambient) {
            for (std::size_t i = 0; i < world.size(); ++i) {
                palette[i] = origin * world[i] * rig.inverse[i];
            }
            upload_pose();
        }
        const UINT stride = sizeof(Vertex);
        const UINT offset = 0;
        context->IASetVertexBuffers(0, 1, active_mesh.vertices.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(active_mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
        for (const auto& group : active_mesh.groups) {
            if (input.preview && input.preview->only_section &&
                group.first != *input.preview->only_section) continue;
            set_viewmodel_raster(group.material.cull_back_faces ? one_sided : raster.Get());
            const auto transparent = group.material.transparent;
            context->OMSetBlendState(transparent
                    ? (group.material.additive ? alpha_additive_blend.Get() : blend.Get())
                    : nullptr,
                nullptr, UINT_MAX);
            context->OMSetDepthStencilState(model_depth(transparent), 1);
            cb.tint = group.material.tint;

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
        set_viewmodel_raster(raster.Get());
    };
    for (const auto& m : meshes) draw_mesh(m);
    if (const auto* set = static_cast<const AbilitySet*>(pose.ability);
        set && set->prop && !pose.prop.empty()) {
        mesh_palette.invalidate(); // The prop overwrites the shared pose buffer before a later grip mesh.
        for (std::size_t i = 0; i < pose.prop.size() && i < palette.size(); ++i) {
            palette[i] = pose.prop_mount * pose.prop[i] * set->prop_rig.inverse[i];
        }
        upload_pose();
        const UINT stride = sizeof(Vertex), offset = 0;
        context->IASetVertexBuffers(0, 1, set->prop->vertices.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(set->prop->indices.Get(), DXGI_FORMAT_R16_UINT, 0);
        const Mesh& active_mesh = *set->prop;
        for (const auto& group : set->prop->groups) {
            context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
            context->OMSetDepthStencilState(model_depth(false), 1);
            cb.tint = group.material.tint;
            apply_arm_tint_and_mask(*set->prop, group);
            bind_material_effects(group.material, -1);
            context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
            const auto& bound = input.valorant_lighting ? group.material.valorant_textures
                                                        : group.material.textures;
            context->PSSetShaderResources(0, 6, bound.data());
            ID3D11ShaderResourceView* no_skin[2]{};
            context->PSSetShaderResources(8, 2, no_skin);
            context->DrawIndexed(group.count, group.first, 0);
        }
    }
    if (!hide_equippable && active_grip < grip_variants.size() && grip_variants[active_grip].attachment) {
        draw_mesh(*grip_variants[active_grip].attachment);
    }
    if (!hide_equippable && buddy && buddy_mount && !input.is_melee && buddy_parent >= 0 &&
        static_cast<std::size_t>(buddy_parent) < gw.size()) {
        const auto origin = gun_mount * gw[static_cast<std::size_t>(buddy_parent)] * buddy_socket_local;
        const auto& mount = *buddy_mount;
        auto mount_pose = mount.rig.bind;
        auto mount_world = mount.rig.world(mount_pose);
        mount_pose[static_cast<std::size_t>(buddy_ring)].rotation *= pose.buddy_rotation;
        mount_world = mount.rig.world(mount_pose);
        const auto draw_buddy = [&](const GunBuddy& bd, const glm::mat4& parent,
                                    const std::vector<glm::mat4>& world) {
            for (std::size_t i = 0; i < world.size(); ++i) palette[i] = parent * world[i] * bd.rig.inverse[i];
            upload_pose();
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
                cb.glow_mask = group.material.glow_mask;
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
                bind_material_effects(group.material, buddy_parent);
                context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
                const auto& textures = input.valorant_lighting ? group.material.valorant_textures : group.material.textures;
                context->PSSetShaderResources(0, 6, textures.data());
                ID3D11ShaderResourceView* no_skin[2]{};
                context->PSSetShaderResources(8, 2, no_skin);
                context->DrawIndexed(group.count, group.first, 0);
            }
        };
        draw_buddy(mount, origin, mount_world);
        draw_buddy(*buddy, origin * mount_world[static_cast<std::size_t>(buddy_ring)],
                   buddy->rig.world(buddy->rig.bind));
    }
    if (!hide_equippable && buddy && !input.is_melee && mj_socket >= 0 &&
        static_cast<std::size_t>(mj_socket) < gun.parents.size() &&
        static_cast<std::size_t>(mj_socket) < gw.size() &&
        std::ranges::any_of(meshes, [](const Mesh& mesh) { return !mesh.arms; })) {
        const auto& bd = *buddy;
        const auto count = bd.rig.bind.size();
        const int parent = gun.parents[static_cast<std::size_t>(mj_socket)];
        if (count > 0 && count <= palette.size() && bd.rig.inverse.size() == count &&
            bd.rig.parents.size() == count && (parent < 0 || static_cast<std::size_t>(parent) < gw.size())) {
            const auto parent_world = parent >= 0 ? gw[static_cast<std::size_t>(parent)] : glm::mat4{1};
            const auto origin = gun_mount * parent_world * mj_socket_local * bd.offset;
            auto bpose = bd.rig.bind;
            bpose[0].rotation *= glm::angleAxis(std::sin(input.seconds * 1.6f) * .06f, glm::vec3{1, 0, 0});
            if (count > 2 && midnight_style < 0) bpose[2].rotation *= glm::angleAxis(input.seconds, glm::vec3{0, 0, 1});
            const auto world = bd.rig.world(bpose);
            for (std::size_t i = 0; i < count; ++i) palette[i] = origin * world[i] * bd.rig.inverse[i];
            upload_pose();

            static const bool midnight_loop = std::getenv("AIMVAL_MIDNIGHT_LOOP") != nullptr &&
                std::string_view(std::getenv("AIMVAL_MIDNIGHT_LOOP")) != "0";
            auto eval_curve = [](float f, const std::array<float, 18>& vals) -> float {
                static constexpr std::array<float, 18> knots{1,24,48,60,75,90,105,120,135,146,147,160,180,204,205,220,240,264};
                if (f <= knots.front()) return vals.front();
                if (f >= knots.back()) return vals.back();
                for (std::size_t k = 0; k + 1 < knots.size(); ++k) {
                    if (f <= knots[k + 1]) {
                        if (k == 9 || k == 13) return vals[k];
                        const float u = (f - knots[k]) / (knots[k + 1] - knots[k]);
                        return vals[k] + (vals[k + 1] - vals[k]) * u;
                    }
                }
                return vals.back();
            };
            static constexpr std::array<float, 18> kFill{-4.4f,-4.4f,-1.732f,-1.452f,-0.343f,0.113f,0.92f,3.816f,4.2f,4.2f,4.2f,4.2f,4.2f,4.2f,4.2f,4.2f,4.2f,4.2f};
            static constexpr std::array<float, 18> kStreak{0,0,0,0,0,0,0.913f,0,0,0,0,0,0,0,0,0,0,0};
            static constexpr std::array<float, 18> kCrack{0,0,0,0,0,0.005f,0.45f,0.807f,0.95f,1,1,1,1,1,1,1,1,1};
            static constexpr std::array<float, 18> kGlow{1,1,1,1,1,1,1,1,1.543f,1.5f,1,1,1,1,1,1,1,1};
            static constexpr std::array<float, 18> kObs{0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1};
            static constexpr std::array<float, 18> kCore{0,0,0,0,0,0,0,0,0,0,0,0,0,0,1.5f,0.789f,1.191f,0.752f};
            static constexpr std::array<float, 18> kBoil{1,1.098f,1.264f,1.3f,1.55f,1.734f,1.978f,2.575f,3.127f,3.4f,3.392f,3.025f,1.903f,1.002f,1,1,1,1};
            static constexpr std::array<float, 18> kTime{0.022f,0.582f,1.352f,1.997f,2.952f,4.073f,5.656f,7.632f,9.824f,11.407f,11.567f,13.521f,15.622f,16.557f,16.577f,16.877f,17.277f,17.757f};

            float mn_frame = 1.f, mn_fill = -4.4f, mn_streak = 0.f, mn_crack = 0.f, mn_glow = 1.f;
            float mn_obs = 0.f, mn_core = 0.f, mn_boil = 1.f, mn_time = input.seconds * 1.4f;
            float mn_shatter_u = 0.f, mn_crimson_flash = 0.f, mn_rebirth_flash = 0.f;
            if (midnight_style >= 3) {
                mn_frame = 220.f; mn_fill = 4.2f; mn_obs = 1.f;
                mn_core = 0.95f + 0.30f * std::sin(input.seconds * 2.4f);
            } else if (midnight_style == 2) {
                mn_frame = 136.f; mn_fill = 4.2f; mn_crack = 0.95f; mn_glow = 1.54f; mn_boil = 3.15f;
            } else if (midnight_style == 0) {
                const auto eliminations = input.kill_count;
                const bool timeline_mode = midnight_loop ||
                    (eliminations == 0 && input.inspect_seconds >= 0.f && input.inspect_seconds < 11.5f);
                if (timeline_mode) {
                    mn_frame = midnight_loop ? (1.f + std::fmod(std::max(0.f, input.seconds) * 24.f, 264.f))
                                             : std::min(264.f, 1.f + input.inspect_seconds * 24.f);
                    mn_fill = eval_curve(mn_frame, kFill); mn_streak = eval_curve(mn_frame, kStreak);
                    mn_crack = eval_curve(mn_frame, kCrack); mn_glow = eval_curve(mn_frame, kGlow);
                    mn_obs = eval_curve(mn_frame, kObs); mn_core = eval_curve(mn_frame, kCore);
                    mn_boil = eval_curve(mn_frame, kBoil); mn_time = eval_curve(mn_frame, kTime);
                    mn_shatter_u = (mn_frame >= 147.f && mn_frame < 205.f) ? std::clamp((mn_frame - 147.f) / 57.f, 0.f, 1.f) : 0.f;
                    mn_crimson_flash = (mn_frame >= 147.f && mn_frame < 157.f) ? (1.f - (mn_frame - 147.f) / 10.f) : 0.f;
                    mn_rebirth_flash = (mn_frame >= 205.f && mn_frame < 216.f) ? (1.f - (mn_frame - 205.f) / 11.f) : 0.f;
                } else if (eliminations >= 1 && eliminations <= 4) {
                    const float dt = input.kill_seconds >= 0.f ? input.kill_seconds : 1.f;
                    const float ease = std::clamp(dt / 0.45f, 0.f, 1.f);
                    const float smooth = ease * ease * (3.f - 2.f * ease);
                    static constexpr std::array<float, 5> kKillFill{-4.4f, -1.75f, -0.35f, 0.95f, 4.20f};
                    static constexpr std::array<float, 4> kKillCrack{0.0f, 0.14f, 0.55f, 0.95f};
                    static constexpr std::array<float, 4> kKillGlow{1.0f, 1.12f, 1.30f, 1.54f};
                    static constexpr std::array<float, 4> kKillBoil{1.25f, 1.65f, 2.30f, 3.15f};
                    const auto kidx = static_cast<std::size_t>(eliminations);
                    mn_frame = 40.f + static_cast<float>(eliminations) * 24.f;
                    mn_fill = kKillFill[kidx - 1] + (kKillFill[kidx] - kKillFill[kidx - 1]) * smooth;
                    const auto idx = static_cast<std::size_t>(eliminations - 1);
                    mn_crack = kKillCrack[idx];
                    mn_glow = kKillGlow[idx];
                    mn_boil = kKillBoil[idx];
                    mn_streak = (eliminations == 3 && dt < 0.7f) ? (1.f - dt / 0.7f) * 0.9f : 0.f;
                } else if (eliminations == 5) {
                    
                    const float dt = input.kill_seconds >= 0.f ? input.kill_seconds : 3.f;
                    mn_frame = std::min(204.f, 147.f + dt * 24.f);
                    mn_fill = 4.2f; mn_crack = 1.f; mn_glow = 1.5f; mn_boil = 3.2f;
                    mn_shatter_u = std::clamp(dt / 2.35f, 0.f, 1.f);
                    mn_crimson_flash = dt < 0.42f ? (1.f - dt / 0.42f) : 0.f;
                } else if (eliminations >= 6) {
                    
                    const float dt = input.kill_seconds >= 0.f ? input.kill_seconds : 2.f;
                    mn_frame = 220.f; mn_fill = 4.2f; mn_obs = 1.f; mn_boil = 1.f;
                    mn_core = 0.95f + 0.30f * std::sin(input.seconds * 2.4f);
                    mn_rebirth_flash = (eliminations == 6 && dt < 0.55f) ? (1.f - dt / 0.55f) : 0.f;
                }
            }

            const UINT stride = sizeof(Vertex), offset = 0;
            context->IASetVertexBuffers(0, 1, bd.mesh.vertices.GetAddressOf(), &stride, &offset);
            context->IASetIndexBuffer(bd.mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
            context->PSSetShader(ps.Get(), nullptr, 0);
            for (std::size_t gi = 0; gi < bd.mesh.groups.size(); ++gi) {
                const auto& group = bd.mesh.groups[gi];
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
                if (midnight_style >= 0) {
                    const float pid = gi < midnight_part_ids.size() ? midnight_part_ids[gi] : 0.f;
                    cb.mn_state = {-1.f, pid, mn_frame, input.seconds};
                    cb.mn_action = {mn_fill, mn_crack, mn_glow, mn_obs};
                    cb.mn_times = {mn_streak, mn_core, mn_boil, mn_time};
                    cb.mn_event = {midnight_z_range.x, midnight_z_range.y, mn_shatter_u, mn_rebirth_flash};
                    cb.mn_shots = {midnight_heart_center.x, midnight_heart_center.y, midnight_heart_center.z, mn_crimson_flash};
                } else {
                    cb.mn_state = glm::vec4{0};
                }
                bind_material_effects(group.material, mj_socket);
                context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
                const auto& textures = input.valorant_lighting ? group.material.valorant_textures : group.material.textures;
                context->PSSetShaderResources(0, 6, textures.data());
                ID3D11ShaderResourceView* no_skin[2]{};
                context->PSSetShaderResources(8, 2, no_skin);
                context->DrawIndexed(group.count, group.first, 0);
            }
            if ((midnight_style == 0 || midnight_style == 4) && mn_obs > 0.5f) {
                context->OMSetBlendState(blend.Get(), nullptr, UINT_MAX);
                context->OMSetDepthStencilState(model_depth(true), 1);
                cb.mn_state = {-2.f, mn_rebirth_flash, 0.f, input.seconds};
                cb.mn_shots = {midnight_heart_center.x, midnight_heart_center.y, midnight_heart_center.z, 0.f};
                context->UpdateSubresource(constants.Get(), 0, nullptr, &cb, 0, 0);
                context->Draw(6, 0);
            }
            cb.mn_state = cb.mn_action = cb.mn_times = cb.mn_event = cb.mn_shots = glm::vec4{0};
        }
    }
    // Collection sights: the device hangs off the gun's Reflex socket and folds with ADS.
    // port: app/site/next/js/DXHU7cEs.js:35,182 and device-runtime.mjs:4 @91eb5be
    const bool draw_reticle = sight && sight->route.reticle && pose.sight_open &&
                              !authored_ads_reticle;
    if (sight && (pose.sight_visible || draw_reticle) && !pose.sw.empty() &&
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
        const auto palette_count = std::min(pose.sw.size(), palette.size());
        for (std::size_t i = 0; i < palette_count; ++i) {
            palette[i] = device_world * pose.sw[i] * sight->rig.inverse[i];
        }
        bool sight_pose_dirty = true;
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
            if (sight_pose_dirty) {
                upload_pose();
                sight_pose_dirty = false;
            }
            if (emissive_pass) {
                context->PSSetShader(shader ? shader : emissive_ps.Get(), nullptr, 0);
                context->OMSetBlendState(state ? state : blend.Get(), nullptr, UINT_MAX);
                context->OMSetDepthStencilState(blend_depth.Get(), 0);
                cb.emissive = {group.material.emissive.x, group.material.emissive.y,
                               group.material.emissive.z,
                               shader ? group.material.emissive.w : 0.f};
            } else {
                context->PSSetShader(ps.Get(), nullptr, 0);
                context->OMSetBlendState(group.material.transparent
                    ? (group.material.additive ? alpha_additive_blend.Get() : blend.Get()) : nullptr,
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
            const auto& bound_skin = input.valorant_lighting
                ? group.material.valorant_skin_textures : group.material.skin_textures;
            context->PSSetShaderResources(8, 2, bound_skin.data());
            context->DrawIndexed(group.count, group.first, 0);
        };
        if (pose.sight_visible && !sight->body.groups.empty()) {
            bind_sight(sight->body);
            for (const auto& group : sight->body.groups) {
                draw_group(group, false);
            }
        }
        if (pose.sight_visible && !sight->glow.groups.empty()) {
            bind_sight(sight->glow);
            for (const auto& group : sight->glow.groups) {
                draw_group(group, true,
                           sight->tritium_mark ? red_dot_sight_ps.Get() : nullptr);
            }
        }
        // The ring fades in over .12 s, .15 s after the sight starts to open.
        const float ring_fade = pose.sight_open
            ? std::clamp((input.seconds - sight_open.open_at - .15f) / .12f, 0.f, 1.f) : 0.f;
        const auto lens = static_cast<std::size_t>(sight->rig.index("Lens"));
        if (draw_reticle && lens < palette_count &&
            (!sight->reticle.groups.empty() || (!sight->ring.groups.empty() && ring_fade > 0.f))) {
            // Both planes are already in Lens space.
            const auto saved = palette[lens];
            palette[lens] = device_world * pose.sw[lens];
            sight_pose_dirty = true;
            if (!sight->reticle.groups.empty()) {
                bind_sight(sight->reticle);
                for (const auto& group : sight->reticle.groups) {
                    draw_group(group, true, nullptr, alpha_additive_blend.Get());
                }
            }
            if (!sight->ring.groups.empty() && ring_fade > 0.f) {
                bind_sight(sight->ring);
                for (const auto& group : sight->ring.groups) {
                    auto faded = group;
                    faded.material.emissive.w = ring_fade;
                    draw_group(faded, true, ring_ps.Get());
                }
            }
            sight_pose_dirty = true;
            palette[lens] = saved;
        }
        // Gaia crystal reticle and wing projectors fade in over .25 s after the aim opens,
        // and Primordium's fiery Lens reticle fades in over .08 s after its emitter delay.
        if (draw_reticle && !sight->effects.empty()) {
            const float elapsed = sight_open.open_at >= 0.f
                ? std::max(0.f, input.seconds - sight_open.open_at) : 0.f;
            const float gaia = av::sight::gaia_fade(sight_open.open_at, input.seconds);
            for (const auto& effect : sight->effects) {
                const auto bone = static_cast<std::size_t>(effect.bone);
                if (bone >= pose.sw.size() || bone >= palette.size()) {
                    continue;
                }
                float fade = gaia;
                if (effect.primordium) {
                    const float local = elapsed - effect.delay;
                    const bool ended = effect.loops == 1 && effect.lifetime > 0.f &&
                        local >= effect.lifetime;
                    fade = !ended ? std::clamp(local / .08f, 0.f, 1.f) : 0.f;
                } else if (effect.red_dot) {
                    const float local = elapsed - effect.delay;
                    fade = local >= 0.f && (effect.lifetime <= 0.f || local < effect.lifetime)
                        ? 1.f : 0.f;
                }
                if (fade <= 0.f) {
                    continue;
                }
                const auto saved = palette[bone];
                sight_pose_dirty = true;
                palette[bone] = device_world * pose.sw[bone];
                const float age = effect.lifetime > 0.f ? (elapsed - effect.delay) / effect.lifetime : 1.f;
                if (effect.grow_rate > 0.f) {
                    const auto scale = glm::mix(effect.grow_from, glm::vec3{1.f},
                                                std::clamp(age * effect.grow_rate, 0.f, 1.f));
                    palette[bone] = palette[bone] * effect.frame * glm::scale(glm::mat4{1.f}, scale) *
                        glm::inverse(effect.frame);
                }
                bind_sight(effect.mesh);
                for (const auto& group : effect.mesh.groups) {
                    auto faded = group;
                    faded.material.emissive.w = fade;
                    if (effect.primordium) {
                        draw_group(faded, true, primordium_sight_ps.Get(), blend.Get(), elapsed);
                    } else if (effect.red_dot) {
                        faded.material.emissive.w = group.material.emissive.w *
                            (effect.fade_rate > 0.f ? std::clamp(age * effect.fade_rate, 0.f, 1.f) : 1.f);
                        if (effect.lifetime > 0.f) {
                            faded.material.values.y = (elapsed - effect.delay) / effect.lifetime;
                        }
                        // The outline covers what is behind it. The beams only add light.
                        draw_group(faded, true, red_dot_sight_ps.Get(),
                                   effect.kind < .5f ? premultiplied_blend.Get() : screen_blend.Get(),
                                   elapsed);
                    } else {
                        draw_group(faded, true,
                                   effect.projector ? gaia_projector_ps.Get() : gaia_sight_ps.Get(),
                                   effect.projector ? additive_blend.Get() : premultiplied_blend.Get());
                    }
                }
                sight_pose_dirty = true;
                palette[bone] = saved;
            }
        }
        context->PSSetShader(ps.Get(), nullptr, 0);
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

void Viewmodel::warm_appearance(const ViewmodelInput& input)
{
    impl_->warm_appearance(input);
}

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

std::span<const vm::AbilityNotify> Viewmodel::ability_notifies() const
{
    return impl_->ability_notifies_;
}

std::optional<std::array<float, 16>> Viewmodel::ability_socket(std::string_view name) const
{
    return impl_->ability_socket(name);
}

std::optional<std::array<float, 16>> Viewmodel::Impl::ability_socket(std::string_view name) const
{
    const auto find = [name](const Rig& rig, const std::vector<glm::mat4>& world,
                             const glm::mat4& mount) -> std::optional<std::array<float, 16>> {
        const int bone = name.empty() ? 0 : rig.index(name);
        if (bone < 0 || static_cast<std::size_t>(bone) >= world.size()) return std::nullopt;
        const auto at = mount * world[static_cast<std::size_t>(bone)];
        std::array<float, 16> out;
        std::memcpy(out.data(), &at[0][0], sizeof out);
        return out;
    };
    if (const auto hand = find(socket_hands_rig_, socket_hands_, socket_mount_)) return hand;
    return find(socket_prop_rig_, socket_prop_, socket_prop_mount_);
}

bool Viewmodel::has_inspect() const
{
    return impl_->clips.contains("armsInspect") || impl_->melee_inspect.has_value() ||
        (impl_->naru && impl_->naru->kunai_inspect.has_value());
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
    info.visible = impl_->sight->route.mesh_visible;
    info.reticle = impl_->authored_ads_reticle || (impl_->sight->route.reticle &&
        (!impl_->sight->reticle.groups.empty() || !impl_->sight->ring.groups.empty() ||
         !impl_->sight->effects.empty()));
    info.generic_reticle = info.reticle && impl_->sight->generic_reticle && !impl_->authored_ads_reticle;
    if (const auto& pose = impl_->prepared_) {
        info.open = pose->sight_open;
        info.target_view = pose->sight_target;
        const int bone = impl_->gun.index("Sight_ScopeTarget");
        if (info.open && bone >= 0 && static_cast<std::size_t>(bone) < pose->gw.size()) {
            const auto forward = (pose->gun_mount * pose->gw[static_cast<std::size_t>(bone)])[0];
            info.baked_target_forward_view = std::array{forward.x, forward.y, forward.z};
        }
    }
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
