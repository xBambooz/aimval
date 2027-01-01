#pragma once

#include "av/sim/movement.hpp"
#include "av/sim/neon_fuel.hpp"

#include <array>
#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace av::sim {

class ProjectileWorld;

// port: app/site/next/js/CnrSARj_.js:26 (CA, oP, YQ) @91eb5be
struct CloudburstRules {
    int commitTicks, castBlockTicks, fuseTicks, expandTicks, lifeTicks, telegraphTicks;
    int maxCharges;
    double speed, gravityScale, arcDeg, shiftUp, shiftForward, normalOffset;
    double bendGain, bendCapDegPerSec, radius;
    std::vector<std::array<double, 2>> expandCurve, contractCurve;
};

struct CloudburstZone {
    Vec3 position{};
    std::int64_t bornTick = -1;
};

struct CloudburstState {
    int phase = 0;
    int charges = 2;
    std::int64_t since = 0, blockUntil = 0;
    bool bending = false;
    Vec3 position{}, velocity{};
    std::array<CloudburstZone, 3> zones{};
    std::int64_t castAt = -1, outroAt = -1; // for the hands: the press, and when they let go
};

[[nodiscard]] double cloudburst_scale(const CloudburstRules&, std::int64_t age);
[[nodiscard]] double cloudburst_curve_scale(const CloudburstRules&, double expand_progress,
                                            double contract_progress);
void step_cloudburst(CloudburstState&, const CloudburstRules&, bool unlimited,
                     std::int64_t tick, bool pressed, bool held, Vec3 eye,
                     ViewAngles view, double gravity, const ProjectileWorld& world);

// M8 shared ability contract. One deterministic state per simulated player, driven by
// edge/held actions and ticked beside movement and weapon state. Values live in
// data/rulesets/upstream.json under "abilities"; no gameplay number is compiled in.
//
// port: app/site/local/jett-kit.mjs, jett-glide.mjs, jett-movement-tuning.mjs,
//       app/site/local/neon-kit.mjs, app/site/local/chamber-kit.mjs @f74986c
// port: app/site/next/js/CnrSARj_.js (Tailwind EP/IP/PP, Blade Storm YD, Chamber
//       chamber-kit-v1, step order) @f74986c

enum class AgentId : std::uint8_t { none, jett, neon, chamber, reyna, iso, raze, hush };

[[nodiscard]] AgentId agent_from_string(std::string_view id);
[[nodiscard]] std::string_view agent_name(AgentId id);

enum class AbilitySlot : std::uint8_t {
    c = 0, // ability1, Jett Cloudburst
    q = 1, // ability2, Jett Updraft / Chamber Headhunter
    e = 2, // ability3, Jett Tailwind / Neon High Gear
    x = 3, // ultimate, Jett Blade Storm / Chamber Tour de Force
};

// A normalized action set. Presses are edges valid for one simulation tick; held flags
// describe the current physical button state. The sim never reads platform input.
struct AbilityInput {
    bool cPressed = false;
    bool qPressed = false;
    bool ePressed = false;
    bool xPressed = false;
    bool alternatePressed = false;
    bool alternateHeld = false;
    bool glideHeld = false; // Jump held, Jett glide.
    bool weaponKeyPressed = false; // 1, 2 or 3, ends an ability weapon.
    bool fireHeld = false;
};

// port: app/site/next/js/CnrSARj_.js (SA, UA, CA) @f74986c
// Every value comes from data/rulesets/upstream.json; no gameplay number is compiled in.
struct TailwindRules {
    int primingTicks;
    int primedTicks;
    int bonusTicks;
    int dashStateTicks;
    int forceTicks;
    double brakingStart;
    double stopSeconds;
    double baseSpeed;
    double accel;
    double stopAccel;
    double stopLateralDecel;
    double minAngleToStopDeg;
    int maxCharges;
    int killsToRecharge;
    double gain;
    std::vector<std::array<double, 2>> speedCurve;
    bool enabled;
};

// port: app/site/local/jett-kit.mjs (stepJettMovement, updraft-bp-v1) @f74986c
struct UpdraftRules {
    double recoverySeconds;
    double startSeconds;
    double endSeconds;
    double groundSpeed;
    double airSpeed;
    double heightMeters;
    double maxImpulse;
    double horizontalForce;
    int maxCharges;
    bool enabled;
    // Curve_Wushu_Q_CycloneBoost_VelocityZ control points.
    double curveMidTime;
    double curveMidValue;
    double curveStartTangent;
    double curveEndTangent;
};

// port: app/site/local/jett-glide.mjs (glide-bp-v1) @f74986c
struct GlideRules {
    double gravityScale;
    double maxSpeedRatio;
    double baseSpeed;
    double maxDownwardSpeed;
    double maxAcceleration;
    double response;
    double minimumFloorDistance;
    double wallDisableSeconds;
    double floorRayMeters;
    double floorRayOffset;
    double floorRayMinNormal;
    bool enabled;
};

struct JettRules {
    CloudburstRules cloudburst;
    TailwindRules tailwind;
    UpdraftRules updraft;
    GlideRules glide;
    std::string bladestormWeapon;
    int bladestormKnives;
    bool bladestorm;
    bool unlimited; // Upstream forces unlimited for the trainer.
};

// Ability_Wushu_X_Dagger_Production checks for depletion after the commit state.
[[nodiscard]] inline bool bladestorm_depleted(int knives, bool burst, std::int64_t throwAgeTicks)
{
    return knives <= 0 && throwAgeTicks * tick_seconds >= (burst ? .45 : .167);
}

// port: app/site/local/neon-kit.mjs (neonTuning, stepNeon) @f74986c
struct NeonRules {
    double sprintSpeed;
    double unarmedRunSpeed;
    double equipSeconds;
    double unequipSeconds;
    double slideSpeed;
    double slideSeconds;
    double slideMinSpeed;
    double slideBufferSeconds;
    bool sprint;
    bool slide;
    bool unlimited;
};

// port: app/site/local/chamber-kit.mjs @f74986c
struct ChamberRules {
    std::string headhunterWeapon;
    std::string tourdeforceWeapon;
    bool headhunter;
    bool tourdeforce;
    bool unlimited;
};

// port: app/site/local/reyna-kit.mjs (reynaTuning) @1a902e97
// Devour and Dismiss values traced from Characters/Vampire/S0.
struct ReynaRules {
    double orbSeconds;
    double orbSearchMeters;
    double orbHeightMeters;
    int devourCharges;
    double devourHeal;
    double devourSeconds;
    double losGraceSeconds;
    double overhealMax;
    double overhealSustainSeconds;
    double overhealDecayPerSecond;
    double dismissSeconds;
    double dismissRecoverySeconds;
    double dismissReleaseAfterSeconds;
    double fastEquipRatio;
    double gunBackSeconds;
    bool devour;
    bool dismiss;
};

// port: app/site/local/reyna-kit.mjs (reOrbs, devour and dismiss timers) @1a902e97
struct ReynaOrb {
    std::uint32_t id = 0;
    Vec3 position{};
    std::int64_t until = 0;
};

struct ReynaState {
    std::vector<ReynaOrb> orbs;
    int charges = 2;
    std::int64_t devourAt = -1;
    std::int64_t healUntil = 0;
    Vec3 healPoint{};
    std::int64_t healLostAt = -1;
    std::int64_t dismissAt = -1;
    std::int64_t dismissUntil = 0;
    std::int64_t recoveryUntil = 0;
    std::int64_t equipFastAt = -1;
    bool equipPending = false;
    double overheal = 0;
    std::int64_t overhealUntil = 0;
};

// port: app/site/local/iso-kit.mjs (isoTuning) @c47634e6
// Double Tap values traced from Characters/Sequoia/S0/Ability_E.
struct IsoRules {
    double focusSeconds;
    double castSeconds;
    double orbSeconds;
    double orbHitRadius;
    double orbSize;
    double orbMinMeters;
    double orbMaxMeters;
    double victimHeight;
    double angleRange;
    int extraAngles;
    double angleInterval;
    double centerProbability;
    int charges;
    int killsToRecharge;
};

// port: app/site/local/iso-kit.mjs (isoFields) @c47634e6
struct IsoOrb {
    std::uint32_t id = 0;
    Vec3 position{};
    std::int64_t until = 0;
    Vec3 victim{}; // feet
    double victimHalfHeight = .98;
};

struct IsoState {
    int charges = 1;
    int kills = 0;
    std::int64_t focusAt = -1;
    std::int64_t focusUntil = -1;
    bool shield = false;
    std::int64_t shieldAt = -1;
    std::int64_t breakAt = -1;
    std::vector<IsoOrb> orbs;
    int orbN = 0;
    std::int64_t castUntil = -1;

    void clear_active() { *this = IsoState{.charges = charges, .kills = kills, .orbN = orbN}; }
};

// port: app/site/local/raze-kit.mjs (razeKitTuning) and raze-intercept/tuning.mjs, via openVaim
// Blast Pack (Q) and Showstopper (X) values.
struct RazeRocketSpeedKey {
    double time = 0;
    double value = 0;  // m/s
    bool cubic = false;
    double arrive = 0; // m/s^2
    double leave = 0;  // m/s^2
};

struct RazeRules {
    int charges;
    double throwSpeed;
    double throwGravity;
    double throwArcDeg;
    double throwOffset;
    double throwInherit;
    double radius;
    double unequipDelay;
    double throttle;
    double armSeconds;
    double satchelLife;
    double blastRadius;
    double damageInner;
    double damageBase;
    double damageMin;
    double forceSeconds;
    double strength;
    double horizontal;
    double knockUp;
    double knockUpFadeHeight;
    double equipSeconds;
    double quickEquipSeconds;
    double ultSeconds;
    double fireSeconds;
    double afterFireSeconds;
    double timeoutSeconds;
    double ultStrength;
    double ultKnockUp;
    double ultForceSeconds;
    double rocketLife;
    double rocketInner;
    double rocketRadius;
    double rocketMax;
    double rocketMin;
    double runSpeed;
    double capsuleHalf;
    double capsuleRadius;
    std::vector<RazeRocketSpeedKey> rocketSpeed;
};

// port: app/site/local/raze-kit.mjs (razeFields), via openVaim
struct RazeSatchel {
    std::uint32_t id = 0;
    std::int64_t born = 0;
    Vec3 position{};
    Vec3 velocity{};
    Vec3 normal{0, 1, 0};
    bool stuck = false;
    std::int64_t stuckAt = 0;
    bool armed = false;
};

struct RazeRocket {
    std::uint32_t id = 0;
    std::int64_t born = 0;
    double age = 0;
    Vec3 position{};
    Vec3 direction{};
};

// A self knockback whose movement curves run for forceSeconds (Q) or ultForceSeconds (X).
struct RazeLaunch {
    bool ult = false;
    std::int64_t at = 0;
};

struct RazeState {
    int charges = 2;
    bool limited = false; // Spends Blast Pack charges and the one Showstopper.
    std::optional<RazeSatchel> satchel;
    std::optional<RazeRocket> rocket;
    std::int64_t throwAt = -1;
    std::int64_t boomAt = -1;
    std::vector<RazeLaunch> launches;
    std::int64_t ultUntil = -1;
    std::int64_t equipAt = -1;
    bool quick = false;
    std::int64_t fireAt = -1;
    std::int64_t awayAt = -1;
    bool fireHeld = false;
    std::uint32_t nextId = 0;
    bool reequip = false;
    std::int64_t pressAt = -1;
    std::int64_t ultAt = -1;
    bool ultUsed = false;
    std::optional<Vec3> rocketBoom;
    std::int64_t rocketBoomTick = -1;
    std::optional<Vec3> satchelBoom;
    std::int64_t satchelBoomTick = -1;
    bool satchelBoomArmed = false;
};

// hush-kit-v1: Flow (C), Flashbulb (Q), Displacement (E), Suspension (X). upstream.json
// "abilities.hush" says which values are published and which are estimates.
// Linear between the keys, flat outside them.
[[nodiscard]] double sample_curve(const std::vector<std::array<double, 2>>& curve, double at);

struct HushRules {
    using Curve = std::vector<std::array<double, 2>>;
    bool available = false; // false when the ruleset has no "hush" block: Hush is not offered then
    int killsToRecharge = 2;

    double flowWindupSeconds = 0, flowHandsSeconds = 0, flowJumpCheckSeconds = 0, flowTraceDistance = 0;
    double flowDriveSeconds = 0, flowSpeed = 0, flowAccel = 0, flowLiftSpeed = 0, flowMaxClimbSpeed = 0;
    double flowMaxUpSpeed = 0, flowSideDamping = 0, flowBlockedSpeedScale = 0;
    Curve flowSpeedCurve, flowLiftCurve, flowGravityCurve; // over the seconds of the dash

    double diceEquipSeconds = 0, diceThrowUnequipSeconds = 0, diceRedirectUnequipSeconds = 0;
    double diceThrowSpeed = 0, diceThrowArcDeg = 0, diceGravity = 0, diceBounciness = 0, diceFriction = 0;
    double diceStopSpeed = 0, diceFuseSeconds = 0, diceHoverSeconds = 0, diceRadius = 0;
    double diceSentSpeed = 0, diceAimScale = 0;
    // [0] Flashbulb, [1] Displacement. "Held" is a die prepared with the right button.
    std::array<double, 2> diceSentSeconds{}, diceHeldSentSeconds{}, diceSetback{}, diceAimRange{};
    std::array<std::array<double, 2>, 2> diceHeldAimRange{};

    double flashWindupSeconds = 0, flashBlindSeconds = 0, flashMinShare = 0;
    Curve flashDistanceCurve, flashPitchCurve, flashYawCurve; // meters, degrees off, degrees off

    double pullWindupSeconds = 0, pullRadius = 0, pullSeconds = 0, pullSpeed = 0, pullCenterDistance = 0;
    double pullSideMove = 0;
    Curve pullBackMove; // by her run speed: how much of walking away from the middle counts
    double pullSlamDistance = 0, pullBumpGap = 0, pullTagSeconds = 0, pullTagMoveScale = 0;
    double concussSeconds = 0;
    Curve concussMoveCurve, concussRateCurve; // over the share of concussSeconds

    double ultEquipSeconds = 0, ultReequipSeconds = 0, ultSeconds = 0, ultTravelSeconds = 0;
    double ultCommitSeconds = 0, ultSpeed = 0, ultSpeedRecovery = 0, ultGravity = 0;
    double ultTurnRate = 0, ultTurnDegPerSec = 0, ultOrbRadius = 0, ultHitRadius = 0, ultRadius = 0;
    double ultWallDistance = 0, ultWallProbeRadius = 0, ultWallNormalShare = 0, ultWallSpeedScale = 0;
    Curve ultSpeedByAngle; // near a wall: degrees off the crosshair, share of ultSpeed
    double ultLiftSeconds = 0, ultLiftHeight = 0, ultLiftMaxStep = 0;
    Curve ultLiftCurve; // seconds, share of the way up
    double ultUnequipSeconds = 0, ultTimeoutUnequipSeconds = 0;
};

struct AbilityRules {
    bool enabled = true;
    JettRules jett;
    NeonRules neon;
    ChamberRules chamber;
    ReynaRules reyna;
    IsoRules iso;
    RazeRules raze;
    HushRules hush;

    // Reads the "abilities" object. A missing object is a data error, not a silent
    // disable, because every ability rule value has to come from this file.
    [[nodiscard]] static AbilityRules load(const nlohmann::json& ruleset);
};

// port: app/site/local/jett-kit.mjs (jettFields), neon-kit.mjs (neonFields),
// chamber-kit.mjs (chamberFields) @f74986c
struct AbilityState {
    AgentId agent = AgentId::none;
    bool enabled = false;
    std::int64_t handsYieldAt = -1; // the gun was fired: older ability clips stop showing

    // Jett.
    CloudburstState cloudburst;
    int tailwindPhase = 0; // 0 ready, 1 priming, 2 primed, 3 dashing.
    std::int64_t tailwindSince = 0;
    int tailwindCharges = 1;
    int tailwindKills = 0;
    double tailwindDirX = 0, tailwindDirZ = 0;
    double tailwindStopAt = -1;
    bool tailwindForce = false;
    std::int64_t dashAt = -1;
    int dashHeading = 0; // dash_heading
    std::int64_t updraftAt = -1;
    std::int64_t updraftUntil = 0;
    int updraftCharges = 1;
    double updraftSpeed = 11.5;
    bool gliding = false;
    bool glideForce = false;
    std::int64_t glideBlockedUntil = 0;
    bool bladestormActive = false;
    int blades = 5;
    bool bladeBurst = false;

    // Neon.
    bool highGear = false;
    std::int64_t highGearAt = 0;
    std::int64_t highGearOff = -1;
    std::int64_t highGearAwayAt = 0;
    std::int64_t slideAt = -1;
    std::int64_t slideBuffer = -1;
    double slideDirX = 0, slideDirZ = 0;
    bool crouchHeld = false;
    bool groundLast = true;
    std::int64_t jumpAt = -1, landAt = -1, crouchAt = -1;

    // Chamber.
    bool chamberActive = false;
    int headhunterAmmo = 8;
    int tourdeforceAmmo = 5;

    // Reyna.
    ReynaState reyna;

    // Iso.
    IsoState iso;

    // Raze.
    RazeState raze;

    // Hush (hush-kit-v1). Dice: [0] Flashbulb (Q), [1] Displacement (E).
    enum class HushDiePhase : std::uint8_t { none, thrown, held, directed, windup };
    struct HushDie {
        HushDiePhase phase = HushDiePhase::none;
        std::int64_t since = 0;
        Vec3 position{}, velocity{};
        double sentSeconds = 0; // how long it still flies once sent
        // Thrown: where the second press would send it, and how far along a wall stops it (-1: nothing does).
        Vec3 guide{};
        double guideWall = -1;
        std::uint8_t bounces = 0; // walls it has bounced off, for the sound
    };
    struct HushOrb {
        Vec3 position{}, velocity{};
        std::int64_t born = 0;
    };
    struct HushBurst {
        Vec3 position{};
        std::int64_t tick = -1;
    };
    enum class HushFlowPhase : std::uint8_t { none, windup, dash };
    int huFlowCharges = 1;
    std::array<int, 2> huDiceCharges{1, 1};
    int huUltCharges = 1;
    int huKills = 0;
    HushFlowPhase huFlow = HushFlowPhase::none;
    std::int64_t huFlowSince = -1;
    Vec3 huFlowAnchor{};            // the point in the world she aims the dash at
    Vec3 huFlowFrom{}, huFlowWay{}; // where her body started the dash, and its fixed direction
    std::int64_t huFlowHandsUntil = -1;
    bool huFlowJumpChecked = false;
    std::array<HushDie, 2> huDice{};
    int huEquip = 0; // 0 none, 1 Flashbulb, 2 Displacement, 3 Suspension
    std::int64_t huEquipAt = -1;
    std::int64_t huUltUntil = -1; // Suspension in the hands or put away, not fired yet
    std::optional<HushOrb> huOrb;
    std::int64_t huHandsFreeTick = -1;
    bool huWaitRelease = false; // the click that cast must not also fire the gun
    bool huFireLast = false;
    int huQueued = 0; // pressed while still equipping: 1 fire, 2 alternate, played once she is ready
    std::int64_t huPullUntil = -1; // Hush is caught by her own Displacement
    Vec3 huPullTo{};
    bool huPullDone = false; // she reached the middle or a wall, but others can still hit her
    std::int64_t huPullTagUntil = -1;
    std::int64_t huConcussUntil = -1;
    std::array<HushBurst, 3> huBursts{}; // last flash, pull and lift, for the effects
    std::int64_t huLiftHitAt = -1;        // the last Suspension that caught an enemy
    std::int64_t huBlindUntil = -1;       // Drill: her own Flashbulb blinded the player
    std::int64_t huFlowDashAt = -1;
    // What her hands did last, for their clips. Equipping is huEquip and huEquipAt.
    enum class HushAct : std::uint8_t { none, flow, dash, toss, hold, redirect, fire, pop };
    HushAct huAct = HushAct::none;
    int huActHeading = 0; // redirect: redirect_heading
    bool huReequip = false; // Suspension was taken out again
    std::int64_t huUltAwayAt = -1; // Suspension ran out in the hands
    int huActDie = 0; // toss, hold, redirect: 0 Flashbulb, 1 Displacement
    std::int64_t huActAt = -1;
    NeonFuel neonFuel;
};

enum class AbilityEventType : std::uint8_t {
    accepted,
    rejected,
    start,
    end,
    shot,
    kill,
    refill,
    swap,
    charge,
};

struct AbilityEvent {
    AbilityEventType type = AbilityEventType::accepted;
    AbilitySlot slot = AbilitySlot::q;
    int amount = 0;
    std::string_view reason; // Stable token, "" when not needed.
};

// The first person hand clips of the kits. Sent over the wire, so new ones go before count.
enum class HandClip : std::uint8_t {
    none,
    jettCCast, jettCOutro, jettQ, jettEN, jettEE, jettES, jettEW,
    neonE,
    reynaQ, reynaEActivate, reynaEEnd,
    isoE,
    razeQ, razeXEquip, razeXQuick, razeXFire, razeXTimeout,
    hushC,
    hushQEquip, hushQThrow, hushQHold, hushQRedirect, // forward, then N, NW, W, SW, S, SE, E, NE
    hushEEquip = hushQRedirect + 9, hushEThrow, hushEHold, hushERedirect,
    hushXEquip = hushERedirect + 9, hushXReequip, hushXFire, hushXPop, hushXTimeout,
    count
};

struct HandPose {
    HandClip clip = HandClip::none;
    std::int64_t ticks = 0; // how long it has been playing
};

// "<agent>.<slot>.<phase>", the key of the clip in the agent's ability pack.
[[nodiscard]] std::string_view hand_clip_name(HandClip clip);
[[nodiscard]] HandPose ability_hands(const AbilityState& state, const AbilityRules& rules, std::int64_t tick);
// 0 N, 1 E, 2 S, 3 W for the held movement keys.
[[nodiscard]] int dash_heading(double strafe, double forward);
// 0 forward, then 1 N, 2 NW and on counter clockwise to 8 NE, as seen in the view.
[[nodiscard]] int redirect_heading(Vec3 die, Vec3 target, ViewAngles view);

// What Hush's effects need in the world, for both players. Old starts are dropped (-1).
struct HushWorld {
    static constexpr double keepSeconds = 4; // longest an effect outlives its start
    bool active = false;
    std::int64_t flowSince = -1; // only during the windup
    std::int64_t flowDashAt = -1;
    Vec3 flowAnchor{};
    std::array<AbilityState::HushDie, 2> dice{};
    std::optional<AbilityState::HushOrb> orb;
    std::array<AbilityState::HushBurst, 3> bursts{}; // flash, pull, lift
    std::int64_t liftHitAt = -1; // her orb caught someone
    bool pulled = false; // caught by her own Displacement
};

// A mutable view for HUD and traces. Presentation reads it; it never drives gameplay.
struct AbilityView {
    AgentId agent = AgentId::none;
    bool enabled = false;
    int updraftCharges = 0;
    int tailwindCharges = 0;
    int cloudburstCharges = 0;
    bool tailwindPrimed = false;
    bool tailwindDashing = false;
    bool updraftActive = false;
    bool gliding = false;
    bool bladestormActive = false;
    int blades = 0;
    bool highGear = false;
    bool sprinting = false;
    bool sliding = false;
    bool holstered = false;
    bool chamberActive = false;
    std::string_view chamberWeapon;
    int headhunterAmmo = 0;
    int tourdeforceAmmo = 0;
    bool fireBlocked = false;
    HandPose hands;
    std::string_view abilityWeapon;
    // Reyna.
    int reynaCharges = 0;
    std::vector<ReynaOrb> reynaOrbs;
    bool reynaDismissing = false;
    double reynaDismissSeconds = 0;
    double reynaOverheal = 0;
    bool reynaHandsBusy = false;
    double reynaRecoverySeconds = 0;
    // Iso.
    int isoCharges = 0;
    bool isoFocused = false;
    bool isoShield = false;
    bool isoHandsBusy = false;
    double isoFocusSeconds = 0;
    double isoCastSeconds = 0;
    // Raze.
    int razeCharges = 0;
    bool razeLauncher = false;
    double razeUltSeconds = 0;
    bool razeHandsBusy = false;
    bool razeSatchelActive = false;
    bool razeSatchelArmed = false;
    bool razeUltUsed = false;
    bool razeSatchelStuck = false;
    std::uint32_t razeSatchelId = 0;
    Vec3 razeSatchelPosition{};
    Vec3 razeSatchelNormal{0, 1, 0};
    std::int64_t razeSatchelBoomTick = -1;
    bool razeSatchelBoomArmed = false;
    bool razeRocketActive = false;
    std::uint32_t razeRocketId = 0;
    Vec3 razeRocketPosition{};
    Vec3 razeRocketDirection{};
    std::int64_t razeRocketBoomTick = -1;
    Vec3 razeRocketBoomPosition{};
    std::optional<RazeLaunch> razeLatestLaunch;
    std::int64_t razeEquipAt = -1;
    bool razeQuickEquip = false;
    std::int64_t razeRocketFireTick = -1;
    // Hush.
    bool hushHandsBusy = false;
    int hushEquipping = 0;
    int hushFlowCharges = 0;
    bool hushFlowActive = false;
    double hushFlowRing = -1.0; // 0..1 until the dash starts
    std::array<int, 2> hushDiceCharges{};
    std::array<bool, 2> hushDiceOut{}; // thrown or held, a press sends it to the crosshair
    int hushUltCharges = 0;
    bool hushUltOut = false;
    double hushUltSeconds = 0.0;
    HushWorld hushWorld;
    // Caught by Hush's abilities (any agent).
    bool hushPulled = false, hushConcussed = false, hushLifted = false, hushBlinded = false;
    bool neonFiniteFuel = false;
    std::uint32_t neonFuelUnits = NeonFuel::full;
};

// One blast this tick. The round applies the damage to its bots (Raze Blast Pack, Showstopper).
struct AbilityBlast {
    Vec3 position{};
    double radius = 0;
    double inner = 0;
    double maxDamage = 0;
    double minDamage = 0;
};

enum class AbilityWeaponRequest : std::uint8_t { none, bladeStorm, chamberHeadhunter, chamberTourdeForce };

// Output of the pre-movement ability tick.
struct AbilityStep {
    bool forceSlide = false;
    bool blockFire = false;
    bool blockAim = false; // The ability owns the weapon's secondary input.
    bool blockJump = false;
    bool forceCrouch = false;
    double gravityScale = 1;
    double runSpeedMultiplier = 1;
    double runSpeedOverride = -1;
    GlideForce glide;
    AbilityWeaponRequest weapon = AbilityWeaponRequest::none;
    // Reyna devour healing for this tick, and the cap the round should use.
    double healthGain = 0;
    double healthCap = 0;
    // Raze knockback curves for this tick's movement step.
    double accelMultiplier = 1;
    double frictionMultiplier = 1;
    double brakingMultiplier = 1;
    std::optional<double> aboveMaxDecay;
    std::vector<AbilityBlast> blasts;
    std::vector<AbilityEvent> events;
    // High Gear uses its unarmed speed in air, independent of ground sprint speed.
    std::optional<double> airborneRunSpeedOverride;
};

// Tanked before movement. `player` may be mutated (velocity, grounded); the caller then
// runs movement with the returned modifiers. `previousGrounded` is the contact state
// from the prior tick, which matches upstream's pre-movement reads.
[[nodiscard]] AbilityStep ability_before_movement(
    AbilityState& state, const AbilityRules& rules, std::int64_t tick,
    const AbilityInput& input, const MovementInput& movement, PlayerState& player,
    bool previousGrounded, bool hitWall, Vec3 wallNormal, double floorDistance,
    double weaponRunSpeed, Vec3 eye = {}, const ProjectileWorld* sight = nullptr);

// Runs after movement and collision. Detects dash wall stops and glide blocks, and
// advances phase timers that upstream applies after the movement step.
void ability_after_movement(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
                            const AbilityInput& input, const PlayerState& player,
                            bool hitWall, Vec3 wallNormal, std::vector<AbilityEvent>& events);

// Applies kill-triggered recharge. `kills` is this tick's confirmed kill count.
struct AbilityKill {
    std::uint32_t id = 0;
    Vec3 position{};
    double capsuleHalfHeight = .98;
};

// `eye` and `world` place the Double Tap orb a kill creates during Focus. Without a
// world the orb sits at the tuning distance on the first fan direction.
void ability_on_kill(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
                     int kills, std::vector<AbilityEvent>& events,
                     std::span<const AbilityKill> killed = {}, Vec3 eye = {},
                     const ProjectileWorld* world = nullptr);

// port: app/site/local/iso-kit.mjs (isoAfterTick orb pop) @c47634e6
// Pops the nearest Double Tap orb crossed by a shot, refreshes the shield and the full
// Focus duration, and reports it through `events`. `stopDistance` is the wall distance
// (or the weapon range) the bullet can reach; a hit bot does not stop the bullet.
[[nodiscard]] bool ability_iso_orb_hit(AbilityState& state, const AbilityRules& rules,
                                       std::int64_t tick, Vec3 origin, Vec3 direction,
                                       double stopDistance,
                                       std::vector<AbilityEvent>& events);

[[nodiscard]] AbilityView ability_view(const AbilityState& state, const AbilityRules& rules,
                                       std::int64_t tick);

// port: app/site/local/raze-intercept/tuning.mjs (rocket speed curve), via openVaim
[[nodiscard]] double raze_rocket_speed(const RazeRules& rules, double ageSeconds);

// port: app/site/local/reyna-kit.mjs (reynaProtected) @c47634e6
// Dismiss makes the player immune to every damage instance while it is active.
[[nodiscard]] bool ability_protected(const AbilityState& state, std::int64_t tick);

// Living bot/opponent target as seen by area/projectile kits.
struct AbilityBotTarget {
    std::uint32_t id = 0;
    Vec3 feet{};
    double height = 1.8;
    double radius = 0.42;
};

// Hush (hush-kit-v1). The kit moves its projectiles and reports what went off; callers decide
// who is in range and in sight, because bots/opponents, smokes and flash curves live there.
enum class HushBlastKind : std::uint8_t { flash, pull, lift };
struct HushBlast {
    HushBlastKind kind = HushBlastKind::flash;
    Vec3 position{};
};

[[nodiscard]] bool hush_hands_busy(const AbilityState& state, std::int64_t tick);
[[nodiscard]] inline bool neon_owns_alternate(const AbilityState& state)
{
    return state.enabled && state.agent == AgentId::neon &&
        (state.highGear || state.highGearOff >= 0 || state.slideAt >= 0);
}
[[nodiscard]] double flash_blind_hush(const HushRules& rules, Vec3 eye, double yaw, double pitch, Vec3 source);
// Displacement uses the same wall and body contact rules in training and Duels.
[[nodiscard]] bool hush_slammed(const HushRules& rules, Vec3 center, Vec3 to, double bodyRadius,
                                double bodyHalfHeight, double walkableNormal, const CollisionWorld& world);
[[nodiscard]] bool hush_body_slam(const HushRules& rules, Vec3 center, Vec3 to,
                                  double radius, double halfHeight, Vec3 otherCenter,
                                  double otherRadius, double otherHalfHeight);
void hush_concuss(AbilityState& state, const HushRules& rules, std::int64_t tick, std::vector<AbilityEvent>& events);
void hush_refill(AbilityState& state);
void step_hush(AbilityState& state, const AbilityRules& rules, std::int64_t tick,
               const AbilityInput& input, const MovementInput& move, double runSpeed, bool limited,
               PlayerState& player, Vec3 eye, const ProjectileWorld& world,
               std::span<const AbilityBotTarget> bots, std::vector<HushBlast>& blasts, AbilityStep& step,
               const CollisionWorld& collision, const Capsule& capsule);

// Convenience for a player simulation driven by a button bitfield (Duel bot). Ability
// bits sit above the movement bits so a Duel bot can emit them without a new protocol.
inline constexpr std::uint32_t abilityButtonC = 1u << 8;
inline constexpr std::uint32_t abilityButtonQ = 1u << 9;
inline constexpr std::uint32_t abilityButtonE = 1u << 10;
inline constexpr std::uint32_t abilityButtonX = 1u << 11;
inline constexpr std::uint32_t abilityButtonAlternate = 1u << 12;
inline constexpr std::uint32_t abilityButtonFire = 1u << 13;

[[nodiscard]] AbilityInput ability_input_from_buttons(std::uint32_t buttons,
                                                     std::uint32_t previousButtons);

} // namespace av::sim
