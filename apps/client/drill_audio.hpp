#pragma once

#include "av/audio/bank.hpp"
#include "av/core/footstep_contract.hpp"
#include "av/sim/drill_round.hpp"
#include "av/sim/doors.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace aimval {

using av::AudioViewpoint;
using av::FootstepRequest;
using av::StepGait;

class DrillAudio {
public:
    // Footstep surface under a pawn at its feet. An empty lookup, or one returning
    // unknown_step_surface, plays the default surface.
    using StepSurfaceLookup = std::function<av::StepSurface(av::sim::Vec3)>;
    // Line-of-sight occlusion check from listener eye to world audio origin.
    using OcclusionLookup = std::function<bool(av::sim::Vec3, av::sim::Vec3)>;
    void measure_footstep_path(std::uint64_t actor, std::uint64_t tick, av::sim::Vec3 eye,
                               av::sim::Vec3 source, bool blocked, const OcclusionLookup&);
    DrillAudio(const std::filesystem::path& root, bool playback, std::string skin = {});
    void step(const av::sim::DrillRound& round, bool alternate,
              const StepSurfaceLookup& surfaces = {},
              const OcclusionLookup& occluded = {}, bool quiet = false,
              std::optional<bool> tourdeforce_initial = {});
    void ability_step(const av::sim::AbilityState&, const av::sim::AbilityView&,
                      std::span<const av::sim::AbilityEvent>, std::uint64_t tick,
                      bool shot, bool alternate, unsigned pellets);
    void neon_foley(const av::sim::AbilityState&, const av::sim::AbilityView&,
                    const av::sim::PlayerState&, std::uint64_t tick, bool quiet = false);
    void remote_ability_step(std::uint64_t actor_id, const av::sim::AbilityState&,
                             const av::sim::AbilityView&, std::span<const av::sim::AbilityEvent>,
                             std::uint64_t tick, const av::sim::PlayerState&,
                             bool shot, bool alternate, unsigned pellets, bool occluded = false);
    void step(const av::sim::PlayerState&, const av::sim::MovementPose&,
              const av::sim::WeaponDefinition&, const av::sim::WeaponState&,
              std::uint64_t shots, std::uint32_t swaps = 0,
              bool silent_movement = false, bool ability_weapon = false,
              bool suppress_land = false, const StepSurfaceLookup& surfaces = {},
              std::string_view agent_id = {}, std::uint64_t actor_id = 0,
              AudioViewpoint viewpoint = AudioViewpoint::local_1p,
              std::uint64_t tick = 0, const av::sim::PlayerState* before_step = nullptr,
              std::optional<bool> tourdeforce_initial = {});
    void set_local_agent(std::string_view agent_id)
    {
        if (agent_id != local_agent_id_) local_agent_id_.assign(agent_id);
    }
    void sync_observer(std::uint64_t watching_id, std::uint64_t actor_id, bool dead) noexcept;
    void local_cue(av::audio::Cue cue, std::string_view weapon) { emit(cue, weapon); }
    void local_cue(av::audio::Cue cue, std::string_view weapon, std::string_view skin);
    void preload(std::string_view weapon, std::string skin);
    void set_volume(float master, float effects);
    void set_announcer_volume(float volume);
    void set_ambience_volume(float volume);
    bool announcer(std::string_view event);
    // Out-of-game UI sound (join, leave, chat, match_found); silent when the clip is missing.
    bool ui_sound(std::string_view event, float volume = 1.f);
    void listen(const av::sim::MovementPose&);
    // Deathmatch respawn sounds. No source means your own, heard in first person.
    void spawn(std::optional<av::sim::Vec3> source = {});
    // Call every frame: starts the protection loop, then stops it and plays its end.
    void spawn_protection(std::uint64_t actor, std::optional<av::sim::Vec3> source, bool active);
    void positioned(av::audio::Cue, std::string_view weapon, av::sim::Vec3 source,
                    bool occluded = false, std::string_view skin = {});
    // Map rope foley: grab, let go and a slide tick while riding. The local bank's equip, jump
    // and step clips stand in until rope specific media is supplied.
    void preload_map_doors(const av::sim::MapDoors& doors);
    void map_doors(const av::sim::MapDoors& doors, bool reset = false);
    void rope_attach(av::sim::Vec3 source, bool first_person = true, std::string_view agent_id = {},
                     av::StepSurface surface = av::unknown_step_surface, std::uint64_t actor_id = 0);
    void rope_detach(av::sim::Vec3 source, bool first_person = true, std::string_view agent_id = {},
                     av::StepSurface surface = av::unknown_step_surface, std::uint64_t actor_id = 0);
    void rope_slide(av::sim::Vec3 source, bool first_person = true, std::string_view agent_id = {},
                    av::StepSurface surface = av::unknown_step_surface, std::uint64_t actor_id = 0);
    // Footstep and landing at a pawn's feet: the surface there picks the clip set.
    void positioned_step(av::audio::Cue, av::sim::Vec3 source,
                         av::StepSurface surface, bool occluded = false,
                         std::string_view agent_id = {},
                         AudioViewpoint viewpoint = AudioViewpoint::third_person_enemy,
                         std::uint64_t actor_id = 0, std::uint64_t event_seq = 0,
                         StepGait gait_override = StepGait::run,
                         av::FootstepState state = av::FootstepState::unknown,
                         bool occlusion_known = false);
    // Bullet impact on a wall at the hit point: the surface there picks the clip layers.
    void impact(av::sim::Vec3 source, av::StepSurface surface, bool occluded = false);
    // A knife meeting the world: the surface impact plus the knife's own layer.
    void melee_impact(av::sim::Vec3 source, av::StepSurface surface, bool own, bool occluded = false);
    void preload_enemy_fire(std::string_view weapon) { bank_.preload_enemy_fire(mixer, weapon); }
    void enemy_fire(std::string_view weapon, av::sim::Vec3 source, av::sim::Vec3 direction,
                    bool occluded = false);
    void round_cue(av::audio::Cue cue) { emit(cue, {}); }
    // A scene smoke becoming audible at a centre: the form hit plus the holding tone, started
    // age_seconds into its life so a late join lands in the same place as a live one.
    // Online kits carry no ability events: set this and they are read from the view's changes.
    bool replicated_kits{};
    // Cloudburst clouds standing in an online round, for their hold loop.
    struct CloudZone {
        av::sim::Vec3 position{};
        std::int64_t born{-1};
        bool operator==(const CloudZone&) const = default;
    };
    void cloud_zones(std::span<const CloudZone> zones, std::int64_t tick);
    void scene_smoke(av::sim::Vec3 source, double age_seconds);
    void melee_inspect(av::melee::NaruForm form);
    void remote_melee(std::string_view skin, unsigned burst, av::sim::Vec3 source, bool occluded);
    void gun_inspect(std::string_view weapon) { emit(av::audio::Cue::inspect, weapon); }
    void confirm_hit(std::string_view weapon, bool headshot);
    void take_hit(bool headshot);
    void confirm_kill(std::string_view weapon, std::string_view skin, unsigned stage,
                      bool headshot);
    std::size_t start_ambience(std::string_view map);
    void stop_ambience();
    // A new online scene restarts the draw and footstep cadence.
    void reset_movement() noexcept;
    void reset_equip() noexcept;
    void sync_playback(const av::sim::DrillRound& round);
    // A new run keeps the device and decoded clips but none of the last run's state.
    void restart(std::string skin, bool keep_ambience = false);
    [[nodiscard]] const av::audio::Bank& bank() const noexcept { return bank_; }
    av::audio::Mixer mixer;
    std::array<unsigned, static_cast<unsigned>(av::audio::Cue::count)> played{};
    // Cue requests also count when the sound bank has no clip.
    std::array<unsigned, static_cast<unsigned>(av::audio::Cue::count)> requested{};
    std::array<unsigned, static_cast<unsigned>(av::audio::Cue::count)> remote_requested{};
    std::map<std::string, unsigned, std::less<>> ability_requested;
    std::map<std::string, unsigned, std::less<>> ability_played;
    std::map<std::string, unsigned, std::less<>> remote_ability_requested;
    std::map<std::string, unsigned, std::less<>> remote_ability_played;
    std::map<std::string, unsigned, std::less<>> melee_requested;
    std::map<std::string, unsigned, std::less<>> melee_played;
    // Equip cue requests, one per successful slot switch. The bank may have no clip for a weapon.
    std::uint64_t equip_cues{};

private:
    av::audio::Mixer::VoiceId spawn_sound(std::string_view name, float gain, std::optional<av::sim::Vec3> source);
    std::map<std::uint64_t, av::audio::Mixer::VoiceId> spawn_loops_;
    struct AbilityTracker {
        std::uint64_t ability_tick = UINT64_MAX;
        std::uint64_t foley_tick = UINT64_MAX;
        bool first_blade_equip = true, sprinting = false, sliding = false;
        int previous_tailwind = 0;
        double neon_step_time = 0;
        bool neon_airborne = false;
        int cloud_phase = 0;
        std::int64_t cloud_block = 0;
        std::array<CloudZone, 3> cloud_zones{};
        std::optional<av::sim::AbilityView> seen;
        unsigned reyna_loop{};
        std::uint64_t hush_tick = UINT64_MAX;
        av::sim::AbilityView hush{};
        bool hush_in_air = false, hush_airborne = false;
        std::int64_t hush_zone_until = -1;
        av::sim::Vec3 hush_zone_at{}; // the burst is gone from the view when the column ends
    };
    struct AbilitySpatial {
        glm::vec3 source;
        bool occluded;
        bool cloudLocal = false;
    };
    void play_ability(unsigned group, float gain, unsigned variant = 0,
                      av::audio::VoiceGroup voice = av::audio::VoiceGroup::general, bool loop = false,
                      const AbilitySpatial* spatial = nullptr,
                      av::audio::Cue spatial_cue = av::audio::Cue::step,
                      double offset_seconds = 0, bool footstep_category = false);
    void step_abilities(AbilityTracker& tracker, const av::sim::AbilityState&,
                        const av::sim::AbilityView&, std::span<const av::sim::AbilityEvent>,
                        std::uint64_t tick, bool shot, bool alternate, unsigned pellets,
                        const AbilitySpatial* spatial);
    void step_neon_foley(AbilityTracker& tracker, const av::sim::AbilityState&,
                         const av::sim::AbilityView&, const av::sim::PlayerState&,
                         std::uint64_t tick, const AbilitySpatial* spatial, bool quiet = false);
    void follow_clouds(std::span<const CloudZone>, std::array<CloudZone, 3>& heard, std::int64_t tick);
    void step_hush(AbilityTracker& tracker, const av::sim::AbilityView&, const av::sim::PlayerState&,
                   std::uint64_t tick, const AbilitySpatial* spatial);
    void play_hush(std::string_view cue, const AbilitySpatial* spatial, const av::sim::Vec3* at,
                   av::audio::VoiceGroup voice, unsigned delayMs = 0, bool loop = false);
    void emit(av::audio::Cue, std::string_view weapon, unsigned stage = 1,
              av::StepSurface surface = av::unknown_step_surface,
              av::audio::StockActionContext stock = {});
    void play(av::audio::Cue, std::string_view weapon, std::string_view skin, unsigned stage,
              std::optional<glm::vec3> source = {}, av::audio::SpatialMix mix = {},
              av::StepSurface surface = av::unknown_step_surface,
              av::audio::StockActionContext stock = {});

    void trace(std::string message) const;
    void play_footstep(const FootstepRequest& request);
    av::audio::Bank bank_;
    std::string skin_;
    std::string local_agent_id_{};
    std::uint64_t local_actor_id_{0};
    std::uint64_t watching_target_{0};
    bool was_local_dead_{false};
    std::map<std::string, std::string, std::less<>> skins_;
    struct ActorFoley {
        std::uint64_t tick{}, born{};
        double step_time{};
        bool airborne{}, reloading{};
        double airborne_peak{};
        std::uint64_t event_seq{};
    };
    std::map<std::uint32_t, ActorFoley> actor_foley_;
    std::map<std::uint64_t, std::uint64_t> footstep_probe_ticks_;
    std::uint64_t shots_{}, kills_{};
    std::uint64_t local_footstep_seq_{0}, last_local_step_tick_{0};
    std::optional<std::uint64_t> last_round_tick_;
    std::int64_t reload_{}, missing_reload_tick_{-1};
    std::string ambience_map_;
    struct DoorAudio {
        av::sim::DoorPhase phase;
        unsigned fade_ms;
        av::audio::Mixer::VoiceId movement = 0;
    };
    std::map<std::string, DoorAudio, std::less<>> door_audio_;
    std::map<std::string, std::filesystem::path, std::less<>> door_clips_;
    std::int64_t melee_tick_{-1};
    bool equipped_{}, gun_inspecting_{}, tourdeforce_seen_{};
    std::uint32_t equip_count_{};
    bool airborne_{}, movement_sampled_{}, on_rope_{};
    double airborne_height_{}, step_time_{};
    glm::vec3 listener_{};
    std::optional<float> master_volume_;
    float effects_volume_{1};
    float announcer_volume_{1};
    float ambience_volume_{1};
    bool trace_enabled_{};
    AbilityTracker local_ability_{};
    std::array<CloudZone, 3> scene_zones_{};
    std::map<std::uint64_t, AbilityTracker> remote_abilities_;
    std::array<unsigned, 31> ability_variants_{};
};

}
