#pragma once

#include <string>
#include <string_view>

namespace aimval {

// Asset path relative to the data layers for a weapon or shield equipment id. Agent weapons
// reuse their ability art and armor uses the HUD shield frame because neither ships dedicated
// buy menu icons.
[[nodiscard]] inline std::string equipment_icon_asset(std::string_view id)
{
    if (id == "headhunter") return "ui/hud/abilities/chamber_q.png";
    if (id == "tourdeforce") return "ui/hud/abilities/chamber_x.png";
    if (id == "bladestorm") return "ui/hud/abilities/jett_x.png";
    if (id == "light" || id == "regen" || id == "heavy") return "ui/hud/frames/armor_icon.png";
    return "ui/hud/weapons/" + std::string(id) + ".png";
}

// Prefers a local equipment icon override, then the shared art. Returns an empty string when
// neither asset is present.
template <typename HasAsset>
[[nodiscard]] inline std::string resolve_equipment_icon(std::string_view id, HasAsset&& has_asset)
{
    const std::string local = "local/equipment-icons/" +
        std::string(id == "tourdeforce" ? "tour-de-force" : id) + ".png";
    if (has_asset(local)) return local;
    const auto shared = equipment_icon_asset(id);
    return has_asset(shared) ? shared : std::string{};
}

// Weapon strip used by the HUD wheel and killfeed when an agent weapon has no icon of its own.
[[nodiscard]] inline std::string_view weapon_silhouette_id(std::string_view id)
{
    if (id == "headhunter") return "sheriff";
    if (id == "tourdeforce") return "operator";
    if (id == "bladestorm") return "melee";
    return id;
}

} // namespace aimval
