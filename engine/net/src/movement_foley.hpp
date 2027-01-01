#pragma once

#include "av/net/combat_loadout.hpp"
#include "av/net/events.hpp"

#include <algorithm>
#include <cmath>

namespace av::net {

struct MovementFoley {
    double stepTime = 0;
    std::optional<double> airbornePeak;
    std::uint32_t eventSeq = 0;

    void reset_movement() noexcept
    {
        stepTime = 0;
        airbornePeak.reset();
    }

    void advance(const sim::PlayerState& movement, bool wasGrounded, bool quiet,
                 const CombatLoadout& loadout, auto emit)
    {
        if (movement.ropeIndex >= 0) {
            reset_movement();
            return;
        }
        const auto fire = [&](FoleyCue cue, FoleyGait gait) { emit(cue, gait, ++eventSeq); };
        if (!movement.grounded) {
            airbornePeak = std::max(airbornePeak.value_or(movement.position.y), movement.position.y);
        } else {
            // Match DrillAudio's local landing threshold, including falls while walking or crouching.
            if (airbornePeak && *airbornePeak - movement.position.y >= 1.05) {
                fire(FoleyCue::land, FoleyGait::land);
            }
            airbornePeak.reset();
        }
        if (!quiet && wasGrounded && !movement.grounded &&
            movement.crouchAmount <= .5 && movement.velocity.y > 0) {
            fire(FoleyCue::jump, FoleyGait::jump);
        }
        const auto speed = std::hypot(movement.velocity.x, movement.velocity.z);
        const auto run = loadout.weapon().runSpeed *
            sim::weapon_movement_ratio(loadout.gun(), loadout.weapon());
        const auto walk = .6 * run;
        if (!quiet && wasGrounded && movement.grounded &&
            movement.crouchAmount <= .5 && speed >= (walk + run) * .5) {
            // Running cadence from app/site/next/js/OkAdunfX.js:33 @ f74986c.
            stepTime += sim::tick_seconds;
            if (stepTime >= .29) {
                stepTime -= .29;
                fire(FoleyCue::footstep, FoleyGait::run);
            }
        } else {
            stepTime = 0;
        }
    }
};

} // namespace av::net
