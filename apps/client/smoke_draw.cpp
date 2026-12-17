#include "smoke_draw.hpp"

#include "drill_draw.hpp"

#include "av/render/smoke_effect.hpp"
#include "av/assets/image.hpp"
#include <d3dcompiler.h>
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <optional>
#include <string>
#include <unordered_map>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace aimval {
namespace {

constexpr char sprite_shader[] = R"(
    cbuffer SmokeFrame : register(b0) {
        row_major float4x4 view_projection;
        float4 camera_right;
        float4 camera_up;
    };
    Texture2D smokeTexture : register(t0);
    SamplerState smokeSampler : register(s0);
    struct Vertex {
        float3 position : POSITION;
        float2 corner : TEXCOORD0;
        float4 color : COLOR0;
        float4 params : TEXCOORD1;
        float4 rect : TEXCOORD2;
    };
    struct Pixel {
        float4 position : SV_POSITION;
        float2 uv : TEXCOORD0;
        float4 color : COLOR0;
        nointerpolation float masked : TEXCOORD1;
    };
    Pixel vs(Vertex v) {
        float s = sin(v.params.z), c = cos(v.params.z);
        float2 rotated = float2(v.corner.x * c - v.corner.y * s,
                                v.corner.x * s + v.corner.y * c);
        float3 world = v.position + camera_right.xyz * (rotated.x * v.params.x)
                     + camera_up.xyz * (rotated.y * v.params.y);
        Pixel o;
        o.position = mul(float4(world, 1), view_projection);
        o.uv = v.rect.xy + (v.corner + .5) * v.rect.zw;
        o.color = v.color;
        o.masked = v.params.w;
        return o;
    }
    float4 ps(Pixel i) : SV_TARGET {
        float4 sampleColor = smokeTexture.Sample(smokeSampler, i.uv);
        if (i.masked > .5 && sampleColor.a < .35) discard;
        float alpha = i.color.a * sampleColor.a;
        if (alpha < .001) discard;
        // The smoke textures are masks (channel packed), not colour; the colour comes from the
        // emitter. Multiplying them in gives rainbow masks.
        return float4(i.color.rgb, alpha);
    }
)";

constexpr char mesh_shader[] = R"(
    cbuffer SmokeMesh : register(b0) {
        row_major float4x4 view_projection;
        row_major float4x4 world;
        float4 color;
        float4 uv_transform;
        float4 flags;
    };
    Texture2D smokeTexture : register(t0);
    SamplerState smokeSampler : register(s0);
    struct Vertex { float3 position : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD0; };
    struct Pixel {
        float4 position : SV_POSITION;
        float2 uv : TEXCOORD0;
        float4 color : COLOR0;
        nointerpolation float masked : TEXCOORD1;
    };
    Pixel vs(Vertex v) {
        Pixel o;
        o.position = mul(mul(float4(v.position, 1), world), view_projection);
        o.uv = uv_transform.xy + v.uv * uv_transform.zw;
        o.color = color;
        o.masked = flags.x;
        return o;
    }
    float4 ps(Pixel i) : SV_TARGET {
        float4 sampleColor = smokeTexture.Sample(smokeSampler, i.uv);
        if (i.masked > .5 && sampleColor.a < .35) discard;
        float alpha = i.color.a * sampleColor.a;
        if (alpha < .001) discard;
        return float4(i.color.rgb, alpha);
    }
)";

struct FrameConstants {
    XMFLOAT4X4 view_projection;
    XMFLOAT4 right;
    XMFLOAT4 up;
};

struct MeshConstants {
    XMFLOAT4X4 view_projection;
    XMFLOAT4X4 world;
    XMFLOAT4 color;
    XMFLOAT4 uv_transform;
    XMFLOAT4 flags;
};

struct SpriteVertex {
    float position[3];
    float corner[2];
    float color[4];
    float params[4];
    float rect[4];
};

struct MeshVertex {
    float position[3];
    float normal[3];
    float uv[2];
};

void require(HRESULT result, const char* what)
{
    if (FAILED(result)) throw std::runtime_error(std::string("Smoke VFX: ") + what);
}

XMMATRIX view_projection(const av::MapCamera& camera, unsigned width, unsigned height)
{
    const auto direction = av::map_forward(camera.yaw, camera.pitch);
    auto view = XMMatrixLookToRH(
        XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1.f),
        XMVectorSet(direction[0], direction[1], direction[2], 0.f),
        XMVectorSet(0.f, 1.f, 0.f, 0.f));
    if (camera.roll != 0.f) view = view * XMMatrixRotationZ(camera.roll);
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360.f)) * 9.f / 16.f;
    const auto projection = XMMatrixPerspectiveFovRH(
        std::atan(tan_y) * 2.f, float(width) / float(height), .1f, av::map_camera_far);
    return view * projection;
}

ComPtr<ID3D11ShaderResourceView> load_texture(ID3D11Device* device, const std::filesystem::path& file)
{
    try {
        const auto bytes = av::assets::read_asset_bytes(file);
        auto texture = av::assets::decode_image(bytes, file.filename().string(),
                                                av::assets::ImageUsage::linear);
        if (texture.mips.empty()) return nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = texture.mips.front().width;
        desc.Height = texture.mips.front().height;
        desc.MipLevels = static_cast<UINT>(texture.mips.size());
        desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        std::vector<D3D11_SUBRESOURCE_DATA> subresources;
        for (const auto& mip : texture.mips) {
            subresources.push_back({mip.bytes.data(), mip.width * 4, 0});
        }
        ComPtr<ID3D11Texture2D> image;
        if (FAILED(device->CreateTexture2D(&desc, subresources.data(), &image))) return nullptr;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device->CreateShaderResourceView(image.Get(), nullptr, &view))) return nullptr;
        return view;
    } catch (const std::exception&) {
        return nullptr;
    }
}

} // namespace

struct SmokeDraw::Impl {
    struct MeshBuffers {
        ComPtr<ID3D11Buffer> vertices;
        ComPtr<ID3D11Buffer> indices;
        UINT indices_count = 0;
    };
    struct LoadedPack {
        av::render::SmokePack pack;
        std::vector<ComPtr<ID3D11ShaderResourceView>> textures;
        std::vector<MeshBuffers> meshes;
        bool enemy = true;
    };

    ComPtr<ID3D11VertexShader> sprite_vs;
    ComPtr<ID3D11PixelShader> sprite_ps;
    ComPtr<ID3D11VertexShader> mesh_vs;
    ComPtr<ID3D11PixelShader> mesh_ps;
    ComPtr<ID3D11InputLayout> sprite_layout;
    ComPtr<ID3D11InputLayout> mesh_layout;
    ComPtr<ID3D11Buffer> frame_constants;
    ComPtr<ID3D11Buffer> mesh_constants;
    ComPtr<ID3D11Buffer> sprite_vertices;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11BlendState> alpha_blend;
    ComPtr<ID3D11BlendState> additive_blend;
    ComPtr<ID3D11BlendState> modulate_blend;
    ComPtr<ID3D11DepthStencilState> depth_state;
    ComPtr<ID3D11RasterizerState> raster_state;

    ID3D11Device* device = nullptr;
    std::filesystem::path root;
    std::array<std::optional<LoadedPack>, 4 * 2> packs;
    std::array<bool, 4 * 2> attempted{};
    std::unordered_map<std::string, std::pair<const LoadedPack*, av::render::SmokeEffect>> effects;

    void create_device(ID3D11Device* device);
    const LoadedPack* load(ID3D11Device* device, const std::filesystem::path& root, int agent,
                           bool enemy);
    void render(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                unsigned width, unsigned height, const av::MapCamera&,
                const std::vector<CloudburstVisual>& clouds);
};

void SmokeDraw::Impl::create_device(ID3D11Device* device)
{
    auto compile_text = [](const char* source, const char* entry, const char* target) {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> error;
        const auto result = D3DCompile(source, std::strlen(source), "smoke", nullptr, nullptr,
                                       entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                       &blob, &error);
        if (FAILED(result)) throw std::runtime_error("Smoke VFX shader compile");
        return blob;
    };
    const auto s_vs = compile_text(sprite_shader, "vs", "vs_5_0");
    const auto s_ps = compile_text(sprite_shader, "ps", "ps_5_0");
    const auto m_vs = compile_text(mesh_shader, "vs", "vs_5_0");
    const auto m_ps = compile_text(mesh_shader, "ps", "ps_5_0");
    require(device->CreateVertexShader(s_vs->GetBufferPointer(), s_vs->GetBufferSize(), nullptr,
                                       &sprite_vs), "sprite vertex shader");
    require(device->CreatePixelShader(s_ps->GetBufferPointer(), s_ps->GetBufferSize(), nullptr,
                                      &sprite_ps), "sprite pixel shader");
    require(device->CreateVertexShader(m_vs->GetBufferPointer(), m_vs->GetBufferSize(), nullptr,
                                       &mesh_vs), "mesh vertex shader");
    require(device->CreatePixelShader(m_ps->GetBufferPointer(), m_ps->GetBufferSize(), nullptr,
                                      &mesh_ps), "mesh pixel shader");

    const D3D11_INPUT_ELEMENT_DESC sprite_elements[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(SpriteVertex, position),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(SpriteVertex, corner),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(SpriteVertex, color),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(SpriteVertex, params),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(SpriteVertex, rect),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require(device->CreateInputLayout(sprite_elements, static_cast<UINT>(std::size(sprite_elements)),
                                      s_vs->GetBufferPointer(), s_vs->GetBufferSize(),
                                      &sprite_layout), "sprite input layout");
    const D3D11_INPUT_ELEMENT_DESC mesh_elements[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(MeshVertex, position),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(MeshVertex, normal),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(MeshVertex, uv),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require(device->CreateInputLayout(mesh_elements, static_cast<UINT>(std::size(mesh_elements)),
                                      m_vs->GetBufferPointer(), m_vs->GetBufferSize(),
                                      &mesh_layout), "mesh input layout");

    const D3D11_BUFFER_DESC frame_desc{sizeof(FrameConstants), D3D11_USAGE_DEFAULT,
                                       D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&frame_desc, nullptr, &frame_constants), "frame constants");
    const D3D11_BUFFER_DESC mesh_desc{sizeof(MeshConstants), D3D11_USAGE_DEFAULT,
                                      D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&mesh_desc, nullptr, &mesh_constants), "mesh constants");
    const D3D11_BUFFER_DESC sprite_desc{sizeof(SpriteVertex) * 8192, D3D11_USAGE_DYNAMIC,
                                        D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE};
    require(device->CreateBuffer(&sprite_desc, nullptr, &sprite_vertices), "sprite vertices");

    D3D11_SAMPLER_DESC sampler_desc{};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW =
        D3D11_TEXTURE_ADDRESS_WRAP;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&sampler_desc, &sampler), "sampler");

    auto blend = [&](D3D11_BLEND source, D3D11_BLEND destination,
                     ComPtr<ID3D11BlendState>& state) {
        D3D11_BLEND_DESC desc{};
        desc.RenderTarget[0].BlendEnable = TRUE;
        desc.RenderTarget[0].SrcBlend = source;
        desc.RenderTarget[0].DestBlend = destination;
        desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        require(device->CreateBlendState(&desc, &state), "blend");
    };
    blend(D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, alpha_blend);
    blend(D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_ONE, additive_blend);
    blend(D3D11_BLEND_DEST_COLOR, D3D11_BLEND_ZERO, modulate_blend);

    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = TRUE;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    require(device->CreateDepthStencilState(&depth, &depth_state), "depth state");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    require(device->CreateRasterizerState(&raster, &raster_state), "raster state");
}

static std::filesystem::path pack_file(const std::filesystem::path& root, int agent, bool enemy);

const SmokeDraw::Impl::LoadedPack* SmokeDraw::Impl::load(ID3D11Device* device,
                                                         const std::filesystem::path& root,
                                                         int agent, bool enemy)
{
    const auto index = std::size_t(agent) * 2 + (enemy ? 1 : 0);
    if (index >= packs.size()) return nullptr;
    if (attempted[index]) return packs[index] ? &*packs[index] : nullptr;
    attempted[index] = true;
    const auto file = pack_file(root, agent, enemy);
    auto loaded = av::render::load_smoke_pack(file);
    if (!loaded) {
        packs[index] = std::nullopt;
        return nullptr;
    }
    LoadedPack pack;
    pack.enemy = enemy;
    pack.pack = std::move(*loaded);
    for (const auto& material : pack.pack.materials) {
        if (material.image < 0) {
            pack.textures.push_back(nullptr);
            continue;
        }
        pack.textures.push_back(load_texture(device, file.parent_path() / material.texture));
    }
    for (const auto& mesh : pack.pack.meshes) {
        MeshBuffers buffers;
        std::vector<MeshVertex> vertices;
        vertices.reserve(mesh.vertices.size());
        for (const auto& vertex : mesh.vertices) {
            vertices.push_back({vertex.position[0], vertex.position[1], vertex.position[2],
                                vertex.normal[0], vertex.normal[1], vertex.normal[2],
                                vertex.uv[0], vertex.uv[1]});
        }
        const D3D11_BUFFER_DESC vertex_desc{
            static_cast<UINT>(vertices.size() * sizeof(MeshVertex)), D3D11_USAGE_IMMUTABLE,
            D3D11_BIND_VERTEX_BUFFER};
        const D3D11_SUBRESOURCE_DATA vertex_data{vertices.data(), 0, 0};
        if (FAILED(device->CreateBuffer(&vertex_desc, &vertex_data, &buffers.vertices))) continue;
        const D3D11_BUFFER_DESC index_desc{
            static_cast<UINT>(mesh.indices.size() * sizeof(std::uint32_t)),
            D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER};
        const D3D11_SUBRESOURCE_DATA index_data{mesh.indices.data(), 0, 0};
        if (FAILED(device->CreateBuffer(&index_desc, &index_data, &buffers.indices))) continue;
        buffers.indices_count = static_cast<UINT>(mesh.indices.size());
        pack.meshes.push_back(std::move(buffers));
    }
    packs[index] = std::move(pack);
    return &*packs[index];
}

static std::filesystem::path pack_file(const std::filesystem::path& root, int agent, bool enemy)
{
    static constexpr const char* agents[]{"omen", "clove", "brimstone", "jett"};
    const auto name = std::string(agents[std::clamp(agent, 0, 3)]) + (enemy ? "-enemy" : "-ally");
    return root / (name + ".json");
}

SmokeDraw::SmokeDraw(ID3D11Device* device, const std::filesystem::path& pack_root)
    : impl_(std::make_unique<Impl>())
{
    impl_->create_device(device);
    impl_->device = device;
    impl_->root = pack_root / "effects/smokes";
    for (int agent = 0; agent < 4; ++agent) {
        impl_->load(device, impl_->root, agent, true);
        impl_->load(device, impl_->root, agent, false);
    }
}

SmokeDraw::~SmokeDraw() = default;

bool SmokeDraw::available(int agent) const
{
    return available(agent, true) || available(agent, false);
}

bool SmokeDraw::available(int agent, bool enemy) const
{
    if (!impl_ || agent < 0 || agent > 3) return false;
    const auto index = std::size_t(agent) * 2 + (enemy ? 1 : 0);
    return impl_->attempted[index] ? impl_->packs[index].has_value() : false;
}

void SmokeDraw::clear()
{
    if (impl_) impl_->effects.clear();
}

void SmokeDraw::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                     ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                     const av::MapCamera& camera, const std::vector<CloudburstVisual>& clouds)
{
    (void)target;
    if (!impl_ || clouds.empty()) return;
    impl_->render(context, target, depth, width, height, camera, clouds);
}

void SmokeDraw::Impl::render(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                             ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                             const av::MapCamera& camera,
                             const std::vector<CloudburstVisual>& clouds)
{
    (void)target;
    std::unordered_map<std::string, std::pair<const LoadedPack*, av::render::SmokeEffect>> next;
    struct Visual {
        const LoadedPack* pack = nullptr;
        const av::render::SmokeEffect* effect = nullptr;
        std::array<float, 3> offset{};
    };
    std::vector<Visual> visuals;
    for (const auto& cloud : clouds) {
        const int agent = int(cloud.tint) - 1;
        if (agent < 0 || agent > 3) continue;
        const auto* pack = load(device, root, agent, true);
        if (!pack) continue;
        char key[160];
        std::snprintf(key, sizeof key, "%d|%.1f|%.1f|%.1f", agent, cloud.position.x * 10.f,
                      cloud.position.y * 10.f, cloud.position.z * 10.f);
        auto& slot = next[std::string(key)];
        if (!slot.first) {
            auto found = effects.find(key);
            if (found != effects.end()) {
                slot = std::move(found->second);
            } else {
                slot.first = pack;
                slot.second = av::render::SmokeEffect(&pack->pack, float(cloud.duration),
                                                      float(cloud.contract), float(cloud.radius));
            }
        }
        slot.first = pack;
        const float age = float(cloud.age);
        slot.second.simulate_to(age);
        visuals.push_back({pack, &slot.second,
                           {float(cloud.position.x), float(cloud.position.y),
                            float(cloud.position.z)}});
    }
    effects = std::move(next);
    if (visuals.empty()) return;

    const auto vp = view_projection(camera, width, height);
    FrameConstants frame{};
    XMStoreFloat4x4(&frame.view_projection, vp);
    const auto direction = av::map_forward(camera.yaw, camera.pitch);
    auto forward = XMVectorSet(direction[0], direction[1], direction[2], 0);
    auto right = XMVector3Normalize(XMVector3Cross(forward, XMVectorSet(0, 1, 0, 0)));
    auto up = XMVector3Normalize(XMVector3Cross(right, forward));
    if (camera.roll != 0) {
        const auto roll = XMMatrixRotationZ(camera.roll);
        right = XMVector3TransformNormal(right, roll);
        up = XMVector3TransformNormal(up, roll);
    }
    XMStoreFloat4(&frame.right, right);
    XMStoreFloat4(&frame.up, up);

    D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster_state.Get());
    context->OMSetDepthStencilState(depth_state.Get(), 0);
    context->PSSetSamplers(0, 1, sampler.GetAddressOf());
    if (depth) context->OMSetRenderTargets(1, &target, depth);
    else context->OMSetRenderTargets(1, &target, nullptr);
    ID3D11Buffer* frame_buffer = frame_constants.Get();
    context->VSSetConstantBuffers(0, 1, &frame_buffer);

    auto set_blend = [&](av::render::SmokeBlend blend) {
        const float factor[4]{1, 1, 1, 1};
        context->OMSetBlendState(blend == av::render::SmokeBlend::additive ? additive_blend.Get()
                                  : blend == av::render::SmokeBlend::modulate ? modulate_blend.Get()
                                  : alpha_blend.Get(), factor, 0xffffffff);
    };

    for (const auto& visual : visuals) {
        const auto& draws = visual.effect->draws();
        for (const auto& draw : draws) {
            if (draw.particles.empty() || !draw.material) continue;
            const auto& pack = *visual.pack;
            const int material_index = int(draw.material - pack.pack.materials.data());
            ID3D11ShaderResourceView* texture = material_index >= 0
                && material_index < int(pack.textures.size()) ? pack.textures[material_index].Get()
                : nullptr;
            const bool masked = draw.material->blend == av::render::SmokeBlend::masked;
            // The warning triangles are single-triangle masks drawn as triangle geometry upstream;
            // a billboard quad would show a solid square, so skip them.
            if (!draw.meshParticle
                && draw.material->name.find("Triangles") != std::string::npos) {
                continue;
            }
            set_blend(draw.material->blend);

            if (!draw.meshParticle) {
                std::vector<SpriteVertex> vertices;
                vertices.reserve(draw.particles.size() * 6);
                const int sub_x = std::max(1, draw.emitter->subX);
                const int sub_y = std::max(1, draw.emitter->subY);
                for (const auto& particle : draw.particles) {
                    const int index = int(std::floor(particle.subU));
                    const int column = sub_x > 1 ? index % sub_x : 0;
                    const int row = sub_y > 1 ? (index / sub_x) % sub_y : 0;
                    const float rect[4]{float(column) / float(sub_x), float(row) / float(sub_y),
                                        1.f / float(sub_x), 1.f / float(sub_y)};
                    const float width_m = particle.size[0];
                    const float params[4]{width_m, width_m, particle.rotation,
                                          masked ? 1.f : 0.f};
                    const auto& tint = draw.material->tint;
                    const float color[4]{particle.color[0] * tint[0],
                                         particle.color[1] * tint[1],
                                         particle.color[2] * tint[2], particle.alpha};
                    const float corners[6][2]{{-.5f, -.5f}, {.5f, -.5f}, {.5f, .5f},
                                              {-.5f, -.5f}, {.5f, .5f}, {-.5f, .5f}};
                    for (const auto& corner : corners) {
                        SpriteVertex vertex{};
                        vertex.position[0] = particle.position[0] + visual.offset[0];
                        vertex.position[1] = particle.position[1] + visual.offset[1];
                        vertex.position[2] = particle.position[2] + visual.offset[2];
                        vertex.corner[0] = corner[0];
                        vertex.corner[1] = corner[1];
                        std::memcpy(vertex.color, color, sizeof color);
                        std::memcpy(vertex.params, params, sizeof params);
                        std::memcpy(vertex.rect, rect, sizeof rect);
                        vertices.push_back(vertex);
                    }
                    if (vertices.size() + 6 > 8192) break;
                }
                if (vertices.empty()) continue;
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(context->Map(sprite_vertices.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                         &mapped))) continue;
                std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(SpriteVertex));
                context->Unmap(sprite_vertices.Get(), 0);
                const UINT stride = sizeof(SpriteVertex);
                const UINT offset = 0;
                ID3D11Buffer* buffer = sprite_vertices.Get();
                context->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
                context->IASetInputLayout(sprite_layout.Get());
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->VSSetShader(sprite_vs.Get(), nullptr, 0);
                context->PSSetShader(sprite_ps.Get(), nullptr, 0);
                context->PSSetShaderResources(0, 1, &texture);
                context->UpdateSubresource(frame_constants.Get(), 0, nullptr, &frame, 0, 0);
                context->Draw(static_cast<UINT>(vertices.size()), 0);
            } else {
                if (!draw.mesh) continue;
                const auto mesh_index = draw.mesh - pack.pack.meshes.data();
                if (mesh_index < 0 || mesh_index >= int(pack.meshes.size())) continue;
                const auto& buffers = pack.meshes[std::size_t(mesh_index)];
                const int sub_x = std::max(1, draw.emitter->subX);
                const int sub_y = std::max(1, draw.emitter->subY);
                context->IASetInputLayout(mesh_layout.Get());
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                const UINT stride = sizeof(MeshVertex);
                const UINT offset = 0;
                ID3D11Buffer* vertex_buffer = buffers.vertices.Get();
                context->IASetVertexBuffers(0, 1, &vertex_buffer, &stride, &offset);
                context->IASetIndexBuffer(buffers.indices.Get(), DXGI_FORMAT_R32_UINT, 0);
                context->VSSetShader(mesh_vs.Get(), nullptr, 0);
                context->PSSetShader(mesh_ps.Get(), nullptr, 0);
                context->PSSetShaderResources(0, 1, &texture);
                ID3D11Buffer* constants = mesh_constants.Get();
                context->VSSetConstantBuffers(0, 1, &constants);
                context->PSSetConstantBuffers(0, 1, &constants);
                for (const auto& particle : draw.particles) {
                    const int index = int(std::floor(particle.subU));
                    const int column = sub_x > 1 ? index % sub_x : 0;
                    const int row = sub_y > 1 ? (index / sub_x) % sub_y : 0;
                    MeshConstants constants_data{};
                    std::memcpy(&constants_data.view_projection, &vp, sizeof(XMFLOAT4X4));
                    const auto world = XMMatrixScaling(particle.size[0], particle.size[1],
                                                       particle.size[2])
                        * XMMatrixRotationRollPitchYaw(particle.meshRotation[1],
                                                       particle.meshRotation[2],
                                                       particle.meshRotation[0])
                        * XMMatrixTranslation(particle.position[0] + visual.offset[0],
                                              particle.position[1] + visual.offset[1],
                                              particle.position[2] + visual.offset[2]);
                    XMStoreFloat4x4(&constants_data.world, world);
                    const auto& tint = draw.material->tint;
                    constants_data.color = {particle.color[0] * tint[0],
                                            particle.color[1] * tint[1],
                                            particle.color[2] * tint[2], particle.alpha};
                    constants_data.uv_transform = {float(column) / float(sub_x),
                                                   float(row) / float(sub_y),
                                                   1.f / float(sub_x), 1.f / float(sub_y)};
                    constants_data.flags = {masked ? 1.f : 0.f, 0, 0, 0};
                    context->UpdateSubresource(mesh_constants.Get(), 0, nullptr, &constants_data,
                                               0, 0);
                    context->DrawIndexed(buffers.indices_count, 0, 0);
                }
            }
        }
    }
    context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    context->OMSetDepthStencilState(nullptr, 0);
}

} // namespace aimval
