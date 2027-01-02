#pragma once

#include "av/render/d3d11_renderer.hpp"
#include "av/render/height_fog.hpp"
#include "av/render/map_profiler.hpp"
#include "av/render/spatial_lighting.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace av {

namespace agents { class GroundShadows; }
namespace assets { struct MapMinimap; }
namespace render_mt { class RenderJobPool; }

enum class AgentShadowMode { off, blob };

// Every pass that tests against the map depth buffer must project with these planes.
inline constexpr float map_camera_far = 32768.f;
// Preserve the previous depth scale in A - scale / viewDistance as the far plane moves.
inline constexpr double map_camera_depth_scale = .1 * 2500. / (2500. - .1);
inline constexpr float map_camera_near = static_cast<float>(
    map_camera_depth_scale / (1. + map_camera_depth_scale / map_camera_far));

struct MapCamera {
    std::array<float, 3> eye{};
    float yaw{};
    float pitch{};
    float fov_16_9{103};
    float roll{};
};

[[nodiscard]] std::array<float, 3> map_forward(float yaw, float pitch);

struct MapEnvironment {
    std::array<float, 3> sky{0.067f, 0.094f, 0.125f};
    float ambient{1};
    float key{1};
    float fog_near{14};
    float fog_far{33};
    bool fog{};
};

struct MapVideo {
    unsigned samples{1};
    float scale{1};
    bool shadows{true};
    bool viewmodel_shadows_only{};
    unsigned anisotropy{1};
    bool valorant_lighting{false};
    bool skybox{true};
    bool shadow_cascades{true};
    bool ssao{true}; // Used by unmapped drill arenas.
    bool map_vfx{true};
    float map_vfx_density{1};
    bool cache_far_shadow{true};
    // openVaim 1.5.0 potato split: map lamps (all or 2 nearest, no spots),
    // flat map textures (1x1 mip) and map culling (baked PVS).
    unsigned point_lamps{10};
    unsigned spot_lamps{4};
    bool flat_textures{false};
    // On adds a film curve to scene colors. The game has none.
    bool film_curve{false};
    bool map_culling{true};
    // Capture override for the effect clock. A negative value uses real time.
    float vfx_seconds{-1};
    // Post consumers (projected decals and smoke contacts) request a sampled
    // D32 depth view; the map keeps the capability until its target changes.
    bool sample_scene_depth_post{};
};

enum class SkyProjection {
    equirectangular,
    hemisphere,
};

struct MapSky {
    std::filesystem::path path;
    SkyProjection projection{SkyProjection::equirectangular};
    float yaw_degrees{};
    float v_horizon{1.0f};
    std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
};

struct MapDrawStats {
    unsigned drawn{};
    unsigned pvs_hidden{};
    unsigned frustum_hidden{};
    // Hidden by openVaim tiny-cull-v1 (under 5 px on screen) with map culling on.
    unsigned tiny_hidden{};
    // Completely behind the map's own walls from this eye.
    unsigned occluded{};
    // Drawn only because the batch sits within two PVS cells of the eye, not because the mask
    // says it is visible. Diagnostic for the near-eye safety rule.
    unsigned near_eye{};
    unsigned triangles{};
    unsigned shadow_passes{};
    // Physical static main-lit submissions, separate from logical batches.
    unsigned opaque_draw_calls{}, opaque_draws_saved{};
    unsigned visibility_camera_entries_moved{}, visibility_depth_entries_skipped{};
    std::uint64_t visibility_prepare_ns{};
    // Actual post Depth CopyResource/direct-view calls and logical D32 bytes.
    std::uint64_t post_depth_copy_count{}, post_depth_copy_bytes{};
    std::uint64_t post_depth_direct_count{}, post_depth_direct_bytes{}, post_depth_borrowed_count{};
    unsigned post_direct_resolve_count{};
    // Opt-in actual static color-pass shader selections (not logical batches).
    bool map_shader_diagnostics{};
    unsigned map_shader_local_lights{}, map_shader_unlayered_eligible{};
    unsigned map_shader_unlayered_draws{}, map_shader_standard_draws{};
    unsigned map_shader_arena_draws{}, map_shader_general_draws{};
};

// Moving map door state passed by the simulation each frame. Slide doors move every batch whose
// label starts with AimValDoor:<id> away from center; rotate doors turn about the vertical axis.
struct MapDoorTransform {
    std::string id;
    std::array<float, 3> center{};
    float progress = 0;
    float angle = 0;
    std::array<float, 2> slide{};
    float lift = 0;
    bool rotate = false;
    std::array<float, 3> glow{}; // Replaces the light strips' colour when not black.
    std::array<float, 3> axis{0, 1, 0};
    float offset = 0;
    float bend_radius = 0;
    std::array<float, 3> bend_displacement{};
};

struct ViewmodelLocalLight {
    std::array<float, 3> position{};
    float inv_radius2{};
    std::array<float, 3> color{};
    float outer_cos{-1.0f};
    std::array<float, 3> direction{};
    float inner_cos{1.0f};
};

struct ViewmodelLighting {
    bool valid{};
    std::array<float, 3> sun_direction{0.514496f, 0.857493f, 0.0f};
    std::array<float, 3> sun_color{1.6f, 1.42f, 1.19f};
    std::array<float, 3> sky_color{0.55f, 0.62f, 0.72f};
    std::array<float, 3> reflection_transform{1.f, 0.f, 1.f};
    std::array<float, 3> sky_up{0.0f, 1.0f, 0.0f};
    std::array<float, 16> view_to_world{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::array<float, 16> shadow_matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::array<float, 3> shadow_params{};
    ID3D11ShaderResourceView* shadow_view{};
    ID3D11SamplerState* shadow_sampler{};
    std::array<ViewmodelLocalLight, 4> locals{};
    unsigned local_count{};
    // Baked map lightmap probe at the camera eye, so interior 1P lighting matches the room.
    bool ambient_valid{};
    std::array<float, 3> ambient_irradiance{};
    std::array<float, 3> ambient_sh{};
    float ambient_l0{1.0f};
    SpatialLightingSample spatial_ambient{};
    // Baked third-order SH at the eye (Unreal axes, one rgb row per basis, [0][3] = present).
    bool volume_valid{};
    std::array<std::array<float, 4>, 9> volume_sh{};
    float world_view_tan_y{};
};

// StaticMap leaves map sun shadow constants (PS b3), textures (t10/t11) and sampler (s7)
// bound for this callback. Agents use these bindings to receive the same sun shadows.
using MapOpaquePass = std::function<void(ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                                         unsigned, unsigned)>;

// Deterministic standing eye positions (floor plus 1.6 m, clear of ceilings) inside interior
// baked PVS cells. Loads the pack on its own, so callers use it for tests and validation tools.
[[nodiscard]] std::vector<std::array<float, 3>> sample_pvs_eyes(
    const std::filesystem::path& pack, unsigned count);

// Dev audit: counts triangles from different draw batches that share a plane and overlap, which
// is what z-fights. Returns one text report. Loads the pack on its own.
[[nodiscard]] std::string audit_map_overlaps(const std::filesystem::path& pack,
                                             std::string_view source_filter = {});

// Which batches the game's own shaders draw. Capture and bench runs report it and refuse a
// native run that did not load or did not compile.
struct MapNativeStatus {
    bool requested{}, active{};
    unsigned batches{}, ready{}, compile_failures{};
    unsigned drawn{}, fallback_drawn{}; // last draw()
    std::vector<std::pair<std::string, unsigned>> fallbacks; // reason, batches
    std::string map_fallback;
    std::string pack_warning;
    std::map<std::string, std::map<std::string, unsigned>> material_fallbacks;
};

class StaticMap {
public:
    [[nodiscard]] MapNativeStatus native_status() const;
    [[nodiscard]] ID3D11Texture2D* world_depth() const;
    StaticMap(ID3D11Device* device, const std::filesystem::path& pack,
              const MapSky& sky = {});
    StaticMap(ID3D11Device* device, const std::filesystem::path& pack,
              const std::filesystem::path& sky);
    ~StaticMap();
    [[nodiscard]] bool has_lightmaps() const;

    // Distinct baked PVS batch names, and how many of them found no draw group.
    [[nodiscard]] unsigned pvs_batch_names() const;
    [[nodiscard]] unsigned pvs_unmatched_names() const;
    // {baked names without a group, group names without a bake entry}.
    [[nodiscard]] std::pair<std::vector<std::string>, std::vector<std::string>>
        pvs_name_dump() const;

    // Batch diagnostics for validation tools. A hidden batch is one that PVS removes at the eye.
    [[nodiscard]] std::vector<unsigned> pvs_hidden_batches(const std::array<float, 3>& eye) const;
    [[nodiscard]] std::string batch_label(unsigned batch) const;
    // {center xyz, extents xyz} of a draw batch, for validation tools.
    [[nodiscard]] std::array<float, 6> batch_bounds(unsigned batch) const;

    // Range ceiling scoreboard (Tech_1_Scoreboard_2): only active when the loaded map is "range"
    // and carries its scoreboard textures. No-op on other maps.
    void set_range_scoreboard(int score, int remaining = 0);

    struct RangeScoreboardSpec {
        static constexpr std::array<float, 3> screen_normal{0.9659258f, -0.2588190f, 0.0f};
        static constexpr std::array<float, 3> screen_right{0.0f, 0.0f, -1.0f};
        static constexpr std::array<float, 3> screen_up{0.2588190f, 0.9659258f, 0.0f};
        static constexpr std::array<float, 3> screen_tl{-149.8001f, 20.1424f, -44.0846f};
        static constexpr std::array<float, 3> screen_bl{-150.3314f, 18.1596f, -44.0846f};
        static constexpr std::array<float, 3> screen_tr{-149.8003f, 20.1424f, -52.4283f};
        static constexpr std::array<float, 3> screen_br{-150.3316f, 18.1597f, -52.4283f};
        static constexpr std::array<float, 3> score_label{-149.92865f, 19.628572f, -45.900015f};
        static constexpr std::array<float, 3> score_digits{-150.14865f, 18.807537f, -45.800015f};
        static constexpr std::array<float, 3> remaining_label{-149.92865f, 19.628560f, -50.700015f};
        static constexpr std::array<float, 3> remaining_digits{-150.14865f, 18.807523f, -50.700015f};
        static constexpr float label_em_height_m = 20.0f * (96.0f / 72.0f) * 0.01f;
        static constexpr float digit_world_size_m = 1.20f;
        static constexpr float biosans_atlas_w = 512.0f;
        static constexpr float biosans_atlas_h = 256.0f;
        static constexpr float biosans_digit_u0 = 273.0f;
        static constexpr float biosans_digit_step_u = 22.0f;
        static constexpr float biosans_digit_w = 18.0f;
        static constexpr float biosans_digit_v0 = 5.0f;
        static constexpr float biosans_digit_h = 37.0f;
        static constexpr float biosans_digit_advance_px = 16.0f;
    };

    // Render MT visibility stage (--render-mt cpu_parallel with bit 1). A non-null pool
    // classifies the main camera's batches on its workers inside draw(); null keeps the
    // legacy serial loop. The caller owns the pool and keeps it alive while it is set.
    void set_render_jobs(render_mt::RenderJobPool* pool);
    void set_doors(std::span<const MapDoorTransform> doors);
    // Kept from the pack so the HUD does not have to decode it again.
    [[nodiscard]] const assets::MapMinimap& minimap() const;
    [[nodiscard]] MapDrawStats draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                                    unsigned width, unsigned height, const MapCamera& camera,
                                    const MapEnvironment& environment, const MapVideo& video,
                                    bool use_pvs = true, int extra_batch = -1,
                                    const MapOpaquePass& opaque = {},
                                    const agents::GroundShadows* agent_shadows = nullptr,
                                    MapGpuProfiler* profiler = nullptr);
    // Immutable scene-local approximation; returns invalid for unsupported/outside samples.
    [[nodiscard]] SpatialLightingSample spatial_lighting(const std::array<float, 3>& world) const;
    [[nodiscard]] ViewmodelLighting viewmodel_lighting(const MapCamera& camera,
                                                       const MapEnvironment& environment,
                                                       const MapVideo& video) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
