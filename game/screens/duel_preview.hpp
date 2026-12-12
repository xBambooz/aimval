#pragma once

#include <algorithm>
#include <array>
#include <format>
#include <string>

namespace aimval {

inline constexpr std::array<const char*, 8> duel_color_hexes{
    "#B35DFF", "#3DA4F6", "#2EC6D3", "#89CA63", "#DECB37", "#EA8F5B", "#D780DC", "#ED499D"};

// Lobby seats and color buttons show the Vulcan/glitched KAY/O portrait in the picked color.
// A plain swatch keeps the color readable when the baked portraits are missing.
[[nodiscard]] inline std::string duel_portrait_markup(int color_index, const char* image_class,
                                                     bool has_kayo_color)
{
    const int idx = std::clamp(color_index, 0, 7);
    if (!has_kayo_color) {
        return std::format("<span class='duel-swatch' style='background-color: {};'></span>",
                           duel_color_hexes[idx]);
    }
    return std::format("<img class='{}' src='/ui/kayo_colors/kayo_{}.png'/>", image_class, idx);
}

} // namespace aimval
