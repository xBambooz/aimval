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
#include "map_depth_layer.hpp"
#include "map_pvs.hpp"
#include "map_visibility.hpp"
#include "av/render/render_mt/render_jobs.hpp"
#include "map_vfx.hpp"
#include "shadow_cascades.hpp"

#include "shader_bytecode.hpp"

#include "av/render/ab_switch.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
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
};

struct MaterialDraw {
    ComPtr<ID3D11Buffer> constants;
    std::array<ID3D11ShaderResourceView*, 9> views{};
    std::array<ID3D11ShaderResourceView*, 9> valorant_views{};
    ID3D11ShaderResourceView* ao{};
    ID3D11ShaderResourceView* overlay_view{};
    std::array<ID3D11SamplerState*, 5> samplers{};
    std::array<ID3D11SamplerState*, 5> valorant_samplers{};
    unsigned blend{};
    unsigned bias{};
    unsigned raster{};
    bool overlay{};
    bool two_sided{};
    bool mask{};
    bool cast_shadow{true};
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
};

// openVaim training-arena-style.mjs and training-arena-config.mjs (e2f5531).
// The Fast Reflex footprint axes are all aligned with the map axes.
constexpr std::array<Float3, 4> fastreflex_suns{{
    {-18, 26, -12}, {-18, 26, -8}, {-14, 26, -12}, {-14, 26, -8},
}};
constexpr std::array<Float4, 22> fastreflex_footprints{{
    {-16.0528f, -18.0848f, .8128f, .8128f},
    {-16.6624f, 0, .4064f, 5.6896f},
    {-13.8176f, 2.032f, .8128f, .8128f},
    {-19.5072f, 19.304f, .8128f, .8128f},
    {-11.5824f, -7.9248f, .8128f, .8128f},
    {-10.62736f, -3.28155f, .81281f, .8128f},
    {-11.3792f, 9.9568f, .8128f, .8128f},
    {-2.2352f, -12.8016f, .8128f, .8128f},
    {-4.064f, 11.176f, .8128f, .8128f},
    {0, -16.6624f, 5.6896f, .4064f},
    {0, 16.6624f, 5.6896f, .4064f},
    {.22899f, 7.7724f, .8128f, .8128f},
    {1.6514f, -8.7376f, .8128f, .8128f},
    {8.9408f, -8.9408f, .8128f, .8128f},
    {12.57362f, -4.6736f, .81277f, .8128f},
    {6.9088f, -.2032f, .8128f, .8128f},
    {6.68081f, 10.7696f, .81277f, .8128f},
    {2.4384f, 13.4112f, .8128f, .8128f},
    {15.24f, -14.224f, .8128f, .8128f},
    {14.6304f, 13.208f, .8128f, .8128f},
    {16.6624f, 0, .4064f, 5.6896f},
    {20.18607f, 20.89894f, .8128f, .8128f},
}};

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

template<std::size_t N>
unsigned collect_local_lights(const Lighting& lights, const Float3& eye,
                              std::array<const Light*, N>& out,
                              unsigned limit = N, bool spots = true)
{
    using Scored = std::pair<float, const Light*>;
    std::array<Scored, N> ranked{};
    const auto end = ranked.begin() + static_cast<std::ptrdiff_t>(
        std::min<std::size_t>(limit, N));
    for (const auto& light : lights.locals) {
        if (light.spot && !spots) {
            continue;
        }
        const float x = light.position[0] - eye[0];
        const float y = light.position[1] - eye[1];
        const float z = light.position[2] - eye[2];
        const float d2 = x * x + y * y + z * z;
        if (d2 <= light.radius * light.radius) {
            const float score = light.intensity / std::max(1.0f, d2);
            const auto pos = std::ranges::find_if(ranked.begin(), end,
                [&](const auto& c) { return score > c.first; });
            if (pos != end) {
                std::move_backward(pos, end - 1, end);
                *pos = {score, &light};
            }
        }
    }
    unsigned count = 0;
    for (const auto& [score, light] : ranked) {
        if (light) {
            out[count++] = light;
        }
    }
    return count;
}

// openVaim app/site/next/js/BiMsX6Xn.js:4164 (f74986c), dL local light slots.
// 1.5.0 aim-map-lamps-v1 "2 nearest" keeps 2 point lights and no spots
// (app/site/local/potato.mjs:8,12).
void select_local_lights(FrameConstants& frame, const Lighting& lights, const Float3& eye,
                         unsigned point_limit = 10, unsigned spot_limit = 4)
{
    using Scored = std::pair<float, const Light*>;
    std::array<Scored, 10> points{};
    std::array<Scored, 4> spots{};
    const auto insert = [](auto& slots, unsigned limit, float score, const Light& light) {
        const auto end = slots.begin() + static_cast<std::ptrdiff_t>(
            std::min<std::size_t>(limit, slots.size()));
        const auto position = std::ranges::find_if(slots.begin(), end, [&](const auto& current) {
            return score > current.first;
        });
        if (position != end) {
            std::move_backward(position, end - 1, end);
            *position = {score, &light};
        }
    };
    for (const auto& light : lights.locals) {
        const float x = light.position[0] - eye[0];
        const float y = light.position[1] - eye[1];
        const float z = light.position[2] - eye[2];
        const float d2 = x * x + y * y + z * z;
        if (d2 <= light.radius * light.radius) {
            const float score = light.intensity / std::max(1.0f, d2);
            if (light.spot) {
                insert(spots, spot_limit, score, light);
            } else {
                insert(points, point_limit, score, light);
            }
        }
    }
    unsigned count = 0;
    const auto append = [&](const auto& slots) {
        for (const auto& [score, light] : slots) {
            if (light) {
                frame.locals[count++] = {
                    extend(light->position, 1 / (light->radius * light->radius)),
                    scaled(light->color, std::min(12.0f, light->intensity * .03f)),
                    extend(light->direction, light->outer), {light->inner, 0, 0, 0},
                };
            }
        }
    };
    append(points);
    append(spots);
    frame.eye[3] = static_cast<float>(count);
}

struct MapTarget {
    unsigned width{};
    unsigned height{};
    unsigned samples{};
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
        if (w == width && h == height && aa == samples && intermediate == bool(rtv) &&
            sampled_depth == bool(depth_view)) {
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

// Baked lightmap data kept on the CPU for the viewmodel probe. The atlases are small enough
// relative to the map pack and only the top mip is needed for an ambient probe.
struct ProbeAtlas {
    unsigned width{};
    unsigned height{};
    float k{};
    float range{};
    float l0{1.0f};
    bool packed{};
    const char* fallback_reason{};
    std::vector<unsigned char> irradiance;
    std::vector<unsigned char> sh;
};

struct ProbeVertex {
    Float3 position{};
    std::array<float, 2> uv{};
    int atlas{-1};
};

struct ProbeCell {
    int x{};
    int y{};
    int z{};
    bool operator==(const ProbeCell&) const = default;
};

struct ProbeCellHash {
    std::size_t operator()(const ProbeCell& cell) const noexcept
    {
        const auto mix = [](int v) {
            return static_cast<std::size_t>(static_cast<std::uint32_t>(v)) * 0x9e3779b1u;
        };
        return mix(cell.x) ^ (mix(cell.y) << 1) ^ (mix(cell.z) << 2);
    }
};

float probe_srgb_to_linear(float value)
{
    return value <= .04045f ? value / 12.92f : std::pow((value + .055f) / 1.055f, 2.4f);
}

std::array<float, 4> sample_probe_atlas(const ProbeAtlas& atlas,
                                        const std::vector<unsigned char>& bytes, float u, float v,
                                        bool srgb)
{
    if (atlas.width == 0 || atlas.height == 0 || bytes.size() <
        static_cast<std::size_t>(atlas.width) * atlas.height * 4) {
        return {0, 0, 0, 0};
    }
    const float x = std::clamp(u, 0.0f, 1.0f) * atlas.width - .5f;
    const float y = std::clamp(v, 0.0f, 1.0f) * atlas.height - .5f;
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const float fx = x - x0;
    const float fy = y - y0;
    const auto texel = [&](int tx, int ty, int channel) {
        tx = std::clamp(tx, 0, static_cast<int>(atlas.width) - 1);
        ty = std::clamp(ty, 0, static_cast<int>(atlas.height) - 1);
        const auto offset = (static_cast<std::size_t>(ty) * atlas.width + tx) * 4 + channel;
        const float value = bytes[offset] / 255.0f;
        return srgb && channel < 3 ? probe_srgb_to_linear(value) : value;
    };
    std::array<float, 4> result{};
    for (int c = 0; c < 4; ++c) {
        const float a = texel(x0, y0, c) * (1 - fx) + texel(x0 + 1, y0, c) * fx;
        const float b = texel(x0, y0 + 1, c) * (1 - fx) + texel(x0 + 1, y0 + 1, c) * fx;
        result[c] = a * (1 - fy) + b * fy;
    }
    return result;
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
    std::vector<ProbeAtlas> probe_atlases;
    std::vector<ProbeVertex> probe_vertices;
    std::unordered_map<ProbeCell, std::vector<unsigned>, ProbeCellHash> probe_grid;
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
    // tiny-cull-v1 hysteresis, one byte per batch, shared by the serial and job paths.
    std::vector<std::uint8_t> tiny_hidden;
    // Render MT visibility stage. Batches are frozen on first use after the constructor's
    // PVS exemptions; the workspace is reused every frame and read only after the join.
    render_mt::RenderJobPool* jobs{};
    std::vector<render_mt::VisibilityBatch<BoundingBox>> frozen_batches;
    render_mt::VisibilityWorkspace<std::uint64_t> visibility;
    std::uint64_t visibility_frame{};
    std::unique_ptr<Pvs> pvs;
    Lighting lighting;
    MapTarget target;
    std::unique_ptr<MapVfxSystem> vfx;
    ComPtr<ID3D11VertexShader> vfx_vs;
    ComPtr<ID3D11PixelShader> vfx_ps;
    ComPtr<ID3D11InputLayout> vfx_layout;
    ComPtr<ID3D11Buffer> vfx_vb;
    ComPtr<ID3D11Buffer> vfx_ib;
    ComPtr<ID3D11Buffer> vfx_constants;
    std::map<std::string, ComPtr<ID3D11ShaderResourceView>> vfx_textures;
    std::vector<std::array<ID3D11ShaderResourceView*, 2>> vfx_views;
};

StaticMap::Impl::Impl(ID3D11Device* dev, const std::filesystem::path& path,
                      const MapSky& map_sky) : device(dev), sky(map_sky)
{
    const auto id = path.stem().string();
    fastreflex = id == "fastreflex";
    const auto pack = assets::read_pack(path);
    const auto lightmap = map_json(pack, id + ".lightmaps.json");
    const auto pvs_data = map_json(pack, id + ".pvs.json");
    const auto detail_data = optional_map_json(pack, id + ".detail.json");
    const auto vcolors_data = optional_map_json(pack, id + ".vcolors.json");
    const auto geometry = build_geometry(pack.scene, lightmap, pvs_data, true,
                                         detail_data, vcolors_data, optional_map_json(pack, id + ".paint.json"));
    if (geometry.indices.empty()) {
        throw std::runtime_error("Map has no triangle geometry");
    }
    pvs = std::make_unique<Pvs>(pvs_data);
    lighting = read_lighting(map_json(pack, id + ".lights.json"));
    create_pipeline();
    vfx = std::make_unique<MapVfxSystem>(pack, id);
    if (!vfx->emitters.empty()) {
        create_vfx(pack);
    }
    frame = make_buffer(dev, D3D11_BIND_CONSTANT_BUFFER, sizeof(FrameConstants));
    door_constants = make_buffer(dev, D3D11_BIND_CONSTANT_BUFFER, sizeof(DoorConstants));
    vb = make_buffer(dev, D3D11_BIND_VERTEX_BUFFER,
                     geometry.vertices.size() * sizeof(Geometry::Vertex), geometry.vertices.data());
    ib = make_buffer(dev, D3D11_BIND_INDEX_BUFFER, geometry.indices.size() * sizeof(unsigned),
                     geometry.indices.data());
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
#if !AV_COMPETITIVE_LOW_LEGACY_LIGHTING
    if (!lightmap.is_null()) {
        std::vector<sim::Triangle> spatial_triangles;
        for (const auto& batch : geometry.batches) {
            if (batch.material >= pack.scene.materials.size() ||
                pack.scene.materials[batch.material].alpha_mode != assets::AlphaMode::opaque)
                continue;
            if (batch.start > geometry.indices.size() ||
                batch.count > geometry.indices.size() - batch.start) continue;
            for (unsigned i = 0; i + 2 < batch.count; i += 3) {
                const std::array<unsigned, 3> ids{geometry.indices[batch.start + i],
                    geometry.indices[batch.start + i + 1], geometry.indices[batch.start + i + 2]};
                if (std::any_of(ids.begin(), ids.end(), [&](unsigned n) {
                    return n >= geometry.vertices.size() ||
                        !spatial_finite(geometry.vertices[n].surface.position);
                })) continue;
                sim::Triangle tri{};
                for (unsigned k = 0; k < 3; ++k) {
                    const auto& p = geometry.vertices[ids[k]].surface.position;
                    tri[k] = {p[0], p[1], p[2]};
                }
                spatial_triangles.push_back(tri);
            }
        }
        if (!spatial_triangles.empty()) {
            spatial_occluders_future = std::async(std::launch::async,
                [](std::vector<sim::Triangle> tris) {
                    return std::make_unique<sim::CollisionWorld>(
                        std::span<const sim::Triangle>(tris));
                }, std::move(spatial_triangles));
        }
    }
#endif
    if (const char* dump = std::getenv("AIMVAL_BATCH_DUMP"); dump && *dump) {
        audit_geometry = geometry;
    }
    pvs_names = geometry.pvs_total;
    pvs_missing = geometry.pvs_unmatched;
    pvs_dump = {geometry.pvs_baked_only, geometry.pvs_group_only};
    transparent.reserve(batches.size());
    create_shadow();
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
    const SmallDecoder decoder(dev, screen_vs.Get(), decode_ps.Get());
    for (const auto& texture : pack.scene.textures) {
        textures.push_back(upload_material(dev, texture, texture.srgb, &decoder));
        texture_formats.push_back(texture.format);
    }
    const auto atlases = read_atlases(pack, lightmap);
    // A wider box filter washes out the sun bands in static lightmap previews.
    const int chart_filter_radius = lighting.sun_static ? 1 : 3;
    for (std::size_t atlas_index = 0; atlas_index < atlases.size(); ++atlas_index) {
        const auto& atlas = atlases[atlas_index];
        ProbeAtlas probe;
        probe.fallback_reason = atlas.fallback_reason;
        if (atlas.fallback_reason) {
            baked_textures.emplace_back();
            probe_atlases.push_back(std::move(probe));
            log(LogLevel::warning, std::string("Lightmap atlas fallback: ") + atlas.fallback_reason);
            continue;
        }
        const auto irradiance = prefilter_lightmap_charts(*atlas.irradiance, lightmap,
            static_cast<int>(atlas_index), true, chart_filter_radius);
        const auto sh = prefilter_lightmap_charts(*atlas.sh, lightmap,
            static_cast<int>(atlas_index), false, chart_filter_radius);
        baked_textures.push_back({upload(dev, irradiance, true), upload(dev, sh, false),
                                  atlas.ao ? upload(dev, *atlas.ao, false) : ao_white});
        probe.k = atlas.k;
        probe.range = atlas.range;
        probe.l0 = atlas.l0;
        probe.packed = atlas.packed;
        const auto copy = [&](const assets::Texture& texture, std::vector<unsigned char>& out) {
            if (texture.format != assets::TextureFormat::rgba8 || texture.mips.empty()) {
                return false;
            }
            const auto& mip = texture.mips.front();
            if (mip.bytes.size() != static_cast<std::size_t>(mip.width) * mip.height * 4) {
                return false;
            }
            out.assign(mip.bytes.begin(), mip.bytes.end());
            return true;
        };
        if (copy(irradiance, probe.irradiance) && copy(sh, probe.sh)) {
            probe.width = atlas.irradiance->mips.front().width;
            probe.height = atlas.irradiance->mips.front().height;
            if (atlas.sh->mips.front().width != probe.width ||
                atlas.sh->mips.front().height != probe.height) {
                probe.irradiance.clear();
                probe.sh.clear();
                probe.width = probe.height = 0;
            }
        }
        probe_atlases.push_back(std::move(probe));
    }
    build_probe(geometry, pack.scene);
    for (const auto& batch : batches) {
        if (batch.door.empty() || door_irradiance.contains(batch.door)) continue;
        const auto& center = batch.box.Center;
        ViewmodelLighting sample;
        if (sample_probe({center.x, center.y, center.z}, sample)) {
            door_irradiance.try_emplace(batch.door, sample.ambient_irradiance);
        }
    }
    unbaked_irradiance.assign(batches.size(), Float3{});
    for (std::size_t i = 0; i < batches.size(); ++i) {
        const auto& batch = batches[i];
        if (!batch.door.empty() || batch.atlas >= 0) continue;
        const auto& center = batch.box.Center;
        ViewmodelLighting sample;
        if (sample_probe({center.x, center.y, center.z}, sample)) {
            unbaked_irradiance[i] = sample.ambient_irradiance;
        }
    }
#if !AV_COMPETITIVE_LOW_LEGACY_LIGHTING
    build_spatial_probe(geometry, pack.scene);
#endif
    if (const auto grass = find_image(pack, id + ".layer-grass.png")) {
        layers[0] = upload_material(dev, *grass, true);
    }
    if (const auto grass_normal = find_image(pack, id + ".layer-cnormal.png")) {
        layers[1] = upload_material(dev, *grass_normal, false);
    }
    if (!sky.path.empty()) {
        std::optional<assets::Texture> texture;
        try {
            texture = assets::decode_image(assets::read_asset_bytes(sky.path),
                sky.path.filename().string(), assets::ImageUsage::color);
        } catch (const std::exception&) {
            // port: app/site/local/sky-background.mjs:30-34 @91eb5be.
            log(LogLevel::warning, "Sky image could not load; using the original sky.");
        }
        if (texture) sky_texture = upload(dev, *texture, true);
    }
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
            const auto extras = json::parse(source.extras, nullptr, false);
            if (extras.contains("aimvalVisual")) {
                auto visual = material(assets::visual_material(source, extras.at("aimvalVisual")),
                                       atlas, baked, bool(layers[0].legacy),
                                       batch.foliage, materials[entry->second].two_sided, true);
                visual.bias = materials[entry->second].bias;
                visual.raster = materials[entry->second].raster;
                visual_lookup.emplace(key, static_cast<unsigned>(materials.size()));
                materials.push_back(std::move(visual));
            }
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
        if (state.blend || state.mask || layered || radius < pvs_min_radius) {
            batches[i].pvs_bits.clear();
        }
    }
}

void StaticMap::Impl::build_probe(const Geometry& geometry, const assets::Scene& scene)
{
    probe_vertices.clear();
    probe_grid.clear();
    if (probe_atlases.empty()) {
        return;
    }
    std::vector<int> vertex_atlas(geometry.vertices.size(), -1);
    for (const auto& batch : geometry.batches) {
        if (batch.atlas < 0 || static_cast<std::size_t>(batch.atlas) >= probe_atlases.size()) {
            continue;
        }
        const auto& probe = probe_atlases[static_cast<std::size_t>(batch.atlas)];
        if (probe.irradiance.empty() || probe.sh.empty()) {
            continue;
        }
        if (batch.material < scene.materials.size() &&
            scene.materials[batch.material].alpha_mode == assets::AlphaMode::blend) {
            continue;
        }
        for (unsigned i = 0; i < batch.count; ++i) {
            const auto index = geometry.indices[batch.start + i];
            if (index < vertex_atlas.size()) {
                vertex_atlas[index] = batch.atlas;
            }
        }
    }
    constexpr float cell_size = 3.0f;
    const auto cell = [](float value) {
        return static_cast<int>(std::floor(value / cell_size));
    };
    probe_vertices.reserve(geometry.vertices.size() / 2);
    for (std::size_t i = 0; i < geometry.vertices.size(); ++i) {
        const int atlas = vertex_atlas[i];
        if (atlas < 0) {
            continue;
        }
        const auto& vertex = geometry.vertices[i];
        const auto& ratio = vertex.light_uv;
        if (!std::isfinite(ratio[0]) || !std::isfinite(ratio[1])) {
            continue;
        }
        const auto index = static_cast<unsigned>(probe_vertices.size());
        probe_vertices.push_back({vertex.surface.position, ratio, atlas});
        const auto& p = vertex.surface.position;
        probe_grid[{cell(p[0]), cell(p[1]), cell(p[2])}].push_back(index);
    }
}

StaticMap::Impl::~Impl()
{
    if (spatial_occluders_future.valid()) {
        spatial_occluders_future.wait();
    }
}

void StaticMap::Impl::build_spatial_probe(const Geometry& geometry, const assets::Scene& scene)
{
    if (probe_atlases.empty()) return;
    std::vector<int> atlas_by_vertex(geometry.vertices.size(), -1);
    for (const auto& batch : geometry.batches) {
        // No alpha-tested or blended material is treated as a solid occluder.
        if (batch.material >= scene.materials.size() ||
            scene.materials[batch.material].alpha_mode != assets::AlphaMode::opaque)
            continue;
        if (batch.start > geometry.indices.size() ||
            batch.count > geometry.indices.size() - batch.start) continue;
        if (batch.atlas < 0 || std::size_t(batch.atlas) >= probe_atlases.size() ||
            probe_atlases[std::size_t(batch.atlas)].fallback_reason) continue;
        for (unsigned i = 0; i + 2 < batch.count; i += 3) {
            const std::array<unsigned, 3> ids{geometry.indices[batch.start+i],
                geometry.indices[batch.start+i+1], geometry.indices[batch.start+i+2]};
            if (std::any_of(ids.begin(), ids.end(), [&](unsigned n) {
                return n >= geometry.vertices.size() ||
                    !spatial_finite(geometry.vertices[n].surface.position);
            })) continue;
            for (unsigned k = 0; k < 3; ++k) {
                atlas_by_vertex[ids[k]] = batch.atlas;
            }
        }
    }
    for (std::size_t i = 0; i < geometry.vertices.size(); ++i) {
        const int a = atlas_by_vertex[i];
        if (a < 0) continue;
        const auto& atlas = probe_atlases[std::size_t(a)];
        const auto& vertex = geometry.vertices[i];
        const auto& uv = vertex.light_uv;
        if (atlas.fallback_reason || !atlas.width || !atlas.height ||
            atlas.irradiance.empty() || atlas.sh.empty() ||
            !std::isfinite(uv[0]) || !std::isfinite(uv[1]) ||
            uv[0] < 0 || uv[0] > 1 || uv[1] < 0 || uv[1] > 1) continue;
        const auto irr = sample_probe_atlas(atlas, atlas.irradiance, uv[0], uv[1], true);
        const auto sh = sample_probe_atlas(atlas, atlas.sh, uv[0], uv[1], false);
        const float exponent = atlas.packed ? std::floor(irr[3] * 255.f + .5f) - 255.f : 0.f;
        const float scale = atlas.k * std::exp2(exponent);
        SpatialLightingSample sample;
        sample.position = vertex.surface.position;
        for (unsigned c = 0; c < 3; ++c) {
            sample.irradiance[c] = irr[c] * scale;
            sample.directional[c] = sh[c] * 2.f * atlas.range - atlas.range;
        }
        sample.l0 = atlas.l0;
        sample.valid = true;
        sample.confidence = 1.f;
        sample.provenance = SpatialLightingProvenance::baked_surface_approximation;
        spatial_index.add(sample);
    }
}

SpatialLightingSample StaticMap::Impl::sample_spatial(const Float3& point) const
{
    if (spatial_index.cell_count() == 0) {
        SpatialLightingSample empty;
        empty.position = point;
        return empty;
    }
    std::call_once(spatial_occluders_once, [&] {
        if (spatial_occluders_future.valid()) {
            spatial_occluders = spatial_occluders_future.get();
        }
    });
    if (!spatial_occluders) {
        SpatialLightingSample empty;
        empty.position = point;
        return empty;
    }
    return spatial_index.sample(point, [&](const Float3& a, const Float3& b) {
        const sim::Vec3 origin{a[0], a[1], a[2]};
        const sim::Vec3 delta{double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
        const double distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        // Endpoint is itself a surface; ignore only a sub-millimetre endpoint tolerance.
        if (distance <= .0001) return true;
        return !spatial_occluders->ray_blocked(origin, delta / distance, distance - .0001);
    });
}

bool StaticMap::Impl::sample_probe(const Float3& eye, ViewmodelLighting& out) const
{
    if (probe_vertices.empty() || probe_atlases.empty()) {
        return false;
    }
    constexpr float cell_size = 3.0f;
    const ProbeCell origin{static_cast<int>(std::floor(eye[0] / cell_size)),
                           static_cast<int>(std::floor(eye[1] / cell_size)),
                           static_cast<int>(std::floor(eye[2] / cell_size))};
    std::array<std::pair<float, unsigned>, 8> nearest{};
    unsigned found = 0;
    const int max_radius = 3;
    for (int radius = 0; radius <= max_radius; ++radius) {
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dy = -radius; dy <= radius; ++dy) {
                for (int dz = -radius; dz <= radius; ++dz) {
                    if (std::max({std::abs(dx), std::abs(dy), std::abs(dz)}) != radius) {
                        continue;
                    }
                    const auto it = probe_grid.find({origin.x + dx, origin.y + dy, origin.z + dz});
                    if (it == probe_grid.end()) {
                        continue;
                    }
                    for (const auto index : it->second) {
                        const auto& p = probe_vertices[index].position;
                        const float ix = p[0] - eye[0];
                        const float iy = p[1] - eye[1];
                        const float iz = p[2] - eye[2];
                        const float d2 = ix * ix + iy * iy + iz * iz;
                        if (found < nearest.size()) {
                            nearest[found++] = {d2, index};
                            std::push_heap(nearest.begin(), nearest.begin() + found);
                        } else if (d2 < nearest.front().first) {
                            std::pop_heap(nearest.begin(), nearest.begin() + found);
                            nearest[found - 1] = {d2, index};
                            std::push_heap(nearest.begin(), nearest.begin() + found);
                        }
                    }
                }
            }
        }
        // Enough close surfaces already; no need to search the outer rings.
        if (found >= 4 && nearest.front().first < 4.0f * 4.0f) {
            break;
        }
    }
    if (found == 0) {
        return false;
    }
    std::sort_heap(nearest.begin(), nearest.begin() + found);
    std::array<float, 3> irradiance{};
    std::array<float, 3> sh{};
    float l0 = 0;
    float total = 0;
    const auto count = std::min<unsigned>(found, 4);
    for (unsigned i = 0; i < count; ++i) {
        const auto& vertex = probe_vertices[nearest[i].second];
        const auto& atlas = probe_atlases[static_cast<std::size_t>(vertex.atlas)];
        const auto irr = sample_probe_atlas(atlas, atlas.irradiance, vertex.uv[0], vertex.uv[1],
                                            true);
        const auto sh_sample = sample_probe_atlas(atlas, atlas.sh, vertex.uv[0], vertex.uv[1],
                                                  false);
        const float exponent = atlas.packed
            ? std::floor(irr[3] * 255.0f + .5f) - 255.0f : 0.0f;
        const float scale = atlas.k * std::exp2(exponent);
        const float weight = 1.0f / (nearest[i].first + .25f);
        for (int c = 0; c < 3; ++c) {
            irradiance[c] += irr[c] * scale * weight;
            sh[c] += (sh_sample[c] * 2.0f * atlas.range - atlas.range) * weight;
        }
        l0 += atlas.l0 * weight;
        total += weight;
    }
    if (!(total > 0)) {
        return false;
    }
    out.ambient_valid = true;
    for (int c = 0; c < 3; ++c) {
        out.ambient_irradiance[c] = irradiance[c] / total;
        out.ambient_sh[c] = sh[c] / total;
    }
    out.ambient_l0 = l0 / total;
    return true;
}

MaterialDraw StaticMap::Impl::material(const assets::Material& src, const Atlas* atlas,
                                       const std::array<ID3D11ShaderResourceView*, 3>& baked,
                                       bool terrain, bool foliage, std::optional<bool> two_sided_override,
                                       bool authored_visual)
{
    MaterialDraw draw;
    MaterialConstants data;
    draw.ao = baked[2] ? baked[2] : ao_white.Get();
    data.base_color = src.base_color;
    if (fastreflex && src.name.starts_with("AG_")) {
        data.flags[3] = 1;
        draw.cast_shadow = src.name != "AG_TrainingFloor";
        if (src.name == "AG_OrangeCrate") {
            data.base_color[0] *= 1.35f;
            data.base_color[1] *= 1.15f;
        }
    }
    data.emissive = extend(src.emissive, src.alpha_cutoff);
    data.surface = {src.roughness, src.metallic, src.normal_scale, src.occlusion_strength};
    if (atlas) {
        data.lightmap = {atlas->k, atlas->range, atlas->l0, atlas->packed ? 1.0f : 0.0f};
        draw.views[5] = baked[0];
        draw.views[6] = baked[1];
        draw.valorant_views[5] = baked[0];
        draw.valorant_views[6] = baked[1];
    }
    const std::array slots{&src.base_color_texture, &src.normal_texture,
        &src.metallic_roughness_texture, &src.occlusion_texture, &src.emissive_texture};
    for (unsigned i = 0; i < slots.size(); ++i) {
        const auto& slot = *slots[i];
        if (slot.texture != assets::no_index) {
            const auto& texture = textures.at(slot.texture);
            draw.views[i] = texture.legacy.Get();
            draw.valorant_views[i] = texture.enhanced();
            data.flags[0] |= 1u << i;
        }
        data.slots[i] = {{slot.scale[0], slot.scale[1], slot.offset[0], slot.offset[1]},
                         {std::cos(slot.rotation), std::sin(slot.rotation),
                          static_cast<float>(slot.uv_set), 0}};
        draw.samplers[i] = sampler(device.Get(), samplers, slot);
    }
    if (draw.views[1] && texture_formats.at(src.normal_texture.texture) ==
                             assets::TextureFormat::bc5) {
        data.flags[0] |= 32;
    }
    const auto extras = nlohmann::json::parse(src.extras, nullptr, false);
    if (draw.views[0] && src.alpha_mode == assets::AlphaMode::opaque &&
        extras.is_object() && extras.value("fromOldBuild", false)) {
        data.flags[0] |= 2048;
    }
    if ((authored_visual && (draw.views[1] || draw.views[2])) ||
        (extras.is_object() && extras.value("aimvalPbr", false))) {
        data.flags[2] = 1;
    }
    data.emission_params[1] = authored_visual ? 1.f : 0.f;
    if (authored_visual && extras.is_object()) {
        data.emission_params[0] = extras.value("emissiveGain", 1.0f);
        constexpr auto& channels = assets::visual_channels;
        if (const auto panner = extras.find("panner"); panner != extras.end() && panner->is_array()) {
            for (const auto& pan : *panner) {
                if (!pan.is_object()) {
                    continue;
                }
                const auto channel = std::ranges::find(channels, pan.value("map", std::string{}));
                if (channel != channels.end()) {
                    data.scroll[channel - channels.begin()] =
                        {pan.value("u", 0.0f), pan.value("v", 0.0f), 0, 0};
                }
            }
        }
    }
    if (extras.is_object() && extras.contains("aimvalBlend") &&
        extras.at("aimvalBlend").is_object()) {
        const auto& blend = extras.at("aimvalBlend");
        const auto color_idx = blend.value("layerColor", assets::no_index);
        if (color_idx < textures.size()) {
            data.flags[0] |= 64;
            if (blend.value("paintBlend", false)) {
                data.flags[0] |= 16384;
                const auto overlay = blend.value("overlayColor", assets::no_index);
                if (overlay < textures.size()) {
                    data.flags[0] |= 65536;
                    draw.overlay_view = textures.at(overlay).enhanced();
                    data.overlay_params = {blend.value("overlayA", 1.f), blend.value("overlayB", 1.f), 0, 0};
                }
                data.paint_params = {blend.value("vertexMix", .6f), blend.value("vertexBlend", -2.5f),
                                     blend.value("opacityB", 1.f), blend.value("flatBlendPower", 0.f)};
                if (blend.value("useLayerAlpha", false)) data.flags[0] |= 32768;
                if (blend.value("flatBlendInvert", false)) data.flags[0] |= 524288;
            }
            const auto& layer_tex = textures.at(color_idx);
            draw.views[7] = layer_tex.legacy.Get();
            draw.valorant_views[7] = layer_tex.enhanced();
            Float4 tint{1, 1, 1, blend.value("layerScale", 1.0f)};
            if (blend.contains("layerTint") && blend.at("layerTint").is_array() &&
                blend.at("layerTint").size() >= 3) {
                tint[0] = blend.at("layerTint")[0].get<float>();
                tint[1] = blend.at("layerTint")[1].get<float>();
                tint[2] = blend.at("layerTint")[2].get<float>();
            }
            const float cm = blend.value("worldTextureScale", 0.f);
            if (cm > 0 && std::isfinite(cm)) {
                data.flags[0] |= 8192;
                tint[3] = 100.f / cm;
            }
            data.layer_tint = tint;

            const auto normal_idx = blend.value("layerNormal", assets::no_index);
            if (normal_idx < textures.size()) {
                const auto& norm_tex = textures.at(normal_idx);
                draw.views[8] = norm_tex.legacy.Get();
                draw.valorant_views[8] = norm_tex.enhanced();
                data.flags[0] |= 4096;
                if (texture_formats.at(normal_idx) == assets::TextureFormat::bc5) {
                    data.flags[0] |= 128;
                }
            }
            data.layer_params = {
                static_cast<float>(blend.value("channel", 0)),
                blend.value("invert", true) ? 1.0f : 0.0f,
                data.paint_params[3] != 0 ? blend.value("flatBlendMask", 1.f) : blend.value("maskPower", 0.f),
                0.0f,
            };
        }
    }
    if (!draw.views[7] && terrain && (src.name.find("GrassBlend") != std::string::npos ||
                                     src.name.find("DirtGrass") != std::string::npos)) {
        data.flags[0] |= 64;
        data.layer_tint = {1, 1, 1, 4.0f};
        // The Haven garden material instances and their parent use vertex alpha for Layer B.
        const bool garden_alpha = src.name == "Stone_M1_RoughStoneTilesGrassBlend_MI" ||
                                  src.name == "Stone_M1_RoughStoneTilesGrassBlendST_MI";
        data.layer_params = {garden_alpha ? 3.0f : 0.0f, 1.0f, 0.0f, 0.0f};
        if (layers[1].legacy) data.flags[0] |= 4096;
        draw.views[7] = layers[0].legacy.Get();
        draw.views[8] = layers[1].legacy.Get();
        draw.valorant_views[7] = layers[0].enhanced();
        draw.valorant_views[8] = layers[1].enhanced();
    }
    if (extras.is_object() && extras.value("aimvalVista", false)) {
        draw.cast_shadow = false;
    }
    if (extras.is_object() && extras.value("aimvalIgnoreVertexColor", false)) {
        data.flags[0] |= 512;
    }
    if (extras.is_object() && extras.value("aimvalUnlit", false)) {
        data.flags[0] |= 131072;
    }
    if (extras.is_object() && extras.value("aimvalEmissiveFromAlpha", false)) {
        data.flags[0] |= 262144;
    }
    if (extras.is_object()) {
        // Source "Use Alpha Power": opacity is the diffuse alpha raised to Mask Blend Power.
        data.emission_params[2] = extras.value("aimvalOpacityPower", 0.f);
    }
    if (const char* dbg = std::getenv("AIMVAL_MAP_DEBUG_VIEW"); dbg && *dbg) {
        const std::string_view mode(dbg);
        if (mode == "albedo") {
            data.layer_params[3] = 1.0f;
        } else if (mode == "layer_mask") {
            data.layer_params[3] = 2.0f;
        } else if (mode == "baked_diffuse") {
            data.layer_params[3] = 3.0f;
        }
    }
    if (const char* spec_floor = std::getenv("AIMVAL_METALLIC_SPEC_FLOOR");
        spec_floor && std::string_view(spec_floor) == "1") {
        data.flags[0] |= 256;
    }

    // openVaim app/site/next/js/BiMsX6Xn.js:4213,4221 (f74986c), aimTransmit, eU, nU.
    const auto alpha = map_detail::surface_alpha(src.name, src.alpha_mode);
    if (src.alpha_mode == assets::AlphaMode::mask && alpha == assets::AlphaMode::blend &&
        extras.is_object() && !draw.views[7]) {
        data.layer_params[2] = extras.value("aimvalOverlayMaskPower", 0.f);
    }
    draw.mask = alpha == assets::AlphaMode::mask;
    animated_cutouts |= draw.mask && (data.scroll[0][0] != 0 || data.scroll[0][1] != 0);
    draw.blend = src.name.ends_with("__aimT") ? 2 :
                 alpha == assets::AlphaMode::blend ? 1 : 0;
    // This shadow pass has only solid and alpha-tested casters.
    draw.cast_shadow &= draw.blend == 0;
    data.flags[1] = draw.blend;
    std::string name = src.name;
    std::ranges::transform(name, name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    draw.bias = depth_state(src.name, src.alpha_mode);
    draw.overlay = draw.bias >= 2 * depth_sub_count;
    draw.two_sided = src.double_sided || draw.mask || draw.blend != 0;
    for (const auto part : {"plant", "tree", "leaf", "leav", "folia", "cloth", "palette"}) {
        draw.two_sided |= name.find(part) != std::string::npos;
    }
    draw.two_sided = two_sided_override.value_or(draw.two_sided);
    if (foliage && draw.two_sided) {
        data.flags[0] |= 1024;
    }
    draw.constants = make_buffer(device.Get(), D3D11_BIND_CONSTANT_BUFFER, sizeof(data), &data);
    return draw;
}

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
            require(device->CreateRasterizerState(&desc, &raster[i][side]),
                    "CreateRasterizerState");
        }
    }
    for (unsigned i = 0; i < blend.size(); ++i) {
        D3D11_BLEND_DESC desc{};
        auto& rt = desc.RenderTarget[0];
        rt.BlendEnable = i != 0;
        rt.SrcBlend = i == 2 ? D3D11_BLEND_DEST_COLOR : D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = i == 2 ? D3D11_BLEND_ZERO : D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        require(device->CreateBlendState(&desc, &blend[i]), "CreateBlendState");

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

// openVaim app/site/next/js/BiMsX6Xn.js:4164,4221 (f74986c), o0, is, rs and UL: one 4096
// orthographic shadow map fitted to the map bounds, drawn once, bias -5e-4, normal bias .05.
constexpr unsigned shadow_size = 4096;
constexpr float shadow_margin = 8;
constexpr float shadow_bias = -5e-4f;
constexpr float shadow_normal_bias = .05f;
constexpr float arena_shadow_bias = -.00015f;
constexpr float arena_normal_bias = .018f;

void StaticMap::Impl::create_shadow()
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = fastreflex ? cascade_size : shadow_size;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    require(device->CreateTexture2D(&desc, nullptr, &shadow_depth), "Create shadow map");
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    require(device->CreateDepthStencilView(shadow_depth.Get(), &dsv, &shadow_dsv),
            "Create shadow map DSV");
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    require(device->CreateShaderResourceView(shadow_depth.Get(), &srv, &shadow_view),
            "Create shadow map SRV");
    D3D11_SAMPLER_DESC sampler_desc{};
    sampler_desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW =
        D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    require(device->CreateSamplerState(&sampler_desc, &shadow_sampler), "Create shadow sampler");
    D3D11_RASTERIZER_DESC raster_desc{};
    raster_desc.FillMode = D3D11_FILL_SOLID;
    raster_desc.CullMode = D3D11_CULL_FRONT;
    raster_desc.FrontCounterClockwise = true;
    raster_desc.DepthClipEnable = true;
    require(device->CreateRasterizerState(&raster_desc, &shadow_cull), "Create shadow raster");
    shadow_frame = make_buffer(device.Get(), D3D11_BIND_CONSTANT_BUFFER, sizeof(FrameConstants));
    shadow_constants = make_buffer(device.Get(), D3D11_BIND_CONSTANT_BUFFER, sizeof(ShadowConstants));

    BoundingBox bounds{};
    bool has_bounds = false;
    for (const auto& batch : batches) {
        if (batch.label.starts_with("AimValVista_")) {
            continue;
        }
        if (!has_bounds) {
            bounds = batch.box;
            has_bounds = true;
        } else {
            BoundingBox::CreateMerged(bounds, bounds, batch.box);
        }
    }
    if (!has_bounds) {
        bounds = batches.front().box;
        for (const auto& batch : batches) {
            BoundingBox::CreateMerged(bounds, bounds, batch.box);
        }
    }
    map_bounds = bounds;
    if (fastreflex) {
        const auto up = XMVectorSet(0, 1, 0, 0);
        const auto projection = XMMatrixOrthographicRH(84, 84, 1, 130);
        for (unsigned i = 0; i < fastreflex_suns.size(); ++i) {
            const auto& sun = fastreflex_suns[i];
            const auto position = XMVectorSet(sun[0], sun[1], sun[2], 1);
            const auto view = XMMatrixLookAtRH(position, XMVectorZero(), up);
            auto& matrix = i == 0 ? shadow_matrix : arena_shadow_matrices[i - 1];
            XMStoreFloat4x4(&matrix, view * projection);
        }
        return;
    }
    std::array<XMFLOAT3, 8> corners;
    bounds.GetCorners(corners.data());
    const auto e = XMVector3Normalize(XMVectorSet(lighting.sun.direction[0],
        lighting.sun.direction[1], lighting.sun.direction[2], 0));
    const auto up = std::abs(XMVectorGetY(e)) > .95f ? XMVectorSet(0, 0, 1, 0)
                                                     : XMVectorSet(0, 1, 0, 0);
    const auto x_axis = XMVector3Normalize(XMVector3Cross(up, e));
    const auto y_axis = XMVector3Normalize(XMVector3Cross(e, x_axis));
    std::array low{1e30f, 1e30f, 1e30f};
    std::array high{-1e30f, -1e30f, -1e30f};
    for (const auto& corner : corners) {
        const auto point = XMLoadFloat3(&corner);
        const std::array values{XMVectorGetX(XMVector3Dot(point, x_axis)),
                                XMVectorGetX(XMVector3Dot(point, y_axis)),
                                XMVectorGetX(XMVector3Dot(point, e))};
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], values[axis]);
            high[axis] = std::max(high[axis], values[axis]);
        }
    }
    const float half_x = (high[0] - low[0]) / 2 + shadow_margin;
    const float half_y = (high[1] - low[1]) / 2 + shadow_margin;
    const float half_z = (high[2] - low[2]) / 2 + shadow_margin;
    const auto center = x_axis * ((low[0] + high[0]) / 2) + y_axis * ((low[1] + high[1]) / 2) +
                        e * ((low[2] + high[2]) / 2);
    const auto position = center + e * (half_z + shadow_margin);
    const auto view = XMMatrixLookAtRH(position, center, up);
    const auto projection = XMMatrixOrthographicOffCenterRH(-half_x, half_x, -half_y, half_y,
                                                            shadow_margin,
                                                            2 * half_z + shadow_margin);
    XMStoreFloat4x4(&shadow_matrix, view * projection);
}

void StaticMap::Impl::create_cascades()
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = cascade_size;
    desc.ArraySize = static_cast<UINT>(cascade_dsv.size());
    desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    require(device->CreateTexture2D(&desc, nullptr, &texture), "Create shadow cascades");
    for (UINT i = 0; i < desc.ArraySize; ++i) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
        dsv.Format = DXGI_FORMAT_D32_FLOAT;
        dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsv.Texture2DArray.FirstArraySlice = i;
        dsv.Texture2DArray.ArraySize = 1;
        require(device->CreateDepthStencilView(texture.Get(), &dsv, &cascade_dsv[i]),
                "Create shadow cascade DSV");
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srv.Texture2DArray.MipLevels = 1;
    srv.Texture2DArray.ArraySize = desc.ArraySize;
    require(device->CreateShaderResourceView(texture.Get(), &srv, &cascade_view),
            "Create shadow cascade SRV");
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

void StaticMap::Impl::render_shadow(ID3D11DeviceContext* context, const XMFLOAT4X4& matrix,
                                    ID3D11DepthStencilView* target, unsigned size, float seconds,
                                    const BoundingBox* casters)
{
    FrameConstants constants{};
    constants.view_projection = matrix;
    constants.lighting_params[1] = seconds;
    context->UpdateSubresource(shadow_frame.Get(), 0, nullptr, &constants, 0, 0);
    ID3D11Buffer* frame_buffer = shadow_frame.Get();
    context->VSSetConstantBuffers(0, 1, &frame_buffer);
    context->PSSetConstantBuffers(0, 1, &frame_buffer);
    {
        const DoorConstants identity;
        context->UpdateSubresource(door_constants.Get(), 0, nullptr, &identity, 0, 0);
        ID3D11Buffer* door_buffer = door_constants.Get();
        context->VSSetConstantBuffers(4, 1, &door_buffer);
    }
    context->OMSetRenderTargets(0, nullptr, target);
    context->ClearDepthStencilView(target, D3D11_CLEAR_DEPTH, 1, 0);
    viewport(context, size, size);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(layout.Get());
    ID3D11Buffer* vertices = vb.Get();
    constexpr UINT stride = sizeof(Geometry::Vertex);
    constexpr UINT offset = 0;
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    context->VSSetShader(vs.Get(), nullptr, 0);
    context->OMSetBlendState(blend[0].Get(), nullptr, UINT_MAX);
    context->OMSetDepthStencilState(depth[0].Get(), 0);
    unsigned previous_mask = UINT_MAX;
    ID3D11PixelShader* active_shader = nullptr;
    ID3D11RasterizerState* active_raster = nullptr;
    context->PSSetShader(nullptr, nullptr, 0);
    static const bool depth_stream = render_ab::enabled("depth_stream", true);
    static const bool cull_casters = render_ab::enabled("caster_cull", true);
    // Solid casters read positions only. Cutouts keep the full vertex for their alpha test.
    for (unsigned group = 0; group < (depth_stream ? 2u : 1u); ++group) {
        if (depth_stream) {
            group == 0 ? bind_depth_stream(context) : bind_full_stream(context);
        }
        for (unsigned i = 0; i < batches.size(); ++i) {
            if (casters && cull_casters && !casters->Intersects(cascade_batch_bounds[i])) {
                continue;
            }
            const auto material = material_index(i);
            const auto& state = materials[material];
            if (!state.cast_shadow || (depth_stream && state.mask != (group == 1))) {
                continue;
            }
            if (state.mask && material != previous_mask) {
                previous_mask = material;
                ID3D11Buffer* value = state.constants.Get();
                context->PSSetConstantBuffers(1, 1, &value);
                context->PSSetShaderResources(0, 1, state.views.data());
                context->PSSetSamplers(0, 1, state.samplers.data());
            }
            // Three.js renders the opposite face of single sided materials into shadow maps.
            auto* rasterizer = state.two_sided ? raster[0][1].Get() : shadow_cull.Get();
            if (active_raster != rasterizer) {
                context->RSSetState(rasterizer);
                active_raster = rasterizer;
            }
            auto* shader = state.mask ? shadow_ps.Get() : nullptr;
            if (active_shader != shader) {
                context->PSSetShader(shader, nullptr, 0);
                active_shader = shader;
            }
            context->DrawIndexed(batches[i].count, batches[i].start, 0);
        }
    }
    context->OMSetRenderTargets(0, nullptr, nullptr);
}

void StaticMap::Impl::create_vfx(const assets::Pack& pack)
{
    const auto vs_code = compile("map_vfx_vs", "vs_5_0");
    const auto ps_code = compile("map_vfx_ps", "ps_5_0");
    require(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
                                      nullptr, &vfx_vs), "Create map VFX vertex shader");
    require(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
                                     nullptr, &vfx_ps), "Create map VFX pixel shader");
    using V = MapVfxSystem::Vertex;
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(V, position)},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(V, uv)},
    };
    require(device->CreateInputLayout(elements, ARRAYSIZE(elements), vs_code->GetBufferPointer(),
                                      vs_code->GetBufferSize(), &vfx_layout), "Create map VFX layout");
    vfx_vb = make_buffer(device.Get(), D3D11_BIND_VERTEX_BUFFER,
                         vfx->vertices.size() * sizeof(V), vfx->vertices.data());
    vfx_ib = make_buffer(device.Get(), D3D11_BIND_INDEX_BUFFER,
                         vfx->indices.size() * sizeof(unsigned), vfx->indices.data());
    vfx_constants = make_buffer(device.Get(), D3D11_BIND_CONSTANT_BUFFER, sizeof(VfxConstants));
    for (const auto& emitter : vfx->emitters) {
        std::array<ID3D11ShaderResourceView*, 2> views{};
        for (std::size_t i = 0; i < emitter.data.layers.size(); ++i) {
            const auto& name = emitter.data.layers[i].texture;
            if (name.empty()) {
                continue;
            }
            auto& view = vfx_textures[name];
            if (!view) {
                const auto* texture = find_image(pack, name);
                if (!texture) {
                    throw std::runtime_error("Missing packed map VFX image " + name);
                }
                view = upload(device.Get(), *texture, false);
            }
            views[i] = view.Get();
        }
        vfx_views.push_back(views);
    }
}

void StaticMap::Impl::draw_vfx(ID3D11DeviceContext* context, ID3D11RenderTargetView* output,
                               const Float4& projection, float density)
{
    if (vfx->draws.empty()) {
        return;
    }
    context->OMSetRenderTargets(1, &output, target.read_only_dsv.Get());
    viewport(context, target.width, target.height);
    context->OMSetBlendState(blend[1].Get(), nullptr, UINT_MAX);
    context->OMSetDepthStencilState(depth[1].Get(), 0);
    context->RSSetState(raster[0][1].Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(vfx_layout.Get());
    ID3D11Buffer* vertices = vfx_vb.Get();
    constexpr UINT stride = sizeof(MapVfxSystem::Vertex);
    constexpr UINT offset = 0;
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->IASetIndexBuffer(vfx_ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    context->VSSetShader(vfx_vs.Get(), nullptr, 0);
    context->PSSetShader(vfx_ps.Get(), nullptr, 0);
    ID3D11Buffer* frame_buffer = frame.Get();
    ID3D11Buffer* effect_buffer = vfx_constants.Get();
    context->VSSetConstantBuffers(0, 1, &frame_buffer);
    context->PSSetConstantBuffers(0, 1, &frame_buffer);
    context->VSSetConstantBuffers(2, 1, &effect_buffer);
    context->PSSetConstantBuffers(2, 1, &effect_buffer);
    context->PSSetSamplers(6, 1, &linear_wrap);
    ID3D11ShaderResourceView* depth_srv = target.depth_view.Get();
    const unsigned depth_slot = target.samples > 1 ? 16 : 15;
    context->PSSetShaderResources(depth_slot, 1, &depth_srv);
    unsigned previous = UINT_MAX;
    for (const auto& draw : vfx->draws) {
        const auto& emitter = vfx->emitters[draw.emitter];
        const auto& data = emitter.data;
        const bool card = data.mesh.empty() && !data.sprite;
        const float life = card ? 0.0f : draw.age / data.lifetime;
        auto size = data.size;
        if (data.sprite) {
            for (auto& axis : size) {
                axis *= 1 + (data.grow - 1) * life;
            }
        }
        VfxConstants constants{extend(draw.position, life),
                               extend(size, card ? 1.0f : data.sprite ? 2.0f : 0.0f), data.color,
                               {data.displacement, data.frequency, data.depth_fade,
                                vfx_views[draw.emitter][1] ? 1.0f : 0.0f},
                               {}, projection};
        if (card) {
            constants.tint[3] *= std::min(1.0f, density);
        }
        for (std::size_t i = 0; i < data.layers.size(); ++i) {
            const auto& layer = data.layers[i];
            constants.layers[i] = {layer.scale[0], layer.scale[1], layer.speed[0], layer.speed[1]};
        }
        if (previous != draw.emitter) {
            previous = draw.emitter;
            context->PSSetShaderResources(0, 2, vfx_views[draw.emitter].data());
        }
        context->UpdateSubresource(vfx_constants.Get(), 0, nullptr, &constants, 0, 0);
        context->DrawIndexed(emitter.count, emitter.start, 0);
    }
    depth_srv = nullptr;
    context->PSSetShaderResources(depth_slot, 1, &depth_srv);
}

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

ID3D11Texture2D* StaticMap::world_depth() const
{
    return impl_->target.depth.Get();
}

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
                            const MapEnvironment& environment, const MapVideo& video, bool use_pvs,
                            int extra_batch, const MapOpaquePass& opaque,
                            const agents::GroundShadows* agent_shadows,
                            MapGpuProfiler* profiler)
{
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
    const bool intermediate = w != width || h != height || (video.samples > 1 && output_samples == 1);
    const bool draw_effects = video.map_vfx && video.map_vfx_density > 0 && !m.vfx->emitters.empty();
    m.target.reset(m.device.Get(), w, h, intermediate ? video.samples : output_samples,
                   intermediate, draw_effects);
    ID3D11RenderTargetView* render_target = m.target.rtv ? m.target.rtv.Get() : output;
    const Float4 clear = extend(environment.sky, 1);

    const auto direction = map_forward(camera.yaw, camera.pitch);
    const auto forward = XMVectorSet(direction[0], direction[1], direction[2], 0);
    const auto eye = XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1);
    const auto up = XMVectorSet(0, 1, 0, 0);
    const auto view = camera_view_matrix(camera);
    const auto tan_y = std::tan(camera.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const auto projection = XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2, aspect, camera_near, map_camera_far);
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
    if (m.fastreflex) {
        for (unsigned i = 0; i < fastreflex_suns.size(); ++i) {
            const auto& sun = fastreflex_suns[i];
            XMFLOAT4 direction;
            XMStoreFloat4(&direction, XMVector3Normalize(XMVectorSet(sun[0], sun[1], sun[2], 0)));
            constants.arena_suns[i] = {direction.x, direction.y, direction.z, 0};
        }
        constants.arena_footprints = fastreflex_footprints;
    }
    constants.fog = clear;
    constants.fog[3] = environment.fog ? 1.0f : 0.0f;
    constants.fog_params = {environment.fog_near, environment.fog_far, 0, 0};
    if (m.lighting.fog_density > 0) {
        const auto& c = m.lighting.fog_color;
        constants.fog = extend(c, constants.fog[3]);
        constants.fog_params = {m.lighting.fog_start, environment.fog_far,
                                 m.lighting.fog_density, m.lighting.fog_opacity};
    }
    if (const auto& f = m.sky.fog; f.density > 0) {
        // FExponentialHeightFogSceneInfo: density and falloff are per cm / 1000.
        constexpr float cm = .01f;
        constants.fog = extend(f.inscattering, constants.fog[3]);
        constants.height_fog = {f.height * cm, f.height_falloff * .1f, f.start * cm, f.cutoff * cm};
        constants.height_fog_directional = extend(f.directional, f.directional_exponent);
        constants.height_fog_extra = {f.directional_start * cm, 1 - f.max_opacity, f.density * .1f, 1};
    }
    const auto right = XMVector3Normalize(XMVector3Cross(forward, up));
    const auto camera_up = XMVector3Cross(right, forward);
    XMFLOAT4 v;
    // The last components turn a clip space w into a depth, see clip_position in the shader.
    XMStoreFloat4(&v, right * (tan_y * aspect));
    constants.camera_right = {v.x, v.y, v.z, -XMVectorGetZ(projection.r[2])};
    XMStoreFloat4(&v, camera_up * tan_y);
    constants.camera_up = {v.x, v.y, v.z, XMVectorGetZ(projection.r[3])};
    constants.camera_forward = extend(direction);
    select_local_lights(constants, m.lighting, camera.eye, video.point_lamps,
                        video.spot_lamps);
    ShadowConstants shadow{};
    shadow.shadow_matrix = m.shadow_matrix;
    shadow.sun_direction = constants.sun_direction;
    const auto shadow_resolution = m.fastreflex ? cascade_size : shadow_size;
    shadow.shadow_params = {m.fastreflex ? arena_shadow_bias : shadow_bias,
                            m.fastreflex ? arena_normal_bias : shadow_normal_bias,
                            1.0f / shadow_resolution, video.shadows ? 1.0f : 0.0f};
    ID3D11ShaderResourceView* shadow_views[2]{};
    context->PSSetShaderResources(10, 2, shadow_views);
    const float seconds = video.map_vfx
        ? (video.vfx_seconds >= 0 ? video.vfx_seconds : std::chrono::duration<float>(
            std::chrono::steady_clock::now() - m.start).count())
        : 0.0f;
    constants.lighting_params[1] = seconds;
    if (video.shadows && (!m.shadow_ready || (m.visual_enabled && m.animated_cutouts))) {
        if (profiler) profiler->begin_pass(context, MapPass::full_shadow);
        m.render_shadow(context, m.shadow_matrix, m.shadow_dsv.Get(), shadow_resolution, seconds);
        if (profiler) profiler->end_pass(context);
        if (m.fastreflex) {
            if (!m.cascade_view) m.create_cascades();
            for (unsigned i = 0; i < m.arena_shadow_matrices.size(); ++i) {
                if (profiler) profiler->begin_pass(context, static_cast<MapPass>(
                    static_cast<unsigned>(MapPass::cascade0) + i));
                m.render_shadow(context, m.arena_shadow_matrices[i], m.cascade_dsv[i].Get(),
                                cascade_size, seconds);
                if (profiler) profiler->end_pass(context);
                ++stats.shadow_passes;
            }
        }
        m.shadow_ready = true;
        ++stats.shadow_passes;
    }
    if (video.shadows && m.fastreflex) {
        shadow.cascade_matrices = m.arena_shadow_matrices;
        shadow_views[1] = m.cascade_view.Get();
    } else if (video.shadows && video.shadow_cascades) {
        if (!m.cascade_view) {
            m.create_cascades();
        }
        const auto& dir = constants.sun_direction;
        const auto sun = XMVector3Normalize(XMVectorSet(dir[0], dir[1], dir[2], 0));
        const auto light = shadow_light_view(sun);
        if (m.cascade_sun != m.lighting.sun.direction) {
            m.cascade_sun = m.lighting.sun.direction;
            m.reset_cascades();
            m.cascade_batch_bounds.resize(m.batches.size());
            for (std::size_t i = 0; i < m.batches.size(); ++i) {
                m.batches[i].box.Transform(m.cascade_batch_bounds[i], light);
            }
        }
        for (unsigned i = 0; i < cascade_splits.size(); ++i) {
            auto cascade = fit_shadow_cascade(i, view, projection, light, m.map_bounds);
            const bool cache = i + 1 == cascade_splits.size() && video.cache_far_shadow &&
                               !(m.visual_enabled && m.animated_cutouts);
            if (i + 1 == cascade_splits.size() && !cache) {
                m.far_cascade.reset();
            }
            constexpr float max_eye_shift = 1;
            const auto cached_eye = XMVectorSet(m.far_eye[0], m.far_eye[1], m.far_eye[2], 1);
            const bool reuse = cache && m.far_cascade &&
                XMVectorGetX(XMVector3LengthSq(eye - cached_eye)) <= max_eye_shift * max_eye_shift &&
                m.far_cascade->casters.Contains(cascade.casters) == CONTAINS;
            // Static casters and an identical fit give identical depth, so skip the redraw.
            // The fit snaps to texels and changes whenever the camera moves or turns.
            const auto& drawn = m.drawn_cascades[i];
            static const bool allow_reuse = render_ab::enabled("cascade_reuse", true);
            const bool unchanged = allow_reuse && !cache &&
                !(m.visual_enabled && m.animated_cutouts) && drawn && std::memcmp(&drawn->matrix, &cascade.matrix, sizeof cascade.matrix) == 0;
            if (reuse) {
                cascade = *m.far_cascade;
            } else if (!unchanged) {
                if (cache) {
                    // Extra coverage keeps the cached depth and its matrix valid after small turns.
                    cascade = fit_shadow_cascade(i, view, projection, light, m.map_bounds, 4);
                    m.far_cascade = cascade;
                    m.far_eye = camera.eye;
                }
                if (profiler) {
                    static_assert(static_cast<unsigned>(MapPass::cascade0) + 3 ==
                                  static_cast<unsigned>(MapPass::map_draw),
                        "Profiler cascade passes assume three cascades");
                    profiler->begin_pass(context, static_cast<MapPass>(
                        static_cast<unsigned>(MapPass::cascade0) + i));
                }
                m.drawn_cascades[i] = cascade;
                m.render_shadow(context, cascade.matrix, m.cascade_dsv[i].Get(), cascade_size,
                                seconds, &cascade.casters);
                if (profiler) profiler->end_pass(context);
                ++stats.shadow_passes;
            }
            if (static std::FILE* trace = [] { const char* path = std::getenv("AIMVAL_SHADOW_TRACE"); return path ? std::fopen(path, "w") : nullptr; }()) {
                static unsigned frame_counter = 0;
                if (i == 0) ++frame_counter;
                std::fprintf(trace, "shadowtrace %u c%u %s eye %.3f %.3f %.3f ctr %.3f %.3f %.3f ext %.3f %.3f %.3f m30 %.4f %.4f %.4f\n",
                    frame_counter, i, reuse ? "reuse" : unchanged ? "same" : "draw", eye.m128_f32[0], eye.m128_f32[1], eye.m128_f32[2],
                    cascade.casters.Center.x, cascade.casters.Center.y, cascade.casters.Center.z,
                    cascade.casters.Extents.x, cascade.casters.Extents.y, cascade.casters.Extents.z,
                    cascade.matrix._41, cascade.matrix._42, cascade.matrix._43);
            }
            shadow.cascade_matrices[i] = cascade.matrix;
            shadow.cascade_splits[i] = cascade_splits[i];
            shadow.cascade_blends[i] = cascade_blend_start(i);
        }
        shadow.cascade_splits[3] = 1.0f / cascade_size;
        shadow_views[1] = m.cascade_view.Get();
    }
    shadow_views[0] = m.shadow_view.Get();
    context->UpdateSubresource(m.shadow_constants.Get(), 0, nullptr, &shadow, 0, 0);
    constants.lighting_params[0] = m.valorant_lighting ? 1.0f : 0.0f;
    // openVaim 1.5.0 map-style-v1 (app/site/local/map-style.mjs:11): flat
    // samples only the 1x1 mip; alpha-tested and blended surfaces keep detail.
    constants.lighting_params[2] = video.flat_textures ? 1.0f : 0.0f;
    const float peak_tint = std::max({m.sky.tint[0], m.sky.tint[1], m.sky.tint[2]});
    constants.sky_params = {
        m.sky.projection == SkyProjection::hemisphere ? 1.0f : 0.0f,
        m.sky.yaw_degrees * (std::numbers::pi_v<float> / 180.0f),
        m.sky.v_horizon,
        peak_tint > 1.0f ? 1.0f : 0.0f,
    };
    constants.sky_tint = extend(m.sky.tint, 0.0f);
    ID3D11ShaderResourceView* agent_view = nullptr;
    if (agent_shadows) {
        constants.ground_shadows = agent_shadows->parameters();
        if (constants.ground_shadows.count) {
            agent_view = agent_shadows->view();
        }
    }
    context->PSSetShaderResources(14, 1, &agent_view);
    context->UpdateSubresource(m.frame.Get(), 0, nullptr, &constants, 0, 0);

    ID3D11Buffer* frame = m.frame.Get();
    context->VSSetConstantBuffers(0, 1, &frame);
    context->PSSetConstantBuffers(0, 1, &frame);
    ID3D11Buffer* door_buffer = m.door_constants.Get();
    context->VSSetConstantBuffers(4, 1, &door_buffer);
    ID3D11Buffer* sun_shadow = m.shadow_constants.Get();
    context->PSSetConstantBuffers(3, 1, &sun_shadow);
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
                if (pose.rotate) {
                    const float cx = pose.center[0], cy = pose.center[1], cz = pose.center[2];
                    const auto matrix = XMMatrixTranslation(-cx, -cy, -cz)
                        * XMMatrixRotationY(pose.angle * pose.progress)
                        * XMMatrixTranslation(cx, cy, cz);
                    XMStoreFloat4x4(&data.world, matrix);
                } else {
                    const float dx = batch.box.Center.x - pose.center[0];
                    const float dz = batch.box.Center.z - pose.center[2];
                    const float direction = dx * pose.slide[0] + dz * pose.slide[1] < 0 ? -1.f : 1.f;
                    const float amount = direction * pose.progress;
                    XMStoreFloat4x4(&data.world, XMMatrixTranslation(pose.slide[0] * amount, 0,
                                                                     pose.slide[1] * amount));
                }
                data.params[0] = 1;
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
    const auto mask = use_pvs ? m.pvs->mask(camera.eye) : std::span<const unsigned char>{};
    // The bake stores one mask per x,z column and repeats it on every y layer, and only the
    // reachable floor of a column was sampled, so the mask cannot describe a surface the eye
    // stands on or looks across at its own height (an A site scaffold deck, a canopy, a
    // hologram shell). Draw anything within two cells of the eye.
    const float near_radius = m.pvs ? m.pvs->cell() * 2 : 0.f;
    const auto near_eye = [&](const BoundingBox& box) {
        return box_gap_squared(box, eye) <= near_radius * near_radius;
    };
    unsigned previous = UINT_MAX;
    const auto draw_batch = [&](unsigned i, bool depth_only) {
        const auto material = m.material_index(i);
        const auto& state = m.materials[material];
        if (material != previous) {
            previous = material;
            ID3D11Buffer* value = state.constants.Get();
            context->PSSetConstantBuffers(1, 1, &value);
            const auto& views = m.valorant_lighting ? state.valorant_views : state.views;
            const auto& filters = m.valorant_lighting ? state.valorant_samplers : state.samplers;
            context->PSSetShaderResources(0, static_cast<UINT>(views.size()), views.data());
            ID3D11ShaderResourceView* ao_view = state.ao ? state.ao : m.ao_white.Get();
            context->PSSetShaderResources(17, 1, &ao_view);
            context->PSSetShaderResources(18, 1, &state.overlay_view);
            context->PSSetSamplers(0, static_cast<UINT>(filters.size()), filters.data());
            context->RSSetState(m.raster[state.raster][state.two_sided].Get());
            auto* shader = depth_only ? (state.mask ? m.shadow_ps.Get() : nullptr)
                                      : (state.mask ? m.cutout_ps.Get() : m.ps.Get());
            context->PSSetShader(shader, nullptr, 0);
            context->OMSetBlendState(m.blend[state.blend].Get(), nullptr, UINT_MAX);
            context->OMSetDepthStencilState(m.depth[state.blend != 0].Get(), 0);
        }
        const auto& batch = m.batches[i];
        apply_door(i);
        context->DrawIndexed(batch.count, batch.start, 0);
        if (!depth_only) {
            ++stats.drawn;
            stats.triangles += batch.count / 3;
            if (!recorded_seen.empty() && !recorded_seen[i]) {
                recorded_seen[i] = true;
                recorded.push_back(i);
            }
        }
    };
    static const bool depth_stream = render_ab::enabled("depth_stream", true);
    static const bool depth_lean = depth_stream || render_ab::enabled("depth_lean", false);
    // Solid depth draws need no material textures or samplers, only the raster state.
    const auto draw_solid_depth = [&] {
        context->PSSetShader(nullptr, nullptr, 0);
        context->OMSetBlendState(m.blend[0].Get(), nullptr, UINT_MAX);
        context->OMSetDepthStencilState(m.depth[0].Get(), 0);
        ID3D11RasterizerState* active = nullptr;
        for (const auto index : m.visible_opaque) {
            const auto& state = m.materials[m.material_index(index)];
            if (state.mask) {
                continue;
            }
            auto* raster = m.raster[state.raster][state.two_sided].Get();
            if (raster != active) {
                context->RSSetState(raster);
                active = raster;
            }
            apply_door(index);
            context->DrawIndexed(m.batches[index].count, m.batches[index].start, 0);
        }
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
        if (m.frozen_batches.size() != m.batches.size()) {
            m.frozen_batches.clear();
            m.frozen_batches.reserve(m.batches.size());
            for (unsigned i = 0; i < m.batches.size(); ++i) {
                m.frozen_batches.push_back(freeze_visibility_batch(m.batches[i],
                    m.materials[m.draw_materials[i]], m.materials[m.visual_materials[i]]));
            }
            m.visibility.reserve(m.batches.size());
        }
        VisibilityCamera vis_camera{frustum, eye3, {direction[0], direction[1], direction[2]}};
        render_mt::VisibilityInput<std::uint64_t, BoundingBox, VisibilityCamera> input{
            ++m.visibility_frame, m.frozen_batches, mask, vis_camera, near_radius, extra_batch,
            m.visual_enabled, false, nullptr, {},
            tiny_cull ? std::span<std::uint8_t>(m.tiny_hidden) : std::span<std::uint8_t>{},
            tiny_scale};
        const auto& result = m.visibility.parallel(*m.jobs, input, NativeVisibilityOps{});
        if (result.complete && result.key == m.visibility_frame) {
            m.visible_opaque.assign(result.opaque.begin(), result.opaque.end());
            m.transparent.assign(result.transparent.begin(), result.transparent.end());
            stats.pvs_hidden = static_cast<unsigned>(result.counts.pvs_hidden);
            stats.frustum_hidden = static_cast<unsigned>(result.counts.frustum_hidden);
            stats.tiny_hidden = static_cast<unsigned>(result.counts.tiny_hidden);
            stats.near_eye = static_cast<unsigned>(result.counts.near_eye);
            classified = true;
        }
    }
    for (unsigned i = 0; !classified && i < m.batches.size(); ++i) {
        const auto& batch = m.batches[i];
        const bool forced = static_cast<int>(i) == extra_batch;
        const bool visible = Pvs::visible(mask, batch.pvs_bits) || forced;
        if (!visible && !near_eye(batch.box)) {
            ++stats.pvs_hidden;
        } else if (!frustum.Intersects(batch.box)) {
            ++stats.frustum_hidden;
        } else if (tiny_cull && !forced && render_mt::update_tiny_hidden(
                       m.tiny_hidden[i], tiny_screen_pixels(batch.box, eye3, tiny_scale))) {
            ++stats.tiny_hidden;
        } else if (m.materials[m.material_index(i)].blend) {
            const auto distance = XMVector3Dot(XMLoadFloat3(&batch.box.Center) - eye, forward);
            m.transparent.emplace_back(XMVectorGetX(distance), i);
            if (!visible) {
                ++stats.near_eye;
            }
        } else {
            m.visible_opaque.push_back(i);
            if (!visible) {
                ++stats.near_eye;
            }
        }
    }
    if (profiler) profiler->begin_pass(context, MapPass::map_draw);
    context->OMSetRenderTargets(1, &render_target, m.target.dsv.Get());
    viewport(context, w, h);
    context->ClearRenderTargetView(render_target, clear.data());
    context->ClearDepthStencilView(m.target.dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    if (profiler) profiler->begin_pass(context, MapPass::map_sky);
    if (video.skybox && m.sky_texture) {
        m.fullscreen(context, m.sky_ps.Get(), m.sky_texture.Get());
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
    } else {
        for (const auto index : m.visible_opaque) {
            if (prepass && !m.materials[m.material_index(index)].mask) {
                draw_batch(index, true);
            }
        }
    }
    if (profiler) profiler->end_pass(context);
    previous = UINT_MAX;
    context->OMSetRenderTargets(1, &render_target, m.target.dsv.Get());
    if (profiler) profiler->begin_pass(context, MapPass::map_lit);
    for (const auto index : m.visible_opaque) {
        draw_batch(index, false);
    }
    if (profiler) profiler->end_pass(context);
    if (profiler) profiler->begin_pass(context, MapPass::map_blend);
    // Stable transparent order: draw lower depth layers first and the highest biased decal
    // layers last, with far to near distance only breaking ties inside one depth state. Sorting
    // by camera distance alone let overlapping decals change blend order while looking around.
    const auto bias_of = [&](unsigned index) {
        return m.materials[m.material_index(index)].bias;
    };
    std::ranges::sort(m.transparent, [&](const auto& a, const auto& b) {
        const auto bias_a = bias_of(a.second);
        const auto bias_b = bias_of(b.second);
        if (bias_a != bias_b) {
            return bias_a < bias_b;
        }
        if (a.first != b.first) {
            return a.first > b.first;
        }
        return a.second < b.second;
    });
    for (const auto& [distance, index] : m.transparent) {
        draw_batch(index, false);
    }
    if (profiler) profiler->end_pass(context);
    if (profiler) profiler->end_pass(context);
    if (profiler) profiler->begin_pass(context, MapPass::map_post);
    if (opaque) {
        opaque(render_target, m.target.dsv.Get(), w, h);
    }
    if (draw_effects) {
        XMFLOAT4X4 depth_projection;
        XMStoreFloat4x4(&depth_projection, projection);
        m.vfx->update(seconds, video.map_vfx_density, camera.eye, direction);
        m.draw_vfx(context, render_target, {depth_projection._33, depth_projection._43,
                                           static_cast<float>(m.target.samples), 0},
                   video.map_vfx_density);
    }
    ID3D11ShaderResourceView* unbind[5]{};
    context->PSSetShaderResources(10, 5, unbind);
    sun_shadow = nullptr;
    context->PSSetConstantBuffers(3, 1, &sun_shadow);

    if (m.target.rtv) {
        context->OMSetRenderTargets(1, &output, nullptr);
        if (m.target.resolved) {
            context->ResolveSubresource(m.target.resolved.Get(), 0, m.target.color.Get(), 0,
                                        color_format);
        }
        viewport(context, width, height);
        if (m.valorant_lighting) {
            context->PSSetSamplers(5, 1, &m.linear_clamp);
        }
        m.fullscreen(context, m.copy_ps.Get(), m.target.color_view.Get());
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
            const char* fallback = batch.atlas < 0 ? "unassociated_or_unlit_legacy" :
                static_cast<std::size_t>(batch.atlas) >= m.probe_atlases.size() ? "atlas_index_out_of_range" :
                m.probe_atlases[batch.atlas].fallback_reason;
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

ViewmodelLighting StaticMap::viewmodel_lighting(const MapCamera& camera,
                                                const MapEnvironment& environment,
                                                const MapVideo& video) const
{
    const auto& m = *impl_;
    ViewmodelLighting result;
    result.valid = true;
    const auto view = camera_view_matrix(camera);
    const auto to_view_vec = [&](const Float3& v, bool point) {
        const auto vec = XMVectorSet(v[0], v[1], v[2], point ? 1.0f : 0.0f);
        const auto out = point ? XMVector3TransformCoord(vec, view)
                               : XMVector3Normalize(XMVector3TransformNormal(vec, view));
        XMFLOAT3 stored;
        XMStoreFloat3(&stored, out);
        return Float3{stored.x, stored.y, stored.z};
    };
    result.sun_direction = to_view_vec(m.lighting.sun.direction, false);
    result.sun_color = scaled3(m.lighting.sun.color, m.lighting.sun.intensity * environment.key);
    result.sky_color = scaled3(m.lighting.sky.color, m.lighting.sky.intensity * environment.ambient);
    result.sky_up = to_view_vec({0.0f, 1.0f, 0.0f}, false);
    XMFLOAT4X4 inv_view{};
    XMStoreFloat4x4(&inv_view, XMMatrixInverse(nullptr, view));
    std::copy_n(&inv_view.m[0][0], 16, result.view_to_world.begin());
    std::copy_n(&m.shadow_matrix.m[0][0], 16, result.shadow_matrix.begin());
    result.shadow_params = m.fastreflex
        ? Float3{arena_shadow_bias, arena_normal_bias, 1.0f / cascade_size}
        : Float3{shadow_bias, shadow_normal_bias, 1.0f / shadow_size};
    if (video.shadows && m.shadow_ready) {
        result.shadow_view = m.shadow_view.Get();
        result.shadow_sampler = m.shadow_sampler.Get();
    }
    std::array<const Light*, 4> nearby{};
    result.local_count = collect_local_lights(m.lighting, camera.eye, nearby,
        std::min(video.point_lamps, 4u), video.spot_lamps > 0);
    for (unsigned i = 0; i < result.local_count; ++i) {
        const auto* light = nearby[i];
        auto& dst = result.locals[i];
        dst.position = to_view_vec(light->position, true);
        dst.inv_radius2 = 1.0f / (light->radius * light->radius);
        dst.color = scaled3(light->color, std::min(12.0f, light->intensity * .03f));
        dst.outer_cos = light->outer;
        dst.direction = to_view_vec(light->direction, false);
        dst.inner_cos = light->inner;
    }
    if (!m.cached_ambient || m.cached_ambient_eye != camera.eye) {
        ViewmodelLighting ambient;
        // Preserve the original probe for the explicitly excluded skin and rollback.
        m.sample_probe(camera.eye, ambient);
        ambient.spatial_ambient = m.sample_spatial(camera.eye);
        m.cached_ambient_eye = camera.eye;
        m.cached_ambient = ambient;
    }
    const auto& ambient = *m.cached_ambient;
    result.ambient_valid = ambient.ambient_valid;
    result.ambient_irradiance = ambient.ambient_irradiance;
    result.ambient_sh = ambient.ambient_sh;
    result.ambient_l0 = ambient.ambient_l0;
    result.spatial_ambient = ambient.spatial_ambient;
    return result;
}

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
    };

    [[nodiscard]] bool collect_slot(ID3D11DeviceContext* context, Slot& slot, bool wait)
    {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        const auto flags = static_cast<unsigned>(D3D11_ASYNC_GETDATA_DONOTFLUSH);
        HRESULT status;
        // The run flushes before a waiting collect, so spinning on the submitted work cannot
        // deadlock. Never block while a frame is being recorded.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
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
        require(status, "Read map GPU disjoint query");
        slot.pending = false;
        const auto stamp = [&](unsigned index, UINT64& value) {
            for (;;) {
                const auto read = context->GetData(slot.stamps[index].Get(), &value,
                                                   sizeof(value), flags);
                if (read != S_FALSE) {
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
    // Open passes, innermost last. An ignored begin_pass pushes -1 so its end_pass pops it.
    std::array<int, 4> pass_stack{};
    unsigned pass_depth{};
    bool detail{};
    unsigned skipped_frames{};
    unsigned disjoint_frames{};
    unsigned begun_frames{};
    unsigned recorded_frames{};
    unsigned wait_failures{};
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
    m.recording = -1;
    m.pass_depth = 0;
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
    if (m.pass_depth >= m.pass_stack.size()) {
        return;
    }
    if (index >= map_pass_count || slot.marks[index] != 0 ||
        (index >= map_first_detail_pass && !m.detail)) {
        m.pass_stack[m.pass_depth++] = -1;
        return;
    }
    slot.marks[index] = 1;
    m.pass_stack[m.pass_depth++] = static_cast<int>(index);
    context->End(slot.stamps[2 + 2 * index].Get());
}

void MapGpuProfiler::set_detail(bool enabled) { impl_->detail = enabled; }

void MapGpuProfiler::end_pass(ID3D11DeviceContext* context)
{
    auto& m = *impl_;
    if (m.recording < 0 || m.pass_depth == 0) {
        return;
    }
    const auto active = m.pass_stack[--m.pass_depth];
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
    for (auto& slot : m.slots) {
        if (!slot.pending) {
            continue;
        }
        const auto before = m.samples_recorded;
        if (m.collect_slot(context, slot, wait)) {
            added += m.samples_recorded - before;
        }
    }
    return added;
}

void MapGpuProfiler::reset(ID3D11DeviceContext* context)
{
    auto& m = *impl_;
    for (;;) {
        bool pending = false;
        for (const auto& slot : m.slots) {
            pending = pending || slot.pending;
        }
        if (!pending) {
            break;
        }
        (void)m.collect_slot(context, *std::ranges::find_if(m.slots,
            [](const Impl::Slot& slot) { return slot.pending; }), true);
    }
    m.samples.clear();
    m.samples_recorded = 0;
    m.skipped_frames = 0;
    m.disjoint_frames = 0;
    m.begun_frames = 0;
    m.recorded_frames = 0;
    m.wait_failures = 0;
    m.next_slot = 0;
    m.recording = -1;
    m.pass_depth = 0;
}

const std::vector<MapPassSample>& MapGpuProfiler::samples() const { return impl_->samples; }
unsigned MapGpuProfiler::skipped_frames() const { return impl_->skipped_frames; }
unsigned MapGpuProfiler::disjoint_frames() const { return impl_->disjoint_frames; }
unsigned MapGpuProfiler::begun_frames() const { return impl_->begun_frames; }
unsigned MapGpuProfiler::recorded_frames() const { return impl_->recorded_frames; }
unsigned MapGpuProfiler::wait_failures() const { return impl_->wait_failures; }

}
