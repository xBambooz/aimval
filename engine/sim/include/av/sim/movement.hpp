#pragma once

#include "av/sim/collision.hpp"
#include "av/sim/player_input.hpp"

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av::sim {

inline constexpr int tick_rate = 128;
inline constexpr double tick_seconds = 1.0 / tick_rate;

enum class MoveButton : std::uint32_t {
    jump = 1u << 0, // A jump edge, valid for this tick only.
    crouch = 1u << 1,
    walk = 1u << 2,
    // Bit 3 is the 0.3.1 wire bit that meant both use and reload (see net/moves.cpp).
    use = 1u << 24, // Held: grab a rope, or let go after the minimum attach time.
};

struct ViewAngles {
    double yaw = 0;
    double pitch = 0;
};

struct MovementInput {
    double forward = 0;
    double strafe = 0;
    ViewAngles view{};
    bool jump = false;
    bool crouch = false;
    bool walk = false;
    bool use = false;
};

struct PlayerState {
    Vec3 position{}; // Feet in Studio meters.
    Vec3 velocity{};
    ViewAngles view{};
    double crouchAmount = 0;
    bool grounded = true;
    std::uint64_t stationaryTicks = 0;
    double jumpStartY = 0;
    double jumpHighY = 0;
    double landSlowElapsed = 0;
    double landSlowIntensity = 0;
    std::int8_t hitTagType = -1; // -1 none, 0 heavy, 1 light/far-shotgun, 2 wallpen.
    double hitTagElapsed = 0;
    bool hitTagPostJump = false; // ForceModule_TagBase::IsInPostTagJump (MOVE_Falling while tagged).
    bool inKillVolume = false;
    // Rope traversal, ported from openVaim CnrSARj_.js: ropeT is metres along the cable,
    // ropeOx/Oy/Oz is the player's lateral offset that decays back onto it.
    int ropeIndex = -1;
    double ropeT = 0;
    double ropeSpeed = 0;
    double ropeOffsetX = 0, ropeOffsetY = 0, ropeOffsetZ = 0, ropePull = 0;
    // Ticks since the last detach. Spawn starts past every gate so a fresh player can grab.
    int ropeTicks = 1 << 24;
    // Set by the last movement step for ability wall handling.
    bool hitWall = false;
    Vec3 wallNormal{};
    Vec3 wedgedAt{};
    int wedgedTicks = 0;
};

// What the HUD needs to draw the rope prompt. label points into the collision world.
struct RopeHint {
    bool available = false;
    bool attached = false;
    bool canDetach = false;
    std::string_view label;
};

// VALORANT ForceModule_Tag_{Heavy,lIGHT,WallPen} curves (duration, start, startTangent, endTangent).
inline constexpr std::array<std::array<double, 4>, 3> hitTagCurves{{
    {0.75, 0.275, 0.0, 1.439593},
    {0.5, 0.7, 0.05695083, 0.772504},
    {0.35, 0.75, 0.0, 0.63453996},
}};
// ForceModule_TagBase::AboveMaxSpeedBraking (2.0 inherited by Light/ShotgunLongRange; 1.0 in Heavy/WallPen).
inline constexpr std::array<double, 3> hitTagAboveMaxBraking{{1.0, 2.0, 1.0}};

// ForceModule_TagBase::PostTagJumpDragFactor (0.85 inherited by Heavy/Light; 0.15 in WallPen).
inline constexpr std::array<double, 3> hitTagPostJumpDrag{{0.85, 0.85, 0.15}};

[[nodiscard]] std::int8_t bullet_hit_tag_type(std::string_view weaponId, bool wallbang,
                                              double distanceMeters, std::size_t pelletIndex = 0,
                                              bool buckyAlternate = false) noexcept;
[[nodiscard]] double eval_tag_scale(std::int8_t tagType, double tagTime,
                                    std::span<const std::array<double, 4>> curves = hitTagCurves);
[[nodiscard]] double tag_scale(const PlayerState& player);
[[nodiscard]] double tag_above_max_braking(const PlayerState& player);
[[nodiscard]] double tag_post_jump_drag(const PlayerState& player);
void apply_hit_tag(PlayerState& player, int type);

struct MovementPose {
    Vec3 feet{};
    Vec3 eye{};
    ViewAngles view{};
    double crouch = 0;
};

// port: app/site/local/jett-glide.mjs (glide-bp-v1) @f74986c
// Glide force values, filled from data/rulesets/upstream.json by the ability tick.
struct GlideForce {
    bool gliding = false;
    bool active = false;
    double baseSpeed = 0;
    double maxSpeedRatio = 0;
    double maxDownwardSpeed = 0;
    double maxAcceleration = 0;
    double response = 0;
};

struct MovementBlocker {
    Vec3 position;
    double scale;
    // Zero keeps the drill bot shape (radius 0.2 * scale added to the capsule, 1.96 * scale
    // tall). Players set both so two capsules stop at the sum of their radii.
    double radius = 0;
    double height = 0;
};

struct MovementModifiers {
    double weaponRunSpeed;
    double zoomMoveRatio = 1;
    // Abilities may scale gravity (Jett glide) or hand movement a fixed velocity
    // (Neon slide). Both stay deterministic and are ignored by ordinary ticks.
    double gravityScale = 1;
    bool forceVelocity = false;
    GlideForce glide;
    // Raze Blast Pack and Showstopper knockback curves (openVaim port).
    double accelMultiplier = 1;
    double frictionMultiplier = 1;
    double brakingMultiplier = 1;
    std::optional<double> aboveMaxDecayOverride;
    const Capsule* shape = nullptr;
    std::optional<double> airAccel, airSpeedLimit, jumpVelocity;
    std::span<const MovementBlocker> blockers;
    // An ability-specific airborne equivalent of weaponRunSpeed. Normal movement
    // leaves this unset; High Gear removes excess sprint momentum in air.
    std::optional<double> airborneRunSpeedOverride;
};

class MovementRules {
public:
    // An override recursively replaces only the keys it supplies.
    [[nodiscard]] static MovementRules load(const std::filesystem::path& upstream,
                                            const std::filesystem::path& overrides = {});
    // "upstream" loads upstream.json. "valorant" applies valorant.json over it.
    // Any other name is rejected so a damaged setting cannot change movement silently.
    [[nodiscard]] static MovementRules load_ruleset(const std::filesystem::path& rulesets,
                                                    std::string_view name);
    [[nodiscard]] static MovementRules from_json(const nlohmann::json& doc);

    [[nodiscard]] MovementRules openvaim_rules2() const;
    [[nodiscard]] double weapon_run_speed(std::string_view id) const;
    // Readable rule value so settings and tests can confirm the selected ruleset.
    [[nodiscard]] bool min_friction_while_moving() const { return minFrictionWhileMoving_; }
    // The merged document the rules were parsed from, for callers that need the
    // same stance and jump values (drill bot tuning uses the selected ruleset).
    [[nodiscard]] const nlohmann::json& document() const { return *document_; }
    [[nodiscard]] const Capsule& capsule() const { return capsule_; }
    [[nodiscard]] ViewAngles mouse_look(ViewAngles view, double dx, double dy,
                                        double sensitivity) const;
    void step(PlayerState& player, const MovementInput& input, const CollisionWorld& world,
              MovementModifiers modifiers) const;
    [[nodiscard]] MovementInput movement_input(const PlayerInput& input) const;
    [[nodiscard]] double air_accel() const { return base_.accel * air_.accel; }
    [[nodiscard]] double air_limit() const { return airSpeedLimit_; }
    [[nodiscard]] double friction() const { return base_.friction; }
    [[nodiscard]] double jump_height() const { return gravity_ > 0 ? launch_ * launch_ / (2 * gravity_) : 0; }
    [[nodiscard]] double gravity() const { return gravity_; }
    void step(PlayerState& player, const PlayerInput& input, const CollisionWorld& world,
              MovementModifiers modifiers) const;
    [[nodiscard]] MovementPose interpolate(const PlayerState& previous, const PlayerState& current,
                                            double alpha) const;
    // Nearest rope the player could grab, or the rope already held, for the HUD prompt.
    [[nodiscard]] RopeHint rope_hint(const PlayerState&, const CollisionWorld&,
                                     const MovementInput&) const;

private:
    struct Mode {
        double accel;
        double friction;
        double frictionMin;
        double braking;
        double maxSpeed;
    };
    struct Key {
        double time;
        double value;
        bool cubic;
        double arrive;
        double leave;
    };

    MovementRules() = default;
    struct RopeTarget {
        int index = -1;
        double along = 0;
    };
    [[nodiscard]] RopeTarget nearest_rope(const PlayerState&, std::span<const MapRope>,
                                          const MovementInput&) const;
    [[nodiscard]] bool rope_step(PlayerState&, const MovementInput&, const CollisionWorld&) const;
    static double curve(std::span<const Key> keys, double time);
    double speed_cap(const Mode& mode, double multiplier, const MovementModifiers& modifiers) const;
    void ground_velocity(PlayerState& player, Vec3 wish, bool moving, const Mode& mode,
                         double multiplier, bool crouch, const MovementModifiers& modifiers) const;
    void air_velocity(PlayerState& player, Vec3 wish, bool moving, bool diagonal,
                      double multiplier, const MovementModifiers& modifiers) const;

    Mode base_, walk_, run_, air_, crouch_;
    Capsule capsule_;
    std::shared_ptr<const nlohmann::json> document_;
    std::map<std::string, double, std::less<>> weaponSpeeds_;
    std::vector<Key> landIntensity_, landCurve_;
    // When false, the friction floor is skipped while movement input is held, so
    // it never opposes active acceleration. The default keeps the upstream curve.
    bool minFrictionWhileMoving_ = true;
    double aboveMaxDecay_;
    double landSlowAboveMaxDecay_ = 13;
    double launch_, gravity_, crouchHop_, airSpeedLimit_;
    double diagonalAngleCos_, counterSteerCos_, counterSteerMult_;
    double boostThreshold_, boostMultiplier_, airControl_, diagonalAxisMin_;
    double minFallForSlow_, landSlowDuration_;
    double crouchTransition_;
    double eyeStand_, eyeCrouch_;
    bool tagCapOnly_ = false;
    double degreesPerCount_, pitchLimit_;
};

// Consumes fixed ticks and drops whole overdue ticks after the per-frame limit.
class TickAccumulator {
public:
    [[nodiscard]] int advance(double seconds);
    [[nodiscard]] bool borrow();
    [[nodiscard]] double alpha() const { return remainder_ / tick_seconds; }
    void reset() { remainder_ = 0; }

private:
    double remainder_ = 0;
};

}
