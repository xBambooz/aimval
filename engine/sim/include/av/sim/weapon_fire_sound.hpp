#pragma once

#include <array>
#include <string_view>

namespace av::sim {

// Read the discharge state before any kill refill. An empty result keeps the
// normal weapon route. Explicit base keys keep later snapshots from reclassifying a shot.
[[nodiscard]] inline std::string_view weapon_fire_sound(std::string_view weapon,
    int magazine, bool zoomed, int burst_remaining, bool alternate)
{
    // FXC_Vector_Fire has only Last_Fire. The native ADS ShotIndex reset is still unresolved.
    if (weapon == "stinger")
        return !zoomed || magazine == 0 ? "stinger.last" : "stinger";
    if (weapon == "outlaw") return magazine == 0 ? "outlaw.second" : "outlaw";
    if (weapon == "classic") return alternate ? "classic.alt" : "classic";
    if (weapon == "bucky") return alternate ? "bucky.alt" : "bucky";
    if (weapon == "bulldog") {
        constexpr std::array<std::string_view, 3> burst{"bulldog.burst3", "bulldog.burst2", "bulldog.burst1"};
        if (zoomed && burst_remaining >= 0 && burst_remaining < static_cast<int>(burst.size()))
            return burst[burst_remaining];
        return "bulldog";
    }
    return {};
}

} // namespace av::sim
