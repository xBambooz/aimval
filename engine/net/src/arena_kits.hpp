#pragma once

#include "av/net/rooms.hpp"

namespace av::net {

// Snapshot companion. Only values cross the wire, never pointers or native struct padding.
inline auto kit_flags(sim::AbilityView& v)
{
    return std::array{&v.enabled, &v.tailwindPrimed, &v.tailwindDashing, &v.updraftActive,
        &v.gliding, &v.bladestormActive, &v.highGear, &v.sprinting, &v.sliding, &v.holstered,
        &v.chamberActive, &v.fireBlocked, &v.reynaDismissing, &v.reynaHandsBusy,
        &v.isoFocused, &v.isoShield, &v.isoHandsBusy, &v.razeLauncher, &v.razeHandsBusy,
        &v.razeSatchelActive, &v.razeSatchelArmed, &v.razeUltUsed};
}

inline auto kit_counts(sim::AbilityView& v)
{
    return std::array{&v.updraftCharges, &v.tailwindCharges, &v.cloudburstCharges,
                      &v.blades, &v.headhunterAmmo, &v.tourdeforceAmmo, &v.reynaCharges,
                      &v.isoCharges, &v.razeCharges};
}

inline auto kit_timers(sim::AbilityView& v)
{
    return std::array{&v.reynaDismissSeconds, &v.reynaOverheal, &v.reynaRecoverySeconds,
                      &v.isoFocusSeconds, &v.isoCastSeconds, &v.razeUltSeconds};
}

inline std::string encode_kits(ArenaKits& kits)
{
    Writer out;
    out.put(kits.mask);
    out.put<std::uint8_t>(kits.forceDefault);
    out.put(static_cast<std::uint8_t>(kits.selected));
    if (!kits.mask) return out.data;
    for (std::size_t i = 0; i < roomCapacity; ++i) {
        auto& v = kits.seats[i];
        out.put(static_cast<std::uint8_t>(v.agent));
        out.put(kits.buttons[i]);
        std::uint32_t flags = 0, bit = 1;
        for (auto flag : kit_flags(v)) {
            if (*flag) flags |= bit;
            bit <<= 1;
        }
        out.put(flags);
        for (auto value : kit_counts(v)) out.put(static_cast<std::uint8_t>(*value));
        for (auto value : kit_timers(v)) out.put(static_cast<std::uint32_t>(*value * 1000));
        out.put<std::uint8_t>(!v.reynaOrbs.empty());
        if (!v.reynaOrbs.empty()) {
            const auto& orb = v.reynaOrbs.front();
            out.put(orb.id);
            out.put(orb.until);
            for (int axis = 0; axis < 3; ++axis)
                out.put(static_cast<std::int32_t>(std::lround(orb.position[axis] * 1000)));
        }
        out.put<std::uint8_t>(v.chamberWeapon == "headhunter" ? 1 : v.chamberActive ? 2 : 0);
    }
    return out.data;
}

inline bool decode_kits(Reader& in, ArenaKits& kits)
{
    std::uint8_t forced, selected;
    if (!in.get(kits.mask) || (kits.mask & 0x81) || !in.get(forced) || forced > 1
        || !in.get(selected) || selected > 6 || (kits.mask ? !(kits.mask & (1u << selected)) : selected != 0))
        return false;
    kits.selected = static_cast<sim::AgentId>(selected);
    kits.forceDefault = forced != 0;
    if (!kits.mask) return in.rest.empty();
    for (std::size_t i = 0; i < roomCapacity; ++i) {
        auto& v = kits.seats[i];
        std::uint8_t id, count, weapon;
        std::uint32_t flags, ms;
        if (!in.get(id) || id > 6 || (id && !(kits.mask & (1u << id)))
            || !in.get(kits.buttons[i]) || !in.get(flags)) return false;
        v.agent = static_cast<sim::AgentId>(id);
        for (auto flag : kit_flags(v)) {
            *flag = (flags & 1) != 0;
            flags >>= 1;
        }
        if (flags || v.enabled != (id != 0)) return false;
        for (auto value : kit_counts(v)) {
            if (!in.get(count)) return false;
            *value = count;
        }
        for (auto value : kit_timers(v)) {
            if (!in.get(ms)) return false;
            *value = ms / 1000.0;
        }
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
    return in.rest.empty();
}

} // namespace av::net
