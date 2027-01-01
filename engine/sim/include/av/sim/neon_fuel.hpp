#pragma once

#include <cstdint>
#include <optional>

namespace av::sim {

// Finite High Gear resource. Riot 11.08:
// 16 seconds of full High Gear, 60 seconds to passively refill. Riot 12.09
// restricts kill refills to Overdrive; 4.08 established a full refill.
// The ultimate state machine is intentionally not implemented here.
class NeonFuel {
public:
    enum class Mode : std::uint8_t { unlimitedPractice, finite };
    // Exact rational values at AimVal's 128 Hz tick rate. Full is the LCM of
    // 16*128 and 60*128, so no floating-point accumulation or rounding drift.
    static constexpr std::uint32_t ticksPerSecond = 128;
    static constexpr std::uint32_t full = 30720;
    static constexpr std::uint32_t drainTicks = 16 * ticksPerSecond;
    static constexpr std::uint32_t rechargeTicks = 60 * ticksPerSecond;
    static constexpr std::uint32_t drainPerTick = full / drainTicks;
    static constexpr std::uint32_t rechargePerTick = full / rechargeTicks;
    static_assert(full % drainTicks == 0 && full % rechargeTicks == 0);

    constexpr NeonFuel() = default;
    constexpr explicit NeonFuel(Mode mode) : mode_(mode) {}
    [[nodiscard]] constexpr Mode mode() const { return mode_; }
    [[nodiscard]] constexpr std::uint32_t units() const { return units_; }
    [[nodiscard]] constexpr bool empty() const { return units_ == 0; }
    [[nodiscard]] static constexpr std::optional<NeonFuel> from_units(Mode mode, std::uint32_t units)
    {
        if ((mode != Mode::finite && mode != Mode::unlimitedPractice) || units > full ||
            (mode == Mode::unlimitedPractice && units != full)) return std::nullopt;
        NeonFuel result(mode);
        result.units_ = units;
        return result;
    }

    // The ability state machine must select an eligible consuming or
    // passive-refill tick. Equip/holster boundaries, activation thresholds,
    // pauses and Overdrive consumption are deliberately not inferred here.
    constexpr void advance_non_ultimate_tick(bool consuming)
    {
        if (mode_ == Mode::unlimitedPractice) return;
        if (consuming) {
            units_ = units_ >= drainPerTick ? units_ - drainPerTick : 0;
        } else {
            const auto remaining = full - units_;
            units_ += remaining < rechargePerTick ? remaining : rechargePerTick;
        }
    }

    // Only the authority calls this after confirming a kill, and supplies
    // whether Overdrive was active at that kill. Prediction cannot grant fuel
    // from a local hit or predicted kill. Refill is idempotent.
    constexpr void confirmed_kill(bool overdriveActive)
    {
        if (mode_ == Mode::finite && overdriveActive) units_ = full;
    }

    constexpr bool operator==(const NeonFuel&) const = default;

private:
    Mode mode_ = Mode::unlimitedPractice;
    std::uint32_t units_ = full;
};

} // namespace av::sim
