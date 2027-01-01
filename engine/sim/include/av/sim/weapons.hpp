#pragma once

#include "av/core/melee_motion.hpp"
#include "av/sim/movement.hpp"
#include "av/sim/fire_cadence.hpp"

#include <array>
#include <algorithm>
#include <limits>
#include <memory>
#include <optional>

namespace av::sim {

enum class HitZone { head, body, legs };

struct DamageBand {
    double endMeters;
    std::array<double, 3> damage;
};

struct Penetration {
    double stopping = 0;
    double power = 0;
};

struct ZoomLevel {
    double magnification = 1;
    double viewmodelFovDegrees = 0;
    bool scoped = false;
};

struct WeaponDefinition;

// tools/patch-scope-zoom2.cjs:35 and app/site/next/js/OkAdunfX.js:540 @91eb5be.
[[nodiscard]] inline int scope_click_zoom(int current, int levels, bool key_only,
                                          double now, double& opened_at)
{
    if (levels <= 0) return 0;
    if (!key_only && current == 1 && levels > 1 && now - opened_at < .2) return current;
    const int next = key_only ? (current > 0 ? 0 : 1) : (current + 1) % (levels + 1);
    if (next == 1) opened_at = now;
    return next;
}

[[nodiscard]] inline int scope_second_zoom(int current, int levels, bool toggle)
{
    if (levels <= 0) return 0;
    const int target = std::min(2, levels);
    return toggle && current == target ? 0 : target;
}

class WeaponRules {
public:
    [[nodiscard]] static WeaponRules load(const std::filesystem::path& weapons,
                                          const std::filesystem::path& movement);
    [[nodiscard]] const WeaponDefinition& weapon(std::string_view id) const;
    [[nodiscard]] double penetration_budget(Penetration profile) const;
    [[nodiscard]] double penetration_cost(unsigned surface, double meters) const;
    [[nodiscard]] double penetration_damage(Penetration profile, double used) const;
    [[nodiscard]] double surface_merge_meters() const;

    struct Data;

private:
    explicit WeaponRules(std::shared_ptr<const Data> data) : data_(std::move(data)) {}
    std::shared_ptr<const Data> data_;
};

struct WeaponDefinition {
    std::string id;
    double runSpeed = 0;
    int magazineSize = 0;
    int reserveAmmo = 0;
    double reloadSeconds = 0;
    double reloadLoadSeconds = 0;
    double tacticalReloadSeconds = 0;
    double tacticalLoadSeconds = 0;
    double shellIntroSeconds = 0;
    double shellCycleSeconds = 0;
    double fireRate = 0;
    double zoomFireRate = 0;
    double zoomMoveRatio = 1;
    double zoomInSeconds = 0;
    double zoomOutSeconds = 0;
    double successiveZoomSeconds = 0;
    double zoomLockSeconds = 0;
    // hipFire.cam followPitch/followYaw: openVaim pose() reads gun.cam for the ADS pop even while zoomed.
    double camFollowPitch = .5;
    double camFollowYaw = .5;
    bool unscopeAfterShot = false;
    bool canFire = false;
    bool automaticPrimary = false;
    // Upstream aim-viewmodel equip: readySeconds gates firing, the clip only drives the pose.
    double equipReadySeconds = 0;
    std::vector<ZoomLevel> levels;
    std::vector<DamageBand> damage;
    Penetration penetration;

    struct Model;
    std::shared_ptr<const Model> model;
};

// One stream per round. Upstream forks the shot stream separately from actor/spawner RNG.
class ShotRandom {
public:
    explicit ShotRandom(std::uint32_t roundSeed);
    double next();

private:
    std::uint32_t state_;
};

enum class WeaponEase { linear, quadraticIn, quadraticOut, quadraticInOut, immediate };

struct WeaponInterpolation {
    double start = 0;
    double target = 0;
    double remaining = 0;
    double duration = 0;
    WeaponEase ease = WeaponEase::linear;
};

struct WeaponDecay {
    double value = 0;
    double time = 0;
};

struct SprayState {
    WeaponInterpolation progress, spread, pitch, yaw, switchChance, yawSign;
    WeaponDecay pitchScale, yawScale;
    double time = 0;
    double bank = 0;
    double recovery = 0;
    bool adsCameraFollow = true;
};

struct WeaponShotBurst {
    std::int64_t last_tick{-1};
    std::int64_t first_tick{-1};
    std::int64_t interval_ticks{};
    unsigned index{};
    bool heavy{};
    bool zoomed{};
    float spread_degrees{};
    float firing_degrees{};
    // Seconds from this shot until the viewmodel's ADS kick has fully recovered:
    // 1 / shot rate plus the spray recovery curve at the shot's progress target
    // (graph-runtime.mjs advance(): lastShotInterval + lastShotRecovery @f74986c).
    float cycle_seconds{};
};

struct MeleeEvent {
    std::int64_t tick{-1};
    std::int64_t light_tick{std::numeric_limits<std::int64_t>::lowest() / 2};
    std::int64_t heavy_tick{std::numeric_limits<std::int64_t>::lowest() / 2};
    unsigned combo{};
    bool heavy{};
    bool inspect{};
    bool transform{};
    av::melee::NaruForm from{av::melee::NaruForm::katana};
    av::melee::NaruForm form{av::melee::NaruForm::katana};
};

enum class MeleeAttack { none, light, heavy };

struct PendingMeleeHit {
    std::int64_t tick;
    MeleeAttack attack;
};

// port: app/site/next/js/OkAdunfX.js:948 (window.__aimNaru) @91eb5be
struct NaruKamiState {
    av::melee::NaruForm form{av::melee::NaruForm::katana};
    std::int64_t committed_tick{-1};
    bool was_melee{false};
};

enum class EquipFire : std::uint8_t { none, primary, alternate };

struct WeaponState {
    [[nodiscard]] std::int64_t reloadLoadTick(const WeaponDefinition& weapon) const;

    std::int64_t tick = 0;
    std::int64_t lastFireTick = std::numeric_limits<std::int64_t>::lowest() / 2;
    WeaponShotBurst viewmodel_burst;
    MeleeEvent melee;
    std::optional<PendingMeleeHit> pendingMelee;
    NaruKamiState naru;
    std::int64_t reloadEndTick = 0;
    std::int64_t zoomUnlockTick = 0;
    std::int64_t equipReadyTick = 0; // Firing waits for this tick after an equip.
    EquipFire queuedEquipFire = EquipFire::none;
    [[nodiscard]] bool equip_fire_due(std::int64_t shotTick) const
    {
        return queuedEquipFire != EquipFire::none && shotTick == equipReadyTick;
    }

    int magazine = 0;
    int burstRemaining = 0;
    bool alternateShot = false; // The last shot was the Classic or Bucky alternate fire.
    int zoomLevel = 0;
    bool firedThisPress = false;
    double adsAmount = 0;
    double adsLinear = 0;
    double zoomMagnification = 1;
    double zoomFovScale = 1; // World FOV as a fraction of the hip angle.
    double zoomFovFrom = 1;
    double zoomFrom = 1;
    double zoomTarget = 1;
    double zoomAmount = 1;
    double zoomDuration = 0;
    double lastRun = -1;
    double runStart = -1;
    WeaponDecay movementHip, movementZoom, movementBurst;
    double movementError = 0;
    double movementBurstError = 0; // Classic right click burst only.
    double landingTime = -1;
    double landingSpeed = 0;
    bool wasGrounded = true;
    unsigned stance = 0;
    SprayState hip, zoom, burst;
    ViewAngles shotRecoil{}, cameraRecoil{}; // Radians.
    std::optional<double> lastScheduledFireTick;
    // Separate from openVaim recording timing. Not currently serialized in network snapshots.
    NominalFireCadence nominalCadence;
};

struct WeaponInput {
    bool captureLegacyCameraFollow = false;
    unsigned meleeSwingCount = 3;
    bool fire = false;
    bool reload = false;
    bool alternate = false; // Edge.
    bool inspect = false; // Edge.
    bool inspectHeld = false;
    bool naruKami = false;
    bool kuronamiMelee = false;
    bool holdFire = true;
    bool limitedAmmo = true; // Upstream drills can opt into unlimited ammo.
    bool perfectAccuracy = false;
    bool movable = true;
    bool blocked = false;
    bool crouchHeld = false;
    std::optional<double> ropeSpeed;
    std::optional<double> landingSpeed; // Speed before movement clears vertical velocity.
    std::optional<unsigned> taggedStance;
    bool openVaimReplay = false;
    double taggedSpeed = 0;
    // Offline/fixture opt-in only. Do not enable for live networking or recorded drills
    // until the fractional phase is represented in their state contracts.
    bool nominalCadenceExperiment = false;
    bool suppressMovementError = false; // Neon slide: keep firing error and recoil.
    bool primaryHeld = false; // Keep the press across a tick with no shot request.
    bool primaryPressed = false; // A physical edge can arrive without an idle simulation tick.
    bool legacyClickCadence = false;
    bool legacyPrimaryRefire = false;
};

struct ShotPellet {
    Vec3 direction{};
    double angleSample = 0; // Bucky's secondary cone is aimed along the lead pellet.
    double radiusSample = 0;
};

struct WeaponShot {
    Vec3 origin{};
    double spreadDegrees = 0;
    double firingDegrees = 0;
    std::array<ShotPellet, 16> pellets{};
    std::size_t pelletCount = 0;
    bool buckyAlternate = false;
    bool knifeBurst = false;
    MeleeAttack melee = MeleeAttack::none;
};

// Shots into the active spray, falling again as it recovers.
[[nodiscard]] double stability_index(const WeaponState& state, const WeaponDefinition& weapon);
[[nodiscard]] WeaponState equip_weapon(const WeaponDefinition& weapon);
// Apply an optional zoom request before mouse look and movement. Levels start at 1.
void update_weapon_zoom(WeaponState& state, const WeaponDefinition& weapon,
                        std::optional<int> level = {});
// Rebuild missing zoom history from a snapshot, or retain matching predicted history.
void restore_weapon_zoom(WeaponState& state, const WeaponDefinition& weapon,
                         int level, double adsAmount, bool resample);
[[nodiscard]] double weapon_zoom_fov_scale(const WeaponState& previous, const WeaponState& current,
                                           const WeaponDefinition& weapon, double alpha);
[[nodiscard]] double weapon_sensitivity(const WeaponState& state, const WeaponDefinition& weapon,
                                        double adsMultiplier = 1, double scopedMultiplier = 1);
// Look scale for this frame. A zoom level the player has just asked for counts from the frame
// the key is read, not from the next sim tick (upstream applies it on the input frame).
[[nodiscard]] double look_sensitivity(const WeaponState& state, const WeaponDefinition& weapon,
                                      std::optional<int> requestedZoom,
                                      double adsMultiplier = 1, double scopedMultiplier = 1);
[[nodiscard]] double weapon_movement_ratio(const WeaponState& state,
                                           const WeaponDefinition& weapon);
// Step after movement, once per sim tick. The caller supplies the post-movement eye pose.
[[nodiscard]] std::optional<WeaponShot> step_weapon(
    WeaponState& state, const WeaponDefinition& weapon, WeaponInput input,
    const PlayerState& player, Vec3 eye, ShotRandom& random);
void refill_weapon_on_kill(WeaponState& state, const WeaponDefinition& weapon,
                           const WeaponShot& shot);

[[nodiscard]] double weapon_damage(const WeaponDefinition& weapon, HitZone zone, double meters);

}
