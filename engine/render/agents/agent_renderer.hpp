#pragma once

#include "head_capsule.hpp"
#include "planted_turn.hpp"
#include "av/render/static_map.hpp"

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <optional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace av::render_mt { class RenderJobPool; }

namespace av::agents {

struct BodyPoseKey;

struct Instance {
    unsigned id{};
    std::uint64_t born{};
    glm::vec3 position{};
    float yaw{}, scale{1}, crouch{};
    std::string_view look, motion, weapon;
    bool ads{}, outline{true}, xray{false};
    // 0 = Red (Default), 1 = Purple (Tritanopia), 2 = Yellow (Deuteranopia), 3 = Yellow (Protanopia).
    unsigned outline_color{};
    // -1 = untinted model, 0..7 = Glitched (Vulcan) team index.
    int team_tint{-1};
    // A/B switches: team emissive tinting and game-file highlight colors.
    bool tint_enabled{true};
    bool upstream_highlight{false};
    glm::vec3 velocity{};
    bool has_velocity{false};
    bool grounded{true};
    float pitch{};
    bool scoped{false};
    bool firing{false};
    float fire_seconds{-1.f};
    bool melee_heavy{false};
    unsigned melee_combo{};
    bool reloading{false};
    float reload_seconds{-1.f};
    bool equipping{false};
    // Seconds since the equip started; negative keeps the renderer's own start clock.
    float equip_seconds{-1.f};
    bool hit{false};
    bool dead{false};
    bool face_vfx{true};
    std::string stock_weapon;
    bool snapshot_gait{true};
    // Animation clock shared with the sim hit shapes. Negative keeps the per-actor gait clock.
    double gait_time{-1};
    double duel_air_time{-1};
    bool rewind_pose{};
    std::optional<PlantedTurn> snapshot_turn;
    // Hip to aimed blend of a rewound pose, 0 to 1.
    float ads_blend{};
    std::shared_ptr<const BodyPoseKey> body_older, body_newer;
    float body_fraction{};
    bool aim_pitch_enabled{true};
    std::array<HeadCapsule, 3> head{};
    float death_roll{};
    // The render queue can outlive the snapshot and the frame that submitted this instance.
    std::string skin;
    std::string_view death_clip;
    float death_age{};
    unsigned death_region{1};
    float death_damage{999};
    glm::vec3 death_from{};
    bool corpse_puck{};
    float puck_age{};
    bool body_carried_live{};
    bool spawn_protected{};
};

// Exact rig matrices sent to the GPU for a drawn agent in the last Renderer::draw call.
struct PosedRig {
    glm::mat4 model{1.f};
    float scale{1.f};
    std::size_t bone_count{};
    std::array<glm::mat4, 128> joints{};
};

class Renderer {
public:
    Renderer(ID3D11Device*, const std::filesystem::path& root);
    ~Renderer();

    [[nodiscard]] bool available() const;
    [[nodiscard]] const Locomotion* locomotion() const;
    void reset();
    // World muzzle of an agent's third-person weapon as of the last draw, when it was drawn.
    [[nodiscard]] std::optional<glm::vec3> muzzle(unsigned id) const;
    // Exact posed rig matrices of an agent as of the last draw, when it was drawn.
    [[nodiscard]] const PosedRig* posed_rig(unsigned id) const;
    [[nodiscard]] std::span<const std::string> bone_names() const;
    void set_map(std::string_view id, bool alternate = false);
    void use_alternate_map(bool alternate);
    void warm_model(std::string_view look, std::string_view weapon);
    // Offscreen captures of a registered skin can reject any stock fallback.
    void require_held_skin();
    // Owner-thread synchronous CPU pose preparation; null preserves legacy draws.
    void set_pose_jobs(render_mt::RenderJobPool* jobs);
    [[nodiscard]] std::size_t last_pose_batch_count() const;
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
              unsigned width, unsigned height, const MapCamera&, const MapEnvironment&,
              bool mapped, double seconds, std::span<const Instance>, unsigned anisotropy = 1,
              const GroundShadows* ground_shadows = nullptr, bool map_shadows_bound = false);

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

}
