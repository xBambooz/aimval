#pragma once

#include "av/sim/drill_round.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace aimval {

// Both live network samples and offline drills feed the renderer the same
// action clock. Asset/animation selection remains in the common 3P renderer.
struct ActorActions {
    float fire_seconds = -1.f, reload_seconds = -1.f, equip_seconds = -1.f;
    bool firing = false, reloading = false, equipping = false;
};

[[nodiscard]] inline ActorActions actor_actions(double fire, bool reloading, double reload,
                                                bool equipping, double equip)
{
    const auto seconds = [](double value) {
        return std::isfinite(value) && value >= 0. ? static_cast<float>(value) : -1.f;
    };
    ActorActions result;
    result.fire_seconds = seconds(fire);
    result.reloading = reloading;
    result.reload_seconds = reloading ? seconds(reload) : -1.f;
    result.equipping = equipping;
    result.equip_seconds = equipping ? seconds(equip) : -1.f;
    result.firing = result.fire_seconds >= 0.f &&
        fire <= (av::sim::tick_rate / 10) * av::sim::tick_seconds;
    return result;
}

template <class Instance>
inline void apply_actor_actions(Instance& actor, const ActorActions& actions)
{
    actor.fire_seconds = actions.fire_seconds;
    actor.firing = actions.firing;
    actor.reloading = actions.reloading;
    actor.reload_seconds = actions.reload_seconds;
    actor.equipping = actions.equipping;
    actor.equip_seconds = actions.equip_seconds;
}

[[nodiscard]] inline ActorActions drill_actor_actions(const av::sim::DrillBot& bot, double render_tick)
{
    if (!bot.alive || bot.heldWeapon.empty()) return {};
    const auto age = [&](std::int64_t event) {
        if (event < 0 || static_cast<std::uint64_t>(event) < bot.bornTick) return -1.;
        return std::max(0., render_tick - static_cast<double>(event)) * av::sim::tick_seconds;
    };
    const auto reload = age(bot.reloadStartTick);
    return actor_actions(age(bot.lastWeaponFireTick), bot.reloading && reload >= 0., reload,
                         false, -1.);
}

struct DrillActorPosePresentation {
    std::string_view motion;
    double gait_time{};
    bool grounded = true;
    bool snapshot_gait = true;
};

[[nodiscard]] inline DrillActorPosePresentation drill_actor_pose_presentation(
    const av::sim::DrillBot& bot, const av::sim::DrillBodies::Pose& pose)
{
    DrillActorPosePresentation result{bot.body ? bot.body->animation_motion() :
        std::string_view("stand"), pose.walkTime};
    if (!av::sim::drill_native_motion(result.motion)) return result;
    if (pose.airPhase >= 1 && pose.airPhase <= 3) {
        const bool crouched = pose.crouch > .5 || result.motion.starts_with("crouch");
        result.motion = pose.airPhase == 1 ? (crouched ? "crouchJump" : "jump")
            : pose.airPhase == 2 ? (crouched ? "crouchFall" : "fall") : "land";
        result.grounded = pose.airPhase == 3;
        result.snapshot_gait = false; // the authored phase is known; don't infer it from velocity
        result.gait_time = pose.airTime +
            (pose.airPhase == 1 ? av::sim::drillAirJumpLeadSeconds : 0.);
    }
    return result;
}

} // namespace aimval
