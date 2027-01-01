#include "drill_draw.hpp"
#include "av/core/skin_family.hpp"
#include "shader_once.hpp"
#include "av/core/log.hpp"

#include <charconv>
#include "av/render/scene_target.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"

#include <DirectXMath.h>
#include <d3dcompiler.h>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <numbers>
#include <stdexcept>


namespace aimval {
namespace {

using Microsoft::WRL::ComPtr;
using namespace DirectX;
using namespace av::sim;

constexpr char shader[] =
#include "agents/ground_shadow_shader.inc"
#include "src/ssao_shader.inc"
#include "drill_geometry_shader.inc"
#include <apps/client/deathmatch_barrier_shader.inc>
;

struct GeometryConstants {
    XMFLOAT4X4 view_projection;
    av::agents::GroundShadowParams shadows;
    av::map_detail::SsaoParams ssao;
};

// port: app/site/next/js/Bhns2eNL.js (the web whiteout shader X, uniforms from Y/c)
// plus the per-frame uniform update in the same file. A full-screen triangle; the color
// comes from the radial rays, the glow texture halo and the hot core, the alpha is uWash.
constexpr char flash_shader[] = R"(
    cbuffer Flash : register(b0) {
        float4 flashSrc;   // xy uSrc, z uAspect, w uTime
        float4 flashWash;  // x uWash, y uGain, z uSize, w uInFront
        float4 flashMisc;  // x uLuma, y uSource, z uWashSize
        float4 flashBg;    // uBg
        float4 flashColorB;
        float4 flashColorC;
        float4 flashA;
        float4 flashA2;
        float4 flashE;
    };
    Texture2D uGlow : register(t0);
    SamplerState uGlowSampler : register(s0);
    struct Vertex { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
    Vertex vs(uint id : SV_VERTEXID) {
        const float2 corner[3] = {float2(-1, -1), float2(-1, 3), float2(3, -1)};
        Vertex output;
        output.position = float4(corner[id], 0, 1);
        output.uv = corner[id] * 0.5 + 0.5;
        return output;
    }
    float angHash(float i, float seed) {
        return frac(sin((i + seed) * 12.9898) * 43758.5453);
    }
    float angNoise(float a01, float freq, float seed) {
        const float x = a01 * freq;
        const float i = floor(x), f0 = frac(x);
        const float f = f0 * f0 * (3.0 - 2.0 * f0);
        return lerp(angHash(fmod(i, freq), seed), angHash(fmod(i + 1.0, freq), seed), f);
    }
    float beam(float a01, float freq, float seed, float corePow, float skirtPow, float w) {
        const float n = clamp(1.0 - abs(angNoise(a01, freq, seed) * 2.0 - 1.0), 0.0, 1.0);
        return (pow(n, corePow) * 0.72 + pow(n, skirtPow) * 0.30) * w;
    }
    float4 ps(Vertex vertex) : SV_TARGET {
        const float2 src = flashSrc.xy;
        const float aspect = flashSrc.z, time = flashSrc.w;
        const float uWash = flashWash.x, uGain = flashWash.y;
        const float uSize = flashWash.z, uInFront = flashWash.w;
        const float uLuma = flashMisc.x, uSource = flashMisc.y, uWashSize = flashMisc.z;
        float2 d = vertex.uv - src;
        d.x *= aspect;
        const float r = length(d);
        const float a01 = atan2(d.y, d.x) * 0.15915494 + 0.5;
        const float flow = r * flashA.y * 50.0 + time * flashA.z;
        float rays = beam(a01 + flow * 0.004, 29.0, 0.0, flashA2.x * 3.6, flashA2.x * 1.0, 0.85)
                   + beam(a01 + flow * 0.007, 61.0, 7.3, flashA2.x * 4.8, flashA2.x * 1.4, 0.65)
                   + beam(a01 + flow * 0.011, 127.0, 19.1, flashA2.x * 6.4, flashA2.x * 2.0, 0.45);
        rays *= 0.88 + 0.12 * sin(flow * 3.0);
        rays *= flashA.w;
        const float lobes = pow(clamp(angNoise(a01 + time * 0.02, max(flashE.x, 1.0) * 6.0, 3.1), 0.0, 1.0),
                                max(flashE.w, 0.001)) * (flashE.z * 0.25);
        const float radial = clamp(r / 0.05, 0.0, 1.0) * (0.35 + 0.65 * exp(-r * 0.9));
        const float2 gu = d / max(flashA2.y * uSize * 0.9, 1e-4) * 0.5 + 0.5;
        float halo = 0.0;
        if (gu.x > 0.0 && gu.x < 1.0 && gu.y > 0.0 && gu.y < 1.0) halo = uGlow.Sample(uGlowSampler, gu).r;
        halo *= 1.0 - smoothstep(0.34, 0.50, length(gu - 0.5));
        const float core = 1.0 / (1.0 + r * r * 900.0);
        const float bg = pow(clamp(1.0 - r / max(flashBg.y * uWashSize, 1e-3), 0.0, 1.0), flashBg.x);
        const float e = (rays * radial * (0.75 + lobes) * 1.35 * uSource
                       + halo * 1.3 + core * 11.0) * uInFront;
        float3 col = 0.55 + lerp(flashColorB.rgb * 0.60, flashColorC.rgb * 1.00, bg);
        const float3 hot = lerp(flashColorB.rgb, flashColorC.rgb, smoothstep(0.0, 2.0, e));
        col += hot * (3.0 * e / (3.0 + e));
        col *= uGain;
        col = col / (1.0 + col) * 1.6;
        col = lerp(float3(0.34, 0.34, 0.34), col, clamp(uLuma, 0.0, 1.0));
        return float4(col, clamp(uWash, 0.0, 1.0));
    }
)";

// The web uniform block (Bhns2eNL.js Y); 144 bytes, 16 byte aligned.
struct FlashConstants {
    std::array<float, 4> src{};   // xy uSrc, z uAspect, w uTime
    std::array<float, 4> wash{};  // x uWash, y uGain, z uSize, w uInFront
    std::array<float, 4> misc{};  // x uLuma, y uSource, z uWashSize
    std::array<float, 4> bg{};
    std::array<float, 4> colorB{};
    std::array<float, 4> colorC{};
    std::array<float, 4> a{};
    std::array<float, 4> a2{};
    std::array<float, 4> e{};
};

// port: app/site/next/js/Bhns2eNL.js H and q (the wash fade and wash size curves), sampled
// like the upstream curve sampler wa(n, e).
struct FlashWashKey {
    double t, v, arrive, leave;
    bool cubic;
};

constexpr std::array<FlashWashKey, 2> flash_wash_fade{{
    {0, 0.3, 0, 10.532038, true}, {0.2, 1, 0, 0, false},
}};
constexpr std::array<FlashWashKey, 4> flash_wash_size{{
    {-0.2, 3.0756077e-8, 0, 0, true}, {0, 0, 0, 0, false},
    {0.05, 0.5, 0, 1.6229777, true}, {1, 1, 0, 0, false},
}};

double flash_wash_sample(std::span<const FlashWashKey> keys, double t)
{
    if (t <= keys.front().t) {
        return keys.front().v;
    }
    if (t >= keys.back().t) {
        return keys.back().v;
    }
    for (std::size_t i = 0; i + 1 < keys.size(); ++i) {
        const auto& a = keys[i];
        const auto& b = keys[i + 1];
        if (t < a.t || t > b.t) {
            continue;
        }
        const double span = b.t - a.t;
        const double u = (t - a.t) / span;
        if (!a.cubic) {
            return a.v + (b.v - a.v) * u;
        }
        const double leave = a.leave * span;
        const double arrive = b.arrive * span;
        const double u2 = u * u;
        const double u3 = u2 * u;
        return (2 * u3 - 3 * u2 + 1) * a.v + (u3 - 2 * u2 + u) * leave
            + (-2 * u3 + 3 * u2) * b.v + (u3 - u2) * arrive;
    }
    return keys.back().v;
}

// port: app/site/next/js/Bhns2eNL.js s and P (the per-agent flash looks).
struct FlashAgentLook {
    std::array<float, 4> colorB, colorC, a, a2, e;
};

FlashAgentLook flash_agent_look(std::string_view agent)
{
    if (agent == "kayo") {
        return {{0.1936f, 1.f, 0.9203f, 0.f}, {2.f, 1.8896f, 0.6534f, 0.f},
                {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 1.f, 1.24f}, {8.f, 4.f, 4.f, 1.5f}};
    }
    if (agent == "breach") {
        return {{1.f, 0.2453f, 0.f, 0.f}, {3.f, 1.5f, 0.5f, 0.f},
                {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 0.915184f, 1.f}, {2.f, 0.1f, 2.f, 1.f}};
    }
    if (agent == "skye") {
        return {{0.3f, 1.5f, 0.5f, 0.f}, {2.9119f, 3.f, 1.5938f, 0.f},
                {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 0.915184f, 0.8f}, {8.f, 4.f, 2.f, 1.f}};
    }
    if (agent == "yoru") {
        return {{0.f, 0.2f, 1.5f, 0.f}, {0.92f, 1.7425f, 4.f, 0.f},
                {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 1.f, 1.24f}, {8.f, 4.f, 4.f, 1.5f}};
    }
    if (agent == "hush") { // Paprika_1P_FlashCore_MI
        return {{1.f, 0.f, 0.3426f, 0.f}, {2.f, 0.479167f, 0.946439f, 0.f},
                {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 0.915184f, 1.3f}, {8.f, 4.f, 4.f, 1.f}};
    }
    if (agent == "vyse") {
        return {{0.9502f, 0.1302f, 1.f, 0.f}, {3.f, 1.5763f, 0.3014f, 0.f},
                {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 0.915184f, 1.f}, {2.f, 0.1f, 4.f, 1.5f}};
    }
    return {{2.f, 0.2857f, 0.1f, 0.f}, {4.f, 1.1429f, 0.5f, 0.f},
            {4.f, 0.02f, -0.35f, 1.5f}, {2.5f, 0.35f, 0.915f, 1.3f}, {8.f, 4.f, 4.f, 1.f}};
}

constexpr char burst_shader[] = R"(
    cbuffer Camera : register(b0) { row_major float4x4 camera; float4 uv; float4 tint; };
    Texture2D atlas : register(t0);
    SamplerState spriteSampler : register(s0);
    struct Vertex { float4 position : SV_POSITION; float2 uv : TEXCOORD0; float alpha : COLOR0; };
    Vertex vs(float3 position : POSITION, float2 texcoord : TEXCOORD0, float alpha : COLOR0) {
        Vertex output;
        output.position = mul(float4(position, 1), camera);
        output.uv = texcoord * uv.xy + uv.zw;
        output.alpha = alpha;
        return output;
    }
    float4 ps(Vertex vertex) : SV_TARGET {
        float4 sampleColor = atlas.Sample(spriteSampler, vertex.uv);
        if (tint.w > 0) {
            float radius = length(vertex.uv - 0.5) * (128.0 / 62.0);
            float opacity = radius <= .45 ? lerp(1, .85, radius / .45)
                                          : .85 * saturate((1 - radius) / .55);
            sampleColor = float4(1, 1, 1, opacity);
        }
        return sampleColor * float4(tint.xyz, vertex.alpha);
    }
)";


// Upstream app/site/next/js/OkAdunfX.js:4162-4165 (valHeadshotRenderer batched VS/FS).
constexpr char emitter_shader[] = R"(
    cbuffer EmitterCamera : register(b0) { row_major float4x4 view_projection; };
    Texture2D t0 : register(t0);
    Texture2D t1 : register(t1);
    Texture2D t2 : register(t2);
    Texture2D t3 : register(t3);
    Texture2D t4 : register(t4);
    Texture2D t5 : register(t5);
    Texture2D t6 : register(t6);
    Texture2D t7 : register(t7);
    SamplerState emitterSampler : register(s0);

    struct VSIn {
        float2 corner : POSITION;
        float3 aC : TEXCOORD0;
        float3 aAx : TEXCOORD1;
        float3 aAy : TEXCOORD2;
        float4 aP : TEXCOORD3;
        float4 aG : TEXCOORD4;
        float4 aK : TEXCOORD5;
        float4 aT : TEXCOORD6;
        float2 aX : TEXCOORD7;
    };

    struct PSIn {
        float4 pos : SV_POSITION;
        float2 vA : TEXCOORD0;
        float2 vB : TEXCOORD1;
        float4 vK : TEXCOORD2;
        float4 vT : TEXCOORD3;
        float2 vX : TEXCOORD4;
)"
R"(
    };

    float2 cell_uv(float f, float2 uv, float2 grid) {
        float c = f - grid.x * floor(f / grid.x);
        float r = floor(f / grid.x);
        return float2((c + uv.x) / grid.x, (r + 1.0 - uv.y) / grid.y);
    }

    PSIn vs(VSIn input) {
        float2 uv = input.corner + 0.5;
        uv = float2(input.aP.z < 0.0 ? 1.0 - uv.x : uv.x,
                    input.aP.w < 0.0 ? 1.0 - uv.y : uv.y);
        PSIn output;
        output.vA = cell_uv(input.aG.z, uv, input.aG.xy);
        output.vB = cell_uv(input.aG.w, uv, input.aG.xy);
)"
R"(
        output.vK = input.aK;
        output.vT = input.aT;
        output.vX = input.aX;
        float3 w = input.aC + input.aAx * (input.corner.x - input.aP.x)
                            + input.aAy * (input.corner.y - input.aP.y);
        output.pos = mul(float4(w, 1.0), view_projection);
        return output;
    }

    float4 sample_tex(float idx, float2 uv, float2 dx, float2 dy) {
        if (idx < 0.5) return t0.SampleGrad(emitterSampler, uv, dx, dy);
        if (idx < 1.5) return t1.SampleGrad(emitterSampler, uv, dx, dy);
        if (idx < 2.5) return t2.SampleGrad(emitterSampler, uv, dx, dy);
        if (idx < 3.5) return t3.SampleGrad(emitterSampler, uv, dx, dy);
        if (idx < 4.5) return t4.SampleGrad(emitterSampler, uv, dx, dy);
        if (idx < 5.5) return t5.SampleGrad(emitterSampler, uv, dx, dy);
        if (idx < 6.5) return t6.SampleGrad(emitterSampler, uv, dx, dy);
        return t7.SampleGrad(emitterSampler, uv, dx, dy);
    }

)"
R"(
    float4 ps(PSIn input) : SV_TARGET {
        float2 dA_dx = ddx(input.vA);
        float2 dA_dy = ddy(input.vA);
        float2 dB_dx = ddx(input.vB);
        float2 dB_dy = ddy(input.vB);
        float4 t;
)"
R"(
        {
            t = sample_tex(input.vX.y, input.vA, dA_dx, dA_dy);
            if (input.vX.x > 0.0) {
                t = lerp(t, sample_tex(input.vX.y, input.vB, dB_dx, dB_dy), input.vX.x);
            }
        }
        float3 col = input.vK.rgb;
        float A = input.vK.a;
        float mode = input.vT.a;
)"
R"(
        if (mode > 2.5) {
            float a = clamp(t.a * A, 0.0, 1.0);
            return float4(clamp(t.rgb * col * input.vT.rgb, 0.0, 1.0) * a, a);
        }
        float m = t.r * t.a;
        float a = clamp(m * A, 0.0, 1.0);
        if (mode > 1.5) {
            return float4(0.0, 0.0, 0.0, a);
        }
        float mx = max(max(col.r, col.g), max(col.b, 1e-4));
        float3 hue = col / mx;
        float I = 1.0 - exp(-mx * m);
        float3 c = lerp(hue * I, float3(I, I, I), clamp((mx * m - 10.0) / 40.0, 0.0, 0.5));
        if (mode > 0.5) {
            return float4(c * clamp(A, 0.0, 1.0), 0.0);
        }
        return float4(c * a, a);
    }
)";

void require(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(operation);
    }
}

ComPtr<ID3DBlob> compile(const char* entry, const char* profile, const char* source = shader,
                         std::size_t size = sizeof(shader) - 1, const char* label = "drill geometry")
{
    ComPtr<ID3DBlob> code;
    require(av::client::compile_shader_once(source, size, label,
                       entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, &code, nullptr),
            "Cannot compile drill geometry shader");
    return code;
}

ComPtr<ID3D11ShaderResourceView> load_sprite(ID3D11Device* device, const std::filesystem::path& file)
{
    const auto bytes = av::assets::read_asset_bytes(file);
    const auto decoded = av::assets::decode_image(bytes, file.filename().string(),
                                                  av::assets::ImageUsage::color);
    const auto& mip = decoded.mips.front();
    D3D11_TEXTURE2D_DESC texture{};
    texture.Width = mip.width;
    texture.Height = mip.height;
    texture.ArraySize = texture.MipLevels = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    texture.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA data{mip.bytes.data(), mip.width * 4, 0};
    ComPtr<ID3D11Texture2D> image;
    require(device->CreateTexture2D(&texture, &data, &image), "Upload drill sprite");
    ComPtr<ID3D11ShaderResourceView> view;
    require(device->CreateShaderResourceView(image.Get(), nullptr, &view),
            "Create drill sprite view");
    return view;
}

ComPtr<ID3D11ShaderResourceView> load_emitter_texture(ID3D11Device* device,
                                                      std::span<const std::byte> bytes,
                                                      std::string_view name, bool srgb = false)
{
    try {
        auto chain = av::assets::decode_image(bytes, name, av::assets::ImageUsage::linear);
        if (chain.mips.empty()) {
            return nullptr;
        }
        while (chain.mips.back().width > 1 || chain.mips.back().height > 1) {
            const auto& src = chain.mips.back();
            av::assets::TextureMip dst{std::max(1u, src.width / 2),
                                       std::max(1u, src.height / 2), {}};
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
                                sum[c] += src.bytes[offset + c] / 255.0f;
                            }
                        }
                    }
                    const auto offset = (std::size_t{y} * dst.width + x) * 4;
                    for (unsigned c = 0; c < 4; ++c) {
                        const float value = std::clamp(sum[c] / count, 0.0f, 1.0f);
                        dst.bytes[offset + c] = static_cast<std::uint8_t>(std::lround(value * 255.0f));
                    }
                }
            }
            chain.mips.push_back(std::move(dst));
        }
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = chain.mips.front().width;
        texture.Height = chain.mips.front().height;
        texture.MipLevels = static_cast<UINT>(chain.mips.size());
        texture.ArraySize = texture.SampleDesc.Count = 1;
        texture.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        texture.Usage = D3D11_USAGE_IMMUTABLE;
        std::vector<D3D11_SUBRESOURCE_DATA> subresources;
        subresources.reserve(chain.mips.size());
        for (const auto& mip : chain.mips) {
            subresources.push_back({mip.bytes.data(), mip.width * 4, 0});
        }
        ComPtr<ID3D11Texture2D> image;
        if (FAILED(device->CreateTexture2D(&texture, subresources.data(), &image))) {
            return nullptr;
        }
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device->CreateShaderResourceView(image.Get(), nullptr, &view))) {
            return nullptr;
        }
        return view;
    } catch (const std::exception&) {
        return nullptr;
    }
}

ComPtr<ID3D11ShaderResourceView> load_emitter_texture(ID3D11Device* device,
                                                      const std::filesystem::path& file, bool srgb = false)
{
    try {
        return load_emitter_texture(device, av::assets::read_asset_bytes(file), file.filename().string(), srgb);
    } catch (const std::exception&) {
        return nullptr;
    }
}

XMFLOAT4X4 camera_view_projection(const av::MapCamera& camera, unsigned width, unsigned height)
{
    const auto direction = av::map_forward(camera.yaw, camera.pitch);
    auto view = XMMatrixLookToRH(
        XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1.f),
        XMVectorSet(direction[0], direction[1], direction[2], 0.f),
        XMVectorSet(0.f, 1.f, 0.f, 0.f));
    if (camera.roll != 0.f) {
        view = view * XMMatrixRotationZ(camera.roll);
    }
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360.f)) * 9.f / 16.f;
    const auto projection = XMMatrixPerspectiveFovRH(
        std::atan(tan_y) * 2.f, float(width) / float(height), av::map_camera_near, av::map_camera_far);
    XMFLOAT4X4 matrix{};
    XMStoreFloat4x4(&matrix, view * projection);
    return matrix;
}

}


DrillDraw::DrillDraw(ID3D11Device* device, const std::filesystem::path& root)
    : device_(device), smoke_draw_(device, av::pack_root(root)), agents_(device, root),
      corpse_puck_(device, root), ground_shadows_(root)
{
    try {
        contrail_vfx_.emplace(device, root);
    } catch (const std::exception& e) {
        av::log(av::LogLevel::warning, std::string("contrail vfx off: ") + e.what());
    }
    try {
        flash_fx_.emplace(device, root);
        if (!flash_fx_->ready()) flash_fx_.reset();
    } catch (const std::exception& e) {
        av::log(av::LogLevel::warning, std::string("flash fx off: ") + e.what());
    }
    try {
        bladestorm_vfx_.emplace(device, root);
    } catch (const std::exception& e) {
        av::log(av::LogLevel::warning, std::string("bladestorm vfx off: ") + e.what());
    }
    const auto vs = compile("vs", "vs_5_0");
    const auto ps = compile("ps", "ps_5_0");
    const auto ao_vs = compile("screen_vs", "vs_5_0");
    const auto ao_ps = compile("ssao_ps", "ps_5_0");
    require(device->CreateVertexShader(ao_vs->GetBufferPointer(), ao_vs->GetBufferSize(),
                                       nullptr, &ao_vs_), "Create arena SSAO vertex shader");
    require(device->CreatePixelShader(ao_ps->GetBufferPointer(), ao_ps->GetBufferSize(),
                                      nullptr, &ao_ps_), "Create arena SSAO pixel shader");
    require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(),
                                       nullptr, &vs_), "Create drill vertex shader");
    require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(),
                                      nullptr, &ps_), "Create drill pixel shader");
    const D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require(device->CreateInputLayout(layout, static_cast<UINT>(std::size(layout)),
        vs->GetBufferPointer(), vs->GetBufferSize(), &layout_), "Create drill input layout");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.MultisampleEnable = TRUE;
    require(device->CreateRasterizerState(&raster, &raster_), "Create drill rasterizer");
    raster.DepthBias = -20;
    raster.SlopeScaledDepthBias = -5.f;
    require(device->CreateRasterizerState(&raster, &decal_raster_), "Create impact rasterizer");

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    require(device->CreateBlendState(&blend, &effect_blend_), "Create drill effects blend");
    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = TRUE;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    require(device->CreateDepthStencilState(&depth, &effect_depth_), "Create drill effects depth");
    // Only the first-person material disables depth testing.
    D3D11_DEPTH_STENCIL_DESC tracer_depth{};
    tracer_depth.DepthEnable = FALSE;
    require(device->CreateDepthStencilState(&tracer_depth, &tracer_depth_),
            "Create drill tracer depth");
    const D3D11_BUFFER_DESC constants{sizeof(GeometryConstants), D3D11_USAGE_DEFAULT,
                                      D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&constants, nullptr, &transform_), "Create drill transform");

    const auto flash_vs = compile("vs", "vs_5_0", flash_shader, sizeof(flash_shader) - 1,
                                  "Drill flash");
    const auto flash_ps = compile("ps", "ps_5_0", flash_shader, sizeof(flash_shader) - 1,
                                  "Drill flash");
    require(device->CreateVertexShader(flash_vs->GetBufferPointer(), flash_vs->GetBufferSize(),
                                       nullptr, &flash_vs_), "Create flash vertex shader");
    require(device->CreatePixelShader(flash_ps->GetBufferPointer(), flash_ps->GetBufferSize(),
                                      nullptr, &flash_ps_), "Create flash pixel shader");
    const D3D11_BUFFER_DESC flash_buffer_desc{sizeof(FlashConstants), D3D11_USAGE_DEFAULT,
                                              D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&flash_buffer_desc, nullptr, &flash_constants_),
            "Create flash constants");
    D3D11_BLEND_DESC flash_blend{};
    flash_blend.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    require(device->CreateBlendState(&flash_blend, &flash_blend_), "Create flash blend");
    D3D11_DEPTH_STENCIL_DESC flash_depth{};
    flash_depth.DepthEnable = FALSE;
    require(device->CreateDepthStencilState(&flash_depth, &flash_depth_), "Create flash depth");
    {
        D3D11_SAMPLER_DESC glow{};
        glow.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        glow.AddressU = glow.AddressV = glow.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        glow.MaxLOD = D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&glow, &flash_sampler_), "Create flash sampler");
        if (const auto file = av::FileLayers::upward(root).resolve("aim-impact/flash-glow.png")) {
            flash_glow_ = load_emitter_texture(device, *file);
        }
    }

    const auto burst_vs = compile("vs", "vs_5_0", burst_shader, sizeof(burst_shader) - 1,
                                  "Drill impact sprite");
    const auto burst_ps = compile("ps", "ps_5_0", burst_shader, sizeof(burst_shader) - 1,
                                  "Drill impact sprite");
    require(device->CreateVertexShader(burst_vs->GetBufferPointer(), burst_vs->GetBufferSize(),
                                       nullptr, &burst_vs_), "Create sprite vertex shader");
    require(device->CreatePixelShader(burst_ps->GetBufferPointer(), burst_ps->GetBufferSize(),
                                      nullptr, &burst_ps_), "Create sprite pixel shader");
    const D3D11_INPUT_ELEMENT_DESC sprite_layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require(device->CreateInputLayout(sprite_layout, static_cast<UINT>(std::size(sprite_layout)),
        burst_vs->GetBufferPointer(), burst_vs->GetBufferSize(), &burst_layout_),
        "Create sprite input layout");
    const D3D11_BUFFER_DESC sprite_constants{sizeof(SpriteConstants), D3D11_USAGE_DEFAULT,
                                             D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&sprite_constants, nullptr, &burst_constants_),
            "Create sprite constants");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&sampler, &burst_sampler_), "Create sprite sampler");

    const auto emitter_vs = compile("vs", "vs_5_0", emitter_shader, sizeof(emitter_shader) - 1,
                                    "Drill blood emitters");
    const auto emitter_ps = compile("ps", "ps_5_0", emitter_shader, sizeof(emitter_shader) - 1,
                                    "Drill blood emitters");
    require(device->CreateVertexShader(emitter_vs->GetBufferPointer(), emitter_vs->GetBufferSize(),
                                       nullptr, &emitter_vs_), "Create emitter vertex shader");
    require(device->CreatePixelShader(emitter_ps->GetBufferPointer(), emitter_ps->GetBufferSize(),
                                      nullptr, &emitter_ps_), "Create emitter pixel shader");
    const D3D11_INPUT_ELEMENT_DESC emitter_layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(EmitterBatchVertex, corner),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(EmitterBatchVertex, c),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(EmitterBatchVertex, ax),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(EmitterBatchVertex, ay),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(EmitterBatchVertex, p),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(EmitterBatchVertex, g),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(EmitterBatchVertex, k),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(EmitterBatchVertex, t),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 7, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(EmitterBatchVertex, x),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    require(device->CreateInputLayout(emitter_layout, static_cast<UINT>(std::size(emitter_layout)),
        emitter_vs->GetBufferPointer(), emitter_vs->GetBufferSize(), &emitter_layout_),
        "Create emitter input layout");
    const D3D11_BUFFER_DESC emitter_const_desc{sizeof(EmitterConstants), D3D11_USAGE_DEFAULT,
                                               D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&emitter_const_desc, nullptr, &emitter_constants_),
            "Create emitter constants");
    D3D11_BLEND_DESC emitter_blend{};
    emitter_blend.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    require(device->CreateBlendState(&emitter_blend, &emitter_blend_), "Create emitter blend");

    std::vector<std::uint16_t> quad_indices;
    quad_indices.reserve(ImpactEmitters::MAXP * 6);
    for (std::size_t q = 0; q < ImpactEmitters::MAXP; ++q) {
        const auto base = static_cast<std::uint16_t>(q * 4);
        quad_indices.push_back(base);
        quad_indices.push_back(static_cast<std::uint16_t>(base + 1));
        quad_indices.push_back(static_cast<std::uint16_t>(base + 2));
        quad_indices.push_back(static_cast<std::uint16_t>(base + 2));
        quad_indices.push_back(static_cast<std::uint16_t>(base + 1));
        quad_indices.push_back(static_cast<std::uint16_t>(base + 3));
    }
    const D3D11_BUFFER_DESC index_desc{static_cast<UINT>(quad_indices.size() * sizeof(std::uint16_t)),
        D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER};
    const D3D11_SUBRESOURCE_DATA index_data{quad_indices.data(), 0, 0};
    require(device->CreateBuffer(&index_desc, &index_data, &emitter_indices_),
            "Create emitter index buffer");

    const auto layers = av::FileLayers::upward(root);
    if (const auto file = layers.resolve("aim-impact/bullet-hole.png")) {
        decal_texture_ = load_emitter_texture(device, *file);
    }
    std::random_device rd;
    for (const auto& [set, dir] : {
             std::pair{&blood_headshot_, "aim-impact/val-headshot-blood"},
             std::pair{&blood_body_, "aim-impact/val-bodyshot-blood"},
             std::pair{&blood_leg_, "aim-impact/val-legshot-blood"},
             std::pair{&spark_, "aim-impact/val-headshot"},
             std::pair{&spark_body_, "aim-impact/val-bodyshot-sparks"},
             std::pair{&spark_leg_, "aim-impact/val-legshot-sparks"}}) {
        const auto json_file = layers.resolve(std::string(dir) + "/emitters.json");
        if (!json_file) {
            continue;
        }
        try {
            const auto doc = av::read_json(*json_file);
            set->sim.emplace(doc, rd(), dir);
            const auto& names = set->sim->textures();
            for (std::size_t i = 0; i < names.size() && i < ImpactEmitters::NT; ++i) {
                if (names[i].empty()) {
                    continue;
                }
                if (const auto tex_file = layers.resolve(std::string(dir) + "/" + names[i])) {
                    set->textures[i] = load_emitter_texture(device, *tex_file);
                }
            }
            if (std::ranges::none_of(set->textures, [](const auto& texture) { return bool(texture); })) {
                set->sim.reset();
                continue;
            }
            const D3D11_BUFFER_DESC vb_desc{
                static_cast<UINT>(ImpactEmitters::MAXP * 4 * sizeof(EmitterBatchVertex)),
                D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE};
            require(device->CreateBuffer(&vb_desc, nullptr, &set->vertex_buffer),
                    "Create emitter vertex buffer");
        } catch (const std::exception&) {
            set->sim.reset();
        }
    }

    const auto fx_path = root / "data/render/hit-fx.json";
    std::error_code error;
    if (!std::filesystem::is_regular_file(fx_path, error)) {
        return;
    }
    const auto fx = av::read_json(fx_path);
    const auto it = fx.find("headshot");
    if (it == fx.end()) {
        return;
    }
    const auto& headshot = *it;
    burst_frames_ = std::max(1u, headshot.value("frames", 18u));
    burst_columns_ = std::max(1u, headshot.value("columns", 6u));
    burst_rows_ = std::max(1u, headshot.value("rows", 3u));
    burst_life_ = std::clamp(headshot.value("lifeSeconds", .18), .01, 2.);
    burst_size_ = std::max(.01f, headshot.value("sizeMeters", 1.656f));
    burst_contact_ = std::clamp(headshot.value("contactY", .84375f), 0.f, 1.f);
    burst_lift_ = headshot.value("liftMeters", .025f);
    const auto directory = headshot.value("directory", std::string("aim-impact/headshots"));
    for (const auto& variant : headshot.value("variants", nlohmann::json::array())) {
        if (!variant.is_string()) {
            continue;
        }
        const auto file = layers.resolve(directory + "/" + variant.get<std::string>() + ".png");
        if (!file) {
            continue;
        }
        try {
            burst_atlases_.push_back(load_sprite(device, *file));
        } catch (const std::exception&) {
            continue;
        }
    }
}

namespace {

// engine/render/viewmodel/muzzle_shader.inc:88 ACES fit. The Cascade tracer color is HDR
// (up to 15x) but the scene target is R8G8B8A8_UNORM, so tonemap before the vertex color.
double tonemap_tracer(double x)
{
    return std::clamp(x * (2.51 * x + .03) / (x * (2.43 * x + .59) + .14), 0., 1.);
}

}  // namespace

av::sim::Vec3 tracer_world_start(const av::MapCamera& camera, float viewmodel_fov_degrees,
                                 float scene_aspect,
                                 const std::array<float, 3>& muzzle_view, const av::sim::Vec3& end)
{
    const float world_fov = std::clamp(camera.fov_16_9, 10.f, 170.f);
    const float vm_fov = std::clamp(viewmodel_fov_degrees, 10.f, 170.f);
    constexpr float reference_aspect = 16.f / 9;
    // The viewmodel preserves horizontal FOV on narrow surfaces. The world preserves vertical FOV.
    const double world_tan_y = std::tan(world_fov * (std::numbers::pi / 360.0)) / reference_aspect;
    const double vm_tan_y = std::tan(vm_fov * (std::numbers::pi / 360.0)) /
                            std::min(scene_aspect, reference_aspect);
    const double scale = world_tan_y / vm_tan_y;
    const auto direction = av::map_forward(camera.yaw, camera.pitch);
    auto view = XMMatrixLookToRH(
        XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1.f),
        XMVectorSet(direction[0], direction[1], direction[2], 0.f),
        XMVectorSet(0.f, 1.f, 0.f, 0.f));
    if (camera.roll != 0) {
        view = view * XMMatrixRotationZ(camera.roll);
    }
    const auto inv_view = XMMatrixInverse(nullptr, view);
    const auto cam_pt = XMVectorSet(
        static_cast<float>(muzzle_view[0] * scale),
        static_cast<float>(muzzle_view[1] * scale),
        muzzle_view[2], 1.f);
    XMFLOAT3 world_pt{};
    XMStoreFloat3(&world_pt, XMVector3TransformCoord(cam_pt, inv_view));
    const Vec3 muzzle{world_pt.x, world_pt.y, world_pt.z};
    const Vec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
    const double hit_dist = glm::length(end - eye);
    const double muzzle_dist = glm::length(muzzle - eye);
    if (muzzle_dist > 1e-4 && hit_dist < muzzle_dist * 1.05) {
        const double t = std::clamp(hit_dist / (muzzle_dist * 1.15), 0.0, 1.0);
        return glm::mix(eye, muzzle, t);
    }
    return muzzle;
}

void DrillDraw::resolve_tracers(std::span<DrillTracer> tracers, const av::MapCamera& camera,
                                float viewmodel_fov_degrees, float scene_aspect,
                                const std::optional<std::array<float, 3>>& muzzle_view,
                                std::uint64_t effects_epoch, std::string_view viewmodel_skin,
                                std::string_view viewmodel_weapon, std::uint64_t viewpoint_actor,
                                std::string_view requested_skin)
{
    resolved_tracers_.begin(effects_epoch, tracers);
    for (auto& tracer : tracers) {
        if (!tracer.id || tracer.shooter || tracer.world_origin) continue;
        std::optional<Vec3> muzzle;
        const auto skin = av::skin::pack_alias(tracer.viewmodel_skin);
        const bool compatible = tracer.viewpoint_actor == viewpoint_actor &&
            (tracer.weapon_id.empty() || viewmodel_weapon.empty() || tracer.weapon_id == viewmodel_weapon) &&
            (skin.empty() || viewmodel_skin.empty() || skin == av::skin::pack_alias(viewmodel_skin) ||
             skin == av::skin::pack_alias(requested_skin));
        if (muzzle_view && compatible) {
            muzzle = tracer_world_start(camera, viewmodel_fov_degrees, scene_aspect,
                                        *muzzle_view, tracer.end);
        }
        const bool follow = !tracer.look && !tracer.contrail && !tracer.bladestorm;
        tracer.start = resolved_tracers_.resolve(tracer.id, tracer.start, tracer.end, muzzle, follow, compatible);
    }
}

const av::agents::GroundShadows& DrillDraw::prepare_agent_shadows(
    ID3D11DeviceContext* context, av::AgentShadowMode mode, std::span<const av::agents::Instance> instances,
    const av::MapCamera& camera)
{
    ground_shadows_.prepare(context, mode, instances, camera.eye);
    return ground_shadows_;
}

void DrillDraw::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                     ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                     const av::MapCamera& camera, const av::MapEnvironment& environment,
                     std::span<const Triangle> blocks, std::span<const HitShape> shapes,
                     double seconds, std::span<const av::agents::Instance> agents,
                     std::span<const DrillTracer> tracers, std::span<const DrillDecal> decals,
                     std::span<const DrillFlashThrow> flash_throws, const FlashRules& flashRules,
                     const DrillBlind& blind, std::span<const DrillHitBurst> bursts, unsigned anisotropy,
                     bool ssao, bool map_shadows_bound,
                     std::span<const DrillBloodImpact> blood_impacts,
                     std::uint64_t effects_epoch, std::span<const HeadWallLine> /*head_wall_lines*/,
                     double /*player_floor*/, std::span<const CloudburstVisual> clouds,
                     std::span<const av::sim::IsoOrb> iso_orbs,
                     double agent_seconds, std::span<const PredictedWorldSpark> predicted_sparks)
{
    const bool mapped = depth != nullptr;
    if (!depth) {
        const auto samples = av::target_samples(target);
        if (!arena_depth_ || width != arena_width_ || height != arena_height_ || samples != arena_samples_) {
            arena_samples_ = samples;
            const D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_D32_FLOAT,
                {samples, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
            ComPtr<ID3D11Texture2D> texture;
            require(device_->CreateTexture2D(&desc, nullptr, &texture), "Create arena depth");
            require(device_->CreateDepthStencilView(texture.Get(), nullptr,
                arena_depth_.ReleaseAndGetAddressOf()), "Create arena depth view");
            arena_width_ = width;
            arena_height_ = height;
        }
        depth = arena_depth_.Get();
        context->ClearDepthStencilView(depth, D3D11_CLEAR_DEPTH, 1, 0);
    }

    mesh_.clear();
    const auto vertex = [&](const Vec3& p, const Vec3& color, float alpha = 1.f) {
        mesh_.push_back({{float(p.x), float(p.y), float(p.z)},
                         {float(color.x), float(color.y), float(color.z), alpha}});
    };
    for (const auto& block : blocks) {
        const auto normal = glm::normalize(glm::cross(block[1] - block[0], block[2] - block[0]));
        const auto color = Vec3{.24, .32, .39} * (.6 + .4 * std::abs(normal.y));
        for (const auto& p : block) {
            vertex(p, color);
        }
    }
    for (const auto& shape : shapes) {
        const Vec3 color = shape.zone == HitZone::head ? Vec3{1, .57, .24}
                                                       : Vec3{.87, .24, .17};
        if (shape.kind == HitShapeKind::box) {
            constexpr unsigned corners[]{0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6,
                0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5};
            for (const auto i : corners) {
                const Vec3 p{i & 1 ? 1. : -1., i & 2 ? 1. : -1., i & 4 ? 1. : -1.};
                vertex(shape.center + shape.orientation * (p * shape.halfExtents), color);
            }
            continue;
        }
        constexpr int slices = 12, hemi = 4;
        const double half = shape.kind == HitShapeKind::capsule ? shape.halfLength : 0;
        const auto ring = [&](int r, int i) {
            const double latitude = (r <= hemi ? r - hemi : r - hemi - 1) *
                                    (std::numbers::pi / 2 / hemi);
            const double longitude = i * (2 * std::numbers::pi / slices);
            const double rim = std::cos(latitude);
            const Vec3 normal{rim * std::cos(longitude), std::sin(latitude),
                             rim * std::sin(longitude)};
            const Vec3 p = normal * shape.radius + Vec3{0, r <= hemi ? -half : half, 0};
            const auto shade = .72 + .28 * std::max(0.0, .6 * normal.y + .8 * normal.z);
            vertex(shape.center + shape.orientation * p, color * shade);
        };
        for (int r = 0; r <= 2 * hemi; ++r) {
            for (int i = 0; i < slices; ++i) {
                ring(r, i);
                ring(r, i + 1);
                ring(r + 1, i + 1);
                ring(r, i);
                ring(r + 1, i + 1);
                ring(r + 1, i);
            }
        }
    }
    if (!mesh_.empty()) {
        draw_geometry(context, target, depth, width, height, camera, false, ssao && !mapped);
    }
    smoke_draw_.draw_contacts(context, target, depth, width, height, camera, clouds);
    agents_.draw(context, target, depth, width, height, camera, environment, mapped,
                 agent_seconds >= 0 ? agent_seconds : seconds, agents, anisotropy, &ground_shadows_, map_shadows_bound);
    corpse_puck_.draw(context, target, depth, width, height, camera, agents);
    draw_clouds(context, target, depth, width, height, camera, clouds);

    // The rig now contains the actual pose used by this draw. Resolve exact
    // local offsets before spawning/following this frame's hit effects.
    pose_hit_actors(agents);
    update_blood_emitters(seconds, camera, blood_impacts, effects_epoch);
    std::span<const DrillHitBurst> active_bursts = bursts;
    if (!fallback_bursts_.empty() || !bursts.empty()) {
        merged_bursts_.assign(bursts.begin(), bursts.end());
        merged_bursts_.insert(merged_bursts_.end(), fallback_bursts_.begin(), fallback_bursts_.end());
        const Vec3 viewer{camera.eye[0], camera.eye[1], camera.eye[2]};
        std::erase_if(stuck_bursts_, [seconds](const StuckBurst& stuck) {
            return seconds - stuck.seconds >= 1.0 || seconds < stuck.seconds;
        });
        for (auto& burst : merged_bursts_) {
            const std::uint32_t actor = burst.confirmed ? burst.confirmed->actor : 0;
            if (!actor) continue;
            auto stuck = std::ranges::find_if(stuck_bursts_, [&](const StuckBurst& entry) {
                return entry.seconds == burst.seconds && entry.origin == burst.point;
            });
            if (stuck == stuck_bursts_.end()) {
                StuckBurst entry{burst.seconds, burst.point, {}, burst.point};
                if (const auto bound = bind_hit(hit_poses_, actor, burst.confirmed, burst.exact,
                                                burst.zone, burst.point, viewer)) {
                    entry.hold = bound->hold;
                    entry.point = bound->point;
                }
                stuck = stuck_bursts_.insert(stuck_bursts_.end(), entry);
            } else if (stuck->hold) {
                // A gone actor leaves the burst where it last was and never takes it back.
                if (const auto point = held_point(hit_poses_, *stuck->hold)) stuck->point = *point;
                else stuck->hold.reset();
            }
            burst.point = stuck->point;
        }
        active_bursts = merged_bursts_;
    }

    mesh_.clear();
    const Vec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
    tracer_mesh_.clear();
    const auto tracer_vertex = [&](const Vec3& p, const Vec3& color, float alpha) {
        tracer_mesh_.push_back({{float(p.x), float(p.y), float(p.z)},
                                {float(color.x), float(color.y), float(color.z), alpha}});
    };
    std::vector<ContrailTrail> contrails;
    std::vector<BladeStormTrail> blade_trails;
    for (const auto& tracer : tracers) {
        auto start = tracer.start;
        if (tracer.shooter && tracer.id && !tracer.world_origin) {
            std::optional<Vec3> muzzle;
            const auto actor = std::ranges::find(agents, tracer.shooter, &av::agents::Instance::id);
            if (actor != agents.end() &&
                (tracer.weapon_id.empty() || actor->stock_weapon.empty() ||
                 actor->stock_weapon == tracer.weapon_id) &&
                (tracer.viewmodel_skin.empty() || actor->skin == tracer.viewmodel_skin)) {
                if (const auto point = agents_.muzzle(tracer.shooter)) {
                    muzzle = Vec3{point->x, point->y, point->z};
                }
            }
            start = resolved_tracers_.resolve(tracer.id, tracer.start, tracer.end, muzzle, false);
        }
        if (tracer.bladestorm) {
            blade_trails.push_back({start, tracer.end, tracer.seconds, tracer.blade_burst});
            continue;
        }
        if (tracer.contrail) {
            contrails.push_back({start, tracer.end, tracer.seconds, tracer.contrail_hit,
                                 static_cast<ContrailKind>(tracer.contrail)});
            continue;
        }
        auto end = tracer.end;
        Vec3 color{1, .72, .35};
        double half_width = .009;
        const double age = seconds - tracer.seconds;
        const double lifetime = DrillShotEffects::tracer_lifetime;
        float opacity = float(std::clamp(1 - age / lifetime, 0., 1.));
        const bool profiled = tracer.style && !tracer.look;
        if (profiled) {
            const auto& style = *tracer.style;
            if (age < 0 || age >= style.lifetime) continue;
            const auto delta = end - start;
            if (glm::length(delta) < .001) continue;
            // A Cascade beam puts its edges one StartSize to each side of the center.
            half_width = style.width;
            {
                const auto scale = tracer_beam_color(style, age);
                color = Vec3(tonemap_tracer(scale[0]), tonemap_tracer(scale[1]),
                             tonemap_tracer(scale[2]));
                opacity = std::clamp(tracer.alpha_scale * float(tracer_alpha_at(style, age)) *
                                         float(tracer_presentation_alpha(style, age)), 0.f, 1.f);
            }
        }
        if (tracer.look) {
            const auto& look = *tracer.look;
            const auto delta = end - start;
            const auto span = glm::length(delta);
            if (span < .001 || age < 0) continue;
            const auto direction = delta / span;
            // app/site/aim-tracers/renderer.mjs:16,18-19 at 91eb5be.
            const double muzzle_gap = tracer.id ? .1 : 0;
            if (span <= muzzle_gap) continue;
            const auto segment = tracer_segment(look, span - muzzle_gap, age);
            end = start + direction * (muzzle_gap + segment.head);
            start += direction * (muzzle_gap + segment.tail);
            const auto& hex = look.color;
            unsigned rgb{};
            std::from_chars(hex.data() + 1, hex.data() + hex.size(), rgb, 16);
            color = Vec3((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255) * (look.brightness / 255);
            half_width = look.width * .5;
            opacity = float(segment.opacity);
        }
        if (opacity <= 0.f) continue;
        const auto side = glm::cross(end - start, eye - start);
        if (glm::dot(side, side) < 1e-10) {
            continue;
        }
        const auto width = glm::normalize(side) * half_width;
        if (tracer.look) {
            // app/site/aim-tracers/renderer.mjs:10 at 91eb5be. Sample the soft
            // edge and tip in the existing colored geometry batch.
            constexpr std::array along{0., .06, .12, .88, .94, 1.};
            constexpr std::array across{0., .19, .38, .62, .81, 1.};
            const auto sample = [&](double u, double v) {
                const auto tip = glm::smoothstep(0., .12, u) * (1 - glm::smoothstep(.88, 1., u));
                const auto edge = 1 - glm::smoothstep(.12, .5, std::abs(v - .5));
                vertex(start + (end - start) * u + width * (2 * v - 1), color,
                       opacity * float(tip * edge));
            };
            for (std::size_t u = 1; u < along.size(); ++u) {
                for (std::size_t v = 1; v < across.size(); ++v) {
                    sample(along[u - 1], across[v - 1]);
                    sample(along[u - 1], across[v]);
                    sample(along[u], across[v]);
                    sample(along[u - 1], across[v - 1]);
                    sample(along[u], across[v]);
                    sample(along[u], across[v - 1]);
                }
            }
            continue;
        }
        if (profiled) {
            const auto beam_vertex = [&](const Vec3& p, const Vec3& c, float a) {
                if (tracer.style->depth_test) vertex(p, c, a);
                else tracer_vertex(p, c, a);
            };
            // GradientDouble profile: soft edges across the beam, no taper along it.
            constexpr int columns = 6;
            const auto normal = glm::normalize(side);
            const auto weight = [](double v) {
                return float(std::pow(std::cos(v * std::numbers::pi / 2), .6));
            };
            for (int i = 0; i < columns; ++i) {
                const double a = (double(i) / columns) * 2 - 1;
                const double b = (double(i + 1) / columns) * 2 - 1;
                const Vec3 p0 = start + normal * (half_width * a);
                const Vec3 p1 = start + normal * (half_width * b);
                const Vec3 p2 = end + normal * (half_width * b);
                const Vec3 p3 = end + normal * (half_width * a);
                const float a0 = opacity * weight(a), a1 = opacity * weight(b);
                beam_vertex(p0, color, a0);
                beam_vertex(p1, color, a1);
                beam_vertex(p2, color, a1);
                beam_vertex(p0, color, a0);
                beam_vertex(p2, color, a1);
                beam_vertex(p3, color, a0);
            }
            continue;
        }
        vertex(start - width, color, .35f * opacity);
        vertex(start + width, color, .35f * opacity);
        vertex(end + width, color, opacity);
        vertex(start - width, color, .35f * opacity);
        vertex(end + width, color, opacity);
        vertex(end - width, color, opacity);
    }
    // Anti-flash drills (M5.6): the thrown curveball and its white burst.
    // port: app/site/next/js/BiMsX6Xn.js (beautified 245773-245800, 1066400) @f74986c
    const auto billboard = [&](Vec3 center, double size, Vec3 core, float coreAlpha,
                               Vec3 rim, float rimAlpha, int sides = 4) {
        const auto toEye = eye - center;
        const double length = glm::length(toEye);
        if (length < .05) {
            return;
        }
        const auto forward = toEye / length;
        const auto right = glm::normalize(glm::cross(Vec3{0, 1, 0}, forward));
        const auto up = glm::normalize(glm::cross(forward, right));
        const auto corner = [&](int index, double scale) {
            if (sides != 4) {
                const double angle = 2.0 * std::numbers::pi * index / sides;
                return center + (right * std::cos(angle) + up * std::sin(angle)) * scale;
            }
            const double x = index == 0 || index == 3 ? scale : -scale;
            const double y = index < 2 ? scale : -scale;
            return center + right * x + up * y;
        };
        // A solid core and a soft rim that fades to nothing.
        for (int i = 0; i < sides; ++i) {
            vertex(corner(i, size * .35), core, coreAlpha);
            vertex(corner((i + 1) % sides, size * .35), core, coreAlpha);
            vertex(center, core, coreAlpha);
        }
        for (int i = 0; i < sides; ++i) {
            vertex(corner(i, size), rim, 0.f);
            vertex(corner((i + 1) % sides, size), rim, 0.f);
            vertex(center, rim, rimAlpha);
        }
    };
    // port: app/site/next/js/CnrSARj_.js:26 (iF, hf flight trail) @91eb5be
    const auto ball = std::ranges::find_if(clouds, &CloudburstVisual::ball);
    if (ball == clouds.end()) {
        cloud_trail_.clear();
    } else {
        if (cloud_trail_.empty() || glm::length(cloud_trail_.front() - ball->position) >= .12) {
            if (!cloud_trail_.empty() && glm::length(cloud_trail_.front() - ball->position) > 3)
                cloud_trail_.clear();
            cloud_trail_.insert(cloud_trail_.begin(), ball->position);
            if (cloud_trail_.size() > 16) cloud_trail_.pop_back();
        }
        billboard(ball->position, .45, Vec3{1, 1, 1}, .9f, Vec3{.56, .74, .87}, .35f);
        for (std::size_t i = 1; i < cloud_trail_.size(); ++i) {
            const float opacity = .5f * (1.f - float(i - 1) / 16.f);
            const double size = .275 * (1.0 - double(i - 1) / 20.0);
            billboard(cloud_trail_[i], size, Vec3{1, 1, 1}, opacity,
                      Vec3{.56, .74, .87}, opacity * .35f);
        }
    }
    // Predicted sparks are small, neutral, depth-tested and always world-fixed.
    // They are deliberately distinct from blood/confirmed sparks/flipbooks.
    for (const auto& spark : predicted_sparks) {
        const double age = seconds - spark.seconds;
        if (age < 0 || age >= PredictedWorldSparks::lifetime) continue;
        const double phase = age / PredictedWorldSparks::lifetime;
        const float fade = static_cast<float>(1 - phase);
        // Numerical guard for the shared billboard's up-vector cross product.
        const auto offset = eye - spark.point;
        if (offset.x * offset.x + offset.z * offset.z < 1e-8) continue;
        billboard(spark.point, .025 + .015 * phase, Vec3{.94, .94, .94}, .8f * fade,
                  Vec3{.63, .63, .63}, .35f * fade);
    }
    for (const auto& burst : active_bursts) {
        if (burst.headshot && !burst_atlases_.empty()) continue;
        const auto age = seconds - burst.seconds;
        const auto opacity = static_cast<float>(std::clamp(1 - age / .12, 0., 1.));
        billboard(burst.point, .09 + age * .3, Vec3{1, .88, .66}, opacity,
                  Vec3{1, .3, .12}, opacity * .5f);
    }
    // A missing agent pack should only affect that agent.
    for (const auto& flash : flash_throws) {
        if (flash_fx_ && flash_fx_->has_pack(flash.agent)) continue;
        const double age = seconds - flash.thrownAt;
        const double flight = flash.detonateAt - flash.thrownAt;
        if (age < 0 || flight <= 0 || flash.fizzle || flash.brokenAt >= 0) continue;
        if (age < flight) {
            const auto bomb = flash.agent == "phoenix"
                ? flash_arc_point(flashRules, flash.origin, flash.yaw, flash.right, flash.scale, age)
                : flash_agent_point(flash, age);
            billboard(bomb, .16, Vec3{1, .96, .9}, .95f, Vec3{1, .55, .2}, .35f);
        } else if (age - flight <= .22) {
            const double burstAge = age - flight;
            const float alpha = float(1 - burstAge / .22);
            billboard(flash.boom, .5 + burstAge * 4.5, Vec3{1, 1, 1}, alpha,
                      Vec3{1, .86, .6}, alpha * .5f);
        }
    }
    for (const auto& orb : iso_orbs) {
        // Iso Double Tap orbs: a warm core with a blue rim, dimming as their life runs out.
        const double remaining = static_cast<double>(orb.until) * av::sim::tick_seconds - seconds;
        const float fade = static_cast<float>(std::clamp(remaining / .3, 0., 1.));
        billboard(orb.position, .30, Vec3{1, .97, .88}, .95f * fade,
                  Vec3{.45, .65, 1}, .65f * fade, 20);
    }
    (void)blind;
    if (!mesh_.empty()) {
        draw_geometry(context, target, depth, width, height, camera, true);
    }
    // First-person default tracers match bDisableDepthTest: after the other translucents,
    // depth ignored. Third-person beams joined the depth-tested mesh above.
    if (!tracer_mesh_.empty()) {
        draw_geometry(context, target, depth, width, height, camera, true, false,
                      &tracer_mesh_, true);
        tracer_mesh_.clear();
    }
    if (contrail_vfx_ && contrail_vfx_->ready() && !contrails.empty()) {
        contrail_vfx_->draw(context, target, depth, width, height, camera, contrails, seconds);
    }
    if (bladestorm_vfx_ && bladestorm_vfx_->ready() && !blade_trails.empty()) {
        bladestorm_vfx_->draw(context, target, depth, width, height, camera, blade_trails, seconds);
    }
    if (flash_fx_ && !flash_throws.empty()) {
        flash_fx_->draw_trail(context, target, depth, width, height, camera, seconds, flash_throws,
                              flashRules);
    }
    draw_impact_sprites(context, target, depth, width, height, camera, seconds, decals,
                        active_bursts);
    draw_blood_emitters(context, target, depth, width, height, camera);
}

#include <apps/client/cloudburst_draw.inc>

std::vector<DrillDraw::EmitterBatchSet*> DrillDraw::emitter_batches()
{
    std::vector<EmitterBatchSet*> sets{
        &blood_headshot_, &blood_body_, &blood_leg_, &spark_, &spark_body_, &spark_leg_};
    return sets;
}

std::size_t DrillDraw::blood_live_count() const
{
    std::size_t total = 0;
    for (const auto* set : {&blood_headshot_, &blood_body_, &blood_leg_, &spark_, &spark_body_,
                            &spark_leg_}) {
        if (set->sim) {
            total += set->sim->live();
        }
    }
    return total;
}

void DrillDraw::clear_blood_emitters()
{
    for (auto* set : emitter_batches()) {
        if (set->sim) {
            set->sim->clear();
        }
        set->cpu_vertices.clear();
    }
    fallback_bursts_.clear();
    merged_bursts_.clear();
    fallback_previous_burst_ = -1;
    last_blood_impact_id_ = 0;
    last_effects_epoch_ = 0;
    hit_anchors_.clear();
    stuck_bursts_.clear();
    hit_poses_.clear();
    exact_hit_bodies_ = nullptr;
}

void DrillDraw::pose_hit_actors(std::span<const av::agents::Instance> agents)
{
    // A respawned drill bot keeps its id, its birth tick tells the lives apart.
    for (auto& pose : hit_poses_) {
        if (pose.identity.player) continue;
        const auto agent = std::ranges::find(agents, pose.identity.actor, &av::agents::Instance::id);
        if (agent != agents.end()) pose.identity.generation = static_cast<std::uint32_t>(agent->born);
    }
    // Without the agent pack the supplied analytical shapes are what is drawn.
    if (!agents_.available() || !exact_hit_bodies_) return;
    const auto names = agents_.bone_names();
    for (auto& pose : hit_poses_) {
        if (pose.count != av::sim::DrillBodies::shapeCount) continue;
        const auto* rig = agents_.posed_rig(pose.identity.actor);
        if (!rig || rig->bone_count > rig->joints.size() || rig->bone_count > names.size()) continue;
        const auto posed_names = names.first(rig->bone_count);
        bool complete = true;
        for (std::size_t i = 0; complete && i < av::sim::DrillBodies::shapeCount; ++i)
            complete = std::ranges::find(posed_names, exact_hit_bodies_->shape_bone(i)) != posed_names.end();
        if (!complete) continue;
        exact_hit_bodies_->place_from_bones(
            std::span<const glm::mat4>(rig->joints.data(), rig->bone_count),
            rig->model, rig->scale, pose.shapes, posed_names);
    }
}

void DrillDraw::update_blood_emitters(double seconds, const av::MapCamera& camera,
                                      std::span<const DrillBloodImpact> blood_impacts,
                                      std::uint64_t effects_epoch)
{
    if (effects_epoch != 0 && effects_epoch != last_effects_epoch_) {
        if (last_effects_epoch_ != 0) {
            for (auto* set : emitter_batches()) {
                if (set->sim) {
                    set->sim->clear();
                }
                set->cpu_vertices.clear();
            }
            fallback_bursts_.clear();
            fallback_previous_burst_ = -1;
            last_blood_impact_id_ = 0;
            hit_anchors_.clear();
            stuck_bursts_.clear();
        }
        last_effects_epoch_ = effects_epoch;
    }

    // Move existing particles with their body parts before spawning hits at current positions.
    {
        std::vector<ImpactEmitters*> sims;
        for (auto* set : {&blood_headshot_, &blood_body_, &blood_leg_, &spark_, &spark_body_, &spark_leg_}) {
            if (set->sim) sims.push_back(&*set->sim);
        }
        hit_anchors_.follow(hit_poses_, sims);
    }

    const Vec3 camera_eye{camera.eye[0], camera.eye[1], camera.eye[2]};
    for (const auto& impact : blood_impacts) {
        if (impact.id <= last_blood_impact_id_) {
            continue;
        }
        last_blood_impact_id_ = impact.id;
        auto* set = impact.spark
                  ? (impact.zone == HitZone::head ? &spark_
                   : impact.zone == HitZone::legs ? (spark_leg_.sim ? &spark_leg_ : &spark_)
                                                  : (spark_body_.sim ? &spark_body_ : &spark_))
                  : (impact.zone == HitZone::head ? &blood_headshot_
                   : impact.zone == HitZone::legs ? &blood_leg_
                                                  : &blood_body_);
        const double spawn_tick = seconds_to_impact_tick(impact.seconds);
        std::uint64_t key = 0;
        auto point = impact.point;
        if (const auto bound = bind_hit(hit_poses_, impact.actor, impact.confirmed, impact.exact,
                                        impact.zone, impact.point, camera_eye)) {
            point = bound->point;
            key = hit_anchors_.anchor(hit_poses_, bound->hold);
        }
        if (set->sim &&
            set->sim->spawn(point, spawn_tick, impact.direction, camera_eye, key)) {
            continue;
        }
        const bool headshot = impact.zone == HitZone::head && !burst_atlases_.empty();
        unsigned variant = 0;
        if (headshot) {
            const auto variants = static_cast<unsigned>(burst_atlases_.size());
            variant = std::uniform_int_distribution<unsigned>(0, variants - 1)(fallback_random_);
            if (variants > 1 && static_cast<int>(variant) == fallback_previous_burst_) {
                variant = (variant + 1) % variants;
            }
            fallback_previous_burst_ = static_cast<int>(variant);
        }
        if (fallback_bursts_.size() >= 24) {
            fallback_bursts_.erase(fallback_bursts_.begin());
        }
        fallback_bursts_.push_back({impact.point, variant, impact.seconds, headshot,
                                    impact.zone,
                                    impact.confirmed || !impact.actor ? impact.confirmed
                                        : std::optional{ConfirmedHitAttachment{impact.actor}},
                                    impact.exact});
    }

    std::erase_if(fallback_bursts_, [this, seconds](const DrillHitBurst& burst) {
        const double life = burst.headshot ? double(burst_life_) : 0.12;
        return seconds - burst.seconds >= life;
    });

    const double tick = seconds_to_impact_tick(seconds);
    for (auto* set : emitter_batches()) {
        if (set->sim) {
            set->sim->update(tick, camera);
        }
    }
}

void DrillDraw::draw_blood_emitters(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                                    ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                                    const av::MapCamera& camera)
{
    if (!width || !height || !emitter_vs_ || !emitter_ps_) {
        return;
    }

    bool any_draw = false;
    constexpr std::array<std::array<float, 2>, 4> corners{{
        {-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}
    }};
    for (auto* set : emitter_batches()) {
        set->cpu_vertices.clear();
        if (!set->sim || !set->vertex_buffer) {
            continue;
        }
        for (const auto& v : set->sim->vertices()) {
            const int tex_idx = static_cast<int>(std::lround(v.x[1]));
            if (tex_idx < 0 || tex_idx >= ImpactEmitters::NT || !set->textures[tex_idx]) {
                continue;
            }
            if (set->cpu_vertices.size() >= ImpactEmitters::MAXP * 4) {
                break;
            }
            for (const auto& corner : corners) {
                EmitterBatchVertex bv{};
                bv.corner[0] = corner[0];
                bv.corner[1] = corner[1];
                std::memcpy(bv.c, v.c, sizeof(v.c));
                std::memcpy(bv.ax, v.ax, sizeof(v.ax));
                std::memcpy(bv.ay, v.ay, sizeof(v.ay));
                std::memcpy(bv.p, v.p, sizeof(v.p));
                std::memcpy(bv.g, v.g, sizeof(v.g));
                std::memcpy(bv.k, v.k, sizeof(v.k));
                std::memcpy(bv.t, v.t, sizeof(v.t));
                std::memcpy(bv.x, v.x, sizeof(v.x));
                set->cpu_vertices.push_back(bv);
            }
        }
        if (!set->cpu_vertices.empty()) {
            any_draw = true;
        }
    }
    if (!any_draw) {
        return;
    }

    const auto matrix = camera_view_projection(camera, width, height);
    EmitterConstants constants{};
    std::memcpy(&constants.view_projection, &matrix, sizeof(matrix));
    context->UpdateSubresource(emitter_constants_.Get(), 0, nullptr, &constants, 0, 0);

    context->OMSetRenderTargets(1, &target, depth);
    context->OMSetBlendState(emitter_blend_.Get(), nullptr, UINT_MAX);
    context->OMSetDepthStencilState(effect_depth_.Get(), 0);
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster_.Get());
    context->IASetInputLayout(emitter_layout_.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetIndexBuffer(emitter_indices_.Get(), DXGI_FORMAT_R16_UINT, 0);
    context->VSSetShader(emitter_vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, emitter_constants_.GetAddressOf());
    context->PSSetShader(emitter_ps_.Get(), nullptr, 0);
    context->PSSetSamplers(0, 1, burst_sampler_.GetAddressOf());

    constexpr UINT stride = sizeof(EmitterBatchVertex);
    constexpr UINT offset = 0;
    for (auto* set : emitter_batches()) {
        if (set->cpu_vertices.empty()) {
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE mapping{};
        require(context->Map(set->vertex_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapping),
                "Map blood emitter vertices");
        std::memcpy(mapping.pData, set->cpu_vertices.data(),
                    set->cpu_vertices.size() * sizeof(EmitterBatchVertex));
        context->Unmap(set->vertex_buffer.Get(), 0);

        std::array<ID3D11ShaderResourceView*, ImpactEmitters::NT> srvs{};
        for (std::size_t i = 0; i < ImpactEmitters::NT; ++i) {
            srvs[i] = set->textures[i].Get();
        }
        context->PSSetShaderResources(0, ImpactEmitters::NT, srvs.data());
        context->IASetVertexBuffers(0, 1, set->vertex_buffer.GetAddressOf(), &stride, &offset);
        const auto quad_count = static_cast<UINT>(set->cpu_vertices.size() / 4);
        context->DrawIndexed(quad_count * 6, 0, 0);
    }

    std::array<ID3D11ShaderResourceView*, ImpactEmitters::NT> unbind{};
    context->PSSetShaderResources(0, ImpactEmitters::NT, unbind.data());
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R16_UINT, 0);
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->OMSetDepthStencilState(nullptr, 0);
    context->RSSetState(nullptr);
}

void DrillDraw::draw_impact_sprites(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                                   ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                                   const av::MapCamera& camera, double seconds,
                                   std::span<const DrillDecal> decals,
                                   std::span<const DrillHitBurst> bursts)
{
    if ((decals.empty() && (bursts.empty() || burst_atlases_.empty())) || !width || !height) {
        return;
    }
    const auto direction = av::map_forward(camera.yaw, camera.pitch);
    const auto matrix = camera_view_projection(camera, width, height);


    const Vec3 forward{direction[0], direction[1], direction[2]};
    auto side = glm::cross(forward, Vec3{0, 1, 0});
    if (glm::length(side) < 1e-6) {
        side = glm::cross(forward, Vec3{0, 0, 1});
    }
    const auto right = glm::normalize(side);
    const auto up = glm::cross(right, forward);
    const Vec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
    const auto half = double(burst_size_) * .5;
    const auto lift_offset = double(burst_size_) * (double(burst_contact_) - .5);

    context->OMSetRenderTargets(1, &target, depth);
    context->OMSetBlendState(effect_blend_.Get(), nullptr, UINT_MAX);
    context->OMSetDepthStencilState(effect_depth_.Get(), 0);
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster_.Get());
    context->IASetInputLayout(burst_layout_.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(burst_vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, burst_constants_.GetAddressOf());
    context->PSSetShader(burst_ps_.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, burst_constants_.GetAddressOf());
    context->PSSetSamplers(0, 1, burst_sampler_.GetAddressOf());

    const auto append_quad = [&](const Vec3& center, const Vec3& x, const Vec3& y, float alpha) {
        const auto a = center - x - y, b = center + x - y;
        const auto c = center + x + y, d = center - x + y;
        const auto push = [&](const Vec3& p, float u, float v) {
            burst_mesh_.push_back({{float(p.x), float(p.y), float(p.z)}, {u, v}, alpha});
        };
        push(a, 0, 1);
        push(b, 1, 1);
        push(c, 1, 0);
        push(a, 0, 1);
        push(c, 1, 0);
        push(d, 0, 0);
    };
    const auto draw_sprites = [&](const SpriteConstants& constants, ID3D11ShaderResourceView* atlas) {
        if (burst_mesh_.empty()) return;
        if (burst_mesh_.size() > burst_capacity_) {
            burst_capacity_ = static_cast<unsigned>(burst_mesh_.size() * 2);
            const D3D11_BUFFER_DESC desc{burst_capacity_ * static_cast<UINT>(sizeof(SpriteVertex)),
                D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE};
            require(device_->CreateBuffer(&desc, nullptr, burst_vertices_.ReleaseAndGetAddressOf()),
                    "Create sprite vertex buffer");
        }
        D3D11_MAPPED_SUBRESOURCE mapping{};
        require(context->Map(burst_vertices_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapping),
                "Map sprite vertices");
        std::memcpy(mapping.pData, burst_mesh_.data(),
                    burst_mesh_.size() * sizeof(SpriteVertex));
        context->Unmap(burst_vertices_.Get(), 0);
        context->UpdateSubresource(burst_constants_.Get(), 0, nullptr, &constants, 0, 0);
        constexpr UINT stride = sizeof(SpriteVertex), offset = 0;
        context->IASetVertexBuffers(0, 1, burst_vertices_.GetAddressOf(), &stride, &offset);
        context->PSSetShaderResources(0, 1, &atlas);
        context->Draw(static_cast<UINT>(burst_mesh_.size()), 0);
        burst_mesh_.clear();
    };

    SpriteConstants constants{};
    std::memcpy(&constants.camera, &matrix, sizeof(matrix));
    constants.uv = {1, 1, 0, 0};
    constants.tint = {23.f / 255, 18.f / 255, 15.f / 255, decal_texture_ ? 0.f : 1.f};
    for (const auto& decal : decals) {
        const auto alpha = decal.opacity(seconds);
        if (alpha <= 0 || seconds < decal.seconds) continue;
        const auto& point = decal.impact.point;
        const auto n = glm::normalize(decal.impact.normal);
        const auto rotation = n.z < -1. + 1e-10 ? glm::dquat{0, 0, -1, 0}
            : glm::normalize(glm::dquat{1 + n.z, -n.y, n.x, 0});
        const double hash = std::sin(glm::dot(point, Vec3{12.9898, 78.233, 37.719})) * 43758.5453;
        const double angle = (hash - std::floor(hash)) * 2 * std::numbers::pi;
        const double extent = decal.size * .5;
        const auto x = rotation * Vec3{std::cos(angle), std::sin(angle), 0} * extent;
        const auto y = rotation * Vec3{-std::sin(angle), std::cos(angle), 0} * extent;
        append_quad(point, x, y, alpha);
    }
    context->RSSetState(decal_raster_.Get());
    draw_sprites(constants, decal_texture_.Get());
    context->RSSetState(raster_.Get());
    constants.tint = {1, 1, 1, 0};

    for (const auto& burst : bursts) {
        const auto age = seconds - burst.seconds;
        if (!burst.headshot || burst_atlases_.empty() || age < 0 || age >= burst_life_) continue;
        const auto frame = std::min(burst_frames_ - 1,
            static_cast<unsigned>(age / burst_life_ * burst_frames_));
        const auto column = frame % burst_columns_, row = frame / burst_columns_;
        constants.uv = {1.f / burst_columns_, 1.f / burst_rows_,
                        float(column) / burst_columns_, float(row) / burst_rows_};
        auto away = eye - burst.point;
        const auto length = glm::length(away);
        const Vec3 toward = length > 1e-9 ? away / length * double(burst_lift_) : Vec3{};
        append_quad(burst.point + toward + up * lift_offset, right * half, up * half, 1.f);
        draw_sprites(constants, burst_atlases_[burst.variant % burst_atlases_.size()].Get());
    }
    ID3D11ShaderResourceView* none = nullptr;
    context->PSSetShaderResources(0, 1, &none);
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->OMSetDepthStencilState(nullptr, 0);
    context->RSSetState(nullptr);
}

void DrillDraw::draw_deathmatch_barrier(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                                        ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                                        const av::MapCamera& camera, const av::net::DeathmatchBoundary* boundary,
                                        const av::net::DeathmatchWallState* walls, double seconds)
{
    if (!depth) return;
    (void)seconds;
    barrier_mesh_.clear();
    const auto emit = [&](auto position, float alpha) {
        barrier_mesh_.push_back({position, {0, 0, 0, alpha}});
    };
    if (walls) emit_deathmatch_walls(*walls, emit);
    else if (boundary && deathmatch_barrier_in_range(*boundary, camera.eye)) {
        barrier_circle_.update(*boundary);
        barrier_circle_.emit(camera.eye, [&](auto position) { emit(position, 0.10f); });
    }
    if (barrier_mesh_.empty()) return;
    if (!barrier_shader_) {
        const auto code = compile("barrier_ps", "ps_5_0");
        require(device_->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &barrier_shader_),
                "Create Deathmatch barrier shader");
    }
    draw_geometry(context, target, depth, width, height, camera, true, false, &barrier_mesh_, false,
                  barrier_shader_.Get());
}

void DrillDraw::draw_geometry(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                              ID3D11DepthStencilView* depth, unsigned width, unsigned height,
                              const av::MapCamera& camera, bool effects, bool requested_ssao,
                              const std::vector<Vertex>* mesh, bool no_depth, ID3D11PixelShader* effect_shader)
{
    constexpr bool ssao = false;
    const auto& geometry = mesh ? *mesh : mesh_;
    if (geometry.size() > vertex_capacity_) {
        vertex_capacity_ = static_cast<unsigned>(geometry.size() * 2);
        const D3D11_BUFFER_DESC desc{vertex_capacity_ * static_cast<UINT>(sizeof(Vertex)),
            D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE};
        require(device_->CreateBuffer(&desc, nullptr, vertices_.ReleaseAndGetAddressOf()),
                "Create drill vertex buffer");
    }
    D3D11_MAPPED_SUBRESOURCE mapping{};
    require(context->Map(vertices_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapping),
            "Map drill vertices");
    std::memcpy(mapping.pData, geometry.data(), geometry.size() * sizeof(Vertex));
    context->Unmap(vertices_.Get(), 0);

    const auto direction = av::map_forward(camera.yaw, camera.pitch);
    auto view = XMMatrixLookToRH(XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1),
        XMVectorSet(direction[0], direction[1], direction[2], 0), XMVectorSet(0, 1, 0, 0));
    if (camera.roll != 0) {
        view = view * XMMatrixRotationZ(camera.roll);
    }
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
    const auto projection = XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2,
                                                     float(width) / height, av::map_camera_near, av::map_camera_far);
    GeometryConstants constants{};
    XMStoreFloat4x4(&constants.view_projection, view * projection);
    if (!effects) {
        constants.shadows = ground_shadows_.parameters();
    }
    if (ssao) {
        arena_ao_.reset(device_.Get(), (width + 1) / 2, (height + 1) / 2);
        XMFLOAT4X4 proj;
        XMStoreFloat4x4(&proj, projection);
        constants.ssao = arena_ao_.parameters(proj, width, height);
    }
    context->UpdateSubresource(transform_.Get(), 0, nullptr, &constants, 0, 0);
    context->OMSetBlendState(effects ? effect_blend_.Get() : nullptr, nullptr, UINT_MAX);
    context->RSSetState(raster_.Get());
    constexpr UINT stride = sizeof(Vertex), offset = 0;
    context->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
    context->IASetInputLayout(layout_.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, transform_.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, transform_.GetAddressOf());
    const auto count = static_cast<UINT>(geometry.size());
    ID3D11ShaderResourceView* views[3]{};
    if (ssao) {
        const D3D11_VIEWPORT half_viewport{0, 0, float(arena_ao_.width), float(arena_ao_.height), 0, 1};
        context->RSSetViewports(1, &half_viewport);
        context->PSSetShaderResources(12, 3, views);
        context->OMSetRenderTargets(0, nullptr, arena_ao_.depth.Get());
        context->OMSetDepthStencilState(nullptr, 0);
        context->ClearDepthStencilView(arena_ao_.depth.Get(), D3D11_CLEAR_DEPTH, 1, 0);
        context->PSSetShader(nullptr, nullptr, 0);
        context->Draw(count, 0);
        auto* ao_target = arena_ao_.target.Get();
        context->OMSetRenderTargets(1, &ao_target, nullptr);
        context->OMSetDepthStencilState(flash_depth_.Get(), 0);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(ao_vs_.Get(), nullptr, 0);
        context->PSSetShader(ao_ps_.Get(), nullptr, 0);
        views[0] = arena_ao_.depth_view.Get();
        context->PSSetShaderResources(12, 1, views);
        context->Draw(3, 0);
        views[1] = arena_ao_.view.Get();
        context->IASetInputLayout(layout_.Get());
        context->VSSetShader(vs_.Get(), nullptr, 0);
    }
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->OMSetRenderTargets(1, &target, depth);
    context->OMSetDepthStencilState(effects ? (no_depth ? tracer_depth_.Get() : effect_depth_.Get()) : nullptr, 0);
    context->PSSetShader(effect_shader ? effect_shader : ps_.Get(), nullptr, 0);
    views[2] = constants.shadows.count ? ground_shadows_.view() : nullptr;
    context->PSSetShaderResources(12, 3, views);
    context->Draw(count, 0);
    ID3D11ShaderResourceView* unbind[3]{};
    context->PSSetShaderResources(12, 3, unbind);
}

// port: app/site/next/js/Bhns2eNL.js (the Z effect apply, setLook and render) plus the
// shader above. `age` is the time since the pop, `seconds` the blind length.
void DrillDraw::draw_blind(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                           unsigned width, unsigned height, const av::MapCamera& camera,
                           const DrillBlind& blind, double now)
{
    const double age = now - blind.from;
    const double seconds = blind.seconds;
    const auto source = blind.source;
    if (!target || width == 0 || height == 0 || age < 0 || seconds <= 0) {
        return;
    }
    double wash = 1, wash_size = 1, source_amount = 0;
    if (age < seconds) {
        const double ae = age / seconds;
        source_amount = 1 - std::clamp((ae - .75) / .15, 0., 1.);
    } else {
        const double af = std::min(1.0, (age - seconds) / .05);
        wash = std::max(0.0, 1 - (flash_wash_sample(flash_wash_fade, af * .2) - .3) / .7);
        wash_size = std::max(.02, 1 - flash_wash_sample(flash_wash_size, af));
    }
    bool hush_blind = false;
    if (wash <= .001 && !hush_blind) {
        return;
    }
    // Bhns2eNL.js apply(): the source is projected once, when a new flash starts (a4 !== id),
    // and stays at that screen spot while you turn.
    const double blind_key = blind.from;
    if (blind_key != blind_key_) {
        blind_key_ = blind_key;
        const auto direction = av::map_forward(camera.yaw, camera.pitch);
        auto view = XMMatrixLookToRH(
            XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1),
            XMVectorSet(direction[0], direction[1], direction[2], 0), XMVectorSet(0, 1, 0, 0));
        if (camera.roll != 0.f) {
            view = view * XMMatrixRotationZ(camera.roll);
        }
        const float tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
        const auto projection = XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2,
                                                         float(width) / float(height), .1f, 1e4f);
        const auto clip = XMVector4Transform(
            XMVectorSet(float(source.x), float(source.y), float(source.z), 1), view * projection);
        const float w = XMVectorGetW(clip);
        blind_src_x_ = .5f;
        blind_src_y_ = .5f;
        blind_in_front_ = 0.f;
        if (std::abs(w) > 1e-6f) {
            // three.js Vector3.project divides by w too; behind the camera z/w lands past 1.
            blind_src_x_ = XMVectorGetX(clip) / w * .5f + .5f;
            blind_src_y_ = XMVectorGetY(clip) / w * .5f + .5f;
            blind_in_front_ = w > 0 && XMVectorGetZ(clip) / w < 1.f ? 1.f : 0.f;
        }
    }
    const float src_x = blind_src_x_, src_y = blind_src_y_, in_front = blind_in_front_;
    const auto look = flash_agent_look(blind.agent);
    FlashConstants constants;
    constants.src = {src_x, src_y, float(width) / float(height), float(now)};
    constants.wash = {float(wash), 1.f, 2.f, in_front};
    constants.misc = {.65f, float(source_amount), float(wash_size), 0.f};
    constants.bg = {2.125f, 1.125f, 2.5f, 0.f};
    constants.colorB = look.colorB;
    constants.colorC = look.colorC;
    constants.a = look.a;
    constants.a2 = look.a2;
    constants.e = look.e;
    context->UpdateSubresource(flash_constants_.Get(), 0, nullptr, &constants, 0, 0);
    context->PSSetShaderResources(0, 1, flash_glow_.GetAddressOf());
    context->PSSetSamplers(0, 1, flash_sampler_.GetAddressOf());
    ID3D11PixelShader* pixel_shader = flash_ps_.Get();
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(flash_blend_.Get(), nullptr, UINT_MAX);
    context->OMSetDepthStencilState(flash_depth_.Get(), 0);
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster_.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(flash_vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, flash_constants_.GetAddressOf());
    context->PSSetShader(pixel_shader, nullptr, 0);
    context->PSSetConstantBuffers(0, 1, flash_constants_.GetAddressOf());
    context->Draw(3, 0);
}

}
