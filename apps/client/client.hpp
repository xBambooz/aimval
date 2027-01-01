#pragma once

#include "online_launch.hpp"
#include "av/net/deathmatch_boundary.hpp"
#include "av/net/deathmatch_layout.hpp"

#include "av/latency/latency.hpp"
#include "av/platform/window.hpp"
#include "av/render/scene_target.hpp"
#include "av/render/static_map.hpp"
#include "av/render/render_mt/config.hpp"
#include "viewmodel/viewmodel.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace aimval {

enum class MapMode { none, free_camera, shot, bench, verify_pvs };

constexpr bool menu_needs_idle_wait(unsigned cap, bool vsync, bool focused) noexcept
{
    return !cap && (!vsync || !focused);
}

// Render MT stages wired into the live renderer. Others fall back to legacy.
inline constexpr av::render_mt::StageMask render_mt_installed =
    av::render_mt::bit(av::render_mt::Stage::visibility) |
    av::render_mt::bit(av::render_mt::Stage::animation);

struct Options {
    av::WindowOptions window;
    av::ReflexMode reflex{av::ReflexMode::on};
    unsigned frames{};
    std::optional<unsigned> cap_fps;
    bool capture{true};
    bool threaded{true};
#ifdef AIMVAL_FRAME_WARP
    bool frame_warp_built{true};
#else
    bool frame_warp_built{};
#endif
    // Session-only override; absent means all supported live CPU stages.
    std::optional<av::render_mt::Config> render_mt_request;
    // Workers per active render MT stage (--render-mt-workers, 0 to 16).
    unsigned render_mt_workers{3};
    [[nodiscard]] constexpr av::render_mt::Resolution render_mt_selection() const noexcept {
        return av::render_mt::resolve_live(render_mt_request, threaded, render_mt_installed);
    }
    bool stretched{};
    bool vsync{};
    bool smoke{};
    bool perf_idle{};
    // Deterministic yaw and pitch sweep for perf runs, so shadow cascades refit like in play.
    bool perf_sweep{};
    bool pvs_dump{};
    bool profile_passes{};
    bool latency_report{};
    MapMode map_mode{};
    bool hold_bench_poses{};
    // --verify-pvs eye probes sampled from baked PVS cells (24 when unset).
    unsigned pvs_eyes{24};
    std::wstring map;
    unsigned pose{};
    std::wstring viewmodel;
    std::optional<std::wstring> viewmodel_state;
    av::ViewmodelInput weapon_view;
    std::optional<std::filesystem::path> crosshair;
    std::optional<std::filesystem::path> agent_shot;
    std::optional<std::filesystem::path> output;
    std::optional<std::filesystem::path> death_shot;
    // Dev aid: an offscreen sequence of the ported scene smoke VFX at Omen phase ages.
    std::optional<std::filesystem::path> smoke_vfx_capture;
    // Capture aid: open the buy menu in the first Duel freeze before saving --output.
    bool buy_menu{};
    av::MapVideo map_video;
    std::optional<av::AgentShadowMode> agent_shadows;
    std::optional<int> anti_aliasing;
    std::optional<bool> kayo_arms;
    // Overrides for --shot, so a probe from a validation report can be looked at.
    std::optional<std::array<float, 3>> eye;
    std::optional<float> yaw_degrees;
    std::optional<float> pitch_degrees;
    // Output size for --shot; 2560x1440 when unset.
    std::optional<std::array<unsigned, 2>> shot_size;
    std::optional<av::net::DeathmatchBoundary> deathmatch_barrier_test;
    std::optional<av::net::DeathmatchWallState> deathmatch_wall_test;
    bool turn_check{};
    // Dev aid for --shot: a JSON timeline of viewmodel events rendered as numbered PNG frames.
    std::optional<std::filesystem::path> sequence;
    // Dev aid (--auto-walk): hold a move direction for some seconds once a drill or Duel
    // round is live, then quit. No OS input. --auto-walk-view sets yaw and pitch at the start.
    struct AutoWalk {
        int forward{};
        int strafe{};
        double seconds{};
        std::optional<std::array<double, 2>> view;
    };
    bool pvs{true};
    bool d3d_debug{};
    std::optional<Screen> menu_capture;
    std::optional<std::array<unsigned, 2>> menu_size;
    bool menu_flow{};
    std::optional<std::string> play_test;
    std::optional<std::string> join_code;
    std::optional<std::filesystem::path> duel_preview;
    OnlineLaunch online;
    bool play_test_fixed_step{};
    int menu_tab{};
    bool use_menus{};
    bool rml_ui{true};
    // Scripted 2, 3, 1 slot test through the play harness; never the real keyboard.
    bool switch_test{};
    std::optional<PlayerSettings> player;
    // Session-only override for drills and Creator play; never written to settings.
    std::optional<std::string> movement_ruleset;
    std::filesystem::path settings_file;
    std::optional<std::string> language;
    std::optional<AutoWalk> auto_walk;
    // Dev aid: hold fire while --auto-walk walks, so a scripted run can shoot the map.
    bool auto_fire{};
    std::optional<std::filesystem::path> walk_log;

    // These command-line values can be indistinguishable from the defaults
    // (including --monitor secondary, represented by an empty optional).
    struct VideoOverrides {
        bool monitor{};
        bool pipeline{};
        bool reflex{};
        bool fps_cap{};
    } video_overrides;

    [[nodiscard]] static bool env_flag_true(const char* value) noexcept
    {
        if (!value || !*value) return false;
        const std::string_view view(value);
        return view != "0" && view != "false" && view != "FALSE";
    }

    // Opt-in real-time unscripted drill measurement via AIMVAL_TEST_DRILL_IDLE=1.
    [[nodiscard]] bool drill_idle_measurement(bool env_enabled) const noexcept
    {
        return env_enabled && play_test.has_value() && !smoke && !perf_idle &&
               !switch_test && !auto_walk.has_value() && !play_test_fixed_step;
    }

    [[nodiscard]] bool drill_idle_measurement() const noexcept
    {
        return drill_idle_measurement(env_flag_true(std::getenv("AIMVAL_TEST_DRILL_IDLE")));
    }

    // Fail closed unless the exited drill was a live, incomplete, non-dead timed run.
    [[nodiscard]] static bool valid_drill_idle_report(const nlohmann::json& report)
    {
        if (!report.is_object()) return false;
        if (!report.contains("marker_order_ok") || !report["marker_order_ok"].is_boolean() ||
            !report["marker_order_ok"].get<bool>()) {
            return false;
        }
        if (!report.contains("frames") || !report["frames"].is_number_unsigned() ||
            report["frames"].get<std::uint64_t>() == 0) {
            return false;
        }
        if (!report.contains("map_batches") || !report["map_batches"].is_object()) {
            return false;
        }
        const auto& batches = report["map_batches"];
        if (!batches.contains("drawn") || !batches["drawn"].is_number_unsigned() ||
            batches["drawn"].get<unsigned>() == 0u) {
            return false;
        }
        if (!report.contains("drill") || !report["drill"].is_object()) return false;
        const auto& drill = report["drill"];
        if (!drill.contains("duration") || !drill["duration"].is_number() ||
            !drill.contains("time") || !drill["time"].is_number() ||
            !drill.contains("complete") || !drill["complete"].is_boolean() ||
            !drill.contains("player_died") || !drill["player_died"].is_boolean()) {
            return false;
        }
        const double duration = drill["duration"].get<double>();
        const double elapsed = drill["time"].get<double>();
        return duration > 0.0 && elapsed > 0.0 && elapsed < duration &&
               !drill["complete"].get<bool>() && !drill["player_died"].get<bool>();
    }

    void select_capture_monitor()
    {
        if (video_overrides.monitor) return;
        // Visible test runs default to secondary. Hidden captures also work
        // on a single display and need no visible placement.
        if (window.hidden) window.monitor = 1;
        else window.monitor.reset();
    }

    // Frame Warp reads the mouse again after the map is drawn, so it needs one thread. MSAA
    // turns the warp off, and then the faster threaded loop stays.
    [[nodiscard]] bool wants_threads(const PlayerSettings& values) const
    {
        return !(frame_warp_built && values.frame_warp &&
                 av::aa_samples(values.anti_aliasing) == 1);
    }

    // Apply live edits while keeping an explicit launch FPS cap for the session.
    void apply_video_edits(const PlayerSettings& next, int monitor_count)
    {
        auto& previous = *player;
        if (previous.monitor != next.monitor) {
            previous.monitor = next.monitor;
            window.monitor = next.monitor <= monitor_count ? next.monitor : 1;
        }
        if (previous.borderless != next.borderless) window.borderless = previous.borderless = next.borderless;
        if (previous.fullscreen != next.fullscreen) window.fullscreen = previous.fullscreen = next.fullscreen;
        if (wants_threads(previous) != wants_threads(next)) threaded = wants_threads(next);
        previous.frame_warp = next.frame_warp;
        previous.anti_aliasing = next.anti_aliasing;
        if (!video_overrides.fps_cap && previous.cap != next.cap) cap_fps = static_cast<unsigned>(next.cap);
        previous.cap = next.cap;
        if (previous.reflex != next.reflex) reflex = static_cast<av::ReflexMode>(previous.reflex = next.reflex);
        if (previous.vsync != next.vsync) vsync = previous.vsync = next.vsync;
    }

    void apply_saved_video(const PlayerSettings& saved, int monitor_count)
    {
        if (online.solo.map.empty() && ((!join_code && !duel_preview) || capture)) {
            if (!video_overrides.monitor) {
                window.monitor = saved.monitor <= monitor_count ? saved.monitor : 1;
            }
            // An explicit --windowed request must survive a borderless profile.
            window.fullscreen = window.borderless && saved.fullscreen;
            window.borderless = window.borderless && saved.borderless;
        }
        if (!video_overrides.pipeline) threaded = wants_threads(saved);
        if (!cap_fps.has_value()) cap_fps = static_cast<unsigned>(saved.cap);
        if (!video_overrides.reflex) reflex = static_cast<av::ReflexMode>(saved.reflex);
        vsync = vsync || saved.vsync;
    }
};

struct Settings {
    struct DuelCapturePose {
        float fire_seconds{-1.f};
        float reload_seconds{-1.f};
        float ads{0.f};
    };
    unsigned lag;
    unsigned cap_fps;
    unsigned smoke_cap_fps;
    unsigned smoke_frames;
    unsigned spin_us;
    unsigned trace_frames;
    double yaw_per_count;
    double sens;
    double pitch_limit;
    double fov_16_9;
    std::optional<bool> kayo_arms_override;
    DuelCapturePose duel_capture_pose;
};

nlohmann::json run(Options options, const Settings& settings,
                   const nlohmann::json& binds);

}
