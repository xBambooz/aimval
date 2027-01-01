#pragma once

#include "rig.hpp"

#include <optional>
#include <unordered_map>

namespace av::vm {

struct PackedClip {
    Clip tracks;
    std::vector<int> held_bones;
    std::vector<float> held;
    std::vector<int> scale_bones;
    std::vector<glm::vec3> scales;
    float rate{1};
    float blend_out{};
    bool loop{};
    bool local{};
    float equip_section_end{}; // Source track time; zero means the full track.

    void sample(float seconds, Pose& pose) const;
};

[[nodiscard]] PackedClip read_packed_clip(const nlohmann::json& manifest,
    std::span<const std::byte> bytes, const std::string& key, const nlohmann::json& spec,
    const Rig& rig, bool default_loop);
void blend_pose(Pose& pose, const Pose& target, float weight);
void apply_delta(Pose& pose, const Pose& delta, const Rig& rig, float weight, bool local = false);
void apply_equip(Pose& pose, const PackedClip& clip, float seconds, float fallback_blend_out = 0.f);

inline constexpr float action_handoff_seconds = .12f;

// The simulation can finish a reload before the clip's last sample. Retain the
// last rendered pose, then fade it over live idle without extending game time.
class ReloadBlend {
public:
    enum class Phase { reload, idle, interrupt };
    void update(float seconds, Phase phase, Pose& arms, Pose& gun, glm::mat4& motion);
    [[nodiscard]] glm::mat4 blend_socket(const glm::mat4& live, const glm::mat4& authored);

private:
    [[nodiscard]] glm::mat4 blend_transform(const glm::mat4& current, const glm::mat4& previous,
                                            glm::quat& last_offset) const;
    std::optional<float> sampled_at_;
    Pose arms_;
    Pose gun_;
    glm::mat4 motion_{1};
    glm::quat motion_offset_{1, 0, 0, 0};
    glm::quat socket_offset_{1, 0, 0, 0};
    float weight_{};
    bool first_idle_{};
};

struct FpGraphState {
    float crouch_blend{};
    float move_blend{};
    float run_blend{};
    float jump_blend{};
    float jump_time{};
    float airborne_time{};
    float land_blend{};
    float land_time{};
    bool landing{};
    bool was_grounded{true};
    // CrouchTransitions: one shot clips over the crouch blend. Lengths come from the graph.
    enum class Crouch { none, in, out } crouch{};
    float crouch_in_length{};
    float crouch_out_length{};
    float crouch_in_time{};
    float crouch_out_time{};
    float crouch_in_fade{};
    float crouch_out_fade{};
    float last_crouch_alpha{};
    bool crouched{};

    [[nodiscard]] glm::vec2 crouch_weights() const;
    [[nodiscard]] float begin_frame(float elapsed, bool equip_restarted, bool grounded);
    void update(float dt, float speed_mps, float run_speed_mps, bool grounded, float crouch_alpha);
};

// How far a montage mutes the layers above it: its Additive_DisableCurve and Spring_DisableCurve
// sampled on the clip's frames. FP_Core_AnimGraph weights the layers by one minus these.
struct LayerMute {
    float duration{};
    std::vector<float> additive;
    std::vector<float> spring;

    [[nodiscard]] static LayerMute read(const nlohmann::json& clip_spec);
    [[nodiscard]] static float at(const std::vector<float>& curve, float seconds, float duration);
};

class FpGraph {
public:
    FpGraph(const nlohmann::json& manifest, std::span<const std::byte> bytes, const Rig& rig,
            bool locomotion_only);
    [[nodiscard]] Pose clip(std::string_view name, float seconds) const;
    [[nodiscard]] Pose aim(std::string_view space, glm::vec2 input) const;
    // Locomotion additives, then the primary and secondary aim spaces. `secondary_input` defaults
    // to `aim_input` when absent; the alphas weight the secondary and primary spaces.
    void apply(Pose& pose, const Rig& rig, float seconds, float moving, float ads,
               glm::vec2 aim_input, const FpGraphState* state = nullptr,
               float loco_scale = 1.0f, std::optional<glm::vec2> secondary_input = {},
               float secondary_alpha = 1.0f, float primary_alpha = 1.0f) const;
    [[nodiscard]] float slot_length(std::string_view slot) const;
    void inherit_airborne(const FpGraph& stock);
    [[nodiscard]] bool has_fire() const { return clips_.contains(fire_); }
    // The graph's additive arms fire montage, weighted by its blend in and blend out.
    void apply_fire(Pose& pose, const Rig& rig, float seconds, float blend_in,
                    float blend_out) const;

private:
    nlohmann::json spaces_;
    nlohmann::json slots_;
    std::string fire_;
    std::unordered_map<std::string, PackedClip> clips_;
    std::size_t bones_{};
};

}
