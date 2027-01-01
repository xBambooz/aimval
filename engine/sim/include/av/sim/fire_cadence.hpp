#pragma once

#include <cstdint>
#include <optional>
#include <limits>

namespace av::sim {

// Fractional nominal-rate phase relative to the last actual shot tick.
// Q32 fixed point makes the phase independent of the gun tick's local epoch
// and directly serializable; all shots remain on actual simulation ticks.
struct NominalFireCadence {
    static constexpr std::uint64_t scale = std::uint64_t{1} << 32;
    static constexpr double tolerance = 1e-6;

    // Nonempty (including zero) means uninterrupted cadence is established.
    std::optional<std::uint32_t> lag;
    std::uint64_t period{};

    constexpr void reset() noexcept { lag.reset(); period = 0; }

    constexpr void configure(double ticks_per_shot) noexcept
    {
        if (!(ticks_per_shot >= 1 && ticks_per_shot < 1000000)) {
            reset();
            return;
        }
        const auto q = static_cast<std::uint64_t>(ticks_per_shot * scale + .5);
        if (q != period) { reset(); period = q; }
    }

    [[nodiscard]] constexpr std::uint64_t next_ticks() const noexcept
    {
        if (!period) return 1;
        const auto remaining = period - lag.value_or(0);
        return (remaining + scale - 1) / scale;
    }

    [[nodiscard]] constexpr bool ready(std::int64_t now, std::int64_t last_actual_tick) const noexcept
    {
        if (now < last_actual_tick) return false;
        return std::uint64_t(now) - std::uint64_t(last_actual_tick) >= next_ticks();
    }

    constexpr void commit(std::int64_t now, std::int64_t last_actual_tick) noexcept
    {
        if (!period || !ready(now, last_actual_tick)) { lag.reset(); return; }
        const auto elapsed = std::uint64_t(now) - std::uint64_t(last_actual_tick);
        // A pause, reload or long stall anchors the phase at the actual new
        // shot. Never bank missed shots or multiply an unbounded epoch delta.
        if (elapsed != next_ticks()) { lag = 0; return; }
        const auto late = elapsed * scale + lag.value_or(0) - period;
        lag = static_cast<std::uint32_t>(late);
    }
};

} // namespace av::sim
