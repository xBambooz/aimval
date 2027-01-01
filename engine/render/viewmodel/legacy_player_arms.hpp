#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace av::vm {

// Old arm-only exports sometimes have an implicit contiguous mesh at offset 0.
// Never guess a range for a weapon, ability, partial/trailing payload, or
// explicit offset table. Caller checks the latter and tangent metadata.
[[nodiscard]] constexpr bool implicit_legacy_arm_mesh(std::string_view id,
    std::uint64_t verts, std::uint64_t tris, std::uint64_t bytes) noexcept
{
    const bool known =
        (id == "chamber-player-arms" && verts == 9159 && tris == 14822) ||
        (id == "jett-player-arms" && verts == 11178 && tris == 17116) ||
        (id == "neon-player-arms" && verts == 6246 && tris == 10818);
    return known && bytes == verts * 40 + tris * 6;
}

} // namespace av::vm
