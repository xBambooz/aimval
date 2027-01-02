#include "agent_renderer.hpp"
#include "av/render/height_fog.hpp"
#include "av/render/upload_context.hpp"
#include "av/render/scene_target.hpp"
#include "agent_data.hpp"
#include "carried_body_pose.hpp"
#include "pose_preparation.hpp"
#include "av/render/render_mt/render_jobs.hpp"
#include "death_clips.hpp"
#include "ground_shadows.hpp"
#include "kayo_face.hpp"
#include "kayo_tints.hpp"
#include "src/map_data.hpp"

#include "av/assets/image.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/skin_family.hpp"

#include <DirectXCollision.h>
#include "../shader_bytecode.hpp"
#include "../texture_upload_cache.hpp"
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <numbers>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace av::agents {
namespace {

using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

map_detail::Lighting default_lighting()
{
    const auto empty = nlohmann::json::array();
    return map_detail::read_lighting({{"lights", empty}, {"fogs", empty}});
}

struct SceneConstants {
    XMFLOAT4X4 view_projection;
    XMFLOAT4 eye, direction, sun, sky, ground, environment_sky, environment_sun;
};

struct ActorConstants {
    glm::mat4 model;
    std::array<glm::mat4, max_bones> bones{};
    glm::vec4 options;
    glm::vec4 outline_rgb;
    glm::vec4 team_tint;
    glm::vec4 contact;
    glm::vec4 face_options{};
};

struct Geometry {
    ComPtr<ID3D11Buffer> vertex, index;
    unsigned index_count{};
};

struct Model : Geometry {
    struct Lod {
        float screen_size{}, hysteresis{};
        Geometry body, visor;
    };
    std::vector<Lod> lods;
    glm::vec3 lod_center{};
    float lod_radius{};
    ComPtr<ID3D11ShaderResourceView> albedo, orm, mask;
    std::array<std::shared_ptr<const ComPtr<ID3D11ShaderResourceView>>, 3> atlas_uploads;
    std::vector<glm::mat4> inverse_bind;
    std::optional<glm::mat4> head_effect;
    float alpha_cutoff{};
    bool double_sided{};
    bool weapon_mrs{}, weapon_separate_ao{};
};

struct Animation : BodyAnimation {
    CarriedBodyPosePolicy carried_body;
    std::shared_ptr<const BodyPoseKey> last_body_key;
    double body_key_since{};
    FaceRuntime face;
    double reload_start{-1}, equip_start{-1}, fire_start{-1};
    float last_fire_seconds{-1.f};
    std::uint64_t born{};
    const Model* lod_model{};
    std::size_t lod_level{};
    bool was_reloading{}, was_equipping{}, was_firing{}, equip_fast{}, fire_zoomed{};
    std::string weapon;
};

bool same_body_key(const std::shared_ptr<const BodyPoseKey>& a, const std::shared_ptr<const BodyPoseKey>& b)
{
    if (a == b) return true;
    if (!a || !b || a->rig != b->rig || a->bones != b->bones || a->changed != b->changed ||
        a->pose.ground != b->pose.ground) return false;
    for (std::size_t i = 0; i < a->bones; ++i) {
        if (!a->changed[i]) continue;
        const auto& left = a->pose.joints[i];
        const auto& right = b->pose.joints[i];
        if (left.translation != right.translation || left.rotation != right.rotation) return false;
    }
    return true;
}

bool stale_moving_body(Animation& state, const Instance& actor, double seconds)
{
    const bool moving = !actor.dead && !actor.rewind_pose && actor.snapshot_gait && actor.has_velocity &&
        !plant_feet(actor.grounded, {actor.velocity.x, actor.velocity.z});
    const double at = actor.gait_time >= 0 ? actor.gait_time : seconds;
    const auto& key = actor.body_newer;
    if (!moving || at < state.body_key_since || (key && !same_body_key(state.last_body_key, key)))
        state.body_key_since = at;
    if (key) state.last_body_key = key;
    // Give a fresh key time to span the interpolation window before the local gait takes over.
    return moving && (actor.body_carried_live || at - state.body_key_since >= .125);
}

void require(HRESULT status, const char* action)
{
    if (FAILED(status)) {
        throw std::runtime_error(action);
    }
}

ShaderBlob compile(const char* entry, const char* profile)
{
    static ShaderBytecode bytecode = ShaderBytecode::from_library("agent");
    return bytecode.get(entry, profile);
}

ComPtr<ID3D11Buffer> buffer(ID3D11Device* device, unsigned bytes, unsigned flag,
                            const void* contents = nullptr)
{
    const D3D11_BUFFER_DESC desc{bytes, contents ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT,
                                 flag};
    const D3D11_SUBRESOURCE_DATA data{contents};
    ComPtr<ID3D11Buffer> result;
    require(device->CreateBuffer(&desc, contents ? &data : nullptr, &result),
            "Create agent buffer");
    return result;
}

ComPtr<ID3D11ShaderResourceView> texture(ID3D11Device* device, ID3D11DeviceContext* context,
                                        const assets::Texture& input)
{
    if (input.format == assets::TextureFormat::bc7) {
        const auto format = input.srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        UINT support = 0;
        if (FAILED(device->CheckFormatSupport(format, &support)) ||
            !(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) {
            return texture(device, context, assets::decode_bc7(input));
        }
        const auto& base = input.mips.front();
        const D3D11_TEXTURE2D_DESC desc{base.width, base.height,
            static_cast<UINT>(input.mips.size()), 1, format, {1, 0},
            D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
        std::vector<D3D11_SUBRESOURCE_DATA> data;
        data.reserve(input.mips.size());
        for (const auto& mip : input.mips) {
            data.push_back({mip.bytes.data(), assets::bc7_row_pitch(mip), 0});
        }
        ComPtr<ID3D11Texture2D> image;
        ComPtr<ID3D11ShaderResourceView> view;
        require(device->CreateTexture2D(&desc, data.data(), &image), "Create BC7 agent atlas");
        require(device->CreateShaderResourceView(image.Get(), nullptr, &view), "Create BC7 agent atlas view");
        return view;
    }
    const auto& base = input.mips.front();
    const auto format = input.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    const D3D11_TEXTURE2D_DESC desc{base.width, base.height, 0, 1, format, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
        D3D11_RESOURCE_MISC_GENERATE_MIPS};
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11ShaderResourceView> view;
    require(device->CreateTexture2D(&desc, nullptr, &image), "Create agent atlas");
    require(device->CreateShaderResourceView(image.Get(), nullptr, &view), "Create agent atlas view");
    std::scoped_lock lock(av::upload_context_mutex);
    context->UpdateSubresource(image.Get(), 0, nullptr, base.bytes.data(), base.width * 4, 0);
    context->GenerateMips(view.Get());
    return view;
}

// port: app/site/next/js/CnrSARj_.js (beautified 5706-5743) @f74986c
// port: app/site/next/js/BiMsX6Xn.js (beautified 7011-7046, 8194-8195) @f74986c
std::string advance(Animation& state, const Instance& actor, double seconds, const Rig& rig,
                    std::string_view weapon)
{
    return advance_gait(state.gait, actor.position, actor.velocity, actor.has_velocity,
        actor.grounded, actor.yaw, actor.crouch, actor.motion, weapon,
        actor.ads || actor.scoped, actor.snapshot_gait, actor.born, actor.id, seconds, rig,
        actor.gait_time);
}

Geometry upload_geometry(ID3D11Device* device, std::span<const Vertex> vertices,
                         std::span<const std::uint16_t> indices)
{
    Geometry model;
    model.vertex = buffer(device, unsigned(vertices.size() * sizeof(Vertex)),
                          D3D11_BIND_VERTEX_BUFFER, vertices.data());
    model.index = buffer(device, unsigned(indices.size() * sizeof(std::uint16_t)),
                         D3D11_BIND_INDEX_BUFFER, indices.data());
    model.index_count = static_cast<unsigned>(indices.size());
    return model;
}

Model upload(ID3D11Device* device, ID3D11DeviceContext* context, Mesh mesh)
{
    Model model;
    static_cast<Geometry&>(model) = upload_geometry(device, mesh.vertices, mesh.indices);
    model.inverse_bind = std::move(mesh.inverse_bind);
    const auto atlas = [&](const assets::Texture& input) {
        return reuse_texture_upload<ComPtr<ID3D11ShaderResourceView>>(device, input, input.srgb, false,
            [&] { return texture(device, context, input); });
    };
    model.atlas_uploads[0] = atlas(mesh.albedo);
    model.albedo = *model.atlas_uploads[0];
    mesh.orm.srgb = false;
    model.atlas_uploads[1] = atlas(mesh.orm);
    model.orm = *model.atlas_uploads[1];
    model.weapon_mrs = mesh.weapon_mrs;
    model.weapon_separate_ao = mesh.weapon_separate_ao;
    if (!mesh.mask.mips.empty()) {
        model.atlas_uploads[2] = atlas(mesh.mask);
        model.mask = *model.atlas_uploads[2];
    }
    model.alpha_cutoff = mesh.alpha_cutoff;
    model.double_sided = mesh.double_sided;
    model.head_effect = mesh.head_effect;
    return model;
}

void draw_geometry(ID3D11DeviceContext* context, const Geometry& geometry)
{
    constexpr UINT stride = sizeof(Vertex), offset = 0;
    context->IASetVertexBuffers(0, 1, geometry.vertex.GetAddressOf(), &stride, &offset);
    context->IASetIndexBuffer(geometry.index.Get(), DXGI_FORMAT_R16_UINT, 0);
    context->DrawIndexed(geometry.index_count, 0, 0);
}

void draw_model(ID3D11DeviceContext* context, const Model& model, const Model::Lod* lod = nullptr)
{
    ID3D11ShaderResourceView* images[]{model.albedo.Get(), model.orm.Get(), model.mask.Get()};
    context->PSSetShaderResources(0, 3, images);
    draw_geometry(context, lod ? lod->body : static_cast<const Geometry&>(model));
}

const Model::Lod* select_body_lod(Animation& animation, const Model& model, const glm::mat4& transform,
                                  glm::vec3 eye, float projection_scale)
{
    if (model.lods.empty()) {
        animation.lod_model = nullptr;
        return nullptr;
    }
    const auto center = glm::vec3(transform * glm::vec4(model.lod_center, 1));
    const float radius = model.lod_radius * glm::length(glm::vec3(transform[0]));
    const float distance = glm::length(center - eye);
    const float size = distance > radius ? projection_scale * radius / distance
                                        : std::numeric_limits<float>::infinity();
    const auto previous = animation.lod_model == &model ? animation.lod_level : model.lods.size();
    std::size_t level = 0;
    for (const auto& lod : model.lods) {
        const float threshold = lod.screen_size - (previous <= level ? lod.hysteresis : 0.f);
        if (size >= threshold) break;
        ++level;
    }
    animation.lod_model = &model;
    animation.lod_level = level;
    return level ? &model.lods[level - 1] : nullptr;
}

Model face_mesh(ID3D11Device* device, const fs::path& file)
{
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    const auto scene = assets::load_glb(file);
    for (const auto& node : scene.nodes) {
        if (node.mesh == assets::no_index) {
            continue;
        }
        const auto world = glm::make_mat4(node.world.data());
        for (const auto& part : scene.meshes.at(node.mesh).primitives) {
            if (part.mode != 4 || vertices.size() + part.vertices.size() > 65536 ||
                part.indices.size() % 3 != 0) {
                throw std::runtime_error("Invalid agent effect mesh primitive");
            }
            const auto first = vertices.size();
            for (const auto& source : part.vertices) {
                const auto point = world * glm::vec4(glm::make_vec3(source.position.data()), 1.f);
                vertices.push_back({glm::vec3(point.x, -point.z, point.y) * 100.f,
                    {0, 0, 1}, glm::make_vec2(source.uv1.data()), {}, {1, 0, 0, 0}});
            }
            for (const auto index : part.indices) {
                if (index >= part.vertices.size()) {
                    throw std::runtime_error("Invalid agent effect mesh index");
                }
                indices.push_back(static_cast<std::uint16_t>(first + index));
            }
        }
    }
    if (indices.empty()) {
        throw std::runtime_error("Agent effect mesh contains no triangles");
    }
    Model result;
    result.vertex = buffer(device, unsigned(vertices.size() * sizeof(Vertex)),
                           D3D11_BIND_VERTEX_BUFFER, vertices.data());
    result.index = buffer(device, unsigned(indices.size() * sizeof(std::uint16_t)),
                          D3D11_BIND_INDEX_BUFFER, indices.data());
    result.index_count = static_cast<unsigned>(indices.size());
    return result;
}

ComPtr<ID3D11ShaderResourceView> effect_image(ID3D11Device* device, const fs::path& file,
                                             assets::ImageUsage usage)
{
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() <= 0) {
        throw std::runtime_error("Cannot read agent effect image " + file.string());
    }
    std::vector<std::byte> raw(static_cast<std::size_t>(input.tellg()));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) {
        throw std::runtime_error("Cannot read agent effect image " + file.string());
    }
    ComPtr<ID3D11DeviceContext> immediate;
    device->GetImmediateContext(&immediate);
    return texture(device, immediate.Get(), assets::decode_image(raw, file.string(), usage));
}

}

struct Renderer::Data {
    Data(ID3D11Device*, fs::path);
    Model& model(ID3D11DeviceContext*, std::string_view look);
    std::span<const Model> gun(ID3D11DeviceContext*, std::string_view weapon,
                               std::string_view stock_weapon, std::string_view skin,
                               std::optional<glm::vec3>* muzzle = nullptr);

    fs::path folder;
    fs::path root;
    bool exact_held_skin{};
    fs::path local_kayo_pack;
    fs::path local_standard_kayo_pack;
    // Optional custom third-person body (look "tung"). A client without the pack draws the default agent.
    fs::path local_tung_pack;
    struct MapLighting {
        map_detail::Lighting light = default_lighting();
    };
    std::array<MapLighting, 2> map_lighting;
    bool alternate_map{};
    std::optional<KayoTintTable> tints;
    std::optional<KayoFaceConfig> face_config;
    bool yellow_outline_hdr{};
    Rig rig;
    nlohmann::json death_pack;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11PixelShader> face_ps;
    ComPtr<ID3D11PixelShader> xray_ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11SamplerState> gun_sampler;
    unsigned anisotropy{};
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11RasterizerState> gun_raster;
    ComPtr<ID3D11RasterizerState> face_raster;
    ComPtr<ID3D11RasterizerState> local_face_raster;
    ComPtr<ID3D11DepthStencilState> face_depth;
    ComPtr<ID3D11DepthStencilState> xray_depth;
    ComPtr<ID3D11BlendState> face_blend;
    ComPtr<ID3D11Buffer> scene_cb, actor_cb;
    // Stock face projected onto the helmet visor (data/render/agents/kayo-face.json).
    ComPtr<ID3D11ShaderResourceView> face_atlas;
    // Local VALORANT visor mesh and per-state flipbooks (assets-local/agent-effects).
    std::optional<KayoFaceConfig> local_face_config;
    std::optional<KayoFaceConfig> local_standard_face_config;
    std::optional<glm::mat4> local_kayo_head_effect;
    Model face_model;
    ComPtr<ID3D11ShaderResourceView> face_pixel_mask;
    // X glyph crop of the P2 Vulcan helmet, UV .75..875 by .375...5 (assets-local/agent-effects).
    ComPtr<ID3D11ShaderResourceView> visor_hit;
    std::map<std::string, ComPtr<ID3D11ShaderResourceView>, std::less<>> face_atlases;
    std::map<std::string, Model, std::less<>> models;
    std::map<std::string, Geometry, std::less<>> face_models;
    std::map<std::string, std::vector<Model>, std::less<>> guns;
    std::map<std::string, std::optional<glm::vec3>, std::less<>> gun_muzzles;
    std::map<unsigned, glm::vec3> muzzles;
    std::map<unsigned, PosedRig> posed_rigs;
    std::set<std::string, std::less<>> unavailable_looks;
    std::set<std::string, std::less<>> weapons;
    std::set<std::string, std::less<>> viewmodel_weapons;
    fs::path viewmodel_folder;
    std::unordered_map<unsigned, Animation> animations;
    struct PreparedXray {
        std::size_t index{};
        const Model* model{};
        const Model::Lod* lod{};
        ActorConstants actor{};
        std::array<glm::mat4, max_bones> joints{};
    };
    std::vector<PreparedXray> xray_cache;
    struct PreparedActor {
        const Model* model{};
        std::string death_clip;
        std::size_t request{};
    };
    render_mt::RenderJobPool* pose_jobs{};
    std::uint64_t pose_frame{};
    std::size_t last_pose_batch_count{};
    std::vector<PreparedActor> prepared_actors;
    std::vector<ActorPoseRequest> pose_requests;
    std::optional<ActorPoseBatch<std::uint64_t>> pose_batch;
    ActorConstants actor{};
};

Renderer::Data::Data(ID3D11Device* gpu, fs::path pack_folder)
    : folder(std::move(pack_folder)), rig(folder / "rig.pack"), device(gpu)
{
    for (const auto& entry : fs::directory_iterator(folder)) {
        if (entry.is_regular_file() && entry.path().extension() == ".pack") {
            const auto name = entry.path().stem().string();
            if (name.starts_with("weapon-")) {
                weapons.insert(name.substr(7));
            }
        }
    }
    viewmodel_folder = folder.parent_path() / "viewmodels";
    if (fs::is_directory(viewmodel_folder)) {
        for (const auto& entry : fs::directory_iterator(viewmodel_folder)) {
            if (entry.is_regular_file() && entry.path().extension() == ".pack") {
                viewmodel_weapons.insert(entry.path().stem().string());
            }
        }
    }
    const auto vertex = compile("vs", "vs_5_0");
    const auto pixel = compile("ps", "ps_5_0");
    const auto face_pixel = compile("ps_face", "ps_5_0");
    const auto xray_pixel = compile("ps_xray", "ps_5_0");
    require(gpu->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(),
                                   nullptr, &vs), "Create agent vertex shader");
    require(gpu->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(),
                                  nullptr, &ps), "Create agent pixel shader");
    require(gpu->CreatePixelShader(face_pixel->GetBufferPointer(), face_pixel->GetBufferSize(),
                                  nullptr, &face_ps), "Create agent face pixel shader");
    require(gpu->CreatePixelShader(xray_pixel->GetBufferPointer(), xray_pixel->GetBufferSize(),
                                  nullptr, &xray_ps), "Create agent xray pixel shader");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position)},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal)},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv)},
        {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, offsetof(Vertex, joints)},
        {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, weights)},
    };
    require(gpu->CreateInputLayout(elements, static_cast<UINT>(std::size(elements)),
        vertex->GetBufferPointer(), vertex->GetBufferSize(), &layout), "Create agent input layout");
    D3D11_SAMPLER_DESC sampling{};
    sampling.Filter = D3D11_FILTER_ANISOTROPIC;
    sampling.MaxAnisotropy = 4;
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampling.MaxLOD = D3D11_FLOAT32_MAX;
    require(gpu->CreateSamplerState(&sampling, &sampler), "Create agent sampler");
    sampling.AddressU = sampling.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    require(gpu->CreateSamplerState(&sampling, &gun_sampler), "Create agent weapon sampler");
    D3D11_RASTERIZER_DESC state{};
    state.FillMode = D3D11_FILL_SOLID;
    state.CullMode = D3D11_CULL_BACK;
    state.DepthClipEnable = TRUE;
    state.MultisampleEnable = TRUE;
    require(gpu->CreateRasterizerState(&state, &raster), "Create agent rasterizer");
    state.CullMode = D3D11_CULL_NONE;
    require(gpu->CreateRasterizerState(&state, &gun_raster), "Create agent weapon rasterizer");
    // The local visor mesh keeps its source winding, so it draws both sides without bias.
    require(gpu->CreateRasterizerState(&state, &local_face_raster), "Create local agent face rasterizer");
    state.CullMode = D3D11_CULL_BACK;
    state.DepthBias = -16;
    state.SlopeScaledDepthBias = -1.0f;
    state.DepthClipEnable = TRUE;
    state.MultisampleEnable = TRUE;
    require(gpu->CreateRasterizerState(&state, &face_raster), "Create agent face rasterizer");
    D3D11_DEPTH_STENCIL_DESC depth_desc{};
    depth_desc.DepthEnable = TRUE;
    depth_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth_desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    require(gpu->CreateDepthStencilState(&depth_desc, &face_depth), "Create agent face depth");
    D3D11_DEPTH_STENCIL_DESC xray_depth_desc{};
    xray_depth_desc.DepthEnable = FALSE;
    xray_depth_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    xray_depth_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
    require(gpu->CreateDepthStencilState(&xray_depth_desc, &xray_depth), "Create agent xray depth");
    D3D11_BLEND_DESC blend_desc{};
    blend_desc.RenderTarget[0].BlendEnable = TRUE;
    blend_desc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend_desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend_desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend_desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require(gpu->CreateBlendState(&blend_desc, &face_blend), "Create agent face blend");
    scene_cb = buffer(gpu, sizeof(SceneConstants), D3D11_BIND_CONSTANT_BUFFER);
    actor_cb = buffer(gpu, sizeof(ActorConstants), D3D11_BIND_CONSTANT_BUFFER);
}

// port: app/site/next/js/CnrSARj_.js (beautified 5162-5203) @f74986c
Model& Renderer::Data::model(ID3D11DeviceContext* context, std::string_view look)
{
    const auto load = [&](std::string_view id, const fs::path& file, bool project_visor = false) -> Model& {
        if (const auto found = models.find(id); found != models.end()) return found->second;
        BodyLods lods;
        auto mesh = rig.mesh(file, &lods);
        const auto projected = project_visor && face_config
            ? build_visor_face(mesh, rig.head(), *face_config) : std::nullopt;
        std::vector<Model::Lod> uploaded;
        try {
            for (auto& level : lods.levels) {
                Model::Lod lod{level.screen_size, level.hysteresis,
                    upload_geometry(device.Get(), level.vertices, level.indices)};
                if (projected) {
                    Mesh body;
                    body.vertices = std::move(level.vertices);
                    body.indices = std::move(level.indices);
                    body.inverse_bind = mesh.inverse_bind;
                    const auto visor = build_visor_face(body, rig.head(), *face_config);
                    if (!visor) throw std::runtime_error("Agent LOD has no projected visor");
                    lod.visor = upload_geometry(device.Get(), visor->vertices, visor->indices);
                }
                uploaded.push_back(std::move(lod));
            }
        } catch (const std::exception& error) {
            av::log(av::LogLevel::warning, "Ignoring agent LODs in " + file.string() + ": " + error.what());
            uploaded.clear();
        }
        if (projected) {
            face_models.emplace(id, upload_geometry(device.Get(), projected->vertices,
                                                     projected->indices));
        }
        auto model = upload(device.Get(), context, std::move(mesh));
        model.lods = std::move(uploaded);
        model.lod_center = lods.center;
        model.lod_radius = lods.radius;
        return models.emplace(id, std::move(model)).first->second;
    };
    // Vulcan uses the local Grenadier pack from assets-local (with team tint mask).
    // Standard KAY/O ("kayo") uses the stock content/agents/kayo.pack body and standard visor.
    if (look == "vulcan" && !local_kayo_pack.empty()) {
        if (const auto found = models.find(look); found != models.end()) {
            return found->second;
        }
        try {
            return load(look, local_kayo_pack);
        } catch (const std::exception& error) {
            av::log(av::LogLevel::warning, std::string("Could not load optional agent: ") + error.what());
            local_kayo_pack.clear();
            local_face_config.reset();
        }
    }
    if (look == "vulcan") {
        look = "kayo";
    }
    if (look == "kayo" && !local_standard_kayo_pack.empty()) {
        if (const auto found = models.find(look); found != models.end()) {
            return found->second;
        }
        try {
            return load(look, local_standard_kayo_pack);
        } catch (const std::exception& error) {
            av::log(av::LogLevel::warning, std::string("Could not load optional standard KAY/O: ") + error.what());
            local_standard_kayo_pack.clear();
        }
    }
    if (look == "phoenix") {
        look = "default";
    }
    if (look == "tung" && !local_tung_pack.empty()) {
        if (const auto found = models.find(look); found != models.end()) {
            return found->second;
        }
        try {
            return load(look, local_tung_pack);
        } catch (const std::exception& error) {
            av::log(av::LogLevel::warning, std::string("Could not load optional agent: ") + error.what());
            local_tung_pack.clear();
        }
    }
    if (look.empty() || look == "tung") look = "default";
    if (const auto found = models.find(look); found != models.end()) return found->second;
    if (look != "default" && !unavailable_looks.contains(look)) {
        const auto file = find_model_pack(root, folder, look);
        if (!file.empty()) {
            try {
                return load(look, file, look == "kayo");
            } catch (const std::exception& error) {
                av::log(av::LogLevel::warning, "Could not load agent " + file.string() + ": " + error.what());
            }
        } else {
            av::log(av::LogLevel::warning, "Missing agent pack: " + std::string(look));
        }
        unavailable_looks.emplace(look);
    }
    if (look != "default" && !unavailable_looks.contains("bot")) {
        return model(context, "bot");
    }
    if (const auto found = models.find("default"); found != models.end()) return found->second;
    return load("default", folder / "default.pack");
}

std::span<const Model> Renderer::Data::gun(ID3D11DeviceContext* context, std::string_view weapon,
                                           std::string_view stock_weapon, std::string_view skin,
                                           std::optional<glm::vec3>* muzzle)
{
    struct Candidate {
        std::string_view id;
        bool from_viewmodel;
    };
    const auto slot = stock_weapon.empty() ? weapon : stock_weapon;
    const bool is_melee = slot == "melee" || slot == "knife";
    std::vector<Candidate> candidates;
    candidates.reserve(5);
    const auto add_unique = [&](std::string_view id, bool from_vm) {
        if (id.empty()) return;
        for (const auto& c : candidates) {
            if (c.id == id && c.from_viewmodel == from_vm) return;
        }
        candidates.push_back({id, from_vm});
    };
    constexpr bool prefers_stock_viewmodel = false;
    const bool matching_skin = skin_matches_slot(skin, weapon, stock_weapon);
    const auto alias = av::skin::pack_alias(skin);
    if (matching_skin) {
        for (const auto id : {skin, alias}) {
            if (weapons.contains(id) && !(prefers_stock_viewmodel && id == slot)) add_unique(id, false);
        }
        // The legacy Kuronami selection shares the Standard third-person mesh and grip.
        if (skin == "kuronami" && weapons.contains("kuronami-no-yaiba-standard")) {
            add_unique("kuronami-no-yaiba-standard", false);
        }
        for (const auto id : {skin, alias}) {
            if (viewmodel_weapons.contains(id)) add_unique(id, true);
        }
    }
    if (prefers_stock_viewmodel) add_unique(slot, true);
    // The bundled Vandal mesh omits the magazine. The default viewmodel carries both parts.
    if (slot == "vandal" && viewmodel_weapons.contains("default-vandal")) {
        add_unique("default-vandal", true);
    }
    if (is_melee && (weapon == "melee" || weapon == "knife") && viewmodel_weapons.contains("knife")) {
        add_unique("knife", true);
    }
    if (!weapon.empty() && weapons.contains(weapon)) add_unique(weapon, false);
    if (!weapon.empty() && viewmodel_weapons.contains(weapon)) add_unique(weapon, true);
    if (!stock_weapon.empty() && weapons.contains(stock_weapon)) add_unique(stock_weapon, false);
    if (!stock_weapon.empty() && viewmodel_weapons.contains(stock_weapon)) add_unique(stock_weapon, true);
    add_unique(resolve_weapon_pack(weapons, weapon, stock_weapon), false);
    if (is_melee && viewmodel_weapons.contains("knife")) add_unique("knife", true);
    for (const auto& candidate : candidates) {
        const std::string key = (candidate.from_viewmodel ? "vm:" : "") + std::string(candidate.id);
        auto [entry, inserted] = guns.try_emplace(key);
        if (inserted) {
            try {
                const auto viewmodel = viewmodel_folder / (std::string(candidate.id) + ".pack");
                auto meshes = candidate.from_viewmodel
                    ? rig.weapon_from_viewmodel(viewmodel, candidate.id, is_melee)
                    : rig.weapon(folder / ("weapon-" + std::string(candidate.id) + ".pack"),
                                 viewmodel_weapons.contains(candidate.id) ? viewmodel : fs::path{});
                // Coarse position quantization can collapse most of a dedicated skin mesh.
                if (!candidate.from_viewmodel && matching_skin &&
                    (candidate.id == skin || candidate.id == alias) &&
                    !weapon_mesh_has_surface(meshes)) {
                    throw std::runtime_error("Most weapon triangles have zero area");
                }
                gun_muzzles[key] = weapon_muzzle(meshes);
                for (auto& mesh : meshes) {
                    entry->second.push_back(upload(device.Get(), context, std::move(mesh)));
                }
            } catch (const std::exception& error) {
                entry->second.clear();
                av::log(av::LogLevel::warning,
                        "Could not load 3P weapon " + key + ": " + error.what());
            }
        }
        if (!entry->second.empty()) {
            if (exact_held_skin && candidate.id != skin)
                throw std::runtime_error("Held skin " + std::string(skin) + " fell back to " + key);
            if (muzzle) *muzzle = gun_muzzles[key];
            return entry->second;
        }
    }
    if (exact_held_skin) throw std::runtime_error("No held model for skin " + std::string(skin));
    return {};
}

Renderer::Renderer(ID3D11Device* device, const fs::path& root)
{
    const auto folder = find_packs(root);
    if (!folder.empty() && fs::is_regular_file(folder / "default.pack")) {
        data_ = std::make_unique<Data>(device, folder);
        data_->root = root;
        if (const auto clips = FileLayers::upward(root).resolve("local/bot-death-clips.json")) {
            try {
                data_->death_pack = read_json(*clips);
                data_->rig.add_clips(data_->death_pack);
            } catch (const std::exception& error) {
                av::log(av::LogLevel::warning, std::string("Could not load death clips: ") + error.what());
            }
        }
        if (const auto* hdr = std::getenv("render.yellow_outline_hdr")) {
            data_->yellow_outline_hdr = std::string_view(hdr) == "1";
        }
        if (find_kayo_tints_file(root)) {
            data_->tints = load_kayo_tints(root);
        }
        if (find_kayo_face_file(root)) {
            auto face = load_kayo_face_config(root);
            if (const auto atlas_file = find_kayo_face_atlas(root, face.atlas_path)) {
                std::ifstream input(*atlas_file, std::ios::binary | std::ios::ate);
                if (input) {
                    const auto size = static_cast<std::size_t>(input.tellg());
                    std::vector<std::byte> raw(size);
                    input.seekg(0);
                    if (input.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(size))) {
                        const auto decoded = assets::decode_image(raw, face.atlas_path, assets::ImageUsage::color);
                        ComPtr<ID3D11DeviceContext> immediate;
                        device->GetImmediateContext(&immediate);
                        data_->face_atlas = texture(device, immediate.Get(), decoded);
                        data_->face_config = std::move(face);
                    }
                }
            }
        }
        if (const auto file = FileLayers::upward(root).resolve("content/agents/kayo.pack")) {
            data_->local_kayo_pack = *file;
        }
        if (const auto file = FileLayers::upward(root).resolve("content/agents/kayo-standard.pack")) {
            data_->local_standard_kayo_pack = *file;
        }
        if (const auto file = FileLayers::upward(root).resolve("content/agents/tung.pack")) {
            data_->local_tung_pack = *file;
        }
        const auto load_local_visor = [&](const fs::path& file, std::optional<KayoFaceConfig>& target) {
            try {
                auto face = read_kayo_face_config(file);
                const auto required = [&](const std::string& name) {
                    const auto found = find_kayo_face_atlas(root, name);
                    if (!found) {
                        throw std::runtime_error("Missing agent effect asset " + name);
                    }
                    return *found;
                };
                if (!face.mesh_path.empty()) {
                    if (!data_->face_model.vertex) {
                        data_->face_model = face_mesh(device, required(face.mesh_path));
                    }
                    if (!face.pixel_mask_path.empty() && !data_->face_pixel_mask) {
                        data_->face_pixel_mask = effect_image(
                            device, required(face.pixel_mask_path), assets::ImageUsage::linear);
                    }
                    for (const auto& state : face.states) {
                        if (state.visible && !state.atlas_path.empty() &&
                            !data_->face_atlases.contains(state.atlas_path)) {
                            data_->face_atlases.emplace(state.atlas_path, effect_image(device,
                                required(state.atlas_path), data_->face_pixel_mask
                                    ? assets::ImageUsage::linear : assets::ImageUsage::color));
                        }
                    }
                    target = std::move(face);
                    av::log(av::LogLevel::info, "KAY/O visor sheet: " + file.string());
                }
            } catch (const std::exception& error) {
                av::log(av::LogLevel::warning, "KAY/O visor sheet failed: " + file.string() +
                                              ": " + error.what());
            }
        };
        if (const auto file = find_kayo_face_atlas(root, "agent-effects/kayo-visor-x.png")) {
            data_->visor_hit = effect_image(device, *file, assets::ImageUsage::color);
        }
        if (const auto file = find_kayo_local_face_file(root)) {
            load_local_visor(*file, data_->local_face_config);
        }
        if (const auto file = find_kayo_standard_local_face_file(root)) {
            load_local_visor(*file, data_->local_standard_face_config);
        }
        if (!data_->local_kayo_pack.empty()) {
            try {
                data_->local_kayo_head_effect = data_->rig.mesh(data_->local_kayo_pack).head_effect;
            } catch (...) {}
        }
        return;
    }
    // Without the rig and default packs every humanoid bot falls back to hitbox shapes.
    if (folder.empty()) {
        av::log(av::LogLevel::warning, "Agent packs are missing from " +
            (pack_root(root) / "agents").string() + "; run aimval_import --agents");
    } else {
        av::log(av::LogLevel::warning, "Agent default pack is missing: " +
            (folder / "default.pack").string() + "; run aimval_import --agents");
    }
}

Renderer::~Renderer() = default;

void Renderer::require_held_skin()
{
    if (data_) data_->exact_held_skin = true;
}

const Locomotion* Renderer::locomotion() const
{
    return data_ ? data_->rig.locomotion() : nullptr;
}

bool Renderer::available() const
{
    return bool(data_);
}

void Renderer::reset()
{
    if (data_) {
        data_->animations.clear();
        data_->muzzles.clear();
        data_->posed_rigs.clear();
        data_->last_pose_batch_count = 0;
        if (data_->pose_batch) data_->pose_batch->invalidate();
        data_->pose_requests.clear();
        data_->prepared_actors.clear();
    }
}

std::optional<glm::vec3> Renderer::muzzle(unsigned id) const
{
    if (!data_) return std::nullopt;
    const auto it = data_->muzzles.find(id);
    return it == data_->muzzles.end() ? std::nullopt : std::optional(it->second);
}

const PosedRig* Renderer::posed_rig(unsigned id) const
{
    if (!data_) return nullptr;
    const auto it = data_->posed_rigs.find(id);
    return it == data_->posed_rigs.end() ? nullptr : &it->second;
}

std::span<const std::string> Renderer::bone_names() const
{
    return data_ ? data_->rig.bone_names() : std::span<const std::string>{};
}

void Renderer::warm_model(std::string_view look, std::string_view weapon)
{
    if (!data_) return;
    ComPtr<ID3D11DeviceContext> context;
    data_->device->GetImmediateContext(&context);
    (void)data_->model(context.Get(), look);
    (void)data_->gun(context.Get(), weapon, weapon, {});
}

void Renderer::use_alternate_map(bool alternate)
{
    if (data_) data_->alternate_map = alternate;
}

#include <engine/render/agents/agent_map_lighting.inc>

void Renderer::set_pose_jobs(render_mt::RenderJobPool* jobs)
{
    if (data_) data_->pose_jobs = jobs;
}

std::size_t Renderer::last_pose_batch_count() const
{
    return data_ ? data_->last_pose_batch_count : 0;
}

void Renderer::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                    ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                    const MapCamera& camera, const MapEnvironment& environment, bool mapped,
                    double seconds, std::span<const Instance> instances, unsigned anisotropy,
                    const GroundShadows* ground_shadows, bool map_shadows_bound)
{
    if (data_) data_->last_pose_batch_count = 0;
    if (!data_ || instances.empty()) {
        return;
    }
    auto& d = *data_;
    d.muzzles.clear();
    d.posed_rigs.clear();
    if (d.anisotropy != anisotropy) {
        set_texture_filter(d.device.Get(), d.sampler, anisotropy);
        set_texture_filter(d.device.Get(), d.gun_sampler, anisotropy);
        d.anisotropy = anisotropy;
    }
    const auto fwd = map_forward(camera.yaw, camera.pitch);
    auto view = XMMatrixLookToRH(XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1),
        XMVectorSet(fwd[0], fwd[1], fwd[2], 0), XMVectorSet(0, 1, 0, 0));
    if (camera.roll != 0) {
        view = view * XMMatrixRotationZ(camera.roll);
    }
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
    const auto projection = XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2,
                                                     float(width) / height, map_camera_near, map_camera_far);
    const float projection_scale = std::max(XMVectorGetX(projection.r[0]), XMVectorGetY(projection.r[1]));
    const glm::vec3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    BoundingFrustum local, frustum;
    BoundingFrustum::CreateFromMatrix(local, projection, true);
    local.Transform(frustum, XMMatrixInverse(nullptr, view));
    // port: app/site/next/js/BiMsX6Xn.js (beautified 37000-37030) @f74986c
    const float gain = mapped ? .32f : .48f;
    const auto& map_lighting = d.map_lighting[d.alternate_map];
    const auto& light = map_lighting.light;
    const auto shadow = ground_shadows ? ground_shadows->parameters() : GroundShadowParams{};
    const auto contact = shadow.count && shadow.mode == static_cast<unsigned>(AgentShadowMode::blob)
        ? shadow.contact_strength : 0.f;
    const float sun_gain = gain * light.sun.intensity * environment.key;
    const float hemi = light.sky.intensity * environment.ambient;
    const auto rgba = [](const std::array<float, 3>& rgb, float scale, float w) {
        return XMFLOAT4(rgb[0] * scale, rgb[1] * scale, rgb[2] * scale, w);
    };
    SceneConstants scene{{}, {camera.eye[0], camera.eye[1], camera.eye[2], 1},
        rgba(light.sun.direction, 1, 0), rgba(light.sun.color, sun_gain, gain),
        rgba(light.sky.color, hemi, mapped ? .32f : 1.15f), {},
        rgba(light.sky.color, 1, mapped ? 1.f : 0.f), rgba(light.sun.color, 1, map_shadows_bound ? 1.f : 0.f),
    };
    XMStoreFloat4x4(&scene.view_projection, view * projection);
    context->UpdateSubresource(d.scene_cb.Get(), 0, nullptr, &scene, 0, 0);

    context->OMSetRenderTargets(1, &target, depth);
    context->OMSetDepthStencilState(nullptr, 0);
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(d.raster.Get());
    context->IASetInputLayout(d.layout.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(d.vs.Get(), nullptr, 0);
    context->PSSetShader(d.ps.Get(), nullptr, 0);
    ID3D11Buffer* constants[]{d.scene_cb.Get(), d.actor_cb.Get()};
    context->VSSetConstantBuffers(0, 2, constants);
    context->PSSetConstantBuffers(0, 2, constants);
    const auto draw_weapon_part = [&](const Model& part) {
        // Weapon draws use contact.xy for material channels and t2 for separate AO.
        d.actor.contact = {float(part.weapon_mrs), float(part.weapon_separate_ao), 0, 0};
        d.actor.options = {0, 1.f, part.alpha_cutoff > 0 ? 1.f : 0.f,
                           part.alpha_cutoff};
        context->UpdateSubresource(d.actor_cb.Get(), 0, nullptr, &d.actor, 0, 0);
        if (part.double_sided) {
            context->RSSetState(d.gun_raster.Get());
        }
        draw_model(context, part);
        if (part.double_sided) {
            context->RSSetState(d.raster.Get());
        }
    };
    const auto draw_body = [&](const Model& model, const Model::Lod* lod, const Animation& animation) {
        (void)animation;
        draw_model(context, model, lod);
    };
    const auto select_death_clip = [&](const Instance& bot) -> std::string {
        if (!bot.dead) return {};
        if (!bot.death_clip.empty()) return std::string(bot.death_clip);
        if (!d.death_pack.is_null()) {
            return pick_death_clip(d.death_pack,
                bot.death_region == 0 ? "Headshot" : bot.death_region == 2 ? "Legshot" : "Normal",
                damage_side(bot.yaw, bot.death_from.x - bot.position.x,
                            bot.death_from.z - bot.position.z),
                bot.death_damage);
        }
        return {};
    };
    // Resolve mutable animation history and lazy model resources on the render owner.
    const auto resolve_actor = [&](const Instance& bot, Animation& animation, const Model*& out_model,
                                   Pose& pose, float& roll, std::string& out_death_clip) -> bool {
        if (animation.born != bot.born) {
            animation.born = bot.born;
            animation.carried_body.reset();
            animation.last_body_key.reset();
            animation.last_draw = -1;
            animation.fade_start = -1;
            animation.reload_start = -1;
            animation.equip_start = -1;
            animation.fire_start = -1;
            animation.last_fire_seconds = -1.f;
            animation.was_reloading = false;
            animation.was_equipping = false;
            animation.was_firing = false;
            animation.equip_fast = false;
            animation.fire_zoomed = false;
            animation.clip.clear();
            animation.weapon.clear();
            animation.lod_model = nullptr;
        }
        const auto weapon = bot.stock_weapon.empty() ? bot.weapon : std::string_view(bot.stock_weapon);
        const auto hold = hold_weapon(weapon, bot.skin,
                                      skin_matches_slot(bot.skin, bot.weapon, bot.stock_weapon));
        const bool switched = !animation.weapon.empty() && animation.weapon != weapon;
        auto clip = advance(animation, bot, seconds, d.rig, hold);
        ActionOverlay action;
        const auto pick_action = [&](const std::string& action_clip, double elapsed) {
            if (action_clip.empty()) {
                return;
            }
            const double duration = d.rig.clip_duration(action_clip);
            const float weight = d.rig.drawn_action_weight(action_clip, elapsed);
            if (weight > 0.f) {
                action.clip = action_clip;
                action.seconds = std::min(elapsed, duration);
                action.weight = weight;
            }
        };
        if (!bot.dead && bot.reloading) {
            if (!animation.was_reloading || animation.last_draw < 0 || switched) {
                animation.reload_start = seconds;
            }
            animation.was_reloading = true;
            animation.was_equipping = false;
            animation.equip_start = -1;
            animation.equip_fast = false;
            animation.was_firing = false;
            animation.fire_start = -1;
            animation.last_fire_seconds = -1.f;
            animation.fire_zoomed = false;
            const double elapsed = bot.reload_seconds >= 0.f
                ? static_cast<double>(bot.reload_seconds)
                : std::max(0.0, seconds - animation.reload_start);
            pick_action(select_reload_clip(d.rig, weapon), elapsed);
        } else if (!bot.dead && bot.equipping) {
            if (!animation.was_equipping || animation.last_draw < 0 || switched) {
                animation.equip_start = seconds;
                animation.equip_fast = switched;
            }
            animation.was_equipping = true;
            animation.was_reloading = false;
            animation.reload_start = -1;
            animation.was_firing = false;
            animation.fire_start = -1;
            animation.last_fire_seconds = -1.f;
            animation.fire_zoomed = false;
            const double elapsed = bot.equip_seconds >= 0.f
                ? static_cast<double>(bot.equip_seconds)
                : std::max(0.0, seconds - animation.equip_start);
            pick_action(select_equip_clip(d.rig, weapon, animation.equip_fast), elapsed);
        } else if (!bot.dead && (bot.firing || bot.fire_seconds >= 0.f)) {
            const bool new_fire = !animation.was_firing || animation.last_draw < 0 || switched ||
                (bot.fire_seconds >= 0.f && animation.last_fire_seconds >= 0.f &&
                 bot.fire_seconds + 0.01f < animation.last_fire_seconds);
            if (new_fire) {
                animation.fire_start = seconds;
                animation.fire_zoomed = bot.scoped || bot.ads;
            }
            animation.was_firing = true;
            animation.last_fire_seconds = bot.fire_seconds;
            animation.was_reloading = false;
            animation.reload_start = -1;
            animation.was_equipping = false;
            animation.equip_start = -1;
            animation.equip_fast = false;
            const double elapsed = bot.fire_seconds >= 0.f
                ? static_cast<double>(bot.fire_seconds)
                : std::max(0.0, seconds - animation.fire_start);
            const auto fire_clip = weapon_action_class(weapon) == "melee"
                ? select_melee_attack_clip(d.rig, bot.melee_combo, bot.melee_heavy, bot.skin)
                : select_fire_clip(d.rig, weapon, animation.fire_zoomed);
            pick_action(fire_clip, elapsed);
        } else {
            animation.was_reloading = false;
            animation.reload_start = -1;
            animation.was_equipping = false;
            animation.equip_start = -1;
            animation.equip_fast = false;
            animation.was_firing = false;
            animation.fire_start = -1;
            animation.last_fire_seconds = -1.f;
            animation.fire_zoomed = false;
        }
        animation.weapon = std::string(weapon);
        // When a live pose was merely carried, an authored local action
        // overlay must not be hidden behind the old joint key. Its exact
        // clip duration/weight is already known here, not in netcode.
        const bool stale_body = stale_moving_body(animation, bot, seconds);
        const bool use_shared = animation.carried_body.allow_shared(
            bot.body_carried_live, !action.clip.empty(), bot.body_newer) && !stale_body;
        // port: app/site/next/js/CnrSARj_.js (beautified 6388-6389, 6722-6744) @f74986c
        const BoundingSphere bounds{{bot.position.x, bot.position.y + bot.scale, bot.position.z},
                                    2 * bot.scale};
        if (!frustum.Intersects(bounds)) {
            return false;
        }
        out_death_clip = select_death_clip(bot);
        const bool use_death_clip = bot.dead && d.rig.has_death_clip(out_death_clip);
        const auto shared = use_death_clip || !use_shared ? std::nullopt
            : d.rig.sample_body({bot.body_older, bot.body_newer, bot.body_fraction});
        pose = use_death_clip
            ? d.rig.pose("death:" + out_death_clip, bot.death_age, 0)
            : shared ? *shared
            : animate_body(animation, BodyActor{bot.born, bot.velocity, bot.yaw, bot.scale, bot.crouch,
                bot.has_velocity, bot.grounded, bot.dead, bot.rewind_pose, bot.motion, bot.ads_blend,
                bot.gait_time, bot.duel_air_time, bot.snapshot_turn}, std::move(clip), hold, action,
                d.rig, seconds);
        const auto* locomotion = d.rig.locomotion();
        if (!shared && !use_death_clip && !bot.rewind_pose && locomotion && locomotion->turn_settings()) {
            locomotion->apply_turn(pose, d.rig.parents(), d.rig.animated(),
                                   bot.snapshot_turn ? *bot.snapshot_turn : animation.planted_turn,
                                   bot.yaw, bot.crouch);
        }
        d.rig.set_shoulders(pose, bot.look); // before the grip solve reaches from them
        if (!shared && weapon == "vandal" && (bot.skin.empty() || bot.skin == "default-vandal") &&
            !bot.dead && !bot.reloading && !bot.equipping && action.clip.empty() &&
            !bot.ads && !bot.scoped && bot.ads_blend <= 0.f &&
            (bot.motion == "stand" || bot.motion == "crouch")) {
            d.rig.grip_vandal_magazine(pose);
        }
        const bool is_vulcan = bot.look == "vulcan" || (bot.look == "kayo" && bot.team_tint >= 0);
        const std::string_view effective_look = is_vulcan ? std::string_view("vulcan") : bot.look;
        const auto& model = d.model(context, effective_look);
        out_model = &model;
        roll = use_death_clip ? 0 : bot.death_roll;
        return true;
    };
    // Finalize matrix-dependent state on the owner, in draw order.
    const auto finish_actor = [&](const Instance& bot, Animation& animation, const Model& model,
                                  const Model::Lod*& out_lod, ActorConstants& out_actor,
                                  const std::array<glm::mat4, max_bones>& out_joints) {
        out_lod = select_body_lod(animation, model, out_actor.model, eye, projection_scale);
        out_actor.options = {bot.outline ? 1.f : 0.f, 0, float(bot.outline_color), 0};
        out_actor.outline_rgb = {0, 0, 0, 0};
        if (!bot.upstream_highlight && d.tints) {
            if (const auto* hl = d.tints->find_highlight(static_cast<int>(bot.outline_color))) {
                const auto [rgb, gain, hdr] = hl->outline(d.yellow_outline_hdr);
                out_actor.outline_rgb = {rgb[0], rgb[1], rgb[2], hdr ? 1.f : 0.f};
                out_actor.options.w = gain;
            }
        }
        out_actor.team_tint = {0, 0, 0, 0};
        out_actor.contact = {bot.position.y, std::max(.01f, bot.scale),
                             bot.grounded ? contact : 0.f, model.mask ? 1.f : 0.f};
        if (bot.tint_enabled && bot.team_tint >= 0 && d.tints) {
            if (const auto* team = d.tints->find_team(bot.team_tint)) {
                out_actor.team_tint = {team->tint_3p[0], team->tint_3p[1], team->tint_3p[2], 1.f};
            }
        }
    };
    const auto prepare_actor = [&](const Instance& bot, Animation& animation, const Model*& out_model,
                                   const Model::Lod*& out_lod, ActorConstants& out_actor,
                                   std::array<glm::mat4, max_bones>& out_joints,
                                   std::string& out_death_clip) -> bool {
        Pose pose;
        float roll{};
        if (!resolve_actor(bot, animation, out_model, pose, roll, out_death_clip)) return false;
        prepare_pose_matrices(d.rig, pose, bot.position, bot.yaw, bot.scale, roll,
                              bot.aim_pitch_enabled, bot.pitch, bot.head,
                              out_model->inverse_bind, out_actor.model, out_joints, out_actor.bones);
        finish_actor(bot, animation, *out_model, out_lod, out_actor, out_joints);
        return true;
    };

    // Batch only warm, independent actors. X-ray, duplicate ids, missing
    // cached models and very large groups retain original serial ordering.
    bool batch_pose = d.pose_jobs && instances.size() >= 2 && instances.size() <= 64;
    if (batch_pose) {
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const auto& bot = instances[i];
            const bool vulcan = bot.look == "vulcan" || (bot.look == "kayo" && bot.team_tint >= 0);
            // Limit to exact warm keys; aliases/optional pack fallback use serial draws.
            const std::string_view look = vulcan ? std::string_view("vulcan") : bot.look;
            const auto model = d.models.find(look);
            if (bot.xray || bot.corpse_puck || model == d.models.end() ||
                model->second.inverse_bind.size() > max_bones) {
                batch_pose = false;
                break;
            }
            for (std::size_t j = 0; j < i; ++j) {
                if (instances[j].id == bot.id) { batch_pose = false; break; }
            }
            if (!batch_pose) break;
        }
    }
    std::span<const ActorPoseBatch<std::uint64_t>::Slot> prepared_poses;
    if (batch_pose) {
        d.prepared_actors.clear();
        d.prepared_actors.resize(instances.size());
        d.pose_requests.clear();
        d.pose_requests.reserve(instances.size());
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const auto& bot = instances[i];
            auto [entry, created] = d.animations.try_emplace(bot.id);
            if (created) entry->second.gait.at = -1;
            auto& prepared = d.prepared_actors[i];
            ActorPoseRequest request;
            if (!resolve_actor(bot, entry->second, prepared.model, request.pose,
                               request.roll, prepared.death_clip)) continue;
            request.id = bot.id;
            request.born = bot.born;
            request.position = bot.position;
            request.yaw = bot.yaw;
            request.scale = bot.scale;
            request.pitch = bot.pitch;
            request.aim_pitch_enabled = bot.aim_pitch_enabled;
            request.head = bot.head;
            request.available = true;
            request.bone_count = prepared.model->inverse_bind.size();
            if (request.bone_count > max_bones) throw std::length_error("agent bone count");
            std::ranges::copy(prepared.model->inverse_bind, request.inverse_bind.begin());
            prepared.request = d.pose_requests.size();
            d.pose_requests.push_back(std::move(request));
        }
        const auto key = ++d.pose_frame;
        if (!d.pose_batch) d.pose_batch.emplace(64);
        const auto metrics = d.pose_batch->prepare(key, d.pose_requests,
            [&](std::size_t count, const auto& compute, std::stop_token stop) {
                return d.pose_jobs->parallel_for(count, compute, stop);
            },
            [&](const ActorPoseRequest& input, ActorPoseOutput& output) {
                return compute_actor_pose(&d.rig, input, output);
            });
        prepared_poses = d.pose_batch->results(key);
        if (!metrics.cancelled) d.last_pose_batch_count = metrics.completed;
    }

    // port: app/site/next/js/CnrSARj_.js:260 (next-bot-xray-v1) @91eb5be
    // Draw the x-ray twin before any opaque real bots so visible parts of any bot cover the glow.
    d.xray_cache.clear();
    if (std::ranges::any_of(instances, &Instance::xray)) {
        context->OMSetDepthStencilState(d.xray_depth.Get(), 0);
        context->OMSetBlendState(d.face_blend.Get(), nullptr, UINT_MAX);
        context->PSSetShader(d.xray_ps.Get(), nullptr, 0);
        context->PSSetSamplers(0, 1, d.sampler.GetAddressOf());
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const auto& bot = instances[i];
            if (!bot.xray || bot.corpse_puck) {
                continue;
            }
            auto [entry, created] = d.animations.try_emplace(bot.id);
            auto& animation = entry->second;
            if (created) {
                animation.gait.at = -1;
            }
            Data::PreparedXray cached;
            cached.index = i;
            std::string unused_death_clip;
            if (!prepare_actor(bot, animation, cached.model, cached.lod, cached.actor, cached.joints,
                               unused_death_clip)) {
                continue;
            }
            d.actor = cached.actor;
            context->UpdateSubresource(d.actor_cb.Get(), 0, nullptr, &d.actor, 0, 0);
            draw_body(*cached.model, cached.lod, animation);
            d.xray_cache.push_back(std::move(cached));
        }
        context->OMSetDepthStencilState(nullptr, 0);
        context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        context->PSSetShader(d.ps.Get(), nullptr, 0);
    }

    for (std::size_t i = 0; i < instances.size(); ++i) {
        const auto& bot = instances[i];
        if (bot.corpse_puck) continue;
        const Model* model_ptr = nullptr;
        const Model::Lod* lod = nullptr;
        std::array<glm::mat4, max_bones> joints{};
        std::string selected_death_clip;
        if (bot.xray) {
            const auto it = std::ranges::find(d.xray_cache, i, &Data::PreparedXray::index);
            if (it == d.xray_cache.end()) {
                continue;
            }
            model_ptr = it->model;
            lod = it->lod;
            d.actor = it->actor;
            joints = it->joints;
            selected_death_clip = select_death_clip(bot);
        } else if (batch_pose) {
            const auto& prepared = d.prepared_actors[i];
            if (!prepared.model) continue;
            model_ptr = prepared.model;
            selected_death_clip = prepared.death_clip;
            const auto& request = d.pose_requests[prepared.request];
            if (prepared.request < prepared_poses.size() &&
                prepared_poses[prepared.request].ready &&
                prepared_poses[prepared.request].id == bot.id &&
                prepared_poses[prepared.request].born == bot.born) {
                const auto& output = prepared_poses[prepared.request].value;
                d.actor.model = output.model;
                joints = output.joints;
                std::copy_n(output.palette.begin(), output.bone_count, d.actor.bones.begin());
            } else {
                // Do not advance animation history again on missing/cancelled output.
                prepare_pose_matrices(d.rig, request.pose, request.position, request.yaw,
                    request.scale, request.roll, request.aim_pitch_enabled, request.pitch,
                    request.head, model_ptr->inverse_bind, d.actor.model, joints, d.actor.bones);
            }
            finish_actor(bot, d.animations.at(bot.id), *model_ptr, lod, d.actor, joints);
        } else {
            auto [entry, created] = d.animations.try_emplace(bot.id);
            auto& anim = entry->second;
            if (created) {
                anim.gait.at = -1;
            }
            if (!prepare_actor(bot, anim, model_ptr, lod, d.actor, joints, selected_death_clip)) {
                continue;
            }
        }
        auto& animation = d.animations.at(bot.id);
        const auto& model = *model_ptr;
        const bool is_vulcan = bot.look == "vulcan" || (bot.look == "kayo" && bot.team_tint >= 0);
        // The Vulcan helmet texture carries its own glyph, so it takes no face overlay.
        const bool helmet_glyph = is_vulcan && model.mask;
        context->UpdateSubresource(d.actor_cb.Get(), 0, nullptr, &d.actor, 0, 0);
        context->PSSetSamplers(0, 1, d.sampler.GetAddressOf());
        draw_body(model, lod, animation);
        d.posed_rigs[bot.id] = PosedRig{d.actor.model, bot.scale, model.inverse_bind.size(), joints};
        if ((bot.look == "kayo" || is_vulcan) && !helmet_glyph && face_vfx_enabled(bot.face_vfx)) {
            // Vulcan uses kayo-face-vulcan.json; standard KAY/O uses agent-effects/kayo-face.json
            // (the real VALORANT flipbook visor), falling back to the projected visor only if missing.
            const auto& chosen_local = is_vulcan ? d.local_face_config : d.local_standard_face_config;
            const auto head_xform = model.head_effect ? model.head_effect : d.local_kayo_head_effect;
            const bool local_face = chosen_local && head_xform && d.face_model.vertex;
            const auto projected = d.face_models.find("kayo");
            const bool stock_face = !local_face && d.face_config && d.face_atlas &&
                                    projected != d.face_models.end();
            const auto& fc = local_face ? *chosen_local : *d.face_config;
            const auto fstate = local_face || stock_face
                ? step_face_state(animation.face, fc, seconds, bot.born,
                                  bot.ads || bot.scoped, bot.firing, bot.hit, bot.dead)
                : FaceState::idle;
            const auto& spec = fc.state(fstate);
            if ((local_face || stock_face) && spec.visible) {
                const unsigned frame = face_frame_index(spec, seconds - animation.face.state_start);
                const auto frame_uv = face_frame_uv(frame, spec.columns, spec.rows);
                const auto glitch_uv = face_glitch_uv(spec, fc.glitch_hz, fc.glitch_uv_scale,
                                                      seconds, bot.id);
                d.actor.options = {frame_uv.x, frame_uv.y, 1.f / float(spec.columns), 1.f / float(spec.rows)};
                if (local_face) {
                    d.actor.bones[0] = joints[d.rig.head()] * *head_xform * face_local_transform(fc);
                    d.actor.outline_rgb = {spec.color_a, spec.pixel_blue};
                    d.actor.face_options = {glitch_uv.x, glitch_uv.y, fc.emissive_gain, d.face_pixel_mask ? 1.f : 0.f};
                    d.actor.contact = {spec.color_b, 0};
                } else {
                    d.actor.outline_rgb = {0, 0, 0, 0};
                    d.actor.face_options = {glitch_uv.x, glitch_uv.y, fc.emissive_gain, 0};
                    d.actor.contact = {};
                }
                context->UpdateSubresource(d.actor_cb.Get(), 0, nullptr, &d.actor, 0, 0);
                context->RSSetState(local_face ? d.local_face_raster.Get() : d.face_raster.Get());
                context->OMSetDepthStencilState(d.face_depth.Get(), 0);
                context->OMSetBlendState(d.face_blend.Get(), nullptr, UINT_MAX);
                context->PSSetShader(d.face_ps.Get(), nullptr, 0);
                if (local_face) {
                    d.face_model.albedo = d.face_atlases.at(spec.atlas_path);
                    d.face_model.orm = d.face_pixel_mask;
                    draw_model(context, d.face_model);
                } else {
                    ID3D11ShaderResourceView* face_images[]{d.face_atlas.Get()};
                    context->PSSetShaderResources(0, 1, face_images);
                    draw_geometry(context, lod ? lod->visor : projected->second);
                }
                context->RSSetState(d.raster.Get());
                context->OMSetDepthStencilState(nullptr, 0);
                context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
                context->PSSetShader(d.ps.Get(), nullptr, 0);
            }
        }
        std::optional<glm::vec3> gun_muzzle;
        const auto gun = bot.dead && d.rig.death_hides_gun(selected_death_clip, bot.death_age)
            ? std::span<const Model>{}
            : d.gun(context, bot.weapon, bot.stock_weapon, bot.skin, &gun_muzzle);
        if (!gun.empty()) {
            if (gun_muzzle && !bot.dead) {
                d.muzzles[bot.id] = pose_world_socket(d.actor.model, joints[d.rig.weapon_bone()], *gun_muzzle);
            }
            d.actor.bones = joints;
            d.actor.outline_rgb = {0, 0, 0, 0};
            d.actor.team_tint = {0, 0, 0, 0};
            context->PSSetSamplers(0, 1, d.gun_sampler.GetAddressOf());
            for (const auto& part : gun) {
                draw_weapon_part(part);
            }
        }
    }
    // Old IDs can accumulate in endless drills, including bots killed while already off camera.
    std::erase_if(d.animations, [seconds](const auto& pair) {
        return seconds - pair.second.gait.at > .25;
    });
}

}
