#pragma once

#include "head_capsule.hpp"

#include "av/assets/pack.hpp"

#include <glm/gtc/quaternion.hpp>

#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <span>

namespace av::agents {

[[nodiscard]] std::filesystem::path find_packs(const std::filesystem::path& root);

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
    std::optional<glm::mat4> head_effect;
};

// The barrel tip of a third-person weapon in weapon bone space: the centre of the vertices at the
// end of the longest axis that lies farthest from the grip origin. Empty for a weapon without a
// barrel, such as the melee knife.
[[nodiscard]] std::optional<glm::vec3> weapon_muzzle(std::span<const Mesh> parts);

struct Joint {
    glm::vec3 translation{};
    glm::quat rotation{1, 0, 0, 0};
};

struct Pose {
    std::array<Joint, max_bones> joints{};
    float ground{};
};

class Rig {
public:
    explicit Rig(const std::filesystem::path& file);
    void add_clips(const nlohmann::json& pack);
    [[nodiscard]] bool has_death_clip(std::string_view name) const;
    [[nodiscard]] bool death_hides_gun(std::string_view name, double age) const;
    [[nodiscard]] Mesh mesh(const std::filesystem::path& file) const;
    [[nodiscard]] std::vector<Mesh> weapon(const std::filesystem::path& file) const;
    [[nodiscard]] std::string clip(std::string_view motion, bool armed, bool ads) const;
    // `motion:hold[:ads]` when the rig has it, else the unarmed clip. Hold is a weapon class set
    // such as vandal, pistol or melee.
    [[nodiscard]] std::string clip_for_hold(std::string_view motion, std::string_view hold, bool ads) const;
    [[nodiscard]] bool has_hold(std::string_view hold) const;
    [[nodiscard]] bool has_clip(std::string_view name) const;
    [[nodiscard]] Pose pose(std::string_view clip, double seconds, float crouch) const;
    [[nodiscard]] double clip_duration(std::string_view name) const;
    // Blends the clip's upper-body bones onto base; weight 0 keeps base and 1 replaces the bones.
    [[nodiscard]] Pose overlay_upper(Pose base, std::string_view clip, double seconds,
                                     float weight = 1.f) const;
    [[nodiscard]] Pose blend(const Pose& from, Pose to, float amount) const;
    void matrices(const Pose& pose, std::span<glm::mat4> out) const;
    void apply_pitch(std::span<glm::mat4> joints, float pitch) const;
    void align_head(const glm::mat4& model, std::span<glm::mat4> joints,
                    std::span<const HeadCapsule> volumes) const;
    [[nodiscard]] unsigned head() const { return head_; }
    [[nodiscard]] unsigned weapon_bone() const { return weapon_bone_; }

private:
    struct Track {
        std::vector<unsigned> moving;
        std::vector<Joint> frames;
    };
    struct Clip {
        unsigned frames;
        double duration;
        float ground;
        const std::vector<Joint>* base;
        const Track* track;
        bool once{};
    };

    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;
    [[nodiscard]] Pose sample(const Clip&, double seconds) const;

    std::vector<int> parents_;
    std::vector<unsigned> animated_;
    std::vector<unsigned> upper_body_;
    Pose bind_;
    std::vector<glm::mat4> inverse_bind_;
    std::map<std::string, std::vector<Joint>, std::less<>> bases_;
    std::map<std::string, Track, std::less<>> tracks_;
    std::map<std::string, Clip, std::less<>> clips_;
    struct DeathInfo { double settle{}; std::array<double, 2> hide_gun{}; };
    std::map<std::string, DeathInfo, std::less<>> death_info_;
    nlohmann::json fallback_;
    std::vector<std::byte> model_bytes_;
    unsigned head_{};
    unsigned weapon_bone_{};
    std::array<float, max_bones> head_correction_{};
    struct PitchBone {
        unsigned index{};
        float weight{};
        std::vector<unsigned> descendants;
    };
    std::vector<PitchBone> pitch_bones_;
};

struct GaitState {
    glm::vec3 position{};
    std::uint64_t born{};
    double at{-1}, clock{}, rate{1}, land_until{-1};
    float last_vertical_velocity{};
    std::string_view move_direction{"forward"};
    bool moving{}, running{}, was_grounded{true};
};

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
// Weight of a once action overlay at elapsed seconds: fades in, holds through the clip and fades
// out over fade_out seconds after its last frame like the game montage blend out.
[[nodiscard]] float action_overlay_weight(double elapsed, double duration,
                                          double fade_in = .08, double fade_out = .18);
[[nodiscard]] std::string advance_gait(GaitState& state, glm::vec3 position,
    glm::vec3 velocity, bool has_velocity, bool grounded, float yaw, float crouch,
    std::string_view base_motion, std::string_view weapon, bool ads,
    bool snapshot_gait, std::uint64_t born, unsigned actor_id, double seconds,
    const Rig& rig, double gait_time = -1);
[[nodiscard]] std::string_view resolve_weapon_pack(
    const std::set<std::string, std::less<>>& available,
    std::string_view weapon, std::string_view stock_weapon = {});
// A remote player's equipped skin is used only when its own 3P pack is present and matches
// the slot's base weapon. Otherwise the stock weapon is used without logging.
[[nodiscard]] std::string_view resolve_skin_pack(
    const std::set<std::string, std::less<>>& available,
    std::string_view skin, std::string_view weapon, std::string_view stock_weapon = {});

}
