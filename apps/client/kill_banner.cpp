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
        float padding;
        float4 uvRect;
    };
    Texture2D sprite : register(t0);
    Texture2D mask : register(t1);
    SamplerState spriteSampler : register(s0);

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
        float2 uv = (center + local - rect.xy) / rect.zw;
        if (any(uv < 0) || any(uv > 1)) {
            discard;
        }
        float4 color = sprite.Sample(spriteSampler, uvRect.xy + uv * uvRect.zw);
        float alpha = color.a * tint.a * opacity;
        // AnimatedUMG_Mat dissolve: the mask's dark texels vanish first as dissolve rises.
        if (dissolve > 0) {
            alpha *= saturate((mask.Sample(spriteSampler, uv).r + .1 - dissolve * 1.1) * 10);
        }
        // Tints are UE linear colors (PrimaryColor 0.063,1,0.521 shows as 47FFBF): multiply
        // in linear space and encode again for the UNORM target.
        float3 rgb = pow(pow(max(color.rgb, 0), 2.2) * tint.rgb, 1 / 2.2);
        return float4(rgb, alpha);
    }
)HLSL";

void require(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(operation);
    }
}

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
        frame_fraction_ = std::max(.01f, layout.value("frameFraction", frame_fraction_));
        ring_fraction_ = std::max(.01f, layout.value("ringFraction", ring_fraction_));
        emblem_width_fraction_ = std::max(.01f,
            layout.value("emblemWidthFraction", emblem_width_fraction_));
        emblem_height_fraction_ = std::max(.01f,
            layout.value("emblemHeightFraction", emblem_height_fraction_));
        pip_fraction_ = std::max(.01f, layout.value("pipFraction", pip_fraction_));
        pip_radius_fraction_ = std::max(0.f, layout.value("pipRadiusFraction", pip_radius_fraction_));
        headshot_scale_ = std::clamp(layout.value("headshotScale", headshot_scale_), .01f, 2.f);
        headshot_offset_x_ = layout.value("headshotOffsetX", headshot_offset_x_);
        headshot_offset_y_ = layout.value("headshotOffsetY", headshot_offset_y_);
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
            if (const auto layers = value.find("layers");
                layers != value.end() && layers->is_object()) {
                config.frame_primary = layers->value("frame", "primary") == "primary";
                config.ring_primary = layers->value("ring", "primary") == "primary";
                config.pip_primary = layers->value("pip", "texture") == "primary";
                config.emblem_primary = layers->value("emblem", "texture") == "primary";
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
    D3D11_TEXTURE2D_DESC texture{};
    texture.Width = mip.width;
    texture.Height = mip.height;
    texture.ArraySize = texture.MipLevels = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    texture.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA data{mip.bytes.data(), mip.width * 4, 0};
    ComPtr<ID3D11Texture2D> image;
    require(device_->CreateTexture2D(&texture, &data, &image), "Upload kill banner texture");
    require(device_->CreateShaderResourceView(image.Get(), nullptr, &sprite.view),
            "Create kill banner view");
    sprite.width = mip.width;
    sprite.height = mip.height;
    return true;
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
    family.config = config_for(family.id);
    const auto folder = std::filesystem::path(directory_).string() + "/" + family.id;
    const auto fallback = std::filesystem::path(directory_).string() + "/" + default_family_;
    for (unsigned tier = 1; tier <= 5; ++tier) {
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
    add_first(folder + "/ring.png", fallback + "/ring.png", family.ring);
    add_first(folder + "/pip.png", fallback + "/pip.png", family.pip);
    add_first(folder + "/frame_dissolve.png", fallback + "/frame_dissolve.png",
              family.frame_dissolve);
    add_first(folder + "/badge_dissolve.png", fallback + "/badge_dissolve.png",
              family.badge_dissolve);
    if (!add(std::filesystem::path(directory_).string() + "/" + family.config.headshot,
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
        if (families_[index].id == id) {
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
    if (!available_ || !width || !height) {
        return;
    }
    if (kill_banner_restart(last_seconds_, seconds, seen_kills_, kills.size())) {
        active_.clear();
        seen_kills_ = 0;
    }
    last_seconds_ = seconds;
    // The session lists every kill of the round each frame, so show only the new ones.
    const auto first_new = first_unseen_kill(seen_kills_, kills.size());
    if (first_new < kills.size()) {
        for (const auto& kill : kills.subspan(first_new)) {
            const auto family = family_for(kill.skin.empty() ? skin : std::string_view(kill.skin));
            if (active_.size() >= max_live_) {
                active_.erase(active_.begin());
            }
            active_.push_back({family, kill.tier, kill.headshot, seconds});
        }
    }
    // KillBanner_Base StartAnimation plays IntroAnimation at 0.3 speed from the fifth kill.
    const auto speed = [&](const Entry& entry) {
        return entry.tier >= ace_kills_ ? ace_speed_ : 1.;
    };
    std::erase_if(active_, [&](const Entry& entry) {
        return (seconds - entry.born) * speed(entry) >= intro_seconds_;
    });
    if (active_.empty()) {
        return;
    }
    const auto white = std::array<float, 4>{1, 1, 1, 1};
    const auto ramp = [](double t, double from, double length) {
        return static_cast<float>(std::clamp((t - from) / length, 0., 1.));
    };
    for (const auto& entry : active_) {
        const auto& family = families_[entry.family];
        const auto& config = family.config;
        const auto index = std::min<std::size_t>(entry.tier ? entry.tier - 1 : 0,
                                                 family.tiers.size() - 1);
        const auto& sprite = family.tiers[index];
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
            draw_sprite(context, target, width, height, layer, draw);
        };
        const auto aspect = [](const Sprite& layer) {
            return layer.height ? static_cast<float>(layer.width) /
                                      static_cast<float>(layer.height) : 1.f;
        };
        const auto primary = rgba(config.primary);

        // Shadow sits outside GlobalHolder: no drop, 0 to 1 by 0.15, out over 1.8033 to 1.9033.
        draw_at(shadow_, center_x, rest_y, shadow_size_ * unit, shadow_size_ * unit,
                {.opacity = ramp(t, 0., shadow_in_seconds_) *
                            (1.f - ramp(t, emblem_out_at_, shadow_out_seconds_))});

        const auto flipbook = [&](const std::string& id, float x, bool mirror) {
            const auto it = flipbooks_.find(id);
            if (it == flipbooks_.end()) {
                return;
            }
            const auto& book = it->second;
            const auto frame = flipbook_frame(fx_age, book.fps, book.lead,
                                              static_cast<int>(book.frames), book.run);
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
        const auto frame_height = base * frame_fraction_;
        const auto ring_height = base * ring_fraction_ * wheel_scale;
        const auto pip_height = base * pip_fraction_ * wheel_scale;
        const auto pip_width = pip_height * aspect(family.pip);
        // A PieSlice stacks the 64 unit pip over a Radius tall spacer centered on the wheel,
        // so the pip center sits Radius / 2 from the wheel center.
        const auto pip_radius = base * config.pip_radius_fraction * .5f * wheel_scale;
        const auto pips = std::clamp(entry.tier, 1u, pip_count_);
        const auto spin = kill_wheel_spin(pips, age - spin_at_ / rate);
        const auto emblem_height = base * emblem_height_fraction_ * emblem_scale;
        const auto emblem_width = base * emblem_width_fraction_ * emblem_scale;

        // AnimatedMaterialWidget dissolves: FrameMaterial in over 0.3 s, KillBadgeMaterial in
        // over 0.02 s and out over 0.3 s from TriggerEmblemFadeout.
        const auto frame_dissolve = 1.f - ramp(age, 0., frame_dissolve_in_);
        const auto badge_dissolve = std::max(1.f - ramp(age, 0., badge_dissolve_in_),
                                             ramp(age, emblem_out_at_ / rate, badge_dissolve_out_));

        const auto& mark = family.headshot.view ? family.headshot
                                                 : families_.front().headshot;
        float headshot_anim = 1.f;
        if (entry.headshot && age < headshot_scale_seconds_) {
            headshot_anim = std::lerp(headshot_scale_from_, 1.f,
                static_cast<float>(age / headshot_scale_seconds_));
        }
        std::array<float, 4> skull_tint = white;
        std::array<float, 4> emblem_tint = config.emblem_primary ? primary : white;
        if (entry.headshot && fx_age >= 0 && fx_age < flicker_seconds_) {
            const auto blink = static_cast<int>(fx_age / flicker_interval_) % 2;
            skull_tint = blink ? std::array<float, 4>{1, 0, 0, 1} : white;
            emblem_tint = blink ? white : std::array<float, 4>{1, 0, 0, 1};
        }
        const auto mark_size = base * headshot_scale_ * headshot_anim;
        // headshotOffsetY counts up from the banner bottom, so 1 sits at the emblem top.
        const auto mark_anchor = bottom - slide * unit - base * headshot_offset_y_;

        for (const auto& layer : layer_order_) {
            if (layer == "frame") {
                draw_at(family.frame, center_x, center_y, frame_height * aspect(family.frame),
                        frame_height,
                        {.tint = config.frame_primary ? primary : white, .opacity = opacity,
                         .mask = &family.frame_dissolve, .dissolve = frame_dissolve});
            } else if (layer == "ring") {
                draw_at(family.ring, center_x, center_y, ring_height * aspect(family.ring),
                        ring_height,
                        {.tint = config.ring_primary ? primary : white,
                         .opacity = opacity * wheel_opacity});
            } else if (layer == "pips") {
                // KillBanner_PieSlice: State1_NotLit (hover 0.2 gray at 0.9, opacity 0.3)
                // until TriggerPieSliceFadeIn, then State3_PreviouslyLit (hover PrimaryColor).
                const bool lit = t >= fx_at_;
                const auto tint = lit ? primary : std::array<float, 4>{.2f, .2f, .2f, .9f};
                for (const auto& slot : kill_pip_slots(pips, pip_radius, spin)) {
                    draw_at(family.pip, center_x + slot.x, center_y + slot.y, pip_width,
                            pip_height,
                            {.tint = tint,
                             .opacity = opacity * wheel_opacity * (lit ? 1.f : .3f),
                             .rotation = slot.rotation});
                }
            } else if (layer == "emblem") {
                draw_at(sprite, center_x, center_y, emblem_width, emblem_height,
                        {.tint = emblem_tint, .opacity = opacity,
                         .mask = &family.badge_dissolve, .dissolve = badge_dissolve});
            } else if (layer == "headshot" && entry.headshot) {
                draw_at(mark, center_x + base * headshot_offset_x_, mark_anchor - mark_size * .5f,
                        mark_size, mark_size,
                        {.tint = skull_tint, .opacity = opacity,
                         .mask = &family.badge_dissolve, .dissolve = badge_dissolve});
            }
        }
    }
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
    const bool masked = draw.mask && draw.mask->view && draw.dissolve > 0.f;
    constants.dissolve = masked ? draw.dissolve : 0.f;
    // A rotated sprite can reach past its rect: scissor to the circle around it.
    const auto reach = rotation == 0.f ? 0.f : std::hypot(rect[2], rect[3]) * .5f;
    const auto center_x = rect[0] + rect[2] * .5f;
    const auto center_y = rect[1] + rect[3] * .5f;
    D3D11_RECT bounds{static_cast<LONG>(std::floor(rotation == 0.f ? rect[0] : center_x - reach)),
                      static_cast<LONG>(std::floor(rotation == 0.f ? rect[1] : center_y - reach)),
                      static_cast<LONG>(std::ceil(rotation == 0.f ? rect[0] + rect[2] : center_x + reach)),
                      static_cast<LONG>(std::ceil(rotation == 0.f ? rect[1] + rect[3] : center_y + reach))};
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
