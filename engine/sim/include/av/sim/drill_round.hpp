#pragma once

#include "av/sim/abilities.hpp"
#include "av/sim/drill_body.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace av::sim {

struct DrillBot {
    std::uint32_t id = 0;
    std::string_view templateId, spawnerId;
    const ActorBody* body = nullptr;
    Vec3 position{}, home{}, offset{};
    double yaw = 0;
    double scale = 1;
    double crouch = 0;
    double health = 0;
    double armor = 0;
    bool alive = true;
    bool visible = true;
    std::uint64_t bornTick = 0;
    bool armed = false, running = false, airborne = false, reloading = false;
    double pitch = 0;
    bool poseMoving = false, poseRunning = false;
    std::string_view moveDir = "forward";
    double walkTime = 0;
    Vec3 walkVelocity{};
    bool hasWalkVelocity = false;
    // Kill Contract: Iso's Double Tap shield absorbs the first hit.
    bool isoShield = false;
    std::uint64_t isoShieldBreakTick = 0;
    bool hushPulled = false; // on its way to the middle of a Displacement
    bool hushLifted = false; // held in the air by her ultimate
    int airPhase = 0;
    double airTime = 0;
    std::optional<std::uint64_t> deathTick;
    HitZone deathZone = HitZone::body;
    double deathDamage = 0;
    Vec3 deathFrom{};
    std::int64_t blindFromTick = -1, blindUntilTick = -1;
    std::string_view heldWeapon;
    std::int64_t lastWeaponFireTick = -1, reloadStartTick = -1;
    bool scoped = false;
};

[[nodiscard]] inline DrillBodies::Pose bot_pose(const DrillBot& bot)
{
    const double crouch = bot.body && bot.body->animation_motion().starts_with("crouch")
        ? 1.0 : bot.crouch;
    return {bot.position + bot.offset, bot.yaw, bot.scale, crouch, bot.pitch,
            bot.walkTime, bot.poseMoving, bot.poseRunning, bot.walkVelocity,
            bot.hasWalkVelocity, bot.moveDir, bot.airPhase, bot.airTime};
}

struct DrillSpawn {
    std::uint32_t id;
    std::string_view templateId;
    Vec3 position;
};

struct DrillEnemyShot {
    std::uint32_t id;
    bool hit;
    HitZone zone;
    double damage;
    double distance;
    double healthAfter;
    Vec3 origin{}, direction{};
    std::optional<PelletResult> trace;
    // Why a lethal shot missed: 1 the bot died or respawned while it was held,
    // 2 post-kill grace (openVaim 1.5.0 lethal-grace-v1 "traded").
    int traded = 0;
    bool last = false; // Emptied the magazine.
    std::string_view fireSound{};
    bool weaponAction = false; // Actual shooter action, not a synthetic ability damage event.
};

struct DrillHit {
    std::uint32_t id;
    HitZone zone;
    double damage;
    bool eliminated = false;
};

// Anti-flash drills (M5.6). A cross bot throws the ability named at a flash stop, and
// the blind depends on where the player is looking when it pops. Port of
// app/site/next/js/BiMsX6Xn.js (beautified 1063921-1065350, 249570-249900) @f74986c.
//
// A curve key matches upstream's `wa(n, e)` cubic sample: the incoming handle is the
// previous key's `leave` and the outgoing handle is the next key's `arrive`, both
// scaled by the span in seconds.
struct FlashCurveKey {
    double t = 0;
    double v = 0;
    double arrive = 0;
    double leave = 0;
    bool cubic = false;
};

struct FlashRules {
    double pop = 0.6;
    double maxBlind = 1.1;
    double minFraction = 0.0675;
    double minSeconds = 0.05;
    double turnAwayDegrees = 120;
    double throwHeight = 1.2;
    double occlusionMargin = 0.05;
    // A flash counts on the results screen when the player looks within this angle and
    // the blind lasts longer than minAffectedSeconds (BiMsX6Xn.js 249877 Z5).
    double blindedDegrees = 70;
    double minAffectedSeconds = 0.07425;
    std::vector<FlashCurveKey> yawCurve, pitchCurve;
    // Phoenix throw arc, `lo` and the LS/PS curves (BiMsX6Xn.js 249620, 249700).
    double arcSpeed = 14;
    double arcTimestep = 0.042857;
    double arcBendTime = 0.6;
    double arcUpDegrees = 6;
    std::array<std::array<double, 2>, 2> arcBend{{{0, -25}, {0.6, 90}}};
    std::array<std::array<double, 2>, 3> arcSpeedCurve{{{0, 1}, {0.5, 1}, {1, 0.7}}};

    [[nodiscard]] static FlashRules load(const nlohmann::json& drillRules);
};

struct DrillFlash {
    std::uint32_t id = 0;
    Vec3 source{};
    double seconds = 0;
    double yawDeg = 0, pitchDeg = 0, angleDeg = 0, fraction = 0;
    // "" for a blind, otherwise "occluded", "turned-away" or "below-threshold".
    std::string_view blocked;
    std::string agent = "phoenix"; // agent-flash-v1
};

struct DrillBlind {
    Vec3 source{};
    double from = -1;
    double until = -1;
    double seconds = 0;
    // The flash agent of the pop, for the whiteout look (web flash event `agent`).
    std::string agent;

    [[nodiscard]] bool active(double seconds) const { return until > seconds; }
    [[nodiscard]] double remaining(double seconds) const
    {
        return until > seconds ? until - seconds : 0;
    }
};

// A flash in flight, from the bot's hand to the detonation point.
struct DrillFlashThrow {
    std::uint32_t id = 0;
    Vec3 origin{};
    Vec3 target{};
    double thrownAt = 0;
    double detonateAt = 0;
    double yaw = 0;
    double scale = 1;
    bool right = true;
    std::string agent; // "phoenix", "kayo", "breach" and so on.
    // agent-flash-v1: the web shot (BiMsX6Xn.js V8). target is the aim point, boom the pop.
    Vec3 boom{};
    double teleAt = 0, endAt = 0;
    Vec3 normal{0, 1, 0};
    double swing = 0;
    bool hasRebound = false;
    Vec3 rebound{};
    bool fizzle = false;
    double brokenAt = -1;     // -1: not destroyed
    bool kUnder = false;
    double kBounce = -1;      // -1: no bounce
    std::vector<double> kpath; // Kayo flight, x y z every 0.05 s
    bool flashed = false;     // the pop blinded for more than 0.1 s (Zh `flashed`)
};

// agent-flash-v1: port of BiMsX6Xn.js cI (launch timings), J5 (flight point), $5 (blind),
// e8 (Reyna view cone) for the non-Phoenix flash agents.
struct FlashAgentLaunch {
    double tele = 0, pop = 0, end = 0;
    Vec3 boom{};
    double maxDuration = 0;
    bool fizzle = false;
};
[[nodiscard]] FlashAgentLaunch flash_agent_launch(std::string_view agent, Vec3 origin, Vec3 target,
                                                  Vec3 normal, double swing,
                                                  const Vec3* rebound);
[[nodiscard]] Vec3 flash_agent_point(const DrillFlashThrow& shot, double t);
[[nodiscard]] Vec3 flash_agent_point(std::string_view agent, Vec3 origin, Vec3 target, Vec3 normal,
                                     double swing, const Vec3* rebound, double t);
struct FlashBlindAgent {
    double seconds = 0, yawDeg = 0, pitchDeg = 0, angleDeg = 0, fraction = 0;
    std::string_view blocked;
};
[[nodiscard]] FlashBlindAgent flash_blind_agent(std::string_view agent, Vec3 eye, double yaw,
                                                double pitch, Vec3 source, bool blocked,
                                                double maxBlind);
[[nodiscard]] bool reyna_in_view(Vec3 eye, double yaw, double pitch, Vec3 source);
struct FlashViewAngles {
    double yawDeg = 0, pitchDeg = 0, angleDeg = 0, distance = 0;
};
[[nodiscard]] FlashViewAngles flash_view_angles(Vec3 eye, double yaw, double pitch, Vec3 source);

struct FlashBlindInput {
    Vec3 eye{};
    double yaw = 0;
    double pitch = 0;
    Vec3 source{};
    bool blocked = false;
};

struct FlashBlind {
    double seconds = 0;
    double yawDeg = 0, pitchDeg = 0, angleDeg = 0, fraction = 0;
    std::string_view blocked;
};

[[nodiscard]] FlashBlind flash_blind(const FlashRules& rules, const FlashBlindInput& input);
// hush-kit-v2: Flashbulb. The game multiplies its distance curve by the weaker of the yaw and pitch curves.
[[nodiscard]] double flash_blind_hush(const HushRules& rules, Vec3 eye, double yaw, double pitch, Vec3 source);
[[nodiscard]] bool flash_counts_as_blind(const FlashRules& rules, const DrillFlash& flash);
[[nodiscard]] Vec3 flash_arc_point(const FlashRules& rules, Vec3 origin, double yaw,
                                   bool right, double scale, double seconds);
// Solves the bend and distance scale that land the arc on `target` (kS, 249655).
void flash_throw_curve(const FlashRules& rules, Vec3 origin, Vec3 target, bool right,
                       double& yaw, double& scale);

struct DrillKill {
    std::uint32_t id = 0;
    std::uint64_t missesBefore = 0;
    std::optional<std::int64_t> reactionTicks; // Empty arena only.
};

struct DrillResult {
    std::string rank;
    double score = 0;
    double time = 0;
    std::uint64_t kills = 0, shots = 0, hits = 0;
    bool playerDied = false;
    bool fell = false; // The player entered a kill volume.
    bool complete = false;
    // "time", "cleared" (no spawner can produce another target) or "died", set on completion.
    std::string endReason;
    double healthLeft = 0;
    std::optional<std::uint64_t> targetsTotal;
    std::uint64_t humanoidHits = 0, headshots = 0, expired = 0;
    std::uint64_t enemyShotsFaced = 0, enemyShotsHit = 0;
    double damageTaken = 0;
    std::vector<DrillKill> killLog;
    std::optional<int> stars; // Moment drills only, 0 to 3.

    // Anti-flash drill counters, shown on the results screen when nonzero.
    std::uint64_t flashesFaced = 0, flashesBlinded = 0;
    double flashBlindSeconds = 0;

    std::uint64_t covered = 0, coveredHead = 0;
    bool trackingZones = false, trackPct = false;

    struct ErrorSample {
        std::uint64_t tick;
        double movement, firing;

        // app/shooting-error.js:30-38 at 91eb5be.
        [[nodiscard]] static ErrorSample from_shot(std::uint64_t tick, const WeaponShot& shot)
        {
            const double total = std::max(0.0, shot.spreadDegrees);
            const double firing = std::clamp(shot.firingDegrees, 0.0, total);
            return {tick, total - firing, firing};
        }
    };
    std::vector<ErrorSample> shootingErrors;

    [[nodiscard]] double hit_rate() const
    {
        return shots ? static_cast<double>(hits) / static_cast<double>(shots) : 0;
    }
};

struct DrillInput {
    unsigned meleeSwingCount = 3;
    MovementInput movement;
    // Aim at the ordered input event that fired the shot. When set, this tick's shot uses it
    // instead of `movement.view`, which is the aim at the end of the frame. Movement, abilities
    // and later ticks keep using `movement.view`.
    std::optional<ViewAngles> shotView;
    bool fire = false;
    bool reload = false;
    bool alternate = false;
    bool inspect = false;
    bool inspectHeld = false;
    bool naruKami = false;
    bool kuronamiMelee = false;
    std::optional<int> zoom;
    // M8 ability actions. Presses are edges; glide is the held jump button.
    bool ability1 = false; // C
    bool ability1Held = false;
    bool ability2 = false; // Q
    bool ability3 = false; // E
    bool ultimate = false; // X
    bool glide = false;
    bool weaponSelect = false; // 1, 2 or 3 pressed.
    bool nominalCadence = false; // Explicit live/recording-version policy.
    bool legacyClickCadence = false; // Native recordings before version 7.
    bool legacyPrimaryRefire = false; // Native recordings before version 8 and signed ranked drills.
};

// port: app/site/next/js/CnrSARj_.js:14 @91eb5be
struct DrillWaves {
    enum class Phase { gap, live, done } phase = Phase::gap;
    double next = 0;
    int wave = 1, waves = 1, group = 1, groups = 1, play = 1, plays = 1, round = 1;
    bool first = true;
};

// Read-only Kill Contract and Counter Raze state for the HUD and tests.
struct DrillSpecialView {
    struct Satchel { Vec3 position{}; unsigned index{}; bool armed{}; bool stuck{}; std::int64_t boomTick = -1; };
    std::vector<Satchel> razeSatchels;
    bool isoDuel = false;
    double isoDropAt = 0, isoTimeout = 0, isoSeconds = 0;
    bool isoDropped = false;
    bool isoShield = false;
    bool razeIntercept = false;
    bool razeHolding = false;
    bool razeOnDot = false;
    bool razeGreen = false;
    int razeAttempt = 0;
    bool razeRocket = false;
    Vec3 razeRocketPosition{};
    Vec3 holdPoint{};
    double holdDeg = 0;
    std::string razeResult;
    int holdDotState = 0; // 0 none, 1 red, 2 green.
};

struct DrillOptions {
    std::optional<std::uint32_t> seed;
    std::optional<std::string> rank;
    bool ownDrill = false;
    const ProjectileWorld* botGround = nullptr; // Optional pawn-surface ray scene.
    std::optional<AgentId> agent; // Player preference; a scene agent overrides it.
    int replayRules = 0;
    std::optional<PlayerSpawn> waitingRange;
    std::optional<bool> neonUnlimited; // Explicit trainer override for finite High Gear drills.
};

class DrillRound {
public:
    // The four rule/world inputs must outlive the round.
    DrillRound(DrillFile drill, const std::filesystem::path& drillRules,
               const DrillBodies& bodies, const MovementRules& movement,
               const WeaponRules& weapons, const CollisionWorld& collision,
               const ProjectileWorld& projectiles, DrillOptions options = {});
    ~DrillRound();

    void step(const DrillInput& input, bool legacyAdsMovement = false);
    void set_dash_dodge(bool enabled); // Playback selects its recorded rules before the first tick.
    [[nodiscard]] bool dash_dodge_enabled() const;
    void set_neon_slide_accuracy(bool enabled);
    [[nodiscard]] bool neon_slide_accuracy_enabled() const;
    void enable_preaim_analysis();
    [[nodiscard]] nlohmann::json preaim_analysis() const;
    // port: app/site/local/weapon-loadout.mjs (select) @f74986c
    // port: app/site/next/js/CnrSARj_.js (switch request and equipTick) @f74986c
    // Apply a slot switch at a tick boundary. The caller owns the inactive slots.
    void equip(std::string_view weapon, WeaponState state, double readySeconds);
    // Put a temporary ability weapon away and restore the saved loadout weapon.
    void cancel_ability_weapon();
    // Buy menu: fill a fresh armor kind from combat.armor.
    void set_armor(std::string_view kind);
    [[nodiscard]] std::uint64_t tick() const;
    void reset_waiting_range(std::string_view weapon);
    [[nodiscard]] int waiting_range_score() const;
    void set_timer_paused(bool paused);
    [[nodiscard]] double paused_seconds() const;
    [[nodiscard]] bool is_iso_duel() const;
    [[nodiscard]] const PlayerState& player() const;
    [[nodiscard]] const WeaponState& weapon_state() const;
    [[nodiscard]] const WeaponDefinition& weapon() const;
    [[nodiscard]] std::uint32_t equip_count() const;
    [[nodiscard]] MovementPose pose() const;
    [[nodiscard]] const DrillResult& result() const;
    [[nodiscard]] std::optional<DrillWaves> wave_state() const;
    [[nodiscard]] std::span<const DrillBot> bots() const;
    [[nodiscard]] std::span<const DrillSpawn> spawns() const;
    [[nodiscard]] std::span<const DrillEnemyShot> enemy_shots() const;
    [[nodiscard]] double health() const;
    [[nodiscard]] std::optional<double> armor() const;
    [[nodiscard]] double armor_max() const;
    [[nodiscard]] std::span<const DrillHit> hits() const;
    [[nodiscard]] std::span<const PelletResult> pellets() const;
    [[nodiscard]] std::span<const DrillFlash> flashes() const;
    [[nodiscard]] std::span<const DrillFlashThrow> flash_throws() const;
    [[nodiscard]] const DrillBlind& blind() const;
    // agent-flash-v1: a Reyna eye is in view this tick (web player.nearsight).
    [[nodiscard]] bool nearsight() const;
    [[nodiscard]] const FlashRules& flash_rules() const;
    [[nodiscard]] const AbilityView& abilities() const;
    [[nodiscard]] const AbilityState& ability_state() const;
    [[nodiscard]] std::optional<std::int64_t> hush_concuss_started() const;
    [[nodiscard]] const CloudburstRules& cloudburst_rules() const;
    [[nodiscard]] std::span<const AbilityEvent> ability_events() const;
    [[nodiscard]] DrillSpecialView special() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

struct MapWorlds {
    CollisionWorld collision;
    ProjectileWorld projectiles;
};

struct DrillMapWorlds {
    CollisionWorld collision;
    ProjectileWorld projectiles;
    ProjectileWorld ground;
};

// includeDropped false leaves out blocks that carry a positive dropAt (the Kill
// Contract covers), so a caller can rebuild the bullet world when they drop.
[[nodiscard]] std::vector<Triangle> drill_blocks(const SceneDoc& doc, bool projectiles,
                                                 bool includeDropped = true);
[[nodiscard]] std::vector<Triangle> drill_render_blocks(const SceneDoc& doc);
[[nodiscard]] ProjectileWorld drill_ground(const std::filesystem::path& collision,
                                           std::span<const Triangle> blocks,
                                           double walkableNormal);
// Same worlds as CollisionWorld::load_map and ProjectileWorld::load_map, in one GLB pass.
[[nodiscard]] MapWorlds load_map_worlds(const std::filesystem::path& collisionPath,
                                        std::span<const Triangle> blocks = {},
                                        std::span<const Triangle> projectileBlocks = {},
                                        const std::filesystem::path& ropeOverride = {});
// Client Duels may borrow unchanged drill terrain. A miss does not populate the drill cache.
[[nodiscard]] MapWorlds load_client_map_worlds(const std::filesystem::path& collisionPath,
                                               const std::filesystem::path& ropeOverride = {});
// Loads collision, projectile, and bot ground worlds from a map sidecar in one GLB pass.
[[nodiscard]] DrillMapWorlds load_drill_map_worlds(
    const std::filesystem::path& collisionPath,
    std::span<const Triangle> blocks,
    std::span<const Triangle> projectileBlocks,
    double walkableNormal,
    const std::filesystem::path& ropeOverride = {});

}
