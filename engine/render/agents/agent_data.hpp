#pragma once

#include "blend_grid.hpp"
#include "head_capsule.hpp"
#include "planted_turn.hpp"

#include "av/assets/pack.hpp"


#include <glm/gtc/quaternion.hpp>

#include <bitset>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <span>

namespace av::agents {

[[nodiscard]] std::filesystem::path find_packs(const std::filesystem::path& root);
[[nodiscard]] std::filesystem::path find_model_pack(const std::filesystem::path& root,
    const std::filesystem::path& rig_folder, std::string_view look);

constexpr unsigned max_bones = 128;

struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv;
    std::array<std::uint8_t, 4> joints;
    glm::vec4 weights;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    std::vector<glm::mat4> inverse_bind;
    assets::Texture albedo, orm, mask;
    // Skin decals use a masked texture and can face either way.
    float alpha_cutoff{};
    bool double_sided{};
    bool weapon_mrs{}, weapon_separate_ao{};
    std::optional<glm::mat4> head_effect;
};

struct BodyLods {
    // Bind-space sphere in the same units and axes as the base mesh.
    glm::vec3 center{};
    float radius{};
    struct Level {
        float screen_size{}, hysteresis{};
        std::vector<Vertex> vertices;
        std::vector<std::uint16_t> indices;
    };
    std::vector<Level> levels;
};

// The barrel tip of a third-person weapon in weapon bone space: the centre of the vertices at the
// end of the longest axis that lies farthest from the grip origin. Empty for a weapon without a
// barrel, such as the melee knife.
[[nodiscard]] std::optional<glm::vec3> weapon_muzzle(std::span<const Mesh> parts);
[[nodiscard]] bool weapon_mesh_has_surface(std::span<const Mesh> parts);

struct Joint {
    glm::vec3 translation{};
    glm::quat rotation{1, 0, 0, 0};
};

struct Pose {
    std::array<Joint, max_bones> joints{};
    float ground{};
};

struct BodyPoseKey {
    std::uint64_t rig{};
    std::uint8_t bones{};
    std::bitset<max_bones> changed;
    Pose pose;
};

struct BodyPoseView {
    std::shared_ptr<const BodyPoseKey> older, newer;
    float fraction{};
};

struct LocomotionWeight {
    unsigned clip{};
    float weight{}, rate{1};
};

class Locomotion {
public:
    enum class Layer { legs, upper };
    [[nodiscard]] static Locomotion load(const nlohmann::json& doc, std::size_t slots);
    // Normalized cycles per second of a mix.
    [[nodiscard]] double cycle_rate(Layer layer, std::span<const LocomotionWeight> weights) const;
    // Legs: replaces the lower-body joints; upper: adds the sway. Faded in by amount.
    void apply(Layer layer, Pose& pose, std::span<const unsigned> animated,
               std::span<const LocomotionWeight> weights, double phase, float amount) const;
    // VALORANT's moving upper body (TP_Core_AnimGraph_v2, Navigation > Movement): the
    // weapon's still UB pose (`still_hold`, else the baked rifle pose) held in component space from Spine1
    // up, the NavAdd sway on MasterWeaponAim
    // only, and both hands pulled onto the gun's hand targets by two-bone IK. Faded in by amount.
    [[nodiscard]] bool has_upper_body() const { return ub_.loaded; }
    [[nodiscard]] const std::optional<TurnSettings>& turn_settings() const { return turn_settings_; }
    [[nodiscard]] double turn_seconds() const { return turns_.front()[1].length; }
    void apply_turn(Pose& pose, std::span<const int> parents, std::span<const unsigned> animated,
                    const PlantedTurn& turn, float yaw, float crouch) const;
    void upper_body(Pose& pose, std::span<const int> parents, std::span<const unsigned> animated,
                    std::span<const LocomotionWeight> sway, double phase, float crouch, float amount,
                    bool hand_ik = true, const Pose* still_hold = nullptr) const;

    // VALORANT's blend timings, exported by the builder.
    // Blendspace input smoothing per axis (UE FFIRFilterTimeBased; type 0 linear, 1 average, 2 cubic) and the
    // per-sample weight speed (TargetWeightInterpolationSpeedPerSec, 0 = instant).
    struct Smoothing {
        std::array<float, 2> time{};
        std::array<int, 2> type{};
        float weight_speed{};
    };
    // TP_Core_AnimGraph_v2 Navigation: Idle -> Movement and Movement -> Idle crossfades (HermiteCubic).
    struct Blend {
        float enter{.2f}, exit{.075f};
        bool reset_on_enter{true};
    };
    [[nodiscard]] const Blend& blend() const { return blend_; }
    [[nodiscard]] const Smoothing& smoothing(Layer layer, bool crouched) const
    {
        return crouched ? part(layer).crouch_smooth : part(layer).stand_smooth;
    }
    // Normalized weights of one blendspace (stand or crouch) for a local velocity in cm/s. `unreal` mixes
    // on the game's triangle grid when the pack names its size; hit-tested poses keep the rings.
    [[nodiscard]] std::vector<LocomotionWeight> set_weights(Layer layer, bool crouched, glm::vec2 local,
                                                            bool unreal = false) const;
    void set_weights(Layer layer, bool crouched, glm::vec2 local, std::vector<LocomotionWeight>& out,
                     bool unreal = false) const;

private:
    struct Clip {
        unsigned frames{}; // 0: no motion (an empty additive)
        double length{};
        std::vector<Joint> keys; // frame-major, slots.size() per frame
    };
    struct Sample {
        unsigned clip{};
        float angle{}, rate{1};
    };
    struct Ring {
        float radius{};
        std::vector<Sample> samples; // sorted by angle
    };
    using Set = std::vector<Ring>; // sorted by radius
    struct Part {
        bool additive{};
        std::vector<unsigned> slots;
        std::vector<Clip> clips;
        Set stand, crouch;
        struct Grid { BlendGrid shape; std::vector<Sample> samples; } stand_grid, crouch_grid;
        Smoothing stand_smooth, crouch_smooth;
    };
    [[nodiscard]] const Part& part(Layer layer) const { return layer == Layer::legs ? legs_ : upper_; }
    static void add(const Set& set, glm::vec2 local, float scale, std::vector<LocomotionWeight>& out);
    // The weighted mix of a part's clips at a phase, per slot; false when nothing is weighted.
    bool mix(const Part& p, std::span<const LocomotionWeight> weights, double phase,
             std::vector<glm::vec3>& t, std::vector<glm::quat>& q) const;

    struct UpperBody {
        bool loaded{};
        std::vector<Joint> stand, crouch; // still weapon poses, one joint per rig slot
        unsigned spine1{}, aim{}, weapon{};
        struct Arm { unsigned shoulder{}, elbow{}, hand{}, target{}, pole{}; } right, left;
    };
    Part legs_, upper_;
    // Per stance: idle, left 45, left 90, right 45, right 90. Uses the leg slots.
    std::array<std::array<Clip, 5>, 2> turns_{};
    std::optional<TurnSettings> turn_settings_;
    UpperBody ub_;
    Blend blend_;
};

// UE's blendspace input filter (FFIRFilterTimeBased): a time-windowed weighted average of the
// recent inputs, weight 1 (average), age step (linear) or step^3 (cubic), step = 1 - age / time.
class BlendFilter {
public:
    glm::vec2 update(double now, glm::vec2 raw, const Locomotion::Smoothing& smoothing);
    void reset() { samples_.clear(); }

private:
    std::vector<std::pair<double, glm::vec2>> samples_;
};

// UE's TargetWeightInterpolationSpeedPerSec: each sample's weight moves toward its target by at
// most speed * dt (new samples start at 0), then the weights are normalized.
class SampleWeights {
public:
    std::span<const LocomotionWeight> update(std::span<const LocomotionWeight> target, float speed, double dt);
    void reset() { current_.clear(); }

private:
    std::vector<LocomotionWeight> current_, next_;
};

// Clips the game draws that no hit-tested pose uses (drawn_motion.inc).
struct DrawnMotion {
    struct Clip {
        unsigned frames{};
        double length{};
        std::vector<Joint> keys; // frame-major, one per animated joint
    };
    std::map<std::string, Clip, std::less<>> clips;
    std::array<Clip, 5> jump{}; // centre, north, south, east, west
    std::map<std::string, Locomotion, std::less<>> holds;
    // Reload, equip and fire montage blend in and out seconds, by clip name.
    std::map<std::string, std::pair<double, double>, std::less<>> blends;
    std::array<bool, max_bones> upper{}, land_lower{}, land_upper{}, stop{};
};

class Rig {
public:
    explicit Rig(const std::filesystem::path& file);
    // Gives a narrow shouldered agent its mesh reference shoulders in place of the clip's. Drawn
    // bodies and hit shapes both go through this, keyed by the agent id that is drawn.
    void set_shoulders(Pose& pose, std::string_view agent) const;
    [[nodiscard]] std::uint64_t pose_key() const { return pose_key_; }
    [[nodiscard]] static std::uint64_t pose_key(const std::filesystem::path& file);
    [[nodiscard]] std::optional<Pose> sample_body(const BodyPoseView& view) const;
    [[nodiscard]] const Pose& bind_pose() const { return bind_; }
    void add_clips(const nlohmann::json& pack);
    [[nodiscard]] bool has_death_clip(std::string_view name) const;
    [[nodiscard]] bool death_hides_gun(std::string_view name, double age) const;
    [[nodiscard]] Mesh mesh(const std::filesystem::path& file, BodyLods* lods = nullptr) const;
    [[nodiscard]] std::vector<Mesh> weapon(const std::filesystem::path& file,
                                             const std::filesystem::path& material_file = {}) const;
    [[nodiscard]] std::vector<Mesh> weapon_from_viewmodel(
        const std::filesystem::path& file, std::string_view id, bool is_melee = false) const;
    [[nodiscard]] std::string clip(std::string_view motion, bool armed, bool ads) const;
    // `motion:hold[:ads]` when the rig has it, else the unarmed clip. Hold is a weapon class set
    // such as vandal, pistol or melee.
    [[nodiscard]] std::string clip_for_hold(std::string_view motion, std::string_view hold, bool ads) const;
    [[nodiscard]] bool has_hold(std::string_view hold) const;
    [[nodiscard]] bool has_clip(std::string_view name) const;
    [[nodiscard]] Pose pose(std::string_view clip, double seconds, float crouch,
                            double air_seconds = -1) const;
    [[nodiscard]] double clip_duration(std::string_view name) const;
    [[nodiscard]] float action_weight(std::string_view clip, double seconds) const;
    // Blends a full pose or applies additive recoil onto the current upper body.
    [[nodiscard]] Pose overlay_upper(Pose base, std::string_view clip, double seconds,
                                     float weight = 1.f) const;
    [[nodiscard]] Pose blend(const Pose& from, Pose to, float amount) const;
    void matrices(const Pose& pose, std::span<glm::mat4> out) const;
    void apply_pitch(std::span<glm::mat4> joints, float pitch) const;
    void align_head(const glm::mat4& model, std::span<glm::mat4> joints,
                    std::span<const HeadCapsule> volumes) const;
    [[nodiscard]] std::span<const int> parents() const { return parents_; }
    [[nodiscard]] std::span<const unsigned> animated() const { return animated_; }
    [[nodiscard]] const Locomotion* locomotion() const { return locomotion_ ? &*locomotion_ : nullptr; }
    // Loads `navigation.drawn`; the constructor does this for a pack that has it.
    void set_drawn(const nlohmann::json& navigation);
    [[nodiscard]] const DrawnMotion* drawn() const { return drawn_.get(); }
    // Jump or fall legs under the weapon's still upper body. `local` is velocity in cm/s.
    [[nodiscard]] Pose air_pose(const Pose& still, bool jumping, bool crouched, std::string_view hold,
                                glm::vec2 local, double seconds) const;
    void add_stop(Pose& pose, double seconds, float weight) const;
    void add_landing(Pose& pose, double seconds, bool crouched) const;
    // action_weight with the game montage's blend times. Drawn only: hit-tested poses keep action_weight.
    [[nodiscard]] float drawn_action_weight(std::string_view clip, double seconds) const;
    [[nodiscard]] unsigned head() const { return head_; }
    void grip_vandal_magazine(Pose& pose) const;
    [[nodiscard]] unsigned weapon_bone() const { return weapon_bone_; }
    [[nodiscard]] std::span<const std::string> bone_names() const { return names_; }

private:
    struct Track {
        std::vector<unsigned> moving;
        std::vector<Joint> frames;
    };
    enum class ActionSpace { absolute, local, mesh_rotation };
    struct Clip {
        unsigned frames;
        double duration;
        float ground;
        const Pose* base;
        const Track* track;
        bool once{};
        const Clip* upper{};
        ActionSpace action_space{};
        double sample_rate{};
        double blend_in{-1.}, blend_out{};
        bool exponential_out{};
    };

    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;
    [[nodiscard]] Pose expand_base(std::span<const Joint> joints) const;
    [[nodiscard]] Pose sample(const Clip&, double seconds) const;
    void sample_upper_motion(Pose&, const Clip& upper, double seconds, double air_seconds,
                             double duration) const;

    std::vector<std::string> names_;
    std::vector<int> parents_;
    std::vector<unsigned> animated_;
    std::vector<unsigned> upper_body_;
    Pose bind_;
    std::optional<Locomotion> locomotion_;
    std::shared_ptr<const DrawnMotion> drawn_;
    std::vector<glm::mat4> inverse_bind_;
    std::map<std::string, Pose, std::less<>> bases_;
    std::map<std::string, Track, std::less<>> tracks_;
    std::map<std::string, Clip, std::less<>> clips_;
    struct DeathInfo { double settle{}; std::array<double, 2> hide_gun{}; };
    std::map<std::string, DeathInfo, std::less<>> death_info_;
    nlohmann::json fallback_;
    std::vector<std::byte> model_bytes_;
    unsigned head_{};
    unsigned weapon_bone_{};
    std::array<unsigned, 7> support_{};
    unsigned right_shoulder_{};
    std::array<float, max_bones> head_correction_{};
    struct PitchBone {
        unsigned index{};
        float weight{};
        std::vector<unsigned> descendants;
    };
    std::vector<PitchBone> pitch_bones_;
    std::uint64_t pose_key_{};
};

struct GaitState {
    glm::vec3 position{};
    glm::vec2 velocity{};
    std::uint64_t born{};
    double at{-1}, clock{}, rate{1}, air_start{-1}, land_until{-1};
    float last_vertical_velocity{};
    std::string_view move_direction{"forward"};
    bool moving{}, running{}, was_grounded{true};
};

struct BodyActor {
    std::uint64_t born{};
    glm::vec3 velocity{};
    float yaw{}, scale{1}, crouch{};
    bool has_velocity{}, grounded{true}, dead{}, rewind_pose{};
    std::string_view motion;
    float ads_blend{};
    double gait_time{-1}, duel_air_time{-1};
    std::optional<PlantedTurn> snapshot_turn;
    // The Duel server hit-tests the pose it builds, so it keeps the upper body it has always had.
    bool hitbox_pose{};
};

struct BodyAnimation {
    GaitState gait;
    double last_draw{-1}, fade_start{-1};
    float fade_duration{.15f};
    bool fade_linear{};
    std::string clip;
    Pose current, previous;
    double loco_phase{}, loco_at{-1};
    float loco_alpha{};
    bool loco_moving{}, loco_airborne{};
    std::uint64_t loco_born{};
    PlantedTurn planted_turn;
    // Drawn only: when the last stop began, when moving cut it off, and the last touchdown.
    double stop_at{-1}, stop_cut{-1}, land_at{-1};
    bool land_crouched{};
    float fall_speed{}; // vertical m/s on the last airborne frame, 0 on the ground
    std::array<BlendFilter, 4> loco_filter;
    std::array<SampleWeights, 4> loco_weights;
};

struct ActionOverlay {
    std::string clip;
    double seconds{};
    float weight{};
};

[[nodiscard]] const Pose& animate_body(BodyAnimation& state, const BodyActor& actor,
    std::string clip, std::string_view hold, const ActionOverlay& action, const Rig& rig, double seconds);

// In actor space, +Z is forward and -X is right.
[[nodiscard]] glm::mat4 stage(glm::vec3 position, float yaw, float scale, float ground, float roll = 0);
[[nodiscard]] std::string_view motion(std::string_view base, bool moving, bool running,
                                      std::string_view direction);
[[nodiscard]] std::string_view direction(glm::vec2 velocity, float yaw, std::string_view prior);
[[nodiscard]] std::string_view weapon_hold(std::string_view weapon);
// Hold set for a weapon pack id. A class without clips logs once and uses the Vandal rifle hold
// (the knife uses the unarmed pose).
[[nodiscard]] std::string_view resolve_hold(const Rig& rig, std::string_view weapon);
// Canonical 3P action clip class for a weapon pack id, matching the game's asset classes
// (ak, carbine, basepistol, revolver and so on).
[[nodiscard]] std::string_view weapon_action_class(std::string_view weapon);
// Picks reload:<class> or equip:<class> / equipfast:<class> from the rig, falling back to the
// rifle clips when the weapon class has no clip.
[[nodiscard]] std::string select_reload_clip(const Rig& rig, std::string_view weapon);
[[nodiscard]] std::string select_equip_clip(const Rig& rig, std::string_view weapon, bool fast);
[[nodiscard]] std::string select_melee_attack_clip(const Rig& rig, unsigned combo, bool heavy,
                                                   std::string_view skin = {});
[[nodiscard]] std::string select_fire_clip(const Rig& rig, std::string_view weapon, bool zoomed);
// Weight of a once action overlay at elapsed seconds: fades in, holds through the clip and fades
// out over fade_out seconds after its last frame like the game montage blend out.
[[nodiscard]] float action_overlay_weight(double elapsed, double duration,
                                          double fade_in = .08, double fade_out = .18);
// Crossfade duration and blend mode from VALORANT TP_Core_AnimGraph_v2 Navigation state machine.
struct TransitionFade {
    float duration{.15f};
    bool linear{};
};

[[nodiscard]] inline TransitionFade navigation_transition_fade(
    std::string_view from_clip, std::string_view to_clip, bool to_dead) noexcept
{
    if (to_dead) return {.05f, true};
    const auto base = [](std::string_view key) {
        if (const auto plus = key.find('+'); plus != std::string_view::npos) key = key.substr(0, plus);
        if (const auto colon = key.find(':'); colon != std::string_view::npos) key = key.substr(0, colon);
        return key;
    };
    const auto from = base(from_clip);
    const auto to = base(to_clip);
    const auto is_jump = [](std::string_view s) { return s == "jump" || s == "crouchJump"; };
    const auto is_fall = [](std::string_view s) { return s == "fall" || s == "crouchFall"; };
    const auto is_land = [](std::string_view s) { return s == "land"; };
    const auto is_idle = [](std::string_view s) { return s == "stand" || s == "crouch"; };
    const auto is_move = [](std::string_view s) {
        return s.starts_with("walk") || s.starts_with("run") || s.starts_with("crouchWalk");
    };
    if (is_land(from) && is_jump(to)) return {0.f, false};
    if (is_fall(from) && is_land(to)) return {.05f, false};
    if (is_jump(from) && is_fall(to)) return {.25f, false};
    if (is_jump(to) || is_fall(to) || is_land(from) || (is_jump(from) && is_land(to))) {
        return {.20f, false};
    }
    if (is_move(from) && is_idle(to)) return {.075f, false};
    if (is_idle(from) && is_move(to)) return {.20f, false};
    return {.15f, false};
}

[[nodiscard]] std::string advance_gait(GaitState& state, glm::vec3 position,
    glm::vec3 velocity, bool has_velocity, bool grounded, float yaw, float crouch,
    std::string_view base_motion, std::string_view weapon, bool ads,
    bool snapshot_gait, std::uint64_t born, unsigned actor_id, double seconds,
    const Rig& rig, double gait_time = -1);
// Weapon whose hold a 3P body uses. A melee skin without a known hold keeps the stock knife's.
[[nodiscard]] std::string_view hold_weapon(std::string_view weapon, std::string_view skin,
                                           bool skin_matches);
// Leg and arm pose of a Duel opponent from one snapshot sample. The server rewinds hits with the
// same call, so it keeps no history: velocity weights the clips and a reversal passes through the
// standing pose instead of cutting between clips. `ads` is 0 at the hip and 1 when aimed.
[[nodiscard]] Pose snapshot_pose(const Rig& rig, glm::vec3 velocity, bool grounded, float yaw,
                                 float crouch, std::string_view weapon, float ads, double seconds,
                                 double air_seconds);
[[nodiscard]] float snapshot_ads(std::uint16_t ads, unsigned zoom);
[[nodiscard]] bool skin_matches_slot(std::string_view skin, std::string_view weapon,
                                     std::string_view stock_weapon = {});
[[nodiscard]] std::string_view resolve_weapon_pack(
    const std::set<std::string, std::less<>>& available,
    std::string_view weapon, std::string_view stock_weapon = {});
// A remote player's equipped skin is used only when its own 3P pack is present and matches
// the slot's base weapon. Otherwise the stock weapon is used without logging.
[[nodiscard]] std::string_view resolve_skin_pack(
    const std::set<std::string, std::less<>>& available,
    std::string_view skin, std::string_view weapon, std::string_view stock_weapon = {});

}
