#pragma once

#include "av/sim/doors.hpp"

#include "client.hpp"
#include "menus.hpp"
#include "damage_indicator.hpp"
#include "confirmed_hit_attachment.hpp"
#include "av/net/hit_attachment.hpp"
#include "predicted_world_spark.hpp"
#include "drill_audio.hpp"
#include "hand_tracker.hpp"
#include "av/core/tour_de_force_presentation.hpp"
#include "drill_recording.hpp"
#include "av/input/raw_input.hpp"
#include "av/net/combat_loadout.hpp"
#include "av/sim/buy_menu.hpp"
#include "av/sim/drill_history.hpp"
#include "av/sim/lobby_data.hpp"
#include "av/sim/route_planner.hpp"
#include "combat_report.hpp"
#include "creator_take.hpp"
#include "crosshair.hpp"
#include "ingame_hud.hpp"
#include "drill_minimap_cache.hpp"
#include "practice_timeline.hpp"
#include "previous_pose_cache.hpp"
#include "tracers.hpp"
#include "viewmodel/procedural.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <memory>
#include <unordered_map>
#include <optional>
#include <string>
#include <vector>

#include <random>

namespace aimval {

// Pose of a drill bot at render time between its last two ticks. Bots step at the tick rate
// while the camera is drawn at render time, so drawing the bot at its tick pose makes it step
// against the smooth camera and smear while the view tracks it. A jump over `teleport_m` is a
// respawn and keeps the current pose.
[[nodiscard]] av::sim::DrillBodies::Pose interpolate_bot_pose(
    const av::sim::DrillBodies::Pose& previous, const av::sim::DrillBodies::Pose& current,
    double alpha, double teleport_m = 1.5);

struct DrillSkin {
    std::filesystem::path pack;
    std::string id;
};

[[nodiscard]] DrillSkin select_drill_skin(const std::filesystem::path& root,
    const std::wstring& weapon, const std::wstring& selected);

void set_viewmodel_fire(av::ViewmodelInput& view, const av::sim::WeaponState& previous,
                       const av::sim::WeaponState& current, double alpha,
                       const av::sim::WeaponDefinition& weapon);

enum class DrillWeaponSlot : int { primary = 0, secondary = 1, melee = 2 };

// port: app/site/local/weapon-loadout.mjs (weaponSlot) @f74986c
// port: app/site/next/js/Dc2Dm9E6.js:9 (equip keybinds and draw time descriptions) @f74986c
using DrillLoadoutRules = av::net::PlayerLoadoutRules;

// port: app/site/local/weapon-loadout.mjs (weaponSlot, fromDrill, select) @f74986c
// The client loadout. Melee is an overlay slot that never replaces either gun.
class DrillLoadout {
public:
    struct Selection {
        int slot;
        std::string weapon;
        av::sim::WeaponState state;
        double readySeconds;
    };

    DrillLoadout(const av::sim::WeaponRules& weapons, const DrillLoadoutRules& rules,
                 const std::string& start, const std::string& secondary_override = {},
                 const std::string& primary_override = {});

    void reset(const std::string& start, const std::string& secondary_override = {},
               const std::string& primary_override = {});
    [[nodiscard]] int active() const { return active_; }
    [[nodiscard]] const std::string& active_weapon() const;
    [[nodiscard]] const std::string& weapon(int slot) const;
    // Collection key for the equipped skin family.
    [[nodiscard]] std::string skin_key() const;
    [[nodiscard]] std::string skin_key(int slot) const;
    // Pack id to fall back to when the Collection item has no exact pack.
    [[nodiscard]] std::string viewmodel_weapon() const;
    [[nodiscard]] std::string viewmodel_weapon(int slot) const;
    [[nodiscard]] double ready_seconds() const;
    [[nodiscard]] int last_choice(bool strongest, bool skip_melee) const;
    [[nodiscard]] int return_choice(bool strongest, bool skip_melee) const;
    // Store the live state in the active slot. An empty or current slot returns nothing.
    [[nodiscard]] std::optional<Selection> select(int slot, const av::sim::WeaponState& live);
    // Buy menu: a sidearm replaces the secondary slot, anything else the primary.
    Selection buy(const std::string& weapon, const av::sim::WeaponState& live);

private:
    struct Slot {
        std::string weapon;
        av::sim::WeaponState state;
    };

    const av::sim::WeaponRules* weapons_;
    DrillLoadoutRules rules_;
    std::array<Slot, 3> slots_;
    int active_ = 0;
    int last_ = -1;
};

// Instance id of the one remote player agent in an online match.
inline constexpr std::uint32_t remote_agent_id = 1;

[[nodiscard]] constexpr std::uint32_t render_agent_id(std::uint64_t player)
{
    const auto id = static_cast<std::uint32_t>(player ^ (player >> 32));
    return id == 0 && player != 0 ? UINT32_MAX : id;
}

struct DrillTracer {
    std::uint64_t id{};
    av::sim::Vec3 start, end;
    double seconds;
    std::optional<TracerLook> look;
    // Default look from data/tracers/tracers.json, null in custom tracer mode.
    const TracerStyle* style{};
    // Random start alpha times the intensity cycle value for this shot.
    float alpha_scale{1};
    // Agent whose third-person muzzle the tracer starts from, 0 for none.
    std::uint32_t shooter{};
    // Operator (1), Marshal (2) and Outlaw (3) default trails draw as contrails, 0 for none.
    std::uint8_t contrail{};
    bool contrail_hit{};
    // Jett Blade Storm knife trail; burst is the right-click fan of knives.
    bool bladestorm{};
    bool blade_burst{};
    // Color of a gun that changes color with each inspect, 0 for its first.
    std::uint8_t color{};
    bool world_origin{};
    std::string viewmodel_skin{};
    std::string weapon_id{};
    std::uint64_t viewpoint_actor{};
};

// The knife swing that left a wall mark.
struct MeleeSwing {
    std::uint8_t combo{};
    bool heavy{};
    av::StepSurface surface{av::unknown_step_surface};
    av::sim::Vec3 direction{0, 0, -1};
};

// How a bullet met a wall. It picks the effect and the hole.
struct BulletMark {
    // light, medium and heavy went through, by the weapon's stopping power. blocked and stopped
    // did not: the first wall, or one behind it. reentry went through a later wall.
    enum class Kind : std::uint8_t { light, medium, heavy, blocked, exit, reentry, stopped };
    Kind kind{Kind::blocked};
    av::StepSurface surface{av::unknown_step_surface};
    av::sim::Vec3 direction{0, 0, -1};
    double distance{};
};

// What a shot needs for its bullet marks. Without a world it leaves plain ones.
struct BulletWalls {
    const av::sim::ProjectileWorld* world{};
    av::sim::Penetration penetration{};
};

struct DrillDecal {
    av::sim::WallImpact impact;
    double seconds;
    double size;
    std::optional<std::uint32_t> prediction;
    std::uint64_t id{};
    std::string skin;
    std::optional<MeleeSwing> melee;
    std::optional<BulletMark> bullet;

    static constexpr double lifetime = 2., melee_lifetime = 10., melee_fade = 1., bullet_lifetime = 10.;
    [[nodiscard]] double life() const { return melee ? melee_lifetime : bullet ? bullet_lifetime : lifetime; }
    // For a bullet hole without game art. impact_world_fx times the ones that have it.
    [[nodiscard]] float opacity(double now) const;
};

// Upstream app/site/next/js/OkAdunfX.js:412-425 @ f74986c (headshot sprite).
struct DrillHitBurst {
    av::sim::Vec3 point;
    unsigned variant;
    double seconds;
    bool headshot = true;
    av::sim::HitZone zone{av::sim::HitZone::head};
    std::optional<ConfirmedHitAttachment> confirmed;
    std::optional<av::net::HitAnchorMetadata> exact;
};

struct DrillBloodImpact {
    std::uint64_t id{};
    av::sim::Vec3 point;
    std::optional<av::sim::Vec3> direction;
    av::sim::HitZone zone{av::sim::HitZone::head};
    double seconds{};
    // Actor the blood follows, 0 for a fixed impact.
    std::uint32_t actor{};
    // True when the impact plays the VALORANT spark set instead of blood.
    bool spark{};
    std::optional<ConfirmedHitAttachment> confirmed;
    std::optional<av::net::HitAnchorMetadata> exact;
};
enum class ImpactRoute {
    spark,
    spark_body,
    spark_leg,
    blood_headshot,
    blood_body,
    blood_leg,
    headshot_flipbook,
    native_burst,
};

// Upstream app/site/next/js/OkAdunfX.js:4681-4703 (valHeadshotRenderer spawn routing),
// aligned with VALORANT FXC_CharacterImpact_Base: ShowBloodForPlayer() == false (sparks)
// replaces blood across head, body, and legs.
[[nodiscard]] inline constexpr ImpactRoute route_impact_effect(
    HeadshotEffect effect, av::sim::HitZone zone, bool human,
    bool blood_head_ready = true, bool blood_body_ready = true,
    bool blood_leg_ready = true, bool flipbook_ready = true,
    bool spark_body_ready = true, bool spark_leg_ready = true) noexcept
{
    if (zone == av::sim::HitZone::head) {
        if (effect == HeadshotEffect::sparks) {
            return ImpactRoute::spark;
        }
        if (effect == HeadshotEffect::blood && blood_head_ready) {
            return ImpactRoute::blood_headshot;
        }
        if (flipbook_ready) {
            return ImpactRoute::headshot_flipbook;
        }
        return ImpactRoute::native_burst;
    }
    if (human) {
        if (effect == HeadshotEffect::sparks) {
            if (zone == av::sim::HitZone::legs) {
                return spark_leg_ready ? ImpactRoute::spark_leg : ImpactRoute::spark;
            }
            return spark_body_ready ? ImpactRoute::spark_body : ImpactRoute::spark;
        }
        if (zone == av::sim::HitZone::legs) {
            if (blood_leg_ready) {
                return ImpactRoute::blood_leg;
            }
        } else if (blood_body_ready) {
            return ImpactRoute::blood_body;
        }
    }
    return ImpactRoute::native_burst;
}

// The wall a pellet hit before anything else, as the Duel server reports it in the shot event
// (a wall behind a player and the exit holes of a wallbang are not first impacts). Null when the
// pellet hit an actor first or no wall.
[[nodiscard]] inline const av::sim::WallImpact* first_wall_impact(const av::sim::PelletResult& pellet)
{
    if (pellet.holes.empty()) return nullptr;
    const auto& hole = pellet.holes.front();
    if (pellet.first && (pellet.first->actor ||
        glm::length(hole.point - pellet.origin) > pellet.first->distance + 1e-6)) {
        return nullptr;
    }
    return &hole;
}

// One entry per kill the round recorded, for the bottom center kill banner.
struct DrillKillEvent {
    double seconds;
    bool headshot;
    unsigned tier;
    std::string skin;
    std::string victim{}; // agent id, empty for a practice bot
};

class DrillShotEffects {
public:
    DrillShotEffects();
    static constexpr double tracer_lifetime = tracer_presentation_seconds;

    // The headshot atlas settings come from data/render/hit-fx.json.
    void configure(const nlohmann::json& headshot);
    void set_headshot_effect(HeadshotEffect effect) { headshot_effect_ = effect; }
    void set_tracer_settings(const TracerSettings&);
    void load_tracers_from_root(const std::filesystem::path& root);
    // Default lookup tables from data/tracers/tracers.json. Missing data keeps the built-ins.
    void load_tracers(const std::filesystem::path& file,
                      const std::filesystem::path& local = {})
    {
        stop_tracers();
        tracer_catalog_ = TracerCatalog::load(file, local);
    }
    [[nodiscard]] const TracerCatalog& tracer_catalog() const { return tracer_catalog_; }
    [[nodiscard]] HeadshotEffect headshot_effect() const { return headshot_effect_; }
    void clear();
    // A finished or dead drill stops its clock, so drop the live beams without touching
    // the decals, bursts or blood left on screen.
    void stop_tracers();
    void expire(double seconds);
    void add(std::span<const av::sim::PelletResult>, av::sim::ViewAngles, double seconds,
             bool predicted = false, std::span<const av::sim::DrillBot> bots = {},
             std::string_view weapon = {}, std::string_view skin = {},
             std::uint32_t shot_id = 0, std::uint32_t shot_index = 0,
             bool blade_burst = false, MeleeSwing swing = {}, BulletWalls walls = {});
    void add_authoritative(const av::net::ShotEvent&, double seconds, bool own_prediction,
                           bool enemy = true, std::string_view weapon = {}, std::string_view skin = {},
                           MeleeSwing swing = {}, BulletWalls walls = {},
                           std::uint32_t remote_actor = remote_agent_id, std::uint64_t viewpoint_actor = 0);
    void add_remote(const av::sim::PelletResult&, double seconds, std::uint32_t shooter = 0,
                    std::string_view weapon = {});
    void confirm_hit(av::sim::Vec3 point, bool headshot, double seconds);
    void confirm_hit(av::sim::Vec3 point, av::sim::HitZone zone,
                     std::optional<av::sim::Vec3> direction, bool human, double seconds,
                     std::uint32_t actor = 0,
                     std::optional<ConfirmedHitAttachment> confirmed = std::nullopt,
                     std::optional<av::net::HitAnchorMetadata> exact = std::nullopt);
    // Only visual spark state; separate from all confirmed effects.
    PredictedWorldSparks& predicted_world_sparks() { return predicted_world_sparks_; }
    [[nodiscard]] std::span<const PredictedWorldSpark> predicted_sparks() const
    { return predicted_world_sparks_.sparks(); }
    void damage_from(av::sim::Vec3 origin, double seconds);
    // Moves the held gun to its next color once the inspect that began at start lasts long enough.
    void inspect(std::string_view skin, std::optional<double> start, double seconds);
    [[nodiscard]] std::uint8_t inspect_color(std::string_view skin) const;
    [[nodiscard]] std::optional<DamageIndicator> damage_indicator(const av::MapCamera&,
                                                                   double seconds) const;
    [[nodiscard]] std::span<const DrillTracer> tracers() const { return tracers_; }
    [[nodiscard]] std::span<const DrillDecal> decals() const { return decals_; }
    [[nodiscard]] std::span<const DrillHitBurst> bursts() const { return bursts_; }
    [[nodiscard]] std::span<const DrillBloodImpact> blood_impacts() const { return blood_impacts_; }
    [[nodiscard]] std::uint64_t clear_epoch() const { return clear_epoch_; }

private:
    // One online shot carries several events (pellets and extra wall holes) with the same id.
    // The selection and cycle index are decided once and reused for its siblings.
    struct ShotTracer {
        std::uint32_t shot{};
        std::uint32_t index{};
        bool selected{};
    };
    bool tracer_selected(bool enemy, std::string key, std::optional<std::uint32_t> seed = {});
    std::uint32_t cycle_index(std::string key, double seconds);
    void add_tracer(DrillTracer);
    // The walls one bullet has met so far.
    struct BulletRun {
        std::uint64_t entry{};
        bool later{};
    };
    void mark_bullet(const BulletWalls&, const av::sim::Vec3& direction, double distance, BulletRun&);
    void add_decal(const av::sim::WallImpact&, const av::sim::Vec3& origin, double seconds,
                   std::optional<std::uint32_t> prediction = {}, std::string_view skin = {},
                   std::uint64_t id = 0, std::optional<MeleeSwing> melee = {});
    TracerSettings tracer_settings_;
    TracerCatalog tracer_catalog_;
    std::unordered_map<std::string, std::pair<std::uint32_t, double>> cycle_counts_;
    std::unordered_map<std::string, std::uint32_t> tracer_counts_;
    std::unordered_map<std::string, ShotTracer> shot_tracers_;
    std::vector<DrillTracer> tracers_;
    std::vector<DrillDecal> decals_;
    // Predicted marks of the last confirmed shot, waiting for their server contact.
    std::vector<DrillDecal> replaced_;
    std::unordered_map<std::uint32_t, BulletRun> bullet_runs_;
    PredictedWorldSparks predicted_world_sparks_;
    std::vector<DrillHitBurst> bursts_;
    std::vector<DrillBloodImpact> blood_impacts_;
    std::uint64_t next_tracer_id_{1};
    std::uint64_t next_decal_id_{1};
    std::uint64_t next_blood_impact_id_{1};
    std::uint64_t clear_epoch_{};
    HeadshotEffect headshot_effect_{HeadshotEffect::sparks};
    std::mt19937 burst_random_{1};
    unsigned burst_variants_{1}, max_bursts_{24};
    double burst_life_{.18};
    int previous_burst_{-1};
    std::optional<std::pair<av::sim::Vec3, double>> damage_;
};

struct SessionPresentation {
    struct Result {
        std::string_view id;
        const av::sim::DrillResult& stats;
    };

    SessionPresentation(const av::sim::WeaponDefinition&, const av::sim::WeaponState&, int slot,
                        std::optional<double> ads_progress = std::nullopt);

    IngameHudData hud;
    av::CrosshairInput crosshair;
    int slot;
    std::string_view viewmodel_override;
    const DrillShotEffects* effects{};
    std::span<const DrillKillEvent> kills;
    std::optional<Result> result;
    std::optional<DamageIndicator> damage_indicator;
    std::optional<CombatReport> combat_report;
    std::optional<double> death_age;
    double fade{};
    std::uint32_t killer_id{};
    av::sim::DrillBlind blind{};
};

using av::sim::waiting_range_map_id;

struct DrillLaunchOptions {
    std::string start_weapon;
    std::string secondary_weapon;
    std::string primary_weapon;
    std::optional<std::string> rank_id;
    std::optional<av::sim::DrillTweaks> tweaks;
    std::optional<av::sim::AimRushPick> aim_rush;
    std::optional<std::uint32_t> seed;
    std::optional<WorkshopOrigin> workshop;
    bool creator{};   // Keeps its authored rank unless the player picked one.
    bool own_drill{}; // Made on this computer, not downloaded. Keeps its own death rule.
    std::shared_ptr<const av::sim::DrillFile> creator_scene;
    std::optional<av::sim::PlayerSpawn> waiting_range;
    bool ranked_dash_dodge{}; // Explicit Workshop capability from the loading thread.
    void apply_replay(const av::client::DrillRecording& run);
};

// Loads only the authored scene through the same catalog-checked path as the
// real session; no collision, rig, audio or GPU resource construction.
[[nodiscard]] av::sim::DrillPlan build_loading_drill_plan(const std::filesystem::path& root,
    const Drill& drill, const DrillLaunchOptions& launch);

class DrillSession {
public:
    [[nodiscard]] static std::pair<std::unique_ptr<DrillSession>, std::filesystem::path> start_waiting_range(
        const std::filesystem::path& root, std::string weapon, std::string secondary,
        const std::string& movement_ruleset, std::uint32_t seed);
    DrillSession(const std::filesystem::path& root, const Drill& drill, int rank,
                 std::string agent = "jett", std::string movement_ruleset = "valorant",
                 DrillLaunchOptions launch = {});
    DrillSession(const std::filesystem::path& root, av::sim::DrillFile drill, int rank,
                 av::sim::CollisionWorld collision, av::sim::ProjectileWorld projectiles,
                 av::sim::ProjectileWorld ground, std::string agent = "jett",
                 std::string movement_ruleset = "valorant",
                 DrillLaunchOptions launch = {});

    void apply_input(const av::InputSample&, const PlayerSettings&, const Settings&);
    [[nodiscard]] const MovementFeedback& movement_feedback() const { return movement_feedback_; }
    void set_headshot_effect(HeadshotEffect effect) { shot_effects_.set_headshot_effect(effect); }
    void set_tracer_skins(std::array<std::string, 3> skins) { tracer_skins_ = std::move(skins); }
    void set_inspect_clips(std::array<bool, 3> clips) { inspect_clips_ = clips; }
    void advance(double elapsed, DrillAudio* audio);
    void begin_recording();
    void begin_ranked_recording(bool eligible);
    void enable_preaim_analysis();
    bool begin_playback(av::client::DrillRecording recording);
    [[nodiscard]] bool watching() const { return playback_.has_value(); }
    [[nodiscard]] std::size_t playback_size() const { return playback_->inputs().size(); }
    [[nodiscard]] const auto& playback_kills() const { return playback_kills_; }
    void advance_playback(double elapsed, bool paused, double speed, DrillAudio* audio);
    static void seek_playback(std::optional<DrillSession>& session, std::size_t target, DrillAudio* audio);
    [[nodiscard]] bool playback_active() const { return playback_.has_value() && !playback_finished(); }
    [[nodiscard]] bool playback_finished() const { return playback_ && (result().complete || round_.tick() >= playback_->inputs().size()); }
    [[nodiscard]] const std::optional<av::client::DrillRecording>& recording() const { return recording_; }
    [[nodiscard]] std::shared_ptr<const av::client::DrillRecording> take_shared_recording() {
        if (!workshop_origin_ || !workshop_origin_->ranked || !workshop_origin_->share_replay ||
            !recording_ || recording_->inputs().empty()) return {};
        auto recording = std::make_shared<const av::client::DrillRecording>(std::move(*recording_));
        recording_.reset();
        return recording;
    }
    bool is_creator_recording() const { return creator_take_.has_value(); }
    std::optional<nlohmann::json> take_creator_recording() {
        if (!creator_take_) return std::nullopt;
        auto take = creator_take_->finish();
        creator_take_.reset();
        return take;

    }
    void reset_waiting_range(const std::string& weapon);
    [[nodiscard]] int waiting_range_score() const { return round_.waiting_range_score(); }
    void resume();
    // Dev aid (--auto-walk): a held move direction that replaces the bound keys.
    void set_auto_move(int forward, int strafe) { auto_move_ = {forward, strafe}; }
    void set_auto_fire(bool fire) { auto_fire_ = fire; }
    void set_view_angles(double yaw, double pitch);
    [[nodiscard]] double alpha() const;
    [[nodiscard]] av::MapCamera camera(double fov) const;
    [[nodiscard]] av::MapCamera camera(double fov, double alpha) const;
    // The local pawn at the same interpolated state the camera uses (feet, eye, crouch).
    [[nodiscard]] av::sim::MovementPose render_pose(double alpha) const;
    // The camera as the last input left it, before recoil or spring offsets.
    [[nodiscard]] const av::ViewAngles& view() const noexcept { return view_; }
    [[nodiscard]] av::ViewmodelInput weapon_view() const;
    [[nodiscard]] av::ViewmodelInput weapon_view(double alpha) const;
    [[nodiscard]] av::CrosshairInput crosshair(unsigned height) const;
    [[nodiscard]] SessionPresentation presentation() const;
    [[nodiscard]] ScoreboardHud scoreboard_hud(std::string_view player_name = {},
                                               int agent_color = -1,
                                               std::string_view drill_name = {}) const;
    [[nodiscard]] bool fired() const { return result().shots != previous_shots_; }
    [[nodiscard]] bool hit_feedback() const { return hit_feedback_ > 0; }
    [[nodiscard]] const av::sim::DrillResult& result() const { return round_.result(); }
    [[nodiscard]] const PracticeTimeline& timeline() const { return timeline_; }
    [[nodiscard]] PracticeTimeline take_timeline() { return std::exchange(timeline_, {}); }
    [[nodiscard]] const av::sim::MovementRules& movement() const { return movement_; }
    [[nodiscard]] const std::string& id() const { return drill_.item.shareCode; }
    [[nodiscard]] const av::sim::DrillFile& drill_file() const { return drill_; }
    // The agent a bot is drawn as, on screen, in the top HUD and in the death report.
    [[nodiscard]] std::string_view display_look(const av::sim::DrillBot& bot) const;
    [[nodiscard]] const std::optional<WorkshopOrigin>& workshop_origin() const { return workshop_origin_; }
    [[nodiscard]] const av::sim::DrillRound& round() const { return round_; }
    void advance_angle_aids(const PlayerSettings&, bool running = false);
    void apply_angle_aids(IngameHudData&, const av::MapCamera&, float aspect);
    [[nodiscard]] const AngleAidSettings& angle_aids() const noexcept { return angle_aids_; }
    // port: app/site/next/js/OkAdunfX.js:948 (next-bot-xray-v1) @91eb5be
    [[nodiscard]] std::optional<std::uint32_t> next_bot_xray_id(
        const BotOrderHud& order) const noexcept
    {
        if (!angle_aids_.next_bot_xray || result().complete || result().playerDied) {
            return std::nullopt;
        }
        return order.next_id;
    }
    [[nodiscard]] av::sim::RouteSession* route_session() noexcept
    {
        return route_session_ ? &*route_session_ : nullptr;
    }
    [[nodiscard]] const av::sim::RouteSession* route_session() const noexcept
    {
        return route_session_ ? &*route_session_ : nullptr;
    }
    [[nodiscard]] const av::sim::CollisionWorld& collision() const noexcept { return collision_; }
    [[nodiscard]] const av::sim::MapDoors& map_doors() const noexcept { return map_doors_; }
    [[nodiscard]] std::shared_ptr<const std::vector<HeadWallLine>> head_wall_lines();
    [[nodiscard]] bool used_unranked_aids() const { return used_unranked_aids_; }
    [[nodiscard]] const av::sim::WeaponDefinition& weapon() const { return round_.weapon(); }
    [[nodiscard]] double look_zoom(const PlayerSettings&) const;
    [[nodiscard]] const av::sim::DrillBodies& bodies() const { return bodies_; }
    [[nodiscard]] std::span<const av::sim::DrillBot> bots() const { return round_.bots(); }
    // Session time at render `alpha`, between the last two ticks like the camera.
    [[nodiscard]] double render_seconds(double alpha) const
    {
        return previous_time_ + std::clamp(alpha, 0.0, 1.0) * (result().time - previous_time_);
    }
    // The bot pose at render time `alpha`, matching the camera interpolation.
    [[nodiscard]] av::sim::DrillBodies::Pose bot_draw_pose(const av::sim::DrillBot& bot,
                                                           double alpha) const;
    [[nodiscard]] std::span<const av::sim::DrillFlashThrow> flash_throws() const
    {
        return round_.flash_throws();
    }
    [[nodiscard]] bool nearsight() const { return round_.nearsight(); }
    [[nodiscard]] const av::sim::DrillBlind& blind() const { return round_.blind(); }
    [[nodiscard]] const av::sim::FlashRules& flash_rules() const { return round_.flash_rules(); }
    [[nodiscard]] std::span<const av::sim::Triangle> blocks() const { return blocks_; }
    [[nodiscard]] std::span<const av::sim::Triangle> render_blocks() const {
        return render_blocks_;
    }
    [[nodiscard]] const av::sim::ProjectileWorld* camera_world() const { return &projectiles_; }
    [[nodiscard]] std::array<float, 3> local_feet() const
    {
        const auto& pos = round_.player().position;
        return {static_cast<float>(pos.x), static_cast<float>(pos.y), static_cast<float>(pos.z)};
    }
    [[nodiscard]] const DrillShotEffects& shot_effects() const { return shot_effects_; }
    [[nodiscard]] std::span<const DrillKillEvent> kill_events() const { return kill_events_; }
    [[nodiscard]] av::InputSample scripted_input(const PlayerSettings&, const Settings&);
    [[nodiscard]] bool script_seeing_target() const { return script_target_since_.has_value(); }
    static constexpr unsigned spray_shots = 15;
    [[nodiscard]] unsigned script_shots() const { return static_cast<unsigned>(result().shots); }
    // AIMVAL_TEST_HITROLL capture aid: 1 once the still before the roll may be taken, 2 while the headshot roll
    // is held at its peak.
    [[nodiscard]] unsigned hit_roll_test_stage() const { return hit_roll_test_; }

    // port: app/site/local/weapon-loadout.mjs (select, held) @f74986c
    [[nodiscard]] int active_slot() const { return loadout_.active(); }
    [[nodiscard]] const std::string& active_weapon() const { return loadout_.active_weapon(); }
    [[nodiscard]] const std::string& slot_weapon(int slot) const { return loadout_.weapon(slot); }
    [[nodiscard]] std::string skin_key() const { return loadout_.skin_key(); }
    [[nodiscard]] std::string skin_key(int slot) const { return loadout_.skin_key(slot); }
    [[nodiscard]] std::string viewmodel_weapon() const { return loadout_.viewmodel_weapon(); }
    [[nodiscard]] std::string viewmodel_weapon(int slot) const
    {
        return loadout_.viewmodel_weapon(slot);
    }
    [[nodiscard]] double weapon_ready_seconds() const { return loadout_.ready_seconds(); }
    [[nodiscard]] double equip_seconds() const;
    [[nodiscard]] double equip_ready_at() const { return equip_ready_; }
    [[nodiscard]] int magazine() const { return round_.weapon_state().magazine; }
    // port: app/site/next/js/OkAdunfX.js (BuyMenuLayer buy) @91eb5be
    [[nodiscard]] bool buy_allowed() const;
    [[nodiscard]] av::sim::BuyOriginal buy_original() const;
    [[nodiscard]] const std::string& armor_kind() const { return armor_kind_; }
    bool buy_weapon(const std::string& weapon);
    bool buy_armor(const std::string& kind);
    // Start a run with the carried picks. Returns true when a gun changed.
    bool apply_carry(const nlohmann::json& carried);
    void set_walk_log(const std::filesystem::path& path);

private:
    struct InitState;
    void save_playback_start();
    static InitState make_client_init_state(
        const std::filesystem::path& root, const Drill& drill,
        const std::string& movement_ruleset, const DrillLaunchOptions& launch);
    static InitState make_map_init_state(const std::filesystem::path& root,
        av::sim::DrillFile loaded, const std::string& movement_ruleset,
        std::filesystem::path collision_path = {});
    static InitState make_synthetic_init_state(
        const std::filesystem::path& root, av::sim::DrillFile drill,
        av::sim::CollisionWorld collision, av::sim::ProjectileWorld projectiles,
        av::sim::ProjectileWorld ground, const std::string& movement_ruleset,
        const DrillLaunchOptions& launch);
public:
    DrillSession(InitState, const std::filesystem::path& root, int rank,
                 std::string agent, const DrillLaunchOptions& launch);
private:
    int build_rank_;
    DrillLaunchOptions build_launch_;
    std::shared_ptr<const InitState> playback_start_;
    std::vector<std::size_t> playback_kills_;
    std::size_t playback_event_{};
    void apply_playback_events();
    bool purchase_weapon(const std::string& weapon);
    std::filesystem::path rules_;
    av::sim::DrillFile drill_;
    const std::optional<WorkshopOrigin> workshop_origin_;
    std::optional<av::client::CreatorTake> creator_take_;
    av::sim::DrillBodies bodies_;
    av::sim::MovementRules movement_;
    av::sim::WeaponRules weapons_;
    std::filesystem::path collision_path_;
    std::vector<av::sim::Triangle> blocks_, render_blocks_, projectile_blocks_;
    // Kill Contract: the covers drop mid round, so their bullet blocks go away.
    bool covers_dropped_{};
    av::sim::CollisionWorld collision_;
    av::sim::MapDoors map_doors_;
    bool door_use_ = false;
    av::sim::ProjectileWorld projectiles_, ground_;
    AngleAidSettings active_angle_aids(const PlayerSettings&) const;
    bool advance_route_session(bool running);
    AngleAidSettings angle_aids_;
    bool used_unranked_aids_{};
    std::optional<av::sim::RouteSession> route_session_;
    av::sim::DrillBodies::Scratch body_scratch_;
    std::vector<av::sim::RouteBotSnapshot> angle_aid_snapshots_;
    bool route_session_attempted_{};
    std::shared_ptr<const std::vector<HeadWallLine>> head_wall_lines_;
    std::array<double, 3> wall_lines_view_{};
    void refresh_minimap_cache() const;
    void write_minimap_markers(std::vector<MinimapMarker>& markers, bool with_order) const;
    mutable DrillMinimapCache minimap_cache_;
    void write_minimap_pulses(std::vector<MinimapPulse>& pulses) const;
    [[nodiscard]] bool ability_busy() const;
    std::string agent_;
    std::string armor_kind_;
    av::sim::DrillRound round_;
    std::optional<av::client::DrillRecording> recording_;
    std::string recording_movement_ruleset_;
    std::optional<av::client::DrillRecording> playback_;
    bool recording_started_{};
    PracticeTimeline timeline_;
    DrillLoadout loadout_;
    std::optional<int> pending_slot_;
    bool auto_equip_strongest_{}, auto_equip_skip_melee_{};
    double equip_start_{}, equip_ready_{};
    mutable av::TourDeForcePresentation tour_de_force_;
    mutable aimval::HandTracker hand_tracker_; // Start time of the hand clip on screen.
    std::optional<double> inspect_start_;
    std::optional<double> material_inspect_start_;
    std::array<std::string, 3> slot_keys_{"1", "2", "3"};
    std::array<std::string, 4> ability_keys_{};
    std::optional<IngameHudData::PracticeKeys> practice_keys_;
    std::array<unsigned, 2> practice_key_codes_{};
    std::optional<av::sim::Vec3> practice_landing_;
    double practice_landing_refresh_{};
    bool practice_can_find_{}, practice_keys_hidden_{};
    DrillShotEffects shot_effects_;
    std::array<std::string, 3> tracer_skins_;
    std::array<bool, 3> inspect_clips_{};
    bool gun_inspect_audio_{};
    std::map<std::uint32_t, CombatParticipantReport> combat_participants_;
    CombatReport combat_report_;
    std::uint32_t killer_id_{};
    std::optional<double> death_age_;
    bool skip_death_cam_{};
    std::vector<DrillKillEvent> kill_events_;
    double multikill_seconds_{3}, last_kill_time_{-1e9};
    unsigned kill_streak_{};
    av::ViewAngles view_;
    av::sim::DrillInput intent_;
    MovementFeedback movement_feedback_;
    bool movement_feedback_enabled_{};
    std::array<bool, 9> movement_keys_{};
    std::bitset<259> held_;
    double tick_budget_{}, hit_feedback_{}, previous_time_{};
    av::sim::PlayerState previous_;
    std::optional<av::sim::PlayerState> previous_before_borrow_;
    PreviousPoseCache<av::sim::DrillBodies::Pose> previous_bot_poses_;
    av::sim::WeaponState previous_weapon_;
    av::vm::AimSway aim_spring_;
    av::vm::LandingCameraShake land_shake_;
    av::vm::HitRollShake hit_roll_;
    std::optional<double> last_spring_yaw_, last_spring_pitch_;
    // Camera at the fire press that set click_, before motion that came after it in the frame.
    std::optional<av::sim::ViewAngles> click_view_;
    std::array<int, 2> auto_move_{};
    bool auto_fire_{};
    bool jump_{}, reload_{}, alternate_{}, inspect_{}, click_{}, release_fire_{}, ads_held_{}, zoom2_held_{};
    double scope_opened_at_{-1e9};
    int pending_rescope_{};
    bool auto_rescope_{};
    bool crouch_last_pressed_{}, crouch_toggled_{};
    std::array<bool, 5> ability_edge_{}; // C, Q, E, X, weapon select.
    std::uint64_t previous_shots_{};
    bool script_fire_{}, script_walk_{}, script_ads_{};
    unsigned hit_roll_test_{};
    std::optional<double> script_target_since_;
    std::unique_ptr<std::ofstream> walk_log_;
};

// Builds the map's collision ahead of a drill, so the next DrillSession on it starts at once.
void preload_drill_map(const std::filesystem::path& root, std::string_view map,
                       const std::string& movement_ruleset);
DrillResult save_drill_result(std::string_view id, const av::sim::DrillResult&,
                              const std::filesystem::path& history_dir, bool timed = false);

}
