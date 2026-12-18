#pragma once

#include "av/assets/scene.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace av::map_detail {

// Depth bias state of a map material. Meshes that lie on another mesh (paint, decals, vertex
// blend variants, alpha blended or cutout trim, duplicated trim kits) share its plane, so the
// depth test ties and the pixels shimmer. Each material draws with a depth bias made of two
// parts. The layer says what normally sits on top of what, and the sub step is a stable pick
// from the material name that gives two materials of the same layer a fixed winner instead of
// a tie. Float depth bias counts steps of 2^-23 of the triangle's largest depth, so the gap is
// the same number of depth steps at any distance. The raster state index is layer * sub + step.
//   layer 0 opaque surface, 1 alpha blend or cutout trim without an overlay name, 2 wall
//   finishes (paint, tape and overlay names, including vertex blend variants up to layer 4).
//   Wall decals and murals sit on layer 5, above every wall finish and variant, so a decal
//   always passes against the wall surface it stands 1 to 2 mm in front of at any view angle.
//   A vertex blend variant (__VB) adds 2 and the other overlay variants add 1; the
//   finish layers stop below the decal layer so a variant can never outrank a decal.
inline constexpr unsigned depth_layer_count = 6;
inline constexpr unsigned decal_depth_layer = depth_layer_count - 1;
inline constexpr unsigned depth_sub_count = 12;
inline constexpr unsigned depth_state_count = depth_layer_count * depth_sub_count;
// Map overlaps can move a surface to another state without the slope of that layer.
inline constexpr unsigned depth_raster_count = depth_layer_count * depth_state_count;
inline constexpr int depth_bias_per_layer = depth_sub_count;
inline constexpr int depth_bias_per_sub = 1;
inline constexpr float depth_slope_per_layer = 1.5f;

[[nodiscard]] inline std::string lower_name(std::string_view name)
{
    std::string lower(name);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return lower;
}

// Wall finishes: paint, tape and overlay variants sit on the base surface.
[[nodiscard]] inline bool overlay_name(std::string_view lower)
{
    constexpr std::array words{"paint", "tape", "overlay"};
    return std::ranges::any_of(words, [&](std::string_view word) {
        return lower.find(word) != std::string_view::npos;
    });
}

// Wall decals: decal meshes, murals, chalk drawings, puddles, leaks and grime. These must draw
// over their wall even when the wall is an overlay or vertex blend variant 1 to 2 mm behind.
[[nodiscard]] inline bool decal_name(std::string_view lower)
{
    constexpr std::array words{"decal", "blueprint", "graffiti", "sticker", "mural", "puddle",
                               "tiretrack", "stain", "grime", "chalk", "drawing"};
    return std::ranges::any_of(words, [&](std::string_view word) {
        return lower.find(word) != std::string_view::npos;
    });
}

// Kept for callers that only ask about murals.
[[nodiscard]] inline bool mural_name(std::string_view lower)
{
    return lower.find("mural") != std::string_view::npos;
}

// The explicit _Salt_MI finish is an overlay of the plain surface. Match only that suffix of
// the base name, so a name that merely contains "salt" keeps its normal layer.
[[nodiscard]] inline bool salt_overlay_name(std::string_view lower)
{
    const auto at = lower.rfind("__");
    if (at != std::string_view::npos) {
        const auto tail = lower.substr(at + 2);
        if (tail == "vb" || tail == "va" || tail == "a" || tail == "mix" || tail == "layerb") {
            lower = lower.substr(0, at);
        }
    }
    return lower.ends_with("_salt_mi");
}

// "__VB" style suffix of a blend variant, 0 when the name has none.
[[nodiscard]] inline unsigned variant_rank(std::string_view lower)
{
    const auto at = lower.rfind("__");
    if (at == std::string_view::npos) {
        return 0;
    }
    const auto tail = lower.substr(at + 2);
    if (tail == "vb") {
        return 2;
    }
    // __A is the base of a split material and shares the base surface's depth layer.
    return tail == "va" || tail == "mix" || tail == "layerb" ? 1 : 0;
}

// Old map exports label painted second layers as cutouts despite graded vertex opacity.
[[nodiscard]] inline assets::AlphaMode surface_alpha(std::string_view name, assets::AlphaMode mode)
{
    return mode == assets::AlphaMode::mask && name.ends_with("__VB") ? assets::AlphaMode::blend : mode;
}

[[nodiscard]] inline unsigned depth_layer(std::string_view name, assets::AlphaMode mode)
{
    const auto lower = lower_name(name);
    if (decal_name(lower)) {
        return decal_depth_layer;
    }
    unsigned base = 0;
    if (overlay_name(lower) || salt_overlay_name(lower)) {
        base = 2;
    } else if (mode != assets::AlphaMode::opaque) {
        base = 1;
    }
    return std::min(base + variant_rank(lower), decal_depth_layer - 1);
}

// The salt separates copies of one material that sit in different lightmap atlases, which is how
// the pack keeps a legacy and a current copy of the same mesh.
[[nodiscard]] inline unsigned depth_sub(std::string_view name, unsigned salt = 0)
{
    std::uint32_t hash = 2166136261u;
    for (const char c : name) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
    }
    hash = (hash ^ salt) * 16777619u;
    // Keep the original four groups in order. Use the two spare depth steps
    // between groups to separate materials that previously drew at equal depth.
    return ((hash >> 8) % 4) * 3 + (hash >> 16) % 3;
}

[[nodiscard]] inline unsigned depth_state(std::string_view name, assets::AlphaMode mode,
                                          unsigned salt = 0)
{
    return depth_layer(name, mode) * depth_sub_count + depth_sub(name, salt);
}

// The state before this change: decal names and vertex blend variants only, no sub step.
[[nodiscard]] inline unsigned legacy_depth_state(std::string_view name)
{
    const auto lower = lower_name(name);
    for (const auto word : {"decal", "blueprint", "graffiti", "sticker", "mural", "puddle"}) {
        if (lower.find(word) != std::string::npos) {
            return 2;
        }
    }
    return lower.ends_with("__vb") ? 1 : 0;
}

}
