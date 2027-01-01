#pragma once

#include "av/net/client_types.hpp"

namespace av::net {

// Reads the ability state a snapshot carries.
inline auto kit_flags(sim::AbilityView& v)
{
    return std::array{&v.enabled, &v.tailwindPrimed, &v.tailwindDashing, &v.updraftActive,
        &v.gliding, &v.bladestormActive, &v.highGear, &v.sprinting, &v.sliding, &v.holstered,
        &v.chamberActive, &v.fireBlocked, &v.reynaDismissing, &v.reynaHandsBusy,
        &v.isoFocused, &v.isoShield, &v.isoHandsBusy, &v.razeLauncher, &v.razeHandsBusy,
        &v.razeSatchelActive, &v.razeSatchelArmed, &v.razeUltUsed,
        &v.hushHandsBusy, &v.hushFlowActive, &v.hushDiceOut[0], &v.hushDiceOut[1], &v.hushUltOut,
        &v.hushPulled, &v.hushConcussed, &v.hushLifted, &v.hushBlinded};
}

inline auto kit_counts(sim::AbilityView& v)
{
    return std::array{&v.updraftCharges, &v.tailwindCharges, &v.cloudburstCharges,
                      &v.blades, &v.headhunterAmmo, &v.tourdeforceAmmo, &v.reynaCharges,
                      &v.isoCharges, &v.razeCharges,
                      &v.hushEquipping, &v.hushFlowCharges, &v.hushDiceCharges[0],
                      &v.hushDiceCharges[1], &v.hushUltCharges};
}

inline auto kit_timers(sim::AbilityView& v)
{
    return std::array{&v.reynaDismissSeconds, &v.reynaOverheal, &v.reynaRecoverySeconds,
                      &v.isoFocusSeconds, &v.isoCastSeconds, &v.razeUltSeconds,
                      &v.hushUltSeconds};
}

// Bits for windup, dash, two dice, orb, three bursts, the pull and the lift hit.
// Ticks are 32 bit like the snapshot's, positions millimeters, velocities centimeters per second.
inline bool get_hush_world(Reader& in, sim::HushWorld& w)
{
    using Die = sim::AbilityState::HushDiePhase;
    std::uint16_t bits = 0;
    if (!in.get(bits) || bits >= 1024) return false;
    const auto tick = [&](std::int64_t& t) {
        std::uint32_t value = 0;
        if (!in.get(value)) return false;
        t = value;
        return true;
    };
    const auto position = [&](sim::Vec3& p) {
        for (int axis = 0; axis < 3; ++axis) {
            std::int32_t mm = 0;
            if (!in.get(mm)) return false;
            p[axis] = mm / 1000.0;
        }
        return true;
    };
    const auto velocity = [&](sim::Vec3& v) {
        for (int axis = 0; axis < 3; ++axis) {
            std::int16_t cm = 0;
            if (!in.get(cm)) return false;
            v[axis] = cm / 100.0;
        }
        return true;
    };
    if ((bits & 1) && (!tick(w.flowSince) || !position(w.flowAnchor))) return false;
    if ((bits & 2) && !tick(w.flowDashAt)) return false;
    for (int i = 0; i < 2; ++i) if (bits & (4 << i)) {
        auto& die = w.dice[i];
        std::uint8_t phase = 0;
        if (!in.get(phase) || phase == 0 || phase > static_cast<std::uint8_t>(Die::windup)
            || !in.get(die.bounces) || !tick(die.since) || !position(die.position) || !velocity(die.velocity)) return false;
        die.phase = static_cast<Die>(phase);
    }
    if (bits & 16) {
        auto& orb = w.orb.emplace();
        if (!tick(orb.born) || !position(orb.position) || !velocity(orb.velocity)) return false;
    }
    for (int i = 0; i < 3; ++i) if ((bits & (32 << i))
        && (!tick(w.bursts[i].tick) || !position(w.bursts[i].position))) return false;
    if ((bits & 512) && !tick(w.liftHitAt)) return false;
    w.pulled = (bits & 256) != 0;
    w.active = true;
    return true;
}

// Where Raze's satchel and rocket are, for their sounds. Sent only for a seat playing Raze.
inline bool get_raze(Reader& in, sim::AbilityView& v)
{
    const auto point = [&](sim::Vec3& p) {
        for (int axis = 0; axis < 3; ++axis) {
            std::int32_t cm;
            if (!in.get(cm)) return false;
            p[axis] = cm / 100.0;
        }
        return true;
    };
    const auto tick = [&](std::int64_t& t) {
        std::int32_t value;
        if (!in.get(value)) return false;
        t = value;
        return true;
    };
    std::uint8_t bits;
    if (!in.get(bits) || bits > 7) return false;
    v.razeSatchelStuck = (bits & 1) != 0;
    v.razeSatchelBoomArmed = (bits & 2) != 0;
    v.razeRocketActive = (bits & 4) != 0;
    return point(v.razeSatchelPosition) && tick(v.razeSatchelBoomTick) && point(v.razeRocketPosition)
        && point(v.razeRocketBoomPosition) && tick(v.razeRocketBoomTick);
}

inline bool decode_kits(Reader& in, ArenaKits& kits)
{
    std::uint8_t forced, selected;
    if (!in.get(kits.mask) || (kits.mask & 0x01) || !in.get(forced) || forced > 1
        || !in.get(selected) || selected > 7 || (selected && !(kits.mask & (1u << selected))))
        return false;
    kits.selected = static_cast<sim::AgentId>(selected);
    kits.forceDefault = forced != 0;
    if (!kits.mask) return in.rest.empty();
    for (std::size_t i = 0; i < roomCapacity; ++i) {
        auto& v = kits.seats[i];
        std::uint8_t id, count, weapon;
        std::uint32_t flags, ms;
        if (!in.get(id) || id > 7 || (id && !(kits.mask & (1u << id)))
            || !in.get(kits.buttons[i]) || !in.get(flags)) return false;
        v.agent = static_cast<sim::AgentId>(id);
        for (auto flag : kit_flags(v)) {
            *flag = (flags & 1) != 0;
            flags >>= 1;
        }
        if (flags || v.enabled != (id != 0)) return false;
        const auto counts = kit_counts(v);
        for (std::size_t n = 0; n < counts.size(); ++n) {
            if (!in.get(count)) return false;
            *counts[n] = count;
        }
        const auto timers = kit_timers(v);
        for (std::size_t n = 0; n < timers.size(); ++n) {
            if (!in.get(ms)) return false;
            *timers[n] = ms / 1000.0;
        }
        std::int16_t flowRingMs;
        if (!in.get(flowRingMs)) return false;
        v.hushFlowRing = flowRingMs / 1000.0;
        std::uint8_t hasOrb;
        if (!in.get(hasOrb) || hasOrb > 1) return false;
        if (hasOrb) {
            auto& orb = v.reynaOrbs.emplace_back();
            if (!in.get(orb.id) || !in.get(orb.until)) return false;
            for (int axis = 0; axis < 3; ++axis) {
                std::int32_t mm;
                if (!in.get(mm)) return false;
                orb.position[axis] = mm / 1000.0;
            }
        }
        if (!in.get(weapon) || weapon > 2) return false;
        v.chamberWeapon = weapon == 1 ? "headhunter" : weapon == 2 ? "tourdeforce" : "";
        v.abilityWeapon = v.bladestormActive ? "bladestorm" : v.chamberWeapon;
    }
    for (auto& v : kits.seats) {
        std::uint8_t clip;
        std::uint16_t ticks;
        if (!in.get(clip) || clip >= static_cast<std::uint8_t>(sim::HandClip::count) || !in.get(ticks)) return false;
        v.hands = {static_cast<sim::HandClip>(clip), ticks};
        if (v.agent == sim::AgentId::hush && !get_hush_world(in, v.hushWorld)) return false;
        if (v.agent == sim::AgentId::raze && !get_raze(in, v)) return false;
    }
    return in.rest.empty();
}

} // namespace av::net
