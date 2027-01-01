#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace av::audio {

// Play_Paprika_* event names (and Play_Buff_Blind_Base), mixed by private/apps/import/hush_audio.mjs
// into media/hush/<cue>-<1p|3p>-<n>.wav. A cue without a 3p file sounds the same to everyone.
inline constexpr std::array<std::string_view, 52> hush_cue_names{
    "abilc_dash_anchor_charge", "abilc_dash_anchor_explo", "abilc_dash_cast", "abilc_dash_cast_launch",
    "abilc_dash_cast_windup", "abilc_dash_inair_loop_01", "abilc_dash_inair_loop_start",
    "abile_pull_bounce", "abile_pull_cast", "abile_pull_cast_uh", "abile_pull_cast_uh_loop",
    "abile_pull_displace_1p", "abile_pull_equip", "abile_pull_explo", "abile_pull_land",
    "abile_pull_projectile_loop", "abile_pull_projectile_loop_redirected", "abile_pull_redirect",
    "abile_pull_redirect_hover", "abile_pull_slam", "abile_pull_timeout", "abile_pull_windup",
    "abile_pull_windup_end", "abilq_flash_blinded", "abilq_flash_bounce", "abilq_flash_cast",
    "abilq_flash_cast_uh", "abilq_flash_cast_uh_loop", "abilq_flash_equip", "abilq_flash_equip_b",
    "abilq_flash_explo", "abilq_flash_projectile_loop", "abilq_flash_projectile_loop_redirect",
    "abilq_flash_redirect", "abilq_flash_redirect_hover", "abilq_flash_timeout",
    "abilq_flash_windup_loop", "abilx_levitate_cast", "abilx_levitate_detained_loop",
    "abilx_levitate_equip", "abilx_levitate_equip_b", "abilx_levitate_equip_idle",
    "abilx_levitate_equip_quick", "abilx_levitate_explo", "abilx_levitate_explo_b_hitconfirm",
    "abilx_levitate_explo_c_snap", "abilx_levitate_explo_zone", "abilx_levitate_explo_zone_end",
    "abilx_levitate_projectile_loop", "abilx_levitate_projectile_tendrils", "abilx_levitate_timeout",
    "blind_base"};

// Raze and Iso events mixed the same way into media/<agent>/.
inline constexpr std::array<std::string_view, 21> kit_cue_names{
    "raze/satchel_throw", "raze/satchel_attach", "raze/satchel_readybeep",
    "raze/satchel_charge_explo_lv2", "raze/satchel_explosionsmall_1st", "raze/rocket_firstequip_tp",
    "raze/rocket_quickequip", "raze/rocketlauncher_fire", "raze/rocket_launcher_explo",
    "raze/rocket_launcher_projectile_loop",
    "iso/equip_revised", "iso/charge_os", "iso/charging", "iso/orb_shield_form", "iso/ready",
    "iso/orb_aura", "iso/end", "iso/shield_break", "iso/shield_timeout", "iso/orb_shot_seq",
    "iso/orb_shield_refresh"};

inline constexpr unsigned hush_variants = 6;

inline std::string hush_clip(std::string_view cue, bool third, unsigned variant)
{
    return (cue.find('/') == std::string_view::npos ? "media/hush/" : "media/") + std::string(cue) + (third ? "-3p-" : "-1p-") + std::to_string(variant + 1) + ".wav";
}

inline std::vector<std::string> hush_references()
{
    std::vector<std::string> files;
    for (const auto cue : hush_cue_names)
        for (const bool third : {false, true})
            for (unsigned i = 0; i < hush_variants; ++i) files.push_back(hush_clip(cue, third, i));
    for (const auto cue : kit_cue_names)
        for (const bool third : {false, true})
            for (unsigned i = 0; i < hush_variants; ++i) files.push_back(hush_clip(cue, third, i));
    return files;
}

}
