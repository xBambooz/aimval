#pragma once

#include "av/net/events.hpp"

namespace av::net {

struct DeathmatchHitTotals {
    std::uint32_t damage = 0; // Hundredths of a point, including absorbed armor.
    std::array<std::uint16_t, 3> hits{};
};

struct DeathmatchCombatant {
    std::uint64_t id = 0;
    bool bot = false, eliminated = false;
    DeathmatchHitTotals dealt, taken;
};

struct DeathmatchReport {
    // Keep the most recent opponents if a single life outlasts repeated roster turnover.
    static constexpr std::size_t maxCombatants = 31;
    std::vector<DeathmatchCombatant> opponents;
    std::uint64_t killer = 0;
    std::uint16_t killerHealth = 0, killerArmor = 0;
    std::string killerWeapon;
};

[[nodiscard]] bool decode_deathmatch_report(Reader& reader, DeathmatchReport& report, std::uint32_t& generation, Tick& death);

} // namespace av::net
