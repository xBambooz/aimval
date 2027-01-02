#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace aimval {

inline constexpr std::uint8_t no_player_rank = 255;

struct PlayerRankIcon {
    std::string_view label;
    std::uint8_t texture;
};

// Episode5_CompetitiveTierDataTable maps Ascendant tiers to texture suffixes 25 through 27.
inline constexpr std::array<PlayerRankIcon, 28> player_rank_icons{{
    {"Unranked (manual)", 0}, {}, {},
    {"Iron 1 (manual)", 3}, {"Iron 2 (manual)", 4}, {"Iron 3 (manual)", 5},
    {"Bronze 1 (manual)", 6}, {"Bronze 2 (manual)", 7}, {"Bronze 3 (manual)", 8},
    {"Silver 1 (manual)", 9}, {"Silver 2 (manual)", 10}, {"Silver 3 (manual)", 11},
    {"Gold 1 (manual)", 12}, {"Gold 2 (manual)", 13}, {"Gold 3 (manual)", 14},
    {"Platinum 1 (manual)", 15}, {"Platinum 2 (manual)", 16}, {"Platinum 3 (manual)", 17},
    {"Diamond 1 (manual)", 18}, {"Diamond 2 (manual)", 19}, {"Diamond 3 (manual)", 20},
    {"Ascendant 1 (manual)", 25}, {"Ascendant 2 (manual)", 26}, {"Ascendant 3 (manual)", 27},
    {"Immortal 1 (manual)", 21}, {"Immortal 2 (manual)", 22}, {"Immortal 3 (manual)", 23},
    {"Radiant (manual)", 24}
}};

[[nodiscard]] constexpr const PlayerRankIcon* player_rank_icon(unsigned tier)
{
    if (tier >= player_rank_icons.size() || player_rank_icons[tier].label.empty()) return nullptr;
    return &player_rank_icons[tier];
}

// The rank palette also used by the shared RmlUi theme's es-rank colors.
[[nodiscard]] constexpr std::uint32_t player_rank_color(unsigned tier)
{
    constexpr std::array<std::uint32_t, 8> colors{
        0x8d8d8d, 0xc08552, 0xc9d2d6, 0xe8b84a, 0x3fb6c8, 0xc07fe6, 0x3fc07a, 0xe0475e};
    if (tier == 27) return 0xffe08a;
    if (tier >= 3 && tier < 27) return colors[(tier - 3) / 3];
    return 0;
}

struct PlayerRankBounds {
    float x, y, width, height;
};

[[nodiscard]] constexpr PlayerRankBounds player_rank_bounds(float portrait_right, float center_y,
    float size, float gap, unsigned texture_width, unsigned texture_height)
{
    if (!texture_width || !texture_height) return {};
    const auto longest = static_cast<float>(texture_width > texture_height ? texture_width : texture_height);
    const auto width = size * static_cast<float>(texture_width) / longest;
    const auto height = size * static_cast<float>(texture_height) / longest;
    return {portrait_right + gap + (size - width) * .5f, center_y - height * .5f, width, height};
}

static_assert(player_rank_icon(0)->texture == 0 && !player_rank_icon(1) && !player_rank_icon(2)
    && player_rank_icon(23)->texture == 27 && player_rank_icon(26)->texture == 23
    && player_rank_icon(27)->texture == 24 && !player_rank_icon(no_player_rank));

} // namespace aimval
