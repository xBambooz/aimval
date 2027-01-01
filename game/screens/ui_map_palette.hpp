#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

namespace aimval {

// UI Lab interface.js sRGB component-transfer ramp and site/door masks.
// This is a UI-only presentation transform: never mutate packed HUD source pixels.
using UiMapRgba = std::array<std::uint8_t, 4>;
using UiMapRgb = std::array<std::uint8_t, 3>;

inline constexpr UiMapRgb ui_map_rgb(std::string_view hex)
{
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0'
        : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c - 'A' + 10; };
    if (hex.size() != 7 || hex.front() != '#') return {};
    return {std::uint8_t(digit(hex[1]) * 16 + digit(hex[2])),
            std::uint8_t(digit(hex[3]) * 16 + digit(hex[4])),
            std::uint8_t(digit(hex[5]) * 16 + digit(hex[6]))};
}

struct UiMapPalette {
    UiMapRgb raised{}, text{}, accent{};
};

inline UiMapRgba ui_map_pixel(UiMapRgba raw, const UiMapPalette& palette)
{
    if (raw[3] == 0) return {};
    constexpr std::array floor_steps{.09f, .09f, .09f, .09f, .09f, .09f, .09f, .09f, .17f, .27f, .72f};
    const float r = raw[0], g = raw[1], b = raw[2];
    const float level = std::min(10.f, (.213f * r + .715f * g + .072f * b) * (10.f / 255.f));
    const auto low = std::min(static_cast<std::size_t>(level), floor_steps.size() - 2);
    const float floor_tint = std::lerp(floor_steps[low], floor_steps[low + 1], level - float(low));
    const float site_alpha = std::clamp(7.f * (r - b) / 255.f, 0.f, 1.f);
    const float door_alpha = std::clamp(2.f * (g - r) / 255.f, 0.f, 1.f);
    const float floor_weight = (raw[3] / 255.f) * (1.f - site_alpha) * (1.f - door_alpha);
    const float site_weight = site_alpha * (1.f - door_alpha);
    const float alpha = floor_weight + site_weight + door_alpha;
    UiMapRgba result{};
    for (std::size_t c = 0; c < palette.raised.size(); ++c) {
        const float floor = std::lerp(float(palette.raised[c]), float(palette.text[c]), floor_tint);
        const float site = std::lerp(float(palette.raised[c]), float(palette.accent[c]), .55f);
        result[c] = std::uint8_t(std::lround((floor * floor_weight + site * site_weight
            + palette.accent[c] * door_alpha) / alpha));
    }
    result[3] = std::uint8_t(std::lround(alpha * 255.f));
    return result;
}

inline UiMapRgba ui_map_over_paper(UiMapRgba raw, const UiMapPalette& palette, UiMapRgb paper)
{
    auto pixel = ui_map_pixel(raw, palette);
    for (std::size_t c = 0; c < paper.size(); ++c)
        pixel[c] = std::uint8_t((pixel[c] * pixel[3] + paper[c] * (255 - pixel[3])) / 255);
    pixel[3] = 255;
    return pixel;
}

// Fingerprint image content and palette rather than trusting pack timestamps alone.
inline std::uint64_t ui_map_cache_hash(std::span<const std::uint8_t> bytes,
    std::uint32_t width, std::uint32_t height, const UiMapPalette& palette, UiMapRgb paper)
{
    std::uint64_t hash = 14695981039346656037ULL;
    const auto add = [&](std::uint8_t b) { hash ^= b; hash *= 1099511628211ULL; };
    for (const auto v : {width, height})
        for (unsigned i = 0; i < 32; i += 8) add(std::uint8_t(v >> i));
    for (const auto color : {palette.raised, palette.text, palette.accent, paper})
        for (const auto c : color) add(c);
    for (const auto b : bytes) add(b);
    return hash;
}

} // namespace aimval
