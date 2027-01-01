#pragma once

#include "av/net/client.hpp"

#include <algorithm>
#include <cmath>

namespace aimval::observed_presentation {

inline const av::net::ObservedSample& sample(const av::net::ObservedView& view)
{
    return view.fraction >= 1. ? view.newer : view.older;
}

inline double tick(const av::net::ObservedSample& sample)
{
    return double(sample.pose ? sample.pose->presentationTick : sample.tick);
}

inline double tick(const av::net::ObservedView& view)
{
    if (view.fraction >= 1.) return tick(view.newer);
    if (view.older.duel.paused || view.newer.duel.paused ||
        bool(view.older.pose) != bool(view.newer.pose))
        return tick(view.older);
    return std::lerp(tick(view.older), tick(view.newer), view.fraction);
}

inline bool same_weapon(const av::net::ObservedView& view)
{
    return view.older.player.weapon.slot == view.newer.player.weapon.slot &&
        view.older.duel.weapon == view.newer.duel.weapon;
}

inline av::sim::ViewAngles camera_recoil(const av::net::ObservedView& view)
{
    const auto& state = sample(view);
    if (!state.pose || !state.player.weapon.health) return {};
    if (!view.older.pose || !view.newer.pose || !same_weapon(view))
        return state.pose->cameraRecoil;
    const auto& older = view.older.pose->cameraRecoil;
    const auto& newer = view.newer.pose->cameraRecoil;
    return {std::lerp(older.yaw, newer.yaw, view.fraction),
            std::lerp(older.pitch, newer.pitch, view.fraction)};
}

inline double elapsed(const av::net::ObservedView& view)
{
    return std::max(0., tick(view) - tick(sample(view)));
}

inline double shot_age_ticks(const av::net::ObservedSample& sample)
{
    const auto age = sample.player.weapon.fireAge;
    return age >= av::net::fireAgeBias && age < 65535 ? age - av::net::fireAgeBias : -1.;
}

inline const av::net::ObservedSample& shot_sample(const av::net::ObservedView& view)
{
    const auto age = shot_age_ticks(view.newer);
    if (view.fraction < 1. && same_weapon(view) && age >= 0. &&
        tick(view.newer) - age <= tick(view))
        return view.newer;
    return sample(view);
}

inline std::optional<double> death_age(const av::net::ObservedView& view)
{
    const auto& state = sample(view);
    if (!state.player.weapon.slot || state.player.weapon.health || !state.duel.deathTick ||
        state.duel.phase == av::net::DuelPhase::complete)
        return std::nullopt;
    return std::max(0., tick(view) - double(state.duel.deathTick)) * av::sim::tick_seconds;
}

} // namespace aimval::observed_presentation
