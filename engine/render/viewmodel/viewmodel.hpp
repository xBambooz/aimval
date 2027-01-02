#pragma once

#include "av/render/static_map.hpp"
#include "ability_play.hpp"
#include "naru_kami_fx.hpp"
#include <glm/mat4x4.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json_fwd.hpp>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;

namespace av {

namespace vm {
struct MaterialTrack {
    struct Key {
        float time{}, value{}, arrive{}, leave{};
        enum Mode { linear, constant, cubic } mode{linear};
    };
    float duration{};
    std::vector<Key> keys;
    std::optional<float> sample(float seconds) const;
};
MaterialTrack material_track(const nlohmann::json& data);
}

struct ViewmodelInput {
    struct Preview {
        glm::mat4 model_to_view{1.f};
        std::optional<unsigned> only_section;
        float point_source_radius{};
    };
    unsigned anisotropy{1};
    bool valorant_lighting{false};
    ViewmodelLighting map_lighting{};
    float seconds{};
    float moving{};
    float ads{};
    float fire_seconds{-1};
    unsigned melee_combo{};
    bool melee_heavy{};
    bool melee_kunai{};
    bool melee_transform{};
    bool melee_from_kunai{};
    float fire_burst_span{}; // Time between the first and latest shot in the burst.
    float fire_interval_seconds{};
    unsigned fire_burst_index{};
    bool fire_heavy{};
    float reload_seconds{-1};
    float equip_seconds{-1};
    bool tourdeforce_initial_equip{};
    float inspect_seconds{-1};
    float inspect_start_seconds{-1}; // Age of the last inspect start, even after the pose is canceled.
    float kill_seconds{-1};
    float round_start_seconds{-1};
    std::uint64_t kill_count{};
    // Kills by this gun's owner, as the RGX 11z Pro counter shows them.
    std::uint32_t gun_kill_count{};
    bool left_handed{};
    float fov_horizontal{70};
    float aim_yaw{};
    float aim_pitch{};
    // Secondary aim spring (softer than the primary in upstream's tuning table).
    float aim_yaw2{};
    float aim_pitch2{};
    float forward_speed{};
    float right_speed{};
    float vertical_speed{};
    bool grounded{true};
    float crouch_alpha{};
    float land_speed{};
    float recoil_yaw{};
    float recoil_pitch{};
    // Camera recoil (same signs as recoil_yaw/pitch) and hipFire.cam follow, which drive the ADS pop.
    float cam_recoil_yaw{};
    float cam_recoil_pitch{};
    float cam_follow_yaw{.5f};
    float cam_follow_pitch{.5f};
    float zoom_scale{1.f}; // World FOV as a fraction of the hip angle.
    bool capture_legacy_ads{};
    float fire_cycle_seconds{}; // Last shot's 1 / rate plus its spray recovery seconds.
    float firing_error{};
    float muzzle_spread{};
    float muzzle_firing_error{};
    float stability_index{}; // Shots into the spray, falling again as it recovers.
    std::optional<bool> muzzle_zoomed;
    float run_speed{5.4f};
    bool zoomable{true};
    bool is_melee{};
    bool spawn_protected{false};
    bool native_graph_frame{}; // Live controller input is available if the model has a graph.
    std::int64_t fire_tick{-1};
    bool fixed_fire_pose{}; // Capture holds the selected shot age while the session runs.
    // Capture aid: advances the locomotion state before the first frame so a screenshot shows the
    // settled walk, run or jump pose instead of a transition at weight zero.
    float warmup_seconds{};
    // -1 = untinted arms, 0..7 = Glitched (Vulcan) 1P team tint index.
    int team_tint{-1};
    // A/B switch for 1P arms team tinting.
    bool tint_enabled{true};
    // A/B switch for KAY/O 1P arms model in Duels.
    bool kayo_arms_enabled{true};
    // Optional agent 1P arms override ("vulcan", "kayo", "jett", "astra", ..., "yoru").
    std::string arms_agent;
    vm::AbilityPlay ability; // What the hands do for an ability (ability_play.hpp).
    std::string gun_buddy;
    double buddy_seconds{};
    MapCamera world_camera{};
    std::optional<Preview> preview;
};

class Viewmodel {
public:
    Viewmodel(ID3D11Device* device, const std::filesystem::path& pack,
              const std::filesystem::path& root, std::string_view id);
    ~Viewmodel();
    void prepare(ID3D11RenderTargetView* target, unsigned width, unsigned height);

    // Warm the selected appearance on the unpublished model-loading worker.
    // Do not call concurrently with prepare() or draw().
    void warm_appearance(const ViewmodelInput& input);
    void prepare(const ViewmodelInput& input);
    [[nodiscard]] std::optional<std::array<float, 3>> muzzle_view_position() const;
    [[nodiscard]] std::optional<std::array<float, 3>> gun_bone_view_position(
        std::string_view bone) const;
    // Ability montage notifies that fired in the last prepare(), and a hand or prop socket in the
    // same camera space. See apps/client/ability_presentation.hpp.
    [[nodiscard]] std::span<const vm::AbilityNotify> ability_notifies() const;
    [[nodiscard]] std::optional<std::array<float, 16>> ability_socket(std::string_view name) const;
    [[nodiscard]] bool has_inspect() const;
    // The routed Collection sight, if this skin has one (av/core/sight.hpp).
    struct SightInfo {
        std::string device;
        std::string socket;
        unsigned vertices{};
        bool open{};
        bool visible{};
        bool reticle{};
        bool generic_reticle{};
        std::optional<std::array<float, 3>> target_view;
        std::optional<std::array<float, 3>> baked_target_forward_view;
    };
    [[nodiscard]] std::optional<SightInfo> sight_info() const;
    [[nodiscard]] const NaruKamiSnapshot* naru_fx_snapshot() const;
    void draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
              unsigned width, unsigned height, const ViewmodelInput& input);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
