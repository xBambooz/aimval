#include "corpse_puck.hpp"

#include "av/assets/image.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/glb.hpp"
#include "av/core/log.hpp"

#include <DirectXMath.h>
#include <d3dcompiler.h>
#include <glm/gtc/type_ptr.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>

namespace av::vfx {
namespace {
using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr char shader[] = R"(
cbuffer Frame : register(b0) {
    row_major float4x4 projection;
    float4 origin;
    float4 eye;
    float4 settings;
};
Texture2D baseTex : register(t0);
Texture2D alphaTex : register(t1);
Texture2D noiseTex : register(t2);
SamplerState samp : register(s0);
SamplerState clamped : register(s1);
struct Vertex { float3 pos : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD; };
struct Pixel { float4 pos : SV_POSITION; float3 world : TEXCOORD0; float3 normal : TEXCOORD1; float2 uv : TEXCOORD2; };
Pixel vs(Vertex v) {
    Pixel o; o.world = v.pos + origin.xyz; o.pos = mul(float4(o.world, 1), projection);
    o.normal = v.normal; o.uv = v.uv; return o;
}
float4 ps(Pixel p) : SV_TARGET {
    if (settings.x < 0.5) {
        float4 c = baseTex.Sample(samp, p.uv);
        float mask = alphaTex.Sample(samp, p.uv).r;
        return float4(c.rgb * (0.55 + 0.45 * saturate(p.normal.y)) + c.rgb * mask * 0.1, 1);
    }
    float fade = settings.z;
    if (settings.x < 1.5) {
        float4 c = baseTex.Sample(samp, p.uv + float2(0, settings.y * 0.5));
        float noise = noiseTex.Sample(samp, p.uv * 20 + float2(0, settings.y * 10)).r;
        float rim = abs(dot(normalize(p.normal), normalize(eye.xyz - p.world)));
        float a = saturate(alphaTex.Sample(clamped, p.uv).r * noise * rim * fade * settings.w);
        return float4(pow(max(c.rgb, 0), 0.5) * float3(0.55, 0.88, 1.0), a);
    }
    if (settings.x < 2.5) {
        float4 c = baseTex.Sample(clamped, float2(p.uv.x, p.uv.y - 0.1));
        float noise = noiseTex.Sample(samp, p.uv * 30 + float2(0, settings.y * 10)).r;
        float2 auv = float2(1 - p.uv.y, p.uv.x);
        float beam = pow(max(alphaTex.Sample(clamped, auv).r, 0), 1.1);
        float a = saturate(beam * noise * c.a * fade);
        return float4(c.rgb * 2, a);
    }
    float2 d = (p.uv - 0.5) * 4.0;
    float2 polar = float2(atan2(d.y, d.x) / 6.2831853 + 0.5, length(d));
    float ring = alphaTex.Sample(clamped, float2(polar.x * 3, saturate(polar.y * 0.3))).r;
    return float4(0.45, 0.85, 1, saturate(ring * 0.2 * fade));
}
)";

struct Vertex { XMFLOAT3 pos, normal; XMFLOAT2 uv; };
struct Constants { XMFLOAT4X4 projection; XMFLOAT4 origin, eye, settings; };
struct Mesh { ComPtr<ID3D11Buffer> vertices, indices; unsigned count{}; };

void require(HRESULT result, const char* action) {
    if (FAILED(result)) throw std::runtime_error(action);
}

ComPtr<ID3DBlob> compile(const char* name, const char* profile) {
    ComPtr<ID3DBlob> out, errors;
    const auto result = D3DCompile(shader, sizeof(shader) - 1, "Corpse puck", nullptr, nullptr,
                                   name, profile, 0, 0, &out, &errors);
    if (FAILED(result) && errors) throw std::runtime_error(static_cast<char*>(errors->GetBufferPointer()));
    require(result, "Compile corpse shader");
    return out;
}

Mesh load_mesh(ID3D11Device* device, const fs::path& path, float scale = 1) {
    const auto scene = assets::load_glb(path);
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    for (const auto& node : scene.nodes) {
        if (node.mesh == assets::no_index) continue;
        const auto transform = glm::make_mat4(node.world.data());
        for (const auto& part : scene.meshes.at(node.mesh).primitives) {
            if (part.mode != 4) continue;
            const auto first = static_cast<std::uint32_t>(vertices.size());
            for (const auto& v : part.vertices) {
                const auto p = transform * glm::vec4(glm::make_vec3(v.position.data()), 1);
                const auto n = glm::mat3(transform) * glm::make_vec3(v.normal.data());
                vertices.push_back({{p.x * scale, p.y * scale, p.z * scale}, {n.x, n.y, n.z}, {v.uv0[0], v.uv0[1]}});
            }
            for (const auto i : part.indices) {
                if (i >= part.vertices.size()) throw std::runtime_error("Invalid corpse mesh index");
                indices.push_back(first + i);
            }
        }
    }
    if (indices.empty()) throw std::runtime_error("Empty corpse mesh");
    Mesh result;
    D3D11_BUFFER_DESC desc{static_cast<UINT>(vertices.size() * sizeof(Vertex)), D3D11_USAGE_IMMUTABLE,
                           D3D11_BIND_VERTEX_BUFFER};
    D3D11_SUBRESOURCE_DATA init{vertices.data()};
    require(device->CreateBuffer(&desc, &init, &result.vertices), "Create corpse vertices");
    desc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(std::uint32_t));
    desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    init.pSysMem = indices.data();
    require(device->CreateBuffer(&desc, &init, &result.indices), "Create corpse indices");
    result.count = static_cast<unsigned>(indices.size());
    return result;
}

ComPtr<ID3D11ShaderResourceView> image(ID3D11Device* device, const fs::path& path, bool color) {
    const auto bytes = read_bytes(path);
    const auto texture = assets::decode_image(bytes, path.string(), color ? assets::ImageUsage::color : assets::ImageUsage::linear);
    const auto& mip = texture.mips.front();
    D3D11_TEXTURE2D_DESC desc{mip.width, mip.height, 1, 1,
        color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
    D3D11_SUBRESOURCE_DATA init{mip.bytes.data(), mip.width * 4};
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> view;
    require(device->CreateTexture2D(&desc, &init, &tex), "Create corpse texture");
    require(device->CreateShaderResourceView(tex.Get(), nullptr, &view), "Create corpse texture view");
    return view;
}
}

struct CorpsePuck::Data {
    Mesh puck, cone;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants, quad;
    ComPtr<ID3D11SamplerState> sampler, clamped_sampler;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depth;
    ComPtr<ID3D11DepthStencilState> opaque_depth;
    ComPtr<ID3D11BlendState> blend, additive;
    ComPtr<ID3D11ShaderResourceView> base, mask, noise, edge, gradient, beam, ring;
    std::map<std::string, ComPtr<ID3D11ShaderResourceView>, std::less<>> portraits;
};

CorpsePuck::CorpsePuck(ID3D11Device* device, const fs::path& root) {
    const auto layers = FileLayers::upward(root);
    const auto resolve = [&](const fs::path& path) {
        const auto file = layers.resolve(fs::path("vfx/corpse") / path);
        if (!file) throw std::runtime_error("Missing corpse asset: " + path.string());
        return *file;
    };
    if (!layers.resolve("vfx/corpse/gltf/ShooterGame/Content/VFX/Meshes/ChinaCorpse_SM.glb")) return;
    try {
        auto d = std::make_unique<Data>();
        const fs::path mesh = "gltf/ShooterGame/Content/VFX/Meshes";
        const fs::path tex = "textures/ShooterGame/Content/VFX/Textures";
        d->puck = load_mesh(device, resolve(mesh / "ChinaCorpse_SM.glb"));
        d->cone = load_mesh(device, resolve(mesh / "ChinaCorpse_Light_SM.glb"), .4f);
        d->base = image(device, resolve(tex / "Old/T_ChinaCorpseProxy.png"), true);
        d->mask = image(device, resolve(tex / "Old/T_ChinaCorpseProxy_Mask.png"), false);
        d->noise = image(device, resolve(tex / "Old/Static_TEX.png"), false);
        d->edge = image(device, resolve(tex / "NoiseDissolve/HardEdges_TEX.png"), false);
        d->gradient = image(device, resolve(tex / "AlphaGradient/T_Mask_Gradient_Falloff.png"), false);
        d->beam = image(device, resolve(tex / "AlphaGradient/Gradient3soft_Beam_TEX.png"), false);
        d->ring = image(device, resolve(tex / "Mask/BeamGlow_TEX.png"), false);
        const fs::path thumbs = "textures/ShooterGame/Content/UI/Shared/Icons/Character/Thumbnails";
        for (const auto& [id, name] : {
                 std::pair{"breach", "Breach"}, {"brimstone", "Sarge"}, {"chamber", "Chamber"},
                 {"clove", "Clove"}, {"cypher", "Gumshoe"}, {"deadlock", "Deadlock"},
                 {"fade", "Fade"}, {"gekko", "Gekko"}, {"harbor", "Mage"}, {"iso", "Iso"},
                 {"jett", "Wushu"}, {"kayo", "Grenadier"}, {"killjoy", "Killjoy"},
                 {"miks", "Miks"}, {"neon", "Neon"}, {"omen", "Wraith"},
                 {"phoenix", "Phoenix"}, {"raze", "Raze"}, {"reyna", "Reyna"},
                 {"sage", "Thorne"}, {"skye", "Guide_256"}, {"sova", "Hunter"},
                 {"vyse", "Vyse"}, {"yoru", "Stealth"}, {"bot", "Bot"}}) {
            const auto file = layers.resolve(fs::path("vfx/corpse") / thumbs / (std::string("TX_Character_Thumb_") + name + ".png"));
            if (file) d->portraits.emplace(id, image(device, *file, true));
        }
        const auto vs = compile("vs", "vs_5_0"), ps = compile("ps", "ps_5_0");
        require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &d->vs), "Create corpse VS");
        require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &d->ps), "Create corpse PS");
        const D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, pos)},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal)},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv)}};
        require(device->CreateInputLayout(elements, 3, vs->GetBufferPointer(), vs->GetBufferSize(), &d->layout), "Create corpse layout");
        D3D11_BUFFER_DESC desc{sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
        require(device->CreateBuffer(&desc, nullptr, &d->constants), "Create corpse constants");
        desc = {6 * sizeof(Vertex), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER};
        require(device->CreateBuffer(&desc, nullptr, &d->quad), "Create corpse quad");
        D3D11_SAMPLER_DESC sampler{}; sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&sampler, &d->sampler), "Create corpse sampler");
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        require(device->CreateSamplerState(&sampler, &d->clamped_sampler), "Create corpse clamped sampler");
        D3D11_RASTERIZER_DESC raster{}; raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
        require(device->CreateRasterizerState(&raster, &d->raster), "Create corpse raster");
        D3D11_DEPTH_STENCIL_DESC depth{}; depth.DepthEnable = TRUE; depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        require(device->CreateDepthStencilState(&depth, &d->depth), "Create corpse depth");
        depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        require(device->CreateDepthStencilState(&depth, &d->opaque_depth), "Create corpse opaque depth");
        D3D11_BLEND_DESC blend{}; blend.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
            D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        require(device->CreateBlendState(&blend, &d->blend), "Create corpse blend");
        blend.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
        require(device->CreateBlendState(&blend, &d->additive), "Create corpse additive blend");
        data_ = std::move(d);
    } catch (const std::exception& e) { av::log(av::LogLevel::warning, e.what()); }
}

CorpsePuck::~CorpsePuck() = default;

void CorpsePuck::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                      ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                      const MapCamera& camera, std::span<const agents::Instance> instances) {
    if (!data_ || !width || !height) return;
    auto& d = *data_;
    const auto fwd = map_forward(camera.yaw, camera.pitch);
    const auto view = XMMatrixLookToRH(XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1),
        XMVectorSet(fwd[0], fwd[1], fwd[2], 0), XMVectorSet(0, 1, 0, 0));
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
    Constants cb{};
    XMStoreFloat4x4(&cb.projection, view * XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2, float(width) / height, .1f, 200));
    cb.eye = {camera.eye[0], camera.eye[1], camera.eye[2], 1};
    context->OMSetRenderTargets(1, &target, depth);
    context->OMSetDepthStencilState(d.depth.Get(), 0);
    context->OMSetBlendState(d.blend.Get(), nullptr, UINT_MAX);
    context->RSSetState(d.raster.Get());
    context->IASetInputLayout(d.layout.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(d.vs.Get(), nullptr, 0); context->PSSetShader(d.ps.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, d.constants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, d.constants.GetAddressOf());
    ID3D11SamplerState* samplers[]{d.sampler.Get(), d.clamped_sampler.Get()};
    context->PSSetSamplers(0, 2, samplers);
    constexpr UINT stride = sizeof(Vertex), offset = 0;
    for (const auto& actor : instances) {
        if (!actor.corpse_puck) continue;
        const auto age = actor.puck_age;
        const auto fade = std::lerp(1.f, .45f, std::clamp((age - 1) / 2, 0.f, 1.f));
        const auto fresnel = std::lerp(1.f, .3f, std::clamp((age - 1) / 2, 0.f, 1.f));
        const auto draw_mesh = [&](const Mesh& mesh, float mode, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b) {
            cb.settings = {mode, age, fade, fresnel}; context->UpdateSubresource(d.constants.Get(), 0, nullptr, &cb, 0, 0);
            ID3D11ShaderResourceView* images[]{a, b, d.noise.Get()}; context->PSSetShaderResources(0, 3, images);
            context->IASetVertexBuffers(0, 1, mesh.vertices.GetAddressOf(), &stride, &offset);
            context->IASetIndexBuffer(mesh.indices.Get(), DXGI_FORMAT_R32_UINT, 0); context->DrawIndexed(mesh.count, 0, 0);
        };
        cb.origin = {actor.position.x, actor.position.y, actor.position.z, 0};
        context->OMSetDepthStencilState(d.opaque_depth.Get(), 0);
        context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        draw_mesh(d.puck, 0, d.base.Get(), d.mask.Get());
        cb.origin = {actor.position.x, actor.position.y + .03f, actor.position.z, 0};
        context->OMSetDepthStencilState(d.depth.Get(), 0);
        context->OMSetBlendState(d.additive.Get(), nullptr, UINT_MAX);
        draw_mesh(d.cone, 1, d.edge.Get(), d.gradient.Get());
        const auto draw_quad = [&](const std::array<Vertex, 6>& quad, float mode, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b) {
            cb.settings = {mode, age, fade, fresnel}; context->UpdateSubresource(d.constants.Get(), 0, nullptr, &cb, 0, 0);
            context->UpdateSubresource(d.quad.Get(), 0, nullptr, quad.data(), 0, 0);
            ID3D11ShaderResourceView* images[]{a, b, d.noise.Get()}; context->PSSetShaderResources(0, 3, images);
            context->IASetVertexBuffers(0, 1, d.quad.GetAddressOf(), &stride, &offset); context->Draw(6, 0);
        };
        const auto it = d.portraits.find(actor.look);
        const auto fallback = d.portraits.find("bot");
        auto* portrait = it != d.portraits.end() ? it->second.Get() : fallback != d.portraits.end() ? fallback->second.Get() : nullptr;
        if (portrait) {
            const float x = std::cos(camera.yaw) * .22f, z = -std::sin(camera.yaw) * .22f;
            const Vertex a{{-x,.1f,-z},{0,0,1},{0,1}}, b{{x,.1f,z},{0,0,1},{1,1}},
                         c{{x,.65f,z},{0,0,1},{1,0}}, e{{-x,.65f,-z},{0,0,1},{0,0}};
            draw_quad({a,b,c,a,c,e}, 2, portrait, d.beam.Get());
        }
        const Vertex a{{-.5f,.005f,-.5f},{0,1,0},{0,0}}, b{{.5f,.005f,-.5f},{0,1,0},{1,0}},
                     c{{.5f,.005f,.5f},{0,1,0},{1,1}}, e{{-.5f,.005f,.5f},{0,1,0},{0,1}};
        draw_quad({a,b,c,a,c,e}, 3, d.ring.Get(), d.ring.Get());
    }
    ID3D11ShaderResourceView* clear[]{nullptr, nullptr, nullptr}; context->PSSetShaderResources(0, 3, clear);
}
}
