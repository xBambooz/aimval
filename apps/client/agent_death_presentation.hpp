#pragma once

#include "agents/agent_renderer.hpp"

#include <algorithm>

namespace aimval {

// Applies the death presentation fields shared by drill and online opponents. The enemy highlight
// stays enabled on the ragdoll and death animation until the body swaps to the corpse puck.
inline void apply_agent_death_presentation(av::agents::Instance& agent, double death_age,
                                           bool ragdoll)
{
    agent.dead = true;
    agent.death_age = static_cast<float>(death_age);
    agent.corpse_puck = !ragdoll || death_age >= 2.0;
    agent.puck_age = static_cast<float>(std::max(0.0, death_age - (ragdoll ? 2.0 : 0.0)));
    agent.aim_pitch_enabled = false;
}

} // namespace aimval
