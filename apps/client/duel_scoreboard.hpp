#pragma once

#include "av/net/duel_state.hpp"
#include <array>
#include <map>
#include <cstdint>

namespace aimval {

struct DuelScoreboardStats {
    std::uint64_t kills{}, deaths{}, hits{}, headshots{}, streak{};
};

// Server-confirmed completed scenes, keyed by round so replayed/reconnected results
// cannot double count. Iterate in order; a missing round makes streak uncertain.
[[nodiscard]] inline std::array<DuelScoreboardStats, 2> duel_scoreboard_stats(
    const std::map<std::uint32_t, av::net::DuelResult>& results)
{
    std::array<DuelScoreboardStats, 2> stats{};
    std::uint32_t previous = 0;
    for (const auto& [round, result] : results) {
        if (round != previous + 1)
            for (auto& s : stats) s.streak = 0;
        previous = round;
        if (result.reason == av::net::DuelEnd::skipped ||
            result.reason == av::net::DuelEnd::abandoned) continue;
        for (std::size_t seat = 0; seat < stats.size(); ++seat) {
            auto& s = stats[seat];
            const auto& zones = result.shots[seat].zoneHits;
            s.headshots += zones[0];
            s.hits += std::uint64_t(zones[0]) + zones[1] + zones[2];
            if (result.reason != av::net::DuelEnd::elimination) continue;
            if (result.winner == 0) { ++s.kills; ++s.deaths; s.streak = 0; }
            else if (result.winner == seat + 1) { ++s.kills; ++s.streak; }
            else { ++s.deaths; s.streak = 0; }
        }
    }
    return stats;
}

} // namespace aimval
