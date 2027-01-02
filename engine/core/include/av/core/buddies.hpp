#pragma once

#include <array>
#include <string_view>

namespace av {

struct Buddy {
    std::string_view id;
    std::string_view name;
    std::string_view requirement;
    int season_place; // Zero is free. Negative means unavailable.

    constexpr bool selectable() const { return season_place >= 0; }
    constexpr bool has_model() const { return selectable() && id != "none"; }
};

inline constexpr std::array buddies{
    Buddy{"none", "None", "", 0},
    Buddy{"aimval", "AIMVAL", "", 0},
    Buddy{"riot-fist", "Riot Fist", "Link your Riot ID to unlock. Coming soon.", -1},
    Buddy{"immortal", "Immortal", "Top 10, 30 players", 10},
    Buddy{"radiant", "Radiant", "First place, 30 players", 1},
    Buddy{"midnight", "Midnight Jade", "by developer xyllenn", 0},
    Buddy{"midnight-original", "Midnight Jade - Original", "", 0},
    Buddy{"midnight-red", "Midnight Jade - Red", "", 0},
    Buddy{"midnight-purple", "Midnight Jade - Purple", "", 0},
    Buddy{"midnight-purple-aura", "Midnight Jade - Purple Aura", "", 0},
};

constexpr const Buddy* find_buddy(std::string_view id)
{
    for (const auto& buddy : buddies)
        if (buddy.id == id) return &buddy;
    return nullptr;
}

} // namespace av
