#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace aimval {

// Clockwise quarter turns that put the attacker spawn at the bottom of a menu or
// editor map, as the game's own menu pictures do. The HUD minimap keeps its own table.
inline constexpr int menu_map_quarter_turns(std::string_view map)
{
    if (map == "port") return 3;
    return map == "ascent" || map == "bonsai" || map == "infinity" ||
           map == "rook" || map == "triad" ? 1 : 0;
}

// Turns a 0..1 picture point clockwise. Turn by 4 - turns to go back.
inline constexpr std::array<double, 2> turn_map_point(double u, double v, int turns)
{
    for (turns &= 3; turns > 0; --turns) {
        const double was = u;
        u = 1.0 - v;
        v = was;
    }
    return {u, v};
}

// Any mip with width, height and RGBA8 bytes.
template<class Mip>
void turn_map_picture(Mip& mip, int turns)
{
    for (turns &= 3; turns > 0; --turns) {
        const std::size_t width = mip.width, height = mip.height;
        auto turned = mip.bytes;
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                for (std::size_t c = 0; c < 4; ++c) {
                    turned[(x * height + (height - 1 - y)) * 4 + c] = mip.bytes[(y * width + x) * 4 + c];
                }
            }
        }
        mip.bytes = std::move(turned);
        std::swap(mip.width, mip.height);
    }
}

}
