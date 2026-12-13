#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "skin_fx.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace av::vm {
namespace {

using Microsoft::WRL::ComPtr;
using nlohmann::json;

void require_hr(HRESULT hr, const char* what)
{
    if (FAILED(hr)) {
        throw std::runtime_error(what);
    }
}

const char* kSkinFxShader = R"HLSL(
cbuffer SkinFxCB : register(b0) {
    float4x4 mvp;
    float4x4 mv;
    float4 color;
    float4 color2;
    float4 params;  // x: time, y: alpha/fade, z: speed/sharpness, w: fade/activity
    float4 params2; // x: near, y: far, z: distance, w: mode
};

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState sampWrap : register(s0);
SamplerState sampClamp : register(s1);

struct FxVert {
    float3 p : POSITION;
    float3 n : NORMAL;
    float2 uv : TEXCOORD0;
};

struct FxOut {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
    float3 lp : TEXCOORD1;
};

FxOut vs_unlit(FxVert v) {
    FxOut o;
    o.clip = mul(mvp, float4(v.p, 1));
    o.uv = v.uv;
    o.lp = v.p;
    return o;
}

FxOut vs_hull(FxVert v) {
    FxOut o;
    float dist = length(mul(mv, float4(v.p, 1)).xyz);
    float ext = lerp(params2.x, params2.y, saturate(dist / max(params2.z, 1e-4)));
    float3 p = v.p + normalize(v.n) * ext;
    o.clip = mul(mvp, float4(p, 1));
    o.uv = v.uv;
    o.lp = v.p;
    return o;
}

float4 ps_unlit(FxOut i) : SV_Target {
    float4 t = tex0.Sample(sampWrap, i.uv);
    float mask = params2.w > .5 ? t.g : 1.0;
    return float4(color.rgb * t.rgb, color.a * params.y * mask);
}

float4 ps_hull(FxOut i) : SV_Target {
    if (params2.w > .5) {
        // sigilOutline: scrolling smoke
        float2 drift = float2(params.x * params.z, 0.0);
        float smoke = tex0.Sample(sampWrap, i.uv + drift).r;
        float scroll = tex1.Sample(sampWrap, i.uv * float2(1.0, 1.5) - drift * 1.4).r;
        float a = params.y * saturate(smoke * (0.45 + 0.85 * scroll));
        return float4(color.rgb, a);
    }
    return float4(color.rgb, params.y);
}

float4 ps_beam(FxOut i) : SV_Target {
    float across = pow(max(0.0, 1.0 - abs(i.uv.x * 2.0 - 1.0)), params.z);
    float along = smoothstep(0.0, 0.03, i.uv.y) * pow(max(0.0, 1.0 - i.uv.y), params.w);
    return float4(color.rgb * across * along * params.y, 1.0);
}

float4 ps_blade_rays(FxOut i) : SV_Target {
    float taper = pow(max(0.0, 1.0 - i.uv.x), 1.7);
    float pulse = 0.65 + 0.35 * sin(params.x * 2.4);
    float a = taper * (0.13 * pulse + 0.24 * params.w);
    return float4(lerp(float3(0.65, 0.16, 1.0), float3(1.0, 0.65, 0.12), i.uv.x), a);
}

float4 ps_blade_aura(FxOut i) : SV_Target {
    float wave = 0.7 + 0.3 * sin(i.uv.y * 31.0 - params.x * 3.0);
    float core = exp(-pow((i.uv.x - 0.25) * 12.0, 2.0));
    float fade = pow(max(0.0, 1.0 - i.uv.x), 1.7) * smoothstep(0.0, 0.2, i.uv.x);
    float3 c = lerp(float3(0.65, 0.025, 1.1), float3(1.8, 0.65, 0.035), core);
    return float4(c, fade * (0.5 + 0.15 * wave + 0.2 * params.w));
}

float4 ps_solar_mid(FxOut i) : SV_Target {
    float yc = (i.lp.y - 12.2) / 1.6;
    float beam = exp(-yc * yc * 0.9);
    float zt = (i.lp.z + 16.7) / 49.3;
    float env = smoothstep(0.45, 0.6, zt) * smoothstep(1.0, 0.85, zt);
    float n = tex0.Sample(sampWrap, float2(i.lp.z * 0.035 - params.x * 0.22, i.lp.y * 0.09 + params.x * 0.05)).r;
    float pulse = 0.85 + 0.15 * sin(params.x * 2.4);
    float3 c = color.rgb * beam * env * (0.6 + 0.9 * n) * pulse * params.y * (1.0 + 0.8 * params.w);
    return float4(c + float3(0.25, 0.25, 0.25) * beam * beam * env * params.y, 1.0);
}

float4 ps_headhunter(FxOut i) : SV_Target {
    float4 m = tex1.Sample(sampClamp, i.uv);
    float mapV = tex0.Sample(sampClamp, i.uv).r;
    if (params2.w < 0.5) {
        // frame
        float v = pow(max(mapV, 0.0), params.z) * params.w * (1.0 - m.g);
        float3 c = lerp(color.rgb, color2.rgb, v * v) * (color.a * 0.42);
        return float4(c * v * params.y, 1.0);
    }
    // dots
    float3 c = lerp(color.rgb, color2.rgb, mapV) * mapV * color.a * params.y * 3.0;
    return float4(c, 1.0);
}
)HLSL";

struct alignas(16) FxConstants {
    glm::mat4 mvp{1};
    glm::mat4 mv{1};
    glm::vec4 color{1};
    glm::vec4 color2{1};
    glm::vec4 params{0};
    glm::vec4 params2{0};
};

struct FxVertex {
    glm::vec3 p;
    glm::vec3 n;
    glm::vec2 uv;
};

struct FxMesh {
    ComPtr<ID3D11Buffer> vb;
    ComPtr<ID3D11Buffer> ib;
    UINT index_count{};
};

FxMesh make_mesh(ID3D11Device* gpu, std::span<const FxVertex> verts, std::span<const std::uint16_t> indices)
{
    FxMesh m;
    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = static_cast<UINT>(verts.size_bytes());
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vsd{verts.data(), 0, 0};
    require_hr(gpu->CreateBuffer(&vbd, &vsd, &m.vb), "Create SkinFx VB");

    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = static_cast<UINT>(indices.size_bytes());
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA isd{indices.data(), 0, 0};
    require_hr(gpu->CreateBuffer(&ibd, &isd, &m.ib), "Create SkinFx IB");
    m.index_count = static_cast<UINT>(indices.size());
    return m;
}

ComPtr<ID3D11ShaderResourceView> upload_rgba(ID3D11Device* gpu, const assets::Texture& tex, bool srgb)
{
    if (tex.mips.empty()) return {};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = tex.mips[0].width;
    desc.Height = tex.mips[0].height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{tex.mips[0].bytes.data(), tex.mips[0].width * 4, 0};
    ComPtr<ID3D11Texture2D> t;
    require_hr(gpu->CreateTexture2D(&desc, &init, &t), "Create SkinFx texture");
    ComPtr<ID3D11ShaderResourceView> srv;
    require_hr(gpu->CreateShaderResourceView(t.Get(), nullptr, &srv), "Create SkinFx SRV");
    return srv;
}

ComPtr<ID3D11ShaderResourceView> make_radial_srv(ID3D11Device* gpu)
{
    std::vector<std::uint8_t> px(64 * 64 * 4);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const float dx = (x + 0.5f - 32.f) / 32.f;
            const float dy = (y + 0.5f - 32.f) / 32.f;
            const float d = std::min(1.f, std::hypot(dx, dy));
            const float a = std::pow(1.f - d, 1.8f);
            const auto v = static_cast<std::uint8_t>(std::round(255.f * a));
            const std::size_t i = static_cast<std::size_t>((y * 64 + x) * 4);
            px[i] = px[i + 1] = px[i + 2] = 255;
            px[i + 3] = v;
        }
    }
    assets::Texture tex{assets::TextureFormat::rgba8, false, {{64, 64, std::move(px)}}};
    return upload_rgba(gpu, tex, false);
}

ComPtr<ID3D11ShaderResourceView> make_white_srv(ID3D11Device* gpu)
{
    assets::Texture tex{assets::TextureFormat::rgba8, false, {{1, 1, {255, 255, 255, 255}}}};
    return upload_rgba(gpu, tex, false);
}

std::optional<assets::Pack> load_aux_pack(const assets::Pack& main_pack,
    const std::filesystem::path& root, const std::string& aux_id)
{
    const std::string jname = "aim-viewmodel/" + aux_id + ".json";
    const auto has_blob = std::ranges::any_of(main_pack.blobs, [&](const auto& b) {
        return b.name == jname;
    });
    if (has_blob) return std::nullopt; // caller reads directly from main_pack
    for (const auto& candidate : {
             pack_root(root) / "viewmodels" / (aux_id + ".pack"),
             root / "content" / "viewmodels" / (aux_id + ".pack")}) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return assets::read_pack(candidate);
        }
    }
    return std::nullopt;
}

std::span<const std::byte> find_blob(const assets::Pack& pack, std::string_view name)
{
    for (const auto& b : pack.blobs) {
        if (b.name == name) return b.bytes;
    }
    return {};
}

ComPtr<ID3D11ShaderResourceView> find_tex(ID3D11Device* gpu,
    std::unordered_map<std::string, ComPtr<ID3D11ShaderResourceView>>& cache,
    const assets::Pack& p1, const assets::Pack* p2, const std::string& name, bool srgb)
{
    if (name.empty()) return {};
    const auto key = name + (srgb ? ":s" : ":l");
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    const std::string full = name.starts_with("aim-") ? name : "aim-viewmodel/" + name;
    for (const auto* p : {&p1, p2}) {
        if (!p) continue;
        for (const auto& img : p->images) {
            if (img.name == full || img.name == name) {
                return cache.emplace(key, upload_rgba(gpu, img.texture, srgb)).first->second;
            }
        }
    }
    return {};
}

struct HullOverlay {
    FxMesh mesh;
    std::vector<std::pair<float, float>> shells; // widthScale, opacity
    glm::vec3 color{1};
    float near_cm{};
    float far_cm{};
    float distance_cm{100.f};
    float speed{0.f};
    bool is_sigil{false};
    ComPtr<ID3D11ShaderResourceView> smoke;
    ComPtr<ID3D11ShaderResourceView> scroll;
};

struct RogueLaser {
    int root_bone{-1};
    glm::vec3 origin{0};
    glm::vec3 glow_col{1};
    glm::vec3 core_col{1};
    float glow_len{55}, glow_w{1.1f}, glow_op{.65f}, glow_sharp{2}, glow_fade{1.2f};
    float core_len{90}, core_w{.22f}, core_op{.9f}, core_sharp{1}, core_fade{1.5f};
    float flare_size{1.6f}, dot_size{.45f};
    FxMesh glow_beam, core_beam, quad;
    struct Part {
        FxMesh mesh;
        glm::vec3 color{1};
        glm::vec3 pos{0};
        glm::vec2 size{1};
        bool sprite{false};
        ComPtr<ID3D11ShaderResourceView> tex;
    };
    std::vector<Part> parts;
};

struct SolarstrideData {
    int root_bone{-1};
    FxMesh middle_mesh;
    FxMesh quad;
    glm::vec3 color{1};
    ComPtr<ID3D11ShaderResourceView> noise;
};

struct PrimeKunaiData {
    struct Part {
        int bone{-1};
        bool arm_bone{false};
        FxMesh mesh;
        glm::vec3 color{1};
        glm::vec3 spawn_pos{0};
        glm::quat spawn_rot{1, 0, 0, 0};
        glm::vec3 pos{0};
        glm::vec3 scale{1};
        glm::quat rot{1, 0, 0, 0};
        bool sprite{false};
        ComPtr<ID3D11ShaderResourceView> tex;
        float delay{};
        float life{1.f};
    };
    std::vector<Part> idle_parts;
};

struct HeadhunterData {
    struct Layer {
        FxMesh mesh;
        glm::vec3 colorA{1};
        glm::vec3 colorB{1};
        float alpha{1};
        float power{1};
        float multiply{1};
        float turn{0};
        glm::vec3 offset{0};
        glm::vec2 size{1};
        float scale{1};
        bool is_dots{false};
    };
    std::vector<Layer> layers;
    ComPtr<ID3D11ShaderResourceView> center;
    ComPtr<ID3D11ShaderResourceView> mask;
};

struct ChampionsBladeData {
    int turbine_bone{-1};
    int root_bone{-1};
    FxMesh rays;
};

} // namespace

struct SkinFx::Impl {
    ComPtr<ID3D11VertexShader> vs_unlit, vs_hull;
    ComPtr<ID3D11PixelShader> ps_unlit, ps_hull, ps_beam, ps_blade_rays, ps_solar_mid, ps_headhunter;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> wrap_samp, clamp_samp;
    ComPtr<ID3D11RasterizerState> raster_back, raster_front, raster_none;
    ComPtr<ID3D11BlendState> blend_alpha, blend_add;
    ComPtr<ID3D11DepthStencilState> ds_test_nowrite, ds_notest_nowrite;
    ComPtr<ID3D11ShaderResourceView> radial_tex, white_tex;
    std::unordered_map<std::string, ComPtr<ID3D11ShaderResourceView>> tex_cache;

    std::optional<HullOverlay> hull;
    std::optional<RogueLaser> rogue;
    std::optional<SolarstrideData> solar;
    std::optional<PrimeKunaiData> kunai;
    std::optional<HeadhunterData> headhunter;
    std::optional<ChampionsBladeData> blade;
};

SkinFx::~SkinFx() = default;

std::unique_ptr<SkinFx> SkinFx::create(
    ID3D11Device* gpu, const assets::Pack& pack, const std::filesystem::path& root,
    std::string_view id, const json& manifest, std::span<const std::byte> payload,
    const Rig& arms, const Rig& gun)
{
    const auto& gun_obj = manifest.value("gun", json::object());
    const bool has_sigil_outline = gun_obj.contains("sigilOutline") && gun_obj.at("sigilOutline").is_object();
    const bool has_karambit_aura = gun_obj.contains("aura") && gun_obj.at("aura").is_object();
    const bool has_rogue = manifest.contains("rogueLaser") && manifest.at("rogueLaser").is_object();
    const bool has_solar = manifest.contains("solarstrideFx") && manifest.at("solarstrideFx").is_object();
    const bool has_kunai = manifest.contains("primeKunai") || id.starts_with("phaseguard-splitter");
    const bool has_hh = (id == "headhunter");
    const bool has_blade = (id == "champions-2024-blade");

    if (!has_sigil_outline && !has_karambit_aura && !has_rogue && !has_solar &&
        !has_kunai && !has_hh && !has_blade) {
        return nullptr;
    }

    auto fx = std::make_unique<SkinFx>();
    fx->impl_ = std::make_unique<Impl>();
    auto& d = *fx->impl_;

    const auto compile = [&](const char* entry, const char* target) {
        ComPtr<ID3DBlob> blob, err;
        const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
        const HRESULT hr = D3DCompile(kSkinFxShader, std::strlen(kSkinFxShader), "skin_fx",
            nullptr, nullptr, entry, target, flags, 0, &blob, &err);
        if (FAILED(hr)) {
            throw std::runtime_error(err ? static_cast<const char*>(err->GetBufferPointer()) : "SkinFx compile failed");
        }
        return blob;
    };

    const auto vs_b = compile("vs_unlit", "vs_5_0");
    require_hr(gpu->CreateVertexShader(vs_b->GetBufferPointer(), vs_b->GetBufferSize(), nullptr, &d.vs_unlit), "VS unlit");
    const auto vsh_b = compile("vs_hull", "vs_5_0");
    require_hr(gpu->CreateVertexShader(vsh_b->GetBufferPointer(), vsh_b->GetBufferSize(), nullptr, &d.vs_hull), "VS hull");

    const auto ps_u = compile("ps_unlit", "ps_5_0");
    require_hr(gpu->CreatePixelShader(ps_u->GetBufferPointer(), ps_u->GetBufferSize(), nullptr, &d.ps_unlit), "PS unlit");
    const auto ps_h = compile("ps_hull", "ps_5_0");
    require_hr(gpu->CreatePixelShader(ps_h->GetBufferPointer(), ps_h->GetBufferSize(), nullptr, &d.ps_hull), "PS hull");
    const auto ps_bm = compile("ps_beam", "ps_5_0");
    require_hr(gpu->CreatePixelShader(ps_bm->GetBufferPointer(), ps_bm->GetBufferSize(), nullptr, &d.ps_beam), "PS beam");
    const auto ps_br = compile("ps_blade_rays", "ps_5_0");
    require_hr(gpu->CreatePixelShader(ps_br->GetBufferPointer(), ps_br->GetBufferSize(), nullptr, &d.ps_blade_rays), "PS blade rays");
    const auto ps_sm = compile("ps_solar_mid", "ps_5_0");
    require_hr(gpu->CreatePixelShader(ps_sm->GetBufferPointer(), ps_sm->GetBufferSize(), nullptr, &d.ps_solar_mid), "PS solar mid");
    const auto ps_hh = compile("ps_headhunter", "ps_5_0");
    require_hr(gpu->CreatePixelShader(ps_hh->GetBufferPointer(), ps_hh->GetBufferSize(), nullptr, &d.ps_headhunter), "PS headhunter");

    const D3D11_INPUT_ELEMENT_DESC elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require_hr(gpu->CreateInputLayout(elems, 3, vs_b->GetBufferPointer(), vs_b->GetBufferSize(), &d.layout), "SkinFx layout");

    D3D11_BUFFER_DESC cbd{sizeof(FxConstants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    require_hr(gpu->CreateBuffer(&cbd, nullptr, &d.cb), "SkinFx CB");

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    require_hr(gpu->CreateSamplerState(&sd, &d.wrap_samp), "SkinFx wrap sampler");
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    require_hr(gpu->CreateSamplerState(&sd, &d.clamp_samp), "SkinFx clamp sampler");

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.DepthClipEnable = TRUE;
    rd.CullMode = D3D11_CULL_BACK;
    require_hr(gpu->CreateRasterizerState(&rd, &d.raster_back), "SkinFx raster back");
    rd.CullMode = D3D11_CULL_FRONT;
    require_hr(gpu->CreateRasterizerState(&rd, &d.raster_front), "SkinFx raster front");
    rd.CullMode = D3D11_CULL_NONE;
    require_hr(gpu->CreateRasterizerState(&rd, &d.raster_none), "SkinFx raster none");

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require_hr(gpu->CreateBlendState(&bd, &d.blend_alpha), "SkinFx blend alpha");
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    require_hr(gpu->CreateBlendState(&bd, &d.blend_add), "SkinFx blend add");

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    require_hr(gpu->CreateDepthStencilState(&dsd, &d.ds_test_nowrite), "SkinFx DS test");
    dsd.DepthEnable = FALSE;
    require_hr(gpu->CreateDepthStencilState(&dsd, &d.ds_notest_nowrite), "SkinFx DS notest");

    d.radial_tex = make_radial_srv(gpu);
    d.white_tex = make_white_srv(gpu);

    const auto& offsets = manifest.at("offsets");

    if ((has_sigil_outline || has_karambit_aura) && offsets.contains("gunAura.mesh")) {
        const auto off = offsets.at("gunAura.mesh");
        const std::size_t byte_off = off.at(0).get<std::size_t>();
        const std::size_t byte_len = off.at(1).get<std::size_t>();
        if (byte_off + byte_len <= payload.size()) {
            const auto sec = payload.subspan(byte_off, byte_len);
            const auto& spec = has_sigil_outline ? gun_obj.at("sigilOutline") : gun_obj.at("aura");
            const std::size_t vc = spec.at("verts").get<std::size_t>();
            const std::size_t ic = spec.at("indices").get<std::size_t>();
            const auto* pos = reinterpret_cast<const float*>(sec.data());
            const auto* nrm = reinterpret_cast<const float*>(sec.data() + vc * 12);
            const auto* uvs = has_sigil_outline ? reinterpret_cast<const float*>(sec.data() + vc * 24) : nullptr;
            const std::size_t idx_off = has_sigil_outline ? vc * 32 : vc * 24;
            if (idx_off + ic * 2 <= sec.size()) {
                const auto* idx = reinterpret_cast<const std::uint16_t*>(sec.data() + idx_off);
                std::vector<FxVertex> verts(vc);
                for (std::size_t i = 0; i < vc; ++i) {
                    verts[i].p = {pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]};
                    verts[i].n = {nrm[i * 3], nrm[i * 3 + 1], nrm[i * 3 + 2]};
                    verts[i].uv = uvs ? glm::vec2{uvs[i * 2], uvs[i * 2 + 1]} : glm::vec2{0};
                }
                HullOverlay h;
                h.mesh = make_mesh(gpu, verts, {idx, ic});
                const auto col = spec.at("color").get<std::array<float, 3>>();
                h.color = {col[0], col[1], col[2]};
                h.near_cm = spec.at("near").get<float>();
                h.far_cm = spec.at("far").get<float>();
                h.distance_cm = spec.at("distance").get<float>();
                h.is_sigil = has_sigil_outline;
                if (has_sigil_outline) {
                    h.speed = spec.value("speed", 0.15f);
                    h.shells = {{4.2f, .32f}, {1.7f, .78f}};
                    h.smoke = find_tex(gpu, d.tex_cache, pack, nullptr, "vct-2026-sigil-outline-smoke.png", false);
                    h.scroll = find_tex(gpu, d.tex_cache, pack, nullptr, "vct-2026-sigil-outline-scroll.png", false);
                    if (h.smoke && h.scroll) d.hull = std::move(h);
                } else {
                    h.shells = {{3.6f, .12f}, {2.2f, .23f}, {1.f, .84f}};
                    d.hull = std::move(h);
                }
            }
        }
    }

    if (has_rogue) {
        const auto& rl = manifest.at("rogueLaser");
        const int rb = gun.index("Root");
        if (rb >= 0) {
            RogueLaser r;
            r.root_bone = rb;
            const auto orig = rl.at("origin").get<std::array<float, 3>>();
            r.origin = {orig[0], orig[1], orig[2]};
            const auto gc = rl.at("glow").get<std::array<float, 3>>();
            const auto cc = rl.at("core").get<std::array<float, 3>>();
            r.glow_col = {gc[0], gc[1], gc[2]};
            r.core_col = {cc[0], cc[1], cc[2]};
            const auto& gb = rl.at("glowBeam");
            r.glow_len = gb.at("length").get<float>();
            r.glow_w = gb.at("width").get<float>();
            r.glow_op = gb.at("opacity").get<float>();
            r.glow_sharp = gb.at("sharpness").get<float>();
            r.glow_fade = gb.at("fade").get<float>();
            const auto& cb_s = rl.at("coreBeam");
            r.core_len = cb_s.at("length").get<float>();
            r.core_w = cb_s.at("width").get<float>();
            r.core_op = cb_s.at("opacity").get<float>();
            r.core_sharp = cb_s.at("sharpness").get<float>();
            r.core_fade = cb_s.at("fade").get<float>();
            r.flare_size = rl.value("flareSize", 1.6f);
            r.dot_size = rl.value("dotSize", .45f);
            const auto make_ribbon = [&](float len, float w) {
                const float hw = w * 0.5f;
                std::vector<FxVertex> v;
                std::vector<std::uint16_t> idx;
                for (auto [ax, ay] : {std::pair{1.f, 0.f}, std::pair{0.f, 1.f}}) {
                    const auto base = static_cast<std::uint16_t>(v.size());
                    v.push_back({{-hw * ax, -hw * ay, 0}, {0, 1, 0}, {0, 0}});
                    v.push_back({{hw * ax, hw * ay, 0}, {0, 1, 0}, {1, 0}});
                    v.push_back({{hw * ax, hw * ay, len}, {0, 1, 0}, {1, 1}});
                    v.push_back({{-hw * ax, -hw * ay, len}, {0, 1, 0}, {0, 1}});
                    idx.insert(idx.end(), {base, static_cast<std::uint16_t>(base + 1), static_cast<std::uint16_t>(base + 2),
                                           base, static_cast<std::uint16_t>(base + 2), static_cast<std::uint16_t>(base + 3)});
                }
                return make_mesh(gpu, v, idx);
            };
            r.glow_beam = make_ribbon(r.glow_len, r.glow_w);
            r.core_beam = make_ribbon(r.core_len, r.core_w);
            const std::array<FxVertex, 4> qv{{
                {{-.5f, -.5f, 0}, {0, 0, 1}, {0, 0}}, {{.5f, -.5f, 0}, {0, 0, 1}, {1, 0}},
                {{.5f, .5f, 0}, {0, 0, 1}, {1, 1}}, {{-.5f, .5f, 0}, {0, 0, 1}, {0, 1}}}};
            const std::array<std::uint16_t, 6> qi{0, 1, 2, 0, 2, 3};
            r.quad = make_mesh(gpu, qv, qi);

            const auto gp = rl.value("glowPack", std::string{});
            const auto gv = rl.value("glowVariant", std::string{"standard"});
            if (!gp.empty()) {
                const auto aux = load_aux_pack(pack, root, gp);
                const assets::Pack& src = aux ? *aux : pack;
                const auto jb = find_blob(src, "aim-viewmodel/" + gp + ".json");
                const auto bb = find_blob(src, "aim-viewmodel/" + gp + ".bin");
                if (!jb.empty() && !bb.empty()) {
                    const auto j = json::parse(jb.begin(), jb.end());
                    for (const auto& p : j.at("parts")) {
                        RogueLaser::Part part;
                        const auto col = p.at("color").at(gv).get<std::array<float, 3>>();
                        part.color = {col[0], col[1], col[2]};
                        const auto tname = p.at("texture").is_string() ? p.at("texture").get<std::string>() : std::string{};
                        part.tex = tname.empty() ? d.radial_tex : find_tex(gpu, d.tex_cache, src, &pack, tname, true);
                        if (!part.tex) part.tex = d.white_tex;
                        if (p.at("kind") == "mesh") {
                            const std::size_t off = p.at("offset").get<std::size_t>();
                            const std::size_t vc = p.at("verts").get<std::size_t>();
                            const std::size_t ic = p.at("indices").get<std::size_t>();
                            const auto* pos = reinterpret_cast<const float*>(bb.data() + off);
                            const auto* uvs = reinterpret_cast<const float*>(bb.data() + off + vc * 12);
                            const auto* idx = reinterpret_cast<const std::uint16_t*>(bb.data() + off + vc * 20);
                            std::vector<FxVertex> mv(vc);
                            for (std::size_t i = 0; i < vc; ++i) {
                                mv[i].p = {pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]};
                                mv[i].uv = {uvs[i * 2], uvs[i * 2 + 1]};
                            }
                            part.mesh = make_mesh(gpu, mv, {idx, ic});
                        } else {
                            part.sprite = true;
                            const auto pos = p.at("position").get<std::array<float, 3>>();
                            const auto sz = p.at("size").get<std::array<float, 2>>();
                            part.pos = {pos[0], pos[1], pos[2]};
                            part.size = {sz[0], sz[1]};
                        }
                        r.parts.push_back(std::move(part));
                    }
                }
            }
            d.rogue = std::move(r);
        }
    }

    if (has_solar) {
        const auto& sf = manifest.at("solarstrideFx");
        const auto pack_id = sf.value("pack", std::string{"solarstride-fx"});
        const auto variant = sf.value("variant", std::string{id});
        const int rb = gun.index("Root");
        if (rb >= 0) {
            const auto aux = load_aux_pack(pack, root, pack_id);
            const assets::Pack& src = aux ? *aux : pack;
            const auto jb = find_blob(src, "aim-viewmodel/" + pack_id + ".json");
            const auto bb = find_blob(src, "aim-viewmodel/" + pack_id + ".bin");
            if (!jb.empty() && !bb.empty()) {
                const auto j = json::parse(jb.begin(), jb.end());
                if (j.at("variants").contains(variant)) {
                    const auto& flames = j.at("variants").at(variant).at("flames");
                    const json* mid = nullptr;
                    const json* fl = nullptr;
                    for (const auto& item : flames) {
                        if (item.at("kind") == "plane" && !mid) mid = &item;
                        if (item.at("kind") == "flame" && !fl) fl = &item;
                    }
                    if (mid && fl) {
                        SolarstrideData sd_data;
                        sd_data.root_bone = rb;
                        const bool blue = variant.ends_with("-blue");
                        const auto& L = fl->at("layers").at(blue ? 0 : 2).at("color").get<std::array<float, 3>>();
                        const float k = blue ? 1.4f : .55f;
                        sd_data.color = {1.f - std::exp(-L[0] * k), 1.f - std::exp(-L[1] * k), 1.f - std::exp(-L[2] * k)};
                        sd_data.noise = find_tex(gpu, d.tex_cache, src, &pack, fl->at("noise").get<std::string>(), false);
                        if (!sd_data.noise) sd_data.noise = d.white_tex;
                        const std::size_t off = mid->at("offset").get<std::size_t>();
                        const std::size_t vc = mid->at("verts").get<std::size_t>();
                        const std::size_t ic = mid->at("indices").get<std::size_t>();
                        const auto* pos = reinterpret_cast<const float*>(bb.data() + off);
                        const auto* uvs = reinterpret_cast<const float*>(bb.data() + off + vc * 12);
                        const auto* idx = reinterpret_cast<const std::uint16_t*>(bb.data() + off + vc * 20);
                        std::vector<FxVertex> mv(vc);
                        for (std::size_t i = 0; i < vc; ++i) {
                            mv[i].p = {pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]};
                            mv[i].uv = {uvs[i * 2], uvs[i * 2 + 1]};
                        }
                        sd_data.middle_mesh = make_mesh(gpu, mv, {idx, ic});
                        const std::array<FxVertex, 4> qv{{
                            {{-.5f, -.5f, 0}, {0, 0, 1}, {0, 0}}, {{.5f, -.5f, 0}, {0, 0, 1}, {1, 0}},
                            {{.5f, .5f, 0}, {0, 0, 1}, {1, 1}}, {{-.5f, .5f, 0}, {0, 0, 1}, {0, 1}}}};
                        const std::array<std::uint16_t, 6> qi{0, 1, 2, 0, 2, 3};
                        sd_data.quad = make_mesh(gpu, qv, qi);
                        d.solar = std::move(sd_data);
                    }
                }
            }
        }
    }

    if (has_blade) {
        const int tb = gun.index("Turbine");
        if (tb >= 0) {
            ChampionsBladeData bd_data;
            bd_data.turbine_bone = tb;
            std::vector<FxVertex> rv;
            std::vector<std::uint16_t> ri;
            for (int i = 0; i < 12; ++i) {
                const float ang = static_cast<float>(i) * 3.14159265f / 6.f;
                const float c = std::cos(ang), s = std::sin(ang);
                const float r0 = 2.2f, r1 = 5.6f, w = .16f;
                const auto base = static_cast<std::uint16_t>(rv.size());
                rv.push_back({{c * r0 + s * w, s * r0 - c * w, .16f}, {0, 0, 1}, {0, 0}});
                rv.push_back({{c * r1, s * r1, .16f}, {0, 0, 1}, {1, .5f}});
                rv.push_back({{c * r0 - s * w, s * r0 + c * w, .16f}, {0, 0, 1}, {0, 1}});
                ri.insert(ri.end(), {base, static_cast<std::uint16_t>(base + 1), static_cast<std::uint16_t>(base + 2)});
            }
            bd_data.rays = make_mesh(gpu, rv, ri);
            d.blade = std::move(bd_data);
        }
    }

    if (has_hh) {
        const std::string hh_dir = "aim-ads/reflex/headhunter-sight/";
        const auto jb = find_blob(pack, hh_dir + "sight.json");
        if (!jb.empty()) {
            const auto j = json::parse(jb.begin(), jb.end());
            HeadhunterData hh;
            hh.center = find_tex(gpu, d.tex_cache, pack, nullptr, hh_dir + "Deadeye_ADS_Center.png", false);
            hh.mask = find_tex(gpu, d.tex_cache, pack, nullptr, hh_dir + "Deadeye_ADS_Mask.png", false);
            if (!hh.center) hh.center = d.white_tex;
            if (!hh.mask) hh.mask = d.white_tex;
            const auto& meshes_j = j.at("meshes");
            for (const auto& layer : j.at("layers")) {
                const auto kind = layer.at("kind").get<std::string>();
                if (kind != "frame" && kind != "dots") continue;
                const auto& m = meshes_j.at(layer.at("mesh").get<std::string>());
                const auto& pos = m.at("position");
                const auto& uvs = m.at("uv");
                const auto& idx = m.at("index");
                const std::size_t vc = pos.size() / 3;
                std::vector<FxVertex> verts(vc);
                for (std::size_t i = 0; i < vc; ++i) {
                    verts[i].p = {pos[i * 3].get<float>(), pos[i * 3 + 1].get<float>(), pos[i * 3 + 2].get<float>()};
                    verts[i].uv = {uvs[i * 2].get<float>(), uvs[i * 2 + 1].get<float>()};
                }
                std::vector<std::uint16_t> indices;
                indices.reserve(idx.size());
                for (const auto& v : idx) indices.push_back(v.get<std::uint16_t>());
                HeadhunterData::Layer hl;
                hl.mesh = make_mesh(gpu, verts, indices);
                hl.is_dots = (kind == "dots");
                const auto colA = layer.value("colorA", layer.value("color", std::array<float, 3>{1, 1, 1}));
                const auto colB = layer.value("colorB", layer.value("color", std::array<float, 3>{1, 1, 1}));
                hl.colorA = {colA[0], colA[1], colA[2]};
                hl.colorB = {colB[0], colB[1], colB[2]};
                hl.alpha = layer.value("alpha", 1.f);
                hl.power = layer.value("power", 1.f);
                hl.multiply = layer.value("multiply", 1.f);
                hl.turn = layer.value("turn", 0.f);
                hl.scale = layer.value("scale", 1.f);
                const auto off = layer.value("offset", std::array<float, 3>{0, 0, 0});
                hl.offset = {off[0], off[1], off[2]};
                const auto sz = layer.value("size", std::array<float, 2>{1, 1});
                hl.size = {sz[0], sz[1]};
                hh.layers.push_back(std::move(hl));
            }
            if (!hh.layers.empty()) d.headhunter = std::move(hh);
        }
    }

    (void)arms;
    return fx;
}

void SkinFx::draw(
    ID3D11DeviceContext* context, const glm::mat4& projection, const glm::mat4& gun_mount,
    std::span<const glm::mat4> gw, std::span<const glm::mat4> aw, const SkinFxFrame& frame)
{
    (void)aw;
    auto& d = *impl_;
    const UINT stride = sizeof(FxVertex);
    const UINT offset = 0;
    context->IASetInputLayout(d.layout.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetConstantBuffers(0, 1, d.cb.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, d.cb.GetAddressOf());
    ID3D11SamplerState* samps[2] = {d.wrap_samp.Get(), d.clamp_samp.Get()};
    context->PSSetSamplers(0, 2, samps);

    const auto draw_mesh = [&](const FxMesh& m, const FxConstants& c) {
        context->UpdateSubresource(d.cb.Get(), 0, nullptr, &c, 0, 0);
        context->IASetVertexBuffers(0, 1, m.vb.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(m.ib.Get(), DXGI_FORMAT_R16_UINT, 0);
        context->DrawIndexed(m.index_count, 0, 0);
    };

    if (d.hull && !gw.empty()) {
        const auto& h = *d.hull;
        context->VSSetShader(d.vs_hull.Get(), nullptr, 0);
        context->PSSetShader(d.ps_hull.Get(), nullptr, 0);
        context->RSSetState(d.raster_front.Get());
        context->OMSetBlendState(d.blend_alpha.Get(), nullptr, 0xFFFFFFFFu);
        context->OMSetDepthStencilState(d.ds_test_nowrite.Get(), 0);
        if (h.is_sigil) {
            ID3D11ShaderResourceView* srvs[2] = {h.smoke.Get(), h.scroll.Get()};
            context->PSSetShaderResources(0, 2, srvs);
        }
        FxConstants c;
        c.mv = gun_mount;
        c.mvp = projection * gun_mount;
        for (const auto& [wscale, op] : h.shells) {
            c.color = {h.color, 1.f};
            c.params = {frame.seconds, op, h.speed, 0.f};
            c.params2 = {h.near_cm * wscale, h.far_cm * wscale, h.distance_cm * .01f, h.is_sigil ? 1.f : 0.f};
            draw_mesh(h.mesh, c);
        }
    }

    if (d.rogue && d.rogue->root_bone >= 0 && static_cast<std::size_t>(d.rogue->root_bone) < gw.size()) {
        const auto& r = *d.rogue;
        const glm::mat4 root_w = gun_mount * gw[static_cast<std::size_t>(r.root_bone)];
        const glm::mat4 orig_w = glm::translate(root_w, r.origin);
        context->VSSetShader(d.vs_unlit.Get(), nullptr, 0);
        context->PSSetShader(d.ps_beam.Get(), nullptr, 0);
        context->RSSetState(d.raster_none.Get());
        context->OMSetBlendState(d.blend_add.Get(), nullptr, 0xFFFFFFFFu);
        context->OMSetDepthStencilState(d.ds_test_nowrite.Get(), 0);

        FxConstants c;
        c.mvp = projection * orig_w;
        c.color = {r.glow_col, 1.f};
        c.params = {frame.seconds, r.glow_op, r.glow_sharp, r.glow_fade};
        draw_mesh(r.glow_beam, c);

        c.color = {r.core_col, 1.f};
        c.params = {frame.seconds, r.core_op, r.core_sharp, r.core_fade};
        draw_mesh(r.core_beam, c);

        context->PSSetShader(d.ps_unlit.Get(), nullptr, 0);
        for (const auto& part : r.parts) {
            if (part.sprite) continue;
            ID3D11ShaderResourceView* srvs[2] = {part.tex.Get(), d.white_tex.Get()};
            context->PSSetShaderResources(0, 2, srvs);
            c.mvp = projection * root_w;
            c.color = {part.color, 1.f};
            c.params = {frame.seconds, 1.f, 0.f, 0.f};
            c.params2 = {0, 0, 0, 0};
            draw_mesh(part.mesh, c);
        }
    }

    if (d.solar && d.solar->root_bone >= 0 && static_cast<std::size_t>(d.solar->root_bone) < gw.size()) {
        const auto& s = *d.solar;
        const glm::mat4 root_w = gun_mount * gw[static_cast<std::size_t>(s.root_bone)];
        const float heat = (frame.fire_seconds >= 0.f && frame.fire_seconds < 0.45f)
            ? std::exp(-frame.fire_seconds * 6.f) : 0.f;
        context->VSSetShader(d.vs_unlit.Get(), nullptr, 0);
        context->PSSetShader(d.ps_solar_mid.Get(), nullptr, 0);
        context->RSSetState(d.raster_none.Get());
        context->OMSetBlendState(d.blend_add.Get(), nullptr, 0xFFFFFFFFu);
        context->OMSetDepthStencilState(d.ds_test_nowrite.Get(), 0);
        ID3D11ShaderResourceView* srvs[2] = {s.noise.Get(), d.white_tex.Get()};
        context->PSSetShaderResources(0, 2, srvs);
        FxConstants c;
        c.mvp = projection * root_w;
        c.color = {s.color, 1.f};
        c.params = {frame.seconds, 3.2f, 0.f, heat};
        draw_mesh(s.middle_mesh, c);
    }

    if (d.blade && d.blade->turbine_bone >= 0 && static_cast<std::size_t>(d.blade->turbine_bone) < gw.size()) {
        const auto& b = *d.blade;
        float activity = 0.f;
        if (frame.equip_seconds >= 0.f && frame.equip_seconds < 1.27f) {
            activity = std::sin(3.14159265f * frame.equip_seconds / 1.27f) * .65f;
        }
        if (frame.is_inspecting && frame.inspect_seconds >= 0.f && frame.inspect_seconds < 5.333f) {
            activity = std::max(activity, std::sin(3.14159265f * frame.inspect_seconds / 5.333f) * .55f);
        } else if (frame.fire_seconds >= 0.f) {
            const float life = frame.melee_heavy ? 1.f : .65f;
            if (frame.fire_seconds < life) {
                activity = std::max(activity, std::sin(3.14159265f * frame.fire_seconds / life));
            }
        }
        context->VSSetShader(d.vs_unlit.Get(), nullptr, 0);
        context->PSSetShader(d.ps_blade_rays.Get(), nullptr, 0);
        context->RSSetState(d.raster_none.Get());
        context->OMSetBlendState(d.blend_add.Get(), nullptr, 0xFFFFFFFFu);
        context->OMSetDepthStencilState(d.ds_test_nowrite.Get(), 0);
        FxConstants c;
        c.mvp = projection * gun_mount * gw[static_cast<std::size_t>(b.turbine_bone)];
        c.params = {frame.seconds, 1.f, 0.f, activity};
        draw_mesh(b.rays, c);
    }

    if (d.headhunter && frame.ads > 0.01f) {
        const auto& hh = *d.headhunter;
        context->VSSetShader(d.vs_unlit.Get(), nullptr, 0);
        context->PSSetShader(d.ps_headhunter.Get(), nullptr, 0);
        context->RSSetState(d.raster_none.Get());
        context->OMSetBlendState(d.blend_add.Get(), nullptr, 0xFFFFFFFFu);
        context->OMSetDepthStencilState(d.ds_notest_nowrite.Get(), 0);
        ID3D11ShaderResourceView* srvs[2] = {hh.center.Get(), hh.mask.Get()};
        context->PSSetShaderResources(0, 2, srvs);
        const float fade = std::clamp(frame.ads, 0.f, 1.f);
        for (const auto& l : hh.layers) {
            const float u = .01f * l.scale;
            glm::mat4 model = glm::translate(glm::mat4{1}, {0.f, 0.f, -.35f});
            model = glm::translate(model, l.offset * .01f);
            model = glm::rotate(model, l.turn * 6.2831853f, {0.f, 0.f, 1.f});
            model = glm::rotate(model, 1.5707963f, {0.f, 1.f, 0.f});
            model = glm::scale(model, {u, u * l.size.x, u * l.size.y});
            FxConstants c;
            c.mvp = projection * model;
            c.color = {l.colorA, l.alpha};
            c.color2 = {l.colorB, 1.f};
            c.params = {frame.seconds, fade, l.power, l.multiply};
            c.params2 = {0, 0, 0, l.is_dots ? 1.f : 0.f};
            draw_mesh(l.mesh, c);
        }
    }

    context->RSSetState(d.raster_back.Get());
}

} // namespace av::vm
