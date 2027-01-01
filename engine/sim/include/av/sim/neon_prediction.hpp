#pragma once
#include "av/sim/abilities.hpp"
#include <cstdint>

namespace av::sim {

// A tick-matched movement baseline, not the presentation AbilityView.
struct NeonPrediction {
    std::uint64_t actor = 0;
    std::uint8_t buttons = 0;
    bool highGear = false, crouchHeld = false, groundLast = true;
    std::int64_t highGearAt = 0, highGearOff = -1, highGearAwayAt = 0;
    std::int64_t slideAt = -1, slideBuffer = -1, jumpAt = -1, landAt = -1, crouchAt = -1;
    double slideDirX = 0, slideDirZ = 0;
    NeonFuel fuel;
    bool operator==(const NeonPrediction&) const = default;

    static NeonPrediction capture(std::uint64_t actor, const AbilityState& state, std::uint8_t buttons)
    {
        return {actor, buttons, state.highGear, state.crouchHeld, state.groundLast,
            state.highGearAt, state.highGearOff, state.highGearAwayAt, state.slideAt,
            state.slideBuffer, state.jumpAt, state.landAt, state.crouchAt,
            state.slideDirX, state.slideDirZ, state.neonFuel};
    }

    [[nodiscard]] AbilityState restore() const
    {
        AbilityState state;
        state.agent = AgentId::neon;
        state.enabled = true;
        state.highGear = highGear;
        state.crouchHeld = crouchHeld;
        state.groundLast = groundLast;
        state.highGearAt = highGearAt;
        state.highGearOff = highGearOff;
        state.highGearAwayAt = highGearAwayAt;
        state.slideAt = slideAt;
        state.slideBuffer = slideBuffer;
        state.jumpAt = jumpAt;
        state.landAt = landAt;
        state.crouchAt = crouchAt;
        state.slideDirX = slideDirX;
        state.slideDirZ = slideDirZ;
        state.neonFuel = fuel;
        return state;
    }
};

} // namespace av::sim
