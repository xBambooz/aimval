#pragma once

#include "rig.hpp"

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace av::vm {

// Per weapon first person tuning from upstream's controller table (graph-runtime.mjs `gn`):
// primary and secondary aim spring, arms fire montage blend and kick back distance.
struct GunMotionTuning {
    float primary_stiffness{600.0f};
    float primary_damping{0.75f};
    float secondary_stiffness{220.0f};
    float secondary_damping{0.68f};
    float fire_blend_in{0.0f};
    float fire_blend_out{0.25f};
    float kick_distance{1.0f};
    // adsPop (pitch, yaw) and the zoomed fire adsKickBackDistance in centimeters.
    float ads_pop_pitch{0.8f};
    float ads_pop_yaw{0.8f};
    float ads_kick_cm{0.0f};
};

// Accepts a sim weapon id, a skin id or a graph stem ("viewmodel" is the Vandal).
[[nodiscard]] GunMotionTuning gun_motion_tuning(std::string_view weapon, bool legacy = false);

// Upstream AdsSession movementAlpha: speed over the current state's top speed. Crouch and walk
// run at 0.35 and 0.6 of the run speed (data/rulesets/upstream.json), scaled while zoomed.
[[nodiscard]] float movement_alpha(float speed_mps, float run_speed_mps, bool crouch, bool walk,
                                   float zoom_move_ratio);

// Damped aim-lag spring matching VALORANT/open-aim (targetScale 0.75, 1/60s RK4 sub-steps).
class AimLagSpring {
public:
    explicit AimLagSpring(float stiffness = 600.0f, float damping = 0.75f);

    void reset();
    void add_delta(float d_yaw_deg, float d_pitch_deg);
    void step(float dt);

    [[nodiscard]] float aim_yaw() const;
    [[nodiscard]] float aim_pitch() const;
    [[nodiscard]] bool active() const { return active_; }

private:
    void rk4(float h);

    float k_{};
    float c_{};
    std::array<float, 2> x_{};
    std::array<float, 2> v_{};
    std::array<float, 2> target_{};
    float acc_{};
    bool active_{};
};

// Upstream drives the two aim blend spaces from separate springs fed by the same look delta.
// Deltas are upstream's last minus current angle on its clockwise yaw (a right turn is negative).
class AimSway {
public:
    enum class InputTiming { before_step, after_step };

    // Rebuilds both springs from the weapon's tuning when the weapon changes.
    void configure(std::string_view weapon);
    void reset();
    void add_delta(float d_yaw_deg, float d_pitch_deg);
    void step(double dt, InputTiming timing = InputTiming::before_step);

    [[nodiscard]] const AimLagSpring& primary() const { return sample_[0]; }
    [[nodiscard]] const AimLagSpring& secondary() const { return sample_[1]; }

private:
    std::string weapon_;
    std::array<AimLagSpring, 2> reference_{AimLagSpring{}, AimLagSpring{220.0f, 0.68f}};
    std::array<AimLagSpring, 2> sample_ = reference_;
    std::array<double, 2> frame_delta_{};
    std::array<double, 2> step_delta_{};
    double step_elapsed_{};
};

// VALORANT LandingCameraShakeEffect timing: 0.175s (0.05s in, 0.125s out), roll 0.5 deg.
// Scale curve (0,0), (25,0), (200,1), (400,2) in cm; eye dip reduced to 2 cm per scale.
class LandingCameraShake {
public:
    struct Sample {
        float eye_y_m{};
        float roll_rad{};
    };

    void reset();
    [[nodiscard]] float fall_distance(float previous_y, bool was_grounded, float current_y, bool grounded);
    void trigger(float fall_distance_m);
    void advance(float dt);
    [[nodiscard]] Sample sample() const;
    [[nodiscard]] bool active() const { return active_; }

private:
    float elapsed_{};
    float scale_{};
    std::optional<float> airborne_peak_y_;
    bool active_{};
};

// VALORANT victim camera hit rolls (BasePawn.ShouldAimPunch, damage type OnHitHeadshotCameraMod,
// LandWhileTaggedHitRollEffect; docs/PARITY_SPECS_2026-12-09.md, Victim camera).
enum class HitRollKind : std::uint8_t { none, rifle, pistol, shotgun, machine_gun, land_tagged };

struct HitRollParams {
    float duration;
    float blend_in;
    float blend_out;
    float pitch_deg;
    float yaw_deg;
    float roll_deg;
};

[[nodiscard]] const HitRollParams& hit_roll_params(HitRollKind kind);

// Roll class a bullet hit plays on the victim. Only headshots roll, except that Odin rolls on every hit:
// a headshot plays the rifle roll and any other hit the machine gun roll (BasePawn.ShouldAimPunch).
[[nodiscard]] HitRollKind hit_roll_kind(std::string_view weapon, bool headshot);

// Camera pitch, yaw and roll offsets in radians (pitch positive looks up).
class HitRollShake {
public:
    struct Sample {
        float pitch_rad{};
        float yaw_rad{};
        float roll_rad{};
    };

    // BasePawn MinimumTimeBetweenCameraHitRolls.
    static constexpr float kMinSecondsBetweenHitRolls = 0.75f;

    void reset();
    // Plays the hit roll for a bullet that hit the local player. phase in [0, 1) picks the roll direction
    // (below 0.5 rolls one way, otherwise the other). Returns whether a roll started.
    bool on_hit(std::string_view weapon, bool headshot, float phase);
    // Comp_CharacterFalling: landing while slowed by a hit tag, scaled by the landing curve.
    // One active hit tag plays this roll at most once. Returns whether a roll started.
    bool on_land_tagged(float fall_distance_m, float phase);
    // A fresh damage hit re-arms the one-shot tagged landing roll, even while an older tag is active.
    void on_tag_hit();
    // Clears the one-shot latch once the player is no longer tagged.
    void note_tag(bool active);
    void advance(float dt);
    [[nodiscard]] Sample sample() const;
    [[nodiscard]] bool active() const { return hit_.active || land_.active; }
    // Uniform [0, 1) from the shake's own generator, for the phase arguments.
    [[nodiscard]] float next_phase();

private:
    struct Slot {
        HitRollKind kind{HitRollKind::none};
        float elapsed{};
        float scale{};
        float phase{};
        bool active{};
    };
    static void start(Slot& slot, HitRollKind kind, float scale, float phase);
    static void step(Slot& slot, float dt);
    static void add(const Slot& slot, Sample& out);

    Slot hit_;
    Slot land_;
    float since_hit_roll_{kMinSecondsBetweenHitRolls};
    std::uint32_t rng_{0x9e3779b9u};
    bool land_tagged_consumed_{};
};

// Melee airborne lift and pitch response (melee-landing.mjs).
class MeleeAirborneState {
public:
    void reset();
    void update(float dt, bool grounded, float vertical_velocity_mps);

    [[nodiscard]] float lift() const { return lift_; }
    [[nodiscard]] float pitch() const { return pitch_; }

private:
    float lift_{};
    float pitch_{};
};

struct ProceduralOffset {
    glm::vec3 translation_rig{};
    float pitch_deg{};
    float yaw_deg{};
    float roll_deg{};
    float alpha{};
};

struct RecoilKickResult {
    float kick_alpha{};
    float loco_scale{1.0f};
    float kick_back_cm{};
    float pitch_deg{};
    float yaw_deg{};
    float noise_alpha{};
    glm::vec3 noise_translation_rig{};
    float noise_pitch_deg{};
    float noise_yaw_deg{};
    float noise_roll_deg{};
};

[[nodiscard]] glm::quat ue_rotator_to_rig_quat(float pitch_deg, float yaw_deg, float roll_deg);

[[nodiscard]] ProceduralOffset procedural_lean(float forward_speed_mps, float right_speed_mps,
                                               bool left_handed, bool zoomable);

[[nodiscard]] float procedural_bob_curve(float speed_fraction);

[[nodiscard]] ProceduralOffset procedural_lower(float speed_mps, float run_speed_mps,
                                                bool zoomable, float ads);

[[nodiscard]] ProceduralOffset procedural_idle_breathing(float seconds, float blend);

[[nodiscard]] RecoilKickResult procedural_recoil_kick(float fire_seconds, float recoil_pitch_deg,
                                                      float recoil_yaw_deg, float firing_error_deg,
                                                      std::int64_t fire_tick, bool left_handed,
                                                      float kick_distance = 1.0f);

[[nodiscard]] float fallback_fire_envelope(float elapsed, float burst_span, float last_interval);
struct AdsPlacementInput {
    float ads{};
    float recoil_pitch_deg{};
    float recoil_yaw_deg{};
    float cam_recoil_pitch_deg{};
    float cam_recoil_yaw_deg{};
    float follow_pitch{0.5f};
    float follow_yaw{0.5f};
    float zoom_scale{1.0f};
    float shot_seconds{-1.0f};
    float cycle_seconds{};
};

// Upstream adsRecoveryCurve (graph-runtime.mjs default tuning), sampled by the shot cycle fraction.
[[nodiscard]] float ads_recovery_curve(float fraction);

// Whole-gun ADS placement in view space (eye at the origin, looking down -Z). Port of the
// pose() adsMeshQ/adsKickCm and DXHU7cEs.js __aimPlacement: the gun points where the bullet goes
// (pop rotation) and kicks back along +Z by adsKickBackDistance * adsRecoveryCurve.
[[nodiscard]] glm::mat4 ads_placement(const GunMotionTuning& tuning, const AdsPlacementInput& in);

[[nodiscard]] glm::mat4 fallback_rig_motion(const glm::vec3& movement_pivot, const glm::vec3& punch_pivot,
    const ProceduralOffset& lean, const ProceduralOffset& lower, float hip_weight,
    float fire_envelope, unsigned burst_index);

struct ArmIkRig {
    int wgo{-1};
    struct Arm {
        int shoulder{-1};
        int elbow{-1};
        int hand{-1};
        int target{-1};
    };
    std::array<Arm, 2> arms{};
    bool valid() const;
};

[[nodiscard]] ArmIkRig find_arm_ik_rig(const Rig& rig);

struct WristGrip {
    int weapon_bone;
    std::array<Bone, 2> wrists;
};

[[nodiscard]] WristGrip sample_wrist_grip(const Pose& pose, const Rig& rig,
                                          const ArmIkRig& ik, int weapon_bone);

void apply_wgo_procedural(Pose& pose, const Rig& rig, const ArmIkRig& ik,
                          const ProceduralOffset& lean, const ProceduralOffset& lower,
                          const RecoilKickResult& recoil, float ads, const WristGrip* grip = nullptr);

}
