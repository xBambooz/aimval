#pragma once

#include <cstdint>
#include <string_view>

namespace av::audio {

// Each callback submits all authored rows/layers of ONE action source.
// Once any row starts, don't overlay a second complete fallback action.
// Only source selection is exclusive: no global cooldown or clip-name
// deduplication, so different events and intentional simultaneous layers play.
template<class Imported, class Fallback>
[[nodiscard]] constexpr bool play_exclusive_action(Imported&& imported, Fallback&& fallback)
{
    return imported() || fallback();
}

// A simulation action stamp is monotonic within one actor/life/equip epoch.
// Reconciliation may temporarily expose an older or absent action. That is
// not a new action and must never lower the heard watermark. The caller
// explicitly resets/baselines the watermark at true presentation epochs.
[[nodiscard]] constexpr bool consume_action_stamp(std::int64_t& newest,
                                                  std::int64_t stamp,
                                                  std::int64_t now)
{
    if (stamp < 0 || stamp > now || stamp <= newest) return false;
    newest = stamp;
    return true;
}

enum class LocalWeaponAudioRoute { shot, melee_action, ability };

// The generic shots counter includes melee damage samples. Only guns own a
// sound at that point; melee already presents the authored swing at its stamp.
[[nodiscard]] constexpr LocalWeaponAudioRoute local_weapon_audio_route(
    std::string_view weapon, bool ability_weapon)
{
    if (ability_weapon) return LocalWeaponAudioRoute::ability;
    if (weapon == "melee" || weapon == "knife") return LocalWeaponAudioRoute::melee_action;
    return LocalWeaponAudioRoute::shot;
}

} // namespace av::audio
