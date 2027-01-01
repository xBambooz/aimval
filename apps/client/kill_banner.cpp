#include "kill_banner.hpp"


#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "av/core/json.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace aimval {
namespace {

using Microsoft::WRL::ComPtr;

constexpr char shader[] = R"HLSL(
    cbuffer Banner : register(b0) {
        float4 rect;
        float4 tint;
        float opacity;
        float rotation;
        float dissolve;
        float shear;
        float4 uvRect;
        float gain;
        float maskSrgb;
        float retained;
        float unused;
    };
    Texture2D sprite : register(t0);
    Texture2D mask : register(t1);
    SamplerState spriteSampler : register(s0);

    float3 decode(float3 c) {
        return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0), 2.4);
    }

    float3 encode(float3 c) {
        return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(max(c, 0), 1 / 2.4) - 0.055;
    }

    float4 vs(uint id : SV_VertexID) : SV_Position {
        return float4(id == 2 ? 3 : -1, id == 1 ? -3 : 1, 0, 1);
    }

    float4 ps(float4 position : SV_Position) : SV_Target {
        // Rotate about the rect center; the inverse maps the pixel back into the sprite.
        float2 center = rect.xy + rect.zw * 0.5;
        float2 offset = position.xy - center;
        float cs = cos(rotation);
        float sn = sin(rotation);
        float2 local = float2(offset.x * cs + offset.y * sn, -offset.x * sn + offset.y * cs);
        local = (local - shear * local.yx) / (1 - shear * shear);
        float2 uv = (center + local - rect.xy) / rect.zw;
        if (any(uv < 0) || any(uv > 1)) {
            discard;
        }
        float4 color = sprite.Sample(spriteSampler, uvRect.xy + uv * uvRect.zw);
        float cover = color.a;
        // AnimatedUMG_Mat dissolve: the mask's dark texels vanish first as dissolve rises.
        if (dissolve > 0) {
            float3 shade = mask.Sample(spriteSampler, uv).rgb;
            cover *= saturate((maskSrgb > 0 ? decode(shade) : shade).r + 1 - 2 * dissolve);
        }
        // AnimatedUMG_Mat also lifts the cover of what it holds (gain 1 outside of it).
        float alpha = saturate(cover * gain) * tint.a * opacity;
        // Tints are UE linear colors and the UI blends in linear light: the target view encodes.
        float3 rgb = decode(color.rgb) * tint.rgb;
        // A RetainerBox holds its content multiplied by its cover, in encoded values.
        if (retained > 0) {
            rgb = decode(encode(rgb) * color.a);
        }
        return float4(rgb, alpha);
    }
)HLSL";

void require(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(operation);
    }
}

// AnimatedUMG_Mat opacity: saturate(content alpha * dissolve mask / 0.7).
constexpr float material_gain = 1.f / .7f;

ComPtr<ID3DBlob> compile(const char* entry, const char* profile)
{
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> error;
    const auto hr = D3DCompile(shader, sizeof(shader) - 1, "kill banner", nullptr, nullptr,
                               entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &error);
    if (FAILED(hr) && error) {
        throw std::runtime_error(static_cast<const char*>(error->GetBufferPointer()));
    }
    require(hr, "Compile kill banner shader");
    return code;
}

std::array<float, 4> rgba(const std::array<float, 3>& color, float alpha = 1.f)
{
    return {color[0], color[1], color[2], alpha};
}

} // namespace

KillBanner::KillBanner(ID3D11Device* device, const std::filesystem::path& root)
    : device_(device), root_(root), layers_(av::FileLayers::upward(root))
{
    const auto fx_path = root / "data/render/hit-fx.json";
    std::error_code error;
    if (std::filesystem::is_regular_file(fx_path, error)) {
        const auto fx = av::read_json(fx_path);
        if (const auto it = fx.find("killBanner"); it != fx.end()) {
            const auto& banner = *it;
            directory_ = banner.value("directory", directory_);
            default_family_ = banner.value("defaultFamily", default_family_);
            height_fraction_ = std::clamp(banner.value("heightFraction", height_fraction_),
                                          .01f, 1.f);
            bottom_fraction_ = std::clamp(banner.value("bottomFraction", bottom_fraction_),
                                          0.f, .9f);
            max_live_ = std::max(1u, banner.value("maxLive", max_live_));
        }
    }
    // Material colors, layer tinting and widget animation timing.
    load_config(root);

    // registry.json names the banner family a skin family uses, e.g. Prelude to Chaos -> demonstone.
    const auto registry = root / "data/skins/registry.json";
    if (std::filesystem::is_regular_file(registry, error)) {
        const auto doc = av::read_json(registry);
        for (const auto& entry : doc.value("skins", nlohmann::json::array())) {
            const auto family = entry.value("family", std::string{});
            const auto banner = entry.value("killBanner", std::string{});
            if (!family.empty() && !banner.empty()) {
                skin_families_.emplace_back(family, banner);
            }
        }
    }

    const auto vs = compile("vs", "vs_5_0");
    const auto ps = compile("ps", "ps_5_0");
    require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                       &vs_), "Create kill banner vertex shader");
    require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr,
                                      &ps_), "Create kill banner pixel shader");
    const D3D11_BUFFER_DESC buffer{sizeof(Constants), D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&buffer, nullptr, &constants_), "Create kill banner constants");
    D3D11_BLEND_DESC blend{};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require(device->CreateBlendState(&blend, &blend_), "Create kill banner blending");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = raster.ScissorEnable = true;
    require(device->CreateRasterizerState(&raster, &raster_), "Create kill banner rasterizer");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&sampler, &sampler_), "Create kill banner sampler");

    families_.push_back(Family{default_family_});
    load(families_.front());
    available_ = !families_.front().tiers.empty();
    const auto dir = std::filesystem::path(directory_).string() + "/";
    add(dir + "shadow.png", shadow_);
    add(dir + default_family_ + "/ring_dissolve.png", ring_dissolve_);
    for (auto& [id, book] : flipbooks_) {
        add(dir + "fx/" + id + ".png", book.strip);
    }
}

void KillBanner::load_config(const std::filesystem::path& root)
{
    const auto path = root / "data/ui/killbanner.json";
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
        return;
    }
    const auto doc = av::read_json(path);
    directory_ = doc.value("directory", directory_);
    default_family_ = doc.value("defaultFamily", default_family_);
    height_fraction_ = std::clamp(doc.value("heightFraction", height_fraction_), .01f, 1.f);
    bottom_fraction_ = std::clamp(doc.value("bottomFraction", bottom_fraction_), 0.f, .9f);
    max_live_ = std::max(1u, doc.value("maxLive", max_live_));

    if (const auto it = doc.find("layerOrder");
        it != doc.end() && it->is_array()) {
        std::vector<std::string> order;
        for (const auto& layer : *it) {
            if (layer.is_string()) {
                order.push_back(layer.get<std::string>());
            }
        }
        if (!order.empty()) {
            layer_order_ = std::move(order);
        }
    }

    if (const auto it = doc.find("layout"); it != doc.end() && it->is_object()) {
        const auto& layout = *it;
        pip_radius_fraction_ = std::max(0.f, layout.value("pipRadiusFraction", pip_radius_fraction_));
        headshot_size_ = std::clamp(layout.value("headshotSize", headshot_size_), 1.f, 256.f);
        headshot_offset_ = layout.value("headshotOffset", headshot_offset_);
        pip_count_ = std::clamp(layout.value("pipCount", pip_count_), 1u, 8u);
    }

    if (const auto it = doc.find("timing"); it != doc.end() && it->is_object()) {
        const auto& timing = *it;
        intro_seconds_ = std::clamp(timing.value("introSeconds", intro_seconds_), .05, 10.);
        fade_start_ = std::clamp(timing.value("fadeStart", fade_start_), 0., intro_seconds_);
        fade_seconds_ = std::clamp(timing.value("fadeSeconds", fade_seconds_), .01, 5.);
        slide_start_ = std::clamp(timing.value("slideStart", slide_start_), 0., 2.);
        slide_seconds_ = std::clamp(timing.value("slideSeconds", slide_seconds_), .001, 2.);
        slide_offset_ = std::max(0.f, timing.value("slideOffset", slide_offset_));
        wheel_fade_start_ = std::clamp(timing.value("wheelFadeStart", wheel_fade_start_), 0., 2.);
        wheel_fade_seconds_ = std::clamp(timing.value("wheelFadeSeconds", wheel_fade_seconds_),
                                         .001, 2.);
        wheel_scale_from_ = std::max(0.f, timing.value("wheelScaleFrom", wheel_scale_from_));
        emblem_squash_seconds_ = std::clamp(
            timing.value("emblemSquashSeconds", emblem_squash_seconds_), .001, .5);
        emblem_squash_min_at_ = std::clamp(
            timing.value("emblemSquashMinAt", emblem_squash_min_at_), 0., emblem_squash_seconds_);
        emblem_squash_scale_ = std::max(0.f,
            timing.value("emblemSquashScale", emblem_squash_scale_));
        headshot_flicker_seconds_ = std::clamp(
            timing.value("headshotFlickerSeconds", headshot_flicker_seconds_), .01, 5.);
        headshot_scale_seconds_ = std::clamp(
            timing.value("headshotScaleSeconds", headshot_scale_seconds_), .001, 2.);
        headshot_scale_from_ = std::max(0.f,
            timing.value("headshotScaleFrom", headshot_scale_from_));
        if (const auto bounce = timing.find("badgeBounce");
            bounce != timing.end() && bounce->is_array()) {
            std::vector<float> values;
            for (const auto& value : *bounce) {
                if (value.is_number()) {
                    values.push_back(value.get<float>());
                }
            }
            if (values.size() >= 2) {
                badge_bounce_ = std::move(values);
            }
        }
        badge_bounce_interval_ = std::clamp(
            timing.value("badgeBounceInterval", badge_bounce_interval_), .01, 1.);
        flicker_interval_ = std::clamp(timing.value("flickerInterval", flicker_interval_), .01, 2.);
        flicker_seconds_ = std::clamp(timing.value("flickerSeconds", flicker_seconds_), .01, 5.);
    }

    // Flipbook timing from the PaperFlipbook exports; strips come from bake-killbanner-fx.py.
    if (const auto it = doc.find("fx"); it != doc.end() && it->is_object()) {
        shadow_size_ = std::max(1.f, it->value("shadowSize", shadow_size_));
        if (const auto books = it->find("flipbooks");
            books != it->end() && books->is_object()) {
            for (const auto& [id, value] : books->items()) {
                if (!value.is_object()) {
                    continue;
                }
                Flipbook book;
                book.frames = std::max(1u, value.value("frames", book.frames));
                book.fps = std::max(1., value.value("fps", book.fps));
                book.lead = std::max(0, value.value("lead", book.lead));
                book.run = std::max(1, value.value("run", book.run));
                if (const auto size = value.find("size");
                    size != value.end() && size->is_array() && size->size() >= 2) {
                    book.width = (*size)[0].get<float>();
                    book.height = (*size)[1].get<float>();
                }
                book.offset_y = value.value("offsetY", book.offset_y);
                flipbooks_[id] = std::move(book);
            }
        }
    }

    if (const auto it = doc.find("families"); it != doc.end() && it->is_object()) {
        for (const auto& [id, value] : it->items()) {
            if (!value.is_object()) {
                continue;
            }
            Config config;
            if (const auto color = value.find("primaryColor");
                color != value.end() && color->is_array() && color->size() >= 3) {
                config.primary = {(*color)[0].get<float>(), (*color)[1].get<float>(),
                                  (*color)[2].get<float>()};
            }
            config.headshot = value.value("headshot", config.headshot);
            config.pip_radius_fraction = value.value("pipRadiusFraction",
                                                     config.pip_radius_fraction);
            configs_[id] = config;
        }
    }

    if (const auto it = doc.find("skinBanners"); it != doc.end() && it->is_object()) {
        for (const auto& [skin, banner] : it->items()) {
            if (banner.is_string() && !banner.get<std::string>().empty()) {
                skin_families_.emplace_back(skin, banner.get<std::string>());
            }
        }
    }
}

KillBanner::Config KillBanner::config_for(std::string_view id) const
{
    if (const auto it = configs_.find(std::string(id)); it != configs_.end()) {
        return it->second;
    }
    if (const auto it = configs_.find(default_family_); it != configs_.end()) {
        return it->second;
    }
    return {};
}

bool KillBanner::add(const std::filesystem::path& file, Sprite& sprite)
{
    const auto resolved = layers_.resolve(file);
    if (!resolved) {
        return false;
    }
    const auto bytes = av::assets::read_asset_bytes(*resolved);
    const auto decoded = av::assets::decode_image(bytes, resolved->filename().string(),
                                                  av::assets::ImageUsage::color);
    const auto& mip = decoded.mips.front();
    upload(std::as_bytes(std::span(mip.bytes)), mip.width, mip.height, sprite);
    return true;
}

void KillBanner::upload(std::span<const std::byte> rgba, unsigned width, unsigned height,
                        Sprite& sprite)
{
    D3D11_TEXTURE2D_DESC texture{};
    texture.Width = width;
    texture.Height = height;
    texture.ArraySize = texture.MipLevels = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    texture.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA data{rgba.data(), width * 4, 0};
    ComPtr<ID3D11Texture2D> image;
    require(device_->CreateTexture2D(&texture, &data, &image), "Upload kill banner texture");
    require(device_->CreateShaderResourceView(image.Get(), nullptr, &sprite.view),
            "Create kill banner view");
    sprite.width = width;
    sprite.height = height;
}

bool KillBanner::add_first(const std::filesystem::path& first,
                           const std::filesystem::path& second, Sprite& sprite)
{
    return add(first, sprite) || add(second, sprite);
}

void KillBanner::load(Family& family)
{
    if (family.loaded) {
        return;
    }
    family.loaded = true;
    if (!family.local) family.config = config_for(family.id);
    const auto folder = std::filesystem::path(directory_).string() + "/" + family.id;
    const auto fallback = std::filesystem::path(directory_).string() + "/" + default_family_;
    for (unsigned tier = 1; tier <= (family.local ? 10u : 5u); ++tier) {
        Sprite sprite;
        add(folder + "/kill" + std::to_string(tier) + ".png", sprite);
        if (!sprite.view && tier == 1) {
            add(folder + "/emblem.png", sprite);
        }
        if (!sprite.view) {
            break;
        }
        family.tiers.push_back(std::move(sprite));
    }
    add_first(folder + "/frame.png", fallback + "/frame.png", family.frame);
    // SetBrushFromTexture only matches the size of a new texture, so the shared ring and pips
    // keep the sizes set in the widgets.
    const auto add_part = [&](const std::string& name, Sprite& sprite, unsigned size) {
        if (folder != fallback && add(folder + name, sprite)) return true;
        if (add(fallback + name, sprite)) sprite.width = sprite.height = size;
        return false;
    };
    if (!family.hide_ring) add_part("/ring.png", family.ring, 180);
    const bool own_pip = add_part("/pip.png", family.pip, 64);
    // A family with only one pip picture uses it for both states.
    if (own_pip && !add(folder + "/pip_hover.png", family.pip_hover)) family.pip_hover = family.pip;
    if (!own_pip) add_part("/pip_hover.png", family.pip_hover, 64);
    if (!family.hide_frame_dissolve)
        add_first(folder + "/frame_dissolve.png", fallback + "/frame_dissolve.png",
                  family.frame_dissolve);
    if (!family.hide_badge_dissolve)
        add_first(folder + "/badge_dissolve.png", fallback + "/badge_dissolve.png",
                  family.badge_dissolve);
    if (!family.hide_headshot &&
        !add(std::filesystem::path(directory_).string() + "/" + family.config.headshot,
             family.headshot)) {
        add_first(folder + "/headshot.png", fallback + "/headshot.png", family.headshot);
    }
}


unsigned KillBanner::family_for(std::string_view skin)
{
    auto id = default_family_;
    for (const auto& [family, banner] : skin_families_) {
        if (skin == family ||
            (skin.size() > family.size() && skin.starts_with(family) &&
             skin[family.size()] == '-')) {
            id = banner;
            break;
        }
    }
    for (unsigned index = 0; index < families_.size(); ++index) {
        if (!families_[index].local && families_[index].id == id) {
            return index;
        }
    }
    families_.push_back(Family{id});
    load(families_.back());
    if (families_.back().tiers.empty()) {
        // Unknown or unextracted family: fall back to the default icon set.
        return 0;
    }
    return static_cast<unsigned>(families_.size() - 1);
}

void KillBanner::draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                      unsigned width, unsigned height, std::span<const DrillKillEvent> kills,
                      double seconds, std::string_view skin)
{
    if (!available_) return;
    if (!width || !height) {
        return;
    }
    if (kill_banner_restart(last_seconds_, seconds, seen_kills_, kills.size())) {
        active_.clear();
        seen_kills_ = 0;
    }
    last_seconds_ = seconds;
    // Each frame carries the session's kill history, so enqueue only the unseen entries.
    const auto first_new = first_unseen_kill(seen_kills_, kills.size());
    if (first_new < kills.size()) {
        for (const auto& kill : kills.subspan(first_new)) {
            const auto family = family_for(kill.skin.empty() ? skin : std::string_view(kill.skin));
            if (active_.size() >= max_live_) {
                active_.erase(active_.begin());
            }
            active_.push_back({family, kill.tier, kill.headshot, kill.seconds, kill.victim});
        }
    }
    // KillBanner_Base StartAnimation plays IntroAnimation at 0.3 speed from the fifth kill.
    const auto speed = [&](const Entry& entry) {
        return entry.tier >= ace_kills_ ? ace_speed_ : 1.;
    };
    std::erase_if(active_, [&](const Entry& entry) {
        auto end = intro_seconds_;
        return (seconds - entry.born) * speed(entry) >= end;
    });
    if (active_.empty()) {
        return;
    }
    // The UI blends in linear light: draw through an sRGB view of the target.
    ComPtr<ID3D11Resource> surface;
    target->GetResource(&surface);
    const CD3D11_RENDER_TARGET_VIEW_DESC linear_desc(D3D11_RTV_DIMENSION_TEXTURE2D,
                                                    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    ComPtr<ID3D11RenderTargetView> linear;
    require(device_->CreateRenderTargetView(surface.Get(), &linear_desc, &linear),
            "Create kill banner target view");
    const auto white = std::array<float, 4>{1, 1, 1, 1};
    const auto ramp = [](double t, double from, double length) {
        return static_cast<float>(std::clamp((t - from) / length, 0., 1.));
    };
    for (const auto& entry : active_) {
        const auto& family = families_[entry.family];
        const auto& config = family.config;
        const auto& tiers = family.tiers.empty() ? families_.front().tiers : family.tiers;
        if (tiers.empty()) continue;
        const auto index = std::min<std::size_t>(entry.tier ? entry.tier - 1 : 0, tiers.size() - 1);
        const bool own_emblem = entry.headshot && family.headshot_emblem.view;
        const auto* emblem = own_emblem ? &family.headshot_emblem : &tiers[index];
        const auto& sprite = *emblem;
        if (!sprite.view || !sprite.width || !sprite.height) {
            continue;
        }
        const auto rate = speed(entry);
        // age runs in real seconds (flipbooks, dissolves, spin); t is IntroAnimation time.
        const auto age = seconds - entry.born;
        const auto t = age * rate;
        const auto fx_age = age - fx_at_ / rate;
        const float opacity = 1.f - ramp(t, fade_start_, fade_seconds_);
        const float slide = slide_offset_ * (1.f - ramp(t, slide_start_, slide_seconds_));

        // KillBanner_Wheel: scale 1.1 to 1 and opacity 0 to 1 over 0.05 to 0.15, then back
        // to 1.1 and 0 over 1.9533 to 2.1033.
        const auto wheel_in = ramp(t, wheel_fade_start_, wheel_fade_seconds_);
        const auto wheel_out = ramp(t, wheel_out_start_, wheel_out_seconds_);
        const float wheel_scale = std::lerp(wheel_scale_from_, 1.f, wheel_in) +
                                  (wheel_scale_from_ - 1.f) * wheel_out;
        const float wheel_opacity = wheel_in * (1.f - wheel_out);

        float emblem_scale = 1.f;
        if (t < emblem_squash_seconds_) {
            if (t < emblem_squash_min_at_) {
                emblem_scale = std::lerp(1.f, emblem_squash_scale_,
                    static_cast<float>(t / emblem_squash_min_at_));
            } else {
                emblem_scale = std::lerp(emblem_squash_scale_, 1.f,
                    static_cast<float>((t - emblem_squash_min_at_) /
                        (emblem_squash_seconds_ - emblem_squash_min_at_)));
            }
        }
        // KillBadgeMaterial shrinks to 0.6 over 1.8033 to 1.9033 while it dissolves out.
        emblem_scale *= std::lerp(1.f, emblem_out_scale_,
                                  ramp(t, emblem_out_at_, emblem_out_seconds_));
        // HeadshotFlicker starts with TriggerFX and bounces the badge: 1.155, 1, 1.106, ...
        if (entry.headshot && fx_age >= 0 && badge_bounce_.size() >= 2 &&
            fx_age < badge_bounce_interval_ * static_cast<double>(badge_bounce_.size() - 1)) {
            const auto position = fx_age / badge_bounce_interval_;
            const auto key = std::min<std::size_t>(static_cast<std::size_t>(position),
                                                   badge_bounce_.size() - 2);
            const auto f = static_cast<float>(position - static_cast<double>(key));
            emblem_scale *= std::lerp(badge_bounce_[key], badge_bounce_[key + 1], f);
        }

        // UMG lays the banner out in a 256 unit tall space (FrameBG is 200x256).
        const auto unit = height_fraction_ * static_cast<float>(height) / 256.f;
        const auto base = 256.f * unit;
        const auto bottom = static_cast<float>(height) * (1.f - bottom_fraction_);
        const auto center_x = static_cast<float>(width) * .5f;
        const auto rest_y = bottom - base * .5f;
        // GlobalHolder drops in from -30 units over 0.05 to 0.1.
        const auto center_y = rest_y - slide * unit;

        const auto draw_at = [&](const Sprite& layer, float x, float y, float w, float h,
                                 SpriteDraw draw) {
            if (!layer.view || !layer.width || !layer.height) {
                return;
            }
            draw.rect = {x - w * .5f, y - h * .5f, w, h};
            draw_sprite(context, linear.Get(), width, height, layer, draw);
        };
        // SetBrushFromTexture(texture, bMatchSize): a part is as large as its own texture.
        const auto draw_native = [&](const Sprite& layer, float x, float y, float scale,
                                     SpriteDraw draw) {
            draw_at(layer, x, y, static_cast<float>(layer.width) * unit * scale,
                    static_cast<float>(layer.height) * unit * scale, draw);
        };
        const auto primary = rgba(config.primary);

        // Shadow sits outside GlobalHolder: no drop, 0 to 1 by 0.15, out over 1.8033 to 1.9033.
        draw_at(shadow_, center_x, rest_y, shadow_size_ * unit, shadow_size_ * unit,
                {.opacity = ramp(t, 0., shadow_in_seconds_) *
                            (1.f - ramp(t, emblem_out_at_, shadow_out_seconds_))});

        const auto play = [&](const Flipbook& book, float x, bool mirror) {
            const auto frame = flipbook_frame(fx_age, book.fps, book.lead,
                                              static_cast<int>(book.frames), book.run, book.hold);
            if (frame < 0) {
                return;
            }
            const auto step = 1.f / static_cast<float>(book.frames);
            const auto u = step * static_cast<float>(frame);
            draw_at(book.strip, center_x + x * unit, center_y + book.offset_y * unit,
                    book.width * unit, book.height * unit,
                    {.tint = primary, .opacity = opacity,
                     .uv = mirror ? std::array<float, 4>{u + step, 0, -step, 1}
                                  : std::array<float, 4>{u, 0, step, 1}});
        };
        const auto flipbook = [&](const std::string& id, float x, bool mirror) {
            if (const auto it = flipbooks_.find(id); it != flipbooks_.end())
                play(it->second, x, mirror);
        };
        // TriggerFX: Tier1FireEffect (FB_HeroFlame) on every kill, the mirrored KillBanner_FX
        // pair from the second kill (BaseT1, BaseT2 on the fourth, BaseT3 from the fifth) and
        // Tier2Sparks from the fifth, all tinted PrimaryColor behind the frame.
        flipbook("hero_flame", 0.f, false);
        const auto tier_fx = entry.tier >= ace_kills_ ? "tier3"
                           : entry.tier == 4         ? "tier2"
                           : entry.tier >= 2         ? "tier1"
                                                     : "";
        if (*tier_fx) {
            flipbook(tier_fx, -128.f, true);
            flipbook(tier_fx, 128.f, false);
        }
        if (entry.tier >= ace_kills_) {
            flipbook("large_sparks", 0.f, false);
        }

        // UMG overlay order: FrameBG, KillWheel (RingBG plus pips), then the emblem badge.
        // A PieSlice stacks the pip over a Radius tall spacer centered on the wheel,
        // so the pip center sits Radius / 2 from the wheel center.
        const auto pip_radius = base * config.pip_radius_fraction * .5f * wheel_scale;
        const auto pips = std::clamp(entry.tier, 1u, pip_count_);
        const auto spin = kill_wheel_spin(pips, age - spin_at_ / rate);

        // AnimatedMaterialWidget dissolves: FrameMaterial in over 0.3 s, KillBadgeMaterial in
        // over 0.02 s and out over 0.3 s from TriggerEmblemFadeout.
        const auto frame_dissolve = family.hide_frame_dissolve ? 0.f
            : 1.f - ramp(age, 0., frame_dissolve_in_);
        const auto badge_dissolve = family.hide_badge_dissolve ? 0.f
            : std::max(1.f - ramp(age, 0., badge_dissolve_in_),
                       ramp(age, emblem_out_at_ / rate, badge_dissolve_out_));

        const auto* frame = &family.frame;
        const auto& mark = family.headshot.view ? family.headshot
                                                 : families_.front().headshot;
        // HeadshotFlicker: the mark appears with it, shrinks from twice its size and ends red
        // while the emblem ends white, both on cubic keys.
        std::array<float, 4> mark_tint{1, 0, 0, 1};
        std::array<float, 4> emblem_tint = white;
        if (entry.headshot && fx_age >= 0) {
            const auto shade = headshot_shade(fx_age, flicker_interval_, flicker_seconds_);
            mark_tint = {1, shade, shade, 1};
            emblem_tint = {1, 1 - shade, 1 - shade, 1};
        }
        // HeadshotReticleHolder sits centered inside the emblem's own material widget.
        const auto mark_offset = family.headshot_offset.value_or(headshot_offset_);
        const auto mark_size = headshot_size_ * unit * emblem_scale *
            std::lerp(headshot_scale_from_, 1.f, ramp(fx_age, 0., headshot_scale_seconds_));

        for (const auto& layer : layer_order_) {
            if (layer == "frame") {
                // The frame is FrameMaterial's OverrideTexture, which skips the retainer.
                draw_native(*frame, center_x, center_y, 1.f,
                        {.opacity = opacity,
                         .mask = &family.frame_dissolve, .dissolve = frame_dissolve,
                         .gain = material_gain, .mask_srgb = true});
            } else if (layer == "ring") {
                draw_native(family.ring, center_x, center_y, wheel_scale,
                        {.tint = white,
                         .opacity = opacity * wheel_opacity,
                         .mask = &ring_dissolve_,
                         .dissolve = 1.f - ramp(fx_age, 0., ring_dissolve_in_),
                         .gain = material_gain, .mask_srgb = true, .retained = true});
            } else if (layer == "pips") {
                // KillBanner_PieSlice: State1_NotLit (Up at 0.3) until TriggerPieSliceFadeIn, then
                // State2_CurrentlyLit on every pip: white Up over hover in LightenColor(primary).
                const bool lit = fx_age >= 0;
                const auto pop = lit ? kill_pip_pop(fx_age) : KillPipPop{1, 1, 0, 0};
                const auto glow = rgba({std::lerp(1.f, primary[0], .25f),
                                        std::lerp(1.f, primary[1], .25f),
                                        std::lerp(1.f, primary[2], .25f)});
                const auto radius = pip_radius + pop.offset * unit * wheel_scale;
                for (const auto& slot : kill_pip_slots(pips, radius, spin)) {
                    const auto draw_pip = [&](const Sprite& sprite, std::array<float, 4> tint,
                                              float alpha) {
                        draw_at(sprite, center_x + slot.x, center_y + slot.y,
                                static_cast<float>(sprite.width) * unit * wheel_scale * pop.scale_x,
                                static_cast<float>(sprite.height) * unit * wheel_scale * pop.scale_y,
                                {.tint = tint, .opacity = opacity * wheel_opacity * alpha,
                                 .rotation = slot.rotation});
                    };
                    draw_pip(family.pip_hover, glow, pop.hover);
                    draw_pip(family.pip, white, lit ? 1.f : .3f);
                }
            } else if (layer == "emblem") {
                draw_native(sprite, center_x, center_y, emblem_scale,
                        {.tint = emblem_tint, .opacity = opacity,
                         .mask = &family.badge_dissolve, .dissolve = badge_dissolve,
                         .gain = material_gain, .retained = true});
            } else if (layer == "headshot" && entry.headshot && !family.hide_headshot &&
                       fx_age >= 0) {
                draw_at(mark, center_x + mark_offset[0] * unit * emblem_scale,
                        center_y + mark_offset[1] * unit * emblem_scale,
                        mark_size, mark_size,
                        {.tint = mark_tint, .opacity = opacity,
                         .mask = &family.badge_dissolve, .dissolve = badge_dissolve});
            }
        }
    }
    context->OMSetRenderTargets(1, &target, nullptr);
}

void KillBanner::draw_sprite(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                             unsigned width, unsigned height, const Sprite& sprite,
                             const SpriteDraw& draw)
{
    if (draw.opacity <= 0.f || (draw.mask && draw.dissolve >= 1.f)) {
        return;
    }
    const auto& rect = draw.rect;
    const auto rotation = draw.rotation;
    Constants constants{};
    constants.rect = rect;
    constants.tint = draw.tint;
    constants.opacity = draw.opacity;
    constants.rotation = rotation;
    constants.uv = draw.uv;
    constants.shear = draw.shear;
    constants.gain = draw.gain;
    constants.mask_srgb = draw.mask_srgb ? 1.f : 0.f;
    constants.retained = draw.retained ? 1.f : 0.f;
    const bool masked = draw.mask && draw.mask->view && draw.dissolve > 0.f;
    constants.dissolve = masked ? draw.dissolve : 0.f;
    // A rotated sprite can reach past its rect: scissor to the circle around it.
    const bool turned = rotation != 0.f || draw.shear != 0.f;
    const auto reach = std::hypot(rect[2], rect[3]) * .5f * (1.f + std::abs(draw.shear));
    const auto center_x = rect[0] + rect[2] * .5f;
    const auto center_y = rect[1] + rect[3] * .5f;
    D3D11_RECT bounds{static_cast<LONG>(std::floor(!turned ? rect[0] : center_x - reach)),
                      static_cast<LONG>(std::floor(!turned ? rect[1] : center_y - reach)),
                      static_cast<LONG>(std::ceil(!turned ? rect[0] + rect[2] : center_x + reach)),
                      static_cast<LONG>(std::ceil(!turned ? rect[1] + rect[3] : center_y + reach))};
    bounds.left = std::max<LONG>(0, bounds.left);
    bounds.top = std::max<LONG>(0, bounds.top);
    bounds.right = std::min<LONG>(static_cast<LONG>(width), bounds.right);
    bounds.bottom = std::min<LONG>(static_cast<LONG>(height), bounds.bottom);
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
        return;
    }
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(blend_.Get(), nullptr, UINT_MAX);
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetScissorRects(1, &bounds);
    context->RSSetState(raster_.Get());
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->PSSetShader(ps_.Get(), nullptr, 0);
    context->UpdateSubresource(constants_.Get(), 0, nullptr, &constants, 0, 0);
    context->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    ID3D11ShaderResourceView* views[]{sprite.view.Get(), masked ? draw.mask->view.Get() : nullptr};
    context->PSSetShaderResources(0, 2, views);
    context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none[]{nullptr, nullptr};
    context->PSSetShaderResources(0, 2, none);
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->RSSetState(nullptr);
}

} // namespace aimval
