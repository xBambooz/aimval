#pragma once

#include <cstdint>

namespace av::net {

// History capacity is distinct from the maximum accepted visible shot age.
// Riot's published VALORANT 6.02 change reduced its server rewind limit to
// 140 ms. AimVal applies that limit to its existing visible ShotView time,
// retaining its existing current-state fallback (not claiming Riot's exact
// rejection/clamping behavior).
// https://playvalorant.com/en-gb/news/game-updates/valorant-patch-notes-6-02/
inline constexpr std::uint64_t rewindHistoryTicks = 32;
inline constexpr std::uint64_t rewindTickRate = 128;
inline constexpr std::uint64_t rewindLimitMilliseconds = 140;
inline constexpr std::uint64_t rewindFractionUnits = 65'536;
inline constexpr std::uint64_t maxRewindAgeQ16 =
    rewindLimitMilliseconds * rewindTickRate * rewindFractionUnits / 1000;

enum class RewindValidation {
    accepted,
    outside_snapshot_pair,
    future_snapshot_pair,
    snapshot_pair_too_old,
    visible_age_over_limit,
};

// Validate ordering before subtracting, and bound the endpoint age before
// multiplying. This avoids unsigned underflow and overflow even for untrusted
// uint64 ticks. The cap is on visible shot age, not RTT or endpoint age.
[[nodiscard]] constexpr RewindValidation validate_rewind_view(
    std::uint64_t now, std::uint64_t viewTick, std::uint16_t fraction,
    std::uint64_t first, std::uint64_t last) noexcept
{
    if (first > viewTick || viewTick > last || (viewTick == last && fraction != 0))
        return RewindValidation::outside_snapshot_pair;
    if (last > now)
        return RewindValidation::future_snapshot_pair;
    if (now - first > rewindHistoryTicks)
        return RewindValidation::snapshot_pair_too_old;

    // The prior checks imply viewTick <= now and now - viewTick <= 32.
    // If viewTick == now, it is the last endpoint and fraction must be zero.
    const auto ageQ16 = (now - viewTick) * rewindFractionUnits - fraction;
    return ageQ16 <= maxRewindAgeQ16 ? RewindValidation::accepted
                                    : RewindValidation::visible_age_over_limit;
}

} // namespace av::net
