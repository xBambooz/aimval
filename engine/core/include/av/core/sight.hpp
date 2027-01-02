#pragma once

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace av::sight {

// Collection sights, ported from openVaim 1.5.0 at 91eb5be.
//
// The Collection screen has no sights tab: a sight is the per skin optical device that folds up
// from the gun's rail when a weapon aims down sights. Upstream loads one device manifest per gun
// and skin family:
//   app/site/aim-ads/reflex/gaia-runtime.mjs:13   loadSkinReflex (which skin gets which sight)
//   app/site/aim-ads/reflex/device-runtime.mjs:7  loadReflex (the shared red dot and its stems)
//   app/site/aim-ads/reflex/device-runtime.mjs:4  device pose (open, open idle, close sampling)
//   app/site/next/js/DXHU7cEs.js:32,35,182        socket, mount offset, visibility and the dot
//
// The device is parented to a gun bone (the manifests carry socket "Reflex"), except the
// headhunter and every unsighted gun, which upstream leaves to the first person graph overlay.
enum class Device {
    none,
    red_dot,
    gaia,
    prime,
    kuronami,
    primordium,
    rogue,
    evori,
    oni,
    champions,
    mystbloom,
    blackthorn,
    forsaken,
};

// Devices whose red-dot holo reticle is projected on the Lens bone (upstream glow-runtime.mjs).
// Prime, Rogue, Evori, Oni and Champions reuse the shared red-dot projector with lensOnly.
[[nodiscard]] inline bool lens_holo_reticle(Device device) noexcept
{
    switch (device) {
    case Device::red_dot:
    case Device::prime:
    case Device::rogue:
    case Device::evori:
    case Device::oni:
    case Device::champions:
    case Device::blackthorn:
        return true;
    default:
        return false;
    }
}

struct Route {
    Device device{Device::none};
    std::string variant;           // key in the manifest's variants table, empty when single
    std::string manifest;          // layer path of the device JSON without its extension
    std::string binary;            // layer path of the device binary
    std::string body_texture;      // colour map; empty when the manifest embeds one
    std::string normal_texture;
    std::string emissive_texture;  // skin emissive map, empty when the device has none
    std::string orm_texture;
    std::string reticle_texture;   // Kuronami's, Primordium's and Blackthorn's lens reticle mask
    std::string thorns_texture;    // Blackthorn's thorn parts use their own material maps
    std::string thorns_normal_texture;
    std::string thorns_orm_texture;
    std::string ring_texture;      // Mystbloom's soft ADS ring mask on the Lens bone
    std::string projector_texture; // Gaia's crystal reticle and wing projector mask, Blackthorn's rays
    std::string fire_texture;      // Primordium's fire noise texture
    std::string smoke_texture;     // Primordium's smoke noise texture
    std::string flow_texture;      // Primordium's flow distortion texture
    bool mesh_visible{};           // draw the routed body when the gun pack needs it
    bool reticle{};                // draw the routed projector if the skin has none
    float mount_z{};               // upstream DXHU7cEs.js:35 rail offset in centimetres
};

struct SkinSight {
    Device device{Device::none};
    std::string_view variant;
};

inline constexpr std::string_view standard_suffix = "-standard";

// Collection and registry IDs differ in their family aliases and standard suffixes.
// The accepted chromas are the variants actually shipped in content/sights.
[[nodiscard]] inline SkinSight skin_sight(std::string_view stem, std::string_view skin) noexcept
{
    if (stem == "viewmodel") stem = "vandal";
    if (skin.ends_with(standard_suffix)) skin.remove_suffix(standard_suffix.size());
    struct Alias {
        std::string_view chroma;
        std::string_view variant;
    };
    struct Family {
        std::string_view stem;
        std::string_view id;
        Device device;
        std::string_view standard;
        std::initializer_list<std::string_view> variants;
        std::initializer_list<Alias> aliases;
    };
    const Family families[] = {
        {"vandal", "gaia-vandal", Device::gaia, "white", {"orange", "white", "blue"}},
        {"vandal", "gaia-s-vengeance-vandal", Device::gaia, "white", {"orange", "white", "blue", "green"},
            {{"v1", "blue"}, {"v2", "green"}, {"v3", "orange"}}},
        {"vandal", "prime-vandal", Device::prime, "standard", {"orange", "blue", "yellow"}},
        {"guardian", "prime-guardian", Device::prime, "standard", {"orange", "blue", "yellow"}},
        {"vandal", "rogue-vandal", Device::rogue, "standard", {"white", "v1", "v2", "v3"}},
        {"vandal", "evori-vandal", Device::evori, "pink", {"pink"}},
        {"vandal", "primordium-vandal", Device::primordium, "base", {"base", "venom", "cobalt", "gold"},
            {{"v1", "venom"}, {"v2", "cobalt"}, {"v3", "gold"}}},
        {"vandal", "kuronami-vandal", Device::kuronami, "standard", {"purple", "white", "black-red"}},
        {"vandal", "blackthorn-vandal", Device::blackthorn, "standard", {"gold", "blue", "purple"}},
        {"vandal", "forsaken-vandal", Device::forsaken, "standard", {"gold"}},
        {"vandal", "champions-vandal", Device::champions, "", {"mvp"}},
        {"vandal", "champions-2021-vandal", Device::champions, "", {"mvp"}},
        {"phantom", "oni-phantom", Device::oni, "", {"black", "green", "white"}},
        {"phantom", "mystbloom-phantom", Device::mystbloom, "", {"blue", "orange", "purple"},
            {{"v1", "blue"}, {"v2", "orange"}, {"v3", "purple"}}},
    };
    for (const auto& family : families) {
        if (stem != family.stem || !skin.starts_with(family.id)) continue;
        auto suffix = skin.substr(family.id.size());
        if (suffix.empty()) return {family.device, family.standard};
        if (!suffix.starts_with('-')) continue;
        suffix.remove_prefix(1);
        const auto alias = std::ranges::find(family.aliases, suffix, &Alias::chroma);
        if (alias != family.aliases.end()) suffix = alias->variant;
        if (std::ranges::find(family.variants, suffix) == family.variants.end()) continue;
        return {family.device, family.device == Device::champions ? std::string_view{} : suffix};
    }
    return {};
}

// app/site/aim-ads/reflex/device-runtime.mjs:7
[[nodiscard]] inline bool shared_red_dot_stem(std::string_view stem) noexcept
{
    return stem == "viewmodel" || stem == "vandal" || stem == "phantom" ||
        stem == "guardian" || stem == "odin" || stem == "ares" || stem == "spectre" ||
        stem == "stinger" || stem == "bulldog";
}

// app/site/next/js/DXHU7cEs.js:35 (reflexMount.position.z)
[[nodiscard]] inline float rail_mount_z(std::string_view skin, std::string_view gun_texture) noexcept
{
    struct Entry {
        std::string_view key;
        float z;
    };
    // The table is keyed on the skin id when the model has one, else on its gun texture.
    const auto key = !skin.empty() ? skin : gun_texture;
    constexpr Entry entries[] = {
        {"sakura-ares", -2.574f}, {"ares.gun.png", -2.574f},
        {"blackmarket-bulldog", -3.471f}, {"bulldog.gun.png", 0.f},
        {"prime-spectre", -2.304f}, {"spectre.gun.png", -3.004f},
        {"stinger.gun.png", 0.f},
        {"blastx-odin", -1.776f}, {"odin.gun.png", -3.976f},
    };
    const auto found = std::ranges::find(entries, key, &Entry::key);
    return found == std::end(entries) ? 0.f : found->z;
}

// One route for a first person gun. `stem` is the upstream weapon stem (viewmodel for the Vandal,
// phantom, guardian, ...), `skin` is the pack's skin id or empty, `gun_texture` is the gun diffuse
// map name and `has_ads_graph` says whether the first person graph loaded.
[[nodiscard]] inline Route route(std::string_view stem, std::string_view skin,
                                 std::string_view gun_texture, bool has_ads_graph,
                                 bool native_sight_mesh = false)
{
    Route out;
    const auto skin_route = skin_sight(stem, skin);
    if (skin.ends_with(standard_suffix)) skin.remove_suffix(standard_suffix.size());
    out.device = skin_route.device;
    out.variant = skin_route.variant;
    if (out.device == Device::none && shared_red_dot_stem(stem)) {
        out.device = Device::red_dot;
    }
    if (out.device == Device::none) {
        return out;
    }
    const auto family = [&] {
        switch (out.device) {
        case Device::red_dot: return std::string{"reddot"};
        case Device::gaia: return std::string{"gaia-reflex"};
        case Device::prime: return std::string{"prime-reflex"};
        case Device::kuronami: return std::string{"kuronami-reflex"};
        case Device::primordium: return std::string{"primordium-reflex"};
        case Device::rogue: return std::string{"rogue-reflex"};
        case Device::evori: return std::string{"evori-reflex"};
        case Device::oni: return std::string{"oni-reflex"};
        case Device::champions: return std::string{"champions-2021-reflex"};
        case Device::mystbloom: return std::string{"mystbloom-reflex"};
        case Device::blackthorn: return std::string{"blackthorn-reflex"};
        case Device::forsaken: return std::string{"forsaken-reflex"};
        default: return std::string{};
        }
    }();
    if (out.device == Device::red_dot) {
        out.manifest = "aim-ads/reflex/" + family;
        out.binary = out.manifest + ".bin";
    } else if (out.device == Device::champions) {
        // app/site/aim-ads/reflex/champions-runtime.mjs:6-11: Champions reuses the shared red dot
        // geometry and binary and only swaps in its own manifest and maps.
        out.manifest = "aim-viewmodel/" + family;
        out.binary = "aim-ads/reflex/reddot.bin";
    } else {
        out.manifest = "aim-viewmodel/" + family;
        out.binary = out.manifest + ".mesh.bin";
    }
    if (out.device != Device::red_dot) {
        const std::string suffix = out.variant.empty() ? "" : "-" + out.variant;
        out.body_texture = out.manifest + suffix + "-color.png";
        out.normal_texture = out.manifest + suffix + "-normal.png";
        out.orm_texture = out.manifest + suffix + "-orm.png";
    }
    if (out.device == Device::prime || out.device == Device::rogue ||
        out.device == Device::evori || out.device == Device::primordium ||
        out.device == Device::mystbloom) {
        const std::string suffix = out.variant.empty() ? "" : "-" + out.variant;
        out.emissive_texture = out.manifest + suffix + "-emissive.png";
    }
    if (out.device == Device::mystbloom) {
        out.ring_texture = "aim-viewmodel/mystbloom-ads-ring.png";
    }
    if (out.device == Device::gaia) {
        // app/site/aim-ads/reflex/gaia-runtime.mjs:29 loads one projector mask for all variants.
        out.projector_texture = "aim-viewmodel/gaia-reflex-projector.png";
    }
    if (out.device == Device::kuronami) {
        out.reticle_texture = out.manifest + "-reticle.png";
    }
    if (out.device == Device::blackthorn || out.device == Device::forsaken) {
        const std::string suffix = "-" + out.variant;
        out.reticle_texture = out.manifest + "-reticle.png";
        out.projector_texture = out.manifest + "-projector.png";
        out.thorns_texture = out.manifest + suffix + "-thorns-color.png";
        out.thorns_normal_texture = out.manifest + suffix + "-thorns-normal.png";
        out.thorns_orm_texture = out.manifest + suffix + "-thorns-orm.png";
    }
    if (out.device == Device::primordium) {
        out.reticle_texture = out.manifest + "-reticle.png";
        out.fire_texture = out.manifest + "-fire.png";
        out.smoke_texture = out.manifest + "-smoke.png";
        out.flow_texture = out.manifest + "-flow.png";
    }
    // The Rose and Fallen devices replace their separate static redDot part.
    // Legacy skin meshes can contain a sight body without a separate rig or mesh entry.
    out.mesh_visible = (!native_sight_mesh && (out.device != Device::red_dot || skin.empty())) ||
        out.device == Device::blackthorn || out.device == Device::forsaken;
    out.reticle = true;
    out.mount_z = skin == "blastx-phantom" && !native_sight_mesh ? 3.f
        : has_ads_graph ? 0.f : rail_mount_z(skin, gun_texture);
    return out;
}

// app/site/next/js/DXHU7cEs.js:182 (nativeOpen = adsBlend > 0.01)
[[nodiscard]] inline bool ads_open(float ads) noexcept
{
    return ads > .01f;
}

// Tracks when the device last folded open and shut, so the open and close clips get a start time.
struct OpenState {
    bool open{};
    float open_at{-1.f};
    float close_at{-1.f};

    void update(float ads, float seconds) noexcept
    {
        const bool now_open = ads_open(ads);
        if (now_open && !open) {
            open_at = seconds;
        } else if (!now_open && open) {
            close_at = seconds;
            open_at = -1.f;
        }
        open = now_open;
    }
};

// app/site/aim-ads/reflex/device-runtime.mjs:4 (device pose)
struct Fold {
    enum class Clip { bind, open, idle, close } clip{Clip::bind};
    float time{};
};

// A folding device plays its open clip once, holds openIdle at frame zero, then plays close when the
// aim released. Without clips (Kuronami) the caller swaps the open and bind poses instead.
[[nodiscard]] inline Fold fold(float seconds, bool open, float open_at, float close_at,
                               float open_duration, float close_duration) noexcept
{
    if (open && open_at >= 0.f) {
        const float age = seconds - open_at;
        if (open_duration > 0.f && age < open_duration) {
            return {Fold::Clip::open, std::max(0.f, age)};
        }
        return {Fold::Clip::idle, 0.f};
    }
    if (close_at >= 0.f) {
        const float age = seconds - close_at;
        if (close_duration > 0.f && age >= 0.f && age < close_duration) {
            return {Fold::Clip::close, age};
        }
    }
    return {};
}

// app/site/aim-ads/reflex/gaia-runtime.mjs:103: the crystal sight and projector fade in over .25 s.
[[nodiscard]] inline float gaia_fade(float open_at, float seconds) noexcept
{
    if (open_at < 0.f) {
        return 0.f;
    }
    return std::min(1.f, std::max(0.f, seconds - open_at) / .25f);
}

// The device pack carries every file a routed sight needs beside the viewmodel packs, so a
// release build shows the device without the upstream folder (content/sights/<id>.pack).
struct DevicePack {
    std::string id;
    std::vector<std::string> files;
};

[[nodiscard]] inline std::string pack_id(const Route& route)
{
    auto name = route.manifest;
    if (const auto slash = name.find_last_of('/'); slash != std::string::npos) {
        name.erase(0, slash + 1);
    }
    return route.variant.empty() ? name : name + "-" + route.variant;
}

[[nodiscard]] inline std::vector<std::string> pack_files(const Route& route)
{
    std::vector<std::string> files;
    if (route.manifest.empty()) {
        return files;
    }
    files.push_back(route.manifest + ".json");
    files.push_back(route.binary);
    for (const auto* texture : {&route.body_texture, &route.normal_texture,
                                &route.orm_texture, &route.emissive_texture,
                                &route.reticle_texture, &route.ring_texture,
                                &route.projector_texture, &route.fire_texture,
                                &route.smoke_texture, &route.flow_texture,
                                &route.thorns_texture, &route.thorns_normal_texture,
                                &route.thorns_orm_texture}) {
        if (!texture->empty()) {
            files.push_back(*texture);
        }
    }
    return files;
}

// Every device a skin can route to, in the order gaia-runtime.mjs loadSkinReflex checks them.
// Duplicate packs (the shared red dot serves several guns) are kept once.
[[nodiscard]] inline std::vector<DevicePack> device_packs()
{
    struct Skin {
        std::string_view stem;
        std::string_view skin;
    };
    constexpr Skin skins[] = {
        {"ares", ""}, {"odin", ""}, {"spectre", ""}, {"stinger", ""}, {"bulldog", ""},
        {"viewmodel", "gaia-vandal-orange"},
        {"viewmodel", "gaia-vandal-white"},
        {"viewmodel", "gaia-vandal-blue"},
        {"viewmodel", "gaia-s-vengeance-vandal-v2"},
        {"viewmodel", "prime-vandal"},
        {"viewmodel", "prime-vandal-orange"},
        {"viewmodel", "prime-vandal-blue"},
        {"viewmodel", "prime-vandal-yellow"},
        {"viewmodel", "kuronami-vandal-standard"},
        {"viewmodel", "kuronami-vandal-black-red"},
        {"viewmodel", "kuronami-vandal-purple"},
        {"viewmodel", "kuronami-vandal-white"},
        {"viewmodel", "primordium-vandal"},
        {"viewmodel", "primordium-vandal-cobalt"},
        {"viewmodel", "primordium-vandal-venom"},
        {"viewmodel", "primordium-vandal-gold"},
        {"viewmodel", "rogue-vandal"},
        {"viewmodel", "rogue-vandal-white"},
        {"viewmodel", "rogue-vandal-v1"},
        {"viewmodel", "rogue-vandal-v2"},
        {"viewmodel", "rogue-vandal-v3"},
        {"viewmodel", "evori-vandal-pink"},
        {"phantom", "oni-phantom"},
        {"phantom", "oni-phantom-black"},
        {"phantom", "oni-phantom-green"},
        {"phantom", "oni-phantom-white"},
        {"phantom", "mystbloom-phantom"},
        {"phantom", "mystbloom-phantom-blue"},
        {"phantom", "mystbloom-phantom-orange"},
        {"phantom", "mystbloom-phantom-purple"},
        {"viewmodel", "champions-vandal"},
        {"viewmodel", "champions-vandal-mvp"},
        {"viewmodel", "blackthorn-vandal-standard"},
        {"viewmodel", "blackthorn-vandal-gold"},
        {"viewmodel", "blackthorn-vandal-blue"},
        {"viewmodel", "blackthorn-vandal-purple"},
        {"viewmodel", "forsaken-vandal-standard"},
        {"viewmodel", "forsaken-vandal-gold"},
    };
    std::vector<DevicePack> packs;
    for (const auto& entry : skins) {
        const auto device_route = route(entry.stem, entry.skin, "", true);
        if (device_route.device == Device::none) {
            continue;
        }
        DevicePack pack{pack_id(device_route), pack_files(device_route)};
        if (pack.id.empty() || pack.files.empty()) {
            continue;
        }
        if (std::ranges::none_of(packs, [&](const DevicePack& known) {
                return known.id == pack.id;
            })) {
            packs.push_back(std::move(pack));
        }
    }
    return packs;
}

} // namespace av::sight
