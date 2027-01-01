#pragma once

#include <string_view>

namespace av::skin {

inline constexpr std::string_view standard_suffix = "-standard";

[[nodiscard]] inline std::string_view standard_stem(std::string_view id) noexcept
{
    if (id.ends_with(standard_suffix)) id.remove_suffix(standard_suffix.size());
    return id;
}

[[nodiscard]] inline bool has_full_standard_pack(std::string_view id) noexcept
{
    (void)id;
    return false;
}

// port: app/site/next/js/DXHU7cEs.js:22 and vct-sigil-materials.mjs sigilFamily @e2f5531
// Chromas that ship only a manifest borrow the mesh and equip files of this stem.
[[nodiscard]] inline std::string_view shared_stem(std::string_view id) noexcept
{
    for (const std::string_view family :
         {"mystbloom-phantom", "phaseguard-splitter", "naru-kami", "prime-kunai",
          "vct-2025-karambit", "vct-2026-sigil"}) {
        if (id.starts_with(family)) {
            return family;
        }
    }
    if (id == "champions-vandal-mvp") {
        return "champions-vandal";
    }
    if (id == "gaia-vandal-blue") {
        return "gaia-vandal-white";
    }
    if (id == "kuronami-vandal-standard") {
        return "kuronami-vandal-white";
    }
    return id;
}

// port: app/site/next/js/DXHU7cEs.js (half-life-crowbar, champions-2021-karambit-mvp) @e2f5531
// Collection selections that have no manifest of their own load another selection's pack.
[[nodiscard]] inline std::string_view pack_alias(std::string_view id) noexcept
{
    if (id == "half-life-crowbar") {
        return "prime-axe-crowbar";
    }
    if (id == "champions-2021-karambit-mvp") {
        return "champions-2021-karambit";
    }
    return id;
}

}
