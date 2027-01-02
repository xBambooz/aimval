#pragma once

#include "av/net/transport.hpp"
#include "av/sim/buy_menu.hpp"

#include <array>
#include <algorithm>

namespace av::net {

enum class DeathmatchPhase { any, pistols, secondary, headshots, final };

inline constexpr Tick deathmatchPhaseInterval = 5 * 60 * tickRate;
inline constexpr Tick deathmatchMapDuration = 6 * deathmatchPhaseInterval;

struct DeathmatchPhaseState {
    DeathmatchPhase phase = DeathmatchPhase::any;
    Tick deadline = 0;
};

constexpr DeathmatchPhaseState deathmatch_phase(Tick now, Tick mapEnd)
{
    const Tick left = mapEnd > now ? mapEnd - now : 0;
    for (unsigned i = 0; i < 4; ++i) {
        const Tick after = (5 - i) * deathmatchPhaseInterval;
        if (left > after) return {static_cast<DeathmatchPhase>(i), mapEnd - after};
    }
    return {DeathmatchPhase::final, mapEnd};
}

inline bool deathmatch_can_equip(DeathmatchPhase phase, std::string_view weapon)
{
    if (weapon == "melee") return true;
    if (phase == DeathmatchPhase::secondary) {
        constexpr std::array<std::string_view, 5> weapons{"sheriff", "marshal", "spectre", "guardian", "bulldog"};
        return std::ranges::find(weapons, weapon) != weapons.end();
    }
    if (phase == DeathmatchPhase::pistols)
        return sim::buy_is_sidearm(weapon) && sim::buy_is_deathmatch_gun(weapon);
    return !weapon.empty();
}

} // namespace av::net
