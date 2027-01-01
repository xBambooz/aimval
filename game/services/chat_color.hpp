#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace aimval {

inline constexpr std::array<std::uint32_t, 8> chat_swatches{
    0xFF999C, 0xFFBD93, 0xF4DB92, 0xC1EA95, 0x90E8C2, 0x90DFF7, 0xA9BBFF, 0xE0AAFA};

constexpr bool readable_chat_color(std::uint32_t rgb)
{
    return rgb <= 0xFFFFFF && (rgb >> 16) >= 0x90 &&
        ((rgb >> 8) & 0xFF) >= 0x90 && (rgb & 0xFF) >= 0x90;
}

// Match the service's account-based palette for messages from older services with a sender ID.
constexpr std::uint32_t default_chat_color(std::string_view id)
{
    std::uint32_t hash = 2166136261u;
    for (const unsigned char byte : id) hash = (hash ^ byte) * 16777619u;
    const auto channel = [hash](int shift) { return 144u + ((hash >> shift) & 255u) * 111u / 255u; };
    return (channel(16) << 16) | (channel(8) << 8) | channel(0);
}

} // namespace aimval
