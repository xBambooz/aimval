#pragma once

#include <cstdint>

namespace aimval {

struct ConfirmedHitAttachment {
    std::uint32_t actor{}; // Render actor id; not the network seat.
    std::uint64_t player{}; // Actual opponent identity.
    std::uint32_t generation{}, round{}, map_generation{};

    constexpr bool operator==(const ConfirmedHitAttachment&) const = default;
};

// Duel roundClock is elapsed authoritative round ticks plus one. Unknown
// clocks, future ticks and previous-round events must use world fallback.
[[nodiscard]] inline constexpr bool current_hit_round(std::uint64_t snapshot_tick,
    std::uint64_t round_clock, std::uint64_t event_tick) noexcept
{
    return round_clock && round_clock - 1 <= snapshot_tick &&
        event_tick <= snapshot_tick && event_tick >= snapshot_tick - (round_clock - 1);
}

} // namespace aimval
