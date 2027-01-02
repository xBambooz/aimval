#pragma once

#include "av/render/static_map.hpp"
#include "av/sim/hitscan.hpp"
#include "agents/agent_renderer.hpp"
#include "agents/ground_shadows.hpp"
#include "vfx/corpse_puck.hpp"
#include "src/ssao_targets.hpp"
#include "drill_session.hpp"
#include "deathmatch_barrier_geometry.hpp"
#include "tracer_origin.hpp"
#include "impact_emitters.hpp"
#include "smoke_draw.hpp"
#include "contrail_vfx.hpp"
#include "flash_fx.hpp"
#include "bladestorm_vfx.hpp"

#include <future>
#include <memory>
#include <map>

#include <array>
#include <optional>
#include <unordered_map>

namespace av::vfx {
class System;
}

namespace aimval {

struct CloudburstVisual {
    av::sim::Vec3 position{};
    double radius = 0, age = 0, telegraph = 0, duration = 14.7, contract = 1.0;
    bool ball = false;
    // 0 is the Jett cloud; 1 to 4 tint a scene smoke by agent (omen, clove, brimstone, jett).
    float tint = 0;
    bool jett = false; // JettWorldFx replaces it when its effects are installed.
};

[[nodiscard]] av::sim::Vec3 tracer_world_start(
    const av::MapCamera& camera, float viewmodel_fov_degrees, float scene_aspect,
    const std::array<float, 3>& muzzle_view, const av::sim::Vec3& end);

class DrillDraw {
public:
    DrillDraw(ID3D11Device*, const std::filesystem::path& root);
    [[nodiscard]] bool has_agents() const { return agents_.available(); }
    void set_agent_pose_jobs(av::render_mt::RenderJobPool* jobs) { agents_.set_pose_jobs(jobs); }
    [[nodiscard]] const av::agents::Locomotion* locomotion() const { return agents_.locomotion(); }
    [[nodiscard]] const av::agents::PosedRig* agent_posed_rig(unsigned id) const
    {
        return agents_.posed_rig(id);
    }
    [[nodiscard]] std::span<const std::string> agent_bone_names() const
    {
        return agents_.bone_names();
    }
    // The depth draw() made for an arena with no map depth; null before the first arena frame.
    [[nodiscard]] ID3D11DepthStencilView* arena_depth() const { return arena_depth_.Get(); }
    void reset(std::string_view map)
    {
        agents_.set_map(map);
        clear_map_effects();
    }
    void prepare_waiting_range(std::string_view map, std::string_view look, std::string_view weapon)
    {
        agents_.set_map(map, true);
        agents_.warm_model(look, weapon);
    }
    void show_waiting_range(bool show)
    {
        agents_.use_alternate_map(show);
        clear_map_effects();
    }
private:
    void clear_map_effects()
    {
        agents_.reset();
        resolved_tracers_.clear();
        cloud_trail_.clear();
        clear_blood_emitters();
    }
public:
    // First-person beams follow the current barrel. Third-person muzzle is sampled after the pose draw.
    void resolve_tracers(std::span<DrillTracer> tracers, const av::MapCamera& camera,
                         float viewmodel_fov_degrees, float scene_aspect,
                         const std::optional<std::array<float, 3>>& muzzle_view,
                         std::uint64_t effects_epoch = 0, std::string_view viewmodel_skin = {},
                         std::string_view viewmodel_weapon = {}, std::uint64_t viewpoint_actor = 0,
                         std::string_view requested_skin = {});
    const av::agents::GroundShadows& prepare_agent_shadows(
        ID3D11DeviceContext*, av::AgentShadowMode, std::span<const av::agents::Instance>,
        const av::MapCamera&);
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
              unsigned width, unsigned height, const av::MapCamera&,
              const av::MapEnvironment&, std::span<const av::sim::Triangle>,
              std::span<const av::sim::HitShape>, double seconds,
              std::span<const av::agents::Instance>,
              std::span<const DrillTracer>, std::span<const DrillDecal>,
              std::span<const av::sim::DrillFlashThrow>,
              const av::sim::FlashRules&, const av::sim::DrillBlind&,
              std::span<const DrillHitBurst>, unsigned anisotropy = 1, bool ssao = true,
              bool map_shadows_bound = false,
              std::span<const DrillBloodImpact> blood_impacts = {},
              std::uint64_t effects_epoch = 0,
              std::span<const HeadWallLine> head_wall_lines = {}, double player_floor = 0,
              std::span<const CloudburstVisual> clouds = {},
              std::span<const av::sim::IsoOrb> iso_orbs = {},
              // Clock for agent animation, render time like the poses. Negative uses `seconds`.
              double agent_seconds = -1,
              std::span<const PredictedWorldSpark> predicted_sparks = {});
    void draw_clouds(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                     unsigned, unsigned, const av::MapCamera&, std::span<const CloudburstVisual>);
    void draw_blind(ID3D11DeviceContext*, ID3D11RenderTargetView*, unsigned width,
                    unsigned height, const av::MapCamera&, const av::sim::DrillBlind&, double now);
    // Flash particles and nearsight, after the world and before the gun.
    void draw_flash_particles(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                              unsigned width, unsigned height, const av::MapCamera& camera,
                              double now, std::span<const av::sim::DrillFlashThrow> throws,
                              const av::sim::FlashRules& rules, bool nearsight,
                              const FlashFx::Blocked& blocked)
    {
        if (flash_fx_) {
            flash_fx_->draw_particles(context, target, width, height, camera, now, throws, rules,
                                      nearsight, blocked);
        }
    }
    [[nodiscard]] std::size_t blood_live_count() const;
    void draw_deathmatch_barrier(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                                 unsigned width, unsigned height, const av::MapCamera&,
                                 const av::net::DeathmatchBoundary*, const av::net::DeathmatchWallState*,
                                 double seconds = 0);
    // Poses of the actors that can be hit this frame, so their blood follows them.
    void set_hit_poses(const av::sim::DrillBodies* bodies, std::span<const ActorHitPose> poses)
    {
        exact_hit_bodies_ = bodies;
        hit_poses_.assign(poses.begin(), poses.end());
    }

private:
    struct Vertex {
        std::array<float, 3> position;
        std::array<float, 4> color;
    };
    void draw_geometry(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                       unsigned width, unsigned height, const av::MapCamera&, bool effects,
                       bool ssao = false, const std::vector<Vertex>* mesh = nullptr,
                       bool no_depth = false, ID3D11PixelShader* effect_shader = nullptr);
    void draw_impact_sprites(ID3D11DeviceContext*, ID3D11RenderTargetView*,
                             ID3D11DepthStencilView*, unsigned width, unsigned height,
                             const av::MapCamera&, double seconds, std::span<const DrillDecal>,
                             std::span<const DrillHitBurst>);
    void clear_blood_emitters();
    void update_blood_emitters(double seconds, const av::MapCamera&,
                               std::span<const DrillBloodImpact>, std::uint64_t effects_epoch);
    void draw_blood_emitters(ID3D11DeviceContext*, ID3D11RenderTargetView*,
                             ID3D11DepthStencilView*, unsigned width, unsigned height,
                             const av::MapCamera&);
    struct SpriteVertex {
        std::array<float, 3> position;
        std::array<float, 2> uv;
        float opacity{1.f};
    };
    struct SpriteConstants {
        std::array<std::array<float, 4>, 4> camera;
        std::array<float, 4> uv;
        std::array<float, 4> tint{1, 1, 1, 0};
    };
    struct EmitterBatchVertex {
        float corner[2];
        float c[3];
        float ax[3];
        float ay[3];
        float p[4];
        float g[4];
        float k[4];
        float t[4];
        float x[2];
    };
    struct EmitterConstants {
        std::array<std::array<float, 4>, 4> view_projection;
    };
    struct EmitterBatchSet {
        std::optional<ImpactEmitters> sim;
        std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ImpactEmitters::NT> textures;
        Microsoft::WRL::ComPtr<ID3D11Buffer> vertex_buffer;
        std::vector<EmitterBatchVertex> cpu_vertices;
    };
    [[nodiscard]] std::vector<EmitterBatchSet*> emitter_batches();
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    SmokeDraw smoke_draw_;
    std::optional<ContrailVfx> contrail_vfx_;
    std::optional<FlashFx> flash_fx_;
    std::optional<BladeStormVfx> bladestorm_vfx_;
    av::agents::Renderer agents_;
    av::vfx::CorpsePuck corpse_puck_;
    av::agents::GroundShadows ground_shadows_;
    av::map_detail::SsaoTargets arena_ao_;
    unsigned arena_samples_{};
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> ao_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ao_ps_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> flash_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> flash_ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> flash_constants_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> flash_blend_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> flash_depth_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> flash_glow_;
    double blind_key_{-1};
    float blind_src_x_{.5f}, blind_src_y_{.5f}, blind_in_front_{};
    Microsoft::WRL::ComPtr<ID3D11SamplerState> flash_sampler_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> decal_raster_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> decal_texture_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> effect_blend_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> effect_depth_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> tracer_depth_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> vertices_, transform_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> cloud_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> cloud_ps_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> cloud_layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cloud_vertices_, cloud_constants_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> cloud_sampler_;
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> cloud_textures_;
    unsigned cloud_vertex_count_{};
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> arena_depth_;
    std::vector<Vertex> mesh_;
    std::vector<Vertex> tracer_mesh_;
    DeathmatchBarrierCircle barrier_circle_;
    std::vector<Vertex> barrier_mesh_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> barrier_shader_;
    TracerOriginCache resolved_tracers_;
    std::vector<av::sim::Vec3> cloud_trail_;
    unsigned vertex_capacity_{}, arena_width_{}, arena_height_{};
    // Headshot impact atlas: upstream app/site/next/js/OkAdunfX.js:412-425 @ f74986c.
    Microsoft::WRL::ComPtr<ID3D11VertexShader> burst_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> burst_ps_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> burst_layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> burst_vertices_, burst_constants_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> burst_sampler_;
    std::vector<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> burst_atlases_;
    std::vector<SpriteVertex> burst_mesh_;
    unsigned burst_capacity_{};
    unsigned burst_frames_{18}, burst_columns_{6}, burst_rows_{3};
    float burst_life_{.18f}, burst_size_{1.656f}, burst_contact_{.84375f}, burst_lift_{.025f};
    // Batched VALORANT blood impact emitters (openVaim 1.5.0 valHeadshotRenderer).
    Microsoft::WRL::ComPtr<ID3D11VertexShader> emitter_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> emitter_ps_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> emitter_layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> emitter_indices_, emitter_constants_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> emitter_blend_;
    EmitterBatchSet blood_headshot_, blood_body_, blood_leg_, spark_, spark_body_, spark_leg_;
    const av::sim::DrillBodies* exact_hit_bodies_{};
    std::vector<ActorHitPose> hit_poses_;
    void pose_hit_actors(std::span<const av::agents::Instance> agents);
    HitAnchors hit_anchors_;
    // A flipbook or native burst held on its body part, keyed by birth time and first point.
    struct StuckBurst {
        double seconds{};
        Vec3 origin{};
        std::optional<HitHold> hold;
        Vec3 point{};
    };
    std::vector<StuckBurst> stuck_bursts_;
    std::vector<DrillHitBurst> fallback_bursts_, merged_bursts_;
    std::mt19937 fallback_random_{1};
    int fallback_previous_burst_{-1};
    std::uint64_t last_blood_impact_id_{};
    std::uint64_t last_effects_epoch_{};
};

}
