#include "drill_audio.hpp"
#include "footstep_path.hpp"
#include "av/audio/action_source.hpp"
#include "av/audio/ability_cues.hpp"
#include "av/core/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <glm/geometric.hpp>
#include <map>

namespace aimval {
namespace {

glm::vec3 position(av::sim::Vec3 value)
{
    return {float(value.x), float(value.y), float(value.z)};
}

av::audio::Cue cue_for_gait(StepGait gait) noexcept
{
    switch (gait) {
    case StepGait::jump: return av::audio::Cue::jump;
    case StepGait::land: return av::audio::Cue::land;
    case StepGait::walk:
    case StepGait::run:
    case StepGait::crouch_walk:
    default:
        return av::audio::Cue::step;
    }
}

std::string_view gait_name(StepGait gait) noexcept
{
    switch (gait) {
    case StepGait::walk: return "walk";
    case StepGait::run: return "run";
    case StepGait::crouch_walk: return "crouch_walk";
    case StepGait::jump: return "jump";
    case StepGait::land: return "land";
    }
    return "run";
}

std::string_view viewpoint_name(AudioViewpoint vp) noexcept
{
    switch (vp) {
    case AudioViewpoint::local_1p: return "local_1p";
    case AudioViewpoint::spectator_1p: return "spectator_1p";
    case AudioViewpoint::third_person_ally: return "third_person_ally";
    case AudioViewpoint::third_person_enemy: return "third_person_enemy";
    case AudioViewpoint::third_person_bot: return "third_person_bot";
    }
    return "local_1p";
}

constexpr float cloud_flight_gain = .09f;
constexpr float cloud_form_gain = .16f;
constexpr float cloud_hold_gain = .06f;
constexpr unsigned devour_loop = 26, dismiss_loop = 29;

av::audio::SpatialMix smoke_mix(const av::audio::Bank& bank, std::string_view path, float distance)
{
    return bank.distance_mix(path, distance * 2.f, {std::max(0.f, 1.f - distance / 10.f)});
}

}

DrillAudio::DrillAudio(const std::filesystem::path& root, bool playback, std::string skin)
    : mixer(playback), bank_(root), skin_(std::move(skin))
{
    const auto* enabled = std::getenv("AIMVAL_AUDIO_TRACE");
    trace_enabled_ = enabled && std::string_view(enabled) == "1";
    bank_.preload_footsteps(mixer, true);
}

void DrillAudio::trace(std::string message) const
{
    static const auto started = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::steady_clock::now() - started;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    av::log(av::LogLevel::debug, std::format("audio +{} ms {}", ms, message));
}

void DrillAudio::play(av::audio::Cue cue, std::string_view weapon, std::string_view skin,
                      unsigned stage, std::optional<glm::vec3> source, av::audio::SpatialMix mix,
                      av::StepSurface surface, av::audio::StockActionContext stock)
{
    const auto index = static_cast<unsigned>(cue);
    ++requested[index];
    if (source) ++remote_requested[index];
    const bool started = bank_.play(mixer, cue, weapon, skin, stage, source, mix, false, true, surface, stock);
    played[index] += started;
    if (trace_enabled_) {
        const auto p = source.value_or(listener_);
        trace(std::format("{} {} weapon={} position=({:.3f},{:.3f},{:.3f}) "
            "listener=({:.3f},{:.3f},{:.3f}) gain={:.3f} played={}{}",
            source ? "remote" : "local", av::audio::cue_names[index], weapon,
            p.x, p.y, p.z, listener_.x, listener_.y, listener_.z, mix.gain, started,
            cue == av::audio::Cue::step || cue == av::audio::Cue::land || cue == av::audio::Cue::jump
                ? std::format(" surface={} clip={}",
                              surface == av::unknown_step_surface ? "unknown"
                                                                  : av::step_surface_name(surface),
                              bank_.last_clip().path)
                : std::string{}));
    }
}

void DrillAudio::emit(av::audio::Cue cue, std::string_view weapon, unsigned stage,
                      av::StepSurface surface, av::audio::StockActionContext stock)
{
    if (cue == av::audio::Cue::inspect) gun_inspecting_ = true;
    if (cue == av::audio::Cue::equip || cue == av::audio::Cue::reload) gun_inspecting_ = false;
    const auto skin = skins_.find(weapon);
    play(cue, weapon, skin != skins_.end() ? skin->second : skin_, stage, {}, {}, surface, stock);
}

void DrillAudio::local_cue(av::audio::Cue cue, std::string_view weapon, std::string_view skin)
{
    if (cue == av::audio::Cue::inspect) gun_inspecting_ = true;
    if (cue == av::audio::Cue::equip || cue == av::audio::Cue::reload) gun_inspecting_ = false;
    play(cue, weapon, skin, 1);
}

void DrillAudio::positioned(av::audio::Cue cue, std::string_view weapon,
                            av::sim::Vec3 source, bool occluded, std::string_view skin)
{
    const auto point = position(source);
    play(cue, weapon, skin, 1, point, bank_.spatial_mix(cue, listener_, point, occluded, weapon));
}

namespace {
// Deathmatch respawn events (Play_Respawn, Play_Respawn_Invul_Loop, Stop_Respawn_Invul_Loop).
// Each switches between a first person and a world clip. Gains are the authored node volumes plus
// the -9 dB SFX bus taken against AIMVAL's -6 dB reference.
struct SpawnSound { std::string_view name; float gain; };
constexpr SpawnSound spawn_start{"respawn", .398107f};     // -8 dB
constexpr SpawnSound spawn_loop{"respawn-loop", .223872f}; // -13 dB, the file holds both plays
constexpr SpawnSound spawn_end{"respawn-end", .141254f};   // -17 dB
}

av::audio::Mixer::VoiceId DrillAudio::spawn_sound(std::string_view name, float gain,
                                                  std::optional<av::sim::Vec3> source)
{
    std::optional<glm::vec3> point;
    if (source) {
        point = position(*source);
        // Wwise attenuation 478572909, shared by the three world clips. Volume is a linear offset.
        static const av::audio::FalloffCurve curve{
            32.5f, {{0, 0, 9}, {2, 0, 0}, {30, -.874107f, 4}, {32.5f, -1, 4}}, {}};
        const float distance = glm::length(*point - listener_);
        if (distance >= curve.range_m) return 0;
        gain *= 1.f + curve.sample(distance);
    }
    const auto file = std::format("media/deathmatch/{}-{}.wav", name, source ? "3p" : "1p");
    if (const auto clip = bank_.resolve(file)) return mixer.play_one_shot(*clip, point, gain);
    av::log_once(av::LogLevel::warning, "audio: " + file + " not found");
    return 0;
}

void DrillAudio::spawn(std::optional<av::sim::Vec3> source)
{
    spawn_sound(spawn_start.name, spawn_start.gain, source);
}

void DrillAudio::spawn_protection(std::uint64_t actor, std::optional<av::sim::Vec3> source, bool active)
{
    const auto found = spawn_loops_.find(actor);
    if (active == (found != spawn_loops_.end())) return;
    if (active) {
        // shortcut: distance gain is fixed when the loop starts, protection lasts 2 s and ends on movement.
        spawn_loops_.emplace(actor, spawn_sound(spawn_loop.name, spawn_loop.gain, source));
        return;
    }
    mixer.stop(found->second, 100); // the stop action's 100 ms transition
    spawn_loops_.erase(found);
    spawn_sound(spawn_end.name, spawn_end.gain, source);
}

void DrillAudio::melee_impact(av::sim::Vec3 source, av::StepSurface surface, bool own, bool occluded)
{
    impact(source, surface, occluded);
    const auto clips = bank_.knife_impacts(surface);
    if (clips.empty()) return;
    const auto point = position(source);
    // Play_Wp_Melee_Knife_Hit: Self is +12 dB over Ally and Enemy, under a -17 dB bus.
    const float gain = (own ? .562341f : .141254f) *
        bank_.spatial_mix(av::audio::Cue::impact, listener_, point, occluded).gain;
    if (gain <= 0) return;
    if (const auto clip = bank_.resolve(clips[static_cast<std::size_t>(std::rand()) % clips.size()]))
        mixer.play_one_shot(*clip, point, gain);
}

void DrillAudio::preload_map_doors(const av::sim::MapDoors& doors)
{
    map_doors({});
    door_clips_.clear();
    for (const auto& door : doors.doors()) {
        for (const auto& path : door.sounds) {
            if (path.empty() || door_clips_.contains(path)) continue;
            if (auto clip = bank_.resolve(path)) {
                (void)mixer.preload(*clip);
                door_clips_.emplace(path, std::move(*clip));
            }
        }
    }
}

void DrillAudio::map_doors(const av::sim::MapDoors& doors, bool reset)
{
    std::erase_if(door_audio_, [&](const auto& entry) {
        if (!reset && doors.find(entry.first)) return false;
        mixer.stop(entry.second.movement, entry.second.fade_ms);
        return true;
    });
    for (const auto& door : doors.doors()) {
        const auto [it, inserted] = door_audio_.try_emplace(
            door.id, DoorAudio{door.phase, door.movementStopFadeMs.value_or(0)});
        auto& audio = it->second;
        if (inserted ? !door.active() : audio.phase == door.phase) continue;
        const bool completed = door.phase == av::sim::DoorPhase::open
            ? audio.phase == av::sim::DoorPhase::opening
            : door.phase == av::sim::DoorPhase::closed &&
                (audio.phase == av::sim::DoorPhase::closing ||
                 (door.cycle && audio.phase == av::sim::DoorPhase::opening));
        audio.phase = door.phase;
        if (!completed || door.movementStopFadeMs) {
            mixer.stop(std::exchange(audio.movement, 0), audio.fade_ms);
        }
        const auto& path = door.sounds[static_cast<std::size_t>(door.phase)];
        if (path.empty()) continue;
        const auto point = position(door.center);
        const float distance = glm::length(point - listener_);
        // Ascent's garage door events use the same source attenuation (336292486) as Bind's.
        const std::string_view profile = path.starts_with("media/map-doors/bind-") ||
                path.starts_with("media/map-doors/ascent-")
            ? "bind_door" : std::string_view(path);
        const auto mix = bank_.distance_mix(profile, distance, {1.f / (1.f + distance / 12.f)});
        if (mix.gain <= 0.f) continue;
        const auto cached = door_clips_.find(path);
        const auto clip = cached != door_clips_.end() ? std::optional{cached->second}
                                                      : bank_.resolve(path);
        if (!clip) continue;
        const auto voice = mixer.play_one_shot(*clip, point, mix.gain, mix.low_pass_hz);
        if (door.active()) audio.movement = voice;
    }
}

void DrillAudio::measure_footstep_path(std::uint64_t actor, std::uint64_t tick, av::sim::Vec3 eye,
                                      av::sim::Vec3 source, bool blocked, const OcclusionLookup& lookup)
{
    if (!bank_.occlusion_enabled() || !lookup) return;
    constexpr auto interval = (av::sim::tick_rate + 9) / 10;
    auto [sample, inserted] = footstep_probe_ticks_.try_emplace(actor, tick);
    if (!inserted && tick >= sample->second && tick - sample->second < interval) return;
    sample->second = tick;
    const auto difference = footstep_path_difference(eye, source, blocked, lookup);
    if (trace_enabled_) {
        trace(std::format("footstep_path actor={} direct_m={:.3f} blocked={} extra_m={}",
                          actor, glm::distance(eye, source), blocked,
                          difference ? std::format("{:.3f}", *difference) : "unknown"));
    }
}

void DrillAudio::positioned_step(av::audio::Cue cue, av::sim::Vec3 source,
                                 av::StepSurface surface, bool occluded,
                                 std::string_view agent_id, AudioViewpoint viewpoint,
                                 std::uint64_t actor_id, std::uint64_t event_seq,
                                 StepGait gait_override, av::FootstepState state, bool occlusion_known)
{
    const auto point = position(source);
    const bool first_person = viewpoint == AudioViewpoint::local_1p ||
                              viewpoint == AudioViewpoint::spectator_1p;
    StepGait gait = gait_override;
    if (cue == av::audio::Cue::jump) gait = StepGait::jump;
    else if (cue == av::audio::Cue::land) gait = StepGait::land;
    else if (gait != StepGait::walk && gait != StepGait::crouch_walk) gait = StepGait::run;
    FootstepRequest request;
    request.agent_id = agent_id;
    request.surface = surface;
    request.gait = gait;
    request.viewpoint = viewpoint;
    request.actor_id = actor_id;
    request.event_seq = event_seq;
    request.state = state;
    request.occlusion_known = occlusion_known;
    if (!first_person) {
        request.position = point;
        request.mix.listener = listener_;
        request.mix.occluded = occluded;
    }
    play_footstep(request);
}

void DrillAudio::sync_observer(std::uint64_t watching_id, std::uint64_t actor_id, bool dead) noexcept
{
    if (watching_id != watching_target_ || actor_id != local_actor_id_ || dead != was_local_dead_) {
        reset_movement();
        melee_tick_ = -1; // Actual observer/actor/life transition, not prediction correction.
        local_ability_.foley_tick = UINT64_MAX;
        local_ability_.neon_step_time = 0;
        mixer.fade(av::audio::VoiceGroup::ability_air, 100);
    }
    watching_target_ = watching_id;
    local_actor_id_ = actor_id;
    was_local_dead_ = dead;
}

void DrillAudio::play_footstep(const FootstepRequest& request)
{
    const auto cue = static_cast<unsigned>(cue_for_gait(request.gait));
    ++requested[cue];
    if (request.position) ++remote_requested[cue];

    av::FootstepSelection selection;
    const bool started = bank_.play_footstep(mixer, request, trace_enabled_ ? &selection : nullptr);
    played[cue] += started;
    if (trace_enabled_) {
        const auto source = request.position.value_or(listener_);
        trace(std::format("footstep viewpoint={} gait={} agent={} actor={} seq={} surface={} "
                          "profile={} event={} variant={} pitch={:.3f} gain={:.3f} "
                          "position=({:.3f},{:.3f},{:.3f}) occluded={} played={} clip={} authored_layers={}",
                          viewpoint_name(request.viewpoint), gait_name(request.gait),
                          request.agent_id, request.actor_id, request.event_seq,
                          request.surface == av::unknown_step_surface ? "unknown"
                                                                      : av::step_surface_name(request.surface),
                          selection.boot_profile, selection.event_id, selection.variant_index,
                          selection.pitch, selection.gain, source.x, source.y, source.z,
                          request.mix.occluded, started, selection.clip_path, selection.layers.size()));
    }
}

void DrillAudio::rope_attach(av::sim::Vec3 source, bool first_person, std::string_view agent_id,
                             av::StepSurface surface, std::uint64_t actor_id)
{
    if (first_person) {
        (void)agent_id;
        (void)surface;
        (void)actor_id;
        emit(av::audio::Cue::equip, {});
    } else {
        positioned(av::audio::Cue::equip, {}, source);
    }
}

void DrillAudio::rope_detach(av::sim::Vec3 source, bool first_person, std::string_view agent_id,
                             av::StepSurface surface, std::uint64_t actor_id)
{
    if (first_person) {
        FootstepRequest req;
        req.agent_id = agent_id.empty() ? std::string_view(local_agent_id_) : agent_id;
        req.surface = surface;
        req.gait = StepGait::jump;
        req.viewpoint = AudioViewpoint::local_1p;
        req.actor_id = actor_id ? actor_id : local_actor_id_;
        req.event_seq = ++local_footstep_seq_;
        play_footstep(req);
    } else {
        positioned_step(av::audio::Cue::jump, source, surface, false,
                        agent_id, AudioViewpoint::third_person_enemy, actor_id, ++local_footstep_seq_,
                        StepGait::jump);
    }
}

void DrillAudio::rope_slide(av::sim::Vec3 source, bool first_person, std::string_view agent_id,
                            av::StepSurface surface, std::uint64_t actor_id)
{
    if (first_person) {
        FootstepRequest req;
        req.agent_id = agent_id.empty() ? std::string_view(local_agent_id_) : agent_id;
        req.surface = surface;
        req.gait = StepGait::run;
        req.viewpoint = AudioViewpoint::local_1p;
        req.actor_id = actor_id ? actor_id : local_actor_id_;
        req.event_seq = ++local_footstep_seq_;
        play_footstep(req);
    } else {
        positioned_step(av::audio::Cue::step, source, surface, false,
                        agent_id, AudioViewpoint::third_person_enemy, actor_id, ++local_footstep_seq_,
                        StepGait::run);
    }
}

void DrillAudio::impact(av::sim::Vec3 source, av::StepSurface surface, bool occluded)
{
    const auto point = position(source);
    play(av::audio::Cue::impact, {}, {}, 1, point,
         bank_.spatial_mix(av::audio::Cue::impact, listener_, point, occluded), surface);
    if (trace_enabled_) {
        for (const auto& clip : bank_.last_impact_clips()) {
            trace(std::format("impact surface={} clip={}",
                              surface == av::unknown_step_surface ? "unknown"
                                                                  : av::step_surface_name(surface),
                              clip));
        }
    }
}

void DrillAudio::enemy_fire(std::string_view weapon, av::sim::Vec3 source,
                            av::sim::Vec3 direction, bool occluded)
{
    const auto point = position(source);
    const auto shot = position(direction);
    constexpr auto index = static_cast<unsigned>(av::audio::Cue::enemy);
    ++requested[index];
    ++remote_requested[index];
    played[index] += bank_.play_enemy_fire(mixer, weapon, listener_, point, shot, occluded);
    if (trace_enabled_) {
        const auto aspect = bank_.gunfire_aspect(listener_, point, shot);
        for (const auto& clip : bank_.last_enemy_clips()) {
            trace(std::format("enemy-fire weapon={} aspect={} distance={:.2f} "
                              "clip={} voice_gain={:.3f} pitch={:.3f} spatial={}",
                              weapon, av::audio::gunfire_aspect_names[static_cast<unsigned>(aspect)],
                              glm::length(point - listener_), clip.path, clip.gain,
                              clip.pitch, clip.spatial));
        }
    }
}

void DrillAudio::preload(std::string_view weapon, std::string skin)
{
    const auto warmed = skins_.find(weapon);
    if (warmed != skins_.end() && warmed->second == skin) return;
    bank_.preload(mixer, weapon, skin);
    skins_.insert_or_assign(std::string(weapon), std::move(skin));
}

void DrillAudio::set_volume(float master, float effects)
{
    if (master == master_volume_ && effects == effects_volume_) return;
    master_volume_ = master;
    effects_volume_ = effects;
    mixer.volume(master);
    mixer.channel_gains(effects_volume_, announcer_volume_, ambience_volume_);
    if (trace_enabled_) {
        trace(std::format("volume master={:.3f} effects={:.3f}", master, effects));
    }
}

void DrillAudio::set_announcer_volume(float volume)
{
    const auto value = std::clamp(volume, 0.f, 1.f);
    if (value == announcer_volume_) return;
    announcer_volume_ = value;
    mixer.channel_gains(effects_volume_, announcer_volume_, ambience_volume_);
    if (trace_enabled_) {
        trace(std::format("announcer volume={:.3f}", announcer_volume_));
    }
}

void DrillAudio::set_ambience_volume(float volume)
{
    const auto value = std::clamp(volume, 0.f, 1.f);
    if (value == ambience_volume_) return;
    ambience_volume_ = value;
    mixer.channel_gains(effects_volume_, announcer_volume_, ambience_volume_);
    if (trace_enabled_) {
        trace(std::format("ambience volume={:.3f}", ambience_volume_));
    }
}

bool DrillAudio::announcer(std::string_view event)
{
    const bool started = bank_.play_announcer(mixer, event, 1.f);
    if (trace_enabled_) {
        trace(std::format("announcer event={} volume={:.3f} played={}", event,
                          announcer_volume_, started));
    }
    return started;
}

bool DrillAudio::ui_sound(std::string_view event, float volume)
{
    const bool started = bank_.play_ui(mixer, event, volume * (event == "match_found" ? 0.5f : 1.f));
    if (trace_enabled_) trace(std::format("ui event={} played={}", event, started));
    return started;
}

void DrillAudio::confirm_hit(std::string_view weapon, bool headshot)
{
    emit(headshot ? av::audio::Cue::head : av::audio::Cue::body, weapon);
}

void DrillAudio::take_hit(bool headshot)
{
    emit(headshot ? av::audio::Cue::victim_head : av::audio::Cue::victim_body, {});
}

void DrillAudio::confirm_kill(std::string_view weapon, std::string_view skin, unsigned stage,
                              bool headshot)
{
    const auto tier = std::min(stage, av::audio::Bank::max_kill_tier);
    play(av::audio::Cue::kill, weapon, skin, tier + (headshot ? av::audio::Bank::headshot_kill : 0));
}

std::size_t DrillAudio::start_ambience(std::string_view map)
{
    ambience_map_ = map;
    const auto started = bank_.play_ambience(mixer, map);
    if (trace_enabled_) trace(std::format("ambience map={} voices={}", map, started));
    return started;
}

void DrillAudio::stop_ambience()
{
    ambience_map_.clear();
    mixer.stop(av::audio::VoiceGroup::ambience);
}

void DrillAudio::reset_movement() noexcept
{
    footstep_probe_ticks_.clear();
    step_time_ = 0;
    airborne_ = false;
    airborne_height_ = 0;
    last_local_step_tick_ = 0;
    movement_sampled_ = on_rope_ = false;
}

void DrillAudio::sync_playback(const av::sim::DrillRound& round)
{
    shots_ = round.result().shots;
    kills_ = round.result().kills;
    equip_count_ = round.equip_count();
    equipped_ = true;
    melee_tick_ = round.weapon_state().melee.tick; // Seek silently across already-recorded actions.
    mixer.stop(av::audio::VoiceGroup::action);
    reload_ = round.weapon_state().reloadEndTick;
    missing_reload_tick_ = -1;
    reset_movement();
    last_round_tick_ = round.tick();
    actor_foley_.clear();
    for (const auto& bot : round.bots()) {
        if (!bot.alive || !bot.armed || !bot.body || bot.body->shape != av::sim::BodyShape::humanoid) continue;
        actor_foley_.emplace(bot.id, ActorFoley{round.tick(), bot.bornTick, 0, bot.airborne,
                                              bot.reloading, bot.position.y + bot.offset.y});
    }
}

void DrillAudio::reset_equip() noexcept
{
    equipped_ = false;
    tourdeforce_seen_ = false;
    reset_movement();
    last_round_tick_.reset();
    actor_foley_.clear();
    reload_ = 0;
    missing_reload_tick_ = -1;
    melee_tick_ = -1;
    mixer.stop(av::audio::VoiceGroup::action);
    mixer.stop(av::audio::VoiceGroup::remote_action);
    mixer.stop(av::audio::VoiceGroup::ability_loop);
    mixer.stop(av::audio::VoiceGroup::ability_slide);
    mixer.stop(av::audio::VoiceGroup::ability_air);
    mixer.stop(av::audio::VoiceGroup::remote_ability_loop);
    mixer.stop(av::audio::VoiceGroup::remote_ability_slide);
    mixer.stop(av::audio::VoiceGroup::remote_ability_air);
    for (auto group : {av::audio::VoiceGroup::cloud_flight, av::audio::VoiceGroup::cloud_zone0,
                       av::audio::VoiceGroup::cloud_zone1, av::audio::VoiceGroup::cloud_zone2}) {
        mixer.stop(group);
    }
    for (auto group = static_cast<int>(av::audio::VoiceGroup::hush_die0);
         group <= static_cast<int>(av::audio::VoiceGroup::remote_hush_zone); ++group)
        mixer.stop(static_cast<av::audio::VoiceGroup>(group));
    local_ability_ = {};
    scene_zones_ = {};
    remote_abilities_.clear();
    for (const auto& [actor, voice] : spawn_loops_) mixer.stop(voice);
    spawn_loops_.clear();
}

void DrillAudio::restart(std::string skin, bool keep_ambience)
{
    reset_equip();
    mixer.stop(keep_ambience);
    skin_ = std::move(skin);
    if (!keep_ambience) skins_.clear();
    played = requested = remote_requested = {};
    for (auto* counts : {&ability_requested, &ability_played, &remote_ability_requested,
                         &remote_ability_played, &melee_requested, &melee_played}) {
        counts->clear();
    }
    equip_cues = shots_ = kills_ = 0;
    equip_count_ = 0;
    local_footstep_seq_ = 0;
    door_audio_.clear();
    ability_variants_ = {};
    gun_inspecting_ = false;
    listener_ = {};
}

void DrillAudio::play_ability(unsigned group, float gain, unsigned variant,
                              av::audio::VoiceGroup voice, bool loop,
                              const AbilitySpatial* spatial, av::audio::Cue spatial_cue,
                              double offset_seconds, bool footstep_category)
{
    const auto path = av::audio::ability_clip(av::audio::ability_cues[group], variant);
    ++ability_requested[path];
    if (spatial && !spatial->cloudLocal) ++remote_ability_requested[path];
    av::audio::SpatialMix mix{1.f, 1.f};
    if (spatial && spatial->cloudLocal) {
        const float distance = glm::length(spatial->source - listener_);
        mix = smoke_mix(bank_, path, distance);
        if (mix.gain <= 0 && !loop) return;
    } else if (spatial) {
        mix = bank_.spatial_mix(spatial_cue, listener_, spatial->source, spatial->occluded);
        if (!footstep_category) mix.pitch = bank_.elevation_pitch(spatial->source.y - listener_.y);
        mix = bank_.distance_mix(path, glm::length(spatial->source - listener_), mix);
        // These loops follow the caster and can enter hearing range mid-cast.
        if (mix.gain <= 0 && group != devour_loop && group != dismiss_loop) return;
    }
    if (const auto resolved = bank_.resolve(path)) {
        const auto origin = spatial ? std::optional(spatial->source) : std::nullopt;
        const bool started = footstep_category
            ? av::audio::play_cue(mixer, spatial_cue, *resolved, gain * mix.gain, mix.pitch,
                                  origin, voice, 0, mix.low_pass_hz, mix.occluded)
            : mixer.play(*resolved, gain * mix.gain, mix.pitch, origin, voice, 0, loop,
                         offset_seconds, mix.low_pass_hz);
        if (started) {
            ++ability_played[path];
            if (spatial && !spatial->cloudLocal) ++remote_ability_played[path];
        }
    }
}

void DrillAudio::follow_clouds(std::span<const CloudZone> zones, std::array<CloudZone, 3>& heard,
                               std::int64_t tick)
{
    using av::audio::VoiceGroup;
    constexpr std::array groups{VoiceGroup::cloud_zone0, VoiceGroup::cloud_zone1, VoiceGroup::cloud_zone2};
    // Snapshot entries can shift when another cloud disappears.
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (heard[i].born >= 0 && (heard[i].born > tick || std::ranges::find(zones, heard[i]) == zones.end())) {
            mixer.stop(groups[i]);
            heard[i] = {};
        }
    }
    for (const auto& zone : zones) {
        if (zone.born < 0 || zone.born > tick || std::ranges::find(heard, zone) != heard.end()) continue;
        const auto free = std::ranges::find(heard, -1, &CloudZone::born);
        if (free == heard.end()) break;
        const auto group = groups[static_cast<std::size_t>(free - heard.begin())];
        const double age = (tick - zone.born) * av::sim::tick_seconds;
        scene_smoke(zone.position, age);
        const AbilitySpatial location{position(zone.position), false, true};
        play_ability(24, cloud_hold_gain, 0, group, true, &location, av::audio::Cue::step, age);
        *free = zone;
    }
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (heard[i].born >= 0) {
            const auto location = position(heard[i].position);
            const auto mix = smoke_mix(bank_, "aim-audio/jett/smoke-loop.wav",
                                       glm::length(location - listener_));
            mixer.move(groups[i], location, cloud_hold_gain * mix.gain);
        }
    }
}

void DrillAudio::cloud_zones(std::span<const CloudZone> zones, std::int64_t tick)
{
    follow_clouds(zones, scene_zones_, tick);
}

// Preset smokes reuse the formation hit. Cloudburst owns its hold loop separately.
void DrillAudio::scene_smoke(av::sim::Vec3 source, double age_seconds)
{
    if (age_seconds > .5) return;
    const AbilitySpatial spatial{position(source), false, true};
    play_ability(23, cloud_form_gain, 0, av::audio::VoiceGroup::general, false, &spatial);
}

// Upstream jett.mjs:59-72 and neon.mjs:63-76 @ 91eb5be.
void DrillAudio::step_abilities(AbilityTracker& tracker, const av::sim::AbilityState& state,
                                const av::sim::AbilityView& view,
                                std::span<const av::sim::AbilityEvent> events,
                                std::uint64_t tick, bool shot, bool alternate, unsigned pellets,
                                const AbilitySpatial* spatial)
{
    using namespace av::sim;
    using av::audio::Cue;
    using av::audio::VoiceGroup;
    static_assert(std::tuple_size_v<decltype(ability_variants_)> == av::audio::ability_cues.size());
    const auto oneshot_group = spatial ? VoiceGroup::remote_action : VoiceGroup::general;
    const auto loop_group = spatial ? VoiceGroup::remote_ability_loop : VoiceGroup::ability_loop;
    const auto slide_group = spatial ? VoiceGroup::remote_ability_slide : VoiceGroup::ability_slide;
    const auto air_group = spatial ? VoiceGroup::remote_ability_air : VoiceGroup::ability_air;
    if (tracker.ability_tick == tick) return;
    if (tracker.ability_tick != UINT64_MAX && tick < tracker.ability_tick) {
        if (!spatial) {
            reset_equip();
        } else {
            mixer.stop(loop_group);
            mixer.stop(slide_group);
            mixer.stop(air_group);
            tracker = {};
        }
    }
    tracker.ability_tick = tick;
    std::vector<AbilityEvent> derived;
    if (replicated_kits) {
        if (!state.enabled) tracker.seen.reset();
        else {
            if (const auto& seen = tracker.seen; seen && seen->agent == view.agent) {
                const auto add = [&](bool happened, AbilityEventType type, AbilitySlot slot,
                                     std::string_view reason = "") {
                    if (happened) derived.push_back({type, slot, 0, reason});
                };
                add(view.tailwindPrimed && !seen->tailwindPrimed, AbilityEventType::accepted, AbilitySlot::e);
                add(view.tailwindDashing && !seen->tailwindDashing, AbilityEventType::start, AbilitySlot::e, "dash");
                add(view.updraftCharges < seen->updraftCharges, AbilityEventType::accepted, AbilitySlot::q);
                add(view.cloudburstCharges < seen->cloudburstCharges, AbilityEventType::accepted, AbilitySlot::c);
                add(view.bladestormActive && !seen->bladestormActive, AbilityEventType::swap, AbilitySlot::x, "equip");
                add(view.highGear && !seen->highGear, AbilityEventType::start, AbilitySlot::e, "high-gear");
                add(view.reynaCharges < seen->reynaCharges && !view.reynaDismissing,
                    AbilityEventType::start, AbilitySlot::q, "devour");
                add(view.reynaDismissing && !seen->reynaDismissing, AbilityEventType::start, AbilitySlot::e, "dismiss");
                add(!view.reynaDismissing && seen->reynaDismissing, AbilityEventType::end, AbilitySlot::e, "dismiss");
                if (!shot && view.bladestormActive && view.blades < seen->blades) {
                    shot = true;
                    pellets = static_cast<unsigned>(seen->blades - view.blades);
                    alternate = pellets > 1;
                }
            }
            tracker.seen = view;
        }
        if (events.empty()) events = derived; // events the caller did supply win
    }
    if (!spatial && !replicated_kits && (!state.enabled || state.agent != AgentId::jett)) {
        for (auto group : {VoiceGroup::cloud_flight, VoiceGroup::cloud_zone0,
                           VoiceGroup::cloud_zone1, VoiceGroup::cloud_zone2}) mixer.stop(group);
        tracker.cloud_phase = 0;
        tracker.cloud_block = 0;
        tracker.cloud_zones.fill({});
    }
    if ((!state.enabled || state.agent != AgentId::neon) && (tracker.sprinting || tracker.sliding)) {
        mixer.stop(loop_group);
        mixer.stop(slide_group);
        tracker.sprinting = tracker.sliding = false;
    }
    if ((!state.enabled || state.agent != AgentId::reyna) && tracker.reyna_loop) {
        mixer.stop(loop_group);
        tracker.reyna_loop = 0;
    }
    if (state.enabled && state.agent == AgentId::jett) {
        for (const auto& event : events) {
            if (event.type == AbilityEventType::accepted && event.slot == AbilitySlot::e)
                play_ability(0, .4f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::start && event.reason == "dash")
                play_ability(1, .4f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::accepted && event.slot == AbilitySlot::q)
                play_ability(2, .4f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::accepted && event.slot == AbilitySlot::c)
                play_ability(21, .4f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::swap && event.slot == AbilitySlot::x &&
                event.reason == "equip") {
                play_ability(tracker.first_blade_equip ? 3 : 4, .4f, 0, oneshot_group, false,
                             spatial, Cue::step);
                tracker.first_blade_equip = false;
            }
        }
        if (state.bladestormActive && tracker.previous_tailwind == 3 && state.tailwindPhase != 3)
            play_ability(5, .4f, 0, oneshot_group, false, spatial, Cue::step);
        if (!spatial) {
            const auto& cloud = state.cloudburst;
            if (state.bladestormActive && tracker.cloud_block > static_cast<std::int64_t>(tick) - 1
                && cloud.blockUntil <= static_cast<std::int64_t>(tick)) {
                play_ability(20, .4f);
            }
            const AbilitySpatial flight{position(cloud.position), false, true};
            if (cloud.phase == 2 && tracker.cloud_phase != 2) {
                play_ability(22, cloud_flight_gain, 0, VoiceGroup::cloud_flight, true, &flight, Cue::step,
                             (static_cast<std::int64_t>(tick) - cloud.since) * tick_seconds);
            } else if (cloud.phase != 2 && tracker.cloud_phase == 2) {
                mixer.stop(VoiceGroup::cloud_flight);
            }
            if (cloud.phase == 2) {
                const float distance = glm::length(flight.source - listener_);
                const auto mix = smoke_mix(bank_, "aim-audio/jett/smoke-flight.wav", distance);
                mixer.move(VoiceGroup::cloud_flight, flight.source, cloud_flight_gain * mix.gain);
            }
            if (!replicated_kits) {
                std::array<CloudZone, 3> zones{};
                for (std::size_t i = 0; i < cloud.zones.size(); ++i)
                    zones[i] = {cloud.zones[i].position, cloud.zones[i].bornTick};
                follow_clouds(zones, tracker.cloud_zones, static_cast<std::int64_t>(tick));
            }
            tracker.cloud_phase = cloud.phase;
            tracker.cloud_block = cloud.blockUntil;
        }
        if (state.bladestormActive && shot) {
            play_ability(6, alternate ? .22f : .4f, 0, oneshot_group, false, spatial, Cue::enemy);
            if (alternate) {
                play_ability(7, .25f, std::clamp(pellets, 1u, 5u) - 1, oneshot_group, false,
                             spatial, Cue::enemy);
                play_ability(8, .22f, 0, oneshot_group, false, spatial, Cue::enemy);
            }
        }
        tracker.previous_tailwind = state.tailwindPhase;
    } else if (state.enabled && state.agent == AgentId::neon) {
        for (const auto& event : events) {
            if (event.type == AbilityEventType::start && event.reason == "high-gear")
                play_ability(9, .38f, 0, oneshot_group, false, spatial, Cue::step);
        }
        if (view.sprinting && !tracker.sprinting) {
            play_ability(10, .16f, 0, loop_group, true, spatial, Cue::step);
            play_ability(10, .07f, 1, loop_group, true, spatial, Cue::step);
        } else if (!view.sprinting && tracker.sprinting) {
            mixer.fade(loop_group, 250);
        }
        if (view.sliding && !tracker.sliding) {
            const unsigned variant = ability_variants_[11]++;
            play_ability(11, .3f, variant, slide_group, false, spatial, Cue::step);
            play_ability(12, .26f, variant, slide_group, false, spatial, Cue::step);
            play_ability(13, .24f, variant, slide_group, false, spatial, Cue::step);
            play_ability(14, .14f, variant, slide_group, false, spatial, Cue::step);
        } else if (!view.sliding && tracker.sliding) {
            mixer.fade(slide_group, 200);
        }
        tracker.sprinting = view.sprinting;
        tracker.sliding = view.sliding;
    } else if (state.enabled && state.agent == AgentId::reyna) {
        // port: aim-audio/reyna.mjs (devour and dismiss one-shots plus their loops).
        for (const auto& event : events) {
            if (event.type == AbilityEventType::start && event.reason == "devour")
                play_ability(25, .42f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::end
                && (event.reason == "devour" || event.reason == "lineOfSight"))
                play_ability(27, .42f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::start && event.reason == "dismiss")
                play_ability(28, .42f, 0, oneshot_group, false, spatial, Cue::step);
            if (event.type == AbilityEventType::end
                && (event.reason == "dismiss" || event.reason == "release"))
                play_ability(30, .42f, 0, oneshot_group, false, spatial, Cue::step);
        }
        // Devour ends when Dismiss starts, so the two loops can share one voice group.
        const bool devouring = state.reyna.devourAt >= 0 && state.reyna.healUntil > 0;
        const unsigned loop = view.reynaDismissing ? dismiss_loop : devouring ? devour_loop : 0;
        if (loop != tracker.reyna_loop) {
            if (tracker.reyna_loop) mixer.fade(loop_group, 150);
            if (loop) play_ability(loop, .18f, 0, loop_group, true, spatial, Cue::step);
            tracker.reyna_loop = loop;
        } else if (loop && spatial) {
            const auto path = av::audio::ability_clip(av::audio::ability_cues[loop]);
            const auto mix = bank_.distance_mix(path, glm::length(spatial->source - listener_),
                bank_.spatial_mix(Cue::step, listener_, spatial->source, spatial->occluded));
            mixer.move(loop_group, spatial->source, .18f * mix.gain, mix.low_pass_hz,
                       bank_.elevation_pitch(spatial->source.y - listener_.y));
        }
    }
}

// Upstream aim-audio/neon.mjs:10-14,73-84 @ 91eb5be.
void DrillAudio::step_neon_foley(AbilityTracker& tracker, const av::sim::AbilityState& state,
                                 const av::sim::AbilityView& view,
                                 const av::sim::PlayerState& player, std::uint64_t tick,
                                 const AbilitySpatial* spatial, bool quiet)
{
    using av::audio::Cue;
    using av::audio::VoiceGroup;
    const auto oneshot_group = spatial ? VoiceGroup::remote_action : VoiceGroup::general;
    const auto air_group = spatial ? VoiceGroup::remote_ability_air : VoiceGroup::ability_air;
    if (!state.enabled || state.agent != av::sim::AgentId::neon || !state.highGear) {
        if (tracker.foley_tick != UINT64_MAX) mixer.fade(air_group, 100);
        tracker.foley_tick = UINT64_MAX;
        tracker.neon_step_time = 0;
        tracker.neon_airborne = false;
        return;
    }
    if (tracker.foley_tick == tick) return;
    const bool first = tracker.foley_tick == UINT64_MAX || tick < tracker.foley_tick;
    if (tracker.foley_tick != UINT64_MAX && tick < tracker.foley_tick) tracker.neon_step_time = 0;
    const double dt = (first ? 1 : tick - tracker.foley_tick) * av::sim::tick_seconds;
    const bool airborne = !player.grounded;
    if (!first && player.ropeIndex < 0 && airborne != tracker.neon_airborne) {
        if (airborne && !quiet && !view.sliding && player.crouchAmount <= .5) {
            play_ability(15, .24f, ability_variants_[15]++, oneshot_group, false, spatial,
                         Cue::jump, 0, true);
            play_ability(19, .26f, ability_variants_[19]++, air_group, false, spatial, Cue::jump, 0, true);
        } else if (!airborne) {
            play_ability(16, .3f, ability_variants_[16]++, oneshot_group, false, spatial,
                         Cue::land, 0, true);
            mixer.fade(air_group, 100);
        }
    }
    const auto speed = std::hypot(player.velocity.x, player.velocity.z);
    if (!quiet && !airborne && player.ropeIndex < 0 && !view.sliding &&
        player.crouchAmount <= .5 && speed >= .6 * 5.4) {
        tracker.neon_step_time += dt;
        if (tracker.neon_step_time >= .29) {
            tracker.neon_step_time -= .29;
            const unsigned group = view.sprinting ? 18 : 17;
            play_ability(group, view.sprinting ? .2f : .16f, ability_variants_[group]++,
                         oneshot_group, false, spatial, Cue::step, 0, true);
        }
    } else {
        tracker.neon_step_time = std::max(0.0, tracker.neon_step_time - dt);
    }
    tracker.foley_tick = tick;
    tracker.neon_airborne = airborne;
}

void DrillAudio::ability_step(const av::sim::AbilityState& state, const av::sim::AbilityView& view,
                              std::span<const av::sim::AbilityEvent> events, std::uint64_t tick,
                              bool shot, bool alternate, unsigned pellets)
{
    step_abilities(local_ability_, state, view, events, tick, shot, alternate, pellets, nullptr);
}

void DrillAudio::neon_foley(const av::sim::AbilityState& state, const av::sim::AbilityView& view,
                            const av::sim::PlayerState& player, std::uint64_t tick, bool quiet)
{
    step_neon_foley(local_ability_, state, view, player, tick, nullptr, quiet);
    step_hush(local_ability_, view, player, tick, nullptr);
}

void DrillAudio::remote_ability_step(std::uint64_t actor_id, const av::sim::AbilityState& state,
                                     const av::sim::AbilityView& view,
                                     std::span<const av::sim::AbilityEvent> events,
                                     std::uint64_t tick, const av::sim::PlayerState& player,
                                     bool shot, bool alternate, unsigned pellets, bool occluded)
{
    auto& tracker = remote_abilities_[actor_id];
    const AbilitySpatial spatial{position(player.position), occluded};
    step_abilities(tracker, state, view, events, tick, shot, alternate, pellets, &spatial);
    step_neon_foley(tracker, state, view, player, tick, &spatial);
    step_hush(tracker, view, player, tick, &spatial);
}

void DrillAudio::listen(const av::sim::MovementPose& pose)
{
    const auto [yaw, pitch] = pose.view;
    const auto horizontal = std::cos(pitch);
    listener_ = position(pose.eye);
    mixer.listener(listener_, {float(-std::sin(yaw) * horizontal),
                   float(std::sin(pitch)), float(-std::cos(yaw) * horizontal)});
}

// Upstream app/site/next/js/OkAdunfX.js:841 @ f74986c (shot dispatch).
void DrillAudio::step(const av::sim::PlayerState& player, const av::sim::MovementPose& pose,
                      const av::sim::WeaponDefinition& definition,
                      const av::sim::WeaponState& gun, std::uint64_t shots,
                      std::uint32_t swaps, bool silent_movement, bool ability_weapon,
                      bool suppress_land, const StepSurfaceLookup& surfaces,
                      std::string_view agent_id, std::uint64_t actor_id,
                      AudioViewpoint viewpoint, std::uint64_t tick,
                      const av::sim::PlayerState* before_step,
                      std::optional<bool> tourdeforce_initial)
{
    using av::audio::Cue;
    const auto surface_at = [&](av::sim::Vec3 feet) {
        return surfaces ? surfaces(feet) : av::unknown_step_surface;
    };
    const auto resolve_agent = !agent_id.empty() ? agent_id : std::string_view(local_agent_id_);
    const auto resolve_actor = actor_id ? actor_id : local_actor_id_;
    listen(pose);
    const auto& weapon = definition.id;
    const bool first_equip = !std::exchange(equipped_, true);
    const bool swapped = swaps != equip_count_;
    const auto active_skin = skins_.find(weapon);
    const auto& skin = active_skin != skins_.end() ? active_skin->second : skin_;
    if (auto cue = bank_.zoom_transition(gun.zoomLevel, first_equip || swapped || ability_weapon,
                                        weapon, skin, gun.zoomAmount))
        play(*cue, weapon, skin, 1);
    if ((first_equip || swapped) && ability_weapon) {
        mixer.stop(av::audio::VoiceGroup::action);
        gun_inspecting_ = false;
    }
    if ((first_equip || swapped) && !ability_weapon) {
        const bool first_tour = weapon == "tourdeforce" && !std::exchange(tourdeforce_seen_, true);
        const bool initial = weapon == "tourdeforce" && tourdeforce_initial.value_or(first_tour);
        emit(Cue::equip, weapon, 1, av::unknown_step_surface, {.equip_initial = initial});
    }
    // Upstream weapon state publishes equipAt from equipTick, so one cue per slot switch.
    // Source: app/site/next/js/OkAdunfX.js:433 @ f74986c.
    if (swapped) {
        ++equip_cues;
        equip_count_ = swaps;
    }
    // Prevent duplicate/rewind movement foley when a tick replays or rewinds cleanly.
    const bool duplicate_tick = tick != 0 && tick == last_local_step_tick_;
    if (tick != 0 && last_local_step_tick_ != 0 && tick < last_local_step_tick_) {
        step_time_ = 0;
        movement_sampled_ = false;
    }
    if (tick != 0) last_local_step_tick_ = tick;
    // A correction can change the state between ticks. Only the next live step can make a contact.
    if (!duplicate_tick && before_step &&
        (!movement_sampled_ || airborne_ == before_step->grounded ||
         on_rope_ != (before_step->ropeIndex >= 0))) {
        movement_sampled_ = true;
        airborne_ = !before_step->grounded;
        on_rope_ = before_step->ropeIndex >= 0;
        airborne_height_ = before_step->position.y;
        step_time_ = 0;
    }

    const auto emit_local_step = [&](StepGait gait) {
        FootstepRequest req;
        req.agent_id = resolve_agent;
        req.surface = surface_at(pose.feet);
        req.gait = gait;
        req.viewpoint = viewpoint == AudioViewpoint::spectator_1p
            ? AudioViewpoint::spectator_1p : AudioViewpoint::local_1p;
        req.actor_id = resolve_actor;
        req.event_seq = ++local_footstep_seq_;
        req.state = av::FootstepState::normal;
        play_footstep(req);
    };

    // Upstream app/site/next/js/OkAdunfX.js:33,841 @ f74986c (t1 and Jp).
    const bool airborne = !player.grounded;
    const bool on_rope = player.ropeIndex >= 0;
    if (!duplicate_tick) {
        if (on_rope) {
            step_time_ = 0;
        } else if (airborne) {
            if (movement_sampled_ && !airborne_ && !on_rope_ && !silent_movement &&
                player.crouchAmount <= .5 && player.velocity.y > 0)
                emit_local_step(StepGait::jump);
            airborne_height_ = movement_sampled_ && airborne_ && !on_rope_
                ? std::max(airborne_height_, pose.feet.y) : pose.feet.y;
            step_time_ = 0;
        } else {
            const bool landed = !suppress_land && movement_sampled_ && airborne_ && !on_rope_ &&
                                airborne_height_ - pose.feet.y >= 1.05;
            if (landed) {
                emit_local_step(StepGait::land);
            }
            const auto speed = std::hypot(player.velocity.x, player.velocity.z);
            const auto run = definition.runSpeed * av::sim::weapon_movement_ratio(gun, definition);
            // Walk maxSpeed is 0.6 in the upstream movement rules.
            const auto walk = .6 * run;
            constexpr auto dt = av::sim::tick_seconds;
            if (silent_movement) {
                step_time_ = 0;
            } else if (speed >= walk && player.crouchAmount <= .5) {
                step_time_ += dt;
            } else {
                step_time_ = std::max(0.0, step_time_ - (speed < .5 * walk ? dt : 2 * dt));
            }
            if (step_time_ >= .29) {
                step_time_ -= .29;
                if (!landed && player.crouchAmount <= .5 &&
                    speed >= (walk + run) * .5) {
                    emit_local_step(StepGait::run);
                }
            }
        }
        airborne_ = airborne;
        on_rope_ = on_rope;
        movement_sampled_ = true;
    }
    if (gun_inspecting_ && (gun.adsAmount > 0 || gun.zoomLevel > 0)) {
        mixer.stop(av::audio::VoiceGroup::action);
        gun_inspecting_ = false;
    }
    if (swapped || shots_ < shots) {
        if (reload_ && !swapped) mixer.stop(av::audio::VoiceGroup::action);
        reload_ = 0;
        missing_reload_tick_ = -1;
    }
    const auto reload = gun.reloadEndTick;
    if (reload) {
        if (!reload_) emit(Cue::reload, weapon);
        reload_ = reload;
        missing_reload_tick_ = -1;
    } else if (reload_) {
        // Reconciliation can clear the deadline for one tick. Keep pending layers alive.
        if (missing_reload_tick_ < 0) missing_reload_tick_ = gun.tick;
        if (gun.tick >= reload_) {
            reload_ = 0;
        } else if (gun.tick > missing_reload_tick_) {
            if (gun.tick < reload_ - static_cast<std::int64_t>(definition.reloadSeconds * .06 / av::sim::tick_seconds))
                mixer.stop(av::audio::VoiceGroup::action);
            reload_ = 0;
        }
    }
    if (first_equip || swapped) {
        melee_tick_ = -1;
    }
    const bool melee_action = weapon == "melee" || weapon == "knife";
    if (melee_action && !ability_weapon) {
        if (av::audio::consume_action_stamp(melee_tick_, gun.melee.tick, gun.tick)) {
            const double elapsed =
                static_cast<double>(gun.tick - gun.melee.tick) * av::sim::tick_seconds;
            // port: app/fan-audio.js:54-60 @91eb5be
            if (elapsed < .15) {
                const auto it = skins_.find(weapon);
                const std::string_view skin = it != skins_.end()
                    ? std::string_view{it->second} : std::string_view{skin_};
                std::string clip;
                const bool started = bank_.play_melee(
                    mixer, skin, gun.melee.transform, gun.melee.inspect,
                    gun.melee.heavy, gun.melee.combo, gun.melee.form, false, &clip);
                if (!clip.empty()) {
                    ++melee_requested[clip];
                    if (started) {
                        ++melee_played[clip];
                    }
                }
            }
        }
    }
    while (shots_ < shots) {
        if (gun_inspecting_) mixer.stop(av::audio::VoiceGroup::action);
        gun_inspecting_ = false;
        // Melee already plays its swing at the action stamp. The shot counts the strike.
        if (!ability_weapon && !melee_action) {
            emit(gun.alternateShot ? Cue::alternate : Cue::fire, weapon, 1,
                 av::unknown_step_surface, {.last_shot = gun.magazine == 0 && shots_ + 1 == shots});
            if (definition.magazineSize > 0 && gun.magazine >= 0 &&
                gun.magazine <= definition.magazineSize / 4)
                emit(Cue::low_ammo, weapon);
        }
        ++shots_;
    }
}

void DrillAudio::remote_melee(std::string_view skin, unsigned burst, av::sim::Vec3 source, bool occluded)
{
    using av::audio::Cue;
    const auto point = position(source);
    // The swing events' own attenuation, not the gunfire one.
    const auto mix = bank_.spatial_mix(Cue::enemy, listener_, point, occluded, "melee", {}, "knife_swing");
    if (mix.gain <= 0) return;
    const auto cue = (burst & 0x80u) ? Cue::alternate : Cue::fire;
    const auto stage = (burst & 0x7fu) + 1;
    if (bank_.play(mixer, cue, "melee", skin, stage, point, mix) ||
        (!skin.empty() && bank_.play(mixer, cue, "melee", {}, stage, point, mix))) {
        const auto& clip = bank_.last_clip().path;
        ++melee_played[clip];
    }
}

void DrillAudio::melee_inspect(av::melee::NaruForm form)
{
    const auto it = skins_.find("melee");
    const std::string_view skin = it != skins_.end() ? std::string_view{it->second} : std::string_view{skin_};
    std::string clip;
    const bool started = bank_.play_melee(mixer, skin, false, true, false, 0, form, false, &clip);
    if (!clip.empty()) {
        ++melee_requested[clip];
        if (started) ++melee_played[clip];
    }
}

// Upstream app/site/aim-audio/hit-feedback.mjs:83-101 @ f74986c (per actor).
void DrillAudio::step(const av::sim::DrillRound& round, bool alternate,
                      const StepSurfaceLookup& surfaces,
                      const OcclusionLookup& occluded, bool quiet, std::optional<bool> tourdeforce_initial)
{
    using av::audio::Cue;
    using av::sim::BodyShape;
    using av::sim::HitZone;
    const auto& result = round.result();
    const auto& weapon = round.weapon();
    if (result.shots < shots_) shots_ = 0;
    if (result.kills < kills_) kills_ = 0;
    if (last_round_tick_ == round.tick()) return;
    if (last_round_tick_ && round.tick() < *last_round_tick_) {
        melee_tick_ = -1; // A real drill timeline rewind, unlike a local gun correction.
        reset_movement();
        actor_foley_.clear();
    }
    last_round_tick_ = round.tick();
    replicated_kits = false;
    ability_step(round.ability_state(), round.abilities(), round.ability_events(), round.tick(),
                 result.shots > shots_, alternate, static_cast<unsigned>(round.pellets().size()));
    neon_foley(round.ability_state(), round.abilities(), round.player(), round.tick(), quiet);
    const bool neon_foley_active = round.ability_state().enabled &&
        round.ability_state().agent == av::sim::AgentId::neon &&
        round.ability_state().highGear;
    const std::string_view local_agent = round.ability_state().enabled &&
        round.ability_state().agent != av::sim::AgentId::none
        ? av::sim::agent_name(round.ability_state().agent)
        : std::string_view(local_agent_id_);
    step(round.player(), round.pose(), weapon, round.weapon_state(),
         result.shots, round.equip_count(), quiet || neon_foley_active,
         round.ability_state().bladestormActive, neon_foley_active, surfaces,
         local_agent, local_actor_id_, AudioViewpoint::local_1p, round.tick(), nullptr, tourdeforce_initial);
    const auto bot_for = [&](auto id) {
        return std::ranges::find(round.bots(), id, &av::sim::DrillBot::id);
    };
    std::map<std::uint32_t, bool> hit_parts;
    bool grid = false;
    for (const auto& hit : round.hits()) {
        const auto bot = bot_for(hit.id);
        if (bot == round.bots().end()) {
            continue;
        }
        if (bot->body->shape == BodyShape::sphere) {
            grid = true;
        } else {
            hit_parts[hit.id] |= hit.zone == HitZone::head;
        }
    }
    if (grid) {
        emit(Cue::grid, weapon.id);
    }
    bool head_kill = false;
    for (const auto [id, head] : hit_parts) {
        head_kill |= head && !bot_for(id)->alive;
        // Comp_Aud_ActorHitConfirm fires on every point damage event including lethal headshots.
        emit(head ? Cue::head : Cue::body, weapon.id);
    }
    std::map<std::uint32_t, bool> victim_hits;
    for (const auto& shot : round.enemy_shots()) {
        if (shot.hit && shot.damage > 0) {
            victim_hits[shot.id] |= shot.zone == HitZone::head;
        }
    }
    for (const auto [id, head] : victim_hits) {
        (void)id;
        take_hit(head);
    }
    while (kills_ < result.kills) {
        const auto tier = std::min(static_cast<unsigned>(++kills_), av::audio::Bank::max_kill_tier);
        emit(Cue::kill, weapon.id, tier +
            (head_kill ? av::audio::Bank::headshot_kill : 0));
    }
    const auto viewer_eye = round.pose().eye;
    for (const auto& bot : round.bots()) {
        if (!bot.alive || !bot.armed || !bot.body || bot.body->shape != BodyShape::humanoid) continue;
        const auto source = bot.position + bot.offset;
        const auto equipped = bot.body->weapon ? std::string_view(*bot.body->weapon) : "vandal";
        const auto motion = bot.body->animation_motion();
        const bool quiet_motion = bot.crouch > .5 || motion == "walk" || motion.starts_with("crouch");
        std::optional<bool> occlusion;
        const auto blocked = [&](bool authored = false) {
            if (!authored && !bank_.occlusion_enabled()) return false;
            if (!occlusion) {
                occlusion = occluded && occluded(viewer_eye, {source.x, source.y + 0.4, source.z});
            }
            return *occlusion;
        };
        auto [entry, inserted] = actor_foley_.try_emplace(bot.id);
        auto& foley = entry->second;
        if (inserted || foley.born != bot.bornTick) {
            foley = {round.tick(), bot.bornTick, 0, bot.airborne, bot.reloading, source.y};
            preload_enemy_fire(equipped);
            positioned(Cue::equip, equipped, source, blocked());
        }
        const auto movement_cue = [&](Cue cue, StepGait gait) {
            const auto surface = surfaces ? surfaces(source) : av::unknown_step_surface;
            const auto agent = bot.body->look && !bot.body->look->empty()
                ? std::string_view(*bot.body->look) : std::string_view("bot");
            const bool authored = bank_.has_authored_footstep(agent, AudioViewpoint::third_person_bot, gait, surface);
            const bool obstructed = blocked(authored);
            measure_footstep_path(bot.id, round.tick(), viewer_eye, {source.x, source.y + 0.4, source.z},
                                  obstructed, occluded);
            positioned_step(cue, source, surface, obstructed, agent,
                            AudioViewpoint::third_person_bot, bot.id, ++foley.event_seq, gait,
                            av::FootstepState::normal, authored && bool(occluded));
        };
        if (bot.airborne) {
            if (!foley.airborne && bot.airPhase == 1 && !quiet_motion)
                movement_cue(Cue::jump, StepGait::jump);
            foley.airborne_peak = foley.airborne ? std::max(foley.airborne_peak, source.y) : source.y;
            foley.step_time = 0;
        } else {
            if (foley.airborne && foley.airborne_peak - source.y >= 1.05)
                movement_cue(Cue::land, StepGait::land);
            if (bot.running && !quiet_motion) {
                foley.step_time += av::sim::tick_seconds;
                if (foley.step_time >= .29) {
                    foley.step_time -= .29;
                    movement_cue(Cue::step, StepGait::run);
                }
            } else {
                foley.step_time = 0;
            }
        }
        if (bot.reloading && !foley.reloading) positioned(Cue::reload, equipped, source, blocked());
        foley.tick = round.tick();
        foley.airborne = bot.airborne;
        foley.reloading = bot.reloading;
    }
    std::erase_if(actor_foley_, [&](const auto& entry) { return entry.second.tick != round.tick(); });
    for (const auto& shot : round.enemy_shots()) {
        const auto bot = bot_for(shot.id);
        if (bot != round.bots().end()) {
            const auto& equipped = bot->body->weapon;
            const auto weapon = equipped ? std::string_view(*equipped) : "vandal";
            enemy_fire(shot.fireSound.empty() ? weapon : shot.fireSound,
                       shot.origin, shot.direction);
        }
    }
}

}
