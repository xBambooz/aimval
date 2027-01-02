#include "crosshair.hpp"

#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/render/d3d11_renderer.hpp"

#include "shader_bytecode.hpp"
#include <climits>
#include <nlohmann/json.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace av {
namespace {
using nlohmann::json;
using Microsoft::WRL::ComPtr;
using Rgba = std::array<float, 4>;

constexpr std::array palette{0xffffff, 0x00ff00, 0x7fff00, 0xdfff00,
                            0xffff00, 0x00ffff, 0xff00ff, 0xff0000};

Rgba color(int index, std::string_view value, float alpha)
{
    int rgb = 0xffffff;
    if (index >= 0 && index < static_cast<int>(palette.size())) {
        rgb = palette[index];
    } else if (index == 8 && value.size() == 7 && value.starts_with('#')) {
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data() + 1, end, rgb, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end || rgb < 0) {
            rgb = 0xffffff;
        }
    }
    return {static_cast<float>((rgb >> 16) & 255) / 255,
            static_cast<float>((rgb >> 8) & 255) / 255,
            static_cast<float>(rgb & 255) / 255, alpha};
}

float setting(const json& json, const std::string& key, float fallback, float limit)
{
    const auto value = json.value(key, fallback);
    return std::isfinite(value) ? std::clamp(value, 0.f, limit) : fallback;
}

void rect(std::vector<CrosshairRect>& out, float x, float y, float w, float h, Rgba color)
{
    if (w > 0 && h > 0 && color[3] > 0) {
        out.push_back({{x, y, x + w, y + h}, color});
    }
}

void dot(std::vector<CrosshairRect>& out, float thickness, float stretch, Rgba color)
{
    const float x = std::round(thickness * stretch);
    const float y = std::round(thickness);
    rect(out, -std::floor(x * .5f), -std::floor(y * .5f), x, y, color);
}

// port: app/site/next/js/BiMsX6Xn.js:4221 (T0, R0) @f74986c
void lines(std::vector<CrosshairRect>& out, float thickness, float horizontal, float vertical,
           float offset, float stretch, float fade, Rgba rgba)
{
    const float h = std::round(thickness);
    const float w = std::round(thickness * stretch);
    const float lx = std::round(horizontal * stretch);
    const float ly = std::round(vertical);
    const float x = -std::floor(w * .5f);
    const float y = -std::floor(h * .5f);
    const float cx = x + w * .5f;
    const float cy = y + h * .5f;
    const auto snap = [](float value, float center) {
        const float fraction = center - std::floor(center);
        return std::floor(value - fraction + .55f) + fraction;
    };
    const float dx = snap(offset * stretch, cx);
    const float dy = snap(offset, cy);
    rect(out, cx - dx - lx, y, lx, h, rgba);
    rect(out, cx + dx, y, lx, h, rgba);
    auto top = rgba;
    top[3] *= 1 - fade;
    rect(out, x, cy - dy - ly, w, ly, top);
    rect(out, x, cy + dy, w, ly, rgba);
    if (offset < .5f && offset * stretch < .5f) {
        rect(out, cx - dx, cy - dy, 2 * dx, 2 * dy, rgba);
    }
}

void require(HRESULT status, const char* action)
{
    if (FAILED(status)) {
        throw std::runtime_error(std::string(action) + " (" + std::to_string(status) + ")");
    }
}

ShaderBlob compile(const char* entry, const char* profile)
{
    static ShaderBytecode bytecode = ShaderBytecode::from_library("crosshair");
    return bytecode.get(entry, profile);
}

struct Constants {
    std::array<std::array<float, 4>, 64> bounds{};
    std::array<Rgba, 64> colors{};
    std::array<float, 2> center{};
    float scope{};
    float stretch{};
    unsigned count{};
    unsigned textured{};
    float spread_radius{};
    float scope_dot{};
    unsigned scope_style{};
    unsigned quads{};
    std::array<float, 2> pixel_to_clip{};
};

}

// port: app/site/next/js/BiMsX6Xn.js:44 (rx, Va, PU, n5) @f74986c
std::vector<CrosshairRect> crosshair_rects(const json& profile, const CrosshairInput& input)
{
    std::vector<CrosshairRect> parts;
    const float stretch = std::clamp(input.stretch, .25f, 4.f);
    const bool advanced = profile.value("advancedOptions", false);
    if (input.scope > 0) {
        const auto sniper = advanced ? profile : json::object();
        if (sniper.value("sniperCenterDot", true) &&
            setting(sniper, "sniperDotThickness", 1, 4) > 0) {
            rect(parts, 0, 0, 1, 1,
                color(sniper.value("sniperColorIndex", 7), sniper.value("sniperColor",
                    sniper.value("sniperCustomColor", "#ffffff")),
                    setting(sniper, "sniperDotOpacity", .75f, 1) *
                    input.scope * input.scope * (3 - 2 * input.scope)));
        }
        return parts;
    }
    if (input.spectating && !profile.value("showSpectatedCrosshair", true)) {
        return parts;
    }
    if (input.shotgun && !profile.value("primaryOnShotguns", false) && !input.ads) {
        return parts;
    }
    const auto& cfg = input.ads && advanced && !profile.value("adsUsePrimary", true) &&
        profile.contains("ads") ? profile.at("ads") : profile;
    const auto rgba = color(cfg.value("colorIndex", 0),
        cfg.value("color", cfg.value("customColor", "#ffffff")), 1);
    const bool show_dot = cfg.value("centerDot", false);
    const float dot_size = setting(cfg, "centerDotThickness", 2, 6);
    const float dot_opacity = setting(cfg, "centerDotOpacity", 1, 1);
    for (const std::string name : {"inner", "outer"}) {
        const bool inner = name == "inner";
        if (!cfg.value(name + "Lines", true)) {
            continue;
        }
        const float max_length = inner ? 20.f : 10.f;
        const float length = setting(cfg, name + "Length", inner ? 6.f : 2.f, max_length);
        const float vertical = cfg.value(name + "VerticalSeparate", false)
            ? setting(cfg, name + "VerticalLength", length, max_length) : length;
        const float thickness = setting(cfg, name + "Thickness", 2, 10);
        auto ink = rgba;
        ink[3] = setting(cfg, name + "Opacity", inner ? .8f : .35f, 1);
        const float movement = cfg.value(name + "MovementError", !inner)
            ? input.movement_error_px * setting(cfg, name + "MovementErrorScale", 1, 3) : 0;
        const float firing = cfg.value(name + "FiringError", true)
            ? input.firing_error_px * setting(cfg, name + "FiringErrorScale", 1, 3) : 0;
        const float fixed = setting(cfg, name + "Offset", inner ? 3.f : 10.f, inner ? 20.f : 40.f);
        const float offset = std::max(0.f, fixed + movement + firing +
            (cfg.value("overrideErrorOffset", false) ? 0 : input.spread_px));
        const float fade = inner && profile.value("fadeWithFiringError", true)
            ? std::clamp(input.fade, 0.f, 1.f) : 0;
        lines(parts, thickness, length, vertical, offset, stretch, fade, ink);
    }
    std::vector<CrosshairRect> center;
    if (show_dot) {
        auto ink = rgba;
        ink[3] = dot_opacity;
        dot(center, dot_size, stretch, ink);
    }
    if (!cfg.value("outlines", true)) {
        parts.insert(parts.end(), center.begin(), center.end());
        return parts;
    }
    const auto edge = std::round(setting(cfg, "outlineThickness", 1, 6));
    const auto opacity = setting(cfg, "outlineOpacity", .5f, 1);
    const auto outline = [&](const CrosshairRect& part, CrosshairLayer layer) {
        const auto& b = part.bounds;
        return CrosshairRect{{b[0] - edge, b[1] - edge, b[2] + edge, b[3] + edge},
                             {0, 0, 0, part.color[3] * opacity}, layer};
    };
    std::vector<CrosshairRect> result;
    result.reserve((parts.size() + center.size()) * 2);
    for (const auto& part : parts) {
        result.push_back(outline(part, CrosshairLayer::line_outline));
    }
    result.insert(result.end(), parts.begin(), parts.end());
    // The dot and its outline sit on top of the lines as their own layer.
    for (const auto& part : center) {
        result.push_back(outline(part, CrosshairLayer::plain));
        result.push_back(part);
    }
    return result;
}

std::vector<CrosshairRect> crosshair_draw_rects(const json& profile, const CrosshairInput& input)
{
    auto parts = crosshair_rects(profile, input);
    const auto line_count = static_cast<std::size_t>(std::ranges::count(
        parts, CrosshairLayer::line_outline, &CrosshairRect::layer));
    if (line_count == 0) {
        return parts;
    }

    // Coverage and paint are constant between consecutive rectangle edges.
    std::array<std::vector<float>, 2> edges;
    for (const auto& part : parts) {
        for (std::size_t axis = 0; axis < edges.size(); ++axis) {
            edges[axis].push_back(part.bounds[axis]);
            edges[axis].push_back(part.bounds[axis + 2]);
        }
    }
    for (auto& axis : edges) {
        std::ranges::sort(axis);
        axis.erase(std::unique(axis.begin(), axis.end()), axis.end());
    }

    std::vector<CrosshairRect> draw;
    for (std::size_t y = 1; y < edges[1].size(); ++y) {
        const float top = edges[1][y - 1];
        for (std::size_t x = 1; x < edges[0].size(); ++x) {
            const float left = edges[0][x - 1];
            const auto within = [&](const CrosshairRect& part) {
                const auto& b = part.bounds;
                return left >= b[0] && left < b[2] && top >= b[1] && top < b[3];
            };
            Rgba paint{};
            const auto over = [&](const Rgba& front) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    paint[channel] = paint[channel] * (1 - front[3]) + front[channel] * front[3];
                }
                paint[3] = paint[3] * (1 - front[3]) + front[3];
            };
            float under = 0;
            float across = 0;
            for (std::size_t i = 0; i < line_count; ++i) {
                if (within(parts[i])) {
                    under = std::max(under, parts[i].color[3]);
                    if (!within(parts[line_count + i])) {
                        across = std::max(across, parts[i].color[3]);
                    }
                }
            }
            paint[3] = under;
            bool filled = false;
            for (std::size_t i = line_count; i < 2 * line_count; ++i) {
                if (within(parts[i])) {
                    over(parts[i].color);
                    filled = true;
                }
            }
            const auto dot_outline = 2 * line_count;
            if (filled && dot_outline < parts.size() && within(parts[dot_outline])) {
                // Under the dot outline, a neighboring line's outline covers the fill.
                over({0, 0, 0, across});
            }
            for (std::size_t i = dot_outline; i < parts.size(); ++i) {
                if (within(parts[i])) {
                    over(parts[i].color);
                }
            }
            if (paint[3] == 0) {
                continue;
            }
            for (std::size_t channel = 0; channel < 3; ++channel) {
                paint[channel] /= paint[3];
            }
            const float right = edges[0][x];
            const float bottom = edges[1][y];
            if (!draw.empty() && draw.back().bounds[1] == top &&
                draw.back().bounds[2] == left && draw.back().color == paint) {
                draw.back().bounds[2] = right;
            } else {
                draw.push_back({{left, top, right, bottom}, paint});
            }
        }
    }
    return draw;
}

bool sniper_scope(std::wstring_view id)
{
    return id == L"marshal" || id == L"outlaw" || id == L"operator" ||
        id == L"rogue-operator" || id == L"warden" || id == L"tourdeforce";
}

struct Crosshair::Impl {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11ShaderResourceView> housing;
    ComPtr<ID3D11ShaderResourceView> warden_housing;
    ComPtr<ID3D11ShaderResourceView> tourdeforce_housing;
    ComPtr<ID3D11SamplerState> sampler;
};

Crosshair::Crosshair(ID3D11Device* device, const std::filesystem::path& root, bool scope_texture)
    : impl_(std::make_unique<Impl>())
{
    auto& gpu = *impl_;
    const auto vs = compile("vs_main", "vs_5_0");
    const auto ps = compile("ps_main", "ps_5_0");
    require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                       &gpu.vs), "Create crosshair vertex shader");
    require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr,
                                      &gpu.ps), "Create crosshair pixel shader");
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(Constants);
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    require(device->CreateBuffer(&buffer, nullptr, &gpu.constants), "Create crosshair constants");
    D3D11_BLEND_DESC blend{};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require(device->CreateBlendState(&blend, &gpu.blend), "Create crosshair blending");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = raster.ScissorEnable = true;
    require(device->CreateRasterizerState(&raster, &gpu.raster), "Create crosshair rasterizer");

    if (!scope_texture) {
        return;
    }
    const auto layers = FileLayers::from_content(root);
    const auto upload_scope = [&](const char* relative, const char* label)
        -> ComPtr<ID3D11ShaderResourceView> {
        const auto file = layers.resolve(relative);
        if (!file) {
            return {};
        }
        const auto bytes = assets::read_asset_bytes(*file);
        const auto decoded = assets::decode_image(
            bytes, file->filename().string(), assets::ImageUsage::color);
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
        require(device->CreateTexture2D(&texture, &data, &image),
                (std::string("Upload ") + label).c_str());
        ComPtr<ID3D11ShaderResourceView> view;
        require(device->CreateShaderResourceView(image.Get(), nullptr, &view),
                (std::string("Create ") + label + " view").c_str());
        return view;
    };
    gpu.housing = upload_scope("media/sniper-scope/reference.jpg", "scope housing");
    gpu.warden_housing = upload_scope("aim-ads/warden/overlay.png", "warden scope overlay");
    gpu.tourdeforce_housing = upload_scope("aim-ads/tour-de-force/overlay.png",
                                           "Tour de Force scope overlay");
    if (!gpu.housing && !gpu.warden_housing && !gpu.tourdeforce_housing) {
        return;
    }
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&sampler, &gpu.sampler), "Create scope sampler");
}

Crosshair::~Crosshair() = default;

void Crosshair::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                     unsigned width, unsigned height, const json& profile,
                     const CrosshairInput& input)
{
    if (!width || !height) {
        return;
    }
    // Upstream draws no crosshair hit marker: body and head feedback are the
    // separate hit-feedback pools plus the impact sprite (app/site/aim-audio/hit-feedback.mjs
    // and app/site/next/js/OkAdunfX.js:841 @ f74986c).
    const auto rects = crosshair_draw_rects(profile, input);
    const auto scope = std::clamp(input.scope, 0.f, 1.f);
    const float ring = input.shotgun && !input.ads && !profile.value("primaryOnShotguns", false)
        ? std::clamp(input.spread_px, 0.f, static_cast<float>(height)) : 0.f;
    if (rects.empty() && scope <= 0 && ring <= 0) {
        return;
    }
    auto& gpu = *impl_;
    Constants cb;
    cb.center = {static_cast<float>(width / 2), static_cast<float>(height / 2)};
    const auto& scope_srv = input.tourdeforce_scope ? gpu.tourdeforce_housing
        : input.warden_scope ? gpu.warden_housing : gpu.housing;
    cb.stretch = std::clamp(input.stretch, .25f, 4.f);
    cb.scope = scope;
    cb.pixel_to_clip = {2.f / width, -2.f / height};
    cb.textured = scope_srv ? 1 : 0;
    cb.scope_style = input.tourdeforce_scope ? 2 : input.warden_scope ? 1 : 0;
    cb.spread_radius = ring;
    if (scope > 0) {
        const auto sniper = profile.value("advancedOptions", false) ? profile : json::object();
        // port: app/site/next/js/Dc2Dm9E6.js:2 ($b) @f74986c
        cb.scope_dot = setting(sniper, "sniperDotThickness", 1, 4) * height * (6.f / 1080);
    }
    const D3D11_RECT bounds{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(gpu.blend.Get(), nullptr, UINT_MAX);
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetScissorRects(1, &bounds);
    context->RSSetState(gpu.raster.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(gpu.vs.Get(), nullptr, 0);
    context->PSSetShader(gpu.ps.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, gpu.constants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, gpu.constants.GetAddressOf());
    context->PSSetShaderResources(0, 1, scope_srv.GetAddressOf());
    context->PSSetSamplers(0, 1, gpu.sampler.GetAddressOf());
    if (scope > 0 || ring > 0) {
        cb.count = static_cast<unsigned>(rects.size());
        if (!rects.empty()) {
            cb.colors[0] = rects.front().color;
        }
        context->UpdateSubresource(gpu.constants.Get(), 0, nullptr, &cb, 0, 0);
        context->Draw(3, 0);
    } else {
        cb.quads = 1;
        for (std::size_t first = 0; first < rects.size(); first += cb.bounds.size()) {
            const auto count = std::min(cb.bounds.size(), rects.size() - first);
            for (std::size_t i = 0; i < count; ++i) {
                cb.bounds[i] = rects[first + i].bounds;
                cb.colors[i] = rects[first + i].color;
            }
            context->UpdateSubresource(gpu.constants.Get(), 0, nullptr, &cb, 0, 0);
            context->DrawInstanced(6, static_cast<UINT>(count), 0, 0);
        }
    }
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->RSSetState(nullptr);
}

}
