#pragma once

// Turns the simulation's hand clip (tick based, predicted or replicated) into the viewmodel's
// continuous montage time, for Drill and Duels alike.

#include "ability_presentation.hpp"
#include "av/sim/abilities.hpp"
#include "av/sim/movement.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace aimval {

struct HandTracker {
    av::sim::HandClip clip{};
    double start{};
    double ended{-1};
    std::string_view trigger{"equip"};
    std::uint32_t serial{};
    double smoke_cast_age{-1};

    // `now` is the session's interpolated clock in seconds. Sets `ability` and replays the
    // item's equip once the hands are free again.
    std::string_view apply(const av::sim::HandPose& pose, double now, AbilityPlay& ability,
                           float& equip_seconds, float fire_seconds = -1.f)
    {
        ability = {};
        const double began = now - static_cast<double>(pose.ticks) * av::sim::tick_seconds;
        // A weapon switch ends the smoke outro: the new item's equip takes the hands.
        const bool switched = pose.clip == av::sim::HandClip::jettCOutro && equip_seconds >= 0 &&
            now - equip_seconds > began + av::sim::tick_seconds;
        if (pose.clip == av::sim::HandClip::none || switched) {
            if (clip != av::sim::HandClip::none) {
                const bool interrupted = switched || now < start ||
                    (equip_seconds >= 0 && now - equip_seconds > start + av::sim::tick_seconds) ||
                    (fire_seconds >= 0 && now - fire_seconds >= start);
                ended = interrupted ? -1 : now;
                trigger = return_trigger(clip);
            }
            clip = {};
            smoke_cast_age = -1;
            // A clock that went backwards (new round, replay seek) drops the old end.
            if (now < ended || (equip_seconds >= 0 && now - ended >= equip_seconds)) ended = -1;
            if (ended < 0) return "equip";
            equip_seconds = static_cast<float>(now - ended);
            return trigger;
        }
        // A tick of jitter is the same start, more than that is a new one.
        if (clip != pose.clip || std::abs(began - start) > 0.1) {
            // Cloudburst's authored outro blends in while the casting loop still
            // supplies the outgoing hands. It must not blend from a weapon pose.
            smoke_cast_age = clip == av::sim::HandClip::jettCCast &&
                pose.clip == av::sim::HandClip::jettCOutro && began >= start
                ? began - start : -1;
            clip = pose.clip;
            start = began;
            ++serial;
        }
        ability.montage = av::sim::hand_clip_name(clip);
        ability.seconds = static_cast<float>(std::max(0.0, now - start));
        ability.serial = serial;
        if (clip == av::sim::HandClip::jettCOutro && smoke_cast_age >= 0) {
            ability.outgoing_montage = av::sim::hand_clip_name(av::sim::HandClip::jettCCast);
            ability.outgoing_seconds = static_cast<float>(smoke_cast_age + ability.seconds);
        }
        return "equip";
    }

    // UnequipState.EquipSpeed selects the gun's ReadyingEffects slot on an automatic return.
    static std::string_view return_trigger(av::sim::HandClip last)
    {
        using enum av::sim::HandClip;
        switch (last) {
        case jettCOutro: case jettQ: case jettEN: case jettEE: case jettES: case jettEW:
        case reynaQ: case reynaEEnd: case razeQ: case razeXFire: case razeXTimeout: case hushC:
            return "fastEquip";
        case isoE: case hushXPop: case hushXTimeout:
            return "instantEquip";
        default:
            return "equip";
        }
    }
};

}
