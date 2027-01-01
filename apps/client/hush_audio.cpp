// Hush's sounds, driven only by changes in her AbilityView so Drill, hosted and joined Duels agree.
// Which event plays when is taken from the game's Paprika effect and ability blueprints.
#include "drill_audio.hpp"

#include "av/audio/hush_cues.hpp"

#include <algorithm>
#include <cmath>
#include <glm/geometric.hpp>

namespace aimval {
namespace {
// The mixed files keep 18 dB of headroom; 0.4 is the level of the other ability sounds.
constexpr float hush_gain = .4f * 7.943f;
}

void DrillAudio::play_hush(std::string_view cue, const AbilitySpatial* spatial, const av::sim::Vec3* at,
                           av::audio::VoiceGroup voice, unsigned delayMs, bool loop)
{
    bool third = spatial != nullptr;
    unsigned count = 0;
    for (;;) {
        count = 0;
        while (count < av::audio::hush_variants
               && bank_.resolve(av::audio::hush_clip(cue, third, count))) ++count;
        if (count || !third) break;
        third = false;
    }
    const std::string key = (cue.find('/') == std::string_view::npos ? "media/hush/" : "media/") + std::string(cue) + (spatial ? "-3p" : "-1p");
    ++ability_requested[key];
    if (spatial) ++remote_ability_requested[key];
    if (!count) return;
    const unsigned variant = count > 1 ? ability_variants_[0]++ % count : 0;
    av::audio::SpatialMix mix{1.f, 1.f};
    std::optional<glm::vec3> origin;
    if (at || spatial) {
        origin = at ? glm::vec3(*at) : spatial->source;
        mix = bank_.spatial_mix(av::audio::Cue::step, listener_, *origin, spatial && spatial->occluded);
        mix.pitch = bank_.elevation_pitch(origin->y - listener_.y);
        if (mix.gain <= 0 && !loop) return;
    }
    const auto path = bank_.resolve(av::audio::hush_clip(cue, third, variant));
    if (path && mixer.play(*path, hush_gain * mix.gain, mix.pitch, origin, voice, delayMs, loop, 0,
                           mix.low_pass_hz)) {
        ++ability_played[key];
        if (spatial) ++remote_ability_played[key];
    }
}

void DrillAudio::step_hush(AbilityTracker& tracker, const av::sim::AbilityView& view,
                           const av::sim::PlayerState& player, std::uint64_t tick,
                           const AbilitySpatial* spatial)
{
    using av::audio::VoiceGroup;
    if (tracker.hush_tick == tick) return;
    const auto group = [spatial](VoiceGroup own) {
        constexpr auto offset = static_cast<int>(VoiceGroup::remote_hush_die0)
            - static_cast<int>(VoiceGroup::hush_die0);
        return spatial ? static_cast<VoiceGroup>(static_cast<int>(own) + offset) : own;
    };
    const bool fresh = tracker.hush_tick == UINT64_MAX || tick < tracker.hush_tick;
    if (tracker.hush_tick != UINT64_MAX && tick < tracker.hush_tick) {
        for (const auto own : {VoiceGroup::hush_die0, VoiceGroup::hush_die1, VoiceGroup::hush_body,
                               VoiceGroup::hush_orb, VoiceGroup::hush_equip, VoiceGroup::hush_status,
                               VoiceGroup::hush_zone}) mixer.stop(group(own));
        tracker.hush_in_air = false;
        tracker.hush_zone_until = -1;
    }
    tracker.hush_tick = tick;
    const auto was = std::exchange(tracker.hush, view);
    if (fresh) return;
    const auto& world_now = view.hushWorld;
    const auto& world_was = was.hushWorld;

    const bool own = !spatial;
    const auto oneshot = own ? VoiceGroup::general : VoiceGroup::remote_action;
    const auto hands = [&](std::string_view cue, VoiceGroup voice, unsigned delay = 0, bool loop = false) {
        play_hush(cue, spatial, nullptr, voice, delay, loop);
    };
    const auto world = [&](std::string_view cue, const av::sim::Vec3& at, VoiceGroup voice,
                           unsigned delay = 0, bool loop = false) {
        play_hush(cue, spatial, &at, voice, delay, loop);
    };
    const auto follow = [&](VoiceGroup voice, const av::sim::Vec3& at) {
        const glm::vec3 point(at);
        const auto mix = bank_.spatial_mix(av::audio::Cue::step, listener_, point,
                                           spatial && spatial->occluded);
        mixer.move(voice, point, hush_gain * mix.gain);
    };

    // C: the anchor is shown at the press, the push comes when the windup ring closes.
    const auto body = group(VoiceGroup::hush_body);
    const bool winding = view.hushFlowRing >= 0, wound = was.hushFlowRing >= 0;
    if (winding && !wound) {
        world("abilc_dash_anchor_charge", world_now.flowAnchor, oneshot);
        world("abilc_dash_anchor_explo", world_now.flowAnchor, oneshot, 500);
        hands("abilc_dash_cast", oneshot);
        hands("abilc_dash_cast_windup", body, 0, true);
    } else if (!winding && wound) {
        mixer.stop(body);
        if (view.hushFlowActive) {
            hands("abilc_dash_cast_launch", oneshot);
            hands("abilc_dash_inair_loop_01", body, 0, true);
            if (own) hands("abilc_dash_inair_loop_start", body, 200);
            tracker.hush_in_air = true;
            tracker.hush_airborne = false;
        }
    }
    if (tracker.hush_in_air) {
        if (!player.grounded) tracker.hush_airborne = true;
        else if (tracker.hush_airborne || !view.hushFlowActive) {
            mixer.stop(body);
            tracker.hush_in_air = false;
        }
        if (spatial) follow(body, av::sim::Vec3(spatial->source));
    }

    // Q and E. Phase: 0 none, 1 thrown, 2 held, 3 sent, 4 charging.
    for (std::size_t i = 0; i < 2; ++i) {
        const auto voice = group(i == 0 ? VoiceGroup::hush_die0 : VoiceGroup::hush_die1);
        const int phase = static_cast<int>(world_now.dice[i].phase), before = static_cast<int>(world_was.dice[i].phase);
        const auto& at = world_now.dice[i].position;
        const bool q = i == 0;
        if (world_now.dice[i].bounces > world_was.dice[i].bounces)
            world(q ? "abilq_flash_bounce" : "abile_pull_bounce", at, oneshot);
        if (phase != before) {
            mixer.stop(voice);
            if (phase == 1) {
                if (before == 0) hands(q ? "abilq_flash_cast" : "abile_pull_cast", oneshot);
                world(q ? "abilq_flash_projectile_loop" : "abile_pull_projectile_loop", at, voice, 0, true);
            } else if (phase == 2 && own) {
                hands(q ? "abilq_flash_cast_uh" : "abile_pull_cast_uh", oneshot);
                hands(q ? "abilq_flash_cast_uh_loop" : "abile_pull_cast_uh_loop", voice, 0, true);
            } else if (phase == 3) {
                if (before == 2) hands(q ? "abilq_flash_redirect_hover" : "abile_pull_redirect_hover", oneshot);
                else hands(q ? "abilq_flash_redirect" : "abile_pull_redirect", oneshot);
                world(q ? "abilq_flash_projectile_loop_redirect"
                        : "abile_pull_projectile_loop_redirected", at, voice, 0, true);
            } else if (phase == 4) {
                if (q) world("abilq_flash_windup_loop", at, voice, 0, true);
                else {
                    world("abile_pull_windup", at, voice, 0, true);
                    world("abile_pull_land", at, oneshot);
                    world("abile_pull_windup_end", at, oneshot, 100);
                    world("abile_pull_explo", at, oneshot, 600);
                }
            } else if (phase == 0 && before == 2 && own && world_now.bursts[i].tick == world_was.bursts[i].tick) {
                hands(q ? "abilq_flash_timeout" : "abile_pull_timeout", oneshot);
            }
        } else if (phase == 1 || phase == 3 || phase == 4) {
            follow(voice, at);
        }
    }
    if (world_now.bursts[0].tick >= 0 && world_now.bursts[0].tick != world_was.bursts[0].tick)
        world("abilq_flash_explo", world_now.bursts[0].position, oneshot);

    // X: equip, the orb, its burst and the column over an enemy it caught.
    const auto equip = group(VoiceGroup::hush_equip);
    if (view.hushEquipping != was.hushEquipping) {
        mixer.stop(equip);
        if (own && view.hushEquipping == 1) {
            hands("abilq_flash_equip", equip);
            hands("abilq_flash_equip_b", equip, 800);
        } else if (own && view.hushEquipping == 2) {
            hands("abile_pull_equip", equip);
        } else if (own && view.hushEquipping == 3) {
            if (was.hushUltSeconds > 0) hands("abilx_levitate_equip_quick", equip);
            else {
                hands("abilx_levitate_equip", equip);
                hands("abilx_levitate_equip_b", equip, 90);
            }
            hands("abilx_levitate_equip_idle", equip, 0, true);
        }
    }
    const auto orb = group(VoiceGroup::hush_orb);
    const bool burst = world_now.bursts[2].tick >= 0 && world_now.bursts[2].tick != world_was.bursts[2].tick;
    if (world_now.orb && !world_was.orb) {
        hands("abilx_levitate_cast", oneshot);
        world("abilx_levitate_projectile_loop", world_now.orb->position, orb, 0, true);
        world("abilx_levitate_projectile_tendrils", world_now.orb->position, orb, 0, true);
    } else if (!world_now.orb && world_was.orb) {
        mixer.stop(orb);
    } else if (world_now.orb) {
        follow(orb, world_now.orb->position);
    }
    if (burst) world("abilx_levitate_explo", world_now.bursts[2].position, oneshot);
    if (own && was.hushUltSeconds > 0 && view.hushUltSeconds <= 0 && !world_now.orb && !world_was.orb && !burst)
        hands("abilx_levitate_timeout", oneshot);
    const auto zone = group(VoiceGroup::hush_zone);
    const auto& centre = world_now.bursts[2].position;
    if (world_now.liftHitAt >= 0 && world_now.liftHitAt != world_was.liftHitAt) {
        mixer.stop(zone);
        if (own) hands("abilx_levitate_explo_b_hitconfirm", oneshot, 400);
        world("abilx_levitate_explo_c_snap", centre, oneshot, 700);
        world("abilx_levitate_explo_zone", centre, zone, 700, true);
        tracker.hush_zone_until = world_now.liftHitAt + std::llround(4 * av::sim::tick_rate);
        tracker.hush_zone_at = centre;
    }
    if (tracker.hush_zone_until >= 0 && static_cast<std::int64_t>(tick) >= tracker.hush_zone_until) {
        mixer.stop(zone);
        world("abilx_levitate_explo_zone_end", tracker.hush_zone_at, oneshot);
        tracker.hush_zone_until = -1;
    }

    // Raze and Iso use Hush's voices: a seat is only ever one agent.
    const auto satchel = group(VoiceGroup::hush_die0);
    if (view.razeSatchelActive && !was.razeSatchelActive) hands("raze/satchel_throw", oneshot);
    if (view.razeSatchelStuck && !was.razeSatchelStuck)
        world("raze/satchel_attach", view.razeSatchelPosition, satchel);
    if (view.razeSatchelArmed && !was.razeSatchelArmed)
        world("raze/satchel_readybeep", view.razeSatchelPosition, oneshot);
    if (view.razeSatchelBoomTick >= 0 && view.razeSatchelBoomTick != was.razeSatchelBoomTick)
        world(view.razeSatchelBoomArmed ? "raze/satchel_charge_explo_lv2" : "raze/satchel_explosionsmall_1st",
              view.razeSatchelPosition, oneshot);
    if (view.razeLauncher && !was.razeLauncher) {
        if (was.razeUltSeconds > 0) hands("raze/rocket_quickequip", equip);
        else if (!own) hands("raze/rocket_firstequip_tp", equip);
    }
    const auto rocket = group(VoiceGroup::hush_orb);
    if (view.razeRocketActive && !was.razeRocketActive) {
        hands("raze/rocketlauncher_fire", oneshot);
        world("raze/rocket_launcher_projectile_loop", view.razeRocketPosition, rocket, 0, true);
    } else if (view.razeRocketActive) {
        follow(rocket, view.razeRocketPosition);
    } else if (was.razeRocketActive) {
        mixer.stop(rocket);
    }
    if (view.razeRocketBoomTick >= 0 && view.razeRocketBoomTick != was.razeRocketBoomTick)
        world("raze/rocket_launcher_explo", view.razeRocketBoomPosition, oneshot);

    if (view.isoFocused && view.isoHandsBusy && !was.isoHandsBusy) {
        if (own) hands("iso/equip_revised", oneshot);
        hands("iso/charge_os", oneshot);
        hands("iso/charging", body, 0, true);
    } else if (view.isoFocused && !view.isoHandsBusy && was.isoHandsBusy) {
        mixer.stop(body);
        hands("iso/orb_shield_form", oneshot);
        if (own) {
            hands("iso/ready", oneshot);
            hands("iso/orb_aura", zone, 0, true);
        }
    }
    if (view.isoFocused && was.isoFocused && view.isoFocusSeconds > was.isoFocusSeconds + .1) {
        if (own) hands("iso/orb_shot_seq", oneshot);
        hands("iso/orb_shield_refresh", oneshot);
    }
    if (was.isoShield && !view.isoShield) {
        if (view.isoFocused) hands("iso/shield_break", oneshot);
        else if (!own) hands("iso/shield_timeout", oneshot);
    }
    if (was.isoFocused && !view.isoFocused) {
        mixer.stop(body);
        mixer.stop(zone);
        if (own) hands("iso/end", oneshot);
    }

    // Being caught, whoever the agent is.
    if (own && view.hushPulled && !was.hushPulled) hands("abile_pull_displace_1p", oneshot);
    if (view.hushConcussed && !was.hushConcussed) hands("abile_pull_slam", oneshot);
    if (own && (view.hushLifted != was.hushLifted || view.hushBlinded != was.hushBlinded)) {
        const auto status = group(VoiceGroup::hush_status);
        mixer.stop(status);
        if (view.hushLifted) hands("abilx_levitate_detained_loop", status, 0, true);
        if (view.hushBlinded) {
            hands("blind_base", status, 0, true);
            hands("abilq_flash_blinded", status, 0, true);
        }
    }
}

}
