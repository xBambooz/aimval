#include "client.hpp"
#include "frame_report.hpp"
#include "screen_layout.hpp"
#include "av/render/upload_context.hpp"
#include "av/render/scene_target.hpp"
#include "av/render/render_mt/render_jobs.hpp"
#include "buy_menu_input.hpp"
#include "combat_report.hpp"
#include "agent_death_presentation.hpp"
#include "death_camera.hpp"
#ifdef AIMVAL_FRAME_WARP
#include "frame_warp.hpp"
#endif
#include "drill_session.hpp"
#include "drill_draw.hpp"
#include "agent_world_fx.hpp"
#include "rope_visual.hpp"
#include "ingame_hud.hpp"
#include "kill_banner.hpp"
#include "loading_motion.hpp"
#include "map_offscreen.hpp"
#include "map_session.hpp"
#include "online_session.hpp"
#include "discord_presence.hpp"

#include "av/core/clock.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/input/raw_input.hpp"
#include "av/render/d3d11_renderer.hpp"
#include "crosshair.hpp"
#include "observer_crosshair.hpp"

#include "overlay.hpp"
#include "../../game/screens/collection_catalog.hpp"
#include "../../game/services/video_settings.hpp"

#include <algorithm>
#include <sstream>
#include <array>
#include <atomic>
#include <cmath>
#include "render_thread.hpp"
#include <cstdlib>
#include <deque>
#include <exception>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <glm/geometric.hpp>
#include <limits>
#include <map>
#include <numeric>
#include <memory>
#include <mutex>
#include <numbers>
#include <utility>
#include <random>
#include <stdexcept>
#include <thread>

namespace aimval {
namespace {

using av::FrameStep;
using av::LatencyMarker;
struct Frame {
    std::uint64_t id;
    av::FrameTrace trace;
    BaselineSpans baseline;
    std::uint64_t baseline_enqueued_ns{};
    double yaw{};
    double pitch{};
    std::int64_t dx{};
    std::int64_t dy{};
    av::MapCamera map_camera;
#ifdef AIMVAL_FRAME_WARP
    double frame_warp_sensitivity{};
    bool frame_warp_invert{};
    std::uint64_t benchmark_sample_ns{};
    std::uint64_t benchmark_sim_start_ns{};
#endif
    av::ViewmodelInput weapon;
    std::shared_ptr<av::Viewmodel> viewmodel;
    av::CrosshairInput hud;
    std::shared_ptr<const nlohmann::json> observed_profile;
    bool observing{};
    bool arenaWaiting{}, arenaFighting{};
    std::vector<av::sim::HitShape> shapes;
    // Test aid (AIMVAL_TEST_SHAPE_DUMP): the opponent's shapes for the dumped frame, and the
    // static shapes the old player_pose call produced, for the before overlay.
    std::vector<av::sim::HitShape> test_shapes;
    std::vector<av::sim::HitShape> test_static_shapes;
    std::vector<av::agents::Instance> agents;
    // Owns the opponent's skin ids while agents holds views into them.
    av::net::SlotSkins remote_skins;
    std::vector<DrillTracer> tracers;
    std::vector<DrillDecal> decals;
    std::vector<av::sim::DrillFlashThrow> flash_throws;
    std::vector<CloudburstVisual> clouds;
    // Map ropes deformed by the players hanging on them, built once per frame.
    std::vector<RopeVisual> ropes;
    std::int64_t drill_tick{};
    av::sim::AbilityState abilities;
    av::sim::DrillSpecialView special;
    std::vector<ShieldBot> living_bots;
    std::string smoke_text;
    bool log_smoke{};
    av::sim::DrillBlind blind;
    bool nearsight = false;
    std::shared_ptr<const av::sim::FlashRules> flash_rules;
    std::vector<DrillHitBurst> bursts;
    std::vector<DrillBloodImpact> blood_impacts;
    std::vector<BloodAnchorPose> blood_anchors;
    std::uint64_t effects_epoch{};
    std::vector<DrillKillEvent> kills;
    std::string kill_skin;
    bool kill_banner{};
    std::optional<CombatReport> combat_report;
    std::optional<double> death_age;
    float fade{};
    std::optional<DamageIndicator> damage_indicator;
    IngameHudData ingame_hud;
    double drill_seconds{};
    // Render time on the session clock, for agent animation (drill_seconds steps per tick).
    double agent_seconds{-1};
    unsigned visible_bots{};
    bool script_target{};
    unsigned script_shots{};
    unsigned hit_roll_stage{};
    std::string room_status;
    bool room_ready{};
    std::optional<av::net::Tick> duel_smoke_tick;
    OverlayNetworkStats network_stats;
    std::optional<av::net::ShotView> remote_view;
    // Dev aid (AIMVAL_FRAME_DUMP with --auto-walk): numbered PNG of this frame.
    std::optional<unsigned> dump_index;
    std::uint64_t buy_requested_at{};
};

void place_agent_head(av::agents::Instance& agent, std::span<const av::sim::HitShape> shapes,
                      const av::sim::DrillBodies& bodies)
{
    unsigned head = 0;
    for (std::size_t i = 0; i < shapes.size(); ++i) {
        const auto& shape = shapes[i];
        if (shape.zone == av::sim::HitZone::head && bodies.is_skull(i) && head < agent.head.size()) {
            const auto axis = shape.orientation * av::sim::Vec3(0, 1, 0);
            agent.head[head++] = {glm::vec3(shape.center), glm::vec3(axis),
                                  float(shape.radius), float(shape.halfLength)};
        }
    }
}

glm::vec3 drop_dead_to_ground(const av::sim::ProjectileWorld* world, glm::vec3 pos, double age)
{
    if (!world || age <= 0.) return pos;
    const av::sim::Vec3 origin{pos.x, pos.y + 0.1, pos.z};
    for (const auto& hit : world->crossings(origin, {0., -1., 0.}, 20.)) {
        if (hit.entering && hit.surface != av::sim::ShotSurface::ignored &&
            hit.surface != av::sim::ShotSurface::free) {
            const float floor_y = static_cast<float>(origin.y - hit.distance);
            if (pos.y > floor_y) {
                const float drop = 0.5f * 9.81f * static_cast<float>(age * age);
                pos.y = std::max(floor_y, pos.y - drop);
            }
            break;
        }
    }
    return pos;
}

}

nlohmann::json run(Options options, const Settings& settings,
                   const nlohmann::json& binds)
{
    AV_TRACY_SET_THREAD_NAME("Main");
    const auto exit_keys = binds.at("exit").get<std::vector<unsigned>>();
    auto cap = options.cap_fps.value_or(options.perf_idle ? 0U
        : options.smoke ? settings.smoke_cap_fps
                                                           : settings.cap_fps);
    av::Window window(options.window);
    av::RawInput input(&window);
    // Developer diagnostic only: read one WM_INPUT message at a time instead of the buffer.
    const bool standard_raw_input = std::getenv("AIMVAL_RAW_INPUT_STANDARD") != nullptr;
    input.set_diagnostics(std::getenv("AIMVAL_INPUT_DIAGNOSTICS") != nullptr);
    // Keep NVAPI loaded until D3D11 has released the Reflex device.
    std::optional<av::Latency> latency_owner;
    const SIZE fixed_size = options.shot_size
        ? SIZE{static_cast<LONG>((*options.shot_size)[0]), static_cast<LONG>((*options.shot_size)[1])}
        : options.menu_size
            ? SIZE{static_cast<LONG>((*options.menu_size)[0]), static_cast<LONG>((*options.menu_size)[1])}
        : options.smoke && options.play_test ? SIZE{2560, 1440} : SIZE{};
    av::D3D11Renderer renderer(window.handle(), options.stretched, fixed_size);
    auto& latency = latency_owner.emplace(renderer.device());
    Overlay overlay(renderer, av::executable_folder(), settings.trace_frames);
    const bool solo = !options.online.solo.map.empty();
    const bool duel_smoke = !options.online.smoke_role.empty();
    const bool duel_smoke_host = options.online.smoke_role == L"host";
    std::optional<Menus> menus;
    if (options.use_menus) {
        menus.emplace(renderer, window.handle(), options.settings_file, *options.player,
                      options.menu_capture.value_or(options.duel_preview ? Screen::duel_setups
                          : (options.join_code || solo || duel_smoke) ? Screen::online : Screen::drills),
                      options.menu_tab,
                      options.rml_ui,
                      options.movement_ruleset);
        if (options.language) {
            menus->set_language(*options.language);
        }
        if (options.menu_capture == Screen::connecting) {
            menus->room_request.map = menus->selected().map;
        }
    }
    if (options.play_test) {
        menus->select_drill(*options.play_test);
    } else if (const char* skin = std::getenv("AIMVAL_TEST_PRACTICE_SKIN");
               options.menu_flow && skin && *skin) {
        menus->select_drill("ascent-a-main-attack-pre-aim-easy.json");
    }
    av::RoundPriority priority;
    av::ViewAngles view;
    const unsigned pass_window = options.profile_passes ? 2400u : 240u;
    const bool baseline_enabled = options.latency_report &&
        Options::env_flag_true(std::getenv("AIMVAL_RENDER_BASELINE"));
    if (baseline_enabled && (options.frames < 2 || options.frames > Results::baseline_capacity))
        throw std::runtime_error("AIMVAL_RENDER_BASELINE requires --frames 2..65536");
    Results results(std::max({pass_window, settings.trace_frames}), baseline_enabled);
    results.window = pass_window;
    std::unique_ptr<av::MapGpuProfiler> pass_profiler;
    nlohmann::json live_pass_timings;
    // Render MT visibility stage. Declared before every map so it outlives them; the
    // draw site hands it to the map only while the threaded pipeline is active.
    std::unique_ptr<av::render_mt::RenderJobPool> visibility_jobs;
    if (options.render_mt_request) {
        const auto config = av::render_mt::resolve(*options.render_mt_request, options.threaded,
                                                   render_mt_installed);
        if (av::render_mt::enabled(config.effective, av::render_mt::Stage::visibility)) {
            av::render_mt::JobPoolConfig pool;
            pool.workers = options.render_mt_workers;
            pool.max_tasks = std::max(1u, options.render_mt_workers) * 2;
            pool.min_grain = 256;
            pool.inline_threshold = 512;
            visibility_jobs = std::make_unique<av::render_mt::RenderJobPool>(pool);
            av::log(av::LogLevel::info, std::format("render-mt visibility stage active: workers={}",
                                                    options.render_mt_workers));
        }
    }
    std::unique_ptr<av::StaticMap> map;
    std::string loaded_map;
    std::string expected_drill_map;
    std::optional<FreeCamera> free_camera;
    av::MapEnvironment map_environment;
    av::MapDrawStats map_stats;
    av::SceneTarget scene;
    std::array<unsigned, 2> scene_size{};
    std::shared_ptr<av::Viewmodel> viewmodel;
    struct SlotLoadStatus {
        bool fell_back = false;
        std::string error;
    };
    std::array<std::shared_ptr<av::Viewmodel>, 3> slot_viewmodels;
    std::array<DrillSkin, 3> slot_skins;
    std::array<SlotLoadStatus, 3> slot_load_status;
    std::array<std::string, 3> loaded_slot_weapons;
    struct WeaponPresentation {
        DrillSkin skin;
        SlotLoadStatus status;
        std::shared_ptr<av::Viewmodel> model;
    };
    std::map<std::string, WeaponPresentation, std::less<>> weapon_presentations;
    DrillSkin drill_skin;
    SlotLoadStatus drill_skin_status;
    std::string active_skin;
    std::optional<DrillSession> drill;
    std::shared_ptr<const av::sim::FlashRules> flash_rules;
    // Keep the session's prediction histories off the frame loop's stack.
    std::unique_ptr<OnlineSession> online;
    // Discord Rich Presence: the Application ID comes from AIMVAL_DISCORD_APP_ID or the built in default.
    std::optional<discord::Presence> discord_link;
    std::string discord_key;
    std::int64_t discord_start = 0;
    std::chrono::steady_clock::time_point discord_checked{};
    std::string loaded_online_weapon;
    std::optional<av::sim::DrillBodies> online_bodies;
    std::optional<av::MapCamera> online_wait_camera;
    std::unique_ptr<av::StaticMap> staged_online_map;
    std::optional<MapPose> staged_online_pose;
    std::string staged_online_name;
    std::uint32_t attempted_online_load = 0;
    std::future<RoomConnection> connecting;
    std::future<std::unique_ptr<av::StaticMap>> map_preload;
    std::future<std::shared_ptr<av::net::MovementMap>> terrain_load;
    std::string map_preload_name;
    std::optional<std::uint64_t> connect_started;
    std::future<nlohmann::json> party_request;
    std::future<nlohmann::json> party_heartbeat;
    // In-match all chat runs beside the menu party requests, which only run while a menu is open.
    std::future<nlohmann::json> match_chat_request;
    auto next_match_chat_poll = std::chrono::steady_clock::now();
    bool match_chat_was_open = false;
    // Dev aid for the match chat check: AIMVAL_TEST_MATCH_CHAT sends one line once chat is ready.
    const char* test_match_chat = std::getenv("AIMVAL_TEST_MATCH_CHAT");
    bool test_match_chat_sent = false;
    std::string party_operation;
    bool update_restart_pending = false;
    auto next_party_refresh = std::chrono::steady_clock::now();
    auto next_party_heartbeat = next_party_refresh;
    bool duel_smoke_begin = duel_smoke;
    bool duel_smoke_ready = false;
    std::optional<std::chrono::steady_clock::time_point> duel_smoke_round;
    std::mutex displayed_mutex;
    std::optional<av::net::ShotView> displayed;
    std::optional<DrillAudio> audio;
    // Rope audio edges: attach and detach once per change, slide on a speed scaled cadence.
    bool rope_attached_audio = false;
    double rope_slide_audio = 0, rope_audio_seconds = 0;
    const bool playback = std::getenv("AIMVAL_AUDIO_BUS") ||
        (options.capture && !options.smoke && !options.play_test &&
         !options.menu_capture && !options.menu_flow && !options.latency_report);
    std::optional<DrillDraw> drill_draw;
    std::optional<AgentWorldFx> agent_world_fx;
    bool agent_world_fx_tried = false;
    std::optional<KillBanner> kill_banner;
    const CollectionCatalog catalog = CollectionCatalog::load(av::executable_folder() / "data");
    std::optional<IngameHud> ingame_hud;
    std::optional<av::Crosshair> crosshair;
    auto profile = options.crosshair ? av::read_json(*options.crosshair)
                                      : nlohmann::json::object();
    const auto session_start = av::monotonic_ns();
    if (!options.viewmodel.empty()) {
        const auto root = av::executable_folder();
        const auto pack = viewmodel_pack(root, options.viewmodel);
        viewmodel = std::make_shared<av::Viewmodel>(renderer.device(), pack, root, pack.stem().string());
    }
    if (options.map_mode == MapMode::free_camera) {
        const auto root = av::executable_folder();
        const auto data = root / "data";
        const auto pose = map_poses(data, options.map, settings.fov_16_9).front();
        map = std::make_unique<av::StaticMap>(renderer.device(), map_pack(root, options.map),
                                              map_sky(root, options.map));
        loaded_map.clear();
        for (const wchar_t ch : options.map) loaded_map.push_back(static_cast<char>(ch));
        free_camera.emplace(data, binds, pose.camera);
        map_environment = pose.environment;
        constexpr double degrees = 180 / std::numbers::pi;
        view.yaw = pose.camera.yaw * degrees;
        view.pitch = pose.camera.pitch * degrees;
    }
    if (options.crosshair || map || viewmodel) {
        crosshair.emplace(renderer.device(), av::executable_folder(),
                          menus || av::sniper_scope(options.viewmodel));
    }

    const auto marker = [&](Frame& frame, FrameStep step, LatencyMarker name) {
        frame.trace.record(step);
        latency.mark(frame.id, name);
    };
    const auto test_signal = [&](const char* stage) {
        auto path = *options.output;
        path.replace_extension(stage);
        std::ofstream signal(path);
        signal << stage << '\n';
        if (!signal) {
            throw std::runtime_error("Cannot write play test stage");
        }
    };
    const auto write_play_ready_signal = [&](std::string_view map_name, unsigned drawn_batches,
                                             std::uint64_t presented_frames, double drill_seconds) {
        if (!options.output) return;
        auto path = *options.output;
        path.replace_extension("playing");
        const nlohmann::json payload{
            {"stage", "playing"},
            {"pid", static_cast<std::uint64_t>(GetCurrentProcessId())},
            {"map", map_name},
            {"drawn", drawn_batches},
            {"frames", presented_frames},
            {"drill_seconds", drill_seconds},
        };
        std::ofstream signal(path);
        signal << payload.dump() << '\n';
        if (!signal) {
            throw std::runtime_error("Cannot write play ready signal");
        }
    };
    const bool drill_idle_test = options.drill_idle_measurement();
    bool signaled_play = false, signaled_hit = false, signaled_impact = false;
    bool signaled_flash = false, signaled_kill = false;
    bool signaled_spray_mid = false, signaled_spray_end = false, signaled_ads_equip = false;
    bool signaled_hit_before = false, signaled_hit_peak = false;
    const bool spray_capture = std::getenv("AIMVAL_TEST_SPRAY") != nullptr;
    const bool melee_test = solo && options.output && !options.capture &&
        std::getenv("AIMVAL_TEST_MELEE");
    // AIMVAL_TEST_KILLBANNER=<kills>: scripted multikill, one kill per second from second 1,
    // the last one a headshot. Signals kb1..kbN half a second into each banner.
    const unsigned banner_test_kills = [] {
        const char* value = std::getenv("AIMVAL_TEST_KILLBANNER");
        return value ? static_cast<unsigned>(std::clamp(std::atoi(value), 0, 9)) : 0u;
    }();
    unsigned banner_test_signaled = 0;
    unsigned peak_visible_bots = 0;
    std::optional<double> capture_started;
    bool captured = false;
    int buy_menu_frames = 0;
    std::atomic_bool death_captured = false;
    nlohmann::json duel_smoke_image;
    // Diagnostic: AIMVAL_SMOKE_LOG=1 writes smoke-log.txt next to the executable (scene smoke age and phase).
    std::unique_ptr<std::FILE, decltype(&std::fclose)> smoke_log(
        std::getenv("AIMVAL_SMOKE_LOG")
            ? std::fopen((av::executable_folder() / "smoke-log.txt").string().c_str(), "w") : nullptr,
        &std::fclose);
    std::optional<std::filesystem::path> arena_shot_dir;
    if (const char* folder = std::getenv("AIMVAL_TEST_ARENA_SHOT"); folder && *folder)
        arena_shot_dir = std::filesystem::path(folder);
    std::atomic_bool arena_waiting_shot{}, arena_paired_shot{};
    std::atomic_bool arena_roster_shot{}, arena_observer_shot{};
    const bool capture_watch = arena_shot_dir && std::getenv("AIMVAL_TEST_ARENA_WATCH");
    unsigned arena_shot_frames = 0;
    RenderStageTracker stage_tracker;

    // Dev aids for near camera checks (docs/NEAR_CAMERA_FLICKER_SPEC.md): AIMVAL_CAMERA_TRACE
    // logs the rendered camera per frame as CSV, and AIMVAL_FRAME_DUMP saves each frame of an
    // --auto-walk as a numbered PNG in that folder. Dumping steps the session a fixed 1/60 s per
    // frame, so two runs walk the same path and their frames compare pixel for pixel.
    std::optional<std::filesystem::path> frame_dump;
#ifdef AIMVAL_FRAME_WARP
    const char* benchmark_mode = std::getenv("AIMVAL_FRAME_WARP_BENCH");
    const bool warp_benchmark = benchmark_mode && free_camera && options.latency_report &&
                                !options.threaded && options.frames > 30;
    const bool benchmark_warp = warp_benchmark && std::string_view(benchmark_mode) == "warp";
    const bool benchmark_source = warp_benchmark && std::string_view(benchmark_mode) == "source";
    const float benchmark_yaw = free_camera ? free_camera->camera().yaw : 0;
    std::vector<double> benchmark_submit_ms;
    std::vector<double> benchmark_camera_offsets(warp_benchmark ? options.frames + 1ULL : 0);
    unsigned benchmark_warped{};
#else
    constexpr bool warp_benchmark = false;
#endif
    if (const char* dir = std::getenv("AIMVAL_FRAME_DUMP");
        dir && *dir && (options.auto_walk || warp_benchmark)) {
        frame_dump = std::filesystem::path(dir);
        std::filesystem::create_directories(*frame_dump);
    }
    // Dev aid for the hit shape fix: write the opponent's shapes beside each dumped frame, so an
    // offline overlay can draw them over the 3P model without the dev tools build.
    std::optional<std::filesystem::path> shape_dump_dir;
    if (const char* dir = std::getenv("AIMVAL_TEST_SHAPE_DUMP"); dir && *dir && frame_dump) {
        shape_dump_dir = std::filesystem::path(dir);
        std::filesystem::create_directories(*shape_dump_dir);
    }
    const std::string shape_label = [] {
        const char* value = std::getenv("AIMVAL_TEST_SHAPE_LABEL");
        return value ? std::string(value) : std::string{};
    }();
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> camera_trace(nullptr, &std::fclose);
    if (const char* trace = std::getenv("AIMVAL_CAMERA_TRACE"); trace && *trace) {
        const auto file = std::string_view(trace) == "1"
            ? av::executable_folder() / "camera-trace.csv" : std::filesystem::path(trace);
        camera_trace.reset(_wfopen(file.c_str(), L"w"));
        if (!camera_trace) throw std::runtime_error("Cannot open AIMVAL_CAMERA_TRACE");
        std::fputs("frame,seconds,alpha,walking,x,y,z,yaw,pitch,agent,ax,ay,az\n", camera_trace.get());
    }
    const auto trace_start_ns = av::monotonic_ns();
    // AIMVAL_FRAME_DUMP_FPS sets the fixed step of a dump, so a high fps capture is possible.
    const double dump_step = [] {
        const char* fps = std::getenv("AIMVAL_FRAME_DUMP_FPS");
        const double value = fps ? std::atof(fps) : 0;
        return value >= 30 && value <= 1000 ? 1.0 / value : 1.0 / 60;
    }();
    std::optional<std::uint64_t> walk_clock_ns;
    double walk_age = -1;
    unsigned dumped_frames = 0;
    bool walking = false;

    // Black bars: the game frame (world and HUD) as its own texture, placed between the bars.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> frame_texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> frame_view;
    UINT frame_texture_w{}, frame_texture_h{};
#ifdef AIMVAL_FRAME_WARP
    FrameWarp frame_warp;
    av::InputSample late_input;
#endif
    const auto draw = [&](Frame& frame) {
        if (baseline_enabled && frame.baseline_enqueued_ns)
            frame.baseline.queue_wait_ns = av::monotonic_ns() - frame.baseline_enqueued_ns;
        if (options.threaded) {
            BaselineScope sample(baseline_enabled ? &frame.baseline.dxgi_wait_ns : nullptr);
            stage_tracker.set(RenderStage::wait_latency, frame.id);
            AV_TRACY_ZONE("Render::wait_for_frame");
            renderer.wait_for_frame();
        }
        const bool match_overlay_visible = menus && menus->match_overlay_visible();
        const bool buy_menu_visible = menus && menus->buy_menu_visible();
        // openVaim BiMsX6Xn.js r_ = zb(window aspect, resolution aspect, aspectMethod,
        // screenScaling) with the Hwnlm6zD.js game shell: the round draws into a game frame
        // with black bars around it, and VALORANT stretch narrows the back buffer.
        static const PlayerSettings default_settings{};
        const PlayerSettings& draw_settings = menus ? menus->settings() : default_settings;
        const auto client = renderer.client_size();
        const double window_aspect = client.cx > 0 && client.cy > 0
            ? double(client.cx) / client.cy : screen_aspect_16_9;
        const bool fixed_resolution = draw_settings.resolution_width && draw_settings.resolution_height;
        const bool shaped = menus && !options.stretched && !options.shot_size && !options.menu_size;
        const auto screen = shaped
            ? screen_layout(window_aspect, fixed_resolution
                ? double(draw_settings.resolution_width) / draw_settings.resolution_height
                : window_aspect, draw_settings.aspect_method, draw_settings.screen_scaling)
            : options.stretched ? ScreenLayout{1., 1., 4. / 3., .75, 1.} : ScreenLayout{};
        // The in-round menus take window mouse coordinates, so they show unstretched.
        const bool menu_over = match_overlay_visible || buy_menu_visible || frame.combat_report;
        renderer.set_width_scale(shaped && !menu_over ? applied_hud_stretch(screen) : 1.);
        stage_tracker.set(RenderStage::resize, frame.id);
        {
            AV_TRACY_ZONE("Render::resize");
            if (!renderer.resize()) {
                return;
            }
        }
        // Do not reveal the map until the server has every player's map-ready acknowledgement.
        if (online && menus && !frame.room_ready) {
            AV_TRACY_ZONE("Render::connecting_ui");
            stage_tracker.set(RenderStage::ui, frame.id);
            menus->draw_connecting(renderer);
            return;
        }
        stage_tracker.set(RenderStage::render, frame.id);
        marker(frame, FrameStep::render_submit_start, LatencyMarker::render_submit_start);
        frame.trace.record(FrameStep::render);
        {
            AV_TRACY_ZONE("Render::frame");
        const bool profile_gpu = map &&
            (options.profile_passes || (menus && menus->settings().profile_passes));
        if (profile_gpu && !pass_profiler) {
            pass_profiler = std::make_unique<av::MapGpuProfiler>(renderer.device(), 8, pass_window);
            pass_profiler->set_detail(options.profile_passes);
        } else if (!profile_gpu) {
            pass_profiler.reset();
        }
        // The frame loop owns the profiler frame so its span covers the whole GPU frame.
        const bool profiling = pass_profiler && pass_profiler->begin_frame(renderer.context());
        const auto gpu_pass = [&](av::MapPass pass) {
            if (profiling) pass_profiler->begin_pass(renderer.context(), pass);
        };
        const auto gpu_pass_end = [&] {
            if (profiling) pass_profiler->end_pass(renderer.context());
        };
        auto video = options.map_video;
        auto agent_shadow_mode = av::AgentShadowMode::blob;
        const int aa = menus ? menus->settings().anti_aliasing : options.anti_aliasing.value_or(0);
        const auto split_effect = menus
            ? video_split_effect(video_split_settings(menus->settings()))
            : VideoSplitEffect{};
        if (menus) {
            video.samples = av::aa_samples(aa);
            video.anisotropy = menus->settings().anisotropic_filtering;
            if constexpr (!legacy_video_controls_enabled) {
                video.valorant_lighting = true;
                video.skybox = true;
                video.shadows = false;
                video.shadow_cascades = false;
                video.ssao = false;
                video.map_vfx = true;
                video.map_vfx_density = 1.f;
                video.point_lamps = 10;
                video.spot_lamps = 4;
                video.flat_textures = false;
                video.map_culling = true;
                agent_shadow_mode = av::AgentShadowMode::off;
            } else {
                video.valorant_lighting |= menus->settings().valorant_lighting;
                video.skybox = video.skybox && menus->settings().skybox;
                video.shadows &= split_effect.sun_shadows;
                video.shadow_cascades &= menus->settings().shadow_cascades;
                video.ssao &= menus->settings().ssao;
                video.map_vfx &= menus->settings().map_vfx;
                video.map_vfx_density = menus->settings().map_vfx_density;
                video.point_lamps = split_effect.point_lamps;
                video.spot_lamps = split_effect.spot_lamps;
                video.flat_textures = split_effect.flat_textures;
                video.map_culling = split_effect.map_culling;
                agent_shadow_mode = static_cast<av::AgentShadowMode>(
                    std::clamp(menus->settings().agent_shadows, 0, 1));
            }
        }
        auto layout = render_scale_layout(renderer.width(), renderer.height(),
            menus ? menus->settings().render_scale : render_scale_default);
        // The game frame in the back buffer (the rest is black bars) and the 3D size: the frame
        // times the render scale, or the chosen resolution's height, at the camera aspect.
        const float frame_w = std::max(1.f, std::round(float(renderer.width() * screen.width)));
        const float frame_h = std::max(1.f, std::round(float(renderer.height() * screen.height)));
        const D3D11_VIEWPORT game_frame{std::floor((renderer.width() - frame_w) / 2),
                                        std::floor((renderer.height() - frame_h) / 2),
                                        frame_w, frame_h, 0, 1};
        if (shaped) {
            const double scene_h = fixed_resolution
                ? draw_settings.resolution_height * screen.height
                : frame_h * clamp_render_scale(draw_settings.render_scale);
            layout.scene_height = std::max(1u, unsigned(std::lround(scene_h)));
            layout.scene_width = std::max(1u, unsigned(std::lround(scene_h * screen.camera_aspect)));
        }
        // port: app/site/next/js/Dc2Dm9E6.js:2 (renderSize) @91eb5be. The 3D
        // scene draws at the scaled size and finish upscales it to the full back
        // buffer, so the HUD, crosshair and menus below stay at native size.
        scene.reset(renderer.device(), layout.scene_width, layout.scene_height, video.samples, aa == 1);
        video.samples = 1;
        const av::agents::GroundShadows* agent_shadows = nullptr;
        {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.prepare_ns : nullptr);
            AV_TRACY_ZONE("Render::prepare");
            if (drill_draw) {
                const auto effective_agent_shadows = (menus && !legacy_video_controls_enabled)
                    ? agent_shadow_mode
                    : options.agent_shadows.value_or(agent_shadow_mode);
                agent_shadows = &drill_draw->prepare_agent_shadows(renderer.context(),
                    effective_agent_shadows, frame.agents, frame.map_camera);
            }
            if (drill_draw) {
                drill_draw->set_blood_anchors(frame.blood_anchors);
            }
            std::optional<std::array<float, 3>> muzzle_view;
            if (frame.viewmodel && frame.hud.scope == 0) {
                frame.viewmodel->prepare(frame.weapon);
                muzzle_view = frame.viewmodel->muzzle_view_position();
            }
            if (drill_draw && !frame.tracers.empty()) {
                drill_draw->resolve_tracers(frame.tracers, frame.map_camera,
                                            frame.weapon.fov_horizontal, muzzle_view);
            }
        }
        if (drill && drill_draw && !agent_world_fx_tried) {
            agent_world_fx_tried = true;
            try {
                agent_world_fx.emplace(renderer.device(), av::executable_folder());
            } catch (const std::exception& e) {
                av::log(av::LogLevel::warning, std::string("agent world fx off: ") + e.what());
            }
        }
        auto& orbs = frame.abilities.iso.orbs;
        if (!agent_world_fx) {
            std::erase_if(orbs, [&](const auto& orb) { return orb.until <= frame.drill_tick; });
        }
        const float background[] = {0.035f, 0.047f, 0.060f, 1.0f};
        const auto draw_shapes = [&](ID3D11RenderTargetView* target,
                                     ID3D11DepthStencilView* depth, unsigned w, unsigned h) {
            scene_size = {w, h};
            static const av::sim::FlashRules empty_flash;
            drill_draw->draw(renderer.context(), target, depth, w, h, frame.map_camera,
                             map_environment,
                             drill ? drill->render_blocks() : std::span<const av::sim::Triangle>{},
                             frame.shapes,
                             frame.drill_seconds, frame.agents, frame.tracers, frame.decals,
                             frame.flash_throws,
                             frame.flash_rules ? *frame.flash_rules : empty_flash, frame.blind,
                             frame.bursts, video.anisotropy, video.ssao, map != nullptr,
                             frame.blood_impacts, frame.effects_epoch,
                             {}, 0, frame.clouds,
                             agent_world_fx ? std::span<const av::sim::IsoOrb>{} : std::span<const av::sim::IsoOrb>{orbs},
                             frame.agent_seconds, frame.ropes);
            // Reyna, Iso and Raze ability effects and the Counter Raze rocket, from the openVaim port.
            if (drill && agent_world_fx) {
                agent_world_fx->draw(renderer.context(), target,
                                     depth ? depth : drill_draw->arena_depth(), w, h,
                                     frame.map_camera, frame.drill_seconds,
                                     frame.drill_tick, frame.abilities, frame.living_bots,
                                     &frame.special);
            }
        };
        {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.scene_ns : nullptr);
            AV_TRACY_ZONE("Render::scene");
            if (map) {
                const bool use_pvs = (menus && !legacy_video_controls_enabled)
                    ? true : (options.pvs && video.map_culling);
                // Training arenas have no lightmap. Their fixed shadow maps are cached after the first draw.
                if (menus && !legacy_video_controls_enabled && !map->has_lightmaps()) {
                    video.shadows = options.map_video.shadows;
                }
                if (drill) map->set_doors(map_door_transforms(drill->map_doors()));
                else if (online) map->set_doors(map_door_transforms(online->map_doors()));
                map->set_render_jobs(options.threaded ? visibility_jobs.get() : nullptr);
                map_stats = map->draw(renderer.context(), scene.target(), layout.scene_width,
                                       layout.scene_height, frame.map_camera, map_environment,
                                       video, use_pvs, -1,
                                       drill_draw ? av::MapOpaquePass(draw_shapes) : av::MapOpaquePass{},
                                       agent_shadows, pass_profiler.get());
            } else if (drill_draw) {
                renderer.clear(background);
                renderer.context()->ClearRenderTargetView(scene.target(), background);
                draw_shapes(scene.target(), nullptr, layout.scene_width, layout.scene_height);
            } else {
                renderer.clear(background);
                renderer.context()->ClearRenderTargetView(scene.target(), background);
                renderer.draw_reference(frame.yaw, frame.pitch, settings.fov_16_9, scene.target(),
                                        layout.scene_width, layout.scene_height);
            }
            // Flash particles before the gun, skipping the ones behind walls (web Lm.apply).
            if (drill && drill_draw && frame.flash_rules && !frame.flash_throws.empty()) {
                drill_draw->draw_flash_particles(
                    renderer.context(), scene.target(), layout.scene_width, layout.scene_height,
                    frame.map_camera, frame.drill_seconds, frame.flash_throws, *frame.flash_rules,
                    frame.nearsight, [&](av::sim::Vec3 from, av::sim::Vec3 to) {
                        return drill->flash_blocked(from, to);
                    });
            }
        }
#ifdef AIMVAL_FRAME_WARP
        if (benchmark_warp) {
            auto target = frame.map_camera;
            target.yaw += 0.035f;
            frame.benchmark_sample_ns = av::monotonic_ns();
            if (!frame_warp.ready(renderer.device()) ||
                !frame_warp.apply(renderer.context(), scene.target(), map->world_depth(),
                                  frame.map_camera, target)) {
                throw std::runtime_error("Frame Warp benchmark: " + frame_warp.error());
            }
            ++benchmark_warped;
        } else if (map && scene.samples() == 1 && frame.frame_warp_sensitivity != 0 && !menu_over &&
            !frame.observing && !frame.death_age && frame.fade == 0 && window.focused() &&
            frame_warp.ready(renderer.device())) {
            late_input = input.drain(true);
            if (late_input.dx || late_input.dy) {
                constexpr double radians = std::numbers::pi / 180;
                av::ViewAngles late_view;
                late_view.yaw = frame.map_camera.yaw / radians;
                late_view.pitch = frame.map_camera.pitch / radians;
                late_view.apply_look(late_input, frame.frame_warp_sensitivity,
                                     settings.pitch_limit, 1, frame.frame_warp_invert);
                auto target = frame.map_camera;
                target.yaw = static_cast<float>(late_view.yaw * radians);
                target.pitch = static_cast<float>(late_view.pitch * radians);
                frame_warp.apply(renderer.context(), scene.target(), map->world_depth(),
                                 frame.map_camera, target);
            }
        }
#endif
        if (frame.viewmodel && frame.hud.scope == 0) {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.viewmodel_ns : nullptr);
            AV_TRACY_ZONE("Render::viewmodel");
            gpu_pass(av::MapPass::viewmodel);
            auto weapon = frame.weapon;
            weapon.world_camera = frame.map_camera;
            weapon.anisotropy = video.anisotropy;
            weapon.valorant_lighting = video.valorant_lighting;
            if (map && video.valorant_lighting) {
                weapon.map_lighting = map->viewmodel_lighting(frame.map_camera, map_environment, video);
            }
            frame.viewmodel->draw(renderer.context(), scene.target(), layout.scene_width,
                                  layout.scene_height, weapon);
            gpu_pass_end();
        }
        // Black bars: the world and the HUD draw into the game frame only, which is then
        // placed between the bars; the window keeps the menus and the performance counter.
        const bool barred = game_frame.Width < float(renderer.width()) ||
                            game_frame.Height < float(renderer.height());
        ID3D11RenderTargetView* hud_target = renderer.target();
        unsigned hud_w = renderer.width(), hud_h = renderer.height();
        {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.finish_ns : nullptr);
            AV_TRACY_ZONE("Render::finish");
            gpu_pass(av::MapPass::finish);
        if (barred) {
            const auto fw = static_cast<UINT>(game_frame.Width);
            const auto fh = static_cast<UINT>(game_frame.Height);
            if (!frame_view || frame_texture_w != fw || frame_texture_h != fh) {
                frame_view.Reset();
                frame_texture.Reset();
                const D3D11_TEXTURE2D_DESC desc{fw, fh, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
                if (FAILED(renderer.device()->CreateTexture2D(&desc, nullptr, &frame_texture)) ||
                    FAILED(renderer.device()->CreateRenderTargetView(frame_texture.Get(), nullptr,
                                                                     &frame_view))) {
                    throw std::runtime_error("Create game frame texture");
                }
                frame_texture_w = fw;
                frame_texture_h = fh;
            }
            hud_target = frame_view.Get();
            hud_w = fw;
            hud_h = fh;
        }
            scene.finish(renderer.context(), hud_target, frame.fade);
            gpu_pass_end();
        }
        {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.ui_ns : nullptr);
            AV_TRACY_ZONE("Render::ui");
            gpu_pass(av::MapPass::ui);
        stage_tracker.set(RenderStage::ui, frame.id);
        // Whiteout covers the scene and viewmodel. The HUD stays legible above it.
        if (drill_draw && frame.flash_rules && !frame.combat_report && frame.fade == 0 &&
            frame.blind.from >= 0) {
            const double age = frame.drill_seconds - frame.blind.from;
            if (age >= 0 && age < frame.blind.seconds + .05) {
                drill_draw->draw_blind(renderer.context(), hud_target, hud_w, hud_h,
                                       frame.map_camera, frame.blind, frame.drill_seconds);
            }
        }
        if (crosshair && !frame.combat_report && frame.fade == 0) {
            auto hud = frame.hud;
            hud.stretch = static_cast<float>(screen.stretch_x);
            hud.movement_error_px *= hud_h;
            hud.firing_error_px *= hud_h;
            crosshair->draw(renderer.context(), hud_target, hud_w, hud_h,
                            frame.observed_profile ? *frame.observed_profile : profile, hud);
        }
        if (ingame_hud && frame.ingame_hud.active && frame.fade < 1) {
            ingame_hud->draw(renderer.context(), hud_target, hud_w, hud_h, frame.ingame_hud);
        }
        // The kill banner and the combat report never show together, so the banner draws
        // first and stays inside the game frame.
        if (kill_banner && frame.kill_banner && !frame.combat_report && frame.fade < 1) {
            kill_banner->draw(renderer.context(), hud_target, hud_w, hud_h, frame.kills,
                              frame.drill_seconds, frame.kill_skin);
        }
        if (barred) {
            const float black[]{0, 0, 0, 1};
            renderer.context()->ClearRenderTargetView(renderer.target(), black);
            Microsoft::WRL::ComPtr<ID3D11Resource> back;
            renderer.target()->GetResource(&back);
            renderer.context()->CopySubresourceRegion(back.Get(), 0,
                static_cast<UINT>(game_frame.TopLeftX), static_cast<UINT>(game_frame.TopLeftY), 0,
                frame_texture.Get(), 0, nullptr);
            ID3D11RenderTargetView* window_target = renderer.target();
            renderer.context()->OMSetRenderTargets(1, &window_target, nullptr);
        }
        if (frame.combat_report && frame.fade < 1 && !match_overlay_visible && !buy_menu_visible) {
            menus->draw_combat_report(renderer, *frame.combat_report, 1 - frame.fade);
        } else if (!frame.room_status.empty() && frame.fade < 1 && !match_overlay_visible && !buy_menu_visible) {
            menus->draw_online_hud(renderer, frame.room_status);
        }
        // S42 performance counter: player choice, shown only while a round runs.
        const int frame_meter = menus ? menus->settings().performance_counter : 1;
        overlay.draw(renderer, latency, results.last_frame_ms, frame.dx, frame.dy,
                     frame.network_stats, frame.damage_indicator, frame_meter,
                     frame.ingame_hud.active, pass_profiler ? &live_pass_timings : nullptr);
            if (match_overlay_visible) {
                menus->draw_match_overlay(renderer, settings.fov_16_9, latency.available());
            } else if (buy_menu_visible) {
                menus->draw_buy_menu(renderer, settings.fov_16_9, latency.available());
            }
        }
        if (options.death_shot && !death_captured && frame.death_age) {
            if (std::getenv("AIMVAL_TEST_DEATH_SEQ")) {
                static int seq_index = 0;
                constexpr std::array<double, 2> seq_ages{0.2, 0.6};
                if (seq_index < 2 && *frame.death_age >= seq_ages[seq_index]) {
                    auto seq_path = *options.death_shot;
                    seq_path.replace_filename(seq_path.stem().wstring() + L"-" +
                        std::to_wstring(seq_index) + seq_path.extension().wstring());
                    auto temporary = seq_path;
                    temporary += L".tmp";
                    save_render_target_png(temporary, renderer.device(), renderer.context(), renderer.target());
                    std::filesystem::rename(temporary, seq_path);
                    ++seq_index;
                }
            }
            if (*frame.death_age >= options.weapon_view.seconds) {
                auto temporary = *options.death_shot;
                temporary += L".tmp";
                save_render_target_png(temporary, renderer.device(), renderer.context(), renderer.target());
                std::filesystem::rename(temporary, *options.death_shot);
                death_captured = true;
            }
        }
        if (frame.log_smoke) {
            std::fputs(frame.smoke_text.c_str(), smoke_log.get());
            std::fflush(smoke_log.get());
        }
        if (solo && options.output && !captured && frame.room_ready && frame.network_stats.rtt_ms
            && (!options.buy_menu || (buy_menu_visible && ++buy_menu_frames > 4))) {
            const bool knife_kill = melee_test && std::ranges::any_of(frame.ingame_hud.killfeed,
                [](const auto& row) {
                    return row.weapon == "melee" && row.killer_side == KillFeedSide::self;
                });
            if (!capture_started && (!melee_test || knife_kill)) capture_started = frame.drill_seconds;
            if (capture_started && frame.drill_seconds - *capture_started >= options.weapon_view.seconds) {
                auto temporary = *options.output;
                temporary += L".tmp";
                save_render_target_png(temporary, renderer.device(), renderer.context(), renderer.target());
                std::filesystem::rename(temporary, *options.output);
                captured = true;
                if (smoke_log) {
                    std::fprintf(smoke_log.get(), "CAPTURE\n%s", frame.smoke_text.c_str());
                    std::fflush(smoke_log.get());
                }
            }
        }
        if (frame.dump_index && frame_dump) {
            char name[32];
            std::snprintf(name, sizeof name, "frame_%05u.png", *frame.dump_index);
            save_render_target_png(*frame_dump / name, renderer.device(), renderer.context(),
                                   renderer.target());
            if (shape_dump_dir && !frame.test_shapes.empty()) {
                nlohmann::json doc;
                doc["label"] = shape_label;
                doc["width"] = renderer.width();
                doc["height"] = renderer.height();
                doc["eye"] = {frame.map_camera.eye[0], frame.map_camera.eye[1],
                              frame.map_camera.eye[2]};
                doc["yaw"] = frame.map_camera.yaw;
                doc["pitch"] = frame.map_camera.pitch;
                doc["fov"] = frame.map_camera.fov_16_9;
                const auto shape_json = [](std::span<const av::sim::HitShape> shapes) {
                    nlohmann::json list = nlohmann::json::array();
                    for (const auto& shape : shapes) {
                        const auto& c = shape.center;
                        const auto& q = shape.orientation;
                        list.push_back({
                            {"kind", int(shape.kind)},
                            {"zone", int(shape.zone)},
                            {"center", {c.x, c.y, c.z}},
                            {"rotation", {q.w, q.x, q.y, q.z}},
                            {"radius", shape.radius},
                            {"halfLength", shape.halfLength},
                            {"half", {shape.halfExtents.x, shape.halfExtents.y,
                                      shape.halfExtents.z}},
                        });
                    }
                    return list;
                };
                doc["shapes"] = shape_json(frame.test_shapes);
                doc["static"] = shape_json(frame.test_static_shapes);
                char jsonName[32];
                std::snprintf(jsonName, sizeof jsonName, "frame_%05u.json", *frame.dump_index);
                std::ofstream json(*shape_dump_dir / jsonName);
                json << doc;
            }
        }
        // Dev aid: AIMVAL_TEST_MATCH_CHAT_SHOT=<png> saves the frame once another player's
        // match chat line is on the HUD.
        static const char* match_chat_shot = std::getenv("AIMVAL_TEST_MATCH_CHAT_SHOT");
        static bool match_chat_shot_saved = false;
        if (match_chat_shot && !match_chat_shot_saved && frame.ingame_hud.active &&
            std::ranges::any_of(frame.ingame_hud.chat, [](const ChatHudLine& line) { return !line.you; })) {
            const std::filesystem::path output = match_chat_shot;
            auto temporary = output;
            temporary += L".tmp";
            save_render_target_png(temporary, renderer.device(), renderer.context(), renderer.target());
            std::filesystem::rename(temporary, output);
            match_chat_shot_saved = true;
        }
        if (frame.duel_smoke_tick && duel_smoke_image.is_null()) {
            const auto output = av::executable_folder() / "duel-smoke.png";
            auto temporary = output;
            temporary += L".tmp";
            save_render_target_png(temporary, renderer.device(), renderer.context(), renderer.target());
            std::filesystem::rename(temporary, output);
            duel_smoke_image = {{"file", output.filename().string()}, {"phase", "fight"},
                                {"tick", *frame.duel_smoke_tick},
                                {"width", renderer.width()}, {"height", renderer.height()}};
        }
        // Dev aid for arena captures: AIMVAL_TEST_ARENA_SHOT=<folder> saves waiting.png once
        // the arena reports no opponent and paired.png once a Duel fight with one is running.
        if (arena_shot_dir && frame.room_ready && frame.fade == 0) {
            const bool waiting = frame.arenaWaiting && !frame.observing;
            const bool roster = !frame.ingame_hud.scoreboard.empty();
            const bool fighting = !waiting && frame.arenaFighting;
            auto& taken = roster ? arena_roster_shot : frame.observing ? arena_observer_shot :
                waiting ? arena_waiting_shot : arena_paired_shot;
            if ((waiting || fighting || frame.observing || roster) && !taken && ++arena_shot_frames > 90) {
                const auto output = *arena_shot_dir / (roster ? "roster.png" : frame.observing ?
                    "observer.png" : waiting ? "waiting.png" : "paired.png");
                auto temporary = output;
                temporary += ".tmp";
                save_render_target_png(temporary, renderer.device(), renderer.context(),
                                       renderer.target());
                std::filesystem::rename(temporary, output);
                taken = true;
                arena_shot_frames = 0;
            }
            if (!waiting && !fighting && !frame.observing && !roster) arena_shot_frames = 0;
        }
        if (profiling) {
            pass_profiler->end_pass(renderer.context());
            pass_profiler->end_frame(renderer.context());
        }
        if (pass_profiler) {
            pass_profiler->collect(renderer.context(), false);
            if (results.frames % 30 == 0) live_pass_timings = pass_timings(*pass_profiler, results);
        }
        } // Render::frame
        marker(frame, FrameStep::render_submit_end, LatencyMarker::render_submit_end);
        marker(frame, FrameStep::present_start, LatencyMarker::present_start);
        frame.trace.record(FrameStep::present);
        stage_tracker.set(RenderStage::present, frame.id);
#ifdef AIMVAL_FRAME_WARP
        if (warp_benchmark && frame.id > 30 && !frame_dump) {
            benchmark_submit_ms.push_back((av::monotonic_ns() - frame.benchmark_sample_ns) / 1e6);
            if (frame.id < benchmark_camera_offsets.size()) {
                benchmark_camera_offsets[frame.id] =
                    (frame.benchmark_sample_ns - frame.benchmark_sim_start_ns) / 1e6;
            }
        }
#endif
        bool visible = false;
        {
            AV_TRACY_ZONE("Render::present");
            visible = renderer.present(options.vsync);
        }
        stage_tracker.set(RenderStage::post_present, frame.id);
        marker(frame, FrameStep::present_end, LatencyMarker::present_end);
        const auto baseline_post_start = baseline_enabled ? av::monotonic_ns() : 0;
        if (visible && !frame.room_status.empty()) {
            std::scoped_lock lock(displayed_mutex);
            displayed = frame.remote_view;
        }
        if (visible) {
            if (frame.buy_requested_at && frame.viewmodel) {
                av::log(av::LogLevel::info, std::format("Buy viewmodel presented after {:.1f} ms",
                    (av::monotonic_ns() - frame.buy_requested_at) / 1e6));
            }
            peak_visible_bots = std::max(peak_visible_bots, frame.visible_bots);
            results.add(frame.id, frame.trace, options.threaded,
                        options.smoke || options.latency_report || options.play_test,
                        pass_profiler != nullptr);
            if (drill_idle_test && !signaled_play && map && !loaded_map.empty() &&
                loaded_map == expected_drill_map && map_stats.drawn > 0 &&
                results.frames > 0) {
                signaled_play = true;
                write_play_ready_signal(loaded_map, map_stats.drawn, results.frames,
                                        frame.drill_seconds);
            }
            if (options.play_test && !options.smoke && !drill_idle_test) {
                if (!signaled_impact && !frame.decals.empty() && !frame.tracers.empty()) {
                    signaled_impact = true;
                    test_signal("impact");
                    Sleep(250); // Keep the tracer visible for the external capture.
                }
                if (banner_test_kills && banner_test_signaled < banner_test_kills &&
                    frame.drill_seconds >= 1.5 + banner_test_signaled) {
                    const auto stage = "kb" + std::to_string(++banner_test_signaled);
                    test_signal(stage.c_str());
                    Sleep(250); // Hold the banner frame for the external window capture.
                }
                if (spray_capture && !signaled_ads_equip && frame.drill_seconds >= 0.9) {
                    signaled_ads_equip = true;
                    test_signal("adsequip");
                    Sleep(250); // ADS pressed at 0.3 s, so this frame is mid draw clip.
                }
                if (spray_capture && !signaled_spray_mid && frame.script_shots >= 8) {
                    signaled_spray_mid = true;
                    test_signal("spray8");
                    Sleep(250); // Mid spray viewmodel pop for the external window capture.
                }
                if (spray_capture && !signaled_spray_end &&
                    frame.script_shots >= DrillSession::spray_shots && !frame.tracers.empty()) {
                    signaled_spray_end = true;
                    test_signal("spray");
                    Sleep(250); // Final tracers and holes for the external window capture.
                }
                if (!signaled_hit_before && frame.hit_roll_stage == 1) {
                    signaled_hit_before = true;
                    test_signal("hitbefore");
                    Sleep(250); // Camera still before the victim hit roll.
                }
                if (!signaled_hit_peak && frame.hit_roll_stage == 2) {
                    signaled_hit_peak = true;
                    test_signal("hitpeak");
                    Sleep(250); // The roll is held at its peak, so the window capture sees it.
                }
                if (!signaled_flash && frame.flash_rules && frame.blind.seconds > .05
                    && frame.blind.active(frame.drill_seconds)) {
                    signaled_flash = true;
                    test_signal("flash");
                    Sleep(250); // Hold the whiteout for the external window capture.
                }
                if (!signaled_play && frame.script_target && frame.weapon.seconds >= .7f) {
                    signaled_play = true;
                    test_signal("playing");
                }
                if (!signaled_hit && frame.hud.hit) {
                    signaled_hit = true;
                    test_signal("hit");
                    Sleep(250); // Hold the presented frame for the external window capture.
                }
                if (!signaled_kill && !frame.kills.empty() && frame.kill_banner) {
                    signaled_kill = true;
                    test_signal("kill");
                    Sleep(250);
                }
            }
        }
        if (baseline_enabled) {
            frame.baseline.post_present_ns = av::monotonic_ns() - baseline_post_start;
            if (map) frame.baseline.visible_batches = map_stats.drawn;
            results.capture_baseline(frame.id, frame.trace, frame.baseline, options.threaded, visible);
        }
        if (options.threaded) {
            AV_TRACY_FRAME_MARK_NAMED("Render");
        }
    };

    std::optional<RenderThread<Frame>> render_thread;
    const auto start_render_thread = [&](std::uint64_t previous) {
        render_thread.emplace(settings.lag, draw, previous, &window, &stage_tracker);
    };
    if (options.threaded && !menus) {
        start_render_thread(0);
    }
    const auto root = av::executable_folder();
    const PlayerSettings default_player;
    const auto player_settings = [&]() -> const PlayerSettings& {
        return menus ? menus->settings() : (options.player ? *options.player : default_player);
    };
    const auto update_audio_volume = [&] {
        if (audio) {
            audio->set_volume(player_settings().volume, menus ? menus->ui_prefs().sfx_volume : 1.0f);
            audio->set_ambience_volume(player_settings().ambience_volume);
        }
    };
    audio.emplace(root, playback);
    update_audio_volume();
    if (free_camera) {
        (void)audio->start_ambience(std::filesystem::path(options.map).string());
    }
    const auto stop_render_thread = [&] {
        if (render_thread) {
            render_thread->flush();
            render_thread.reset();
        }
    };
    const auto active_ui_prefs = [&]() -> UiPreferences {
        if (options.output && (options.play_test || !options.online.solo.map.empty() ||
                               !options.online.smoke_role.empty())) {
            const auto path = ui_preferences_path(*options.output);
            return std::filesystem::exists(path) ? load_ui_preferences(path) : UiPreferences{};
        }
        return menus->ui_prefs();
    };
    // Warm one equipped skin per gun during loading, including guns outside the current loadout.
    const auto load_weapon = [&](std::string_view weapon, std::string_view skin_key,
                                 std::string_view model, const UiPreferences& preferences,
                                 bool required) -> const WeaponPresentation& {
        if (const auto found = weapon_presentations.find(weapon);
            found != weapon_presentations.end()) return found->second;

        WeaponPresentation loaded;
        auto selected = preferences.equipped_skin(skin_key);
        if (skin_key == "melee" && selected == "default") selected.clear();
        const std::wstring model_id(model.begin(), model.end());
        const auto skin = select_drill_skin(root, model_id, {selected.begin(), selected.end()});
        const auto load = [&](const DrillSkin& candidate) {
            if (candidate.pack.empty()) return;
            loaded.model = std::make_shared<av::Viewmodel>(
                renderer.device(), candidate.pack, root, candidate.id);
            loaded.skin = candidate;
        };
        try {
            load(skin);
        } catch (const std::exception& error) {
            if (required && (options.play_test || !options.viewmodel.empty())) throw;
            av::log(av::LogLevel::warning, std::format("Viewmodel pack {} failed to load: {}",
                                                       skin.pack.string(), error.what()));
            loaded.status = {true, error.what()};
            const auto fallback = select_drill_skin(root, model_id, L"");
            if (fallback.pack != skin.pack) {
                try {
                    load(fallback);
                } catch (const std::exception& fallback_error) {
                    av::log(av::LogLevel::warning, std::format(
                        "Default viewmodel pack {} failed to load: {}",
                        fallback.pack.string(), fallback_error.what()));
                }
            }
        }
        return weapon_presentations.emplace(weapon, std::move(loaded)).first->second;
    };
    // Which loaded slot viewmodels carry an inspect clip; every session needs this after it is
    // created or its slots change, or its inspect press is dropped.
    const auto inspect_clip_flags = [&] {
        return std::array<bool, 3>{slot_viewmodels[0] && slot_viewmodels[0]->has_inspect(),
            slot_viewmodels[1] && slot_viewmodels[1]->has_inspect(),
            slot_viewmodels[2] && slot_viewmodels[2]->has_inspect()};
    };
    const auto set_slot_viewmodel = [&](int slot, std::string_view weapon,
                                        const WeaponPresentation& loaded) {
        loaded_slot_weapons[slot] = weapon;
        slot_skins[slot] = loaded.skin;
        slot_load_status[slot] = loaded.status;
        slot_viewmodels[slot] = loaded.model;
    };
    const auto sync_slot_viewmodels = [&](auto&& slot_weapon, auto&& skin_key,
                                          auto&& viewmodel_weapon) {
        for (int slot = 0; slot < 3; ++slot) {
            const std::string_view weapon = slot_weapon(slot);
            if (weapon == loaded_slot_weapons[slot]) continue;
            const auto found = weapon_presentations.find(weapon);
            if (found != weapon_presentations.end()) {
                set_slot_viewmodel(slot, weapon, found->second);
            } else if (weapon.empty()) {
                set_slot_viewmodel(slot, weapon, {});
            } else {
                set_slot_viewmodel(slot, weapon,
                    load_weapon(weapon, skin_key(slot), viewmodel_weapon(slot),
                                active_ui_prefs(), true));
            }
        }
    };
    const auto warm_buy_viewmodels = [&](const UiPreferences& preferences) {
        for (const auto& group : av::sim::buy_groups()) {
            for (const auto gun : group.items) {
                if (!av::sim::buy_is_armor(gun)) {
                    load_weapon(gun, gun, gun, preferences, false);
                }
            }
        }
    };
    const auto warm_weapon_audio = [&] {
        for (const auto& [weapon, loaded] : weapon_presentations) {
            audio->preload(weapon, loaded.skin.id);
        }
    };
    int armor_points = 0;
    const auto buy_key_label = [&] {
        const auto& binds = menus->settings().binds;
        const auto it = binds.find("buyMenu");
        if (it != binds.end() && it->is_array() && !it->empty() && it->front().is_number_integer()) {
            const int code = it->front().get<int>();
            if (code >= '0' && code <= 'Z') return std::string(1, static_cast<char>(code));
        }
        return std::string("B");
    };
    const auto drill_buy_state = [&] {
        BuyState state;
        state.gun = drill->active_weapon();
        state.armor = drill->armor_kind();
        state.original = drill->buy_original();
        state.carry = av::sim::buy_carry_text(av::sim::carried_buy(
            menus->settings().drill_loadouts, drill->id(), state.original));
        state.key = buy_key_label();
        return state;
    };
    const auto duel_buy_state = [&] {
        BuyState state;
        state.gun = std::string(online->start_weapon());
        state.armor = !online->bought_armor().empty() ? online->bought_armor()
            : armor_points > 25 ? "heavy" : armor_points > 0 ? "light" : "";
        state.key = buy_key_label();
        return state;
    };
    const auto sync_drill_weapons = [&] {
        sync_slot_viewmodels(
            [&](int slot) -> std::string_view { return drill->slot_weapon(slot); },
            [&](int slot) { return drill->skin_key(slot); },
            [&](int slot) { return drill->viewmodel_weapon(slot); });
        drill->set_tracer_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
        drill->set_inspect_clips(inspect_clip_flags());
        if (audio) warm_weapon_audio();
    };
    bool carried_loadout = false;
    if (menus) menus->try_practice_skin = [&](const std::string& key, const std::string& id) -> bool {
        if (!drill || online) return false;
        std::string weapon = key;
        std::string model = key;
        for (int slot = 0; slot < 3; ++slot) {
            if (drill->skin_key(slot) == key) {
                weapon = drill->slot_weapon(slot);
                model = drill->viewmodel_weapon(slot);
                break;
            }
        }
        const auto& selected = id == "default" ? model : id;
        const std::wstring selected_wide(selected.begin(), selected.end());
        try {
            WeaponPresentation candidate;
            candidate.skin = select_drill_skin(root, selected_wide, selected_wide);
            if (candidate.skin.pack.empty()) return false;
            candidate.model = std::make_shared<av::Viewmodel>(
                renderer.device(), candidate.skin.pack, root, candidate.skin.id);
            if (audio) audio->preload(weapon, candidate.skin.id);
            const auto& loaded = weapon_presentations.insert_or_assign(weapon, std::move(candidate)).first->second;
            for (int slot = 0; slot < 3; ++slot) {
                if (drill->skin_key(slot) == key) set_slot_viewmodel(slot, weapon, loaded);
            }
            drill->set_tracer_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
            drill->set_inspect_clips(inspect_clip_flags());
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    const auto start_with_carry = [&](bool reuse_active_viewmodel) {
        const auto saved = av::sim::carried_buy(menus->settings().drill_loadouts,
            drill->id(), drill->buy_original());
        carried_loadout = drill->buy_allowed() && !saved.empty();
        const bool carried = drill->apply_carry(saved);
        if (reuse_active_viewmodel && !carried && viewmodel) {
            const auto& weapon = drill->active_weapon();
            const auto it = weapon_presentations.try_emplace(weapon,
                WeaponPresentation{drill_skin, drill_skin_status, viewmodel}).first;
            set_slot_viewmodel(drill->active_slot(), weapon, it->second);
        }
        sync_drill_weapons();
        if (drill->buy_allowed()) warm_buy_viewmodels(active_ui_prefs());
    };
    std::optional<CreatorRecordingLaunch> active_creator_recording;
    bool record_saved = false;
    bool workshop_score_eligible = false;
    bool pending_auto_restart = false;
    const auto finish_creator = [&](bool save) {
        menus->finish_creator_recording(*active_creator_recording,
            save && drill ? drill->take_creator_recording() : std::nullopt);
        active_creator_recording.reset();
        menus->recording_selection(nullptr);
        if (audio) audio->stop_ambience();
        drill.reset();
        workshop_score_eligible = false;
        pending_auto_restart = false;
    };
    const char* restart_test_env = std::getenv("AIMVAL_TEST_AUTO_RESTART");
    const bool restart_test = options.play_test && !options.smoke && restart_test_env &&
        std::string_view(restart_test_env) == "1";
    const auto restart_test_drill_id = restart_test ? menus->selected().id : std::string{};
    std::uint64_t restart_test_results_at = 0;
    bool retry_started = false;
    const auto show_results = [&](const SessionPresentation::Result& run) {
        workshop_score_eligible = false;
        const auto& result = run.stats;
        const auto show_summary = [&](DrillResult summary) {
            if (drill && menus->settings().movement_hud != MovementHudMode::off &&
                drill->movement_feedback().shots >= 3)
                summary.movement_summary = drill->movement_feedback();
            if (drill)
                summary.preaim_summary = av::client::summarize_preaim(drill->round().preaim_analysis());
            menus->results(summary);
        };
        const auto fallback_summary = [&] {
            DrillResult summary{result.time, result.score, result.hit_rate()};
            summary.kills = result.kills;
            summary.shots = result.shots;
            summary.hits = result.hits;
            summary.headshots = result.headshots;
            summary.end_reason = result.endReason;
            summary.rank = menus->settings().rank;
            return summary;
        };
        try {
            if (options.menu_flow) {
                show_summary(fallback_summary());
            } else {
                const auto history = options.play_test
                    ? options.output->parent_path() / "history" : std::filesystem::path();
                const bool timed = drill && drill->drill_file().item.type == av::sim::DrillType::moment;
                if (drill && drill->used_unranked_aids()) {
                    auto unranked = result;
                    unranked.rank = "unranked";
                    show_summary(save_drill_result(run.id, unranked, history, timed));
                } else {
                    show_summary(save_drill_result(run.id, result, history, timed));
                }
                if (options.play_test) {
                    av::sim::DrillHistory reopened(history);
                    record_saved = reopened.record(run.id, drill && drill->used_unranked_aids()
                        ? "unranked" : result.rank).has_value();
                }
            }
        } catch (const std::exception& error) {
            show_summary(fallback_summary());
            menus->error(error.what());
        }
        menus->set_practice_timeline(drill ? drill->take_timeline() : PracticeTimeline{});
        if (audio) audio->stop_ambience();
    };
    bool awaiting_escape_release = false;
    // Dev aids for the duel-lobby capture: AIMVAL_TEST_CHAT_SEND sends one chat line once the
    // lobby is open, AIMVAL_TEST_CHAT_WAIT holds the capture until that many lines have arrived.
    const char* test_chat = std::getenv("AIMVAL_TEST_CHAT_SEND");
    const char* test_chat_wait_text = std::getenv("AIMVAL_TEST_CHAT_WAIT");
    const std::size_t test_chat_wait = test_chat_wait_text ? std::strtoul(test_chat_wait_text, nullptr, 10) : 0;
    bool test_chat_sent = false;
    unsigned lobby_capture_settle = 0;
    unsigned awaiting_buy_release = 0;
    bool buy_capture_opened = false;
    // --buy-menu opens the menu in live play of this Duel scene.
    const char* buy_scene_text = std::getenv("AIMVAL_TEST_BUY_SCENE");
    const unsigned buy_capture_scene = buy_scene_text ? std::strtoul(buy_scene_text, nullptr, 10) : 1;
    std::uint64_t buy_notice_until = 0;
    const auto refuse_buy = [&] { buy_notice_until = av::monotonic_ns() + 2'000'000'000; };
    bool awaiting_agent_release = false;
    bool dismissedRoster = false;
    int rosterStart = 0;
    int rosterSelection = 0;
    std::uint64_t rosterSession = 0;
    bool followSkins = true, followCrosshair = true;
    av::net::SlotSkins observedSkins{};
    std::string observedWire;
    std::shared_ptr<const nlohmann::json> observedProfile;
    double watchAttempt = -1;
    unsigned menu_frames = 0;
    // AIMVAL_TEST_BUY_SCRIPT runs buy menu steps without real input:
    // open (bind edge), escape and b (window messages), buy:<item> (the menu's click path).
    std::vector<std::string> buy_script;
    if (const char* steps = std::getenv("AIMVAL_TEST_BUY_SCRIPT")) {
        std::istringstream list(steps);
        for (std::string step; std::getline(list, step, ',');) buy_script.push_back(step);
    }
    const char* phase_setting = std::getenv("AIMVAL_TEST_BUY_PHASE");
    const std::string_view buy_script_phase = phase_setting ? phase_setting : "";
    const auto buy_script_interval = buy_script_phase == "freeze" ? 150'000'000 : 1'500'000'000;
    std::size_t buy_script_step = 0;
    std::uint64_t buy_script_next = 0;
    // Click to equipped time of the last gun purchase.
    std::string buy_timed_item;
    std::uint64_t buy_timed_ns = 0, buy_timed_previous = 0;
    std::uint64_t buy_timed_frames = 0;
    double buy_timed_gap = 0;
    std::string creator_ambience_map;
    unsigned flow_step = 0;
    nlohmann::json practice_skin_test;
    // Scripted 2, 3, 1 slot test. Each stage sends a real bind edge through apply_input.
    struct SwitchStage {
        const char* action;
        const char* signal;
        double press;
        double capture;
    };
    constexpr std::array switch_stages{
        SwitchStage{"equipSecondary", "secondary", 1., 1.35},
        SwitchStage{"equipMelee", "melee", 2., 2.35},
        SwitchStage{"equipPrimary", "primary", 3., 3.35},
    };
    std::size_t switch_stage{};
    bool switch_down{}, switch_up{};
    nlohmann::json switches = nlohmann::json::array();
    nlohmann::json switch_timings = nlohmann::json::array();
    bool first_game_frame = false;
    // AIMVAL_TEST_INSPECT=<seconds> presses the bound inspect key once, that long after the
    // first game frame of a Drill or Duel, and logs what the session did with it.
    const char* inspect_test_text = std::getenv("AIMVAL_TEST_INSPECT");
    const double inspect_test_delay = inspect_test_text ? std::strtod(inspect_test_text, nullptr) : -1.;
    std::optional<std::uint64_t> inspect_test_from;
    unsigned inspect_test_log_frames = 0;
    bool inspect_test_done = false;
    // A Duel only reads input from a focused window, so the hook keeps its session active.
    bool inspect_test_active = false;
    std::uint64_t previous_frame_time{};
    std::uint64_t round_started{}, results_started{};
    std::optional<av::MapCamera> death_camera;
    std::array<float, 3> death_feet{};
    av::ViewAngles death_look;
    float allowed_smoothed{std::numeric_limits<float>::infinity()};
    double last_death_age{};
    std::uint64_t last_death_frame_ns{};
    std::uint64_t death_born{};
    bool join_pending = options.join_code || options.duel_preview || solo;
    // Map, viewmodel and collision loads take seconds. On the window thread they stop message
    // dispatch, so Windows marks the window "Not responding" after 5 s and tabbing out or
    // clicking freezes it. The work runs on a worker while this thread keeps dispatching messages.
    // Leave loaded state to the worker. Loading frames share the immediate context with
    // map and agent texture uploads. Audio stays on the window thread.
    bool quit_during_load = false;
    const auto load_off_window_thread = [&](auto work, std::function<void()> keepalive = {},
                                            std::function<void()> pump = {}) {
        auto done = std::async(std::launch::async, std::move(work));
        while (done.wait_for(std::chrono::milliseconds(15)) != std::future_status::ready) {
            if (!window.pump_messages()) {
                quit_during_load = true;
            }
            input.drain(false);
            if (keepalive) keepalive();
            if (pump) pump();
        }
        done.get();
    };
    // AIMVAL_LOADING_DUMP=<dir> saves presented loading frames with their elapsed
    // milliseconds. A play test then keeps the real hold so the frames are native.
    const char* dump_dir = std::getenv("AIMVAL_LOADING_DUMP");
    std::optional<std::filesystem::path> loading_dump;
    if (dump_dir && *dump_dir) {
        loading_dump = std::filesystem::path(dump_dir);
    }
    // Keep automated runs deterministic unless a play test requests loading captures.
    const bool loading_frames = menus && !options.smoke && !options.menu_flow &&
        !(options.play_test && !loading_dump);
    std::uint64_t last_loading_present_ns = 0;
    int last_loading_dump_ms = -1;
    const auto save_loading_frame = [&](int elapsed_ms, int step) {
        if (!loading_dump) return;
        // Create the folder with the first frame: the capture script waits for this path
        // to appear before it reads the frames.
        std::filesystem::create_directories(*loading_dump);
        char name[80];
        std::snprintf(name, sizeof name, "loading-%04dms-step%d-fill%03d.png", elapsed_ms,
                      step, static_cast<int>(menus->loading_fill * 100.f));
        save_render_target_png(*loading_dump / name, renderer.device(), renderer.context(),
                               renderer.target());
    };
    // Skip a frame during a texture decode so message dispatch and room updates keep running.
    const auto pump_loading_screen = [&](std::uint64_t started, int step, bool connecting,
                                         bool measurable) {
        if (!loading_frames) return;
        const auto now = av::monotonic_ns();
        if (last_loading_present_ns && now - last_loading_present_ns < 15'000'000) return;
        std::unique_lock lock(av::upload_context_mutex, std::try_to_lock);
        if (!lock) return;
        last_loading_present_ns = now;
        const auto elapsed = static_cast<double>(now - started) / 1e6;
        menus->loading_step = step;
        // Past the fill and hold bound the route has no further progress events, so keep
        // the sweep moving instead of resting on a full bar for the rest of the stage.
        menus->loading_fill = loading::stage_fill(
            elapsed, measurable && !loading::local_complete(elapsed));
        if (connecting) {
            menus->draw_connecting(renderer);
        } else {
            menus->draw_loading(renderer);
        }
        if (loading_dump && (last_loading_dump_ms < 0 ||
                             elapsed - last_loading_dump_ms >= 250.0)) {
            last_loading_dump_ms = static_cast<int>(elapsed);
            save_loading_frame(last_loading_dump_ms, step);
        }
    };
    // openVaim app/site/next/js/ChJ6FlD4.js @e2f5531: the bar fills no faster than 900 ms
    // (z7) and the screen holds 280 ms (j7) after the fill reaches 100.
    const auto finish_loading = [&](std::uint64_t started, int step) {
        if (!loading_frames) return;
        menus->loading_step = step;
        for (;;) {
            const auto elapsed = static_cast<double>(av::monotonic_ns() - started) / 1e6;
            menus->loading_fill = loading::local_fill(elapsed);
            menus->draw_loading(renderer);
            const bool complete = loading::local_complete(elapsed);
            if (loading_dump && (last_loading_dump_ms < 0 ||
                                 elapsed - last_loading_dump_ms >= 100.0 || complete)) {
                last_loading_dump_ms = static_cast<int>(elapsed);
                if (complete) {
                    // The PNG readback returns the last presented frame. Present the
                    // completion state once more so the final dump shows it.
                    menus->draw_loading(renderer);
                }
                save_loading_frame(last_loading_dump_ms, step);
            }
            if (complete) break;
            if (!window.pump_messages()) {
                quit_during_load = true;
                break;
            }
            input.drain(false);
            Sleep(15);
        }
        if (loading_dump) {
            // Marker for the capture script: this load has presented its final frame. Written
            // after the hold so a slow load is not cut off by a fixed sleep.
            std::ofstream(*loading_dump / "loading-done.txt") << last_loading_dump_ms << "\n";
        }
        menus->loading_fill = -1;
    };
    bool foreground = true;
    unsigned pacing_fps{};
    bool pacing_configured = false;
    unsigned background_cap{};
    std::uint64_t next_background_frame{};
    bool online_in_summary = false;
    bool movement_overlay = false;
    const auto show_duel_summary = [&] {
        if (options.smoke || duel_smoke || options.play_test || options.death_shot) return false;
        auto summary = online->take_summary();
        if (!summary) return false;
        stop_render_thread();
        if (audio) {
            audio->stop_ambience();
            audio->mixer.stop();
        }
        staged_online_map.reset();
        menus->close_match_overlay();
        menus->close_buy_menu();
        menus->duel_summary(std::move(*summary));
        menus->set_screen(Screen::duel_summary);
        online_in_summary = true;
        return true;
    };
    const auto online_match_controls = [&] {
        return MatchOverlayControls{online->host(), online->paused(),
            online->client().latest().duel.has_value(), online->host(), online->host(),
            online->map(), online->status()};
    };
    const auto local_match_controls = [&](std::string status = {}) {
        MatchOverlayControls controls;
        controls.map_picker = true;
        controls.status = std::move(status);
        controls.map = drill ? drill->drill_file().doc.environment.map.value_or("") : loaded_map;
        const auto all_maps = av::sim::upstream_map_ids();
        controls.available_maps = local_available_maps(drill.has_value(), controls.map, all_maps);
        return controls;
    };
    const auto dismiss_buy_menu = [&](unsigned key) {
        menus->close_buy_menu();
        if (drill) drill->resume();
        previous_frame_time = av::monotonic_ns();
        first_game_frame = true;
        if (key == VK_ESCAPE) awaiting_escape_release = true;
        else awaiting_buy_release = key;
    };
    for (std::uint64_t id = 1; !options.frames || id <= options.frames;) {
        if (menus) {
            if (online_in_summary && menus->screen() != Screen::duel_summary) {
                online.reset();
                online_in_summary = false;
            }
            if (const auto close = menus->poll_buy_close(); close && menus->buy_menu_open()) {
                dismiss_buy_menu(*close);
            }
            if (const auto item = menus->poll_buy(); !item.empty() && menus->buy_menu_open()) {
                const bool armor = av::sim::buy_is_armor(item);
                if (!armor && !buy_script.empty()) {
                    buy_timed_item = item;
                    buy_timed_ns = buy_timed_previous = av::monotonic_ns();
                    buy_timed_gap = 0;
                    buy_timed_frames = 0;
                }
                if (online) {
                    if (!online->can_buy()) {
                        refuse_buy();
                        menus->close_buy_menu();
                    } else if (armor) {
                        online->buy_armor(item);
                        menus->set_buy_state(duel_buy_state());
                    } else {
                        if (item != online->start_weapon()) online->buy_weapon(item);
                        menus->close_buy_menu();
                    }
                    first_game_frame = true;
                } else if (drill) {
                    // Saving a loadout can change the error text drawn by the buy menu.
                    stop_render_thread();
                    bool bought = true;
                    if (armor) {
                        bought = drill->buy_armor(item);
                        if (bought) {
                            workshop_score_eligible = false;
                            menus->remember_drill_buy(drill->id(), item, drill->buy_original());
                        }
                    } else if (item != drill->active_weapon()) {
                        bought = drill->buy_weapon(item);
                        if (bought) {
                            workshop_score_eligible = false;
                            menus->remember_drill_buy(drill->id(), item, drill->buy_original());
                            sync_drill_weapons();
                        }
                    }
                    auto state = drill_buy_state();
                    if (!bought) state.notice = std::string(av::sim::buyRefusedNotice);
                    menus->set_buy_state(std::move(state));
                    if (bought && !armor) {
                        dismiss_buy_menu(0);
                    }
                    if (options.threaded) start_render_thread(id - 1);
                }
            }
            const auto request = menus->poll_match_overlay();
            const auto overlay_action = request.action;
            if (overlay_action == MatchOverlayAction::change_map) workshop_score_eligible = false;
            if (overlay_action == MatchOverlayAction::settings) {
                stop_render_thread();
                menus->open_match_settings();
            } else if (overlay_action == MatchOverlayAction::leave && online) {
                if (online->handles_disconnect()) {
                    online->finish_match(true);
                    menus->party_state = nullptr;
                    continue;
                }
                stop_render_thread();
                const bool preview = online->preview();
                if (audio) {
                    audio->stop_ambience();
                    audio->mixer.stop();
                }
                online.reset();
                staged_online_map.reset();
                menus->close_match_overlay();
                menus->set_screen(preview ? Screen::duel_setups : Screen::online);
                input.drain(false);
                continue;
            } else if (overlay_action == MatchOverlayAction::leave) {
                stop_render_thread();
                if (audio) {
                    audio->mixer.stop();
                }
                menus->close_match_overlay();
                menus->set_practice_held_key(drill && !online ? drill->skin_key() : std::string{});
                menus->escape();
                input.drain(false);
                continue;
            } else if (overlay_action == MatchOverlayAction::resume) {
                workshop_score_eligible = false;
                menus->close_match_overlay();
                if (drill) drill->resume();
                previous_frame_time = av::monotonic_ns();
                awaiting_escape_release = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
                first_game_frame = true;
            } else if (online && online->host() && overlay_action == MatchOverlayAction::pause) {
                online->pause();
            } else if (online && online->host() && overlay_action == MatchOverlayAction::unpause) {
                online->resume();
            } else if (online && online->host() && overlay_action == MatchOverlayAction::change_map) {
                online->request_map(request.map);
            } else if (!online && overlay_action == MatchOverlayAction::change_map) {
                const auto allowed = local_match_controls().available_maps;
                if (!request.map.empty() &&
                    !(drill && (drill->playback_active() || drill->playback_finished())) &&
                    !active_creator_recording &&
                    std::ranges::find(allowed, request.map) != allowed.end()) {
                    stop_render_thread();
                    menus->connecting_map = request.map;
                    menus->loading_step = 0;
                    menus->loading_fill = -1;
                    const auto load_started = av::monotonic_ns();
                    menus->draw_loading(renderer);
                    try {
                        const auto target_map = request.map;
                        const std::wstring map_id(target_map.begin(), target_map.end());
                        std::unique_ptr<av::StaticMap> next_map;
                        av::MapEnvironment next_env{};
                        MapPose next_pose{};
                        load_off_window_thread([&] {
                            next_pose = map_poses(root / "data", map_id,
                                                  settings.fov_16_9).front();
                            next_map = std::make_unique<av::StaticMap>(renderer.device(),
                                map_pack(root, map_id), map_sky(root, map_id));
                            next_env = next_pose.environment;
                        }, {}, [&] { pump_loading_screen(load_started, 0, false, true); });
                        if (quit_during_load) break;
                        map = std::move(next_map);
                        loaded_map = target_map;
                        map_environment = next_env;
                        if (drill) {
                            auto chosen = menus->selected();
                            chosen.map = target_map;
                            load_off_window_thread([&] {
                                drill.emplace(root, chosen, menus->settings().rank,
                                    menus->ui_prefs().agent, menus->movement_ruleset());
                                start_with_carry(false);
                                if (!drill_draw) {
                                    drill_draw.emplace(renderer.device(), root);
                                }
                                drill_draw->reset(target_map);
                            }, {}, [&] { pump_loading_screen(load_started, 1, false, true); });
                            if (quit_during_load) break;
                            flash_rules = std::make_shared<const av::sim::FlashRules>(
                                drill->flash_rules());
                        } else if (free_camera) {
                            free_camera.emplace(root / "data", binds, next_pose.camera);
                            constexpr double degrees = 180 / std::numbers::pi;
                            view.yaw = next_pose.camera.yaw * degrees;
                            view.pitch = next_pose.camera.pitch * degrees;
                        }
                        if (audio) {
                            if (drill) warm_weapon_audio();
                            audio->stop_ambience();
                            (void)audio->start_ambience(target_map);
                        }
                        finish_loading(load_started, 1);
                        menus->connecting_map.clear();
                        if (quit_during_load) break;
                        menus->close_match_overlay();
                        if (options.threaded) {
                            start_render_thread(id - 1);
                        }
                        previous_frame_time = av::monotonic_ns();
                        round_started = previous_frame_time;
                        first_game_frame = true;
                    } catch (const std::exception& error) {
                        menus->connecting_map.clear();
                        menus->loading_fill = -1;
                        menus->set_match_controls(local_match_controls(error.what()));
                        if (options.threaded && !render_thread) {
                            start_render_thread(id - 1);
                        }
                    }
                }
            } else if (online && online->host() && (overlay_action == MatchOverlayAction::back_to_lobby ||
                                                  overlay_action == MatchOverlayAction::end_session)) {
                online->finish_match(false);
            } else if (online && overlay_action == MatchOverlayAction::skip) {
                online->skip_scene();
            } else if (online && overlay_action >= MatchOverlayAction::flag_stuck) {
                online->flag_scene(static_cast<av::net::DuelFlagReason>(
                    static_cast<unsigned>(overlay_action) - static_cast<unsigned>(MatchOverlayAction::flag_stuck)));
            }
        }
        if (menus && (!options.smoke || std::getenv("AIMVAL_DISCORD_APP_ID")) && std::chrono::steady_clock::now() - discord_checked >= std::chrono::seconds(1)) {
            discord_checked = std::chrono::steady_clock::now();
            if (!menus->settings().discord_presence) {
                discord_link.reset();
            } else {
                if (!discord_link) {
                    const char* configured = std::getenv("AIMVAL_DISCORD_APP_ID");
                    discord_link.emplace(configured ? configured : std::string(discord::default_application_id));
                }
                discord::Place place;
                if (online) {
                    place.kind = online->mode() == "arena" ? discord::Place::Kind::arena : discord::Place::Kind::duel;
                    place.name = online->map();
                    if (place.kind == discord::Place::Kind::duel) {
                        place.opponent = online->opponent_label();
                        if (const auto duel = online->duel_state()) {
                            if (!duel->map.empty()) place.name = duel->map;
                            place.waiting = duel->phase == av::net::DuelPhase::waiting && duel->round == 0;
                            if (duel->round != 0) {
                                place.score = std::pair{duel->score[duel->slot], duel->score[1 - duel->slot]};
                            }
                        }
                    }
                } else if (drill) {
                    place.kind = discord::Place::Kind::drill;
                    place.name = menus->selected().name;
                }
                const auto key = std::to_string(static_cast<int>(place.kind)) + place.name;
                if (key != discord_key) {
                    discord_key = key;
                    discord_start = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                }
                discord_link->set(discord::describe(place, discord_start));
            }
        }
        const bool focused = warp_benchmark || window.focused();
        const bool minimized = IsIconic(window.handle());
        const bool menu_open = menus && menus->open();
        const bool match_overlay = menus && menus->match_overlay_open();
        if (menu_open || match_overlay) workshop_score_eligible = false;
        const bool buy_menu = menus && menus->buy_menu_open();
        const bool ui_overlay = match_overlay || buy_menu;
        const bool match_chat = menus && menus->match_chat_open();
        const auto& player = player_settings();
        const auto new_background_cap = !focused && !options.perf_idle && player.limit_fps_background
            ? static_cast<unsigned>(player.max_fps_background) : 0U;
        if (new_background_cap != background_cap || focused != foreground) {
            next_background_frame = 0;
            background_cap = new_background_cap;
        }
        // Keep the online clock advancing between background presents.
        const bool pace_online = online && !menu_open && !focused && (background_cap || minimized);
        const unsigned loop_cap = focused ? cap : pace_online
            ? std::max<unsigned>(av::net::tickRate, background_cap)
            : minimized ? 20U : background_cap ? background_cap : cap;
        if (!pacing_configured || focused != foreground || loop_cap != pacing_fps) {
            foreground = focused;
            pacing_fps = loop_cap;
            pacing_configured = true;
            priority.update(options.capture && foreground);
            latency.configure(options.reflex, pacing_fps, foreground ? settings.spin_us : 0,
                              foreground);
        }
        if (menu_open) {
            if (!window.pump_messages()) {
                break;
            }
            input.drain(false);
            if (background_cap && !minimized) latency.sleep();
            {
                // Resizing can unbind the target while a room's map is preloading.
                std::unique_lock lock(av::upload_context_mutex, std::defer_lock);
                if (map_preload.valid()) lock.lock();
                if (!renderer.resize()) {
                    if (lock.owns_lock()) lock.unlock();
                    Sleep(25);
                    continue;
                }
            }
            if (menus->connecting) {
                // The room result below still decides when the map may appear.
                pump_loading_screen(connect_started.value_or(av::monotonic_ns()), 0, true, false);
            }
            MenuAction action = MenuAction::none;
            const bool auto_restart = std::exchange(pending_auto_restart, false);
            // While connecting, the loop shows the waiting screen and ignores menu input.
            if (auto_restart) {
                action = MenuAction::start;
            } else if (!menus->connecting) {
                if (online_in_summary) online->poll_history(menus->settings().profile_directory);
                if (online && menus->match_settings()) {
                    const auto now = av::monotonic_ns();
                    online->step({}, menus->settings(), settings,
                        static_cast<double>(now - previous_frame_time) / 1e9, {}, false,
                        audio ? &*audio : nullptr);
                    previous_frame_time = now;
                    if (show_duel_summary()) continue;
                    if (!online->handles_disconnect() &&
                        online->client().status() == av::net::Client::Status::timedOut) {
                        stop_render_thread();
                        online.reset();
                        staged_online_map.reset();
                        menus->close_match_overlay();
                        menus->set_screen(Screen::online);
                        menus->error("Game server connection timed out");
                        if (options.smoke || duel_smoke || (solo && !options.capture)) {
                            throw std::runtime_error("Game server connection timed out");
                        }
                        continue;
                    }
                }
                if (!drill) {
                    const float bg[] = {0.035f, 0.043f, 0.059f, 1.0f};
                    renderer.clear(bg);
                }
                renderer.set_width_scale(1); // The menus use the whole window.
                action = menus->draw(renderer, settings.fov_16_9, latency.available());
                if (menus->take_local_start()) action = MenuAction::connect;
                update_audio_volume();
                if (std::exchange(duel_smoke_begin, false)) {
                    menus->duel_name = duel_smoke_host ? "Install host" : "Install guest";
                    if (duel_smoke_host) {
                        menus->room_request = {{}, "ascent", "duels", {}, "vandal"};
                        menus->duel_lobby_action("host");
                    } else {
                        menus->duel_lobby_action("servers");
                    }
                }
                if (menus->screen() == Screen::creator && !drill && !online) {
                    const auto map_id = menus->creator_map();
                    if (map_id != creator_ambience_map) {
                        creator_ambience_map = map_id;
                        if (audio->start_ambience(map_id)) {
                            const std::wstring map_wide(map_id.begin(), map_id.end());
                            const auto camera = map_poses(root / "data", map_wide,
                                                          settings.fov_16_9).front().camera;
                            const auto forward = av::map_forward(camera.yaw, camera.pitch);
                            audio->mixer.listener({camera.eye[0], camera.eye[1], camera.eye[2]},
                                glm::vec3{forward[0], forward[1], forward[2]});
                        }
                    }
                } else if (!creator_ambience_map.empty()) {
                    audio->stop_ambience();
                    creator_ambience_map.clear();
                }
                if (std::exchange(join_pending, false)) {
                    if (solo) {
                        menus->room_request = options.online.solo;
                        action = MenuAction::connect;
                    } else if (options.duel_preview) {
                        auto setup = av::read_json(*options.duel_preview);
                        menus->room_request = {{}, setup.at("map").get<std::string>(),
                            "duels", setup.value("bot", std::string("iron")), "vandal", std::move(setup)};
                        action = MenuAction::connect;
                    } else {
                        menus->set_screen(Screen::online);
                        menus->duel_lobby_action("join", *options.join_code);
                    }
                }
                if (options.rml_ui && (options.menu_flow || options.play_test) &&
                    !menus->using_rml()) {
                    throw std::runtime_error("RmlUi menu harness fell back to ImGui");
                }
                if (options.play_test && !drill) {
                    action = MenuAction::start;
                }
                if (options.menu_flow) {
                    constexpr MenuAction sequence[]{MenuAction::start, MenuAction::resume,
                        MenuAction::finish, MenuAction::leave, MenuAction::quit};
                    if (flow_step < std::size(sequence)) {
                        action = sequence[flow_step++];
                    }
                }
                if (options.menu_capture == Screen::duel_lobby && test_chat && !test_chat_sent &&
                    menus->duel_lobby_chat(test_chat)) {
                    test_chat_sent = true;
                }
                const bool lobby_capture_ready = options.menu_capture != Screen::duel_lobby ||
                    (!menus->party_state.is_null() &&
                     menus->duel_chat.lines().size() >= test_chat_wait &&
                     ++lobby_capture_settle >= 20);
                // Let the loopback lobby respond and the opening map picker settle.
                const char* playlist_scroll = std::getenv("AIMVAL_TEST_PLAYLIST_SCROLL");
                const unsigned capture_frames = options.menu_capture == Screen::drills &&
                    Menus::lobby_capture_view() == "playlist-edit" && playlist_scroll &&
                    std::string_view(playlist_scroll) == "1" ? unsigned(options.frames) :
                    options.menu_capture == Screen::drills &&
                    !options.online.lobby.empty() ? std::min(60u, unsigned(options.frames)) : 2u;
                if (options.menu_capture && options.output && menu_frames + 1 >= capture_frames &&
                    lobby_capture_ready && (options.menu_capture != Screen::servers ||
                        (menus->directory_capture_ready() && ++lobby_capture_settle >= 3))) {
                    save_render_target_png(*options.output, renderer.device(),
                                           renderer.context(), renderer.target());
                    break;
                }
                // Settings and imports run here with the gameplay render thread stopped.
                const auto display = options.window;
                const auto reflex = options.reflex;
                options.apply_video_edits(menus->settings(), GetSystemMetrics(SM_CMONITORS));
                cap = options.cap_fps.value_or(cap);
                if (options.reflex != reflex) pacing_configured = false;
                (void)renderer.present(options.vsync);
                if (display.monitor != options.window.monitor || display.borderless != options.window.borderless)
                    window.set_display(options.window);
            }
            if (restart_test && restart_test_results_at && !auto_restart && action != MenuAction::start &&
                av::monotonic_ns() - restart_test_results_at > 2'000'000'000) {
                throw std::runtime_error("Auto restart test timed out waiting for retry");
            }
            if (options.play_test && drill && drill->result().complete && !options.smoke && !restart_test) {
                if (!results_started) {
                    results_started = av::monotonic_ns();
                    test_signal("results");
                } else if (av::monotonic_ns() - results_started > 2'000'000'000) {
                    break;
                }
            }
            if (!background_cap) Sleep(12);
#ifdef AIMVAL_DISTRIBUTION_TEST
            if (const char* enabled = std::getenv("AIMVAL_TEST_UPDATE_RESTART"); enabled && *enabled &&
                menus->update_watcher.available()) {
                action = MenuAction::update_restart;
            }
#endif
            if (action == MenuAction::update_restart) {
                update_restart_pending = true;
                if (!menus->party_state.is_null()) menus->duel_lobby_action("leave");
            }
            if (action == MenuAction::quit ||
                (options.menu_capture && ++menu_frames >= options.frames)) {
                break;
            }
            if ((online || drill || free_camera) && menus->screen() == Screen::playing &&
                options.threaded && !render_thread) {
                awaiting_escape_release = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
                start_render_thread(id - 1);
            }
            if (party_request.valid() &&
                party_request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                menus->party_busy = false;
                try {
                    auto response = party_request.get();
                    if (response.is_object() && response.contains("players") &&
                        response.at("players").is_array()) {
                        const bool same_lobby = !menus->party_state.is_null() &&
                            menus->party_state.value("code", std::string{}) ==
                                response.value("code", std::string{});
                        const std::size_t before = same_lobby ? menus->party_state.at("players").size() : 0;
                        const std::size_t after = response.at("players").size();
                        const auto fresh = menus->duel_chat.absorb(response);
                        if (fresh.lines) menus->refresh_party();
                        if (audio) {
                            if (fresh.others) (void)audio->ui_sound("chat");
                            if (same_lobby && after > before) (void)audio->ui_sound("join");
                            if (same_lobby && after < before) (void)audio->ui_sound("leave");
                            if (response.value("started", false) &&
                                !(same_lobby && menus->party_state.value("started", false))) {
                                (void)audio->ui_sound("match_found");
                            }
                        }
                    }
                    if (party_operation == "list") {
                        const auto& rooms = response.at("rooms");
                        if (duel_smoke && !duel_smoke_host && !rooms.empty()) {
                            if (rooms.size() != 1) throw std::runtime_error("Expected one local Duel lobby");
                            menus->duel_lobby_action("join", rooms.front().at("code").get<std::string>());
                        }
                    } else if (party_operation == "leave" || response.value("closed", false)) {
                        menus->party_state = nullptr;
                        menus->party_command = nullptr;
                        menus->set_screen(Screen::online);
                        menus->error(party_operation == "leave" ? "" : "Duel lobby closed");
                    } else if (!update_restart_pending && (response.value("legacy", false) || response.value("started", false))) {
                        if (menus->party_command.is_null() || menus->party_command.at("op") != "leave") {
                            std::string opponent_name;
                            if (response.contains("players") && response["players"].is_array()) {
                                for (const auto& player : response.at("players")) {
                                    const int seat_color = std::clamp(player.value("color", 0), 0, 7);
                                    if (player.value("you", false)) menus->duel_own_color = seat_color;
                                    else {
                                        menus->duel_opponent_color = seat_color;
                                        opponent_name = player.value("name", std::string{});
                                    }
                                }
                            }
                            menus->party_command = nullptr;
                            menus->room_request = {response.at("code").get<std::string>(),
                                response.value("map", std::string{}),
                                response.value("mode", std::string{}), {},
                                response.value("weapon", std::string{})};
                            menus->room_request.ticket = response.value("ticket", std::string{});
                            menus->room_request.opponent_name = std::move(opponent_name);
                            if (response.contains("ticket")) menus->party_state = std::move(response);
                            action = MenuAction::connect;
                        }
                    } else {
                        for (const auto& player : response.at("players")) {
                            const int seat_color = std::clamp(player.value("color", 0), 0, 7);
                            if (player.at("you") == true) {
                                menus->adopt_duel_name(player.at("name").get<std::string>());
                                menus->duel_own_color = seat_color;
                            } else {
                                menus->duel_opponent_color = seat_color;
                            }
                        }
                        if (menus->party_state != response) {
                            menus->party_state = std::move(response);
                            if (menus->screen() != Screen::duel_lobby &&
                                menus->screen() != Screen::duel_summary) {
                                menus->set_screen(Screen::duel_lobby);
                            } else {
                                menus->refresh_party();
                            }
                        }
                        if (duel_smoke && !duel_smoke_ready &&
                            menus->party_state.at("players").size() == 2) {
                            menus->duel_lobby_action("ready", menus->duel_name);
                            duel_smoke_ready = true;
                        }
                        if (std::exchange(menus->duel_rematch_pending, false)) {
                            menus->duel_lobby_action("ready", menus->duel_name);
                        }
                    }
                    if (party_operation != "poll") {
                        menus->error({});
                    }
                } catch (const std::exception& error) {
                    if (options.smoke || duel_smoke) throw;
                    if (party_operation == "leave") {
                        update_restart_pending = false;
                        menus->party_state = nullptr;
                        menus->set_screen(Screen::online);
                    }
                    menus->error(error.what());
                }
                next_party_refresh = std::chrono::steady_clock::now() +
                    (menus->screen() == Screen::duel_lobby ? std::chrono::milliseconds(500)
                                                         : std::chrono::milliseconds(3000));
            }
            if (update_restart_pending && menus->party_state.is_null() && !party_request.valid()) {
                menus->save_for_update();
                const auto root = av::executable_folder().parent_path().parent_path();
                if (update_and_restart(root)) break;
                menus->error("Could not open the AimVal launcher.");
                update_restart_pending = false;
            }
            const auto party_now = std::chrono::steady_clock::now();
            if (party_heartbeat.valid() && party_heartbeat.wait_for(std::chrono::seconds(0)) ==
                    std::future_status::ready) {
                try { (void)party_heartbeat.get(); } catch (const std::exception&) {}
            }
            if (party_request.valid() && party_operation == "update" && !party_heartbeat.valid() &&
                !menus->party_state.is_null() && party_now >= next_party_heartbeat) {
                nlohmann::json poll{{"op", "poll"}, {"code", menus->party_state.at("code")},
                                    {"ticket", menus->party_state.at("ticket")},
                                    {"chatSince", menus->duel_chat.cursor()}};
                party_heartbeat = std::async(std::launch::async, duel_lobby_request, root,
                                             std::move(poll), options.online.lobby);
                next_party_heartbeat = party_now + std::chrono::seconds(1);
            }
            if (!party_request.valid() && !menus->connecting && action != MenuAction::connect) {
                if (update_restart_pending && !menus->party_state.is_null() && menus->party_command.is_null())
                    menus->duel_lobby_action("leave");
                auto command = std::exchange(menus->party_command, nullptr);
                if (command.is_null() && std::chrono::steady_clock::now() >= next_party_refresh) {
                    if ((menus->screen() == Screen::duel_lobby || menus->screen() == Screen::duel_summary)
                        && !menus->party_state.is_null()) {
                        command = {{"op", "poll"}, {"code", menus->party_state.at("code")},
                                   {"ticket", menus->party_state.at("ticket")}};
                    } else if (duel_smoke && !duel_smoke_host && menus->screen() == Screen::servers) {
                        command = {{"op", "list"}};
                    }
                }
                if (!command.is_null()) {
                    party_operation = command.at("op").get<std::string>();
                    if (party_operation != "host" && party_operation != "join" &&
                        party_operation != "list" && !menus->party_state.is_null()) {
                        command["chatSince"] = menus->duel_chat.cursor();
                    }
                    menus->party_busy = party_operation != "poll" && party_operation != "list" &&
                                        party_operation != "chat";
                    party_request = std::async(std::launch::async, duel_lobby_request, root,
                                               std::move(command), options.online.lobby);
                }
            }
            if (menus->quick_host) {
                const auto before_status = menus->quick_host->status_text();
                const auto had_invite = menus->quick_host_has_invite();
                menus->quick_host->poll();
                if (menus->quick_host->state() == QuickHostSession::State::failed) {
                    menus->error(menus->quick_host->error());
                    menus->cancel_quick_host();
                } else if (menus->quick_host->ready_to_connect() && !connecting.valid()) {
                    auto conn = menus->quick_host->take_connection();
                    menus->duel_opponent_color = menus->quick_host->opponent_color();
                    menus->room_request = {conn.code, conn.map, conn.mode, {}, conn.weapon, {}, {},
                                           menus->quick_host->opponent_name()};
                    menus->quick_host.reset();
                    menus->connecting = true;
                    menus->connecting_map = conn.map;
                    menus->loading_step = 0;
                    menus->loading_fill = -1;
                    menus->error({});
                    menus->draw_connecting(renderer);
                    connect_started = av::monotonic_ns();
                    connecting = std::async(std::launch::async,
                        [c = std::move(conn)]() mutable { return std::move(c); });
                } else if (menus->quick_host->status_text() != before_status ||
                           menus->quick_host_has_invite() != had_invite) {
                    if (menus->using_rml()) menus->refresh_duel_panel();
                }
            }
            if (action == MenuAction::connect && !connecting.valid()) {
                menus->connecting = true;
                menus->connecting_map = menus->room_request.map;
                menus->loading_step = 0;
                menus->loading_fill = -1;
                menus->error({});
                menus->draw_connecting(renderer);
                connect_started = av::monotonic_ns();
                const auto hinted_map = menus->connecting_map;
                if (!hinted_map.empty() && (loaded_map != hinted_map || !map)) {
                    const std::wstring map_id(hinted_map.begin(), hinted_map.end());
                    map_preload_name = hinted_map;
                    map_preload = std::async(std::launch::async, [&, map_id] {
                        return std::make_unique<av::StaticMap>(renderer.device(),
                            map_pack(root, map_id), map_sky(root, map_id));
                    });
                }
                connecting = std::async(std::launch::async, connect_room, root, menus->room_request,
                                        options.online.lobby);
            }
            if (connecting.valid() && connecting.wait_for(std::chrono::seconds(0)) ==
                                      std::future_status::ready) {
                try {
                    auto connection = connecting.get();
                    if (!connection.token.expires || connection.local || connection.quick_peer) {
                        const auto connect_ready_ns = av::monotonic_ns();
                        if (connect_started) {
                            av::log(av::LogLevel::info, std::format(
                                "Connect: lobby and handshake {:.0f} ms (room {})",
                                (connect_ready_ns - *connect_started) / 1'000'000.0,
                                connection.code));
                        }
                        const std::wstring map_id(connection.map.begin(), connection.map.end());
                        const auto pose = map_poses(root / "data", map_id, settings.fov_16_9).front();
                        const auto connect_elapsed_ms = [&](std::uint64_t since) {
                            return (av::monotonic_ns() - since) / 1'000'000.0;
                        };
                        const auto connect_origin = connect_started.value_or(connect_ready_ns);
                        if (!connection.terrain && !connection.local && !connection.quick_peer) {
                            const auto map_name = connection.map;
                            const auto terrain_started = std::chrono::steady_clock::now();
                            terrain_load = std::async(std::launch::async,
                                [root, map_name, terrain_started] {
                                    auto loaded = load_online_terrain(root, map_name);
                                    av::log(av::LogLevel::info, std::format(
                                        "Connect: terrain load {:.0f} ms",
                                        std::chrono::duration<double, std::milli>(
                                            std::chrono::steady_clock::now() - terrain_started).count()));
                                    return loaded;
                                });
                        }
                        if (!map_preload.valid() && (!map || loaded_map != connection.map)) {
                            map_preload_name = connection.map;
                            map_preload = std::async(std::launch::async, [&, map_id] {
                                return std::make_unique<av::StaticMap>(renderer.device(),
                                    map_pack(root, map_id), map_sky(root, map_id));
                            });
                        }
                        stop_render_thread();
                        drill.reset();
                        if (audio) audio->stop_ambience();
                        audio.reset();
                        free_camera.reset();
                        viewmodel.reset();
                        drill_skin_status = {};
                        loaded_slot_weapons = {};
                        slot_viewmodels = {};
                        slot_skins = {};
                        slot_load_status = {};
                        weapon_presentations.clear();
                        map_environment = pose.environment;
                        online_wait_camera = pose.camera;
                        loaded_online_weapon = (connection.weapon == "any" || connection.weapon.starts_with("random-"))
                            ? "vandal" : connection.weapon;
                        const auto preferences = active_ui_prefs();
                        const auto weapons = av::sim::WeaponRules::load(
                            root / "data/rulesets/upstream-weapons.json",
                            root / "data/rulesets/upstream.json");
                        const auto loadout_rules = DrillLoadoutRules::load(
                            root / "data/rulesets/player-loadout.json");
                        const DrillLoadout loadout(weapons, loadout_rules, loaded_online_weapon);
                        const auto waited_from = connect_started.value_or(av::monotonic_ns());
                        load_off_window_thread([&] {
                            if (map_preload.valid()) {
                                auto preloaded = map_preload.get();
                                if (map_preload_name == connection.map) {
                                    map = std::move(preloaded);
                                    loaded_map = connection.map;
                                }
                            }
                            if (!map || loaded_map != connection.map) {
                                map = std::make_unique<av::StaticMap>(renderer.device(),
                                    map_pack(root, map_id), map_sky(root, map_id));
                                loaded_map = connection.map;
                            }
                            if (!drill_draw) drill_draw.emplace(renderer.device(), root);
                            drill_draw->reset(connection.map);
                            if (!kill_banner) kill_banner.emplace(renderer.device(), root);
                            if (!online_bodies) {
                                online_bodies.emplace(av::sim::DrillBodies::load(
                                    root / "data/rulesets/upstream-drills.json"));
                            }
                            sync_slot_viewmodels(
                                [&](int slot) -> std::string_view { return loadout.weapon(slot); },
                                [&](int slot) { return loadout.skin_key(slot); },
                                [&](int slot) { return loadout.viewmodel_weapon(slot); });
                            warm_buy_viewmodels(preferences);
                            if (!crosshair) crosshair.emplace(renderer.device(), root, true);
                            if (terrain_load.valid()) {
                                connection.terrain = terrain_load.get();
                                av::log(av::LogLevel::info, std::format(
                                    "Connect: terrain ready {:.0f} ms after connect start",
                                    connect_elapsed_ms(connect_origin)));
                            }
                            av::log(av::LogLevel::info, std::format(
                                "Connect: map and assets {:.0f} ms after connect start",
                                (av::monotonic_ns() - waited_from) / 1'000'000.0));
                        }, {}, [&] {
                            pump_loading_screen(waited_from, 1, true, false);
                        });
                        if (quit_during_load) break;
                        av::log(av::LogLevel::info, std::format(
                            "Room {} ready in {:.0f} ms (map {})", connection.code,
                            (av::monotonic_ns() - waited_from) / 1'000'000.0, connection.map));
                        profile = menus->settings().crosshair;
                        drill_skin = slot_skins[loadout.active()];
                        viewmodel = slot_viewmodels[loadout.active()];
                        active_skin = drill_skin.id;
                        audio.emplace(root, playback, drill_skin.id);
                        update_audio_volume();
                        warm_weapon_audio();
                        (void)audio->start_ambience(connection.map);
                        // A cold map can outlast the short join token.
                        if (!connection.local && !connection.quick_peer) {
                            connecting = std::async(std::launch::async, renew_room_token, root,
                                                    std::move(connection), options.online.lobby);
                            continue;
                        }
                    }
                    online = std::make_unique<OnlineSession>(std::move(connection), root);
                    online->set_opponent_name(menus->room_request.opponent_name);
                    online->set_own_name(menus->duel_identity_name());
                    online->set_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
                    online->set_inspect_clips(inspect_clip_flags());
                    attempted_online_load = 0;
                    staged_online_map.reset();
                    if (!ingame_hud) {
                        ingame_hud.emplace(renderer.device(), root);
                    }
                    displayed.reset();
                    menus->connecting_map = online->map();
                    menus->loading_step = 2;
                    if (options.threaded) start_render_thread(id - 1);
                    menus->error({});
                    menus->set_screen(Screen::playing);
                    previous_frame_time = av::monotonic_ns();
                    first_game_frame = true;
                } catch (const std::exception& error) {
                    if (options.smoke || duel_smoke || (solo && !options.capture)) throw;
                    online.reset();
                    menus->loading_fill = -1;
                    if (map_preload.valid()) {
                        load_off_window_thread([&] {
                            try {
                                (void)map_preload.get();
                            } catch (const std::exception&) {
                            }
                        });
                    }
                    if (menus->screen() == Screen::duel_lobby) {
                        menus->party_state = nullptr;
                        menus->set_screen(Screen::online);
                    }
                    menus->error(error.what());
                }
                menus->connecting = false;
                if (!online) menus->connecting_map.clear();
                map_preload_name.clear();
                connect_started.reset();
                continue;
            }
            if (drill && (drill->playback_active() || drill->playback_finished()) &&
                (action == MenuAction::finish || action == MenuAction::leave || action == MenuAction::start)) {
                stop_render_thread();
                if (audio) audio->stop_ambience();
                drill.reset();
                workshop_score_eligible = false;
                menus->set_screen(Screen::creator);
                continue;
            }
            if (action == MenuAction::finish) {
                if (drill) {
                    if (active_creator_recording) {
                        finish_creator(true);
                    } else show_results({drill->id(), drill->result()});
                }
            } else if (action == MenuAction::leave) {
                if (active_creator_recording) {
                    finish_creator(false);
                } else {
                    if (audio) audio->stop_ambience();
                    menus->set_screen(Screen::drills);
                }
            } else if (action == MenuAction::start || action == MenuAction::resume) {
                workshop_score_eligible = false;
                bool watching = false;
                if (action == MenuAction::start) {
                    if (active_creator_recording) {
                        finish_creator(false);
                        continue;
                    }
                    active_creator_recording = menus->take_creator_launch();
                    menus->recording_selection(active_creator_recording ? &active_creator_recording->drill : nullptr);
                }

                try {
                    const auto load_started = av::monotonic_ns();
                    if (action == MenuAction::start) {
                        menus->connecting_map.clear();
                        menus->loading_step = 0;
                        menus->loading_fill = -1;
                        menus->draw_loading(renderer);
                        const auto chosen = menus->selected();
                        expected_drill_map = chosen.map;
                        const auto launch = menus->drill_launch_config();
                        const auto effective_weapon_utf8 = !launch.start_weapon.empty()
                            ? launch.start_weapon : chosen.weapon;
                        const auto map_id = std::wstring(chosen.map.begin(), chosen.map.end());
                        const auto weapon = std::wstring(
                            effective_weapon_utf8.begin(), effective_weapon_utf8.end());
                        if (audio) audio->stop_ambience();
                        map.reset();
                        loaded_map.clear();
                        map_environment = {};
                        free_camera.reset();
                        viewmodel.reset();
                        drill_skin_status = {};
                        loaded_slot_weapons = {};
                        slot_viewmodels = {};
                        slot_skins = {};
                        slot_load_status = {};
                        weapon_presentations.clear();
                        // A play test can read an isolated Collection selection beside its report.
                        const auto equipped = active_ui_prefs().equipped_skin(effective_weapon_utf8);
                        const auto selected = options.viewmodel.empty()
                            ? std::wstring(equipped.begin(), equipped.end()) : options.viewmodel;
                        load_off_window_thread([&] {
                            if (!map_id.empty()) {
                                const auto pose = map_poses(root / "data", map_id,
                                                            settings.fov_16_9).front();
                                map = std::make_unique<av::StaticMap>(renderer.device(),
                                    map_pack(root, map_id), map_sky(root, map_id));
                                loaded_map.clear();
                                for (const wchar_t ch : map_id) loaded_map.push_back(static_cast<char>(ch));
                                map_environment = pose.environment;
                            }
                            drill_skin = select_drill_skin(root,
                                options.viewmodel.empty() ? weapon : selected, selected);
                            if (!drill_skin.pack.empty()) {
                                try {
                                    viewmodel = std::make_shared<av::Viewmodel>(renderer.device(),
                                        drill_skin.pack, root, drill_skin.id);
                                } catch (const std::exception& error) {
                                    if (options.play_test || !options.viewmodel.empty()) {
                                        throw;
                                    }
                                    av::log(av::LogLevel::warning,
                                            std::format("Viewmodel pack {} failed to load: {}",
                                                        drill_skin.pack.string(), error.what()));
                                    drill_skin_status = {true, error.what()};
                                    drill_skin = select_drill_skin(root,
                                        options.viewmodel.empty() ? weapon : selected, L"");
                                    viewmodel.reset();
                                    if (!drill_skin.pack.empty()) {
                                        try {
                                            viewmodel = std::make_shared<av::Viewmodel>(renderer.device(),
                                                drill_skin.pack, root, drill_skin.id);
                                        } catch (const std::exception& fallback_error) {
                                            av::log(av::LogLevel::warning,
                                                    std::format("Default viewmodel pack {} failed to load: {}",
                                                                drill_skin.pack.string(), fallback_error.what()));
                                            drill_skin = {};
                                            viewmodel.reset();
                                        }
                                    }
                                }
                            }
                            if (!crosshair) crosshair.emplace(renderer.device(), root, true);
                        }, {}, [&] { pump_loading_screen(load_started, 0, false, true); });
                        if (quit_during_load) break;
                    } else if (!drill) {
                        continue;
                    } else if (audio) {
                        (void)audio->start_ambience(menus->selected().map);
                    }
                    if (action == MenuAction::start) {
                        menus->close_buy_menu();
                        const auto chosen = menus->selected();
                        expected_drill_map = chosen.map;
                        const auto launch = menus->drill_launch_config();
                        const int rank = menus->settings().rank;
                        DrillLaunchOptions session_launch{
                            .start_weapon = launch.start_weapon,
                            .secondary_weapon = launch.secondary_weapon,
                            .primary_weapon = launch.primary_weapon,
                            .workshop = menus->take_workshop_origin(),
                            .rank_id = launch.rank_id.empty() ? std::nullopt : std::optional(launch.rank_id),
                            .tweaks = launch.tweaks,
                            .aim_rush = launch.aim_rush,
                            .seed = auto_restart ? std::optional<std::uint32_t>(std::random_device{}()) : std::nullopt,
                        };
                        if (restart_test && auto_restart &&
                            (!session_launch.seed || chosen.id != restart_test_drill_id || !record_saved)) {
                            throw std::runtime_error("Auto restart test validation failed");
                        }
                        auto replay = session_launch.workshop ? session_launch.workshop->replay : nullptr;
                        watching = static_cast<bool>(replay);
                        if (replay) {
                            if (!session_launch.workshop->ranked || !replay->agent() || replay->agent()->empty() ||
                                !replay->movement_ruleset() || replay->movement_ruleset()->empty())
                                throw std::runtime_error("Invalid Workshop replay metadata");
                            session_launch.workshop->account_id.clear();
                        }
                        if (active_creator_recording)
                            session_launch.creator_scene = std::make_shared<av::sim::DrillFile>(std::move(active_creator_recording->file));

                        menus->loading_step = 1;
                        menus->draw_loading(renderer);
                        load_off_window_thread([&] {
                            drill.emplace(root, chosen, rank, replay ? *replay->agent() : menus->ui_prefs().agent,
                                          replay ? *replay->movement_ruleset() : menus->movement_ruleset(), std::move(session_launch));
                            if (replay && (av::sim::agent_name(drill->round().ability_state().agent) != *replay->agent() ||
                                           !drill->begin_playback(std::move(*replay)))) {
                                drill.reset();
                                throw std::runtime_error("Invalid Workshop replay");
                            }
                            if (restart_test && auto_restart) {
                                retry_started = true;
                                record_saved = false;
                            }
                            if (options.walk_log) {
                                drill->set_walk_log(*options.walk_log);
                            }
                            if (active_creator_recording) sync_drill_weapons();
                            else if (!replay) start_with_carry(true);
                            active_skin = drill_skin.id;
                            if (!drill_draw) {
                                drill_draw.emplace(renderer.device(), root);
                            }
                            drill_draw->reset(chosen.map);
                        }, {}, [&] { pump_loading_screen(load_started, 1, false, true); });
                        if (quit_during_load) break;
                        flash_rules = std::make_shared<const av::sim::FlashRules>(
                            drill->flash_rules());
                        audio.emplace(root, playback, drill_skin.id);
                        update_audio_volume();
                        if (!chosen.map.empty()) (void)audio->start_ambience(chosen.map);
                        warm_weapon_audio();
                        if (!kill_banner) {
                            kill_banner.emplace(renderer.device(), root);
                        }
                        if (!ingame_hud) {
                            ingame_hud.emplace(renderer.device(), root);
                        }
                    } else {
                        drill->resume();
                    }
                    profile = menus->settings().crosshair;
                    if (action == MenuAction::start) {
                        finish_loading(load_started, 2);
                        if (quit_during_load) break;
                    }
                    if (options.threaded) {
                        start_render_thread(id - 1);
                    }
                    menus->error({});
                    menus->set_screen(Screen::playing);
                    awaiting_escape_release = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
                    awaiting_agent_release = agent_picker_down(menus->settings().binds, [](unsigned key) {
                        return (GetAsyncKeyState(key) & 0x8000) != 0;
                    });
                    first_game_frame = true;
                    previous_frame_time = av::monotonic_ns();
                    round_started = previous_frame_time;
                    if (action == MenuAction::start) {
                        workshop_score_eligible = !drill->playback_active() && drill->workshop_origin().has_value() &&
                            !options.play_test && !options.smoke && !options.menu_flow &&
                            !options.auto_walk && !options.switch_test && !options.perf_idle &&
                            buy_script.empty() && !carried_loadout;
                        if (!drill->playback_active()) drill->begin_ranked_recording(workshop_score_eligible);
                        if (!online && !active_creator_recording && !options.play_test && !options.smoke &&
                            !options.menu_flow && !options.auto_walk && !options.switch_test &&
                            !options.perf_idle && !options.perf_sweep && buy_script.empty())
                            drill->enable_preaim_analysis();
                    }
                } catch (const std::exception& error) {
                    if (watching) {
                        drill.reset();
                        if (audio) audio->stop_ambience();
                    }
                    if (action == MenuAction::start) (void)menus->take_workshop_origin();
                    if (active_creator_recording) {
                        finish_creator(false);
                        menus->error(error.what());
                        continue;
                    }

                    if (options.menu_flow || options.play_test) {
                        throw;
                    }
                    menus->loading_fill = -1;
                    // A failed launch must not reopen the previous results as a new run.
                    if (action == MenuAction::start) menus->set_screen(watching ? Screen::creator : Screen::drills);
                    menus->error(error.what());
                }
            }
            if (drill && !drill->result().complete && !drill->result().playerDied &&
                action != MenuAction::finish && action != MenuAction::leave) {
                drill->advance_angle_aids(menus->settings(), false);
            }
            continue;
        }
        Frame frame{id};
        frame.viewmodel = viewmodel;
        if (!pace_online && render_thread) {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.slot_wait_ns : nullptr);
            if (!render_thread->wait_for_slot(id)) {
                if (window.closed()) {
                    break;
                }
                input.drain(false);
                Sleep(16);
                continue;
            }
        } else if (!pace_online && !minimized) {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.dxgi_wait_ns : nullptr);
            AV_TRACY_ZONE("Main::wait_for_frame");
            renderer.wait_for_frame();
        }
        frame.trace.record(FrameStep::sleep);
        {
            AV_TRACY_ZONE("Latency::sleep");
            latency.sleep();
        }
        if (render_thread && !pace_online) {
            render_thread->begin(id);
        }
        marker(frame, FrameStep::simulation_start, LatencyMarker::simulation_start);
#ifdef AIMVAL_FRAME_WARP
        if (warp_benchmark) frame.benchmark_sim_start_ns = av::monotonic_ns();
#endif
        frame.trace.record(FrameStep::pump_messages);
        {
            AV_TRACY_ZONE("Window::pump_messages");
            if (!window.pump_messages()) {
                break;
            }
        }
        // The window pump leaves WM_INPUT queued, so the drain below is the first read of this
        // frame's mouse reports. Reflex INPUT_SAMPLE belongs just ahead of that read.
        marker(frame, FrameStep::input_sample, LatencyMarker::input_sample);
        frame.trace.record(FrameStep::drain);
        input.set_smooth_aim(player_settings().smooth_aim);
        input.set_standard_retrieval(standard_raw_input);
        const auto drain_input = [&]() -> const av::InputSample& {
            AV_TRACY_ZONE("Input::drain");
            return input.drain(options.capture && !ui_overlay);
        };
#ifdef AIMVAL_FRAME_WARP
        auto raw = drain_input();
        if (options.capture && window.focused() && !ui_overlay) {
            raw.prepend(late_input);
        }
        late_input = {};
#else
        const auto& raw = drain_input();
#endif
        av::InputSample switch_sample;
        if (options.switch_test && drill && switch_stage < switch_stages.size()) {
            const auto& stage = switch_stages[switch_stage];
            const double now = drill->result().time;
            const auto key = menus->settings().binds.at(stage.action).at(0).get<unsigned>();
            if (!switch_down && now >= stage.press) {
                switch_sample.edges.push_back({key, true, 0});
                switch_down = true;
            } else if (switch_down && !switch_up && now >= stage.press + .1) {
                switch_sample.edges.push_back({key, false, 0});
                switch_up = true;
            } else if (switch_up && now >= stage.capture) {
                switches.push_back({{"action", stage.action},
                                    {"slot", drill->active_slot()},
                                    {"weapon", drill->active_weapon()},
                                    {"viewmodel_weapon", drill->viewmodel_weapon()},
                                    {"skin", active_skin},
                                    {"equip_seconds", drill->equip_seconds()},
                                    {"ready_seconds", drill->weapon_ready_seconds()},
                                    {"magazine", drill->magazine()},
                                    {"shots", drill->result().shots}});
                test_signal(stage.signal);
                Sleep(300); // Hold the drawn slot for the external window capture.
                ++switch_stage;
                switch_down = switch_up = false;
            }
        }
        auto scripted = options.play_test && !options.switch_test &&
                              !options.play_test_fixed_step && !options.perf_idle && !options.auto_walk
            && buy_script.empty() && !drill_idle_test
            ? drill->scripted_input(menus->settings(), settings) : av::InputSample{};
        if (options.death_shot && options.play_test) {
            const auto& fire_keys = menus->settings().binds.at("fire");
            std::erase_if(scripted.edges, [&](const auto& edge) {
                return std::ranges::any_of(fire_keys, [&](const auto& key) { return key == edge.key; });
            });
        }
        av::InputSample buy_script_sample;
        bool buy_script_open = false;
        const auto* script_duel = !buy_script.empty() && online && online->client().latest().duel
            ? &*online->client().latest().duel : nullptr;
        const bool script_phase_ready = buy_script_phase.empty() || (script_duel &&
            ((buy_script_phase == "freeze" && script_duel->phase == av::net::DuelPhase::freeze) ||
             (buy_script_phase == "fight" && script_duel->phase == av::net::DuelPhase::fight)));
        if (menus && buy_script_step <= buy_script.size() && !buy_script.empty() &&
            script_phase_ready && (online ? online->can_buy() : drill && drill->result().time > 3)) {
            const auto now = av::monotonic_ns();
            if (!buy_script_next) buy_script_next = now + buy_script_interval;
            if (now >= buy_script_next) {
                buy_script_next = now + buy_script_interval;
                const auto step = buy_script_step < buy_script.size()
                    ? buy_script[buy_script_step] : std::string("end");
                ++buy_script_step;
                av::log(av::LogLevel::info, std::format(
                    "Buy script {}: menu={} pause={} capture_wanted={} phase={} status={}", step,
                    menus->buy_menu_open(), menus->match_overlay_open(),
                    !ui_overlay,
                    script_duel ? static_cast<int>(script_duel->phase) : -1,
                    online ? online->status() : std::string()));
                if (step == "open") {
                    const auto key = menus->settings().binds.at("buyMenu").at(0).get<unsigned>();
                    buy_script_sample.edges.push_back({key, true, 0});
                    buy_script_open = true;
                } else if (step == "escape" || step == "b") {
                    PostMessageW(window.handle(), WM_KEYDOWN,
                                 step == "b" ? 'B' : VK_ESCAPE, 1);
                } else if (step.starts_with("map:")) {
                    // The overlay's Switch map button path.
                    menus->request_match_overlay(MatchOverlayAction::change_map, step.substr(4));
                } else if (step.starts_with("buy:")) {
                    menus->request_buy(step.substr(4));
                }
            }
        }
        // Index the sweep by submission order. The render worker owns the visible frame count.
        av::InputSample sweep_sample;
        if (options.perf_sweep) {
            constexpr double tau = 6.283185307179586;
            const double phase = tau * static_cast<double>(id - 1);
            sweep_sample.dx = std::llround(7.0 * std::cos(phase / 600.0));
            sweep_sample.dy = std::llround(2.0 * std::cos(phase / 900.0));
        }
        const auto& sample = buy_script_open ? buy_script_sample
            : options.perf_sweep ? sweep_sample
            : options.switch_test ? switch_sample
            : options.play_test ? scripted : raw;
#ifdef AIMVAL_FRAME_WARP
        if (warp_benchmark) frame.benchmark_sample_ns = av::monotonic_ns();
#endif
        const bool suppress_escape = awaiting_escape_release;
        const bool tabHeld = window.focused() && (GetAsyncKeyState(VK_TAB) & 0x8000);
        if (!tabHeld) dismissedRoster = false;
        const bool testRoster = online && arena_shot_dir && !arena_roster_shot &&
            (arena_waiting_shot || arena_paired_shot);
        static const bool testScoreboard = std::getenv("AIMVAL_TEST_SCOREBOARD") != nullptr;
        const bool showArenaRoster = online && !online->client().roster().empty();
        const ScoreboardMode scoreboardMode = scoreboard_mode_for(
            drill.has_value(), online != nullptr,
            online && online->client().in_arena(),
            online && online->duel_state().has_value(),
            online && online->pvp_mode());
        const bool uiOverlayOpen = menus && (menus->match_overlay_open() || menus->buy_menu_open());
        const bool showRoster = scoreboard_visible(scoreboardMode, window.focused(), tabHeld,
            testRoster || testScoreboard, uiOverlayOpen, dismissedRoster);
        if (online && capture_watch && arena_roster_shot && online->client().latest().arenaWaiting &&
            !online->client().watching() && online->seconds() - watchAttempt > .5) {
            for (const auto& row : online->client().roster()) {
                if (!row.opponent) continue;
                online->arena_choice(av::net::ArenaChoice::watch, row.session);
                watchAttempt = online->seconds();
                break;
            }
        }
        constexpr int visibleRows = 16;
        if (!showRoster) rosterSession = 0;
        if (showRoster && scoreboardMode == ScoreboardMode::arena && showArenaRoster) {
            const auto& roster = online->client().roster();
            const auto self = online->client().id();
            const auto current = std::ranges::find(roster, rosterSession ? rosterSession : self,
                                                   &av::net::ArenaRow::session);
            if (current != roster.end()) rosterSelection = static_cast<int>(current - roster.begin());
            rosterSelection -= sample.wheel;
            for (const auto& edge : sample.edges) {
                if (!edge.down) continue;
                if (edge.key == VK_UP) --rosterSelection;
                if (edge.key == VK_DOWN) ++rosterSelection;
                if (edge.key == VK_PRIOR) rosterSelection -= visibleRows;
                if (edge.key == VK_NEXT) rosterSelection += visibleRows;
                if (edge.key == VK_HOME) rosterSelection = 0;
                if (edge.key == VK_END) rosterSelection = int(roster.size()) - 1;
                if (edge.key == 'K') followSkins = !followSkins;
                if (edge.key == 'H') followCrosshair = !followCrosshair;
                if (edge.key >= '1' && edge.key <= '6' && (online->allowed_agents() & (1u << (edge.key - '0'))))
                    online->select_agent(static_cast<av::sim::AgentId>(edge.key - '0'));
                if (online->client().latest().arenaWaiting) {
                    if (edge.key == 'P') online->arena_choice(av::net::ArenaChoice::practice);
                    if (edge.key == 'F') online->arena_choice(av::net::ArenaChoice::roam);
                }
                if (edge.key == VK_RETURN && rosterSelection >= 0 && rosterSelection < int(roster.size())
                    && roster[rosterSelection].opponent && roster[rosterSelection].opponent != self
                    && roster[rosterSelection].session != self)
                    online->arena_choice(av::net::ArenaChoice::watch, roster[rosterSelection].session);
            }
            rosterSelection = std::clamp(rosterSelection, 0, int(roster.size()) - 1);
            rosterSession = roster[rosterSelection].session;
            rosterStart = std::clamp(rosterStart, rosterSelection - visibleRows + 1, rosterSelection);
        }
        if (menus && online) {
            if (match_chat_request.valid() &&
                match_chat_request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                try {
                    auto response = match_chat_request.get();
                    const auto fresh = menus->duel_chat.absorb(response);
                    if (fresh.others && audio) (void)audio->ui_sound("chat");
                    const auto& lines = menus->duel_chat.lines();
                    for (auto i = lines.size() - std::min(fresh.lines, lines.size()); i < lines.size(); ++i)
                        av::log(av::LogLevel::info, std::format("Match chat: {}: {}", lines[i].name, lines[i].text));
                } catch (const std::exception& error) {
                    av::log(av::LogLevel::warning, std::format("Match chat: {}", error.what()));
                }
            }
            const bool chat_ready = !menus->party_state.is_null() && menus->duel_chat.supported();
            if (!match_chat_request.valid() && chat_ready) {
                auto text = menus->take_match_chat();
                if (text.empty() && test_match_chat && !std::exchange(test_match_chat_sent, true))
                    text = test_match_chat;
                const auto now = std::chrono::steady_clock::now();
                if (!text.empty() || now >= next_match_chat_poll) {
                    nlohmann::json command{{"op", text.empty() ? "poll" : "chat"},
                                           {"code", menus->party_state.at("code")},
                                           {"ticket", menus->party_state.at("ticket")},
                                           {"chatSince", menus->duel_chat.cursor()}};
                    if (!text.empty()) command["text"] = std::move(text);
                    match_chat_request = std::async(std::launch::async, duel_lobby_request, root,
                                                    std::move(command), options.online.lobby);
                    next_match_chat_poll = now + std::chrono::seconds(1);
                }
            }
            const auto& chat_keys = menus->settings().binds.find("allChat");
            const bool chat_bind = chat_keys != menus->settings().binds.end() && chat_keys->is_array() &&
                std::ranges::any_of(sample.edges, [&](const av::KeyEdge& edge) {
                    return edge.down && edge.key != 0 &&
                        std::ranges::any_of(*chat_keys, [&](const nlohmann::json& key) { return key == edge.key; });
                });
            if (chat_ready && !match_chat && !ui_overlay && !showRoster && chat_bind &&
                (GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
                menus->open_match_chat();
                input.drain(false);
                continue;
            }
        }
        if (std::exchange(match_chat_was_open, match_chat) && !match_chat) first_game_frame = true;
        const bool pressed_buy_bind = menus && !match_chat && !showRoster && !(online && online->client().watching()) &&
            std::ranges::any_of(sample.edges,
            [&](const av::KeyEdge& edge) {
                return edge.down && edge.key != awaiting_buy_release &&
                    matches_buy_bind(menus->settings().binds, edge.key);
            });
        if (awaiting_buy_release && !(GetAsyncKeyState(awaiting_buy_release) & 0x8000)) {
            awaiting_buy_release = 0;
        }
        if (awaiting_escape_release && !(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) {
            awaiting_escape_release = false;
        }
        if (awaiting_agent_release && menus && !agent_picker_down(menus->settings().binds, [](unsigned key) {
                return (GetAsyncKeyState(key) & 0x8000) != 0;
            })) {
            awaiting_agent_release = false;
        }
        if (match_chat && std::ranges::any_of(sample.edges, [&](const av::KeyEdge& edge) {
                return edge.down && std::ranges::find(exit_keys, edge.key) != exit_keys.end();
            })) {
            menus->close_match_chat();
            awaiting_escape_release = true;
            input.drain(false);
            continue;
        }
        const bool flow_pause = options.menu_flow &&
            ((flow_step == 1 && id == 7) || (flow_step == 2 && id == 13));
        if (flow_pause || std::ranges::any_of(sample.edges, [&](const av::KeyEdge& edge) {
            return !suppress_escape && edge.down &&
                std::ranges::find(exit_keys, edge.key) != exit_keys.end();
        })) {
            if (!menus) {
                break;
            }
            if (flow_pause) {
                stop_render_thread();
                if (audio) {
                    audio->mixer.stop();
                }
                menus->set_practice_held_key(drill && !online ? drill->skin_key() : std::string{});
                if (flow_step == 1) {
                    if (const char* requested = std::getenv("AIMVAL_TEST_PRACTICE_SKIN"); requested && *requested) {
                        if (!drill || online) throw std::runtime_error("Practice skin test requires a local drill");
                        const auto* session = &*drill;
                        const int slot = drill->active_slot();
                        const std::string key = drill->skin_key();
                        const std::string weapon = drill->active_weapon();
                        const std::string drill_id = drill->id();
                        const auto previous_model = slot_viewmodels[slot];
                        const std::string previous_id = slot_skins[slot].id;
                        if (std::string_view(requested) == "default" || previous_id == requested ||
                            !menus->try_practice_skin(key, requested) || !slot_viewmodels[slot] ||
                            slot_viewmodels[slot] == previous_model || slot_skins[slot].id != requested ||
                            &*drill != session || drill->id() != drill_id ||
                            drill->active_slot() != slot || drill->active_weapon() != weapon) {
                            throw std::runtime_error("Practice skin change regression failed");
                        }
                        const auto changed_model = slot_viewmodels[slot];
                        const auto cache = weapon_presentations.find(weapon);
                        if (cache == weapon_presentations.end() || cache->second.model != changed_model ||
                            cache->second.skin.id != requested ||
                            menus->try_practice_skin(key, "__aimval_nonexistent_skin_test__") ||
                            slot_viewmodels[slot] != changed_model || slot_skins[slot].id != requested ||
                            weapon_presentations.at(weapon).model != changed_model ||
                            weapon_presentations.at(weapon).skin.id != requested ||
                            &*drill != session || drill->id() != drill_id ||
                            drill->active_slot() != slot || drill->active_weapon() != weapon) {
                            throw std::runtime_error("Practice skin rejection regression failed");
                        }
                        practice_skin_test = {{"weapon", weapon}, {"key", key}, {"slot", slot},
                            {"previous_id", previous_id}, {"id", requested},
                            {"changed", true}, {"invalid_rejected", true}};
                    }
                }
                menus->escape();
                input.drain(false);
                continue;
            }
            if (!showRoster && online && online->client().watching() && !menus->match_overlay_open()) {
                online->arena_choice(av::net::ArenaChoice::roam);
                dismissedRoster = awaiting_escape_release = true;
                continue;
            }
            if (showRoster) {
                dismissedRoster = awaiting_escape_release = true;
                continue;
            }
            if (menus->buy_menu_open()) {
                dismiss_buy_menu(VK_ESCAPE);
                input.drain(false);
                continue;
            }
            if (menus->match_overlay_open()) {
                menus->close_match_overlay();
                if (drill) drill->resume();
                previous_frame_time = av::monotonic_ns();
                first_game_frame = true;
            } else {
                menus->set_match_controls(online ? online_match_controls() : local_match_controls());
                workshop_score_eligible = false;
                menus->open_match_overlay();
            }
            awaiting_escape_release = true;
            input.drain(false);
            continue;
        }
        if (menus && !online && !options.menu_flow && !options.play_test && !awaiting_agent_release &&
            std::ranges::any_of(sample.edges, [&](const av::KeyEdge& edge) {
                return edge.down && agent_picker_down(menus->settings().binds, [&](unsigned key) { return key == edge.key; });
            })) {
            stop_render_thread();
            if (audio) {
                audio->mixer.stop();
            }
            workshop_score_eligible = false;
            menus->open_agent_picker();
            input.drain(false);
            awaiting_agent_release = true;
            continue;
        }
        if (menus && online) {
            const auto& duel = online->client().latest().duel;
            const bool can_buy = online->can_buy();
            if (options.buy_menu && !buy_capture_opened && can_buy &&
                duel->phase == av::net::DuelPhase::fight && duel->round >= buy_capture_scene) {
                buy_capture_opened = true;
                menus->set_buy_state(duel_buy_state());
                menus->open_buy_menu();
            } else if (menus->buy_menu_open()) {
                if (!can_buy || pressed_buy_bind) {
                    dismiss_buy_menu(0);
                    input.drain(false);
                    continue;
                }
                // The snapshot can confirm armor or a gun after the menu opened.
                menus->set_buy_state(duel_buy_state());
            } else if (pressed_buy_bind && duel && !menus->match_overlay_open()) {
                if (can_buy) {
                    menus->set_buy_state(duel_buy_state());
                    menus->open_buy_menu();
                    input.drain(false);
                    continue;
                }
                refuse_buy();
            }
        } else if (menus && drill && (pressed_buy_bind ||
                   (options.buy_menu && !buy_capture_opened && drill->result().time > 3))) {
            buy_capture_opened = true;
            if (menus->buy_menu_open()) {
                dismiss_buy_menu(0);
                input.drain(false);
                continue;
            }
            if (!drill->result().complete && !drill->result().playerDied) {
                if (drill->buy_allowed()) {
                    if (menus->match_overlay_open()) menus->close_match_overlay();
                    menus->set_buy_state(drill_buy_state());
                    menus->open_buy_menu();
                    input.drain(false);
                    continue;
                }
                refuse_buy();
            }
        }
        if (options.auto_walk && (drill || online)) {
            const auto now_ns = av::monotonic_ns();
            const double dt = frame_dump ? dump_step
                : walk_clock_ns ? double(now_ns - *walk_clock_ns) / 1e9 : 0;
            walk_clock_ns = now_ns;
            bool live = false;
            if (drill) {
                live = !drill->result().complete && !drill->result().playerDied;
            } else {
                const auto& duel = online->client().latest().duel;
                live = online->client().snapshot_count() &&
                    (!duel || duel->phase == av::net::DuelPhase::fight);
            }
            if (walk_age >= 0) walk_age += dt;
            else if (live) walk_age = 0;
            // A one second settle after the round goes live, so spawn and buy states are done.
            const double walked = walk_age - 1;
            const bool was_walking = walking;
            walking = walk_age >= 1 && walked < options.auto_walk->seconds;
            if (walking && !was_walking) {
                if (const auto& view = options.auto_walk->view) {
                    if (drill) drill->set_view_angles((*view)[0], (*view)[1]);
                    else online->set_view_angles((*view)[0], (*view)[1]);
                }
            }
            // AIMVAL_FRAME_DUMP_IDLE=1 dumps the same frames with no move input, a static camera.
            static const bool dump_idle = std::getenv("AIMVAL_FRAME_DUMP_IDLE") != nullptr;
            const int forward = walking && !dump_idle ? options.auto_walk->forward : 0;
            const int strafe = walking && !dump_idle ? options.auto_walk->strafe : 0;
            static const bool auto_crouch = std::getenv("AIMVAL_TEST_CROUCH") != nullptr;
            static const bool auto_jump = std::getenv("AIMVAL_TEST_JUMP") != nullptr;
            if (drill) {
                drill->set_auto_move(forward, strafe);
                drill->set_auto_fire(options.auto_fire && walking);
            } else {
                online->set_auto_move(forward, strafe);
                std::uint32_t buttons = 0;
                if (auto_crouch) buttons |= static_cast<std::uint32_t>(av::sim::MoveButton::crouch);
                if (auto_jump) buttons |= static_cast<std::uint32_t>(av::sim::MoveButton::jump);
                online->set_auto_buttons(walking ? buttons : 0);
            }
            if (walking && !buy_script.empty()) {
                // Buy and movement check: log the local position twice a second.
                static std::uint64_t last_position_log = 0;
                if (now_ns - last_position_log > 500'000'000) {
                    last_position_log = now_ns;
                    const auto feet = drill ? drill->local_feet() : std::array<float, 3>{
                        static_cast<float>(online->client().predicted().movement.position.x),
                        static_cast<float>(online->client().predicted().movement.position.y),
                        static_cast<float>(online->client().predicted().movement.position.z)};
                    av::log(av::LogLevel::info, std::format(
                        "Walk position {:.2f} {:.2f} {:.2f} weapon={} skins={}/{}/{} menu={}",
                        feet[0], feet[1], feet[2],
                        drill ? drill->active_weapon() : loaded_online_weapon,
                        slot_skins[0].id, slot_skins[1].id, slot_skins[2].id,
                        menus->buy_menu_open()));
                }
            }
            if (walk_age >= 0 && walked >= options.auto_walk->seconds + .5) break;
        }
        frame.trace.record(FrameStep::apply_look);
        const av::InputSample empty;
        const bool first_game_input = std::exchange(first_game_frame, false);
        const bool suppress_game_input = ui_overlay || match_chat || (first_game_input && !options.play_test);
        av::InputSample inspect_test_sample;
        if (inspect_test_delay >= 0 && !inspect_test_done && !suppress_game_input && menus &&
            (drill || online)) {
            const auto now = av::monotonic_ns();
            if (!inspect_test_from) inspect_test_from = now;
            if (static_cast<double>(now - *inspect_test_from) / 1e9 >= inspect_test_delay) {
                const auto key = menus->settings().binds.at("inspect").at(0).get<unsigned>();
                inspect_test_sample.edges.push_back({key, true, 0});
                inspect_test_sample.edges.push_back({key, false, 0});
                inspect_test_done = true;
                inspect_test_active = true;
                inspect_test_log_frames = 3;
            }
        }
        const bool was_overlay = movement_overlay;
        const bool roster_overlay = scoreboard_suppresses_combat(scoreboardMode, showRoster, showArenaRoster);
        movement_overlay = (buy_menu || roster_overlay || match_chat) && !match_overlay && options.capture && window.focused();
        const bool restore_movement = was_overlay && first_game_input && !match_overlay &&
            options.capture && window.focused();
        auto movement = (movement_overlay && !match_chat) || restore_movement
            ? overlay_movement(player.binds, [](unsigned key) { return (GetAsyncKeyState(key) & 0x8000) != 0; })
            : av::InputSample{};
        if (roster_overlay && !buy_menu && !suppress_game_input) {
            movement.dx = sample.dx;
            movement.dy = sample.dy;
        }
        if (movement_overlay && !was_overlay && drill) drill->resume();
        if (restore_movement) input.sync_movement(movement);
        av::InputSample melee_test_sample;
        if (melee_test && online && !suppress_game_input) {
            const auto& duel = online->client().latest().duel;
            if (duel && (duel->phase == av::net::DuelPhase::freeze ||
                         duel->phase == av::net::DuelPhase::fight)) {
                const auto action = online->active_slot() == 2 ? "ads" : "equipMelee";
                const auto key = menus->settings().binds.at(action).at(0).get<unsigned>();
                melee_test_sample.edges.push_back({key, true, 0});
                melee_test_sample.edges.push_back({key, false, 0});
            }
        }
        const auto& game_input = suppress_game_input ? empty
            : !melee_test_sample.edges.empty() ? melee_test_sample
            : !inspect_test_sample.edges.empty() ? inspect_test_sample : sample;
        const auto log_inspect_test = [&](const av::ViewmodelInput& view_input, std::string_view weapon) {
            if (inspect_test_log_frames == 0 || --inspect_test_log_frames != 0) return;
            inspect_test_active = false;
            av::log(av::LogLevel::info, std::format(
                "Inspect test: weapon={} clips=[{},{},{}] skins=[{},{},{}] inspect_seconds={} result={}",
                weapon,
                slot_viewmodels[0] && slot_viewmodels[0]->has_inspect(),
                slot_viewmodels[1] && slot_viewmodels[1]->has_inspect(),
                slot_viewmodels[2] && slot_viewmodels[2]->has_inspect(),
                slot_skins[0].id, slot_skins[1].id, slot_skins[2].id,
                view_input.inspect_seconds, view_input.inspect_seconds >= 0 ? "inspecting" : "rejected"));
        };
        if (drill) {
            drill->apply_input(movement_overlay || restore_movement ? movement : game_input,
                               menus->settings(), settings);
        } else if (!online) {
            view.apply_look(game_input, settings.yaw_per_count * settings.sens,
                            settings.pitch_limit);
            frame.yaw = view.yaw;
            frame.pitch = view.pitch;
        }
        if (free_camera) {
            free_camera->step(game_input, frame.yaw, frame.pitch);
            frame.map_camera = free_camera->camera();
#ifdef AIMVAL_FRAME_WARP
            if (warp_benchmark) {
                frame.map_camera.fov_16_9 = 42.f;
                frame.map_camera.yaw = benchmark_yaw + 0.09f * std::sin(float(frame.id) / 18.f);
                if (benchmark_warp || benchmark_source) frame.map_camera.yaw -= 0.035f;
                if (frame_dump && frame.id > 30) frame.dump_index = unsigned(frame.id - 31);
            }
#endif
        }
        frame.dx = sample.dx;
        frame.dy = sample.dy;
        frame.trace.record(FrameStep::advance);
        bool fired = false;
        std::optional<SessionPresentation> presentation;
        {
            AV_TRACY_ZONE("Sim::frame");
        const bool left_handed = options.weapon_view.left_handed ||
            (menus ? menus->settings().left_handed
                   : options.player && options.player->left_handed);
        if (audio) update_audio_volume();
        if (drill) {
            const auto now = av::monotonic_ns();
            if (!match_overlay) {
                const auto switch_start = av::monotonic_ns();
                const int previous_slot = drill->active_slot();
                const bool fast_test = options.play_test && !options.smoke && !options.auto_walk &&
                                       !drill_idle_test &&
                                       now - round_started > 2'500'000'000;
                const auto elapsed = frame_dump ? dump_step
                    : options.play_test_fixed_step || options.switch_test
                    ? av::sim::tick_seconds
                    : fast_test ? .1
                    : std::min(.1, static_cast<double>(now - previous_frame_time) / 1e9);
                {
                    AV_TRACY_ZONE("Drill::advance");
                    drill->advance(elapsed, audio ? &*audio : nullptr);
                }
                log_inspect_test(drill->weapon_view(), drill->active_weapon());
                fired = drill->fired();
                if (options.switch_test && previous_slot != drill->active_slot()) {
                    switch_timings.push_back({{"slot", drill->active_slot()},
                        {"milliseconds", double(av::monotonic_ns() - switch_start) / 1e6}});
                }
            }
            previous_frame_time = now;
            const double alpha = drill->alpha();
            presentation.emplace(drill->presentation());
            frame.map_camera = drill->camera(settings.fov_16_9, alpha);
            if (!drill->result().complete && !drill->result().playerDied) {
                drill->advance_angle_aids(player_settings(), true);
            }
            if (drill->angle_aids().any() || drill->used_unranked_aids())
                workshop_score_eligible = false;
            drill->apply_angle_aids(presentation->hud, frame.map_camera,
                                    float(renderer.width()) / float(renderer.height()));
            frame.weapon = drill->weapon_view(alpha);
            frame.weapon.gun_buddy = menus ? menus->equipped_buddy(drill->skin_key()) : "none";

            frame.script_target = drill->script_seeing_target();
            frame.script_shots = drill->script_shots();
            frame.hit_roll_stage = drill->hit_roll_test_stage();
            frame.drill_seconds = drill->result().time;
            // AIMVAL_BOT_TICK_POSE=1 restores the tick time bot pose and clock, to A/B the fix.
            static const bool tick_time = std::getenv("AIMVAL_BOT_TICK_POSE") != nullptr;
            frame.agent_seconds = tick_time ? -1 : drill->render_seconds(alpha);
            frame.flash_rules = flash_rules;
            frame.blind = drill->blind();
            frame.nearsight = drill->nearsight();
            const auto throws = drill->flash_throws();
            frame.flash_throws.assign(throws.begin(), throws.end());
            const auto xray_id = drill->next_bot_xray_id(presentation->hud.bot_order);
            frame.abilities = drill->round().ability_state();
            frame.special = drill->round().special();
            const auto& cloud = frame.abilities.cloudburst;
            const auto& cloud_rules = drill->round().cloudburst_rules();
            const auto cloud_tick = static_cast<std::int64_t>(drill->round().tick());
            frame.drill_tick = cloud_tick;
            if (cloud.phase == 2) {
                const double age = (cloud_tick - cloud.since + alpha) * av::sim::tick_seconds;
                const auto f = av::map_forward(frame.map_camera.yaw, frame.map_camera.pitch);
                const av::sim::Vec3 forward{f[0], f[1], f[2]};
                const auto right = glm::normalize(glm::cross(forward, av::sim::Vec3{0, 1, 0}));
                const auto up = glm::cross(right, forward);
                const auto offset = (right * -.28 + up * -.22) * std::max(0.0, 1 - age / .2);
                frame.clouds.push_back({cloud.position + cloud.velocity * (alpha * av::sim::tick_seconds)
                                        + offset, .12, age, 0, true});
            }
            for (const auto& zone : cloud.zones) {
                const auto age = cloud_tick - zone.bornTick;
                if (zone.bornTick < 0) continue;
                const auto scale = av::sim::cloudburst_scale(cloud_rules, age);
                if (scale <= .002) continue;
                const double seconds = age * av::sim::tick_seconds;
                const double tele = (age - (cloud_rules.lifeTicks - cloud_rules.telegraphTicks))
                    * av::sim::tick_seconds;
                frame.clouds.push_back({zone.position, cloud_rules.radius * scale, seconds,
                                        tele > 0 ? .5 + .5 * std::sin(tele * 26) : 0, false});
            }
            frame.living_bots.reserve(drill->bots().size());
            for (const auto& bot : drill->bots()) {
                if (bot.alive) {
                    frame.living_bots.push_back({bot.id, bot.position + bot.offset, bot.isoShield});
                }
                const auto dead_age = bot.deathTick && *bot.deathTick >= bot.bornTick && !bot.alive
                    ? std::optional<double>((drill->round().tick() - *bot.deathTick) * av::sim::tick_seconds)
                    : std::nullopt;
                if (bot.visible && (bot.alive || dead_age)) {
                    if (bot.alive) ++frame.visible_bots;
                    av::sim::DrillBodies::Shapes buffer;
                    // Bots are drawn at render time, like the camera, not at the tick pose.
                    const auto pose = drill->bot_draw_pose(bot, alpha);
                    const auto shapes =
                        drill->bodies().place(*bot.body, pose, buffer);
                    frame.blood_anchors.push_back(blood_anchor_pose(bot.id, pose.yaw, shapes));
                    if (bot.body->shape != av::sim::BodyShape::sphere && drill_draw->has_agents()) {
                        av::agents::Instance agent{bot.id, bot.bornTick,
                            glm::vec3(pose.position), float(pose.yaw),
                            float(bot.scale * bot.body->hitbox_scale()), float(pose.crouch),
                            bot.body->look ? std::string_view(*bot.body->look) : std::string_view{},
                            bot.body->animation_motion(),
                            bot.body->weapon ? std::string_view(*bot.body->weapon)
                                             : std::string_view{},
                            bot.body->weaponPose == "ads"};
                        agent.outline_color =
                            static_cast<unsigned>(player_settings().enemy_highlight);
                        agent.xray = xray_id && bot.id == *xray_id;
                        if (dead_age) {
                            agent.position = drop_dead_to_ground(
                                drill->camera_world(), agent.position, *dead_age);
                            agent.death_region = static_cast<unsigned>(bot.deathZone);
                            agent.death_damage = static_cast<float>(bot.deathDamage);
                            agent.death_from = glm::vec3(bot.deathFrom);
                            apply_agent_death_presentation(
                                agent, *dead_age, menus->settings().bot_ragdoll);
                        } else {
                            place_agent_head(agent, shapes, drill->bodies());
                        }
                        frame.agents.push_back(agent);
                        continue;
                    }
                    frame.shapes.insert(frame.shapes.end(), shapes.begin(), shapes.end());
                }
            }
            // Cap drill corpse pucks at 16, removing the oldest first.
            constexpr std::size_t max_drill_pucks = 16;
            std::vector<std::pair<float, std::size_t>> pucks;
            for (std::size_t i = 0; i < frame.agents.size(); ++i) {
                if (frame.agents[i].corpse_puck) {
                    pucks.emplace_back(frame.agents[i].puck_age, i);
                }
            }
            if (pucks.size() > max_drill_pucks) {
                std::ranges::sort(pucks, std::greater<>{}, &std::pair<float, std::size_t>::first);
                std::vector<std::size_t> drop_indices;
                drop_indices.reserve(pucks.size() - max_drill_pucks);
                for (std::size_t k = 0; k < pucks.size() - max_drill_pucks; ++k) {
                    drop_indices.push_back(pucks[k].second);
                }
                std::ranges::sort(drop_indices, std::greater<>{});
                for (const auto idx : drop_indices) {
                    frame.agents.erase(frame.agents.begin() + static_cast<std::ptrdiff_t>(idx));
                }
            }
        } else if (online) {
            const auto now = av::monotonic_ns();
            std::optional<av::net::ShotView> seen;
            {
                std::scoped_lock lock(displayed_mutex);
                seen = displayed;
            }
            // Reset held combat keys once before accepting movement under the overlay.
            const bool allow_input = movement_overlay ? was_overlay
                : restore_movement || (options.capture && window.focused() && !suppress_game_input);
            {
                AV_TRACY_ZONE("Online::step");
                fired = online->step(movement_overlay || restore_movement ? movement : game_input,
                    menus->settings(), settings,
                    frame_dump ? dump_step : static_cast<double>(now - previous_frame_time) / 1e9,
                    seen, allow_input ||
                        inspect_test_active || !melee_test_sample.edges.empty(),
                    audio ? &*audio : nullptr);
            }
            log_inspect_test(online->weapon_view(), online->start_weapon());
            frame.drill_seconds = online->seconds();
            frame.agent_seconds = online->render_seconds(online->alpha());
            previous_frame_time = now;
            if (match_overlay) menus->set_match_controls(online_match_controls());
            if (show_duel_summary()) continue;
            const auto& client = online->client();
            if (!online->handles_disconnect() && client.status() == av::net::Client::Status::timedOut) {
                stop_render_thread();
                online.reset();
                staged_online_map.reset();
                menus->set_screen(Screen::online);
                menus->error("Game server connection timed out");
                if (options.smoke || duel_smoke || (solo && !options.capture)) {
                    throw std::runtime_error("Game server connection timed out");
                }
                continue;
            }
            frame.observing = online->client().watching() != 0;
            const auto& wire = online->client().observed_crosshair();
            if (wire != observedWire) {
                observedWire = wire;
                auto decoded = decode_observer_crosshair(wire);
                observedProfile = decoded.is_object() ?
                    std::make_shared<const nlohmann::json>(std::move(decoded)) : nullptr;
            }
            if (frame.observing && followCrosshair) frame.observed_profile = observedProfile;
            const auto skins = frame.observing && followSkins ?
                online->client().observed_skins() : av::net::SlotSkins{};
            const bool changedSkins = observedSkins != skins;
            if (changedSkins) {
                observedSkins = skins;
                loaded_slot_weapons = {};
                weapon_presentations.clear();
            }
            if (changedSkins || online->start_weapon() != loaded_online_weapon) {
                if (frame.observing && followSkins) {
                    UiPreferences target;
                    for (int slot = 0; slot < 3; ++slot) {
                        const auto key = online->skin_key(slot);
                        const auto weapon = online->slot_weapon(slot);
                        if (weapon.empty()) continue;
                        target.equip_skin(key, skins[slot]);
                        load_weapon(weapon, key, online->viewmodel_weapon(slot), target, false);
                    }
                }
                sync_slot_viewmodels(
                    [&](int slot) { return online->slot_weapon(slot); },
                    [&](int slot) { return online->skin_key(slot); },
                    [&](int slot) { return online->viewmodel_weapon(slot); });
                loaded_online_weapon = online->start_weapon();
                if (!frame.observing)
                    online->set_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
                online->set_inspect_clips(inspect_clip_flags());
                if (audio) warm_weapon_audio();
            }
            if (staged_online_map && online->map() == staged_online_name) {
                stop_render_thread();
                map = std::move(staged_online_map);
                map_environment = staged_online_pose->environment;
                online_wait_camera = staged_online_pose->camera;
                drill_draw->reset(online->map());
                (void)audio->start_ambience(online->map());
                {
                    std::scoped_lock lock(displayed_mutex);
                    displayed.reset();
                }
                if (options.threaded) {
                    start_render_thread(id - 1);
                    if (!pace_online) render_thread->begin(id);
                }
            }
            // Each arena pairing is a new pod whose load ids restart at 1.
            if (client.latest().arenaWaiting) attempted_online_load = 0;
            if (const auto& duel = client.latest().duel; duel &&
                duel->phase == av::net::DuelPhase::loading && duel->loadId != attempted_online_load) {
                attempted_online_load = duel->loadId;
                staged_online_map.reset();
                staged_online_name = duel->loadingMap;
                if (staged_online_name == online->map()) {
                    online->stage_map(attempted_online_load, staged_online_name, {});
                } else {
                    stop_render_thread();
                    menus->connecting_map = staged_online_name;
                    menus->loading_step = 1;
                    menus->loading_fill = -1;
                    menus->draw_connecting(renderer);
                    const auto staged_started = av::monotonic_ns();
                    std::shared_ptr<av::net::MovementMap> terrain;
                    try {
                        const std::wstring map_id(staged_online_name.begin(), staged_online_name.end());
                        load_off_window_thread([&] {
                            terrain = load_online_terrain(root, staged_online_name);
                            staged_online_pose = map_poses(root / "data", map_id, settings.fov_16_9).front();
                            staged_online_map = std::make_unique<av::StaticMap>(renderer.device(),
                                map_pack(root, map_id), map_sky(root, map_id));
                        }, [&] {
                            const auto update = av::monotonic_ns();
                            online->step({}, menus->settings(), settings,
                                static_cast<double>(update - previous_frame_time) / 1e9, {}, false);
                            previous_frame_time = update;
                        }, [&] { pump_loading_screen(staged_started, 1, true, false); });
                        if (quit_during_load) break;
                        online->stage_map(attempted_online_load, staged_online_name, std::move(terrain));
                    } catch (const std::exception& error) {
                        staged_online_map.reset();
                        online->fail_map_load(attempted_online_load);
                        av::log(av::LogLevel::warning, error.what());
                        menus->connecting_map = online->map();
                        menus->loading_fill = -1;
                    }
                    menus->loading_step = 2;
                    if (options.threaded) start_render_thread(id - 1);
                    continue;
                }
            } else if (staged_online_map && (!duel || duel->phase != av::net::DuelPhase::loading)) {
                staged_online_map.reset();
                staged_online_name.clear();
            }
            if (pace_online) {
                if (minimized || now < next_background_frame) continue;
                const auto interval = 1'000'000'000ULL / background_cap;
                next_background_frame = now - next_background_frame >= interval
                    ? now + interval : next_background_frame + interval;
                if (render_thread) {
                    if (!render_thread->wait_for_slot(id)) {
                        if (window.closed()) {
                            break;
                        }
                        input.drain(false);
                        Sleep(16);
                        continue;
                    }
                    render_thread->begin(id);
                }
            }
            const auto& snapshot = client.latest();
            if (duel_smoke) {
                const auto time = std::chrono::steady_clock::now();
                if (duel_smoke_round && time - *duel_smoke_round >= std::chrono::seconds(5)) break;
                if (snapshot.duel && snapshot.duel->phase == av::net::DuelPhase::fight) {
                    if (!duel_smoke_round) duel_smoke_round = time;
                    if (time - *duel_smoke_round >= std::chrono::milliseconds(500)) {
                        frame.duel_smoke_tick = snapshot.tick;
                    }
                }
            }
            const auto ready = client.snapshot_count() && (!snapshot.duel ||
                (snapshot.duel->phase != av::net::DuelPhase::waiting && snapshot.duel->round));
            frame.room_ready = ready;
            frame.arenaWaiting = snapshot.arenaWaiting;
            frame.arenaFighting = snapshot.duel && snapshot.duel->phase == av::net::DuelPhase::fight;
            const double alpha = online->alpha();
            frame.map_camera = ready ? online->camera(settings.fov_16_9, alpha)
                                     : *online_wait_camera;
            frame.room_status = online->status();
            const auto& network = client.network_stats();
            frame.network_stats = {network.rttMs, network.packetLossPercent,
                menus->settings().show_network_rtt, menus->settings().show_packet_loss,
                online->preview() ? std::string{} : online->code()};
            frame.weapon = online->weapon_view(alpha);
            // Trace aid: AIMVAL_VM_TRACE=<file> logs the viewmodel clock per frame across round swaps.
            if (static const char* vm_trace_path = std::getenv("AIMVAL_VM_TRACE");
                vm_trace_path && *vm_trace_path) {
                static std::ofstream vm_trace(vm_trace_path, std::ios::trunc);
                static unsigned long vm_trace_frame = 0;
                vm_trace << vm_trace_frame++ << ',' << (snapshot.duel ? snapshot.duel->round : 0) << ','
                         << (snapshot.duel ? int(snapshot.duel->phase) : -1) << ','
                         << frame.weapon.seconds << ',' << frame.weapon.equip_seconds << ','
                         << frame.weapon.inspect_seconds << ',' << frame.weapon.ads << ','
                         << frame.weapon.reload_seconds << ',' << frame.weapon.fire_seconds
                         << std::endl;
            }
            // Duels: the picked Vulcan color drives the viewmodel, the 3P model and every KAY/O
            // portrait in the HUD, killfeed and combat report.
            int own_kayo_color = menus->duel_own_color;
            int enemy_kayo_color = menus->duel_opponent_color;
            if (snapshot.duel) {
                own_kayo_color = options.online.kayo_color
                    ? *options.online.kayo_color
                    : (!menus->room_request.bot.empty()
                        ? menus->settings().duel_color
                        : menus->duel_own_color);
                enemy_kayo_color = options.online.kayo_color
                    ? *options.online.kayo_color
                    : (!menus->room_request.bot.empty()
                        ? (menus->settings().duel_color + 1) % 8
                        : menus->duel_opponent_color);
                frame.weapon.team_tint = own_kayo_color;
                frame.weapon.tint_enabled = online->force_default_model() ||
                    (options.online.kayo_tint && menus->settings().kayo_tint);
            }
            const auto remote = ready ? online->remote_view() : std::nullopt;
            presentation.emplace(online->presentation(frame.map_camera, remote));
            if (snapshot.duel) {
                // Scene smokes (AV19). Stand-in sphere with the real radius and timing.
                const double smoke_tick = static_cast<double>(snapshot.tick) + alpha;
                for (const auto& smoke : snapshot.duel->smokes) {
                    const auto* kind = online->smoke_table().find(smoke.agent);
                    if (!kind) continue;
                    const double age = (smoke_tick - smoke.form) * av::sim::tick_seconds;
                    if (age < 0 || age >= kind->duration + kind->contract) continue;
                    if (smoke_log) {
                        const char* phase = age < kind->expand ? "forming"
                            : age <= kind->duration ? "holding" : "dispersing";
                        char line[160];
                        std::snprintf(line, sizeof line, "tick %u smoke %zu at %.1f %.1f %.1f age %.2f %s\n",
                                      static_cast<unsigned>(snapshot.tick), size_t(smoke.agent),
                                      smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                                      smoke.position[2] / 1000.0, age, phase);
                        frame.smoke_text += line;
                        frame.log_smoke = snapshot.tick % 32 == 0;
                    }
                    double scale = 1;
                    if (age < kind->expand) scale = std::sin(age / kind->expand * std::numbers::pi / 2);
                    else if (age > kind->duration) scale = 1 - (age - kind->duration) / kind->contract;
                    if (scale <= .002) continue;
                    CloudburstVisual visual;
                    visual.position = {smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                                       smoke.position[2] / 1000.0};
                    visual.radius = kind->radius * scale;
                    visual.age = age;
                    visual.tint = static_cast<float>(smoke.agent + 1);
                    visual.duration = kind->duration;
                    visual.contract = kind->contract;
                    frame.clouds.push_back(visual);
                }
            }
            if (remote) {
                frame.remote_view = remote->time;
                const auto& p = remote->player;
                const auto yaw = remote->yaw;
                // Shapes and the 3P model sample the same snapshot tick, like the server's hit
                // test samples its own tick.
                const auto remote_seconds =
                    static_cast<double>(remote->time.tick) * av::sim::tick_seconds;
                const auto remote_weapon = remote->weapon.slot
                    ? online->remote_slot_weapon(remote->weapon.slot - 1) : online->remote_start_weapon();
                const bool remote_ads = remote->weapon.ads >= 32768 || remote->weapon.zoom > 0;
                av::sim::ActorBody remote_body;
                remote_body.weapon = std::string(remote_weapon);
                if (remote_ads) remote_body.weaponPose = std::string("ads");
                av::sim::DrillBodies::Shapes storage;
                const av::sim::DrillBodies::PlayerMotion motion{
                    {p.x, p.y, p.z}, remote->velocity, yaw, remote->crouch, remote->grounded,
                    remote_seconds};
                const auto pose = av::sim::DrillBodies::player_pose(motion);
                const auto shapes = online_bodies->place(remote_body, pose, storage);
                if (!drill_draw->has_agents()) {
                    frame.shapes.assign(shapes.begin(), shapes.end());
                }
                if (shape_dump_dir) {
                    frame.test_shapes.assign(shapes.begin(), shapes.end());
                    av::sim::DrillBodies::Shapes staticStorage;
                    const auto staticPose = av::sim::DrillBodies::player_pose(
                        {p.x, p.y, p.z}, yaw, remote->crouch);
                    const auto statics = online_bodies->place(
                        av::sim::ActorBody{}, staticPose, staticStorage);
                    frame.test_static_shapes.assign(statics.begin(), statics.end());
                }
                frame.blood_anchors.push_back(
                    blood_anchor_pose(remote_agent_id, pose.yaw, shapes));
                {
                    // The agent rig uses the drill actor's +Z forward convention.
                    const auto agent_yaw = static_cast<float>(yaw + std::numbers::pi);
                    const bool is_duel = snapshot.duel.has_value();
                    frame.remote_skins = online->client().remote_skins();
                    // A custom player model, when the opponent has one, replaces the agent look.
                    const std::string_view remote_model = frame.remote_skins[av::net::playerModelSlot];
                    // A literal, not remote_model: that view points into a short string inside the frame,
                    // which no longer holds the id by the time the renderer reads the instance.
                    const std::string_view remote_look = online->agent(true) != av::sim::AgentId::none
                        ? av::sim::agent_name(online->agent(true))
                        : !online->force_default_model() && av::net::is_player_model(remote_model)
                        ? std::string_view("tung") : is_duel ? duel_agent_id : std::string_view{};
                    av::agents::Instance agent{1, snapshot.duel ? snapshot.duel->round : 0,
                        glm::vec3(p.x, p.y, p.z), agent_yaw, 1.f, float(remote->crouch),
                        remote_look,
                        "stand", remote_weapon};
                    if (remote->weapon.slot >= 1 && remote->weapon.slot <= 3) {
                        agent.skin = std::string_view(
                            frame.remote_skins[remote->weapon.slot - 1]);
                    }
                    agent.velocity = {float(remote->velocity.x), float(remote->velocity.y),
                                      float(remote->velocity.z)};
                    agent.has_velocity = true;
                    agent.grounded = remote->grounded;
                    agent.gait_time = remote_seconds;
                    agent.pitch = static_cast<float>(remote->pitch);
                    agent.ads = remote->weapon.ads >= 32768;
                    agent.scoped = remote->weapon.zoom > 0;
                    agent.firing = remote->weapon.slot != 0 &&
                        remote->weapon.fireAge <= av::net::fireAgeBias + av::net::tickRate / 10;
                    agent.reloading = remote->weapon.reload > 0;
                    if (agent.reloading) {
                        const double reload_dur = online->weapon_reload_seconds(remote_weapon);
                        agent.reload_seconds = reload_dur > 0.0
                            ? static_cast<float>(std::max(
                                0.0, reload_dur - remote->weapon.reload * av::sim::tick_seconds))
                            : -1.f;
                    }
                    agent.equipping = remote->weapon.equip > 0;
                    if (agent.equipping) {
                        const double equip_dur =
                            online->weapon_equip_seconds(remote->weapon.slot, remote_weapon);
                        agent.equip_seconds = equip_dur > 0.0
                            ? static_cast<float>(std::max(0.0,
                                equip_dur - remote->weapon.equip * av::sim::tick_seconds))
                            : -1.f;
                    }
                    // A Duel has one target, so a confirmed hit means this agent was hit.
                    agent.hit = presentation && presentation->crosshair.hit;
                    if (is_duel) {
                        const auto& duel = *snapshot.duel;
                        agent.dead = (duel.phase == av::net::DuelPhase::death ||
                                      duel.phase == av::net::DuelPhase::result) &&
                            duel.result.round == duel.round && duel.result.winner == duel.slot + 1;
                    }
                    agent.stock_weapon = remote_weapon;
                    agent.outline_color = static_cast<unsigned>(
                        options.online.highlight.value_or(menus->settings().enemy_highlight));
                    agent.upstream_highlight = options.online.upstream_highlight;
                    if (is_duel) {
                        agent.team_tint = enemy_kayo_color;
                        agent.tint_enabled = online->force_default_model() ||
                            (options.online.kayo_tint && menus->settings().kayo_tint);
                    }
                    place_agent_head(agent, shapes, *online_bodies);
                    if (const auto death = online->opponent_death_age()) {
                        agent.position = drop_dead_to_ground(
                            online->camera_world(), agent.position, *death);
                        if (is_duel) {
                            const auto& duel = *snapshot.duel;
                            const auto victim = 1 - duel.slot;
                            const auto angle = agent.yaw + float(duel.deathFrom[victim]) *
                                std::numbers::pi_v<float> / 127;
                            agent.death_region = duel.deathRegion[victim];
                            agent.death_damage = duel.deathDamage[victim];
                            agent.death_from = agent.position + glm::vec3(std::sin(angle), 0, std::cos(angle));
                        }
                        apply_agent_death_presentation(
                            agent, *death, menus->settings().bot_ragdoll);
                        agent.head = {};
                    }
                    frame.agents.push_back(agent);
                }
            }
        } else {
            frame.weapon = options.weapon_view;
            frame.weapon.seconds = static_cast<float>(av::monotonic_ns() - session_start) / 1e9f;
            if (options.weapon_view.ads > 0 && av::sniper_scope(options.viewmodel)) {
                frame.hud.ads = true;
                frame.hud.scope = options.weapon_view.ads;
                frame.hud.warden_scope = options.viewmodel == L"warden";
                frame.hud.tourdeforce_scope = options.viewmodel == L"tourdeforce";
            }
        }
        frame.weapon.left_handed = left_handed;
        if (av::monotonic_ns() < buy_notice_until) {
            frame.room_status = std::string(av::sim::buyRefusedNotice);
        }
        if (buy_timed_ns) {
            const auto now = av::monotonic_ns();
            ++buy_timed_frames;
            buy_timed_gap = std::max(buy_timed_gap, double(now - buy_timed_previous) / 1e6);
            buy_timed_previous = now;
            const bool equipped = drill ? drill->active_weapon() == buy_timed_item
                : online && loaded_online_weapon == buy_timed_item;
            if (equipped && presentation && slot_viewmodels[presentation->slot]) {
                frame.buy_requested_at = buy_timed_ns;
                av::log(av::LogLevel::info, std::format(
                    "Buy {}: equipped in {:.1f} ms over {} frames, longest frame {:.1f} ms",
                    buy_timed_item, double(now - buy_timed_ns) / 1e6, buy_timed_frames,
                    buy_timed_gap));
                buy_timed_ns = 0;
            }
        }
        if (presentation) {
            const auto& p = *presentation;
            frame.viewmodel = slot_viewmodels[p.slot];
            active_skin = slot_skins[p.slot].id;
            frame.kill_skin = active_skin;
            frame.hud = p.crosshair;
            armor_points = presentation->hud.armor.value_or(0);
            frame.damage_indicator = p.damage_indicator;
            frame.ingame_hud = std::move(presentation->hud);
            if (menus && online && online->client().latest().duel) {
                const int own = options.online.kayo_color ? *options.online.kayo_color
                    : (!menus->room_request.bot.empty() ? menus->settings().duel_color
                                                       : menus->duel_own_color);
                const int enemy = options.online.kayo_color ? *options.online.kayo_color
                    : (!menus->room_request.bot.empty()
                        ? (menus->settings().duel_color + 1) % 8 : menus->duel_opponent_color);
                auto& hud = frame.ingame_hud;
                hud.self_color = own;
                hud.enemy_color = enemy;
                hud.self_agent = "kayo";
                hud.enemy_agent = "kayo";
                for (auto& portrait : hud.ally_portraits) {
                    if (portrait.kind == HudPortraitKind::kayo) portrait.color = own;
                }
                for (auto& portrait : hud.enemy_portraits) {
                    if (portrait.kind == HudPortraitKind::kayo) portrait.color = enemy;
                }
                for (auto& row : hud.killfeed) {
                    if (row.killer_agent == "kayo") {
                        row.killer_color = row.killer_side == KillFeedSide::enemy ? enemy : own;
                    }
                    if (row.victim_agent == "kayo") {
                        row.victim_color = row.victim_side == KillFeedSide::enemy ? enemy : own;
                    }
                }
            }
            if (showRoster) {
                auto& hud = frame.ingame_hud;
                if (scoreboardMode == ScoreboardMode::drill && drill) {
                    const int own_color = menus ? menus->settings().duel_color : -1;
                    hud.scoreboard = drill->scoreboard_hud(
                        menus ? std::string_view(menus->duel_identity_name()) : std::string_view{}, own_color,
                        menus ? std::string_view(menus->selected().name) : std::string_view{});
                } else if ((scoreboardMode == ScoreboardMode::duel || scoreboardMode == ScoreboardMode::pvp)
                           && online) {
                    const bool bot_duel = menus && !menus->room_request.bot.empty();
                    const int own_color = options.online.kayo_color ? *options.online.kayo_color
                        : bot_duel ? menus->settings().duel_color
                        : menus ? menus->duel_own_color : -1;
                    const int enemy_color = options.online.kayo_color ? *options.online.kayo_color
                        : bot_duel ? (menus->settings().duel_color + 1) % 8
                        : menus ? menus->duel_opponent_color : -1;
                    hud.scoreboard = online->scoreboard_hud(own_color, enemy_color);
                } else if (scoreboardMode == ScoreboardMode::arena && online) {
                    const auto& rows = online->client().roster();
                    const auto& snapshot = online->client().latest();
                    const auto self = online->client().id();
                    const auto self_it = std::ranges::find(snapshot.players, self, &av::net::PlayerState::id);
                    const std::size_t seat = self_it != snapshot.players.end()
                        ? static_cast<std::size_t>(self_it - snapshot.players.begin())
                        : static_cast<std::size_t>(online->client().seat() % 2);
                    const auto display_weapon = [](std::string_view id) {
                        return id.empty() ? std::string("-") : combat_display_name(id);
                    };
                    const auto own_weapon = [&] {
                        const auto id = online->slot_weapon(online->active_slot());
                        return display_weapon(id.empty() ? std::string_view(online->weapon()) : id);
                    };
                    const auto remote_weapon = [&] {
                        const auto& remote = snapshot.players[1 - seat];
                        const auto id = remote.weapon.slot && remote.weapon.slot <= 3
                            ? online->remote_slot_weapon(static_cast<int>(remote.weapon.slot) - 1)
                            : online->remote_start_weapon();
                        return display_weapon(id);
                    };
                    const int own_color = options.online.kayo_color ? *options.online.kayo_color
                        : menus ? menus->duel_own_color : -1;
                    const int enemy_color = options.online.kayo_color ? *options.online.kayo_color
                        : menus ? menus->duel_opponent_color : -1;
                    const auto name_of = [&](std::uint64_t session) -> std::string {
                        if (!session) return "-";
                        const auto it = std::ranges::find(rows, session, &av::net::ArenaRow::session);
                        if (it != rows.end() && !it->name.empty()) return it->name;
                        if (session == self) return online->own_label();
                        return std::format("Player {:04X}", session & 0xffff);
                    };
                    const auto agent_for = [&](std::uint64_t session, int& color) {
                        if (session == self) {
                            color = own_color;
                            return scoreboard_agent_name(online->agent(), duel_agent_id);
                        }
                        if (session == snapshot.players[1 - seat].id) {
                            color = enemy_color;
                            return scoreboard_agent_name(online->agent(true), duel_agent_id);
                        }
                        color = -1;
                        return std::string(duel_agent_id);
                    };
                    ScoreboardHud board;
                    board.mode = ScoreboardMode::arena;
                    board.stat_label = "Wins";
                    ScoreboardTeam team;
                    team.name = "Arena";
                    team.tone = ScoreboardTeamTone::neutral;
                    if (rows.empty()) {
                        ScoreboardRow row;
                        row.name = online->own_label();
                        int color = -1;
                        row.agent = agent_for(self, color);
                        row.agent_color = color;
                        row.status = snapshot.duel ? "Practice" : snapshot.arenaWaiting ? "Waiting" : "";
                        row.loadout = own_weapon();
                        row.ping = scoreboard_ping_text(online->client().network_stats().rttMs);
                        row.kills = 0;
                        row.deaths = 0;
                        row.assists = 0;
                        row.stat = "-";
                        row.self = true;
                        row.selected = true;
                        team.rows.push_back(std::move(row));
                    } else {
                        const auto count = static_cast<int>(rows.size());
                        rosterStart = std::clamp(rosterStart, 0, std::max(0, count - visibleRows));
                        const auto end = std::min(count, rosterStart + visibleRows);
                        for (int i = rosterStart; i < end; ++i) {
                            const auto& source = rows[i];
                            ScoreboardRow row;
                            row.name = name_of(source.session);
                            row.status = source.opponent ? "Playing" : source.watching ? "Watching" :
                                source.session == self && snapshot.duel ? "Practice" : "Waiting";
                            row.agent = agent_for(source.session, row.agent_color);
                            row.loadout = source.session == self ? own_weapon()
                                : source.opponent == self ? remote_weapon() : std::string("-");
                            row.ping = source.ping ? std::format("{} ms", source.ping) : "-";
                            row.kills = static_cast<int>(source.kills);
                            row.deaths = static_cast<int>(source.deaths);
                            row.assists = 0;
                            row.stat = std::to_string(source.wins);
                            row.self = source.session == self;
                            row.selected = i == rosterSelection;
                            team.rows.push_back(std::move(row));
                        }
                    }
                    board.teams.push_back(std::move(team));
                    if (online->abilities_enabled()) {
                        std::string next;
                        for (unsigned id = 1; id <= 6; ++id) {
                            if (!(online->allowed_agents() & (1u << id))) continue;
                            const auto agent = static_cast<av::sim::AgentId>(id);
                            if (!next.empty()) next += "    ";
                            next += std::format("{}  {}{}", id,
                                combat_display_name(av::sim::agent_name(agent)),
                                agent == online->selected_agent() ? " (selected)" : "");
                        }
                        board.info.push_back({"Next scene", std::move(next)});
                    } else {
                        board.info.push_back({"Abilities", "Off"});
                        board.info.push_back({"Models", online->force_default_model()
                            ? "Default locked" : "Player models allowed"});
                    }
                    std::string footer = "Up / Down  Select";
                    if (std::ranges::any_of(rows, [self](const auto& row) {
                        return row.opponent && row.session != self && row.opponent != self;
                    })) footer += "    Enter  Watch";
                    if (snapshot.arenaWaiting) footer += "    P  Bot practice    F  Free roam";
                    footer += std::format("    H  Crosshair: {}    K  Skins: {}",
                        followCrosshair ? "Player" : "Mine", followSkins ? "Player" : "Mine");
                    board.footer = std::move(footer);
                    hud.scoreboard = std::move(board);
                }
            }
            if ((drill && !drill->result().complete) || (online && frame.room_ready && !p.combat_report))
                frame.ingame_hud.shot_graph_mode = menus->settings().shot_graph;
            if (drill && !online && !drill->result().complete)
                frame.ingame_hud.movement_hud = menus->settings().movement_hud;
            frame.ingame_hud.minimap_rotates = menus->settings().minimap_rotates;
            if (online) {
                const auto now = std::chrono::steady_clock::now();
                for (const auto& line : menus->duel_chat.lines()) {
                    frame.ingame_hud.chat.push_back({line.name, line.text, line.color,
                        std::chrono::duration<float>(now - line.at).count(), line.you});
                }
                frame.ingame_hud.chat_open = menus->match_chat_open();
                frame.ingame_hud.chat_input = menus->match_chat_text();
            }
            // The HUD projection uses 1.5 at the default 0.9 setting.
            frame.ingame_hud.minimap_zoom = menus->settings().minimap_zoom / .6f;
            frame.ingame_hud.minimap_centered = menus->settings().minimap_centered;
            frame.ingame_hud.blinded = frame.blind.active(frame.drill_seconds);
            frame.ingame_hud.minimap_size = menus->settings().minimap_size;
            frame.ingame_hud.minimap_cones = menus->settings().minimap_vision_cones;
            frame.ingame_hud.enemy_highlight = menus->settings().enemy_highlight;
            {
                const auto& binds = menus->settings().binds;
                if (online && frame.ingame_hud.abilities_enabled) {
                    constexpr const char* actions[]{"ability1", "ability2", "ability3", "ultimate"};
                    for (unsigned i = 0; i < 4; ++i) {
                        auto& key = frame.ingame_hud.abilities[i].key;
                        key = hud_keybind_label(binds, actions[i], key);
                    }
                }
                const auto slot_for = [&](std::string_view wid) -> int {
                    for (int s : {0, 1, 2}) {
                        const auto sw = online ? online->slot_weapon(s)
                            : drill ? std::string_view(drill->slot_weapon(s)) : std::string_view{};
                        if (!sw.empty() && sw == wid) return s;
                    }
                    return -1;
                };
                for (auto& w : frame.ingame_hud.weapons) {
                    const int s = slot_for(w.weapon_id);
                    if (s < 0) continue;
                    constexpr std::array<const char*, 3> actions{"equipPrimary", "equipSecondary", "equipMelee"};
                    constexpr std::array<const char*, 3> defaults{"1", "2", "3"};
                    w.keybind = hud_keybind_label(binds, actions[s], defaults[s]);
                    const auto& sid = slot_skins[s].id;
                    if (!sid.empty() && sid != "default" && sid != "melee") {
                        if (const auto* col = catalog.find_weapon(w.weapon_id)) {
                            for (const auto& item : col->skins) {
                                if (item.id == sid) {
                                    w.skin_name = item.name;
                                    break;
                                }
                            }
                        }
                        if (w.skin_name.empty()) w.skin_name = sid;
                    }
                }
            }
            if (p.effects) {
                frame.tracers.assign(p.effects->tracers().begin(), p.effects->tracers().end());
                frame.decals.assign(p.effects->decals().begin(), p.effects->decals().end());
                frame.bursts.assign(p.effects->bursts().begin(), p.effects->bursts().end());
                frame.blood_impacts.assign(p.effects->blood_impacts().begin(),
                                           p.effects->blood_impacts().end());
                frame.effects_epoch = p.effects->clear_epoch();
            }
            frame.kills.assign(p.kills.begin(), p.kills.end());
            if (banner_test_kills) {
                frame.kills.clear();
                for (unsigned i = 1; i <= banner_test_kills; ++i) {
                    if (frame.drill_seconds >= i) {
                        frame.kills.push_back({static_cast<double>(i), i == banner_test_kills,
                                               std::min(i, 5u), {}});
                    }
                }
            }
            frame.kill_banner = menus->settings().killBanner;
        }
        if (presentation && presentation->death_age) {
            const auto age = *presentation->death_age;
            const auto now_ns = av::monotonic_ns();
            const bool started = !death_camera || age < last_death_age;
            if (started) {
                death_camera = frame.map_camera;
                death_feet = online ? online->local_feet()
                    : drill ? drill->local_feet()
                    : std::array<float, 3>{frame.map_camera.eye[0],
                                           frame.map_camera.eye[1] - 1.52f,
                                           frame.map_camera.eye[2]};
                death_look = {};
                allowed_smoothed = std::numeric_limits<float>::infinity();
                death_born = id;
            }
            const double death_dt = started ? 0.0
                : options.play_test_fixed_step ? av::sim::tick_seconds
                : std::clamp(static_cast<double>(now_ns - last_death_frame_ns) / 1e9, 0.0, 0.1);
            last_death_frame_ns = now_ns;
            last_death_age = age;
            frame.death_age = age;

            const double path_age = online
                ? (online->is_death_paused() ? age : age + online->alpha() * av::sim::tick_seconds)
                : age;

            av::InputSample look_sample = game_input;
            const auto test_dx = look_sample.dx;
            const auto test_dy = look_sample.dy;
            if (options.death_shot && !suppress_game_input && !started) {
                if (const char* dx = std::getenv("AIMVAL_TEST_DEATH_DX")) {
                    look_sample.dx += std::strtoll(dx, nullptr, 10);
                }
                if (const char* dy = std::getenv("AIMVAL_TEST_DEATH_DY")) {
                    look_sample.dy += std::strtoll(dy, nullptr, 10);
                }
            }
            if (look_sample.dx != test_dx || look_sample.dy != test_dy) look_sample.events.clear();
            death_look.apply_look(look_sample,
                settings.yaw_per_count * player_settings().sensitivity,
                settings.pitch_limit, 1.0, player_settings().invert_mouse_y);

            const auto desired_offset = death_camera_offset(death_camera->yaw, path_age);
            const float offset_len = std::sqrt(
                desired_offset[0] * desired_offset[0] +
                desired_offset[1] * desired_offset[1] +
                desired_offset[2] * desired_offset[2]);
            const av::sim::ProjectileWorld* world = online ? online->camera_world()
                : drill ? drill->camera_world() : nullptr;

            float allowed = std::numeric_limits<float>::infinity();
            if (!world) {
                allowed = 0.f;
            } else if (offset_len > 1e-6f) {
                const auto fwd_arr = av::map_forward(death_camera->yaw, death_camera->pitch);
                const av::sim::Vec3 fwd{fwd_arr[0], fwd_arr[1], fwd_arr[2]};
                const av::sim::Vec3 right = glm::normalize(glm::cross(fwd, av::sim::Vec3{0.0, 1.0, 0.0}));
                const av::sim::Vec3 up = glm::cross(right, fwd);
                const av::sim::Vec3 eye_v{death_camera->eye[0], death_camera->eye[1], death_camera->eye[2]};
                const av::sim::Vec3 dir = av::sim::Vec3{
                    desired_offset[0], desired_offset[1], desired_offset[2]} / double(offset_len);
                const std::array<av::sim::Vec3, 5> shifts{
                    av::sim::Vec3{0.0, 0.0, 0.0},
                    right * 0.15,
                    right * -0.15,
                    up * 0.15,
                    up * -0.15,
                };
                float nearest_hit = std::numeric_limits<float>::infinity();
                for (const auto& shift : shifts) {
                    const auto crossings = world->crossings(eye_v + shift, dir, offset_len);
                    for (const auto& hit : crossings) {
                        if (hit.entering &&
                            hit.surface != av::sim::ShotSurface::ignored &&
                            hit.surface != av::sim::ShotSurface::free) {
                            nearest_hit = std::min(nearest_hit, static_cast<float>(hit.distance));
                            break;
                        }
                    }
                }
                if (std::isfinite(nearest_hit)) {
                    allowed = std::max(0.f, nearest_hit - 0.2f);
                }
            }
            if (!world) {
                allowed_smoothed = 0.f;
            } else if (allowed <= allowed_smoothed) {
                allowed_smoothed = allowed;
            } else {
                allowed_smoothed = std::min(allowed,
                    allowed_smoothed + static_cast<float>(4.0 * death_dt));
            }

            frame.map_camera = death_camera_pose({
                death_camera->eye,
                death_camera->yaw,
                death_camera->pitch,
                static_cast<float>(settings.fov_16_9),
                path_age,
                death_look.yaw,
                death_look.pitch,
                allowed_smoothed,
            });

            if (presentation->killer_id) {
                const auto killer = std::ranges::find(frame.agents, presentation->killer_id,
                                                      &av::agents::Instance::id);
                if (killer != frame.agents.end()) {
                    killer->outline = true;
                }
            }
            if (drill_draw && drill_draw->has_agents()) {
                const bool online_duel = online && online->client().latest().duel.has_value();
                const int own_tint = online_duel ? frame.weapon.team_tint
                    : (menus ? menus->settings().duel_color
                             : options.online.kayo_color.value_or(0));
                const bool own_tint_enabled = online_duel ? frame.weapon.tint_enabled
                    : (options.online.kayo_tint && (!menus || menus->settings().kayo_tint));
                av::agents::Instance own{
                    0xFFFFFFF0u,
                    death_born,
                    glm::vec3(death_feet[0], death_feet[1], death_feet[2]),
                    static_cast<float>(death_camera->yaw + std::numbers::pi),
                    1.f,
                    0.f,
                    online_duel && online->agent() != av::sim::AgentId::none ?
                        av::sim::agent_name(online->agent()) : duel_agent_id,
                    "stand",
                    {},
                };
                own.outline = false;
                own.team_tint = own_tint;
                own.tint_enabled = own_tint_enabled;
                own.dead = true;
                own.aim_pitch_enabled = false;
                own.death_age = static_cast<float>(age);
                own.position = drop_dead_to_ground(
                    online ? online->camera_world() : drill ? drill->camera_world() : nullptr,
                    own.position, age);
                own.corpse_puck = (menus && !menus->settings().bot_ragdoll) || age >= 2;
                own.puck_age = static_cast<float>(std::max(0., age -
                    (menus && !menus->settings().bot_ragdoll ? 0. : 2.)));
                if (online_duel) {
                    const auto& duel = *online->client().latest().duel;
                    const auto angle = own.yaw + float(duel.deathFrom[duel.slot]) *
                        std::numbers::pi_v<float> / 127;
                    own.death_region = duel.deathRegion[duel.slot];
                    own.death_damage = duel.deathDamage[duel.slot];
                    own.death_from = own.position + glm::vec3(std::sin(angle), 0, std::cos(angle));
                }
                frame.agents.push_back(own);
            }
            frame.hud.scope = 0;
            frame.viewmodel.reset();
            frame.damage_indicator.reset();
            frame.ingame_hud.dead = true;
            frame.combat_report = std::move(presentation->combat_report);
            if (menus && online && online->client().latest().duel && frame.combat_report) {
                const int enemy = options.online.kayo_color ? *options.online.kayo_color
                    : (!menus->room_request.bot.empty()
                        ? (menus->settings().duel_color + 1) % 8 : menus->duel_opponent_color);
                frame.combat_report->killer_agent_color = enemy;
                for (auto& opponent : frame.combat_report->opponents) {
                    opponent.agent_color = enemy;
                }
            }
        } else {
            death_camera.reset();
            death_feet = {};
            death_look = {};
            allowed_smoothed = std::numeric_limits<float>::infinity();
            last_death_age = 0;
            last_death_frame_ns = 0;
        }
        if (presentation) frame.fade = static_cast<float>(presentation->fade);
        {
            // Ropes: deform each map cable toward the hands of the players hanging on it, and
            // show the bound Use key while a grab or drop is available.
            const av::sim::CollisionWorld* rope_world = nullptr;
            const av::sim::PlayerState* local_player = nullptr;
            if (drill) {
                rope_world = &drill->collision();
                local_player = &drill->round().player();
            } else if (online && online->terrain()) {
                rope_world = &online->terrain()->collision;
                local_player = &online->client().predicted().movement;
            }
            std::vector<av::sim::Vec3> hands;
            if (local_player && local_player->ropeIndex >= 0) {
                hands.push_back(local_player->position);
            }
            if (online) {
                if (const auto grip = online->rope_grip()) hands.push_back(*grip);
            }
            const double rope_seconds = drill ? frame.drill_seconds
                : online ? online->seconds() : 0.0;
            if (rope_world && !rope_world->ropes().empty()) {
                for (const auto& rope : rope_world->ropes()) {
                    auto points = deform_rope(rope, hands, rope_seconds);
                    if (points.size() >= 2) frame.ropes.push_back({std::move(points)});
                }
            }
            const bool riding = local_player && local_player->ropeIndex >= 0;
            if (audio && local_player && riding != rope_attached_audio) {
                if (riding) audio->rope_attach(local_player->position);
                else audio->rope_detach(local_player->position);
            }
            rope_attached_audio = riding;
            if (audio && local_player) {
                const double delta = std::clamp(rope_seconds - rope_audio_seconds, 0.0, .1);
                rope_audio_seconds = rope_seconds;
                const double speed = std::abs(local_player->ropeSpeed);
                if (riding && speed > .15) {
                    rope_slide_audio += delta;
                    if (rope_slide_audio >= std::clamp(2.2 / speed, .09, .6)) {
                        audio->rope_slide(local_player->position);
                        rope_slide_audio = 0;
                    }
                } else {
                    rope_slide_audio = 0;
                }
            }
            if (frame.ingame_hud.active && rope_world && local_player && menus) {
                const av::sim::MovementRules* rules = drill ? &drill->movement()
                    : online ? &online->rules() : nullptr;
                av::sim::MovementInput hint_input;
                hint_input.view = {frame.map_camera.yaw, frame.map_camera.pitch};
                const auto hint = rules ? rules->rope_hint(*local_player, *rope_world, hint_input)
                                        : av::sim::RopeHint{};
                if (hint.available) {
                    const auto& binds = menus->settings().binds;
                    unsigned use_key = 0;
                    if (const auto it = binds.find("use");
                        it != binds.end() && it->is_array() && !it->empty()
                        && it->front().is_number_integer()) {
                        use_key = static_cast<unsigned>(it->front().get<int>());
                    }
                    frame.ingame_hud.rope_key = key_name(use_key);
                    frame.ingame_hud.rope_action = hint.attached
                        ? (hint.canDetach ? "Drop rope" : "Riding rope")
                        : "Grab rope";
                }
            }
        }
        if (audio && (drill || online || free_camera)) {
            const auto forward = av::map_forward(frame.map_camera.yaw,
                                                 frame.map_camera.pitch);
            audio->mixer.listener({frame.map_camera.eye[0], frame.map_camera.eye[1],
                                   frame.map_camera.eye[2]},
                                  glm::vec3{forward[0], forward[1], forward[2]});
        }
        if (camera_trace && (drill || online)) {
            const auto& eye = frame.map_camera.eye;
            // The first drawn agent (a drill bot or the Duel opponent), 0 when none.
            const auto* agent = frame.agents.empty() ? nullptr : &frame.agents.front();
            std::fprintf(camera_trace.get(), "%llu,%.6f,%.4f,%d,%.5f,%.5f,%.5f,%.6f,%.6f,%u,%.5f,%.5f,%.5f\n",
                static_cast<unsigned long long>(id),
                double(av::monotonic_ns() - trace_start_ns) / 1e9,
                drill ? drill->alpha() : online->alpha(), int(walking), eye[0], eye[1], eye[2],
                frame.map_camera.yaw, frame.map_camera.pitch,
                agent ? static_cast<unsigned>(agent->id) : 0u,
                agent ? agent->position.x : 0.f, agent ? agent->position.y : 0.f,
                agent ? agent->position.z : 0.f);
        }
        if (walking && frame_dump && dumped_frames < 600) frame.dump_index = dumped_frames++;
        } // Sim::frame
        frame.trace.record(FrameStep::fire);
        if (fired) {
            marker(frame, FrameStep::trigger_flash, LatencyMarker::trigger_flash);
        }
        marker(frame, FrameStep::simulation_end, LatencyMarker::simulation_end);
#ifdef AIMVAL_FRAME_WARP
        if (!render_thread && options.capture && !suppress_game_input && !options.play_test &&
            !options.switch_test && !options.perf_sweep && !player_settings().smooth_aim &&
            player_settings().frame_warp &&
            std::abs(frame.map_camera.fov_16_9 - settings.fov_16_9) < 0.01) {
            frame.frame_warp_sensitivity = settings.yaw_per_count *
                (free_camera ? settings.sens : player_settings().sensitivity);
            frame.frame_warp_invert = !free_camera && player_settings().invert_mouse_y;
        }
#endif
        if (render_thread) {
            if (baseline_enabled) frame.baseline_enqueued_ns = av::monotonic_ns();
            render_thread->submit(std::move(frame));
        } else {
            draw(frame);
        }
        AV_TRACY_FRAME_MARK();
        ++id;
        if (death_captured && !options.play_test) break;
        if (drill && drill->playback_finished() && menus) {
            stop_render_thread();
            (void)input.drain(false);
            if (audio) audio->stop_ambience();
            drill.reset();
            workshop_score_eligible = false;
            menus->set_screen(Screen::creator);
            continue;
        }
        if (presentation && presentation->result && presentation->result->stats.complete &&
            (!presentation->death_age || presentation->fade >= 1)) {
            stop_render_thread();
            (void)input.drain(false);
            if (active_creator_recording && drill) {
                finish_creator(true);
            } else {
                if (std::exchange(workshop_score_eligible, false) && menus && drill &&
                    presentation->result->id == drill->id() && drill->workshop_origin()) {
                    menus->submit_workshop_score(*drill->workshop_origin(), presentation->result->stats, drill->take_shared_recording());
                }
                show_results(*presentation->result);
                if (!online && !options.menu_flow && !options.play_test && !options.smoke &&
                    !options.capture && !options.menu_capture && !duel_smoke && !solo &&
                    drill && !drill->workshop_origin() && !drill->playback_active()) {
                    pending_auto_restart = menus->should_auto_restart(presentation->result->stats.playerDied);
                }
                if (restart_test) {
                    if (!record_saved) throw std::runtime_error("Auto restart test record was not saved");
                    if (retry_started) break;
                    restart_test_results_at = av::monotonic_ns();
                    pending_auto_restart = true;
                }
            }
            if (options.smoke) {
                break;
            }
        }
    }

    if (render_thread) {
        render_thread->flush();
    }
    if (solo && options.output && !captured) {
        throw std::runtime_error("Solo Duel ended before the PNG capture");
    }
    if (options.death_shot && !death_captured) {
        throw std::runtime_error("Session ended before the death PNG capture");
    }
    if (duel_smoke && (!duel_smoke_ready || duel_smoke_image.is_null() || !online)) {
        throw std::runtime_error("Installed Duel smoke ended before the fight");
    }
    auto report = make_report(results, options, settings, latency, renderer, cap, input);
    if (!practice_skin_test.is_null()) report["practice_skin_test"] = std::move(practice_skin_test);
#ifdef AIMVAL_FRAME_WARP
    if (warp_benchmark) {
        const auto driver = latency.stats(benchmark_camera_offsets);
        std::ranges::sort(benchmark_submit_ms);
        report["frame_warp_benchmark"] = {
            {"mode", benchmark_mode}, {"warped_frames", benchmark_warped},
            {"samples", benchmark_submit_ms.size()},
            {"camera_to_gpu_samples", driver.camera_frames},
            {"camera_to_gpu_ms", driver.camera_to_gpu_ms},
            {"camera_sample_to_present_call_p50_ms", benchmark_submit_ms.empty() ? 0.0 :
                benchmark_submit_ms[benchmark_submit_ms.size() / 2]},
        };
    }
#endif
    if (pass_profiler) report["passTimings"] = pass_timings(*pass_profiler, results);
    if (baseline_enabled) {
        auto& baseline = report["render_baseline"];
        baseline["scene"] = loaded_map;
        // GPU samples have a profiler-local ID, not a client frame ID. Report
        // diagnostics separately rather than inventing a correlation.
        if (pass_profiler) baseline["gpu_diagnostics"] = {
            {"begun", pass_profiler->begun_frames()}, {"recorded", pass_profiler->recorded_frames()},
            {"skipped", pass_profiler->skipped_frames()}, {"disjoint", pass_profiler->disjoint_frames()},
            {"wait_failures", pass_profiler->wait_failures()},
            {"correlation", "not_available"}
        };
    }
    if (duel_smoke) report["duel_image"] = std::move(duel_smoke_image);
    const bool device_open = audio && audio->mixer.playback_device_open();
    report["background"] = {{"foreground", foreground}, {"cap_fps", background_cap}};
    report["audio"]["playback_device_open"] = device_open;
    if (!device_open) {
        report["audio"]["device_peak"] = 0;
    }
    if (audio) {
        // Cues that resolved to a real file and started, so a play test can prove routing.
        for (unsigned i = 0; i < av::audio::cue_names.size(); ++i) {
            report["audio"]["played"][av::audio::cue_names[i]] = audio->played[i];
            report["audio"]["requested"][av::audio::cue_names[i]] = audio->requested[i];
            report["audio"]["remote_requested"][av::audio::cue_names[i]] = audio->remote_requested[i];
        }
        for (const auto& skin : audio->bank().local_skins()) {
            if (skin.equip.empty() && skin.reload.empty()) {
                continue;
            }
            report["audio"]["local_skin_actions"].push_back(
                {{"id", skin.id}, {"equip", skin.equip.size()}, {"reload_rows", skin.reload.size()}});
        }
    }
    if (map) {
        report["map_batches"] = draw_counts(map_stats);
    }
    const auto slot_status_json = [&] {
        auto entries = nlohmann::json::array();
        for (int slot = 0; slot < 3; ++slot) {
            entries.push_back({{"slot", slot},
                               {"skin", slot_skins[slot].id},
                               {"fallback", slot_load_status[slot].fell_back},
                               {"error", slot_load_status[slot].error}});
        }
        return entries;
    };
    if (online) {
        const auto& client = online->client();
        report["online"] = {{"code", online->code()}, {"mode", online->mode()},
                            {"weapon", online->weapon()},
                            {"viewmodel_skin", drill_skin.id},
                            {"viewmodel_pack", drill_skin.pack.generic_string()},
                            {"slot_skins", {slot_skins[0].id, slot_skins[1].id, slot_skins[2].id}},
                            {"slot_status", slot_status_json()},
                            {"preview", online->preview()},
                            {"snapshots", client.snapshot_count()}, {"status", online->status()},
                            {"round", client.latest().duel ? client.latest().duel->round : 0}};
    }
    if (drill) {
        const auto& result = drill->result();
        report["drill"] = {{"id", menus->selected().id}, {"map", menus->selected().map},
                           {"rank", result.rank}, {"score", result.score},
                           {"time", result.time}, {"shots", result.shots}, {"hits", result.hits},
                           {"kills", result.kills}, {"hit_rate", result.hit_rate()},
                           {"peak_visible_bots", peak_visible_bots},
                           {"flashes_faced", result.flashesFaced},
                           {"flashes_blinded", result.flashesBlinded},
                           {"flash_blind_seconds", result.flashBlindSeconds},
                           {"complete", result.complete}, {"player_died", result.playerDied},
                           {"duration", drill->drill_file().doc.rules.duration},
                           {"record_saved", record_saved},
                           {"retry_started", retry_started},
                           {"volume", menus->settings().volume}, {"scene_size", scene_size},
                           {"viewmodel_skin", drill_skin.id},
                           {"viewmodel_pack", drill_skin.pack.generic_string()},
                           {"slot_skins", {slot_skins[0].id, slot_skins[1].id, slot_skins[2].id}},
                           {"slot_status", slot_status_json()},
                           {"impact_decals", drill->shot_effects().decals().size()},
                           {"loadout", {
                               {"slot", drill->active_slot()},
                               {"weapon", drill->active_weapon()},
                               {"viewmodel_weapon", drill->viewmodel_weapon()},
                               {"skin", active_skin},
                               {"primary", drill->slot_weapon(0)},
                               {"secondary", drill->slot_weapon(1)},
                               {"melee", drill->slot_weapon(2)},
                               {"equip_seconds", drill->equip_seconds()},
                               {"ready_seconds", drill->weapon_ready_seconds()},
                               {"equip_cues", audio ? audio->equip_cues : 0}}}};
        if (options.switch_test) {
            report["switch_test"] = switches;
            report["switch_timings"] = switch_timings;
        }
    }
    return report;
}

glm::vec3 drop_dead_to_ground(const av::sim::ProjectileWorld* world, glm::vec3 pos, double age)
{
    if (!world || age <= 0.) return pos;
    const av::sim::Vec3 origin{pos.x, pos.y + 0.1, pos.z};
    for (const auto& hit : world->crossings(origin, {0., -1., 0.}, 20.)) {
        if (hit.entering && hit.surface != av::sim::ShotSurface::ignored &&
            hit.surface != av::sim::ShotSurface::free) {
            const float floor_y = static_cast<float>(origin.y - hit.distance);
            if (pos.y > floor_y) {
                const float drop = 0.5f * 9.81f * static_cast<float>(age * age);
                pos.y = std::max(floor_y, pos.y - drop);
            }
            break;
        }
    }
    return pos;
}

}
