#include <cstdio>
#include <cstdlib>
#include "av/render/static_map.hpp"
#include "av/sim/collision.hpp"
#include "av/render/upload_context.hpp"

#ifndef AV_COMPETITIVE_LOW_LEGACY_LIGHTING
#define AV_COMPETITIVE_LOW_LEGACY_LIGHTING 0
#endif
#include "av/render/scene_target.hpp"

#include "av/assets/image.hpp"
#include "av/assets/map_visual.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "agents/ground_shadows.hpp"
#include "map_data.hpp"
#include "map_occlusion.hpp"
#include <engine/render/src/map_depth_layer.hpp>
#include "map_depth_runs.hpp"
#include "map_target_cache.hpp"
#include "map_lit_runs.hpp"
#include "map_pvs.hpp"
#include "map_visibility.hpp"
#include "av/render/render_mt/render_jobs.hpp"
#include "map_scoreboard.hpp"
#include "map_vfx.hpp"
#include <engine/render/src/shadow_cascades.hpp>

#include "shader_bytecode.hpp"

#include "av/render/ab_switch.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <execution>
#include <fstream>
#include <future>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>


namespace av {
namespace {

using Microsoft::WRL::ComPtr;
using namespace map_detail;
using Float3 = std::array<float, 3>;
using Float4 = std::array<float, 4>;

constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
// Batches smaller than this half diagonal in metres are always drawn, see the PVS note below.
constexpr float pvs_min_radius = 3;

void require(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(std::string(operation) + " failed (" +
                                 std::to_string(result) + ")");
    }
}

ShaderBlob compile(const char* entry, const char* model)
{
    static ShaderBytecode bytecode = ShaderBytecode::from_library("static_map");
    return bytecode.get(entry, model);
}

ComPtr<ID3D11Buffer> make_buffer(ID3D11Device* device, UINT kind, std::size_t size,
                                  const void* data = nullptr)
{
    if (size > UINT_MAX) {
        throw std::runtime_error("Map buffer exceeds the D3D11 limit");
    }
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(size);
    desc.BindFlags = kind;
    desc.Usage = data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA initial{data};
    ComPtr<ID3D11Buffer> result;
    require(device->CreateBuffer(&desc, data ? &initial : nullptr, &result), "CreateBuffer");
    return result;
}

// D3D11 only creates a block compressed texture when its top mip is a multiple of 4. The pack
// keeps 1x1 and 2x2 images compressed, so those are padded to one block and decoded to RGBA8
// by the GPU, mip by mip.
class SmallDecoder {
public:
    SmallDecoder(ID3D11Device* device, ID3D11VertexShader* vertex, ID3D11PixelShader* pixel)
        : device_(device), vertex_(vertex), pixel_(pixel)
    {
        device->GetImmediateContext(&context_);
    }

    ComPtr<ID3D11ShaderResourceView> decode(const assets::Texture& texture, bool srgb) const
    {
        using F = assets::TextureFormat;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = texture.mips.front().width;
        desc.Height = texture.mips.front().height;
        desc.MipLevels = static_cast<UINT>(texture.mips.size());
        desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> decoded;
        require(device_->CreateTexture2D(&desc, nullptr, &decoded), "Create decoded small texture");
        DXGI_FORMAT source = DXGI_FORMAT_UNKNOWN;
        switch (texture.format) {
        case F::bc1: source = DXGI_FORMAT_BC1_UNORM; break;
        case F::bc3: source = DXGI_FORMAT_BC3_UNORM; break;
        case F::bc4: source = DXGI_FORMAT_BC4_UNORM; break;
        case F::bc5: source = DXGI_FORMAT_BC5_UNORM; break;
        case F::bc7: source = DXGI_FORMAT_BC7_UNORM; break;
        case F::rgba8:
            throw std::runtime_error("SmallDecoder expects a block-compressed texture format");
        }
        const UINT block = (texture.format == F::bc1 || texture.format == F::bc4) ? 8 : 16;
        std::scoped_lock lock(upload_context_mutex);
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vertex_, nullptr, 0);
        context_->PSSetShader(pixel_, nullptr, 0);
        context_->OMSetDepthStencilState(nullptr, 0);
        context_->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        context_->RSSetState(nullptr);
        for (UINT level = 0; level < desc.MipLevels; ++level) {
            const auto& mip = texture.mips[level];
            D3D11_TEXTURE2D_DESC padded{};
            padded.Width = (mip.width + 3) / 4 * 4;
            padded.Height = (mip.height + 3) / 4 * 4;
            padded.MipLevels = padded.ArraySize = padded.SampleDesc.Count = 1;
            padded.Format = source;
            padded.Usage = D3D11_USAGE_IMMUTABLE;
            padded.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const D3D11_SUBRESOURCE_DATA data{mip.bytes.data(), (padded.Width / 4) * block, 0};
            ComPtr<ID3D11Texture2D> blocks;
            require(device_->CreateTexture2D(&padded, &data, &blocks), "Create padded block texture");
            ComPtr<ID3D11ShaderResourceView> input;
            require(device_->CreateShaderResourceView(blocks.Get(), nullptr, &input),
                    "Create padded block view");
            D3D11_RENDER_TARGET_VIEW_DESC target_desc{};
            target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            target_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            target_desc.Texture2D.MipSlice = level;
            ComPtr<ID3D11RenderTargetView> target;
            require(device_->CreateRenderTargetView(decoded.Get(), &target_desc, &target),
                    "Create decoded mip target");
            context_->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
            const D3D11_VIEWPORT view{0, 0, static_cast<float>(mip.width),
                                      static_cast<float>(mip.height), 0, 1};
            context_->RSSetViewports(1, &view);
            context_->PSSetShaderResources(9, 1, input.GetAddressOf());
            context_->Draw(3, 0);
        }
        ID3D11ShaderResourceView* none = nullptr;
        context_->PSSetShaderResources(9, 1, &none);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc{};
        view_desc.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view_desc.Texture2D.MipLevels = desc.MipLevels;
        ComPtr<ID3D11ShaderResourceView> view;
        require(device_->CreateShaderResourceView(decoded.Get(), &view_desc, &view),
                "Create decoded small texture view");
        return view;
    }

private:
    ID3D11Device* device_;
    ComPtr<ID3D11DeviceContext> context_;
    ID3D11VertexShader* vertex_;
    ID3D11PixelShader* pixel_;
};

ComPtr<ID3D11ShaderResourceView> upload(ID3D11Device* device, const assets::Texture& texture,
                                      bool srgb, const SmallDecoder* decoder = nullptr)
{
    using F = assets::TextureFormat;
    if (texture.mips.empty()) {
        throw std::runtime_error("Map texture has no mip levels");
    }
    if (decoder && texture.format != F::rgba8 &&
        (texture.mips.front().width % 4 || texture.mips.front().height % 4)) {
        return decoder->decode(texture, srgb);
    }
    D3D11_TEXTURE2D_DESC desc{};
    const auto& first = texture.mips.front();
    desc.Width = first.width;
    desc.Height = first.height;
    desc.MipLevels = static_cast<UINT>(texture.mips.size());
    desc.ArraySize = 1;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    switch (texture.format) {
    case F::rgba8: desc.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : color_format; break;
    case F::bc1: desc.Format = srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM; break;
    case F::bc3: desc.Format = srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM; break;
    case F::bc7: desc.Format = srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM; break;
    case F::bc5: desc.Format = DXGI_FORMAT_BC5_UNORM; break;
    case F::bc4: desc.Format = DXGI_FORMAT_BC4_UNORM; break;
    }
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (const auto& mip : texture.mips) {
        const UINT pitch = texture.format == F::rgba8 ? mip.width * 4 :
            ((mip.width + 3) / 4) *
                ((texture.format == F::bc1 || texture.format == F::bc4) ? 8 : 16);
        data.push_back({mip.bytes.data(), pitch, 0});
    }
    ComPtr<ID3D11Texture2D> resource;
    const auto status = device->CreateTexture2D(&desc, data.data(), &resource);
    if (FAILED(status)) {
        throw std::runtime_error("Upload map texture " + std::to_string(desc.Width) + "x" +
            std::to_string(desc.Height) + ", " + std::to_string(desc.MipLevels) +
            " mips, DXGI format " + std::to_string(desc.Format) +
            " failed (" + std::to_string(status) + ")");
    }
    ComPtr<ID3D11ShaderResourceView> view;
    require(device->CreateShaderResourceView(resource.Get(), nullptr, &view),
            "Create map texture view");
    return view;
}

struct MaterialTexture {
    ComPtr<ID3D11ShaderResourceView> legacy;
    ComPtr<ID3D11ShaderResourceView> mipped;

    ID3D11ShaderResourceView* enhanced() const
    {
        return mipped ? mipped.Get() : legacy.Get();
    }
};

MaterialTexture upload_material(ID3D11Device* device, const assets::Texture& texture,
                                bool srgb, const SmallDecoder* decoder = nullptr)
{
    if (texture.format != assets::TextureFormat::rgba8 || texture.mips.size() != 1 ||
        texture.mips.front().width <= 1 || texture.mips.front().height <= 1) {
        return {upload(device, texture, srgb, decoder), {}};
    }

    static const auto linear = [] {
        std::array<float, 256> values{};
        for (unsigned i = 0; i < values.size(); ++i) {
            values[i] = srgb_to_linear(i / 255.0f);
        }
        return values;
    }();

    assets::Texture chain = texture;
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
                Float4 sum{};
                for (unsigned sy = y0; sy < y1; ++sy) {
                    for (unsigned sx = x0; sx < x1; ++sx) {
                        const auto offset = (std::size_t{sy} * src.width + sx) * 4;
                        for (unsigned c = 0; c < 4; ++c) {
                            const auto sample = src.bytes[offset + c];
                            sum[c] += srgb && c < 3 ? linear[sample] : sample / 255.0f;
                        }
                    }
                }
                const auto offset = (std::size_t{y} * dst.width + x) * 4;
                for (unsigned c = 0; c < 4; ++c) {
                    float value = sum[c] / count;
                    if (srgb && c < 3) {
                        value = value <= .0031308f ? value * 12.92f :
                            1.055f * std::pow(value, 1.0f / 2.4f) - .055f;
                    }
                    dst.bytes[offset + c] = static_cast<std::uint8_t>(std::lround(value * 255));
                }
            }
        }
        chain.mips.push_back(std::move(dst));
    }

    // Both views share the same immutable resource. Legacy sampling sees only mip zero.
    MaterialTexture result;
    result.mipped = upload(device, chain, srgb);
    ComPtr<ID3D11Resource> resource;
    result.mipped->GetResource(&resource);
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    result.mipped->GetDesc(&desc);
    desc.Texture2D.MipLevels = 1;
    require(device->CreateShaderResourceView(resource.Get(), &desc, &result.legacy),
            "Create legacy map texture view");
    return result;
}

D3D11_TEXTURE_ADDRESS_MODE wrap(unsigned mode)
{
    if (mode == 33071) {
        return D3D11_TEXTURE_ADDRESS_CLAMP;
    }
    return mode == 33648 ? D3D11_TEXTURE_ADDRESS_MIRROR : D3D11_TEXTURE_ADDRESS_WRAP;
}

using FilterKey = std::tuple<unsigned, unsigned, unsigned, unsigned>;
using Samplers = std::map<FilterKey, ComPtr<ID3D11SamplerState>>;

ID3D11SamplerState* sampler(ID3D11Device* device, Samplers& cache,
                            const assets::TextureSlot& slot)
{
    const FilterKey key{slot.wrap_s, slot.wrap_t, slot.min_filter, slot.mag_filter};
    auto& state = cache[key];
    if (!state) {
        D3D11_SAMPLER_DESC desc{};
        const bool min = slot.min_filter != 9728 && slot.min_filter != 9984 &&
                         slot.min_filter != 9986;
        const bool mag = slot.mag_filter != 9728;
        const bool mip = slot.min_filter == 0 || slot.min_filter >= 9986;
#ifndef _WIN32
        constexpr unsigned D3D11_FILTER_REDUCTION_TYPE_STANDARD = 0; // Not in the MinGW headers.
#endif
        desc.Filter = D3D11_ENCODE_BASIC_FILTER(static_cast<unsigned>(min),
            static_cast<unsigned>(mag), static_cast<unsigned>(mip),
            D3D11_FILTER_REDUCTION_TYPE_STANDARD);
        desc.AddressU = wrap(slot.wrap_s);
        desc.AddressV = wrap(slot.wrap_t);
        desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        desc.MaxLOD = slot.min_filter == 9728 || slot.min_filter == 9729 ? 0 : D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&desc, &state), "CreateSamplerState");
    }
    return state.Get();
}

struct Slot {
    Float4 scale_offset{};
    Float4 rotation_uv{};
};

struct MaterialConstants {
    Float4 base_color{};
    Float4 emissive{};
    Float4 surface{};
    Float4 lightmap{};
    std::array<unsigned, 4> flags{};
    std::array<Slot, 5> slots{};
    std::array<Float4, 4> scroll{};
    Float4 emission_params{1};
    Float4 layer_tint{1, 1, 1, 4};
    Float4 layer_params{0, 1, 0, 0};
    Float4 paint_params{};
    Float4 overlay_params{};
    Float4 ao_color{0, 0, 0, 1};
    Float4 mra_params{1, 0.04f, 1, 1};
};

struct MaterialDraw {
    ComPtr<ID3D11Buffer> constants;
    std::array<ID3D11ShaderResourceView*, 9> views{};
    std::array<ID3D11ShaderResourceView*, 9> valorant_views{};
    ID3D11ShaderResourceView* ao{};
    ID3D11ShaderResourceView* overlay_view{};
    ID3D11ShaderResourceView* layer_mra_view{};
    std::array<ID3D11SamplerState*, 5> samplers{};
    std::array<ID3D11SamplerState*, 5> valorant_samplers{};
    unsigned blend{};
    unsigned bias{};
    unsigned raster{};
    bool overlay{};
    bool two_sided{};
    bool mask{};
    bool cast_shadow{true};
    std::uint8_t water{}; // 0 none, else a water_ps kind. 3 and 6 use water_vs, 4 up are vistas.
    std::int16_t priority{}; // Source translucency sort priority, lower draws first.
};

// Cache sort keys once instead of chasing material indirections in every comparison.
struct TransparentDrawKey {
    float distance;
    unsigned index;
    unsigned bias;
    std::int16_t priority;

    bool operator<(const TransparentDrawKey& other) const noexcept {
        if (priority != other.priority) return priority < other.priority;
        if (bias != other.bias) return bias < other.bias;
        if (distance != other.distance) return distance > other.distance;
        return index < other.index;
    }
};

struct LocalConstants {
    Float4 position_radius;
    Float4 color;
    Float4 direction_outer;
    Float4 inner;
};

struct ShadowConstants {
    XMFLOAT4X4 shadow_matrix;
    Float4 shadow_params;
    Float4 sun_direction;
    std::array<XMFLOAT4X4, 3> cascade_matrices{};
    Float4 cascade_splits{};
    Float4 cascade_blends{};
};

struct FrameConstants {
    XMFLOAT4X4 view_projection;
    Float4 eye;
    Float4 sun_direction;
    Float4 sun_color;
    Float4 sky_light;
    Float4 fog;
    Float4 fog_params;
    Float4 camera_right;
    Float4 camera_up;
    Float4 camera_forward;
    std::array<LocalConstants, 14> locals{};
    Float4 lighting_params{};
    Float4 sky_params{};
    Float4 sky_tint{1, 1, 1, 0};
    agents::GroundShadowParams ground_shadows{};
    std::array<Float4, 4> arena_suns{};
    std::array<Float4, 22> arena_footprints{};
    // UE height fog in metres: height, falloff, start, cutoff; then directional colour and
    // exponent; then directional start, min opacity, density.
    Float4 height_fog{};
    Float4 height_fog_directional{};
    Float4 height_fog_extra{};
};

struct DoorConstants {
    XMFLOAT4X4 world{
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1};
    Float4 params{0, 0, 0, 0};
    Float4 bend_center{};
    Float4 bend_displacement{};
    Float4 glow{};
};

XMMATRIX door_world(const MapDoorTransform& pose, const BoundingBox& rest)
{
    if (pose.rotate) {
        const auto& [x, y, z] = pose.center;
        return XMMatrixTranslation(-x, -y, -z)
            * XMMatrixRotationNormal(XMVectorSet(pose.axis[0], pose.axis[1], pose.axis[2], 0),
                                     pose.angle * pose.progress)
            * XMMatrixTranslation(x, y, z);
    }
    if (pose.offset != 0) {
        const float amount = pose.offset * pose.progress;
        return XMMatrixTranslation(pose.axis[0] * amount, pose.axis[1] * amount, pose.axis[2] * amount);
    }
    const float dx = rest.Center.x - pose.center[0];
    const float dz = rest.Center.z - pose.center[2];
    const float direction = dx * pose.slide[0] + dz * pose.slide[1] < 0 ? -1.f : 1.f;
    const float amount = direction * pose.progress;
    return XMMatrixTranslation(pose.slide[0] * amount, pose.lift * pose.progress, pose.slide[1] * amount);
}

// openVaim training-arena-style.mjs and training-arena-config.mjs (e2f5531).
// The Fast Reflex footprint axes are all aligned with the map axes.

Float4 extend(const Float3& rgb, float w = 0)
{
    return {rgb[0], rgb[1], rgb[2], w};
}

Float4 scaled(const Float3& rgb, float factor)
{
    return {rgb[0] * factor, rgb[1] * factor, rgb[2] * factor, 0};
}

Float3 scaled3(const Float3& rgb, float factor)
{
    return {rgb[0] * factor, rgb[1] * factor, rgb[2] * factor};
}

XMMATRIX camera_view_matrix(const MapCamera& camera)
{
    const auto direction = map_forward(camera.yaw, camera.pitch);
    const auto forward = XMVectorSet(direction[0], direction[1], direction[2], 0);
    const auto eye = XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1);
    const auto up = XMVectorSet(0, 1, 0, 0);
    auto view = XMMatrixLookToRH(eye, forward, up);
    if (camera.roll != 0) {
        view = view * XMMatrixRotationZ(camera.roll);
    }
    return view;
}


struct MapTarget {
    unsigned width{};
    unsigned height{};
    unsigned samples{};
    bool complete{};
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11DepthStencilView> read_only_dsv;
    ComPtr<ID3D11ShaderResourceView> depth_view;
    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> resolved;
    ComPtr<ID3D11ShaderResourceView> color_view;

    void reset(ID3D11Device* device, UINT w, UINT h, unsigned aa, bool intermediate,
               bool sampled_depth)
    {
        if (map_detail::map_target_cache_matches({
                width, height, samples, complete, bool(depth), bool(dsv),
                bool(read_only_dsv), bool(depth_view), bool(color), bool(rtv),
                bool(resolved), bool(color_view)}, w, h, aa, intermediate, sampled_depth)) {
            return;
        }
        *this = {};
        width = w;
        height = h;
        samples = aa;
        UINT quality{};
        require(device->CheckMultisampleQualityLevels(depth_format, aa, &quality),
                "Check MSAA support");
        if (!quality) {
            throw std::runtime_error("Unsupported map MSAA sample count");
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = aa;
        desc.Format = sampled_depth ? DXGI_FORMAT_R32_TYPELESS : depth_format;
        desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | (sampled_depth ? D3D11_BIND_SHADER_RESOURCE : 0);
        require(device->CreateTexture2D(&desc, nullptr, &depth), "Create map depth texture");
        D3D11_DEPTH_STENCIL_VIEW_DESC depth_desc{};
        depth_desc.Format = depth_format;
        depth_desc.ViewDimension = aa > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS :
                                          D3D11_DSV_DIMENSION_TEXTURE2D;
        require(device->CreateDepthStencilView(depth.Get(), &depth_desc, &dsv), "Create map DSV");
        if (sampled_depth) {
            depth_desc.Flags = D3D11_DSV_READ_ONLY_DEPTH;
            require(device->CreateDepthStencilView(depth.Get(), &depth_desc, &read_only_dsv),
                    "Create read-only map DSV");
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R32_FLOAT;
            view.ViewDimension = aa > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS :
                                          D3D11_SRV_DIMENSION_TEXTURE2D;
            if (aa == 1) {
                view.Texture2D.MipLevels = 1;
            }
            require(device->CreateShaderResourceView(depth.Get(), &view, &depth_view),
                    "Create map depth SRV");
        }
        if (intermediate) {
            desc.Format = color_format;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            if (aa == 1) {
                desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
            }
            require(device->CreateTexture2D(&desc, nullptr, &color), "Create map color texture");
            require(device->CreateRenderTargetView(color.Get(), nullptr, &rtv), "Create map RTV");
            if (aa > 1) {
                desc.SampleDesc.Count = 1;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                require(device->CreateTexture2D(&desc, nullptr, &resolved), "Create MSAA resolve");
            }
            require(device->CreateShaderResourceView(resolved ? resolved.Get() : color.Get(),
                                                    nullptr, &color_view), "Create map SRV");
        }
        // Publish readiness only after the last required resource/view exists.
        complete = true;
    }
};

// Offline depth attribution targets. The reference depth is re-rendered from the frame's
// submitted opaque batches because D3D11 cannot map or resolve a multisampled depth texture.
// The coverage target matches the frame's sample count, then resolves to one sample for a
// per-batch readback. Only created when AIMVAL_BATCH_DUMP and AIMVAL_DEPTH_ATTRIBUTION are set.
struct AttributionTarget {
    unsigned width{};
    unsigned height{};
    unsigned samples{};
    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> resolved;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11DepthStencilView> dsv;

    void reset(ID3D11Device* device, unsigned w, unsigned h, unsigned sample_count)
    {
        if (w == width && h == height && sample_count == samples) {
            return;
        }
        *this = {};
        width = w;
        height = h;
        samples = sample_count;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = sample_count;
        desc.Format = color_format;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(device->CreateTexture2D(&desc, nullptr, &color), "Create attribution colour");
        require(device->CreateRenderTargetView(color.Get(), nullptr, &rtv),
                "Create attribution RTV");
        desc.Format = depth_format;
        desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        require(device->CreateTexture2D(&desc, nullptr, &depth), "Create attribution depth");
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
        dsv_desc.Format = depth_format;
        dsv_desc.ViewDimension = sample_count > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS
                                                  : D3D11_DSV_DIMENSION_TEXTURE2D;
        require(device->CreateDepthStencilView(depth.Get(), &dsv_desc, &dsv),
                "Create attribution DSV");
        if (sample_count > 1) {
            desc = {};
            desc.Width = w;
            desc.Height = h;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = color_format;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            require(device->CreateTexture2D(&desc, nullptr, &resolved),
                    "Create attribution resolve");
        }
        desc = {};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = color_format;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        require(device->CreateTexture2D(&desc, nullptr, &staging),
                "Create attribution staging");
    }

    // Resolves the diagnostic colour, then counts covered samples. With MSAA the resolve
    // averages 0/1 samples, so sum times the sample count recovers the sample total.
    [[nodiscard]] unsigned read(ID3D11DeviceContext* context) const
    {
        if (resolved) {
            context->ResolveSubresource(resolved.Get(), 0, color.Get(), 0, color_format);
        }
        context->CopyResource(staging.Get(), resolved ? resolved.Get() : color.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped),
                "Map attribution staging");
        unsigned long long sum = 0;
        const auto* row = static_cast<const unsigned char*>(mapped.pData);
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                sum += row[x * 4];
            }
            row += mapped.RowPitch;
        }
        context->Unmap(staging.Get(), 0);
        return static_cast<unsigned>((sum * samples + 127) / 255);
    }
};

struct AttributionSample {
    unsigned covered{};
    unsigned visible{};
};

struct AttributionResult {
    unsigned width{};
    unsigned height{};
    unsigned samples{};
    double cpu_ms{};
    std::vector<AttributionSample> per_batch;
};

struct VfxConstants {
    Float4 position_age;
    Float4 size_card;
    Float4 tint;
    Float4 motion;
    std::array<Float4, 2> layers;
    Float4 projection;
};

void viewport(ID3D11DeviceContext* context, UINT w, UINT h)
{
    const D3D11_VIEWPORT view{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    context->RSSetViewports(1, &view);
}



}


struct StaticMap::Impl {
    Impl(ID3D11Device* dev, const std::filesystem::path& path, const MapSky& sky);
    ~Impl();
    MaterialDraw material(const assets::Material& source, const Atlas* atlas,
                          const std::array<ID3D11ShaderResourceView*, 3>& baked, bool terrain,
                          bool foliage, std::optional<bool> two_sided_override,
                          bool authored_visual = false);
    void create_pipeline();
    void create_shadow();
    void create_cascades();
    void create_vfx(const assets::Pack&);
    void draw_vfx(ID3D11DeviceContext*, ID3D11RenderTargetView*, const Float4& projection,
                  float density);
    void bind_cascade_particle(ID3D11DeviceContext*, const MapVfxSystem::Draw&, const assets::MapVfxEmitter&,
                               const Float4& projection, float density);
    void render_shadow(ID3D11DeviceContext* context, const XMFLOAT4X4& matrix,
                       ID3D11DepthStencilView* target, unsigned size, float seconds,
                       const BoundingBox* casters = nullptr);
    void bind_depth_stream(ID3D11DeviceContext* context) const;
    void bind_full_stream(ID3D11DeviceContext* context) const;
    void build_probe(const Geometry& geometry, const assets::Scene& scene);
    void build_spatial_probe(const Geometry& geometry, const assets::Scene& scene);
    SpatialLightingSample sample_spatial(const Float3& point) const;
    bool sample_probe(const Float3& eye, ViewmodelLighting& out) const;
    void fullscreen(ID3D11DeviceContext* context, ID3D11PixelShader* ps,
                    ID3D11ShaderResourceView* image) const;
    [[nodiscard]] AttributionResult attribute_opaque_depth(ID3D11DeviceContext* context,
                                                           unsigned width, unsigned height,
                                                           unsigned sample_count);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11VertexShader> screen_vs;
    // Position only stream for the solid depth passes (A/B switch depth_stream).
    ComPtr<ID3D11VertexShader> depth_vs;
    ComPtr<ID3D11VertexShader> water_vs;
    ComPtr<ID3D11PixelShader> water_ps;
    ComPtr<ID3D11InputLayout> depth_layout;
    ComPtr<ID3D11Buffer> depth_vb;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11PixelShader> cutout_ps;
    ComPtr<ID3D11PixelShader> coverage_ps;
    ComPtr<ID3D11PixelShader> cutout_coverage_ps;
    ComPtr<ID3D11PixelShader> copy_ps;
    ComPtr<ID3D11PixelShader> sky_ps;
    ComPtr<ID3D11PixelShader> decode_ps;
    ComPtr<ID3D11PixelShader> shadow_ps;
    ComPtr<ID3D11Texture2D> shadow_depth;
    ComPtr<ID3D11DepthStencilView> shadow_dsv;
    ComPtr<ID3D11ShaderResourceView> shadow_view;
    ComPtr<ID3D11SamplerState> shadow_sampler;
    ComPtr<ID3D11RasterizerState> shadow_cull;
    ComPtr<ID3D11Buffer> shadow_frame;
    ComPtr<ID3D11Buffer> shadow_constants;
    ComPtr<ID3D11Buffer> color_settings;
    XMFLOAT4X4 shadow_matrix{};
    std::array<XMFLOAT4X4, 3> arena_shadow_matrices{};
    bool fastreflex{};
    bool shadow_ready{};
    bool animated_cutouts{};
    bool visual_enabled{true};
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    BoundingBox map_bounds;
    std::array<ComPtr<ID3D11DepthStencilView>, 3> cascade_dsv;
    ComPtr<ID3D11ShaderResourceView> cascade_view;
    std::optional<ShadowCascade> far_cascade;
    // The near cascades as last drawn. A frame with the same fit reuses the depth as is.
    std::array<std::optional<ShadowCascade>, 3> drawn_cascades;
    void reset_cascades()
    {
        far_cascade.reset();
        drawn_cascades.fill(std::nullopt);
    }
    Float3 far_eye{};
    std::optional<Float3> cascade_sun;
    std::vector<BoundingBox> cascade_batch_bounds;
    std::vector<unsigned> shadow_cutouts;
    std::vector<unsigned> visible_opaque;
    unsigned pvs_names{};
    unsigned pvs_missing{};
    std::pair<std::vector<std::string>, std::vector<std::string>> pvs_dump;
    ComPtr<ID3D11InputLayout> layout;
    std::array<std::array<ComPtr<ID3D11RasterizerState>, 2>, depth_raster_count> raster;
    std::array<ComPtr<ID3D11BlendState>, 3> blend;
    std::array<ComPtr<ID3D11DepthStencilState>, 3> depth;
    ComPtr<ID3D11Buffer> vb;
    ComPtr<ID3D11Buffer> ib;
    ComPtr<ID3D11Buffer> frame;
    ComPtr<ID3D11Buffer> door_constants;
    std::array<ComPtr<ID3D11BlendState>, 2> source_blend; // Premultiplied alpha, additive.
    std::map<std::string, MapDoorTransform, std::less<>> door_poses;
    std::map<std::string, Float3, std::less<>> door_irradiance;
    // Probe ambient for each batch with no lightmap, such as meshes from an extra map GLB.
    std::vector<Float3> unbaked_irradiance;
    std::vector<MaterialTexture> textures;
    std::vector<assets::TextureFormat> texture_formats;
    std::vector<std::array<ComPtr<ID3D11ShaderResourceView>, 3>> baked_textures;
    ComPtr<ID3D11ShaderResourceView> ao_white;
    SpatialLightingIndex spatial_index;
    mutable std::unique_ptr<sim::CollisionWorld> spatial_occluders;
    mutable std::once_flag spatial_occluders_once;
    mutable std::future<std::unique_ptr<sim::CollisionWorld>> spatial_occluders_future;
    // Render-thread-only first-person cache; exact coordinates avoid crossing a thin wall.
    mutable std::optional<ViewmodelLighting> cached_ambient;
    mutable Float3 cached_ambient_eye{};

    std::array<MaterialTexture, 2> layers;
    ComPtr<ID3D11ShaderResourceView> sky_texture;
    MapSky sky;
    Samplers samplers;
    unsigned anisotropy{};
    bool valorant_lighting{};
    ID3D11SamplerState* linear_clamp{};
    ID3D11SamplerState* linear_wrap{};
    ID3D11SamplerState* layer_wrap{};
    ComPtr<ID3D11SamplerState> lightmap_sampler;
    ID3D11SamplerState* valorant_layer_wrap{};
    std::map<std::pair<D3D11_TEXTURE_ADDRESS_MODE, D3D11_TEXTURE_ADDRESS_MODE>,
             ComPtr<ID3D11SamplerState>> valorant_samplers;
    std::vector<Batch> batches;
    // Offline capture only: the CPU geometry, kept so AIMVAL_BATCH_DUMP can classify submitted
    // triangles against the camera. Normal runs never copy it.
    std::optional<Geometry> audit_geometry;
    // Offline capture only: diagnostic targets are reused between frames while the env switch
    // is set. Normal runs never allocate or draw them.
    std::optional<AttributionTarget> attribution;
    std::vector<unsigned> draw_materials;
    std::vector<unsigned> visual_materials;
    std::vector<MaterialDraw> materials;
    [[nodiscard]] unsigned material_index(unsigned batch) const
    {
        return visual_enabled ? visual_materials[batch] : draw_materials[batch];
    }
    std::vector<std::pair<float, unsigned>> transparent;
    std::vector<TransparentDrawKey> transparent_keys;
    // tiny-cull-v1 hysteresis, one byte per batch, shared by the serial and job paths.
    std::vector<std::uint8_t> tiny_hidden;
    // Render MT visibility stage. Batches are frozen on first use after the constructor's
    // PVS exemptions; the workspace is reused every frame and read only after the join.
    render_mt::RenderJobPool* jobs{};
    std::vector<render_mt::VisibilityBatch<BoundingBox>> frozen_batches;
    render_mt::VisibilityWorkspace<std::uint64_t> visibility;
    std::uint64_t visibility_frame{};
    std::unique_ptr<Pvs> pvs;
    MapOccluders occluders;
    std::vector<std::uint8_t> occluded; // per batch, from the last frame that tested it
    Lighting lighting;
    MapTarget target;
    assets::MapMinimap minimap;
    std::unique_ptr<MapVfxSystem> vfx;
    ComPtr<ID3D11VertexShader> vfx_vs;
    ComPtr<ID3D11PixelShader> vfx_ps;
    ComPtr<ID3D11InputLayout> vfx_layout;
    ComPtr<ID3D11Buffer> vfx_vb;
    ComPtr<ID3D11Buffer> vfx_ib;
    ComPtr<ID3D11Buffer> vfx_constants;
    ComPtr<ID3D11BlendState> vfx_premultiplied;
    std::map<std::string, ComPtr<ID3D11ShaderResourceView>> vfx_textures;
    std::vector<std::array<ID3D11ShaderResourceView*, 4>> vfx_views;
    std::unique_ptr<map_detail::RangeScoreboard> range_scoreboard;
};

StaticMap::Impl::Impl(ID3D11Device* dev, const std::filesystem::path& path,
                      const MapSky& map_sky) : device(dev), sky(map_sky)
{
    const auto id = path.stem().string();
    fastreflex = id == "fastreflex";
    const auto pack = assets::read_pack(path);
    const auto pvs_data = map_json(pack, id + ".pvs.json");
    // The sections do not depend on each other.
    const auto parse = [&](const char* suffix) {
        return std::async(std::launch::async, optional_map_json, std::cref(pack), id + suffix);
    };
    auto detail_parse = parse(".detail.json");
    auto vcolors_parse = parse(".vcolors.json");
    const json lightmap, paint;
    lighting = read_lighting({});
    {
        const D3D11_TEXTURE2D_DESC desc{1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
            D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        const std::uint8_t white[4]{255, 255, 255, 255};
        const D3D11_SUBRESOURCE_DATA init{white, 4, 0};
        ComPtr<ID3D11Texture2D> texture;
        require(dev->CreateTexture2D(&desc, &init, &texture), "Create AO fallback texture");
        require(dev->CreateShaderResourceView(texture.Get(), nullptr, &ao_white),
                "Create AO fallback view");
    }
    minimap = assets::map_minimap(pack, id);
    const auto detail_data = detail_parse.get();
    const auto vcolors_data = vcolors_parse.get();
    auto geometry = build_geometry(pack.scene, lightmap, pvs_data, true,
                                         detail_data, vcolors_data, paint, nullptr, true, id);
    if (geometry.indices.empty()) {
        throw std::runtime_error("Map has no triangle geometry");
    }
    pvs = std::make_unique<Pvs>(pvs_data);
    create_pipeline();
    const SmallDecoder decoder(dev, screen_vs.Get(), decode_ps.Get());
    auto texture_upload = std::async(std::launch::async, [&] {
        for (const auto& texture : pack.scene.textures) {
            textures.push_back(upload_material(dev, texture, texture.srgb, &decoder));
            texture_formats.push_back(texture.format);
        }
    });
    vfx = std::make_unique<MapVfxSystem>(pack, id);
    frame = make_buffer(dev, D3D11_BIND_CONSTANT_BUFFER, sizeof(FrameConstants));
    door_constants = make_buffer(dev, D3D11_BIND_CONSTANT_BUFFER, sizeof(DoorConstants));
    vb = make_buffer(dev, D3D11_BIND_VERTEX_BUFFER,
                     geometry.vertices.size() * sizeof(Geometry::Vertex), geometry.vertices.data());
    {
        std::vector<std::array<float, 3>> positions;
        positions.reserve(geometry.vertices.size());
        for (const auto& vertex : geometry.vertices) {
            positions.push_back(vertex.surface.position);
        }
        depth_vb = make_buffer(dev, D3D11_BIND_VERTEX_BUFFER,
                               positions.size() * sizeof(positions[0]), positions.data());
    }
    batches = geometry.batches;

    if (const char* dump = std::getenv("AIMVAL_BATCH_DUMP"); dump && *dump) {
        audit_geometry = geometry;
    }
    auto occluder_build = std::async(std::launch::async, [&] {
        occluders.build(geometry, std::min(std::thread::hardware_concurrency() / 4, 3u));
    });
    pvs_names = geometry.pvs_total;
    pvs_missing = geometry.pvs_unmatched;
    pvs_dump = {geometry.pvs_baked_only, geometry.pvs_group_only};
    transparent.reserve(batches.size());
    visible_opaque.reserve(batches.size());
#include <engine/render/src/map_probe_load.inc>
    occluder_build.get();
    texture_upload.get();


    std::map<std::tuple<unsigned, int, bool, unsigned, unsigned>, unsigned> lookup;
    std::map<std::tuple<unsigned, int, bool, unsigned, unsigned>, unsigned> visual_lookup;
    for (const auto& batch : batches) {
        const std::tuple key{batch.material, batch.atlas, batch.foliage, batch.depth,
                             batch.slope};
        const auto [entry, is_new] = lookup.try_emplace(key,
                                                       static_cast<unsigned>(materials.size()));
        if (is_new) {
            const auto source = batch.material < pack.scene.materials.size() ?
                pack.scene.materials[batch.material] : assets::Material{};
            const Atlas* atlas = batch.atlas >= 0 &&
                static_cast<std::size_t>(batch.atlas) < atlases.size() &&
                !atlases[batch.atlas].fallback_reason ? &atlases[batch.atlas] : nullptr;
            std::array<ID3D11ShaderResourceView*, 3> baked{};
            if (atlas) {
                const auto& views = baked_textures.at(batch.atlas);
                baked = {views[0].Get(), views[1].Get(),
                         views[2] ? views[2].Get() : ao_white.Get()};
            } else {
                baked[2] = ao_white.Get();
            }
            auto variant = material(source, atlas, baked, bool(layers[0].legacy),
                                    batch.foliage, id != "rook" ? std::optional{true} : std::nullopt);
            variant.bias = batch.depth;
            variant.raster = batch.slope * depth_state_count + batch.depth;
            materials.push_back(std::move(variant));

        }
        draw_materials.push_back(entry->second);
        const auto visual = visual_lookup.find(key);
        visual_materials.push_back(visual != visual_lookup.end() ? visual->second : entry->second);
    }
    // The baked PVS comes from 384 px ID renders where only opaque batches occlude. It misses
    // depth-biased variants, cutouts, non-opaque surfaces and small props that never fill a
    // pixel from the sample points (checked with --verify-pvs and the 960x540 pixel test).
    for (unsigned i = 0; i < batches.size(); ++i) {
        const auto& state = materials[draw_materials[i]];
        const auto& box = batches[i].box;
        const float radius = XMVectorGetX(XMVector3Length(XMLoadFloat3(&box.Extents)));
        // An overlap can lower a decal's bias, and the bake still tied it with its wall.
        const auto source = batches[i].material;
        const bool layered = state.bias >= depth_sub_count || (source < pack.scene.materials.size() &&
            depth_layer(pack.scene.materials[source].name, pack.scene.materials[source].alpha_mode) > 0);
        // The baked visibility never saw the vista water.
        if (state.blend || state.mask || layered || radius < pvs_min_radius || state.water >= 4) {
            batches[i].pvs_bits.clear();
        }
    }
    ib = make_buffer(dev, D3D11_BIND_INDEX_BUFFER, geometry.indices.size() * sizeof(unsigned),
                     geometry.indices.data());
    if (id == "range") {
        range_scoreboard = map_detail::RangeScoreboard::try_create(
            dev, pack, path,
            [](const char* entry, const char* profile) { return compile(entry, profile); },
            [dev, &decoder](const assets::Texture& texture, bool srgb) {
                return upload(dev, texture, srgb, &decoder);
            });
    }
}


StaticMap::Impl::~Impl()
{
    if (spatial_occluders_future.valid()) {
        spatial_occluders_future.wait();
    }
}

MapNativeStatus StaticMap::native_status() const
{
    MapNativeStatus status;
    return status;
}


#include <engine/render/src/map_probe.inc>

#include <engine/render/src/map_material.inc>

void StaticMap::Impl::create_pipeline()
{
    const auto create_vs = [&](const char* entry, auto& out) {
        auto bytecode = compile(entry, "vs_5_0");
        require(device->CreateVertexShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
                                          nullptr, &out), "CreateVertexShader");
        return bytecode;
    };
    const auto create_ps = [&](const char* entry, auto& out) {
        auto bytecode = compile(entry, "ps_5_0");
        require(device->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
                                         nullptr, &out), "CreatePixelShader");
    };
    const auto code = create_vs("map_vs", vs);
    create_vs("screen_vs", screen_vs);
    {
        const auto depth_code = create_vs("depth_vs", depth_vs);
        const D3D11_INPUT_ELEMENT_DESC depth_elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0},
        };
        require(device->CreateInputLayout(depth_elements, ARRAYSIZE(depth_elements),
                                          depth_code->GetBufferPointer(),
                                          depth_code->GetBufferSize(), &depth_layout),
                "CreateInputLayout depth");
    }
    create_ps("map_ps", ps);
    create_ps("cutout_ps", cutout_ps);
    create_ps("coverage_ps", coverage_ps);
    create_ps("cutout_coverage_ps", cutout_coverage_ps);
    create_ps("copy_ps", copy_ps);
    create_ps("sky_ps", sky_ps);
    create_ps("decode_ps", decode_ps);
    create_ps("shadow_ps", shadow_ps);
    using V = assets::Vertex;
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(V, position)},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(V, normal)},
        {"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(V, tangent)},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(V, uv0)},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(V, uv1)},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(V, color)},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Geometry::Vertex, light_uv)},
    };
    require(device->CreateInputLayout(elements, ARRAYSIZE(elements), code->GetBufferPointer(),
                                      code->GetBufferSize(), &layout), "CreateInputLayout");
    for (unsigned i = 0; i < raster.size(); ++i) {
        for (unsigned side = 0; side < 2; ++side) {
            D3D11_RASTERIZER_DESC desc{};
            desc.FillMode = D3D11_FILL_SOLID;
            desc.CullMode = side ? D3D11_CULL_NONE : D3D11_CULL_BACK;
            desc.FrontCounterClockwise = true;
            desc.DepthClipEnable = true;
            desc.MultisampleEnable = true;
            // See map_depth_layer.hpp: the state index is layer * depth_sub_count + sub step.
            const int state = static_cast<int>(i % depth_state_count);
            const int layer = state / static_cast<int>(depth_sub_count);
            const int step = state % static_cast<int>(depth_sub_count);
            desc.DepthBias = -(layer * depth_bias_per_layer + step * depth_bias_per_sub);
            desc.SlopeScaledDepthBias = -depth_slope_per_layer *
                static_cast<float>(i / depth_state_count);
            desc.DepthBiasClamp = depth_bias_clamp;
            require(device->CreateRasterizerState(&desc, &raster[i][side]),
                    "CreateRasterizerState");
        }
    }
    for (unsigned i = 0; i < blend.size() + source_blend.size(); ++i) {
        D3D11_BLEND_DESC desc{};
        auto& rt = desc.RenderTarget[0];
        rt.BlendEnable = i != 0;
        rt.SrcBlend = i == 2 ? D3D11_BLEND_DEST_COLOR
            : i >= 3 ? D3D11_BLEND_ONE : D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = i == 2 ? D3D11_BLEND_ZERO
            : i == 4 ? D3D11_BLEND_ONE : D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = i == 4 ? D3D11_BLEND_ZERO : D3D11_BLEND_ONE;
        rt.DestBlendAlpha = i == 4 ? D3D11_BLEND_ONE : D3D11_BLEND_INV_SRC_ALPHA;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        require(device->CreateBlendState(&desc, i < blend.size() ? &blend[i] : &source_blend[i - blend.size()]), "CreateBlendState");
    }
    for (unsigned i = 0; i < depth.size(); ++i) {
        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = i != 2;
        ds.DepthWriteMask = i == 0 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        require(device->CreateDepthStencilState(&ds, &depth[i]), "CreateDepthStencilState");
    }
    assets::TextureSlot slot;
    slot.wrap_s = slot.wrap_t = 33071;
    linear_clamp = sampler(device.Get(), samplers, slot);
    lightmap_sampler = linear_clamp;
    slot.wrap_s = 10497;
    linear_wrap = sampler(device.Get(), samplers, slot);
    slot.wrap_t = 10497;
    layer_wrap = sampler(device.Get(), samplers, slot);
}


void StaticMap::Impl::bind_depth_stream(ID3D11DeviceContext* context) const
{
    context->IASetInputLayout(depth_layout.Get());
    ID3D11Buffer* vertices = depth_vb.Get();
    constexpr UINT stride = sizeof(std::array<float, 3>);
    constexpr UINT offset = 0;
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    // The depth passes share the map index buffer and must bind it here. The shadow pass used to
    // be the only caller and bound it itself, so a reused cascade left the previous pass's index
    // buffer bound (a 16 bit one) and the SSAO depth went empty while standing still.
    context->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    context->VSSetShader(depth_vs.Get(), nullptr, 0);
}

void StaticMap::Impl::bind_full_stream(ID3D11DeviceContext* context) const
{
    context->IASetInputLayout(layout.Get());
    ID3D11Buffer* vertices = vb.Get();
    constexpr UINT stride = sizeof(Geometry::Vertex);
    constexpr UINT offset = 0;
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->VSSetShader(vs.Get(), nullptr, 0);
}


#include <engine/render/src/map_vfx_draw.inc>

void StaticMap::Impl::fullscreen(ID3D11DeviceContext* context, ID3D11PixelShader* pixel_shader,
                                 ID3D11ShaderResourceView* image) const
{
    context->IASetInputLayout(nullptr);
    context->VSSetShader(screen_vs.Get(), nullptr, 0);
    context->PSSetShader(pixel_shader, nullptr, 0);
    context->OMSetDepthStencilState(depth[2].Get(), 0);
    context->OMSetBlendState(blend[0].Get(), nullptr, UINT_MAX);
    context->RSSetState(raster[0][1].Get());
    context->PSSetShaderResources(9, 1, &image);
    context->Draw(3, 0);
    image = nullptr;
    context->PSSetShaderResources(9, 1, &image);
}

StaticMap::StaticMap(ID3D11Device* device, const std::filesystem::path& pack,
                     const MapSky& sky)
    : impl_(std::make_unique<Impl>(device, pack, sky))
{
}

StaticMap::StaticMap(ID3D11Device* device, const std::filesystem::path& pack,
                     const std::filesystem::path& sky)
    : StaticMap(device, pack, MapSky{sky})
{
}

StaticMap::~StaticMap() = default;

void StaticMap::set_doors(std::span<const MapDoorTransform> doors)
{
    auto& poses = impl_->door_poses;
    poses.clear();
    for (const auto& door : doors) {
        poses.insert_or_assign(door.id, door);
    }
}

void StaticMap::set_render_jobs(render_mt::RenderJobPool* pool)
{
    impl_->jobs = pool;
}

void StaticMap::set_range_scoreboard(int score, int remaining)
{
    if (impl_->range_scoreboard) {
        impl_->range_scoreboard->set_counts(score, remaining);
    }
}

ID3D11Texture2D* StaticMap::world_depth() const
{
    return impl_->target.depth.Get();
}

const assets::MapMinimap& StaticMap::minimap() const { return impl_->minimap; }

bool StaticMap::has_lightmaps() const { return !impl_->baked_textures.empty(); }

unsigned StaticMap::pvs_batch_names() const { return impl_->pvs_names; }

unsigned StaticMap::pvs_unmatched_names() const { return impl_->pvs_missing; }

std::pair<std::vector<std::string>, std::vector<std::string>> StaticMap::pvs_name_dump() const
{
    return impl_->pvs_dump;
}

namespace {
// Squared distance from the eye to a batch box, zero inside it. The map draw keeps a batch
// within two PVS cells of the eye: the baked mask is per x,z column, so it can describe the
// floor below the eye instead of what stands at it.
float box_gap_squared(const BoundingBox& box, FXMVECTOR eye)
{
    const auto gap = XMVectorMax(
        XMVectorAbs(XMLoadFloat3(&box.Center) - eye) - XMLoadFloat3(&box.Extents),
        XMVectorZero());
    return XMVectorGetX(XMVector3LengthSq(gap));
}
}

std::vector<unsigned> StaticMap::pvs_hidden_batches(const std::array<float, 3>& eye) const
{
    std::vector<unsigned> result;
    const auto mask = impl_->pvs->mask(eye);
    const auto point = XMVectorSet(eye[0], eye[1], eye[2], 0);
    const float near_radius = impl_->pvs->cell() * 2;
    for (unsigned i = 0; i < impl_->batches.size(); ++i) {
        if (Pvs::visible(mask, impl_->batches[i].pvs_bits)) {
            continue;
        }
        if (box_gap_squared(impl_->batches[i].box, point) <= near_radius * near_radius) {
            continue;
        }
        result.push_back(i);
    }
    return result;
}

std::string StaticMap::batch_label(unsigned batch) const { return impl_->batches.at(batch).label; }

std::array<float, 6> StaticMap::batch_bounds(unsigned batch) const
{
    const auto& box = impl_->batches.at(batch).box;
    return {box.Center.x, box.Center.y, box.Center.z,
            box.Extents.x, box.Extents.y, box.Extents.z};
}

AttributionResult StaticMap::Impl::attribute_opaque_depth(ID3D11DeviceContext* context,
                                                           unsigned width, unsigned height,
                                                           unsigned sample_count)
{
    // Offline only (AIMVAL_DEPTH_ATTRIBUTION with AIMVAL_BATCH_DUMP). It re-renders the frame's
    // submitted opaque batches twice per batch at a reduced resolution, so it must never run in a
    // normal frame. The sample counts answer the question the triangle audit cannot: a batch with
    // no covered sample is zero coverage (offscreen or culled), while a batch that covers samples
    // without the depth test but none against it is hidden by other opaque geometry.
    AttributionResult result;
    result.per_batch.resize(batches.size());
    const auto started = std::chrono::steady_clock::now();
    const unsigned aw = width <= 128 ? width : std::clamp(width / 4, 128u, 640u);
    const unsigned ah = std::max(1u, static_cast<unsigned>(
        std::lround(static_cast<double>(aw) * height / std::max(1u, width))));
    result.width = aw;
    result.height = ah;
    result.samples = sample_count;
    if (!attribution) {
        attribution.emplace();
    }
    attribution->reset(device.Get(), aw, ah, sample_count);
    auto& target = *attribution;
    ID3D11RenderTargetView* rtv = target.rtv.Get();
    ID3D11DepthStencilView* dsv = target.dsv.Get();

    context->IASetInputLayout(layout.Get());
    ID3D11Buffer* vertices = vb.Get();
    constexpr UINT stride = sizeof(Geometry::Vertex);
    constexpr UINT offset = 0;
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs.Get(), nullptr, 0);
    ID3D11Buffer* frame_buffer = frame.Get();
    context->VSSetConstantBuffers(0, 1, &frame_buffer);
    context->PSSetConstantBuffers(0, 1, &frame_buffer);

    const auto bind_material = [&](unsigned index, ID3D11PixelShader* solid_shader) {
        const auto& state = materials[material_index(index)];
        ID3D11Buffer* value = state.constants.Get();
        context->PSSetConstantBuffers(1, 1, &value);
        const auto& views = valorant_lighting ? state.valorant_views : state.views;
        const auto& filters = valorant_lighting ? state.valorant_samplers : state.samplers;
        context->PSSetShaderResources(0, static_cast<UINT>(views.size()), views.data());
        context->PSSetSamplers(0, static_cast<UINT>(filters.size()), filters.data());
        context->RSSetState(raster[state.raster][state.two_sided].Get());
        // Cutouts keep their real alpha clip in both passes. Solid batches use the constant
        // coverage shader, or no shader at all for the depth-only reference.
        context->PSSetShader(state.mask ? cutout_coverage_ps.Get() : solid_shader, nullptr, 0);
        context->OMSetBlendState(blend[0].Get(), nullptr, UINT_MAX);
    };

    // Reference depth: the same submitted opaque batches, in the same order as the lit pass, with
    // the frame's depth state. Cutouts clip through the coverage shader's real alpha test.
    context->OMSetRenderTargets(0, nullptr, dsv);
    context->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1, 0);
    viewport(context, aw, ah);
    context->OMSetDepthStencilState(depth[0].Get(), 0);
    for (const auto index : visible_opaque) {
        bind_material(index, nullptr);
        context->DrawIndexed(batches[index].count, batches[index].start, 0);
    }

    const float clear[4]{0, 0, 0, 0};
    for (const auto index : visible_opaque) {
        // Covered samples with the depth test off: what the batch would rasterize if nothing
        // stood in front of it.
        context->OMSetRenderTargets(1, &rtv, nullptr);
        context->ClearRenderTargetView(rtv, clear);
        viewport(context, aw, ah);
        context->OMSetDepthStencilState(depth[2].Get(), 0);
        bind_material(index, coverage_ps.Get());
        context->DrawIndexed(batches[index].count, batches[index].start, 0);
        const unsigned covered = target.read(context);

        // Samples that survive the frame's final opaque depth, less-equal and depth write off
        // so the batch's own nearest surface still passes.
        context->OMSetRenderTargets(1, &rtv, dsv);
        context->ClearRenderTargetView(rtv, clear);
        context->OMSetDepthStencilState(depth[1].Get(), 0);
        bind_material(index, coverage_ps.Get());
        context->DrawIndexed(batches[index].count, batches[index].start, 0);
        const unsigned visible = target.read(context);

        result.per_batch[index] = {covered, visible};
    }

    result.cpu_ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - started).count();
    return result;
}

MapDrawStats StaticMap::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* output,
                            unsigned width, unsigned height, const MapCamera& camera,
                            const MapEnvironment& requested_environment, const MapVideo& requested_video, bool use_pvs,
                            int extra_batch, const MapOpaquePass& opaque,
                            const agents::GroundShadows* agent_shadows,
                            MapGpuProfiler* profiler)
{
    const auto& environment = requested_environment;
    auto video = requested_video;
    video.shadows = false;
    video.valorant_lighting = false;
    video.map_vfx = false;
    auto& m = *impl_;
    MapDrawStats stats;
    const bool owns_profile = profiler && profiler->begin_frame(context);
    if (m.visual_enabled != video.map_vfx) {
        m.visual_enabled = video.map_vfx;
        m.shadow_ready = false;
        m.reset_cascades();
    }
    if (m.anisotropy != video.anisotropy) {
        m.reset_cascades();
        for (auto& [key, state] : m.samplers) {
            auto* previous = state.Get();
            set_texture_filter(m.device.Get(), state, video.anisotropy);
            for (auto& material : m.materials) {
                for (auto& entry : material.samplers) if (entry == previous) entry = state.Get();
            }
            if (m.linear_clamp == previous) m.linear_clamp = state.Get();
            if (m.linear_wrap == previous) m.linear_wrap = state.Get();
            if (m.layer_wrap == previous) m.layer_wrap = state.Get();
        }
        m.anisotropy = video.anisotropy;
    }
    if (video.valorant_lighting && !m.valorant_layer_wrap) {
        const auto enhanced = [&](ID3D11SamplerState* legacy) {
            D3D11_SAMPLER_DESC desc{};
            legacy->GetDesc(&desc);
            auto& state = m.valorant_samplers[{desc.AddressU, desc.AddressV}];
            if (!state) {
                desc.Filter = D3D11_FILTER_ANISOTROPIC;
                desc.MaxAnisotropy = D3D11_REQ_MAXANISOTROPY;
                desc.MipLODBias = 0.0f;
                desc.MaxLOD = D3D11_FLOAT32_MAX;
                require(m.device->CreateSamplerState(&desc, &state), "Create map detail sampler");
            }
            return state.Get();
        };
        for (auto& material : m.materials) {
            std::ranges::transform(material.samplers, material.valorant_samplers.begin(), enhanced);
        }
        m.valorant_layer_wrap = enhanced(m.layer_wrap);
    }
    m.valorant_lighting = video.valorant_lighting;
    const auto w = std::max(1u, static_cast<unsigned>(std::lround(width * video.scale)));
    const auto h = std::max(1u, static_cast<unsigned>(std::lround(height * video.scale)));
    const unsigned output_samples = target_samples(output);
    const bool intermediate = w != width || h != height || (video.samples > 1 && output_samples == 1)
        ;
    const bool draw_effects = (video.map_vfx && video.map_vfx_density > 0 && !m.vfx->emitters.empty()) ||
        std::ranges::any_of(m.vfx->emitters, [](const auto& e) { return e.data.essential; });
    const auto map_samples = intermediate ? video.samples : output_samples;
    bool sampled_depth = draw_effects;
    m.target.reset(m.device.Get(), w, h, map_samples, intermediate, sampled_depth);
    ID3D11RenderTargetView* render_target = m.target.rtv ? m.target.rtv.Get() : output;
    const Float4 clear = extend(environment.sky, 1);

    const auto direction = map_forward(camera.yaw, camera.pitch);
    const auto forward = XMVectorSet(direction[0], direction[1], direction[2], 0);
    const auto eye = XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1);
    const auto up = XMVectorSet(0, 1, 0, 0);
    const auto view = camera_view_matrix(camera);
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const auto projection = XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2, aspect,
                                                     map_camera_near, map_camera_far);
    BoundingFrustum local_frustum;
    BoundingFrustum frustum;
    BoundingFrustum::CreateFromMatrix(local_frustum, projection, true);
    local_frustum.Transform(frustum, XMMatrixInverse(nullptr, view));

    FrameConstants constants{};
    XMStoreFloat4x4(&constants.view_projection, view * projection);
    constants.eye = extend(camera.eye);
    constants.sun_direction = extend(m.lighting.sun.direction, m.lighting.sun_static ? 1.0f : 0.0f);
    constants.sun_color = scaled(m.lighting.sun.color, m.lighting.sun.intensity * environment.key);
    constants.sky_light = scaled(m.lighting.sky.color, m.lighting.sky.intensity *
                                 environment.ambient);

    const auto right = XMVector3Normalize(XMVector3Cross(forward, up));
    const auto camera_up = XMVector3Cross(right, forward);
    XMFLOAT4 v;
    // The last components turn a clip space w into a depth, see clip_position in the shader.
    XMStoreFloat4(&v, right * (tan_y * aspect));
    constants.camera_right = {v.x, v.y, v.z, -XMVectorGetZ(projection.r[2])};
    XMStoreFloat4(&v, camera_up * tan_y);
    constants.camera_up = {v.x, v.y, v.z, XMVectorGetZ(projection.r[3])};
    constants.camera_forward = extend(direction);
#include <engine/render/src/map_shadow_draw.inc>

    constants.lighting_params[0] = m.valorant_lighting ? 1.0f : 0.0f;
    // openVaim 1.5.0 map-style-v1 (app/site/local/map-style.mjs:11): flat
    // samples only the 1x1 mip; alpha-tested and blended surfaces keep detail.
    constants.lighting_params[2] = video.flat_textures ? 1.0f : 0.0f;

    // At this point map light selection and all private/mod lamp additions are complete.
    // This is the exact eye.w consumed by both standard local-light loops.
    context->UpdateSubresource(m.frame.Get(), 0, nullptr, &constants, 0, 0);

    ID3D11Buffer* frame = m.frame.Get();
    context->VSSetConstantBuffers(0, 1, &frame);
    context->PSSetConstantBuffers(0, 1, &frame);
    ID3D11Buffer* door_buffer = m.door_constants.Get();
    context->VSSetConstantBuffers(4, 1, &door_buffer);
    context->PSSetConstantBuffers(4, 1, &door_buffer);
    ID3D11Buffer* sun_shadow = m.shadow_constants.Get();
    context->PSSetConstantBuffers(3, 1, &sun_shadow);
    // Stays bound for the agents, weapon and muzzle drawn after the map.
    if (video.film_curve && !m.color_settings) {
        const float values[4]{1, 0, 0, 0};
        const CD3D11_BUFFER_DESC desc(sizeof values, D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_IMMUTABLE);
        const D3D11_SUBRESOURCE_DATA data{values, 0, 0};
        require(m.device->CreateBuffer(&desc, &data, &m.color_settings), "Create color settings");
    }
    ID3D11Buffer* color = video.film_curve ? m.color_settings.Get() : nullptr;
    context->PSSetConstantBuffers(13, 1, &color);
    ID3D11SamplerState* samplers[]{
        m.valorant_lighting ? m.lightmap_sampler.Get() : m.linear_clamp,
        m.linear_wrap, m.shadow_sampler.Get(),
        m.valorant_lighting ? m.valorant_layer_wrap : m.layer_wrap,
    };
    context->PSSetSamplers(5, static_cast<UINT>(std::size(samplers)), samplers);
    context->PSSetShaderResources(10, 2, shadow_views);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto bind_geometry = [&] {
        context->IASetInputLayout(m.layout.Get());
        ID3D11Buffer* vertices = m.vb.Get();
        constexpr UINT stride = sizeof(Geometry::Vertex);
        constexpr UINT offset = 0;
        context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
        context->IASetIndexBuffer(m.ib.Get(), DXGI_FORMAT_R32_UINT, 0);
        context->VSSetShader(m.vs.Get(), nullptr, 0);
    };
    const DoorConstants identity_door;
    context->UpdateSubresource(m.door_constants.Get(), 0, nullptr, &identity_door, 0, 0);
    std::string active_door;
    bool active_unbaked = false;
    const auto apply_door = [&](unsigned index) {
        const auto& batch = m.batches[index];
        const Float3 unbaked = index < m.unbaked_irradiance.size() ? m.unbaked_irradiance[index] : Float3{};
        const bool has_unbaked = batch.door.empty() && (unbaked[0] > 0 || unbaked[1] > 0 || unbaked[2] > 0);
        if (batch.door == active_door && !has_unbaked && !active_unbaked) {
            if (batch.door.empty()) return;
            const auto same = m.door_poses.find(batch.door);
            if (same == m.door_poses.end() || same->second.rotate) return;
        }
        const bool was_door = !active_door.empty() || active_unbaked;
        active_door = batch.door;
        active_unbaked = has_unbaked;
        DoorConstants data;
        if (!batch.door.empty()) {
            if (const auto sample = m.door_irradiance.find(batch.door); sample != m.door_irradiance.end()) {
                const auto& irradiance = sample->second;
                data.params = {0, irradiance[0], irradiance[1], irradiance[2]};
            }
            const auto it = m.door_poses.find(batch.door);
            if (it != m.door_poses.end()) {
                const auto& pose = it->second;
                data.glow = extend(pose.glow);
                if (pose.bend_radius > 0) {
                    data.bend_center = {pose.center[0], pose.center[1], pose.center[2], pose.bend_radius};
                    data.bend_displacement = extend(pose.bend_displacement);
                } else {
                    XMStoreFloat4x4(&data.world, door_world(pose, batch.box));
                    data.params[0] = 1;
                }
            }
        } else if (has_unbaked) {
            // Same shader input as an unbaked door panel: probe ambient replaces the sky term.
            data.params = {0, unbaked[0], unbaked[1], unbaked[2]};
        } else if (!was_door) {
            return;
        }
        context->UpdateSubresource(m.door_constants.Get(), 0, nullptr, &data, 0, 0);
    };

    m.transparent.clear();
    m.visible_opaque.clear();
    // Capture aid (AIMVAL_BATCH_DUMP): the last frame's drawn opaque batches with labels,
    // bounds centres and triangle counts. The environment variable supplies the output path.
    const char* batch_dump = std::getenv("AIMVAL_BATCH_DUMP");
    std::vector<unsigned> recorded;
    std::vector<bool> recorded_seen = batch_dump && *batch_dump
        ? std::vector<bool>(m.batches.size(), false)
        : std::vector<bool>{};
    const auto pvs_mask = use_pvs ? m.pvs->mask(camera.eye) : std::span<const unsigned char>{};
    std::span<const std::uint8_t> pvs_visible_batches;
    // The bake stores one mask per x,z column and repeats it on every y layer, and only the
    // reachable floor of a column was sampled, so the mask cannot describe a surface the eye
    // stands on or looks across at its own height (an A site scaffold deck, a canopy, a
    // hologram shell). Draw anything within two cells of the eye.
    const float near_radius = m.pvs ? m.pvs->cell() * 2 : 0.f;
    const auto near_eye = [&](const BoundingBox& box) {
        return box_gap_squared(box, eye) <= near_radius * near_radius;
    };
    ID3D11PixelShader* bound_shader = nullptr;
    unsigned bound_blend = UINT_MAX;
    // Only the static lit loop caches these bindings. Native and mover draws can rebind them.
    static const bool cache_static_lit_bindings = render_ab::enabled("cache_static_lit_bindings", true);
    bool static_lit_bindings = false;
    std::optional<std::array<ID3D11ShaderResourceView*, 9>> bound_lit_views;
    std::optional<std::array<ID3D11SamplerState*, 5>> bound_lit_filters;
    std::optional<ID3D11RasterizerState*> bound_lit_raster;
    const auto bind_details = [&](const auto& state, ID3D11ShaderResourceView* ao_view) {
        context->PSSetShaderResources(17, 1, &ao_view);
        context->PSSetShaderResources(18, 1, &state.overlay_view);
        context->PSSetShaderResources(19, 1, &state.layer_mra_view);
    };
    // Material changes often keep the same pipeline. The first shader may itself be null.
    const auto bind_pixel_pipeline = [&](const auto& state, ID3D11PixelShader* shader) {
        if (bound_blend == UINT_MAX || bound_shader != shader) {
            context->PSSetShader(shader, nullptr, 0);
            bound_shader = shader;
        }
        if (bound_blend != state.blend) {
            context->OMSetBlendState((state.blend < m.blend.size() ? m.blend[state.blend]
                : m.source_blend[state.blend - m.blend.size()]).Get(), nullptr, UINT_MAX);
            if (bound_blend == UINT_MAX || (bound_blend != 0) != (state.blend != 0)) {
                context->OMSetDepthStencilState(m.depth[state.blend != 0].Get(), 0);
            }
            bound_blend = state.blend;
        }
    };
    const auto bind_vertex_pipeline = [&](const auto& state) {
        const bool moves_vertices = state.water == 3 || state.water == 6;
        if (moves_vertices) {
            context->VSSetShader(m.water_vs.Get(), nullptr, 0);
            context->VSSetConstantBuffers(1, 1, state.constants.GetAddressOf());
            context->VSSetShaderResources(3, 1, &state.views[3]);
            context->VSSetSamplers(6, 1, &m.linear_wrap);
        }
        return moves_vertices;
    };
    unsigned previous = UINT_MAX;
    const auto draw_batch_range = [&](unsigned i, bool depth_only, unsigned start, unsigned count) {
        const auto material = m.material_index(i);
        const auto& state = m.materials[material];
        if (material != previous) {
            previous = material;
            ID3D11Buffer* value = state.constants.Get();
            context->PSSetConstantBuffers(1, 1, &value);
            const auto& views = m.valorant_lighting ? state.valorant_views : state.views;
            const auto& filters = m.valorant_lighting ? state.valorant_samplers : state.samplers;
            if (!static_lit_bindings || bound_lit_views != views) {
                context->PSSetShaderResources(0, static_cast<UINT>(views.size()), views.data());
                if (static_lit_bindings) bound_lit_views = views;
            }
            ID3D11ShaderResourceView* ao_view = state.ao ? state.ao : m.ao_white.Get();
            bind_details(state, ao_view);
            if (!static_lit_bindings || bound_lit_filters != filters) {
                context->PSSetSamplers(0, static_cast<UINT>(filters.size()), filters.data());
                if (static_lit_bindings) bound_lit_filters = filters;
            }
            auto* raster = m.raster[state.raster][state.two_sided].Get();
            if (!static_lit_bindings || bound_lit_raster != raster) {
                context->RSSetState(raster);
                if (static_lit_bindings) bound_lit_raster = raster;
            }
            auto* shader = depth_only ? (state.mask ? m.shadow_ps.Get() : nullptr)
                                      : (state.mask ? m.cutout_ps.Get() : m.ps.Get());
            if (state.water && !depth_only) shader = m.water_ps.Get();
            bind_pixel_pipeline(state, shader);
        }
        apply_door(i);
        const bool moves_vertices = bind_vertex_pipeline(state);
        context->DrawIndexed(count, start, 0);
        if (moves_vertices) context->VSSetShader(m.vs.Get(), nullptr, 0);
    };
    const auto record_batch = [&](unsigned i) {
        const auto& batch = m.batches[i];
        ++stats.drawn;
        stats.triangles += batch.count / 3;
        if (!recorded_seen.empty() && !recorded_seen[i]) {
            recorded_seen[i] = true;
            recorded.push_back(i);
        }
    };
    const auto draw_batch = [&](unsigned i, bool depth_only) {
        const auto& batch = m.batches[i];
        draw_batch_range(i, depth_only, batch.start, batch.count);
        if (!depth_only) record_batch(i);
    };
    static const bool depth_stream = render_ab::enabled("depth_stream", true);
    static const bool depth_lean = depth_stream || render_ab::enabled("depth_lean", false);
    // Solid depth draws need no material textures or samplers, only the raster state.
    const auto native_skips_depth = [&](unsigned index, bool two_sided) {
        (void)index;
        (void)two_sided;
        return false;
    };
    const auto draw_solid_depth = [&] {
        context->PSSetShader(nullptr, nullptr, 0);
        context->OMSetBlendState(m.blend[0].Get(), nullptr, UINT_MAX);
        context->OMSetDepthStencilState(m.depth[0].Get(), 0);
        ID3D11RasterizerState* active = nullptr;
        static const bool coalesce_depth = render_ab::enabled("coalesce_depth_runs", true);
        map_detail::SolidDepthRun<ID3D11RasterizerState*> run;
        const auto draw = [&](unsigned start, unsigned count, unsigned index,
                              ID3D11RasterizerState* raster) {
            if (raster != active) {
                context->RSSetState(raster);
                active = raster;
            }
            apply_door(index);
            context->DrawIndexed(count, start, 0);
        };
        for (const auto index : m.visible_opaque) {
            const auto& state = m.materials[m.material_index(index)];
            // A displaced surface would not match the undisplaced depth stream.
            if (state.mask || state.water == 3 || native_skips_depth(index, state.two_sided)) {
                run.flush(draw);
                continue;
            }
            const auto& batch = m.batches[index];
            auto* raster = m.raster[state.raster][state.two_sided].Get();
            const Float3 unbaked = index < m.unbaked_irradiance.size()
                ? m.unbaked_irradiance[index] : Float3{};
            // Doors and unbaked probes can require per-batch constants. Even
            // matching names do not guarantee equal transforms for sliding doors.
            if (coalesce_depth && batch.door.empty() &&
                !(unbaked[0] > 0 || unbaked[1] > 0 || unbaked[2] > 0) &&
                batch.count % 3 == 0) {
                run.append(batch.start, batch.count, index, raster, draw);
            } else {
                run.flush(draw);
                draw(batch.start, batch.count, index, raster);
            }
        }
        run.flush(draw);
        if (!active_door.empty() || active_unbaked) {
            active_door.clear();
            active_unbaked = false;
            DoorConstants identity;
            context->UpdateSubresource(m.door_constants.Get(), 0, nullptr, &identity, 0, 0);
        }
    };
    // openVaim tiny-cull-v1: main camera only, so shadow casters keep every batch.
    static const bool tiny_switch = render_ab::enabled("tiny_cull", true);
    const bool tiny_cull = tiny_switch && use_pvs && video.map_culling;
    m.tiny_hidden.resize(m.batches.size());
    const float tiny_scale = static_cast<float>(h) * XMVectorGetY(projection.r[1]);
    XMFLOAT3 eye3;
    XMStoreFloat3(&eye3, eye);
    bool classified = false;
    if (m.jobs) {
        static const bool camera_visibility_compact = render_ab::enabled("camera_visibility_compact", true);
        if (m.frozen_batches.size() != m.batches.size()) {
            m.frozen_batches.clear();
            m.frozen_batches.reserve(m.batches.size());
            for (unsigned i = 0; i < m.batches.size(); ++i) {
                m.frozen_batches.push_back(freeze_visibility_batch(m.batches[i],
                    m.materials[m.draw_materials[i]], m.materials[m.visual_materials[i]]));
            }
            m.visibility.reserve(m.batches.size(), camera_visibility_compact);
        }
        VisibilityCamera vis_camera{frustum, eye3, {direction[0], direction[1], direction[2]}};
        static const bool fast_visibility_planes = render_ab::enabled("fast_visibility_planes", true);
        if (fast_visibility_planes) vis_camera.prepare_frustum();
        render_mt::VisibilityInput<std::uint64_t, BoundingBox, VisibilityCamera> input{
            ++m.visibility_frame, m.frozen_batches, pvs_mask, vis_camera, near_radius, extra_batch,
            m.visual_enabled, false, nullptr, {},
            tiny_cull ? std::span<std::uint8_t>(m.tiny_hidden) : std::span<std::uint8_t>{},
            tiny_scale, pvs_visible_batches, camera_visibility_compact};
        const auto& result = m.visibility.parallel(*m.jobs, input, NativeVisibilityOps{});
        if (result.complete && result.key == m.visibility_frame &&
            (!camera_visibility_compact ||
             m.visibility.take_camera(m.visibility_frame, m.visible_opaque, m.transparent))) {
            if (!camera_visibility_compact) {
                m.visible_opaque.assign(result.opaque.begin(), result.opaque.end());
                m.transparent.assign(result.transparent.begin(), result.transparent.end());
            }
            stats.pvs_hidden = static_cast<unsigned>(result.counts.pvs_hidden);
            stats.frustum_hidden = static_cast<unsigned>(result.counts.frustum_hidden);
            stats.tiny_hidden = static_cast<unsigned>(result.counts.tiny_hidden);
            stats.near_eye = static_cast<unsigned>(result.counts.near_eye);
            if (camera_visibility_compact) {
                stats.visibility_camera_entries_moved = static_cast<unsigned>(
                    m.visible_opaque.size() + m.transparent.size());
                stats.visibility_depth_entries_skipped = static_cast<unsigned>(m.visible_opaque.size());
            }
            stats.visibility_prepare_ns = result.elapsed_ns;
            classified = true;
        }
    }
    XMVECTOR frustum_planes[6]{};
    if (!classified) {
        frustum.GetPlanes(&frustum_planes[0], &frustum_planes[1], &frustum_planes[2],
                          &frustum_planes[3], &frustum_planes[4], &frustum_planes[5]);
    }
    const auto frustum_hits = [&](const BoundingBox& box) noexcept {
        const auto containment = box.ContainedBy(
            frustum_planes[0], frustum_planes[1], frustum_planes[2],
            frustum_planes[3], frustum_planes[4], frustum_planes[5]);
        if (containment == DISJOINT) return false;
        if (containment == CONTAINS) return true;
        return frustum.Intersects(box);
    };
    const auto mask = pvs_visible_batches.empty() ? pvs_mask : std::span<const unsigned char>{};
    for (unsigned i = 0; !classified && i < m.batches.size(); ++i) {
        const auto& batch = m.batches[i];
        const bool forced = static_cast<int>(i) == extra_batch;
        const bool visible = Pvs::visible(mask, batch.pvs_bits) || forced;
        const auto& box = batch.box;
        constexpr bool moved = false;
        const bool pvs_visible = pvs_visible_batches.empty() ? visible : pvs_visible_batches[i] || forced;
        if (!pvs_visible && !moved && !near_eye(box)) {
            ++stats.pvs_hidden;
        } else if (!frustum_hits(box)) {
            ++stats.frustum_hidden;
        } else if (tiny_cull && !forced && render_mt::update_tiny_hidden(
                       m.tiny_hidden[i], tiny_screen_pixels(box, eye3, tiny_scale))) {
            ++stats.tiny_hidden;
        } else if (m.materials[m.material_index(i)].blend) {
            const auto distance = XMVector3Dot(XMLoadFloat3(&box.Center) - eye, forward);
            m.transparent.emplace_back(XMVectorGetX(distance), i);
            if (!pvs_visible && !moved) {
                ++stats.near_eye;
            }
        } else {
            m.visible_opaque.push_back(i);
            if (!pvs_visible && !moved) {
                ++stats.near_eye;
            }
        }
    }
    // Kept geometry means a tool is inspecting or moving batches, so every one of them draws.
    static const bool occlusion_switch = render_ab::enabled("occlusion", true);
    if (occlusion_switch && use_pvs && video.map_culling && m.occluders.ready() &&
        !m.audit_geometry) {
        XMFLOAT4X4 axes;
        XMStoreFloat4x4(&axes, view);
        m.occluders.begin({.eye = camera.eye,
                           .right = {axes._11, axes._21, axes._31},
                           .up = {axes._12, axes._22, axes._32},
                           .forward = {-axes._13, -axes._23, -axes._33},
                           .tan_x = tan_y * aspect, .tan_y = tan_y,
                           .near_plane = map_camera_near, .width = w, .height = h,
                           .samples = m.target.samples});
        const auto box_of = [&](unsigned index) {
            return m.batches[index].box;
        };
        m.occluded.resize(m.batches.size());
        for (const auto index : m.visible_opaque) {
            const auto& state = m.materials[m.material_index(index)];
            // What was hidden a moment ago rarely hides anything itself.
            if (!m.occluded[index] && !state.mask && state.water != 3 && !native_skips_depth(index, state.two_sided)) {
                m.occluders.add(index, box_of(index), state.two_sided);
            }
        }
        const auto opaque = m.visible_opaque.size();
        m.occluders.cull(opaque + m.transparent.size(), [&](std::size_t begin, std::size_t end) {
            for (auto i = begin; i < end; ++i) {
                const auto index = i < opaque ? m.visible_opaque[i] : m.transparent[i - opaque].second;
                // The displaced water surface can leave its box.
                const bool moves = m.materials[m.material_index(index)].water == 3;
                m.occluded[index] = 0;
                if (static_cast<int>(index) == extra_batch || moves) continue;
                m.occluded[index] = m.occluders.hidden(box_of(index));
            }
        });
        const auto hidden = [&](unsigned index) { return m.occluded[index] != 0; };
        stats.occluded = static_cast<unsigned>(
            std::erase_if(m.visible_opaque, hidden) +
            std::erase_if(m.transparent, [&](const auto& entry) { return hidden(entry.second); }));
    }
    if (profiler) profiler->begin_pass(context, MapPass::map_draw);
    context->OMSetRenderTargets(1, &render_target, m.target.dsv.Get());
    viewport(context, w, h);
    context->ClearRenderTargetView(render_target, clear.data());
    context->ClearDepthStencilView(m.target.dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    if (profiler) profiler->begin_pass(context, MapPass::map_sky);
    if (video.skybox && (m.sky_texture
        )) {
        auto* sky_view=m.sky_texture.Get();
        m.fullscreen(context, m.sky_ps.Get(), sky_view);
    }
    if (profiler) profiler->end_pass(context);
    bind_geometry();
    // Depth prepass for solid batches, so the lit shader runs about once per pixel. It uses the
    // same vertex shader and raster states, so depth matches the lit pass, and LESS_EQUAL still
    // lets the last coplanar draw win. Cutouts stay out because only the lit pass alpha tests.
    static const bool prepass = render_ab::enabled("prepass", true);
    if (profiler) profiler->begin_pass(context, MapPass::map_prepass);
    context->OMSetRenderTargets(0, nullptr, m.target.dsv.Get());
    if (prepass && depth_lean) {
        if (depth_stream) {
            m.bind_depth_stream(context);
        }
        draw_solid_depth();
        if (depth_stream) {
            bind_geometry();
        }
    } else if (prepass) {
        for (const auto index : m.visible_opaque) {
            const auto& state = m.materials[m.material_index(index)];
            if (!state.mask && state.water != 3 && !native_skips_depth(index, state.two_sided)) {
                draw_batch(index, true);
            }
        }
    }
    if (profiler) profiler->end_pass(context);
    previous = UINT_MAX;
    context->OMSetRenderTargets(1, &render_target, m.target.dsv.Get());
    if (profiler) profiler->begin_pass(context, MapPass::map_lit);
    static_lit_bindings = cache_static_lit_bindings;
    static const bool coalesce_lit_runs = render_ab::enabled("coalesce_lit_runs", true);
    if (coalesce_lit_runs && !m.audit_geometry && recorded_seen.empty()
    ) {
        // Same-material neighbouring solid batches are often split only for
        // spatial/PVS culling. When both survived and their *actual* selected
        // index ranges meet, submit once. Keep all state/triangle order intact.
        map_detail::submit_lit_runs(m.visible_opaque, [&](unsigned index) {
            const auto material = m.material_index(index);
            const auto& state = m.materials[material];
            const auto& batch = m.batches[index];
            const Float3 unbaked = index < m.unbaked_irradiance.size()
                ? m.unbaked_irradiance[index] : Float3{};
            record_batch(index);
            const bool mergeable = !state.blend && !state.mask && !state.water &&
                batch.door.empty() && !(unbaked[0] > 0 || unbaked[1] > 0 || unbaked[2] > 0);
            return map_detail::LitBatch{batch.start, batch.count, material, mergeable};
        }, [&](const map_detail::LitRun& run) {
            draw_batch_range(run.first_batch, false, run.start, run.count);
            ++stats.opaque_draw_calls;
            stats.opaque_draws_saved += run.logical_batches - 1;
        });
    } else {
        for (const auto index : m.visible_opaque) {
            draw_batch(index, false);
            ++stats.opaque_draw_calls;
        }
    }
    static_lit_bindings = false;
    if (profiler) profiler->end_pass(context);
    if (profiler) profiler->begin_pass(context, MapPass::map_blend);
    // Stable transparent order: draw lower depth layers first and the highest biased decal
    // layers last, with far to near distance only breaking ties inside one depth state. Sorting
    // by camera distance alone let overlapping decals change blend order while looking around.
    static const bool cache_transparent_sort_keys = render_ab::enabled("cache_transparent_sort_keys", true);
    const auto draw_transparent = [&](const auto& material_index, const auto& draw) {
        if (cache_transparent_sort_keys) {
            auto& keys = m.transparent_keys;
            keys.clear();
            keys.reserve(m.transparent.size());
            for (const auto& [distance, index] : m.transparent) {
                const auto& state = m.materials[material_index(index)];
                keys.push_back({distance, index, state.bias, state.priority});
            }
            std::sort(keys.begin(), keys.end());
            for (const auto& key : keys) draw(key.index);
            return;
        }
        std::ranges::sort(m.transparent, [&](const auto& a, const auto& b) {
            const auto& first = m.materials[material_index(a.second)];
            const auto& second = m.materials[material_index(b.second)];
            if (first.priority != second.priority) return first.priority < second.priority;
            if (first.bias != second.bias) return first.bias < second.bias;
            if (a.first != b.first) return a.first > b.first;
            return a.second < b.second;
        });
        for (const auto& [distance, index] : m.transparent) draw(index);
    };
    {
        draw_transparent([&](unsigned i) { return m.material_index(i); },
                         [&](unsigned i) { draw_batch(i, false); });
    }
    if (profiler) profiler->end_pass(context);
    if (profiler) profiler->end_pass(context);
    if (profiler) profiler->begin_pass(context, MapPass::map_post);
    if (opaque) {
        if (profiler) profiler->begin_pass(context, MapPass::map_post_opaque);
        opaque(render_target, m.target.dsv.Get(), w, h);
        if (profiler) profiler->end_pass(context);
    }
    if (draw_effects) {
        if (profiler) profiler->begin_pass(context, MapPass::map_post_vfx);
        XMFLOAT4X4 depth_projection;
        XMStoreFloat4x4(&depth_projection, projection);
        m.vfx->update(seconds, video.map_vfx ? video.map_vfx_density : 0, camera.eye, direction);
        m.draw_vfx(context, render_target, {depth_projection._33, depth_projection._43,
                                           static_cast<float>(m.target.samples), 0},
                   video.map_vfx_density);
        if (profiler) profiler->end_pass(context);
    }
    if (m.range_scoreboard) {
        context->OMSetRenderTargets(1, &render_target, m.target.dsv.Get());
        viewport(context, w, h);
        m.range_scoreboard->draw(context, m.raster[0][0].Get(), m.depth[1].Get(),
                                 m.blend[0].Get(), m.blend[1].Get(), m.source_blend[1].Get(),
                                 m.linear_clamp, m.linear_wrap);
    }
    ID3D11ShaderResourceView* unbind[5]{};
    context->PSSetShaderResources(10, 5, unbind);
    sun_shadow = nullptr;
    context->PSSetConstantBuffers(3, 1, &sun_shadow);

    if (m.target.rtv) {
        if (profiler) profiler->begin_pass(context, MapPass::map_post_resolve);
        bool direct_resolve = false;
        context->OMSetRenderTargets(1, &output, nullptr);
        if (direct_resolve) viewport(context, width, height);
        if (!direct_resolve) {
            if (m.target.resolved) {
                context->ResolveSubresource(m.target.resolved.Get(), 0, m.target.color.Get(), 0,
                                            color_format);
            }
            viewport(context, width, height);
            if (m.valorant_lighting) {
                context->PSSetSamplers(5, 1, &m.linear_clamp);
            }
            m.fullscreen(context, m.copy_ps.Get(), m.target.color_view.Get());
        }
        if (profiler) profiler->end_pass(context);
    } else {
        context->OMSetRenderTargets(1, &output, nullptr);
    }
    if (profiler) profiler->end_pass(context);
    if (owns_profile) {
        profiler->end_frame(context);
    }
    // Offline depth attribution, opt in with AIMVAL_DEPTH_ATTRIBUTION while AIMVAL_BATCH_DUMP is
    // set. It runs after the frame is complete, uses its own targets, and never changes the
    // submitted draw list. The defaults keep it off, so a normal frame pays nothing.
    const char* depth_attribution = batch_dump && *batch_dump
        ? std::getenv("AIMVAL_DEPTH_ATTRIBUTION") : nullptr;
    std::optional<AttributionResult> attribution;
    if (depth_attribution && *depth_attribution && !recorded_seen.empty()) {
        attribution = m.attribute_opaque_depth(context, w, h, m.target.samples);
        ID3D11RenderTargetView* restore = output;
        context->OMSetRenderTargets(1, &restore, nullptr);
        viewport(context, width, height);
    }
    if (!recorded_seen.empty()) {
        nlohmann::json list = nlohmann::json::array();
        std::vector<bool> opaque_seen(m.batches.size(), false);
        for (const auto index : m.visible_opaque) {
            opaque_seen[index] = true;
        }
        const auto classify = [](unsigned covered, unsigned visible) {
            if (covered == 0) {
                return "zero_coverage";
            }
            if (visible == 0) {
                return "hidden";
            }
            return visible < covered ? "partial" : "visible";
        };
        const auto* audit = m.audit_geometry ? &*m.audit_geometry : nullptr;
        std::vector<float> toward;
        if (audit) {
            toward.resize(audit->vertices.size());
            for (std::size_t i = 0; i < toward.size(); ++i) {
                const auto& p = audit->vertices[i].surface.position;
                toward[i] = (p[0] - camera.eye[0]) * direction[0] +
                            (p[1] - camera.eye[1]) * direction[1] +
                            (p[2] - camera.eye[2]) * direction[2];
            }
        }
        unsigned drawn_triangles = 0;
        unsigned behind_triangles = 0;
        unsigned crossing_triangles = 0;
        for (const auto index : recorded) {
            const auto& batch = m.batches[index];
            unsigned behind = 0;
            unsigned crossing = 0;
            if (audit) {
                const unsigned triangles = batch.count / 3;
                for (unsigned t = 0; t < triangles; ++t) {
                    const auto at = batch.start + t * 3;
                    float lowest = toward[audit->indices[at]];
                    float highest = lowest;
                    for (unsigned k = 1; k < 3; ++k) {
                        const auto value = toward[audit->indices[at + k]];
                        lowest = std::min(lowest, value);
                        highest = std::max(highest, value);
                    }
                    behind += highest <= 0;
                    crossing += lowest <= 0 && highest > 0;
                }
                drawn_triangles += batch.count / 3;
                behind_triangles += behind;
                crossing_triangles += crossing;
            }
            nlohmann::json item{{"label", batch.label},
                                {"center", {batch.box.Center.x, batch.box.Center.y,
                                            batch.box.Center.z}},
                                {"extents", {batch.box.Extents.x, batch.box.Extents.y,
                                             batch.box.Extents.z}},
                                {"triangles", batch.count / 3},
                                {"behind_triangles", behind},
                                {"crossing_triangles", crossing}};
            item["lightmap_atlas"] = batch.atlas;
            const char* fallback = "plain_rendering";
            item["lightmap_bound"] = fallback == nullptr;
            item["lightmap_fallback_reason"] = fallback ? nlohmann::json(fallback) : nlohmann::json(nullptr);
            if (attribution && opaque_seen[index]) {
                const auto& sample = attribution->per_batch[index];
                item["alpha_tested"] = m.materials[m.material_index(index)].mask;
                item["covered_samples"] = sample.covered;
                item["visible_samples"] = sample.visible;
                item["attribution"] = classify(sample.covered, sample.visible);
            }
            list.push_back(std::move(item));
        }
        nlohmann::json root{{"eye", {camera.eye[0], camera.eye[1], camera.eye[2]}},
                            {"yaw", camera.yaw},
                            {"drawn_batches", recorded.size()},
                            {"pvs_hidden", stats.pvs_hidden},
                            {"frustum_hidden", stats.frustum_hidden},
                            {"near_eye", stats.near_eye},
                            {"drawn_triangles", drawn_triangles},
                            {"behind_triangles", behind_triangles},
                            {"crossing_triangles", crossing_triangles},
                            {"batches", std::move(list)}};
        if (attribution) {
            unsigned covered_samples = 0;
            unsigned visible_samples = 0;
            unsigned hidden_samples = 0;
            unsigned zero_coverage_batches = 0;
            unsigned hidden_batches = 0;
            unsigned partial_batches = 0;
            unsigned visible_batches = 0;
            unsigned long long zero_coverage_triangles = 0;
            unsigned long long hidden_triangles = 0;
            for (const auto index : m.visible_opaque) {
                const auto& sample = attribution->per_batch[index];
                const auto triangles = m.batches[index].count / 3;
                covered_samples += sample.covered;
                visible_samples += sample.visible;
                hidden_samples += sample.covered - std::min(sample.covered, sample.visible);
                const auto state = classify(sample.covered, sample.visible);
                if (std::strcmp(state, "zero_coverage") == 0) {
                    ++zero_coverage_batches;
                    zero_coverage_triangles += triangles;
                } else if (std::strcmp(state, "hidden") == 0) {
                    ++hidden_batches;
                    hidden_triangles += triangles;
                } else if (std::strcmp(state, "partial") == 0) {
                    ++partial_batches;
                } else {
                    ++visible_batches;
                }
            }
            root["attribution"] = {
                {"width", attribution->width},
                {"height", attribution->height},
                {"samples", attribution->samples},
                {"cpu_ms", attribution->cpu_ms},
                {"opaque_batches", m.visible_opaque.size()},
                {"covered_samples", covered_samples},
                {"visible_samples", visible_samples},
                {"hidden_samples", hidden_samples},
                {"zero_coverage_batches", zero_coverage_batches},
                {"hidden_batches", hidden_batches},
                {"partial_batches", partial_batches},
                {"visible_batches", visible_batches},
                {"zero_coverage_triangles", zero_coverage_triangles},
                {"hidden_triangles", hidden_triangles},
            };
        }
        std::ofstream(batch_dump) << root.dump(2);
    }
    return stats;
}

SpatialLightingSample StaticMap::spatial_lighting(const std::array<float, 3>& world) const
{
    return impl_->sample_spatial(world);
}

#include <engine/render/src/map_viewmodel_light.inc>

const char* map_pass_name(MapPass pass)
{
    switch (pass) {
    case MapPass::full_shadow: return "full_shadow";
    case MapPass::cascade0: return "cascade0";
    case MapPass::cascade1: return "cascade1";
    case MapPass::cascade2: return "cascade2";
    case MapPass::map_draw: return "map_draw";
    case MapPass::viewmodel: return "viewmodel";
    case MapPass::finish: return "finish";
    case MapPass::ui: return "ui";
    case MapPass::map_sky: return "map_sky";
    case MapPass::map_prepass: return "map_prepass";
    case MapPass::map_lit: return "map_lit";
    case MapPass::map_blend: return "map_blend";
    case MapPass::map_post: return "map_post";
    case MapPass::map_post_opaque: return "map_post_opaque";
    case MapPass::map_post_vfx: return "map_post_vfx";
    case MapPass::map_post_cues: return "map_post_cues";
    case MapPass::map_post_resolve: return "map_post_resolve";
    }
    return "unknown";
}

struct MapGpuProfiler::Impl {
    explicit Impl(ID3D11Device* device, unsigned history, unsigned limit)
        : slots(std::max(1u, history)), sample_limit(limit)
    {
        for (auto& slot : slots) {
            slot.disjoint = make_query(device, D3D11_QUERY_TIMESTAMP_DISJOINT);
            for (auto& stamp : slot.stamps) {
                stamp = make_query(device, D3D11_QUERY_TIMESTAMP);
            }
        }
    }

    static ComPtr<ID3D11Query> make_query(ID3D11Device* device, D3D11_QUERY kind)
    {
        const D3D11_QUERY_DESC desc{kind, 0};
        ComPtr<ID3D11Query> result;
        require(device->CreateQuery(&desc, &result), "Create map GPU query");
        return result;
    }

    struct Slot {
        ComPtr<ID3D11Query> disjoint;
        // Slot 0 and 1 bracket the whole draw, then one timestamp pair per pass.
        std::array<ComPtr<ID3D11Query>, 2 + 2 * map_pass_count> stamps;
        std::array<unsigned char, map_pass_count> marks{};
        unsigned frame{};
        bool pending{};
        bool incomplete{};
    };

    [[nodiscard]] bool collect_slot(ID3D11DeviceContext* context, Slot& slot, bool wait,
        std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(20))
    {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        const auto flags = static_cast<unsigned>(D3D11_ASYNC_GETDATA_DONOTFLUSH);
        HRESULT status;
        // The run flushes before a waiting collect, so spinning on the submitted work cannot
        // deadlock. Never block while a frame is being recorded.
        for (;;) {
            status = context->GetData(slot.disjoint.Get(), &clock, sizeof(clock), flags);
            if (status != S_FALSE || !wait) {
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                ++wait_failures;
                return false;
            }
            std::this_thread::yield();
        }
        if (status == S_FALSE) {
            return false;
        }
        if (FAILED(status) && wait) ++wait_failures;
        require(status, "Read map GPU disjoint query");
        slot.pending = false;
        if (slot.incomplete) return true;
        const auto stamp = [&](unsigned index, UINT64& value) {
            for (;;) {
                const auto read = context->GetData(slot.stamps[index].Get(), &value,
                                                   sizeof(value), flags);
                if (read != S_FALSE) {
                    if (FAILED(read) && wait) ++wait_failures;
                    require(read, "Read map GPU timestamp");
                    return true;
                }
                if (!wait) {
                    return false;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    ++wait_failures;
                    return false;
                }
                std::this_thread::yield();
            }
        };
        UINT64 first{}, last{};
        if (clock.Disjoint || clock.Frequency == 0 || !stamp(0, first) || !stamp(1, last) ||
            last <= first) {
            ++disjoint_frames;
            return true;
        }
        const auto scale = 1000.0 / static_cast<double>(clock.Frequency);
        MapPassSample sample;
        sample.frame = slot.frame;
        sample.pass_ms.fill(-1);
        for (unsigned pass = 0; pass < map_pass_count; ++pass) {
            if (slot.marks[pass] != 2) {
                continue;
            }
            UINT64 begin{}, end{};
            if (!stamp(2 + 2 * pass, begin) || !stamp(3 + 2 * pass, end) || end < begin) {
                ++disjoint_frames;
                continue;
            }
            sample.pass_ms[pass] = static_cast<float>((end - begin) * scale);
        }
        sample.span_ms = static_cast<float>((last - first) * scale);
        samples.push_back(sample);
        ++samples_recorded;
        if (sample_limit) {
            std::erase_if(samples, [&](const MapPassSample& value) {
                return frame - value.frame > sample_limit;
            });
        }
        return true;
    }

    std::vector<Slot> slots;
    std::vector<MapPassSample> samples;
    unsigned sample_limit{};
    unsigned samples_recorded{};
    unsigned next_slot{};
    unsigned frame{};
    int recording{-1};
    // Open passes, including ignored begins, preserve parent timestamps.
    map_profiler_detail::PassStack pass_stack;
    bool detail{};
    unsigned skipped_frames{};
    unsigned disjoint_frames{};
    unsigned begun_frames{};
    unsigned recorded_frames{};
    unsigned wait_failures{};
    unsigned incomplete_frames{};
};

MapGpuProfiler::MapGpuProfiler(ID3D11Device* device, unsigned history, unsigned sample_limit)
    : impl_(std::make_unique<Impl>(device, history, sample_limit))
{
}

MapGpuProfiler::~MapGpuProfiler() = default;

bool MapGpuProfiler::begin_frame(ID3D11DeviceContext* context)
{
    auto& m = *impl_;
    if (m.recording >= 0) {
        return false;
    }
    const auto frame = m.frame++;
    auto& slot = m.slots[m.next_slot];
    if (slot.pending && !m.collect_slot(context, slot, false)) {
        ++m.skipped_frames;
        return false;
    }
    m.recording = static_cast<int>(m.next_slot);
    slot.marks.fill(0);
    slot.incomplete = false;
    m.pass_stack.clear();
    slot.frame = frame;
    slot.pending = true;
    ++m.begun_frames;
    context->Begin(slot.disjoint.Get());
    context->End(slot.stamps[0].Get());
    m.next_slot = (m.next_slot + 1) % m.slots.size();
    return true;
}

void MapGpuProfiler::end_frame(ID3D11DeviceContext* context)
{
    auto& m = *impl_;
    if (m.recording < 0) {
        return;
    }
    auto& slot = m.slots[m.recording];
    context->End(slot.stamps[1].Get());
    context->End(slot.disjoint.Get());
    slot.incomplete = !m.pass_stack.complete();
    if (slot.incomplete) ++m.incomplete_frames;
    m.recording = -1;
    m.pass_stack.clear();
    ++m.recorded_frames;
}

void MapGpuProfiler::begin_pass(ID3D11DeviceContext* context, MapPass pass)
{
    auto& m = *impl_;
    if (m.recording < 0) {
        return;
    }
    const auto index = static_cast<unsigned>(pass);
    auto& slot = m.slots[m.recording];
    const bool eligible = index < map_pass_count && slot.marks[index] == 0 &&
        (index < map_first_detail_pass || m.detail);
    if (!m.pass_stack.push(eligible ? static_cast<int>(index) : -1) || !eligible)
        return;
    slot.marks[index] = 1;
    context->End(slot.stamps[2 + 2 * index].Get());
}

void MapGpuProfiler::set_detail(bool enabled) { impl_->detail = enabled; }

void MapGpuProfiler::end_pass(ID3D11DeviceContext* context)
{
    auto& m = *impl_;
    if (m.recording < 0) return;
    const auto active = m.pass_stack.pop();
    if (active < 0) {
        return;
    }
    const auto index = static_cast<unsigned>(active);
    auto& slot = m.slots[m.recording];
    if (slot.marks[index] != 1) {
        return;
    }
    slot.marks[index] = 2;
    context->End(slot.stamps[3 + 2 * index].Get());
}

unsigned MapGpuProfiler::collect(ID3D11DeviceContext* context, bool wait)
{
    auto& m = *impl_;
    unsigned added = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    if (wait) context->Flush();
    for (auto& slot : m.slots) {
        if (!slot.pending) {
            continue;
        }
        const auto before = m.samples_recorded;
        if (m.collect_slot(context, slot, wait, deadline)) {
            added += m.samples_recorded - before;
        }
    }
    return added;
}

void MapGpuProfiler::reset(ID3D11DeviceContext* context)
{
    auto& m = *impl_;
    if (m.recording >= 0) {
        ++m.wait_failures;
        throw std::runtime_error("Cannot reset map GPU profiler during a recording");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    const auto failures = m.wait_failures;
    if (std::ranges::any_of(m.slots, [](const auto& slot) { return slot.pending; }))
        context->Flush();
    if (!map_profiler_detail::drain_pending(m.slots, [&](auto& slot) {
            return m.collect_slot(context, slot, true, deadline) &&
                   m.wait_failures == failures;
        })) {
        throw std::runtime_error("Map GPU profiler reset: capture incomplete (query wait failed)");
    }
    m.samples.clear();
    m.samples_recorded = 0;
    m.skipped_frames = 0;
    m.disjoint_frames = 0;
    m.begun_frames = 0;
    m.recorded_frames = 0;
    m.wait_failures = 0;
    m.incomplete_frames = 0;
    m.next_slot = 0;
    m.recording = -1;
    m.pass_stack.clear();
}

const std::vector<MapPassSample>& MapGpuProfiler::samples() const { return impl_->samples; }
unsigned MapGpuProfiler::skipped_frames() const { return impl_->skipped_frames; }
unsigned MapGpuProfiler::disjoint_frames() const { return impl_->disjoint_frames; }
unsigned MapGpuProfiler::begun_frames() const { return impl_->begun_frames; }
unsigned MapGpuProfiler::recorded_frames() const { return impl_->recorded_frames; }
unsigned MapGpuProfiler::wait_failures() const { return impl_->wait_failures; }
unsigned MapGpuProfiler::incomplete_frames() const { return impl_->incomplete_frames; }

}

