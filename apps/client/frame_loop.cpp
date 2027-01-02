#include "client.hpp"

#include <charconv>
#include "frame_report.hpp"
#include "screen_layout.hpp"
#include "av/render/upload_context.hpp"
#include "av/render/scene_target.hpp"
#include "av/render/render_mt/render_jobs.hpp"
#include "buy_menu_input.hpp"
#include "combat_report.hpp"
#include "moderation.hpp"
#include "duel_preview.hpp"
#include "agents/agent_data.hpp"
#include "agent_death_presentation.hpp"
#include "death_camera.hpp"
#ifdef AIMVAL_FRAME_WARP
#include "frame_warp.hpp"
#endif
#include "drill_session.hpp"
#include "actor_actions.hpp"
#include "practice_lineups.hpp"
#include "drill_draw.hpp"
#include "drill_render_shape_policy.hpp"
#include "agent_world_fx.hpp"
#include "agent_cue_player.hpp"
#include "hush_world_fx.hpp"
#include "jett_world_fx.hpp"
#include "reyna_world_fx.hpp"
#include "neon_world_fx.hpp"
#include "raze_world_fx.hpp"
#include "iso_world_fx.hpp"
#include "ingame_hud.hpp"
#include "replay_bar.hpp"
#include "kill_banner.hpp"
#include "map_use_prompt.hpp"
#include "loading_motion.hpp"
#include "map_offscreen.hpp"
#include "map_session.hpp"
#include "rope_visual.hpp"
#include "online_session.hpp"
#include "observed_presentation.hpp"
#include "discord_presence.hpp"

#include "av/core/buddies.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/clock.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/input/raw_input.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/transport.hpp"
#include "av/render/d3d11_renderer.hpp"
#include "crosshair.hpp"
#include "crosshair_profile.hpp"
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
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/type_ptr.hpp>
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
    std::shared_ptr<const nlohmann::json> crosshair_profile;
    bool observing{};
    bool arenaWaiting{}, arenaFighting{};
    std::vector<av::sim::HitShape> shapes;
    // Test aid (AIMVAL_TEST_SHAPE_DUMP): the opponent's shapes for the dumped frame, and the
    // static shapes the old player_pose call produced, for the before overlay.
    std::vector<av::sim::HitShape> test_shapes;
    std::vector<av::sim::HitShape> test_static_shapes;
    // Pins non-static string_views in online agent instances across frame moves/overlap.
    std::array<std::shared_ptr<const std::string>, 2> duel_look_storage;
    std::vector<std::shared_ptr<const std::string>> drill_appearance_storage;
    std::vector<av::agents::Instance> agents;
    std::vector<DrillTracer> tracers;
    std::vector<DrillDecal> decals;
    std::vector<av::sim::DrillFlashThrow> flash_throws;
    std::vector<CloudburstVisual> clouds;
    std::vector<JettCloud> jett_clouds;
    std::int64_t jett_tick{};
    std::array<ReynaWorld, 2> reyna_world; // the viewer, then the opponent
    std::int64_t reyna_source_tick{};
    std::array<NeonWorld, 2> neon_world;
    std::int64_t neon_tick{};
    std::array<RazeWorld, 2> raze_world;
    std::int64_t raze_source_tick{};
    std::int64_t iso_tick = -1;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> iso_duel;
    std::vector<IsoActor> iso_actors;
    std::int64_t drill_tick{};
    av::sim::AbilityState abilities;
    std::array<av::sim::HushWorld, 2> hush_world; // the viewer, then the opponent
    std::int64_t hush_tick{};
    std::optional<av::net::DeathmatchBoundary> deathmatch_boundary;
    std::optional<av::net::DeathmatchWallState> deathmatch_walls;
    std::vector<HushBody> hush_bodies; // bones filled in once the agents are posed
    std::optional<MapDrawGeometry> map_geometry;
    av::sim::DrillSpecialView special;
    std::vector<ShieldBot> living_bots;
    std::string smoke_text;
    bool log_smoke{};
    av::sim::DrillBlind blind;
    bool nearsight = false;
    std::shared_ptr<const av::sim::FlashRules> flash_rules;
    std::vector<DrillHitBurst> bursts;
    std::optional<PredictedSparkFrame> predicted_sparks;
    std::vector<DrillBloodImpact> blood_impacts;
    std::vector<ActorHitPose> blood_anchors;
    const av::sim::DrillBodies* exact_hit_bodies{};
    std::uint64_t effects_epoch{};
    std::vector<DrillKillEvent> kills;
    std::string kill_skin, viewmodel_skin, viewmodel_weapon, requested_viewmodel_skin;
    std::uint64_t viewpoint_actor{};
    bool kill_banner{};
    std::optional<CombatReport> combat_report;
    std::optional<double> death_age;
    float fade{};
    std::optional<DamageIndicator> damage_indicator;
    IngameHudData ingame_hud;
    std::shared_ptr<const av::sim::ThrowPath> practice_preview;
    std::optional<ReplayBar> replay;
    double drill_seconds{};
    // Render time on the session clock, for agent animation (drill_seconds steps per tick).
    double agent_seconds{-1};
    unsigned visible_bots{};
    bool script_target{};
    unsigned script_shots{};
    unsigned hit_roll_stage{};
    std::string room_status;  // spectator line
    MatchTitle match_title;
    Menus::PlayerMenu player_menu;
    std::shared_ptr<av::StaticMap> waiting_range_map;
    av::MapEnvironment waiting_range_environment;
    int waiting_range_score{};
    std::uint64_t waiting_range_paired_at{};
    bool online_frame{};
    bool room_ready{};
    bool waiting_for_range{};
    std::optional<av::net::Tick> duel_smoke_tick;
    OverlayNetworkStats network_stats;
    std::optional<av::net::ShotView> remote_view;
    std::optional<DisplayedDuelTarget> prediction_target;
    // The immutable bodies definition is loaded once before the render thread
    // starts and lives until that thread is stopped.
    const av::sim::DrillBodies* prediction_target_bodies{};
    bool prediction_target_drawn{};
    // Dev aid (AIMVAL_FRAME_DUMP with --auto-walk): numbered PNG of this frame.
    std::optional<unsigned> dump_index;
    std::uint64_t buy_requested_at{};
};

void place_agent_head(av::agents::Instance& agent, std::span<const av::sim::HitShape> shapes,
                      const av::sim::DrillBodies& bodies, bool compact_skulls = false)
{
    unsigned head = 0;
    for (std::size_t i = 0; i < shapes.size(); ++i) {
        const auto& shape = shapes[i];
        if (shape.zone == av::sim::HitZone::head && (compact_skulls || bodies.is_skull(i)) &&
            head < agent.head.size()) {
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
    input.set_standard_retrieval(standard_raw_input);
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
    // AMD releases its DX11 driver interface before the renderer/device unwinds,
    // including exception paths. NVAPI keeps its existing longer lifetime.
    struct AmdLatencyScope {
        av::Latency& latency;
        ~AmdLatencyScope() { latency.shutdown_amd(); }
    } amd_latency_scope{latency};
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
        } else if (options.menu_capture == Screen::server_agent_picker) {
            menus->open_server_agent_picker();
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
    static const bool compact_drill_render_shapes =
        !Options::env_flag_true(std::getenv("AIMVAL_DRILL_FULL_RENDER_SHAPES"));
    std::array<std::uint64_t, 3> drill_render_pose_counts{};
    std::uint64_t drill_render_shapes_avoided = 0;
    results.window = pass_window;
    std::unique_ptr<av::MapGpuProfiler> pass_profiler;
    nlohmann::json live_pass_timings;
    // Pools outlive maps and the render thread. Lazily create each once on the
    // render owner, including when settings switch Lowest to Valorant at runtime.
    std::unique_ptr<av::render_mt::RenderJobPool> visibility_jobs;
    std::unique_ptr<av::render_mt::RenderJobPool> pose_jobs;
    const auto ensure_render_mt_pools = [&] {
        const auto config = options.render_mt_selection();
        if (!visibility_jobs && av::render_mt::enabled(config.effective, av::render_mt::Stage::visibility)) {
            av::render_mt::JobPoolConfig pool;
            pool.workers = options.render_mt_workers;
            pool.max_tasks = std::max(1u, options.render_mt_workers) * 2;
            pool.min_grain = 256;
            pool.inline_threshold = 512;
            visibility_jobs = std::make_unique<av::render_mt::RenderJobPool>(pool);
            av::log(av::LogLevel::info, std::format("render-mt visibility stage active: workers={}",
                                                    options.render_mt_workers));
        }
        if (!pose_jobs && av::render_mt::enabled(config.effective, av::render_mt::Stage::animation)) {
            av::render_mt::JobPoolConfig pool;
            pool.workers = options.render_mt_workers;
            pool.max_tasks = std::max(1u, options.render_mt_workers) * 2;
            pool.min_grain = 1;
            pool.inline_threshold = 1;
            pose_jobs = std::make_unique<av::render_mt::RenderJobPool>(pool);
            av::log(av::LogLevel::info, std::format("render-mt agent pose stage active: workers={}",
                                                    options.render_mt_workers));
        }
    };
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
    struct WeaponLoad {
        std::string skin_key, model, selected;
        // Frozen speculative appearance hints. They do not change asset identity
        // or grant entitlement; the live input still selects the authorized look.
        std::array<bool, av::buddies.size()> warm_buddies{};
        std::string warm_arms_agent;
        bool observed{};
        bool operator==(const WeaponLoad& other) const {
            return skin_key == other.skin_key && model == other.model && selected == other.selected &&
                observed == other.observed && (!observed || warm_arms_agent == other.warm_arms_agent);
        }
    };
    struct WeaponPresentation {
        DrillSkin skin;
        SlotLoadStatus status;
        std::shared_ptr<av::Viewmodel> model;
        // The equipped choice this was loaded for. A temporary skin has no key.
        WeaponLoad request;
    };
    std::map<std::string, WeaponPresentation, std::less<>> weapon_presentations;
    DrillSkin drill_skin;
    std::string active_skin;
    std::optional<DrillSession> drill;
    std::shared_ptr<const av::sim::FlashRules> flash_rules;
    // Keep the session's prediction histories off the frame loop's stack.
    std::unique_ptr<OnlineSession> online;
    struct WaitingRange {
        std::unique_ptr<DrillSession> session;
        std::shared_ptr<av::StaticMap> map;
        av::MapEnvironment environment;
        std::unique_ptr<DrillAudio> audio;
        std::array<WeaponPresentation, 3> slots;
        std::string start_weapon;
        bool active{};
    };
    WaitingRange waiting_range;
    constexpr std::string_view waiting_range_agent = "vulcan";
    std::uint64_t waiting_range_paired_at{};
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
    std::optional<MapLoadIdentity> attempted_online_load;
    std::future<RoomConnection> connecting;
    std::unique_ptr<QuickHostSession> active_quick_arena;
    std::future<std::unique_ptr<av::StaticMap>> map_preload;
    std::future<std::shared_ptr<av::net::MovementMap>> terrain_load;
    std::string map_preload_name;
    std::optional<std::uint64_t> connect_started;
    std::future<nlohmann::json> party_request;
    std::future<nlohmann::json> party_heartbeat;
    std::future<nlohmann::json> match_chat_request;
    auto next_match_chat_poll = std::chrono::steady_clock::now();
    struct ChatChannel {
        LobbyChat history;
        std::future<nlohmann::json> request;
        std::deque<MatchChatMessage> pending;
        std::chrono::steady_clock::time_point next_poll{};
        std::optional<MatchChatMessage> sending;
    } match_chat_channel, global_chat_channel;
    std::pair<av::net::Tag, std::uint64_t> match_chat_session{}, match_chat_request_session{};
    PlayerRankPoll player_ranks;
    NameGradients room_name_styles;
    NameGradient quick_opponent_style{};
    bool rank_poll_pending = false;
    bool ranks_available = false;
    std::string match_chat_error;
    std::chrono::steady_clock::time_point match_chat_error_at;
    MatchChatScope match_chat_error_scope{};
    std::chrono::steady_clock::time_point chat_cleared_at{};
    int chat_clear_generation{};
    bool match_chat_was_open = false;
    // Dev aid for the match chat check: AIMVAL_TEST_MATCH_CHAT sends one line once chat is ready.
    const char* test_match_chat = std::getenv("AIMVAL_TEST_MATCH_CHAT");
    bool test_match_chat_sent = false;
    std::string party_operation;
    bool party_pick_agent = false;
    bool update_restart_pending = false;
    auto next_party_refresh = std::chrono::steady_clock::now();
    auto next_party_heartbeat = next_party_refresh;
    bool duel_smoke_begin = duel_smoke;
    bool duel_smoke_ready = false;
    std::optional<std::chrono::steady_clock::time_point> duel_smoke_round;
    std::mutex displayed_mutex;
    std::optional<av::net::ShotView> displayed;
    std::optional<DisplayedDuelTarget> displayed_target;
    std::optional<DrillAudio> audio;
    // Rope audio edges: attach and detach once per change, slide on a speed scaled cadence.
    bool rope_attached_audio = false;
    double rope_slide_audio = 0, rope_audio_seconds = 0;
    const bool playback = std::getenv("AIMVAL_AUDIO_BUS") ||
        (options.capture && !options.smoke && !options.play_test &&
         !options.menu_capture && !options.menu_flow && !options.latency_report);
    std::optional<DrillDraw> drill_draw;
    // Agents, collision and map (map_preload) of the likely next drill, loaded behind the menus.
    std::future<void> drill_preload;
    std::string likely_map, tried_map;
    std::uint64_t likely_map_at = 0;
    std::optional<AgentWorldFx> agent_world_fx;
    bool agent_world_fx_tried = false;
    std::optional<HushWorldFx> hush_world_fx;
    bool hush_world_fx_tried = false;
    std::optional<JettWorldFx> jett_world_fx;
    bool jett_world_fx_tried = false;
    std::optional<ReynaWorldFx> reyna_world_fx;
    bool reyna_world_fx_tried = false;
    std::optional<av::sim::ReynaRules> reyna_rules;
    std::optional<NeonWorldFx> neon_world_fx;
    bool neon_world_fx_tried = false;
    std::optional<RazeWorldFx> raze_world_fx;
    bool raze_world_fx_tried = false;
    std::optional<IsoWorldFx> iso_world_fx;
    decltype(Frame::iso_duel) iso_duel;
    HushWorldClock hush_clock;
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
    const std::string_view match_collection_capture = [&]() -> std::string_view {
        const auto* value = std::getenv("AIMVAL_TEST_MATCH_COLLECTION");
        return solo && options.output && value ? value : "";
    }();
    unsigned match_capture_frames = 0;
    std::uint64_t match_capture_previous = 0, match_capture_snapshots = 0;
    std::vector<double> match_capture_ms;
    match_capture_ms.reserve(match_collection_capture.empty() ? 0 : 360);
    std::atomic_bool captured = false;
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
    std::atomic_bool arena_roster_shot{}, arena_observer_shot{}, arena_afk_shot{};
    const bool capture_watch = arena_shot_dir && std::getenv("AIMVAL_TEST_ARENA_WATCH");
    unsigned arena_shot_frames = 0;
    RenderStageTracker stage_tracker;

    // Dev aids for near camera checks (docs/NEAR_CAMERA_FLICKER_SPEC.md): AIMVAL_CAMERA_TRACE
    // logs the rendered camera per frame as CSV, and AIMVAL_FRAME_DUMP saves each frame of an
    // --auto-walk as a numbered PNG in that folder. Dumping steps the session a fixed 1/60 s per
    // frame, so two runs walk the same path and their frames compare pixel for pixel.
    ReplayControls replay_controls;
    const bool replay_test = options.play_test && options.smoke && std::getenv("AIMVAL_TEST_REPLAY");
    const bool watch_test = replay_test && Menus::lobby_capture_view() == "watch";
    nlohmann::json watch_report;
    std::size_t watch_frame = 0;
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
        dir && *dir && (options.auto_walk || warp_benchmark || replay_test ||
            (options.menu_capture && Menus::lobby_capture_view() == "practice"))) {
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
    auto& late_input = input.late_sample();
#endif
    const bool test_waiting_range = options.smoke && std::getenv("AIMVAL_TEST_WAITING_RANGE");
    bool drawing_waiting_range{};
    bool test_shown_range{};
    const auto draw = [&](Frame& frame, av::StaticMap* warm_map = nullptr) {
        auto* const draw_map = warm_map ? warm_map
            : frame.waiting_range_map ? frame.waiting_range_map.get() : map.get();
        ensure_render_mt_pools();
        if (baseline_enabled && frame.baseline_enqueued_ns)
            frame.baseline.queue_wait_ns = av::monotonic_ns() - frame.baseline_enqueued_ns;
        if (options.threaded && !warm_map) {
            BaselineScope sample(baseline_enabled ? &frame.baseline.dxgi_wait_ns : nullptr);
            stage_tracker.set(RenderStage::wait_latency, frame.id);
            AV_TRACY_ZONE("Render::wait_for_frame");
            (void)renderer.wait_for_frame();
        }
        const std::scoped_lock context_lock(av::upload_context_mutex);
        const auto range_render_started = test_waiting_range ? av::monotonic_ns() : 0;
        const bool range_frame = bool(frame.waiting_range_map);
        if (test_waiting_range && frame.waiting_for_range && !range_frame && frame.room_ready)
            av::log(av::LogLevel::warning, "Range real map while waiting");
        const bool range_draw_changed = !warm_map &&
            std::exchange(drawing_waiting_range, range_frame) != range_frame;
        if (range_draw_changed && drill_draw)
            drill_draw->show_waiting_range(range_frame);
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
        const bool menu_over = match_overlay_visible || buy_menu_visible;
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
            menus->draw_connecting(renderer, options.vsync);
            return;
        }
        stage_tracker.set(RenderStage::render, frame.id);
        if (!warm_map) {
            marker(frame, FrameStep::render_submit_start, LatencyMarker::render_submit_start);
            frame.trace.record(FrameStep::render);
        }
        {
            AV_TRACY_ZONE("Render::frame");
        const bool profile_gpu = draw_map &&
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
        auto frame_environment = warm_map || frame.waiting_range_map
            ? frame.waiting_range_environment : map_environment;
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
        {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.scene_target_ns : nullptr);
            scene.reset(renderer.device(), layout.scene_width, layout.scene_height, video.samples, aa == 1);
        }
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
                drill_draw->set_hit_poses(frame.exact_hit_bodies, frame.blood_anchors);
            }
            std::optional<std::array<float, 3>> muzzle_view;
            if (frame.viewmodel && frame.hud.scope == 0) {
                frame.weapon.world_camera = frame.map_camera;
                frame.viewmodel->prepare(frame.weapon);
                muzzle_view = frame.viewmodel->muzzle_view_position();
            }
            if (drill_draw) {
                drill_draw->resolve_tracers(frame.tracers, frame.map_camera,
                    frame.weapon.fov_horizontal, float(layout.scene_width) / layout.scene_height,
                    muzzle_view, frame.effects_epoch, frame.viewmodel_skin, frame.viewmodel_weapon,
                    frame.viewpoint_actor, frame.requested_viewmodel_skin);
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
        const bool hush_playing = std::ranges::any_of(frame.hush_world, &av::sim::HushWorld::active);
        if (hush_playing && drill_draw && !hush_world_fx_tried) {
            hush_world_fx_tried = true;
            try {
                if (const auto file = av::FileLayers::upward(av::executable_folder())
                                          .resolve("agent-effects/hush-vfx/descriptor.json")) {
                    hush_world_fx.emplace(renderer.device(), file->parent_path());
                }
            } catch (const std::exception& e) {
                av::log(av::LogLevel::warning, std::string("Hush effects off: ") + e.what());
            }
        }
        if (hush_world_fx && !hush_playing) hush_world_fx->reset();
        if (!frame.jett_clouds.empty() && drill_draw && !jett_world_fx_tried) {
            jett_world_fx_tried = true;
            try {
                if (const auto file = av::FileLayers::upward(av::executable_folder())
                                          .resolve("agent-effects/jett-vfx/descriptor.json")) {
                    jett_world_fx.emplace(renderer.device(), file->parent_path());
                }
            } catch (const std::exception& e) {
                av::log(av::LogLevel::warning, std::string("Jett effects off: ") + e.what());
            }
        }
        const auto* map_solid = frame.map_geometry && frame.map_geometry->solid
            ? &*frame.map_geometry->solid : nullptr;
        const bool reyna_playing = std::ranges::any_of(frame.reyna_world, &ReynaWorld::active);
        if (reyna_playing && drill_draw && !reyna_world_fx_tried) {
            reyna_world_fx_tried = true;
            try {
                if (const auto file = av::FileLayers::upward(av::executable_folder())
                                          .resolve("agent-effects/reyna-vfx/descriptor.json")) {
                    reyna_world_fx.emplace(renderer.device(), file->parent_path());
                }
            } catch (const std::exception& e) {
                av::log(av::LogLevel::warning, std::string("Reyna effects off: ") + e.what());
            }
        }
        if (reyna_world_fx && !reyna_playing) reyna_world_fx->reset();
        if (reyna_playing && reyna_rules) {
            for (auto& world : frame.reyna_world) world.orb_life = std::llround(reyna_rules->orbSeconds * av::sim::tick_rate);
            // The orb she would use grows, as nearest() in the sim picks it.
            const av::sim::Vec3 eye{frame.map_camera.eye[0], frame.map_camera.eye[1], frame.map_camera.eye[2]};
            double closest = reyna_rules->orbSearchMeters;
            for (const auto& orb : frame.reyna_world[0].orbs) {
                if (frame.reyna_world[0].charges <= 0) break;
                const double away = glm::distance(orb.position, eye);
                if (away <= closest && (!map_solid || map_solid->sight_clear(eye, orb.position))) {
                    closest = away;
                    frame.reyna_world[0].aimed = orb.id;
                }
            }
        }
        const bool neon_playing = std::ranges::any_of(frame.neon_world, &NeonWorld::active);
        if (neon_playing && drill_draw && !neon_world_fx_tried) {
            neon_world_fx_tried = true;
            try {
                if (const auto file = av::FileLayers::upward(av::executable_folder())
                                          .resolve("agent-effects/neon-vfx/descriptor.json")) {
                    neon_world_fx.emplace(renderer.device(), file->parent_path());
                }
            } catch (const std::exception& e) {
                av::log(av::LogLevel::warning, std::string("Neon effects off: ") + e.what());
            }
        }
        if (neon_world_fx && !neon_playing) neon_world_fx->reset();
        const bool raze_playing = std::ranges::any_of(frame.raze_world, &RazeWorld::active);
        if (raze_playing && drill_draw && !raze_world_fx_tried) {
            raze_world_fx_tried = true;
            try {
                if (const auto file = av::FileLayers::upward(av::executable_folder())
                                          .resolve("agent-effects/raze-vfx/descriptor.json")) {
                    raze_world_fx.emplace(renderer.device(), file->parent_path());
                }
            } catch (const std::exception& e) {
                av::log(av::LogLevel::warning, std::string("Raze effects off: ") + e.what());
            }
        }
        if (raze_world_fx && !raze_playing) raze_world_fx->reset();
        std::vector<CloudburstVisual> jett_interiors;
        if (jett_world_fx) {
            const av::sim::Vec3 eye{frame.map_camera.eye[0], frame.map_camera.eye[1], frame.map_camera.eye[2]};
            std::erase_if(frame.clouds, [&](const CloudburstVisual& cloud) {
                if (!cloud.jett) return false;
                if (!cloud.ball && glm::distance(cloud.position, eye) < cloud.radius) {
                    jett_interiors.push_back(cloud);
                }
                return true;
            });
        }
        if (iso_world_fx && (frame.iso_tick < 0 || iso_duel != frame.iso_duel)) {
            iso_world_fx->reset();
        }
        iso_duel = frame.iso_duel;
        auto& orbs = frame.abilities.iso.orbs;
        if (!agent_world_fx) {
            std::erase_if(orbs, [&](const auto& orb) { return orb.until <= frame.drill_tick; });
        }
        const float background[] = {0.035f, 0.047f, 0.060f, 1.0f};
        const auto draw_shapes = [&, map_environment = frame_environment](ID3D11RenderTargetView* target,
                                     ID3D11DepthStencilView* depth, unsigned w, unsigned h) {
            scene_size = {w, h};
            static const av::sim::FlashRules empty_flash;
            drill_draw->set_agent_pose_jobs(options.threaded ? pose_jobs.get() : nullptr);
            drill_draw->draw(renderer.context(), target, depth, w, h, frame.map_camera,
                             map_environment,
                             drill ? drill->render_blocks() : std::span<const av::sim::Triangle>{},
                             frame.shapes,
                             frame.drill_seconds, frame.agents, frame.tracers, frame.decals,
                             frame.flash_throws,
                             frame.flash_rules ? *frame.flash_rules : empty_flash, frame.blind,
                             frame.bursts, video.anisotropy, video.ssao, draw_map != nullptr,
                             frame.blood_impacts, frame.effects_epoch,
                             {}, 0, frame.clouds,
                             agent_world_fx || iso_world_fx
                                 ? std::span<const av::sim::IsoOrb>{} : std::span<const av::sim::IsoOrb>{orbs},
                             frame.agent_seconds,
                             frame.predicted_sparks ? frame.predicted_sparks->sparks()
                                                    : std::span<const PredictedWorldSpark>{});
            if (frame.prediction_target) {
                if (drill_draw->has_agents()) {
                    frame.prediction_target->count = 0;
                    // Use the exact posed rig used to draw this frame. Never
                    // publish bind-pose or analytical proxies for a rigged actor.
                    const auto* rig = drill_draw->agent_posed_rig(frame.prediction_target->life.actor);
                    const auto* bodies = frame.prediction_target_bodies;
                    const auto names = drill_draw->agent_bone_names();
                    if (rig && bodies && rig->bone_count <= rig->joints.size() &&
                        rig->bone_count <= names.size()) {
                        const auto posed_names = names.first(rig->bone_count);
                        bool complete = true;
                        for (std::size_t i = 0; i < av::sim::DrillBodies::shapeCount; ++i) {
                            if (std::ranges::find(posed_names, bodies->shape_bone(i)) == posed_names.end()) {
                                complete = false;
                                break;
                            }
                        }
                        if (complete) {
                            const auto posed = bodies->place_from_bones(
                                std::span<const glm::mat4>(rig->joints.data(), rig->bone_count),
                                rig->model, rig->scale, frame.prediction_target->shapes, posed_names);
                            frame.prediction_target->count = posed.size();
                        }
                    }
                }
                frame.prediction_target_drawn = frame.prediction_target->count > 0;
            }
            // Reyna, Iso and Raze ability effects and the Counter Raze rocket, from the openVaim port.
            if (drill && agent_world_fx) {
                agent_world_fx->draw(renderer.context(), target,
                                     depth ? depth : drill_draw->arena_depth(), w, h,
                                     frame.map_camera, frame.drill_seconds,
                                     frame.drill_tick, frame.abilities, frame.living_bots,
                                     &frame.special, reyna_world_fx && reyna_world_fx->loaded(),
                                     raze_world_fx && raze_world_fx->loaded(),
                                     iso_world_fx.has_value(),
                                     reyna_world_fx && reyna_world_fx->owns_devour_beam());
            }
            if (hush_world_fx && hush_playing) {
                const auto bones = drill_draw->agent_bone_names();
                const auto bone = [&](const char* name) { return static_cast<std::size_t>(std::ranges::find(bones, name) - bones.begin()); };
                const auto splitter = bone("Splitter"), spine2 = bone("Spine2"), head = bone("Head");
                std::erase_if(frame.hush_bodies, [&](HushBody& body) {
                    const auto* rig = drill_draw->agent_posed_rig(body.id);
                    if (!rig || (std::max)({splitter, spine2, head}) >= rig->bone_count) return true;
                    body.splitter = rig->model * rig->joints[splitter];
                    body.spine2 = rig->model * rig->joints[spine2];
                    body.head = rig->model * rig->joints[head];
                    return false;
                });
                hush_world_fx->draw(renderer.context(), target, depth ? depth : drill_draw->arena_depth(), w, h,
                                    frame.map_camera, frame.hush_tick, frame.hush_world, frame.hush_bodies,
                                    map_solid);
            }
            if (jett_world_fx) {
                auto* const world_depth = depth ? depth : drill_draw->arena_depth();
                jett_world_fx->draw(renderer.context(), target, world_depth, w, h,
                                    frame.map_camera, frame.jett_tick, frame.jett_clouds, map_solid);
                // The camera smoke overlay must composite over the exterior particles.
                drill_draw->draw_clouds(renderer.context(), target, world_depth, w, h,
                                        frame.map_camera, jett_interiors);
            }
            if (reyna_world_fx && reyna_playing) {
                auto& opponent = frame.reyna_world[1];
                if (const auto* rig = opponent.active ? drill_draw->agent_posed_rig(remote_agent_id) : nullptr) {
                    const auto bones = drill_draw->agent_bone_names();
                    const auto pose = [&](const char* name) -> std::optional<glm::mat4> {
                        const auto slot = static_cast<std::size_t>(std::ranges::find(bones, name) - bones.begin());
                        if (slot >= bones.size() || slot >= rig->bone_count) return std::nullopt;
                        return rig->model * rig->joints[slot];
                    };
                    opponent.spine = pose("Spine4");
                    opponent.head = pose("Head");
                    opponent.hand = pose("L_Hand");
                }
                reyna_world_fx->draw(renderer.context(), target, depth ? depth : drill_draw->arena_depth(), w, h,
                                     frame.map_camera, frame.hush_tick, frame.reyna_source_tick, frame.reyna_world);
            }
            if (neon_world_fx && neon_playing) {
                auto& [own, opponent] = frame.neon_world;
                if (own.active && frame.viewmodel && frame.hud.scope == 0) {
                    if (const auto hand = frame.viewmodel->ability_socket("R_Hand")) {
                        own.view_hand = glm::make_mat4(hand->data());
                    }
                }
                if (const auto* rig = opponent.active ? drill_draw->agent_posed_rig(remote_agent_id) : nullptr) {
                    const auto bones = drill_draw->agent_bone_names();
                    const auto names = NeonWorldFx::bone_names();
                    for (std::size_t i = 0; i < names.size(); ++i) {
                        const auto bone = std::ranges::find(bones, names[i]);
                        const auto slot = static_cast<std::size_t>(bone - bones.begin());
                        if (bone != bones.end() && slot < rig->bone_count) {
                            opponent.bones[i] = rig->model * rig->joints[slot];
                        }
                    }
                }
                neon_world_fx->draw(renderer.context(), target, depth ? depth : drill_draw->arena_depth(), w, h,
                                    frame.map_camera, frame.neon_tick, frame.neon_world);
            }
            if (raze_world_fx && raze_world_fx->loaded() && raze_playing) {
                auto& opponent = frame.raze_world[1];
                if (opponent.active) {
                    if (const auto* rig = drill_draw->agent_posed_rig(remote_agent_id)) {
                        const auto bones = drill_draw->agent_bone_names();
                        constexpr std::array names{"L_Foot", "R_Knee", "Spine1"};
                        for (std::size_t i = 0; i < names.size(); ++i) {
                            const auto slot = std::ranges::find(bones, names[i]);
                            const auto index = static_cast<std::size_t>(slot - bones.begin());
                            if (slot != bones.end() && index < rig->bone_count) {
                                opponent.launch_bones[i] = rig->model * rig->joints[index];
                            }
                        }
                    }
                }
                raze_world_fx->draw(renderer.context(), target,
                                    depth ? depth : drill_draw->arena_depth(), w, h,
                                    frame.map_camera, frame.hush_tick, frame.raze_source_tick,
                                    frame.raze_world);
            }
            if (iso_world_fx && frame.iso_tick >= 0) {
                const auto bones = drill_draw->agent_bone_names();
                auto hand = std::ranges::find(bones, "L_WeaponPoint");
                if (hand == bones.end()) hand = std::ranges::find(bones, "L_Hand");
                const auto slot = static_cast<std::size_t>(hand - bones.begin());
                for (auto& actor : frame.iso_actors) {
                    if (actor.local) {
                        if (frame.viewmodel && frame.hud.scope == 0) {
                            if (const auto socket = frame.viewmodel->ability_socket("L_Hand")) {
                                actor.castBone = glm::make_mat4(socket->data());
                            }
                        }
                        continue;
                    }
                    const auto* rig = drill_draw->agent_posed_rig(actor.id);
                    if (rig && slot < rig->bone_count && hand != bones.end()) {
                        actor.castBone = rig->model * rig->joints[slot];
                    }
                }
                iso_world_fx->draw(renderer.context(), target, depth ? depth : drill_draw->arena_depth(), w, h,
                                   frame.map_camera, frame.iso_tick, frame.iso_actors, orbs);
            }
            if (frame.deathmatch_boundary || (frame.deathmatch_walls && frame.deathmatch_walls->standing)) {
                drill_draw->draw_deathmatch_barrier(renderer.context(), target, depth, w, h, frame.map_camera,
                    frame.deathmatch_boundary ? &*frame.deathmatch_boundary : nullptr,
                    frame.deathmatch_walls ? &*frame.deathmatch_walls : nullptr, frame.drill_seconds);
            }
        };
        {
            BaselineScope baseline_scope(baseline_enabled ? &frame.baseline.scene_ns : nullptr);
            AV_TRACY_ZONE("Render::scene");
            if (draw_map) {
                const bool use_pvs = (menus && !legacy_video_controls_enabled)
                    ? true : (options.pvs && video.map_culling);
                // Training arenas have no lightmap. Their fixed shadow maps are cached after the first draw.
                if (menus && !legacy_video_controls_enabled && !draw_map->has_lightmaps()) {
                    video.shadows = options.map_video.shadows;
                }
                draw_map->set_doors(frame.map_geometry
                    ? std::span<const av::MapDoorTransform>(frame.map_geometry->doors)
                    : std::span<const av::MapDoorTransform>{});
                draw_map->set_render_jobs(options.threaded ? visibility_jobs.get() : nullptr);
                if (frame.waiting_range_map) {
                    draw_map->set_range_scoreboard(frame.waiting_range_score, 0);
                }
                map_stats = draw_map->draw(renderer.context(), scene.target(), layout.scene_width,
                                       layout.scene_height, frame.map_camera, frame_environment,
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
                        return map_solid && !map_solid->sight_clear(from, to);
                    });
            }
        }
#ifdef AIMVAL_FRAME_WARP
        if (benchmark_warp) {
            auto target = frame.map_camera;
            target.yaw += 0.035f;
            frame.benchmark_sample_ns = av::monotonic_ns();
            if (!frame_warp.ready(renderer.device()) ||
                !frame_warp.apply(renderer.context(), scene.target(), draw_map->world_depth(),
                                  frame.map_camera, target)) {
                throw std::runtime_error("Frame Warp benchmark: " + frame_warp.error());
            }
            ++benchmark_warped;
        } else if (draw_map && scene.samples() == 1 && frame.frame_warp_sensitivity != 0 && !menu_over &&
            !frame.observing && !frame.death_age && frame.fade == 0 && window.focused() &&
            frame_warp.ready(renderer.device())) {
            const auto* late = input.drain_late();
            if (late && !frame.ingame_hud.scoreboard.empty()) {
                late_input.clear_wheel();
                input.discard_wheel();
            }
            const auto changes_look_gain = [&](const av::KeyEdge& edge) {
                if (!menus || edge.key == 0) return false;
                const auto& binds = menus->settings().binds;
                const auto bound = [&](const char* action) {
                    const auto keys = binds.find(action);
                    return keys != binds.end() && std::ranges::any_of(*keys, [&](const auto& key) {
                        return key == edge.key;
                    });
                };
                if (bound("ads") || bound("adsZoom2")) return true;
                constexpr const char* weapon_actions[]{"reload", "equipPrimary", "equipSecondary",
                                                        "equipMelee", "equipLast"};
                return edge.down && std::ranges::any_of(weapon_actions, bound);
            };
            // Reproject only when a single gain applies to every motion event.
            if (late && std::ranges::none_of(late->edges, changes_look_gain) &&
                std::ranges::any_of(late->events, [](const av::InputEvent& event) {
                    return event.kind == av::InputEvent::Kind::motion;
                })) {
                constexpr double radians = std::numbers::pi / 180;
                av::ViewAngles late_view;
                late_view.yaw = frame.map_camera.yaw / radians;
                late_view.pitch = frame.map_camera.pitch / radians;
                late_view.apply_look(*late, frame.frame_warp_sensitivity,
                                     settings.pitch_limit, 1, frame.frame_warp_invert);
                auto target = frame.map_camera;
                target.yaw = static_cast<float>(late_view.yaw * radians);
                target.pitch = static_cast<float>(late_view.pitch * radians);
                frame_warp.apply(renderer.context(), scene.target(), draw_map->world_depth(),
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
            if (draw_map && video.valorant_lighting) {
                weapon.map_lighting = draw_map->viewmodel_lighting(frame.map_camera, frame_environment, video);
            }
            frame.viewmodel->draw(renderer.context(), scene.target(), layout.scene_width,
                                  layout.scene_height, weapon);
            gpu_pass_end();
        }
        if (warm_map) {
            if (ingame_hud && frame.ingame_hud.active) {
                frame.ingame_hud.minimap = &draw_map->minimap();
                if (online)
                    ingame_hud->set_map(frame.ingame_hud.map_id, frame.ingame_hud.minimap);
                else
                    ingame_hud->draw(renderer.context(), scene.target(), layout.scene_width, layout.scene_height,
                                     frame.ingame_hud, {}, false, 0);
            }
            if (profiling) pass_profiler->end_frame(renderer.context());
            return;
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
                const D3D11_TEXTURE2D_DESC desc{fw, fh, 1, 1, DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0},
                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
                // Typeless, so the kill banner can blend through an sRGB view as in the window.
                const CD3D11_RENDER_TARGET_VIEW_DESC view_desc(D3D11_RTV_DIMENSION_TEXTURE2D,
                                                              DXGI_FORMAT_R8G8B8A8_UNORM);
                if (FAILED(renderer.device()->CreateTexture2D(&desc, nullptr, &frame_texture)) ||
                    FAILED(renderer.device()->CreateRenderTargetView(frame_texture.Get(), &view_desc,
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
        constexpr unsigned hidden = 0;
        // Whiteout covers the scene and viewmodel. The HUD stays legible above it.
        if (drill_draw && !frame.combat_report && frame.fade == 0 &&
            frame.blind.from >= 0) {
            const double age = frame.drill_seconds - frame.blind.from;
            if (age >= 0 && age < frame.blind.seconds + 1) { // draw_blind ends each fade itself
                drill_draw->draw_blind(renderer.context(), hud_target, hud_w, hud_h,
                                       frame.map_camera, frame.blind, frame.drill_seconds);
            }
        }
        if (crosshair && !frame.combat_report && frame.fade == 0) {
            auto hud = frame.hud;
            hud.stretch = static_cast<float>(screen.stretch_x);
            hud.movement_error_px *= hud_h;
            hud.firing_error_px *= hud_h;
            if (!(hidden & 16))
                crosshair->draw(renderer.context(), hud_target, hud_w, hud_h,
                                *frame.crosshair_profile, hud);
        }
        if (ingame_hud && frame.ingame_hud.active && frame.fade < 1) {
            frame.ingame_hud.kill_banner = frame.kill_banner;
            frame.ingame_hud.minimap = draw_map && !(hidden & 1) ? &draw_map->minimap() : nullptr;
            if (frame.practice_preview) {
                const auto& camera = frame.map_camera;
                const av::sim::Vec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
                const auto forward = av::map_forward(camera.yaw, camera.pitch);
                const av::sim::Vec3 front{forward[0], forward[1], forward[2]};
                const auto right = glm::normalize(glm::cross(front, av::sim::Vec3{0, 1, 0}));
                const auto up = glm::cross(right, front);
                const double tan_y = std::tan(camera.fov_16_9 * std::numbers::pi / 360) * 9 / 16;
                const double tan_x = tan_y * layout.scene_width / layout.scene_height;
                const auto roll_cos = std::cos(camera.roll);
                const auto roll_sin = std::sin(camera.roll);
                const auto project = [&](av::sim::Vec3 point) -> std::optional<std::array<float, 2>> {
                    const auto delta = point - eye;
                    const auto depth = glm::dot(front, delta);
                    if (depth <= .1) return std::nullopt;
                    const double x = glm::dot(right, delta), y = glm::dot(up, delta);
                    return std::array{float((x * roll_cos - y * roll_sin) / (depth * tan_x)),
                                      float((x * roll_sin + y * roll_cos) / (depth * tan_y))};
                };
                if (frame.practice_preview) {
                    auto& projected = frame.ingame_hud.practice_path;
                    projected.clear();
                    projected.reserve(frame.practice_preview->points.size());
                    for (const auto point : frame.practice_preview->points) projected.push_back(project(point));
                }
            }
            frame.ingame_hud.scoreboard.offset_x = game_frame.TopLeftX;
            frame.ingame_hud.scoreboard.offset_y = game_frame.TopLeftY;

        }
        if (ingame_hud && frame.fade < 1) {
            const bool show_title = !match_overlay_visible && !buy_menu_visible &&
                !frame.combat_report && frame.ingame_hud.scoreboard.empty() && frame.player_menu.name.empty();
            ingame_hud->draw(renderer.context(), hud_target, hud_w, hud_h, frame.ingame_hud,
                             frame.match_title, show_title,
                             double(av::monotonic_ns()) / 1e9);
            if (menus && frame.ingame_hud.chat_open) {
                menus->set_chat_settings_viewport({float(renderer.width()), float(renderer.height()),
                    game_frame.TopLeftX, game_frame.TopLeftY, float(hud_w), float(hud_h)},
                    ingame_hud->chat_layout(), frame.ingame_hud.chat_view.generation);
            }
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
        if (menus) menus->player_menu = std::move(frame.player_menu);
        if (menus && !menus->player_menu.name.empty() && !match_overlay_visible && !buy_menu_visible) {
            menus->draw_online_hud(renderer, frame.room_status);
        } else if (frame.combat_report && frame.fade < 1 && !match_overlay_visible && !buy_menu_visible) {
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
        if (match_collection_capture.empty() && solo && options.output && !captured && frame.room_ready && (frame.network_stats.rtt_ms
            )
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
        if (ingame_hud && frame.replay)
            ingame_hud->draw_replay(*frame.replay, renderer.width(), renderer.height());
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
            const bool afk = frame.match_title.kind == MatchTitleKind::afk && frame.waiting_range_map;
            auto& taken = afk ? arena_afk_shot : roster ? arena_roster_shot : frame.observing ?
                arena_observer_shot : waiting ? arena_waiting_shot : arena_paired_shot;
            if ((waiting || fighting || frame.observing || roster) && !taken && ++arena_shot_frames > 90) {
                const auto output = *arena_shot_dir / (afk ? "afk.png" : roster ? "roster.png" :
                    frame.observing ? "observer.png" : waiting ? "waiting.png" : "paired.png");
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
        if (test_waiting_range && frame.online_frame &&
            std::exchange(test_shown_range, range_frame) != range_frame) {
            av::log(av::LogLevel::info, std::format("{}: {:.2f} ms render",
                range_frame ? "Range shown" : "Duel shown",
                (av::monotonic_ns() - range_render_started) / 1e6));
        }
        bool visible = false;
        {
            AV_TRACY_ZONE("Render::present");
            visible = renderer.present(options.vsync);
        }
        if (!match_collection_capture.empty() && !captured && (frame.room_ready || match_capture_frames)) {
            const auto now = av::monotonic_ns();
            ++match_capture_frames;
            if (match_capture_frames == 60 && match_collection_capture != "closed") {
                menus->set_match_controls({.map = loaded_map});
                menus->open_match_overlay();
            }
            if (match_capture_frames == 70) {
                match_capture_snapshots = online->client().snapshot_count();
                if (match_collection_capture == "open")
                    menus->capture_open_control("#btn-overlay-collection");
            }
            if (match_capture_frames > 70)
                match_capture_ms.push_back(double(now - match_capture_previous) / 1e6);
            match_capture_previous = now;
            if (match_capture_ms.size() == 360) {
                if (match_collection_capture == "open" && (!menus->match_collection() ||
                    !menus->capture_open_control("collection-preview-ready")))
                    throw std::runtime_error("Collection did not open or its preview did not settle");
                if (!online || online->client().snapshot_count() <= match_capture_snapshots)
                    throw std::runtime_error("Duel stopped receiving snapshots during the Collection check");
                auto output = *options.output;
                save_render_target_png(output, renderer.device(), renderer.context(), renderer.target());
                output.replace_extension(".csv");
                std::ofstream timings(output);
                timings << "frame_ms\n";
                for (double ms : match_capture_ms) timings << ms << '\n';
                if (!timings) throw std::runtime_error("Could not write Collection frame timings");
                captured = true;
            }
        }
        stage_tracker.set(RenderStage::post_present, frame.id);
        marker(frame, FrameStep::present_end, LatencyMarker::present_end);
        const auto baseline_post_start = baseline_enabled ? av::monotonic_ns() : 0;
        if (visible && frame.waiting_range_paired_at) {
            av::log(av::LogLevel::info, std::format("Duels range to first Duel frame: {:.2f} ms",
                static_cast<double>(av::monotonic_ns() - frame.waiting_range_paired_at) / 1e6));
        }
        if (visible && frame.online_frame) {
            std::scoped_lock lock(displayed_mutex);
            displayed = frame.remote_view;
            if (frame.prediction_target_drawn && frame.prediction_target && displayed &&
                frame.prediction_target->view == *displayed)
                displayed_target = std::move(frame.prediction_target);
            else displayed_target.reset();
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
            if (drill_idle_test && !signaled_play && draw_map && !loaded_map.empty() &&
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
            if (draw_map) {
                frame.baseline.post_depth_copy_count = map_stats.post_depth_copy_count;
                frame.baseline.post_depth_copy_bytes = map_stats.post_depth_copy_bytes;
                frame.baseline.post_depth_direct_count = map_stats.post_depth_direct_count;
                frame.baseline.post_depth_direct_bytes = map_stats.post_depth_direct_bytes;
                frame.baseline.post_depth_borrowed_count = map_stats.post_depth_borrowed_count;
                frame.baseline.post_direct_resolve_count = map_stats.post_direct_resolve_count;
            }
            if (draw_map && map_stats.map_shader_diagnostics) {
                frame.baseline.map_shader_local_lights = map_stats.map_shader_local_lights;
                frame.baseline.map_shader_unlayered_eligible = map_stats.map_shader_unlayered_eligible;
                frame.baseline.map_shader_unlayered_draws = map_stats.map_shader_unlayered_draws;
                frame.baseline.map_shader_standard_draws = map_stats.map_shader_standard_draws;
                frame.baseline.map_shader_arena_draws = map_stats.map_shader_arena_draws;
                frame.baseline.map_shader_general_draws = map_stats.map_shader_general_draws;
            }
            if (draw_map) frame.baseline.visible_batches = map_stats.drawn;
            results.capture_baseline(frame.id, frame.trace, frame.baseline, options.threaded, visible);
        }
        if (options.threaded) {
            AV_TRACY_FRAME_MARK_NAMED("Render");
        }
    };

    std::optional<RenderThread<Frame>> render_thread;
    bool collection_render_suspended = false;
    const auto start_render_thread = [&](std::uint64_t previous) {
        render_thread.emplace(settings.lag, draw, previous, &window, &stage_tracker);
    };
    if (options.threaded && !menus) {
        start_render_thread(0);
    }
    const auto root = av::executable_folder();
    std::optional<av::sim::CloudburstRules> scene_cloud_rules;
    std::optional<av::sim::IsoRules> scene_iso_rules;
    const auto load_reyna_rules = [&] {
        if (!reyna_rules) reyna_rules = av::sim::AbilityRules::load(
            av::read_json(root / "data/rulesets/upstream.json")).reyna;
    };
    std::optional<av::sim::NeonRules> neon_rules;
    const auto neon_input = [&](const av::sim::AbilityView& view, const av::sim::PlayerState& player) {
        NeonWorld world;
        if (view.agent != av::sim::AgentId::neon) return world;
        if (!neon_rules) {
            neon_rules = av::sim::AbilityRules::load(av::read_json(root / "data/rulesets/upstream.json")).neon;
        }
        world.active = true;
        world.high_gear = view.highGear;
        world.sliding = view.sliding;
        world.feet = player.position;
        world.velocity = player.velocity;
        world.yaw = player.view.yaw;
        world.slide_ready = neon_rules->slide && view.sprinting && !view.sliding && player.grounded &&
            std::hypot(player.velocity.x, player.velocity.z) >= neon_rules->slideMinSpeed;
        return world;
    };
    const PlayerSettings default_player;
    const auto player_settings = [&]() -> const PlayerSettings& {
        return menus ? menus->settings() : (options.player ? *options.player : default_player);
    };
    const auto update_audio_volume = [&] {
        if (audio) {
            audio->set_volume(player_settings().volume, menus ? menus->ui_prefs().sfx_volume : 1.0f);
            audio->set_announcer_volume(player_settings().announcer_volume);
            audio->set_ambience_volume(waiting_range.active ? 0.f : player_settings().ambience_volume);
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
    const auto equipped_skin = [](const UiPreferences& preferences, std::string_view skin_key) {
        auto selected = preferences.equipped_skin(skin_key);
        if (skin_key == "melee" && selected == "default") selected.clear();
        return selected;
    };
    const auto weapon_load = [&](std::string_view skin_key, std::string_view model,
                                 const UiPreferences& preferences) {
        WeaponLoad request{std::string(skin_key), std::string(model), equipped_skin(preferences, skin_key)};
        // Buddy preferences are per account. Warm only explicitly selected supported
        // IDs, independent of account/entitlement checks used by live presentation.
        if (preferences.buddy_selections.is_object()) {
            for (const auto& account : preferences.buddy_selections) {
                if (!account.is_object()) continue;
                const auto found = account.find(request.skin_key);
                if (found == account.end() || !found->is_string()) continue;
                const auto& id = found->get_ref<const std::string&>();
                if (const auto* buddy = av::find_buddy(id); buddy && buddy->has_model())
                    request.warm_buddies[buddy - av::buddies.data()] = true;
            }
        }
        if (!preferences.agent.empty() && preferences.agent != "none")
            request.warm_arms_agent = std::string(normalize_duel_agent(preferences.agent));
        return request;
    };
    const auto warm_weapon_appearance = [](av::Viewmodel& model, const WeaponLoad& request) {
        av::ViewmodelInput appearance;
        appearance.arms_agent = request.warm_arms_agent;
        // Warm on the unpublished model's loading thread, not on draw.
        model.warm_appearance(appearance);
        for (std::size_t i = 0; i < av::buddies.size(); ++i) {
            if (!request.warm_buddies[i]) continue;
            appearance.gun_buddy = av::buddies[i].id;
            model.warm_appearance(appearance);
        }
    };
    const auto strict_weapon_load = [&](bool required) {
        return required && (options.play_test || !options.viewmodel.empty());
    };
    const auto build_weapon = [&](const WeaponLoad& request, bool required) {
        WeaponPresentation loaded;
        loaded.request = request;
        const std::wstring model_id(request.model.begin(), request.model.end());
        const auto skin = select_drill_skin(root, model_id,
            {request.selected.begin(), request.selected.end()});
        const auto load = [&](const DrillSkin& candidate) {
            if (candidate.pack.empty()) return;
            loaded.model = std::make_shared<av::Viewmodel>(
                renderer.device(), candidate.pack, root, candidate.id);
            warm_weapon_appearance(*loaded.model, request);
            loaded.skin = candidate;
        };
        try {
            load(skin);
        } catch (const std::exception& error) {
            if (strict_weapon_load(required)) throw;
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
        return loaded;
    };
    // Only the coordinator installs completed viewmodels. The worker owns its request
    // and builds a new model using the D3D device, without touching active slots or audio.
    std::string preloaded_weapon;
    WeaponLoad preload_request;
    std::future<WeaponPresentation> weapon_preload;
    WeaponLoad requested_weapon;
    bool requested_weapon_strict = false;
    std::future<WeaponPresentation> weapon_demand;
    const auto ready = [](const auto& job) {
        return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    };
    const auto cached_weapon = [&](std::string_view weapon, const WeaponLoad& request, bool required)
        -> const WeaponPresentation* {
        const auto found = weapon_presentations.find(weapon);
        if (found == weapon_presentations.end()) return nullptr;
        const auto& loaded = found->second;
        if ((!request.observed && loaded.request.skin_key.empty()) || (loaded.request == request &&
            (!strict_weapon_load(required) || !loaded.status.fell_back))) return &loaded;
        return nullptr;
    };
    const auto poll_weapon = [&](std::string_view weapon, const WeaponLoad& request, bool required)
        -> const WeaponPresentation* {
        if (const auto* cached = cached_weapon(weapon, request, required)) return cached;
        if (weapon_preload.valid() && preloaded_weapon == weapon && preload_request == request) {
            if (!ready(weapon_preload)) return nullptr;
            auto loaded = weapon_preload.get();
            if (!strict_weapon_load(required) || !loaded.status.fell_back) {
                return &weapon_presentations.insert_or_assign(std::string(weapon), std::move(loaded)).first->second;
            }
        }
        if (weapon_demand.valid()) {
            if (!ready(weapon_demand)) return nullptr;
            if (requested_weapon == request && requested_weapon_strict == strict_weapon_load(required)) {
                return &weapon_presentations.insert_or_assign(std::string(weapon), weapon_demand.get()).first->second;
            }
            // A superseded load may have failed. Only the current request can report that failure.
            weapon_demand = {};
        }
        requested_weapon = request;
        requested_weapon_strict = strict_weapon_load(required);
        weapon_demand = std::async(std::launch::async, [&, request, required] {
            return build_weapon(request, required);
        });
        return nullptr;
    };
    const auto make_weapon = [&](const WeaponLoad& request, bool required) {
        if (weapon_preload.valid() && !preloaded_weapon.empty() && request == preload_request) {
            auto loaded = weapon_preload.get();
            if (!strict_weapon_load(required) || !loaded.status.fell_back) return loaded;
        }
        return build_weapon(request, required);
    };
    const auto load_weapon = [&](std::string_view weapon, std::string_view skin_key,
                                 std::string_view model, const UiPreferences& preferences,
                                 bool required) -> const WeaponPresentation& {
        const auto request = weapon_load(skin_key, model, preferences);
        if (const auto* loaded = cached_weapon(weapon, request, required)) return *loaded;
        return weapon_presentations.insert_or_assign(std::string(weapon),
            make_weapon(request, required)).first->second;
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
                                          auto&& viewmodel_weapon, const UiPreferences& preferences,
                                          bool required = true) {
        for (int slot = 0; slot < 3; ++slot) {
            const std::string_view weapon = slot_weapon(slot);
            if (weapon == loaded_slot_weapons[slot]) continue;
            if (weapon.empty()) {
                set_slot_viewmodel(slot, weapon, {});
            } else {
                set_slot_viewmodel(slot, weapon,
                    load_weapon(weapon, skin_key(slot), viewmodel_weapon(slot),
                                preferences, required));
            }
        }
    };
    std::uint64_t next_weapon_warm = 0;
    const auto advance_weapon_preload = [&](bool schedule) {
        if (!weapon_preload.valid() && !schedule) return;
        if (weapon_preload.valid() && !ready(weapon_preload)) return;
        if (!weapon_preload.valid() && weapon_demand.valid()) return;
        const auto now = av::monotonic_ns();
        if (!weapon_preload.valid() && now < next_weapon_warm) return;
        next_weapon_warm = now + 100'000'000;
        const auto preferences = active_ui_prefs();
        if (weapon_preload.valid()) {
            auto loaded = weapon_preload.get();
            if (!preloaded_weapon.empty() &&
                preload_request.selected == equipped_skin(preferences, preload_request.skin_key) &&
                !cached_weapon(preloaded_weapon, preload_request, false)) {
                weapon_presentations.insert_or_assign(preloaded_weapon, std::move(loaded));
            }
        }
        if (!schedule || weapon_demand.valid()) return;
        for (const auto& group : av::sim::buy_groups()) {
            for (const auto gun : group.items) {
                if (av::sim::buy_is_armor(gun)) continue;
                auto request = weapon_load(gun, gun, preferences);
                if (cached_weapon(gun, request, false)) continue;
                preloaded_weapon = gun;
                preload_request = std::move(request);
                weapon_preload = std::async(std::launch::async, [&, request = preload_request] {
                    const bool background = SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
                    auto loaded = build_weapon(request, false);
                    if (background) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
                    return loaded;
                });
                return;
            }
        }
    };
    const auto warm_weapon_audio = [&] {
        for (std::size_t slot = 0; slot < loaded_slot_weapons.size(); ++slot) {
            if (!loaded_slot_weapons[slot].empty())
                audio->preload(loaded_slot_weapons[slot], slot_skins[slot].id);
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
        state.gun = waiting_range.active ? waiting_range.session->active_weapon()
            : std::string(online->waiting_to_buy() ? std::string_view(online->weapon()) : online->start_weapon());
        state.deathmatch = online->client().latest().deathmatchActive;
        state.deathmatch_phase = online->deathmatch_phase_state().phase;
        state.guns_only = online->waiting_to_buy();
        if (!state.deathmatch && !state.guns_only) {
            state.armor = !online->bought_armor().empty() ? online->bought_armor()
                : armor_points > 25 ? "heavy" : armor_points > 0 ? "light" : "";
        }
        state.key = buy_key_label();
        return state;
    };
    const auto sync_drill_slots = [&](const UiPreferences& preferences) {
        sync_slot_viewmodels(
            [&](int slot) -> std::string_view { return drill->slot_weapon(slot); },
            [&](int slot) { return drill->skin_key(slot); },
            [&](int slot) { return drill->viewmodel_weapon(slot); }, preferences);
        drill->set_tracer_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
        drill->set_inspect_clips(inspect_clip_flags());
    };
    const auto sync_drill_weapons = [&] {
        sync_drill_slots(active_ui_prefs());
        if (audio) warm_weapon_audio();
    };
    const auto apply_waiting_range_skins = [&] {
        auto& session = *waiting_range.session;
        const auto& slots = waiting_range.slots;
        session.set_tracer_skins({slots[0].skin.id, slots[1].skin.id, slots[2].skin.id});
        session.set_inspect_clips({slots[0].model && slots[0].model->has_inspect(),
            slots[1].model && slots[1].model->has_inspect(), slots[2].model && slots[2].model->has_inspect()});
    };
    const auto sync_waiting_range_weapons = [&](const UiPreferences& preferences) {
        auto& session = *waiting_range.session;
        for (int slot = 0; slot < 3; ++slot) {
            const auto& weapon = session.slot_weapon(slot);
            auto& asset = waiting_range.slots[slot];
            asset = weapon.empty() ? WeaponPresentation{} :
                load_weapon(weapon, session.skin_key(slot), session.viewmodel_weapon(slot), preferences, true);
            if (!weapon.empty()) waiting_range.audio->preload(weapon, asset.skin.id);
        }
        apply_waiting_range_skins();
    };
    // Draw into the scene target before accepting gameplay frames. The cold map and
    // viewmodel paths can allocate render resources, and this path never presents them.
    const auto warm_online_scene = [&](av::StaticMap& scene_map, std::string_view map_id,
                                       const av::MapCamera& camera, const av::MapEnvironment& environment,
                                       const std::shared_ptr<av::Viewmodel>& model, bool is_range) {
        Frame warm{};
        warm.room_ready = true;
        warm.map_camera = camera;
        warm.waiting_range_environment = environment;
        warm.viewmodel = model;
        if (waiting_range.session) warm.ingame_hud = waiting_range.session->presentation().hud;
        warm.ingame_hud.active = true;
        warm.ingame_hud.map_id = map_id;
        if (!is_range) warm.weapon.arms_agent = normalize_duel_agent(menus->settings().duel_agent);
        draw(warm, &scene_map);
    };
    const auto prepare_waiting_range = [&](const std::string& weapon, std::string secondary,
                                           const std::string& ruleset, const UiPreferences& preferences) {
        const auto started = test_waiting_range ? av::monotonic_ns() : 0;
        try {
            auto [session, pack] = DrillSession::start_waiting_range(
                root, weapon, std::move(secondary), ruleset, std::random_device{}());
            if (!session) {
                av::log(av::LogLevel::warning, "Duels range map is unavailable");
                return;
            }
            const std::wstring map_id(waiting_range_map_id.begin(), waiting_range_map_id.end());
            const auto poses = av::read_json(root / "data/render/poses.json");
            if (poses.at("maps").contains(waiting_range_map_id))
                waiting_range.environment = map_poses(root / "data", map_id, settings.fov_16_9).front().environment;
            waiting_range.map = std::make_shared<av::StaticMap>(renderer.device(), pack, map_sky(root, map_id));
            waiting_range.session = std::move(session);
            waiting_range.start_weapon = weapon;
            waiting_range.audio = std::make_unique<DrillAudio>(root, playback);
            sync_waiting_range_weapons(preferences);
            drill_draw->prepare_waiting_range(waiting_range_map_id, waiting_range_agent, weapon);
            warm_online_scene(*waiting_range.map, waiting_range_map_id,
                              waiting_range.session->camera(settings.fov_16_9),
                              waiting_range.environment,
                              waiting_range.slots[waiting_range.session->active_slot()].model, true);
            if (test_waiting_range) {
                av::log(av::LogLevel::info, std::format("Range prepared: {:.2f} ms",
                    (av::monotonic_ns() - started) / 1e6));
            }
        } catch (const std::exception& error) {
            waiting_range = {};
            av::log(av::LogLevel::warning, std::string("Duels range: ") + error.what());
        }
    };
    bool carried_loadout = false;
    struct PracticeSkinRequest {
        std::string weapon;
        WeaponLoad load;
        std::string failure;
        int defer_slot{-1};
        bool operator==(const PracticeSkinRequest&) const = default;
    };
    std::optional<PracticeSkinRequest> selected_practice_skin;
    PracticeSkinRequest loading_practice_skin;
    const auto local_collection_slot = [&] {
        return online ? online->active_slot() : drill ? drill->active_slot() : -1;
    };
    const auto collection_weapon_busy = [&] {
        if (!drill && !online) return false;
        const auto view = online ? online->weapon_view() : drill->weapon_view();
        const float fire_cycle = view.is_melee ? (view.melee_heavy ? 1.f : .5f)
            : std::max(view.fire_cycle_seconds, view.fire_interval_seconds);
        return view.reload_seconds >= 0 || (view.fire_seconds >= 0 && view.fire_seconds < fire_cycle);
    };
    std::optional<std::pair<std::string, int>> collection_agent;
    std::string local_collection_arms;
    std::string buddy_weapon, applied_buddy;
    bool buddy_change_waits_for_equip = false;
    if (menus) menus->match_collection_agent = [&](const std::string& agent) {
        collection_agent.emplace(agent, collection_weapon_busy() ? local_collection_slot() : -1);
    };
    const auto practice_skin_request = [&](const std::string& key, const std::string& id) {
        PracticeSkinRequest request{key, weapon_load(key, key, active_ui_prefs()), {}};
        request.load.selected = id;
        for (int slot = 0; slot < 3; ++slot) {
            const auto slot_key = online ? online->skin_key(slot) : std::string(drill->skin_key(slot));
            if (slot_key != key) continue;
            request.weapon = online ? online->slot_weapon(slot) : drill->slot_weapon(slot);
            request.load.model = online ? online->viewmodel_weapon(slot) : drill->viewmodel_weapon(slot);
            if (slot == local_collection_slot() && collection_weapon_busy()) request.defer_slot = slot;
            break;
        }
        return request;
    };
    const auto load_practice_skin = [&](const WeaponLoad& request) {
        const auto& selected = request.selected == "default" ? request.model : request.selected;
        const std::wstring selected_wide(selected.begin(), selected.end());
        WeaponPresentation candidate;
        candidate.request = request;
        if (candidate.request.skin_key == "melee" && candidate.request.selected == "default")
            candidate.request.selected.clear();
        try {
            candidate.skin = select_drill_skin(root, selected_wide, selected_wide);
            if (!candidate.skin.pack.empty()) {
                candidate.model = std::make_shared<av::Viewmodel>(
                    renderer.device(), candidate.skin.pack, root, candidate.skin.id);
                warm_weapon_appearance(*candidate.model, request);
            }
        } catch (const std::exception&) {
        }
        return candidate;
    };
    std::future<WeaponPresentation> practice_skin_job;
    const auto install_practice_skin = [&](const PracticeSkinRequest& request, WeaponPresentation candidate) {
        if (!candidate.model) return false;
        if (audio) audio->preload(request.weapon, candidate.skin.id);
        const auto& loaded = weapon_presentations.insert_or_assign(request.weapon, std::move(candidate)).first->second;
        for (int slot = 0; slot < 3; ++slot) {
            const auto current_weapon = online ? online->slot_weapon(slot) : drill->slot_weapon(slot);
            const auto key = online ? online->skin_key(slot) : std::string(drill->skin_key(slot));
            if (key == request.load.skin_key && current_weapon == request.weapon &&
                !(online && online->client().watching()))
                set_slot_viewmodel(slot, request.weapon, loaded);
        }
        if (waiting_range.session) {
            auto& range = *waiting_range.session;
            for (int slot = 0; slot < 3; ++slot) {
                if (range.skin_key(slot) != request.load.skin_key || range.slot_weapon(slot) != request.weapon)
                    continue;
                waiting_range.slots[slot] = loaded;
                waiting_range.audio->preload(request.weapon, loaded.skin.id);
            }
            apply_waiting_range_skins();
        }
        if (online && !online->client().watching()) {
            online->set_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
            online->set_inspect_clips(inspect_clip_flags());
        } else if (drill && !online) {
            drill->set_tracer_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
            drill->set_inspect_clips(inspect_clip_flags());
        }
        return true;
    };
    std::shared_ptr<const av::sim::ThrowPath> practice_preview;
    std::optional<PracticePose> practice_found;
    std::future<std::optional<PracticePose>> practice_search;
    std::jthread practice_worker;
    std::uint64_t practice_follow_at{};
    if (menus) menus->practice_action = [&](std::string_view action) {
        if (!drill || online || menus->selected().type != "practice") return MenuAction::none;
        const auto& player = drill->round().player();
        if (action == "practice-save") {
            menus->store_practice_pose(player);
            return MenuAction::none;
        }
        if (action == "practice-use-found" && practice_found) {
            menus->select_practice_pose(*practice_found);
            return MenuAction::start;
        }
        if (action == "practice-save-found" && practice_found) {
            menus->store_practice_pose(*practice_found);
            return MenuAction::none;
        }
        const auto eye = drill->movement().interpolate(player, player, 1.0).eye;
        auto projectiles = *drill->camera_world();
        projectiles.set_dynamic_triangles({});
        if (action == "practice-find") {
            if (!menus->practice_can_find || practice_search.valid()) return MenuAction::none;
            practice_found.reset();
            menus->practice_has_result = false;
            const auto yaw = static_cast<float>(player.view.yaw);
            const auto pitch = static_cast<float>(player.view.pitch);
            const auto dir = av::map_forward(yaw, pitch);
            const av::sim::Vec3 aim{dir[0], dir[1], dir[2]};
            const auto hit = projectiles.raycast_solid(eye, aim, 2500.f);
            if (!hit || aim.y >= 0 || std::abs(hit->normal.y) < drill->movement().capsule().walkableNormal) {
                menus->practice_hint = "Aim at the ground, then pause to find a lineup.";
                return MenuAction::none;
            }
            const auto tables = root / "data/practice";
            const auto& map_id = menus->selected().map;
            const auto reach_file = tables / (map_id + ".reach.bin");
            const auto stand_file = tables / (map_id + ".stand.bin");
            const auto target = eye + aim * hit->distance;
            auto collision = drill->collision();
            collision.set_dynamic_triangles({});
            const auto capsule = drill->movement().capsule();
            const av::sim::PlayerState standing{};
            const double standing_eye = drill->movement().interpolate(standing, standing, 1.0).eye.y;
            menus->practice_hint = "Searching for an Incendiary lineup";
            std::promise<std::optional<PracticePose>> result;
            practice_search = result.get_future();
            practice_worker = std::jthread([result = std::move(result), world = std::move(projectiles),
                collision = std::move(collision), capsule, standing_eye, current = player.position,
                target, reach_file, stand_file](std::stop_token stop) mutable {
                    try {
                        if (!lineup_target_reachable(reach_file, target)) {
                            result.set_value(std::nullopt);
                            return;
                        }
                        result.set_value(find_incendiary_lineup(world, collision, capsule, standing_eye,
                            current, target, read_lineup_stands(stand_file), stop));
                    } catch (...) {
                        result.set_exception(std::current_exception());
                    }
                });
            return MenuAction::none;
        }
        if (action == "practice-preview" || action == "practice-follow") {
            if (action == "practice-preview" || !practice_preview) {
                auto path = av::sim::incendiary_path(eye, player.view, projectiles);
                if (!path.landing) {
                    menus->practice_hint = "No landing point from this aim.";
                    return MenuAction::none;
                }
                practice_preview = std::make_shared<const av::sim::ThrowPath>(std::move(path));
            }
            practice_follow_at = action == "practice-follow" ? av::monotonic_ns() : 0;
            return MenuAction::resume;
        }
        return MenuAction::none;
    };
    if (menus) menus->try_practice_skin = [&](const std::string& key, const std::string& id,
                                             std::string failure) -> bool {
        if (!drill && !online) return false;
        selected_practice_skin = practice_skin_request(key, id);
        selected_practice_skin->failure = std::move(failure);
        return true;
    };
    const auto advance_practice_skin = [&](std::uint64_t previous_frame) {
        if (ready(practice_skin_job) && (selected_practice_skin != loading_practice_skin ||
            loading_practice_skin.defer_slot != local_collection_slot())) {
            if (selected_practice_skin == loading_practice_skin && collection_weapon_busy() &&
                local_collection_slot() >= 0) {
                const auto slot = local_collection_slot();
                const auto key = online ? online->skin_key(slot) : std::string(drill->skin_key(slot));
                if (key == loading_practice_skin.load.skin_key) {
                    selected_practice_skin->defer_slot = loading_practice_skin.defer_slot = slot;
                    return;
                }
            }
            auto loaded = practice_skin_job.get();
            if (selected_practice_skin == loading_practice_skin) {
                const bool was_threaded = bool(render_thread);
                stop_render_thread();
                if (install_practice_skin(loading_practice_skin, std::move(loaded))) {
                    menus->equip_collection_skin(loading_practice_skin.load.skin_key,
                                                 loading_practice_skin.load.selected);
                } else {
                    menus->error(loading_practice_skin.failure);
                }
                selected_practice_skin.reset();
                if (was_threaded) start_render_thread(previous_frame);
            }
        }
        if (selected_practice_skin && !practice_skin_job.valid()) {
            loading_practice_skin = *selected_practice_skin;
            practice_skin_job = std::async(std::launch::async, [&, request = loading_practice_skin.load] {
                return load_practice_skin(request);
            });
        }
    };
    const auto start_with_carry = [&] {
        const auto saved = av::sim::carried_buy(menus->settings().drill_loadouts,
            drill->id(), drill->buy_original());
        carried_loadout = drill->buy_allowed() && !saved.empty();
        (void)drill->apply_carry(saved);
        sync_drill_slots(active_ui_prefs());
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
        if (menus->selected().type == "practice") {
            if (audio) audio->stop_ambience();
            menus->set_screen(Screen::drills);
            return;
        }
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
    ScoreboardMenu scoreboardMenu(window.handle());
    ScoreboardCursor scoreboardCursor;
    int rosterStart = 0;
    int rosterSelection = 0;
    std::uint64_t rosterSession = 0;
    bool followCrosshair = true;
    bool observing_previous = false, observed_appearance_valid = false;
    std::uint64_t observed_actor = 0;
    std::uint32_t observed_room_generation = 0;
    std::array<std::string, 3> observed_weapons{};
    std::string observed_arms;
    av::net::SlotSkins observedSkins{};
    std::string observedWire;
    std::shared_ptr<const nlohmann::json> player_crosshair;
    std::optional<MinimapSightCache> minimap_cache;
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
    // AIMVAL_LOADING_DUMP=<dir> saves actual presented loading frames with elapsed time.
    // It also captures a final ready frame; normal play does not hold for a cosmetic animation.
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
                                         bool /*measurable*/) {
        if (!loading_frames || IsIconic(window.handle())) return;
        const auto now = av::monotonic_ns();
        if (last_loading_present_ns && now - last_loading_present_ns < 15'000'000) return;
        std::unique_lock lock(av::upload_context_mutex, std::try_to_lock);
        if (!lock) return;
        last_loading_present_ns = now;
        const auto elapsed = static_cast<double>(now - started) / 1e6;
        menus->loading_step = step;
        // Only actual ready state can mark completion; wall time is decorative.
        menus->loading_fill = loading::ready_marker(false);
        if (connecting) {
            menus->draw_connecting(renderer, options.vsync);
        } else {
            menus->draw_loading(renderer, options.vsync);
        }
        if (loading_dump && (last_loading_dump_ms < 0 ||
                             elapsed - last_loading_dump_ms >= 250.0)) {
            last_loading_dump_ms = static_cast<int>(elapsed);
            save_loading_frame(last_loading_dump_ms, step);
        }
    };
    // The last real load stage has completed; never make a fast load wait for a
    // bar or camera animation. Native capture can request one final ready frame.
    const auto finish_loading = [&](std::uint64_t started, int step) {
        if (!loading_frames) return;
        menus->loading_step = step;
        menus->loading_fill = loading::ready_marker(true);
        if (loading_dump && !IsIconic(window.handle())) {
            const auto elapsed = static_cast<double>(av::monotonic_ns() - started) / 1e6;
            menus->draw_loading(renderer, options.vsync);
            // Present/readback staging may still reference the previous target.
            // Repeat only in capture mode; normal play never waits here.
            menus->draw_loading(renderer, options.vsync);
            last_loading_dump_ms = static_cast<int>(elapsed);
            save_loading_frame(last_loading_dump_ms, step);
        }
        if (loading_dump) {
            std::filesystem::create_directories(*loading_dump);
            std::ofstream(*loading_dump / "loading-done.txt")
                << (IsIconic(window.handle()) ? -1 : last_loading_dump_ms) << "\n";
        }
        if (!window.pump_messages()) quit_during_load = true;
        input.drain(false);
        menus->loading_fill = -1;
    };
    bool foreground = true;
    bool fullscreen_selected = false;
    bool exclusive_requested = false;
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
    const auto notify_chat = [&](const LobbyChat& history, LobbyChat::Added added,
                                 MatchChatScope scope, bool live = false) {
        if (!menus || !added.others) return;
        menus->remember_chat_authors(history, added);
        if (added.history) return;
        const auto& settings = menus->settings().chat;
        const auto& lines = history.lines();
        const auto name = menus->chat_player_name();
        const auto recent = std::span(lines).last(std::min(added.lines, lines.size()));
        int unread = 0;
        bool sound = false;
        for (const auto& line : recent) {
            const bool quiet = menus->chat_quiet(line.sender);
            if (!line.you && chat_visibility(settings, scope, line, false, live, quiet) == ChatVisibility::normal)
                ++unread;
            sound |= chat_notify(settings, scope, line, name, added.history, live, quiet);
        }
        menus->count_chat_unread(scope, unread);
        if (audio && sound) (void)audio->ui_sound("chat", static_cast<float>(settings.volume) / 100.f);
    };
    const auto pump_ingame_chat = [&](bool local_match_chat, bool chat_round_live,
                                      const decltype(match_chat_session)& chat_session,
                                      const av::InputSample& sample, bool allow_shortcuts) {
        const auto now = std::chrono::steady_clock::now();
        const auto show_error = [&](MatchChatScope scope, std::string_view error) {
            match_chat_error = error;
            match_chat_error_at = now;
            match_chat_error_scope = scope;
        };
        const auto queue_chat = [&](MatchChatMessage message) {
            auto& channel = message.scope == MatchChatScope::match ? match_chat_channel : global_chat_channel;
            if (channel.pending.size() >= 5) {
                show_error(message.scope, "Slow down");
                return;
            }
            if (message.scope == MatchChatScope::match && !local_match_chat) {
                show_error(message.scope, "Match chat is unavailable");
                return;
            }
            const auto& history = message.scope == MatchChatScope::private_chat
                ? menus->private_chat : channel.history;
            if (message.operation.empty() && history.max_length() > 0 &&
                std::ranges::count_if(message.text, [](char c) { return !utf8_continuation(c); }) >
                    history.max_length()) {
                show_error(message.scope, "Message is too long");
                return;
            }
            menus->confirm_chat_send(message);
            channel.pending.push_back(std::move(message));
        };
        auto message = menus->take_scoped_match_chat();
        if (menus->chat_deferred && (menus->chat_deferred_ready || now >= menus->chat_deferred_until)) {
            if (!message && menus->match_chat_editor().text == menus->chat_deferred->draft)
                message = std::exchange(menus->chat_deferred, std::nullopt);
            else menus->chat_deferred.reset();
        }
        if (message) {
            const auto kind = parse_chat_command(message->text).kind;
            std::string error;
            if (message->operation.empty()) menus->resolve_chat_command(*message, local_match_chat, error);
            if (error == "Player not found" && !menus->chat_deferred &&
                kind == ChatCommandKind::whisper &&
                menus->chat_deferred_until == std::chrono::steady_clock::time_point{}) {
                menus->chat_deferred = *message;
                menus->chat_deferred_ready = false;
                menus->chat_deferred_until = now + std::chrono::seconds(5);
                global_chat_channel.next_poll = {};
            } else if (!error.empty()) {
                show_error(message->scope, error);
            } else if (!message->text.empty() || !message->operation.empty()) {
                bool dispatched = false;
                if (!dispatched) {
                    if (kind == ChatCommandKind::unknown) show_error(message->scope, "Unknown command");
                    else queue_chat(std::move(*message));
                }
            }
        }
        if (!menus->chat_deferred) menus->chat_deferred_until = {};
        auto& local_history = match_chat_channel.history;
        auto& global_history = global_chat_channel.history;
        if (test_match_chat && global_history.supported() &&
            (test_match_chat[0] != '!' || local_match_chat) && !std::exchange(test_match_chat_sent, true))
            global_chat_channel.pending.push_back({MatchChatScope::global, test_match_chat});
        const auto update_chat = [&](ChatChannel& channel, LobbyChat& history, MatchChatScope scope) {
            const bool global = scope == MatchChatScope::global;
            const bool current = global || (local_match_chat && match_chat_request_session == chat_session);
            if (channel.request.valid() &&
                channel.request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                try {
                    auto response = channel.request.get();
                    if (!global && std::exchange(rank_poll_pending, false) && current && ranks_available)
                        player_ranks = read_player_ranks(response);
                    if (current) {
                        if (!global && (!channel.sending || channel.sending->operation != "reportChat")) {
                            room_name_styles = read_name_gradients(response, "roomNameStyles", "roomNameMotion");
                            const auto opponent = response.find("opponentNameStyle");
                            quick_opponent_style = opponent != response.end() ? read_name_gradient(*opponent) : NameGradient{};
                            if (const auto motion = response.find("opponentNameMotion"); motion != response.end())
                                read_name_motion(quick_opponent_style, *motion);
                        }
                        menus->absorb_chat_servers(response);
                        if (global && (!channel.sending || channel.sending->operation != "reportChat")) {
                            const auto private_added = menus->absorb_chat_presence(response);
                            notify_chat(menus->private_chat, private_added, MatchChatScope::private_chat,
                                        chat_round_live);
                        }
                        if (channel.sending && channel.sending->operation == "reportChat") {
                            if (response.value("reported", false)) {
                                show_error(scope, "Report sent");
                                menus->finish_chat_report(*channel.sending);
                            }
                        } else {
                            const auto fresh = history.absorb(response);
                            notify_chat(history, fresh, scope, chat_round_live);
                            if (channel.sending && match_chat_error_scope == scope) match_chat_error.clear();
                        }
                    }
                } catch (const std::exception& error) {
                    if (!global) {
                        room_name_styles.clear();
                        quick_opponent_style = {};
                        if (std::exchange(rank_poll_pending, false)) player_ranks.clear();
                    }
                    if (current) {
                        if (channel.sending) {
                            show_error(channel.sending->scope, error.what());
                            menus->restore_chat_send(*channel.sending);
                        }
                        channel.next_poll = now + std::chrono::seconds(5);
                        history.disconnected();
                        if (global) menus->private_chat.disconnected();
                    }
                }
                channel.sending.reset();
            }
            if (channel.request.valid() || (!global && !local_match_chat) ||
                (channel.pending.empty() && now < channel.next_poll)) return;

            if (!channel.pending.empty()) {
                channel.sending = std::move(channel.pending.front());
                channel.pending.pop_front();
            }
            nlohmann::json command{{"chatSince", history.cursor()}, {"code", history.code()},
                                   {"client", menus->chat_client()}};
            std::string nonce;
            if (local_match_chat) {
                for (unsigned char byte : chat_session.first) nonce += std::format("{:02x}", byte);
            }
            if (global) {
                command["op"] = channel.sending ? "globalChat" : "globalPoll";
                menus->add_chat_presence(command);
                if (!nonce.empty()) command["roomNonce"] = std::move(nonce);
            } else {
                match_chat_request_session = chat_session;
                command["nameStyles"] = true;
                command["nameMotion"] = true;
                command["op"] = channel.sending ? "matchChat" : "matchPoll";
                command["nonce"] = std::move(nonce);
                command["session"] = std::to_string(chat_session.second);
                rank_poll_pending = !channel.sending && ranks_available;
                if (rank_poll_pending) command["playerRanks"] = true;
            }
            if (channel.sending) {
                const auto& message = *channel.sending;
                command["name"] = menus->chat_player_name();
                if (message.name_rgb) command["nameRgb"] = message.name_rgb;
                if (message.reply_to) command["replyTo"] = message.reply_to;
                if (message.scope == MatchChatScope::private_chat && message.operation.empty()) {
                    command["op"] = "privateChat";
                    command["to"] = message.target;
                }
                if (message.operation == "duelPost") {
                    command["op"] = "duelPost";
                    command["code"] = menus->party_state.value("code", std::string{});
                    command["ticket"] = menus->party_state.value("ticket", std::string{});
                } else if (message.operation == "reportChat") {
                    command["op"] = "reportChat";
                    command["channel"] = message.scope == MatchChatScope::private_chat ? "private" :
                        global ? "global" : "match";
                    command["id"] = message.reply_to;
                    command["sender"] = message.target;
                    command.erase("replyTo");
                } else {
                    command["text"] = message.text;
                    if (online && !message.text.empty()) online->note_arena_activity();
                }
            }
            menus->request_chat_servers(command, global ? global_chat_channel.history : match_chat_channel.history);
            channel.request = std::async(std::launch::async, duel_lobby_request, root,
                                         std::move(command), options.online.lobby);
            channel.next_poll = now + std::chrono::seconds(global ? 2 : 1);
        };
        update_chat(global_chat_channel, global_history, MatchChatScope::global);
        update_chat(match_chat_channel, local_history, MatchChatScope::match);
        const auto chat_bind_pressed = [&](std::string_view name) {
            const auto keys = menus->settings().binds.find(std::string(name));
            return keys != menus->settings().binds.end() && keys->is_array() &&
                any_input_press(sample, [&](unsigned key) {
                    return key != VK_RETURN && std::ranges::any_of(*keys, [&](const auto& slot) { return slot == key; });
                });
        };
        if (allow_shortcuts && !online_in_summary) {
            const auto& presets = menus->settings().chat.presets;
            for (std::size_t i = 0; i < presets.size(); ++i) {
                const auto preset = chat_trim(presets[i]);
                if (!preset.empty() && !preset.starts_with('!') && !preset.starts_with('/') &&
                    chat_bind_pressed(std::format("quickChat{}", i + 1))) {
                    queue_chat({local_match_chat ? MatchChatScope::match : MatchChatScope::global,
                                std::string(preset), menus->settings().chat_name_rgb});
                }
            }
        }
        const bool chat_bind = chat_bind_pressed("allChat");
        if (allow_shortcuts && chat_bind) {
            menus->open_match_chat(MatchChatScope::global);
            return true;
        }
        return false;
    };
    const auto fill_ingame_chat = [&](IngameHudData& hud, bool chat_round_live,
                                      std::chrono::steady_clock::time_point now) {
        const auto& cfg = menus->settings().chat;
        hud.chat_open = menus->match_chat_open();
        if (std::exchange(chat_clear_generation, menus->chat_clear) != menus->chat_clear)
            chat_cleared_at = now;
        const auto append_chat = [&](const LobbyChat& chat, MatchChatScope scope) {
            for (const auto& line : chat.lines()) {
                if (line.at < chat_cleared_at && !line.warning) continue;
                const auto age = std::chrono::duration<float>(now - line.at).count();
                const auto received_age = std::chrono::duration<float>(now - line.received).count();
                if (!hud.chat_open && !menus->settings().keep_match_chat_visible && received_age >= cfg.seconds)
                    continue;
                auto visibility = chat_visibility(cfg, scope, line, hud.chat_open,
                                                  chat_round_live, menus->chat_quiet(line.sender));
                if (visibility == ChatVisibility::hidden) continue;
                const bool collapsible = visibility == ChatVisibility::filtered ||
                    visibility == ChatVisibility::duel;
                const bool expanded = collapsible && hud.chat_open && menus->chat_expanded &&
                    *menus->chat_expanded == std::pair(scope, line.id);
                if (expanded) visibility = ChatVisibility::normal;
                std::string text = line.text;
                if (visibility == ChatVisibility::filtered) text = "Filtered message";
                if (visibility == ChatVisibility::duel) text = "Duel post";
                const auto name = scope == MatchChatScope::global ? chat_display_name(line) :
                    std::string_view(line.name);
                ChatHudLine hud_line{std::string(name), std::move(text), line.name_rgb,
                    age, line.you, scope, {line.id, scope == MatchChatScope::global, line.at}};
                if (scope == MatchChatScope::private_chat && line.you && !line.to.empty())
                    hud_line.name = "To " + line.to;
                hud_line.sender = line.sender;
                if (scope != MatchChatScope::private_chat || !line.you) hud_line.name_gradient = chat.gradient(line.sender);
                if (scope == MatchChatScope::global) hud_line.source = line.source;
                hud_line.notice = line.notice;
                hud_line.warning = line.warning;
                hud_line.received_age = received_age;
                hud_line.collapsed = collapsible && !expanded;
                if (visibility == ChatVisibility::normal) {
                    hud_line.reply_name = line.reply_name;
                    hud_line.reply_text = line.reply_text;
                    if (line.duel_until > now) hud_line.duel_code = line.duel_code;
                    hud_line.server_code = line.server_code;
                    hud_line.server_label = line.server_label;
                }
                hud.chat.push_back(std::move(hud_line));
            }
        };
        append_chat(global_chat_channel.history, MatchChatScope::global);
        append_chat(options.duel_preview ? menus->duel_chat : match_chat_channel.history, MatchChatScope::match);
        append_chat(menus->private_chat, MatchChatScope::private_chat);
        if (!match_chat_error.empty()) {
            const auto age = std::chrono::duration<float>(now - match_chat_error_at).count();
            if (age < cfg.seconds) {
                ChatHudLine warning{"Chat", match_chat_error, 0, age, true, match_chat_error_scope,
                    {0, match_chat_error_scope == MatchChatScope::global, match_chat_error_at}};
                warning.warning = true;
                hud.chat.push_back(std::move(warning));
            }
        }
        std::ranges::stable_sort(hud.chat, std::ranges::greater{}, &ChatHudLine::age);
        fold_chat_lines(hud.chat, cfg.fold);
        const auto& editor = menus->match_chat_editor();
        hud.chat_input = editor.text;
        hud.chat_caret = editor.caret;
        hud.chat_settings_open = menus->match_chat_settings_open();
        hud.chat_name_rgb = menus->settings().chat_name_rgb;
        hud.keep_chat_visible = menus->settings().keep_match_chat_visible;
        hud.chat_scope = menus->match_chat_scope();
        const auto& sending = hud.chat_scope == MatchChatScope::match ? match_chat_channel.history :
            hud.chat_scope == MatchChatScope::global ? global_chat_channel.history : menus->private_chat;
        hud.chat_view.round_live = chat_round_live;
        menus->publish_chat_view(hud.chat_view, sending.max_length());
    };
    const auto handle_chat_join = [&] {
        if (menus && menus->chat_join) {
            auto [code, server] = std::move(*menus->chat_join);
            menus->chat_join.reset();
            if (!menus->party_busy && !menus->connecting && menus->party_command.is_null()) {
                menus->duel_lobby_action(server ? "play" : "join", code);
                if (!menus->party_command.is_null()) {
                    menus->close_match_chat();
                    stop_render_thread();
                    if (audio) {
                        audio->stop_ambience();
                        audio->mixer.stop();
                    }
                    online.reset();
                    drill.reset();
                    staged_online_map.reset();
                    menus->close_match_overlay();
                    menus->close_buy_menu();
                    menus->set_screen(Screen::online);
                    return true;
                }
            }
        }
        return false;
    };
    const auto online_match_controls = [&] {
        auto controls = MatchOverlayControls{online->host(), online->paused(),
            online->client().latest().duel.has_value(), false,
            online->map(), online->status()};
        const auto& client = online->client();
        const auto self = std::ranges::find(client.roster(), client.id(), &av::net::ArenaRow::session);
        controls.can_spectate = self != client.roster().end();
        controls.spectating = client.watching() || (controls.can_spectate && self->spectator);
        controls.map_picker = !controls.host && online->can_change_map() && !controls.spectating;
        if (client.latest().deathmatchActive) controls.duel = controls.host = false;
        if (const auto& duel = online->client().latest().duel) {
            controls.scene = duel->round;
            controls.scene_limit = duel->sceneLimit;
        }
        if (controls.host || controls.map_picker)
            controls.available_maps = local_available_maps(false, controls.map, av::net::duel_map_ids());
        if (online->mode() == "practice") {
            controls.duel = false;
            controls.map_picker = controls.host;
            controls.practice_code = online->code();
            controls.practice_agents = online->allowed_agents();
            controls.practice_agent = online->duel_body_look();
            if (controls.host)
                controls.available_maps = local_available_maps(false, controls.map, av::sim::upstream_map_ids());
        }
        return controls;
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
    const auto leave_waiting_range = [&](std::uint64_t frame_started = 0) {
        if (!waiting_range.active || (online && online->can_run_waiting_range())) return;
        if (online && !online->client().latest().arenaWaiting && !online->client().watching())
            waiting_range_paired_at = frame_started;
        waiting_range.active = false;
        // Keep the decoded ambience voices around for the next visit.
        waiting_range.audio->set_ambience_volume(0.f);
        waiting_range.audio->restart({}, true);
        if (audio && online) audio->set_ambience_volume(player_settings().ambience_volume);
    };
    const auto buy_sound = [&](const char* name) { if (audio) (void)audio->ui_sound(name); };
    const auto open_buy_menu = [&] { menus->open_buy_menu(); buy_sound("shop_open"); };
    std::string pending_drill_buy;
    const auto dismiss_buy_menu = [&](unsigned key, bool sound = true) {
        pending_drill_buy.clear();
        if (sound) buy_sound("shop_close");
        menus->close_buy_menu();
        if (drill) drill->resume();
        previous_frame_time = av::monotonic_ns();
        first_game_frame = true;
        if (key == VK_ESCAPE) awaiting_escape_release = true;
        else awaiting_buy_release = key;
    };
    for (std::uint64_t id = 1; !options.frames || id <= options.frames;) {
        if (!online && !connecting.valid()) {
            if (waiting_range.active && audio) audio->stop_ambience();
            if (waiting_range.session) waiting_range = {};
            waiting_range_paired_at = 0;
        }
        if (menus) {
            if (online_in_summary && menus->screen() != Screen::duel_summary) {
                online.reset();
                online_in_summary = false;
                menus->enable_match_chat_key(false);
                if (menus->match_chat_open()) menus->close_match_chat();
            }
            if (handle_chat_join()) continue;
            if (audio && !drill && !online) audio->map_doors({});
            if ((!drill && !online) || (menus->screen() != Screen::playing &&
                menus->screen() != Screen::pause && menus->screen() != Screen::collection))
            {
                selected_practice_skin.reset();
                collection_agent.reset();
                local_collection_arms.clear();
                buddy_weapon.clear();
            }
            if (collection_agent && collection_agent->second != local_collection_slot()) {
                if (online) online->select_match_agent(collection_agent->first);
                else local_collection_arms = std::move(collection_agent->first);
                collection_agent.reset();
            }
            advance_practice_skin(id - 1);
            if (const auto close = menus->poll_buy_close(); close && menus->buy_menu_open()) {
                dismiss_buy_menu(*close);
            }
            if (menus->poll_buy_hover() && menus->buy_menu_open()) buy_sound("shop_hover");
            if (!menus->buy_menu_open() || !drill || online) pending_drill_buy.clear();
            auto item = menus->poll_buy();
            if (!item.empty() && menus->buy_menu_open()) {
                if (!av::sim::buy_is_armor(item) && !buy_script.empty()) {
                    buy_timed_item = item;
                    buy_timed_ns = buy_timed_previous = av::monotonic_ns();
                    buy_timed_gap = 0;
                    buy_timed_frames = 0;
                }
                if (drill && !online && !av::sim::buy_is_armor(item)) {
                    pending_drill_buy = std::exchange(item, {});
                }
            }
            if (item.empty() && !pending_drill_buy.empty()) {
                const auto& gun = pending_drill_buy;
                if (gun == drill->active_weapon() || !av::sim::buy_is_gun(gun) ||
                    poll_weapon(gun, weapon_load(gun, gun, active_ui_prefs()), true)) {
                    item = std::exchange(pending_drill_buy, {});
                }
            }
            if (!item.empty() && menus->buy_menu_open()) {
                const bool armor = av::sim::buy_is_armor(item);
                if (online) {
                    if (!online->can_buy()) {
                        refuse_buy();
                        buy_sound("shop_error");
                        menus->close_buy_menu();
                    } else if (armor) {
                        if (!online->waiting_to_buy()) {
                            if (item != duel_buy_state().armor) {
                                buy_sound("shop_buy");
                                online->note_arena_activity();
                            }
                            online->buy_armor(item);
                            menus->set_buy_state(duel_buy_state());
                        }
                    } else if (online->client().latest().deathmatchActive &&
                               !av::net::deathmatch_can_equip(online->deathmatch_phase_state().phase, item)) {
                        buy_sound("shop_error");
                    } else {
                        const bool bought = item != duel_buy_state().gun;
                        if (bought && waiting_range.active) {
                            if (waiting_range.session->buy_weapon(item)) {
                                online->buy_weapon(item);
                                waiting_range.start_weapon = item;
                                sync_waiting_range_weapons(active_ui_prefs());
                            }
                        } else if (bought) {
                            if (audio) {
                                const auto request = weapon_load(item, item, active_ui_prefs());
                                const auto skin = select_drill_skin(root, {item.begin(), item.end()},
                                    {request.selected.begin(), request.selected.end()});
                                audio->preload(item, skin.id);
                            }
                            online->buy_weapon(item);
                        }
                        buy_sound(bought ? "shop_buy" : "shop_close");
                        menus->close_buy_menu();
                    }
                    first_game_frame = true;
                } else if (drill) {
                    // Saving a loadout can change the error text drawn by the buy menu.
                    stop_render_thread();
                    bool bought = true;
                    bool model_unavailable = false;
                    const bool purchase = item != (armor ? drill_buy_state().armor : drill->active_weapon());
                    if (armor) {
                        bought = drill->buy_armor(item);
                        if (bought) {
                            workshop_score_eligible = false;
                            menus->remember_drill_buy(drill->id(), item, drill->buy_original());
                        }
                    } else if (item != drill->active_weapon()) {
                        const auto loaded = weapon_presentations.find(item);
                        model_unavailable = loaded != weapon_presentations.end() && !loaded->second.model;
                        if (model_unavailable) weapon_presentations.erase(loaded);
                        bought = !model_unavailable && drill->buy_weapon(item);
                        if (bought) {
                            workshop_score_eligible = false;
                            menus->remember_drill_buy(drill->id(), item, drill->buy_original());
                            sync_drill_weapons();
                        }
                    }
                    auto state = drill_buy_state();
                    if (model_unavailable) state.notice = "Weapon model unavailable";
                    else if (!bought) state.notice = std::string(av::sim::buyRefusedNotice);
                    menus->set_buy_state(std::move(state));
                    if (!bought) buy_sound("shop_error");
                    else if (purchase) buy_sound("shop_buy");
                    if (bought && !armor) {
                        dismiss_buy_menu(0, !purchase);
                    }
                    if (options.threaded) start_render_thread(id - 1);
                }
            }
            if (pending_drill_buy.empty() && ready(weapon_demand))
                weapon_demand = {};
            if (id > 1 && !map_preload.valid() && !drill_preload.valid() &&
                !terrain_load.valid() && !connecting.valid()) {
                const bool can_warm = !menus->open() && !menus->match_collection() &&
                    (online ? online->can_buy() && !online->client().watching() && observedSkins == av::net::SlotSkins{}
                            : drill && drill->buy_allowed() && !drill->watching());
                advance_weapon_preload(can_warm && !practice_skin_job.valid());
            }
            const auto request = menus->poll_match_overlay();
            const auto overlay_action = request.action;
            if (overlay_action == MatchOverlayAction::change_map) workshop_score_eligible = false;
            if (overlay_action == MatchOverlayAction::collection && menus->match_overlay_open()) {
                // Collection edits player preferences, which are owned by the game thread.
                const bool threaded = bool(render_thread);
                stop_render_thread();
                collection_render_suspended = menus->open_match_collection() && threaded;
                if (!menus->match_collection() && threaded) start_render_thread(id - 1);
            } else if (overlay_action == MatchOverlayAction::collection_back && menus->match_collection()) {
                menus->return_from_collection();
                awaiting_escape_release = true;
                input.drain(false);
            } else if (overlay_action == MatchOverlayAction::settings) {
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
            } else if (online && (overlay_action == MatchOverlayAction::spectate ||
                                  overlay_action == MatchOverlayAction::play)) {
                online->arena_choice(overlay_action == MatchOverlayAction::play
                    ? av::net::ArenaChoice::play : av::net::ArenaChoice::spectate);
                menus->close_match_overlay();
                awaiting_escape_release = true;
                input.drain(false);
                continue;
            } else if (overlay_action == MatchOverlayAction::resume) {
                if (menus->cancel_host_map_picker()) {
                    awaiting_escape_release = true;
                    input.drain(false);
                    continue;
                }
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
            } else if (online && overlay_action == MatchOverlayAction::change_map) {
                const auto controls = online_match_controls();
                if (std::ranges::find(controls.available_maps, request.map) != controls.available_maps.end())
                    online->request_map(request.map);
            } else if (online && online->mode() == "practice" &&
                       overlay_action == MatchOverlayAction::practice_agent) {
                online->select_practice_agent(request.map);
            } else if (!online && overlay_action == MatchOverlayAction::change_map) {
                const auto allowed = local_match_controls().available_maps;
                if (!request.map.empty() &&
                    !(drill && (drill->playback_active() || drill->playback_finished())) &&
                    !active_creator_recording &&
                    std::ranges::find(allowed, request.map) != allowed.end()) {
                    selected_practice_skin.reset();
                    stop_render_thread();
                    menus->connecting_map = request.map;
                    menus->loading_step = 0;
                    menus->loading_fill = -1;
                    const auto load_started = av::monotonic_ns();
                    menus->draw_loading(renderer, options.vsync);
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
                                start_with_carry();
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
                            if (drill) {
                                warm_weapon_audio();
                                audio->preload_map_doors(drill->map_doors());
                            }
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
        if (active_quick_arena) {
            if (!online && !connecting.valid()) {
                active_quick_arena.reset();
            } else {
                active_quick_arena->poll();
                if (active_quick_arena->state() == QuickHostSession::State::failed)
                    active_quick_arena.reset();
            }
        }
        const bool focused = warp_benchmark || window.focused();
        const bool minimized = IsIconic(window.handle());
        const bool fullscreen = options.window.fullscreen && options.window.borderless &&
                                !options.window.no_activate && !options.window.hidden;
        const bool exclusive = fullscreen && window.focused();
        if (fullscreen != fullscreen_selected || exclusive != exclusive_requested || renderer.exclusive_lost()) {
            if (render_thread && !render_thread->drain()) break;
            fullscreen_selected = fullscreen;
            exclusive_requested = fullscreen && window.focused();
            std::scoped_lock lock(av::upload_context_mutex);
            renderer.set_fullscreen(fullscreen, exclusive_requested);
        }
        if (collection_render_suspended && !menus->match_collection()) {
            collection_render_suspended = false;
            if (!render_thread && menus->screen() == Screen::playing) start_render_thread(id - 1);
        }
        const bool menu_open = menus && menus->open();
        if (!online && !drill) minimap_cache.reset();
        const bool match_overlay = menus && menus->match_overlay_open();
        if (menu_open || match_overlay) workshop_score_eligible = false;
        const bool buy_menu = menus && menus->buy_menu_open();
        const bool ui_overlay = match_overlay || buy_menu;
        const bool match_chat = menus && menus->match_chat_open();
        if (menu_open && match_chat) menus->close_match_chat();
        bool input_blocked = ui_overlay;
        const bool rosterCursor = bool(scoreboardMenu.hits);
        if (rosterCursor && (menu_open || input_blocked || match_chat || !focused || !online)) {
            scoreboardMenu.reset();
            scoreboardCursor.reacquire = true;
        }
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
            // A rendered menu frame paces before its message-dispatched input,
            // not after it. Keep a foreground room connection/auto-restart pump
            // responsive; those paths do not acquire a normal render slot.
            if (minimized || (menus->connecting && background_cap) ||
                (!menus->connecting && !pending_auto_restart))
                latency.sleep();
            else
                latency.before_input();
            const bool summary_chat = online_in_summary && online && !options.duel_preview;
            if (summary_chat) menus->enable_match_chat_key(true, online->match_chat_available());
            menus->set_amd_anti_lag_available(latency.amd_available());
            if (!window.pump_messages()) {
                break;
            }
            input.drain(false);
            if (!minimized) {
                if (summary_chat) {
                    const auto session = std::pair(online->room_nonce(), online->client().id());
                    const bool allow_shortcuts = window.focused() && !menus->take_match_chat_capture();
                    (void)pump_ingame_chat(online->match_chat_available(), false, session, input.sample(), allow_shortcuts);
                }
                // Resizing can unbind the target while a room's map is preloading.
                std::unique_lock lock(av::upload_context_mutex, std::defer_lock);
                if (map_preload.valid() || drill_preload.valid()) lock.lock();
                if (!renderer.resize()) {
                    if (lock.owns_lock()) lock.unlock();
                    Sleep(25);
                    continue;
                }
            }
            if (!minimized && menus->connecting) {
                // The room result below still decides when the map may appear.
                pump_loading_screen(connect_started.value_or(av::monotonic_ns()), 0, true, false);
            }
            if (ready(practice_search)) {
                try {
                    auto found = practice_search.get();
                    if (!practice_worker.get_stop_token().stop_requested() && menus->selected().type == "practice") {
                        practice_found = std::move(found);
                        menus->practice_has_result = practice_found.has_value();
                        menus->practice_hint = practice_found ? "Incendiary lineup found" : "No Incendiary lineup reached this spot.";
                    }
                } catch (const std::exception&) {
                    if (!practice_worker.get_stop_token().stop_requested() && menus->selected().type == "practice")
                        menus->practice_hint = "Could not search this map.";
                }
            }
            MenuAction action = MenuAction::none;
            const bool auto_restart = std::exchange(pending_auto_restart, false);
            // While connecting, the loop shows the waiting screen and ignores menu input.
            if (auto_restart) {
                action = MenuAction::start;
            } else if (!menus->connecting) {
                if (online_in_summary) online->poll_history(menus->settings().profile_directory);
                if (online && (menus->match_settings() || menus->match_agent_picker_open())) {
                    const auto now = av::monotonic_ns();
                    online->step({}, menus->settings(), settings,
                        static_cast<double>(now - previous_frame_time) / 1e9, {}, false,
                        audio ? &*audio : nullptr);
                    leave_waiting_range(now);
                    previous_frame_time = now;
                    if (show_duel_summary()) continue;
                    if (menus->match_agent_picker_open() && !online->match_agent_picker_mask()) {
                        menus->set_screen(Screen::playing);
                        first_game_frame = true;
                    }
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
            }
            if (!auto_restart && !menus->connecting && !minimized) {
                if (!renderer.wait_for_frame(&window)) {
                    break;
                }
                std::unique_lock preload_lock(av::upload_context_mutex, std::defer_lock);
                if (map_preload.valid() || drill_preload.valid()) {
                    Sleep(1); // Let a waiting texture upload in between two menu frames.
                    preload_lock.lock();
                }
                if (drill && menus->screen() == Screen::pause && scene.target()) {
                    // Restore the frozen scene before each translucent menu frame.
                    scene.finish(renderer.context(), renderer.target(), 0);
                } else if (!drill) {
                    const float bg[] = {0.035f, 0.043f, 0.059f, 1.0f};
                    renderer.clear(bg);
                }
                renderer.set_width_scale(1); // The menus use the whole window.
                action = menus->draw(renderer, settings.fov_16_9, latency.available());
                if (options.menu_capture && options.output) {
                    const auto fixture = Menus::lobby_capture_view();
                    if (fixture.starts_with("supporter-")) {
                        const float background[] = {.045f, .055f, .075f, 1.f};
                        renderer.clear(background);
                        IngameHudData hud;
                        auto style = name_gradient_presets[0];
                        style.animated = true;
                        const bool benchmark = fixture == "supporter-scoreboard" &&
                            std::getenv("AIMVAL_TEST_NAME_GRADIENT_BENCH");
                        if (fixture == "supporter-scoreboard") {
                            hud.active = true;
                            hud.hide_round_timer = true;
                            hud.hide_ammo = true;
                            hud.scoreboard.mode = ScoreboardMode::duel;
                            ScoreboardTeam team;
                            team.rows.push_back(make_scoreboard_row(1, "Skylark", "vulcan", 0, 18., {}));
                            team.rows.push_back(make_scoreboard_row(2, "Marlow", "vulcan", 1, 24., {}));
                            team.rows[0].name_gradient = style;
                            team.rows[0].self = true;
                            if (benchmark) {
                                for (int i = 2; i < 10; ++i)
                                    team.rows.push_back(make_scoreboard_row(i + 1, "Supporter " + std::to_string(i + 1),
                                        "vulcan", i % 2, 18., {}));
                                for (auto& row : team.rows) row.name_gradient = style;
                            }
                            hud.scoreboard.teams.push_back(std::move(team));
                        } else {
                            hud.chat_open = true;
                            hud.chat_view.settings.name_colors = 1;
                            hud.chat_view.own_name = "Skylark";
                            hud.chat_view.supporter = fixture != "supporter-locked";
                            hud.chat_view.gradient_open = fixture == "supporter-picker";
                            hud.chat_view.gradient_draft = style;
                            hud.chat_view.group = ChatGroup::look;
                            hud.chat_settings_open = fixture != "supporter-chat";
                            hud.chat.push_back({"Skylark", "Ready when you are.", 0xff999c, 1.f, true,
                                                MatchChatScope::global, {1, true, {}}});
                            hud.chat.back().name_gradient = style;
                            hud.chat.push_back({"Marlow", "Joining now.", 0x90dff7, .5f, false,
                                                MatchChatScope::match, {2, false, {}}});
                        }
                        if (!ingame_hud) ingame_hud.emplace(renderer.device(), root);
                        const auto draw = [&](double seconds) {
                            ingame_hud->draw(renderer.context(), renderer.target(), renderer.width(), renderer.height(),
                                             hud, {}, false, seconds);
                        };
                        if (benchmark) {
                            hud.chat_open = true;
                            for (int i = 0; i < 14; ++i) {
                                hud.chat.push_back({"Supporter " + std::to_string(i + 1), "Ready when you are.",
                                    0, 0.5f, false, MatchChatScope::global, {i + 1, false, {}}});
                                hud.chat.back().name_gradient = style;
                            }
                            std::array<double, 12> differences{};
                            double still_total = 0., moving_total = 0.;
                            for (int batch = 0; batch < int(differences.size()); ++batch) {
                                const auto sample = [&](bool moving) {
                                    hud.chat_view.settings.animate_names = moving;
                                    for (int i = 0; i < 16; ++i) draw(i / 60.);
                                    const auto start = std::chrono::steady_clock::now();
                                    for (int i = 16; i < 116; ++i) draw(i / 60.);
                                    return std::chrono::duration<double, std::milli>(
                                        std::chrono::steady_clock::now() - start).count() / 100.;
                                };
                                double still, moving;
                                if (batch % 2 == 0) { still = sample(false); moving = sample(true); }
                                else { moving = sample(true); still = sample(false); }
                                differences[batch] = moving - still;
                                still_total += still;
                                moving_total += moving;
                            }
                            std::ranges::sort(differences);
                            std::ofstream(options.output->parent_path() / "frame-cost.txt") <<
                                std::format("10 scoreboard names and 14 chat names, CPU draw/submit ms per frame\n"
                                    "Still mean {:.5f} ms; animated mean {:.5f} ms; paired median delta {:+.5f} ms\n",
                                    still_total / differences.size(), moving_total / differences.size(),
                                    (differences[5] + differences[6]) * .5);
                            hud.chat_view.settings.animate_names = 1;
                        }
                        if (fixture == "supporter-picker" && std::getenv("AIMVAL_TEST_NAME_GRADIENT_CLIP")) {
                            for (int i = 0; i < 120; ++i) {
                                renderer.clear(background);
                                draw(i / 20.);
                                const auto frame = options.output->parent_path() / std::format("gradient-{:03}.png", i);
                                save_render_target_png(frame, renderer.device(), renderer.context(), renderer.target());
                            }
                        }
                        renderer.clear(background);
                        draw(.7);
                        save_render_target_png(*options.output, renderer.device(), renderer.context(), renderer.target());
                        break;
                    }
                }
                if (menus->take_local_start()) action = MenuAction::connect;
                update_audio_volume();
                if (summary_chat && ingame_hud && menus->screen() == Screen::duel_summary) {
                    IngameHudData summary_hud;
                    fill_ingame_chat(summary_hud, false, std::chrono::steady_clock::now());
                    const auto w = renderer.width(), h = renderer.height();
                    ingame_hud->draw(renderer.context(), renderer.target(), w, h, summary_hud, {}, false,
                                     double(av::monotonic_ns()) / 1e9);
                    if (summary_hud.chat_open) {
                        menus->set_chat_settings_viewport({float(w), float(h), 0.f, 0.f, float(w), float(h)},
                            ingame_hud->chat_layout(), summary_hud.chat_view.generation);
                    }
                }
                if (menus->take_home_chat_sound() && audio) {
                    (void)audio->ui_sound("chat", static_cast<float>(menus->settings().chat.volume) / 100.f);
                }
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
                        if (!match_collection_capture.empty()
                        ) {
                            auto& room = menus->room_request;
                            const auto scenes = root / "data/duels";
                            room.local = std::filesystem::exists(scenes / (room.map + ".json"));
                            // A standalone author preview may use the same draft as the duel editor.
                            if (!room.local) room.preview = av::read_json(scenes / (room.map + ".draft.json"));
                        }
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
                if (options.rml_ui && (options.menu_flow || options.play_test || (options.menu_capture && options.output)) &&
                    !menus->using_rml()) {
                    throw std::runtime_error("RmlUi menu harness fell back to ImGui");
                }
                static const char* menu_wait = std::getenv("AIMVAL_TEST_MENU_SECONDS");
                const bool test_waits = options.play_test && !drill && menu_wait &&
                    av::monotonic_ns() - session_start < std::strtod(menu_wait, nullptr) * 1e9;
                if (options.play_test && !drill && !test_waits && !watch_test) {
                    action = MenuAction::start;
                }
                const auto done = [](const auto& job) {
                    return !job.valid() || job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                };
                if (menus->screen() == Screen::drills && !online && !menus->connecting && !connecting.valid() &&
                    !free_camera && done(map_preload) && done(drill_preload)) {
                    if (drill_preload.valid()) drill_preload.get();
                    if (map_preload.valid()) {
                        if (auto loaded = map_preload.get()) {
                            map = std::move(loaded);
                            loaded_map = std::exchange(map_preload_name, {});
                            tried_map.clear();
                        }
                    }
                    const auto wanted = test_waits ? menus->selected().map : menus->likely_drill_map();
                    if (std::exchange(likely_map, wanted) != wanted) likely_map_at = av::monotonic_ns();
                    // Wait for the choice to settle, and never retry a map that failed.
                    if (action == MenuAction::none && !wanted.empty() && wanted != tried_map &&
                        (!map || loaded_map != wanted) &&
                        av::monotonic_ns() - likely_map_at > 400'000'000 &&
                        (test_waits || (options.capture && !options.play_test && !options.smoke &&
                                        !options.menu_flow && !options.menu_capture && !duel_smoke && !solo))) {
                        tried_map = map_preload_name = wanted;
                        map.reset(); // Never hold two maps in video memory.
                        loaded_map.clear();
                        map_preload = std::async(std::launch::async, [&, wanted]() -> std::unique_ptr<av::StaticMap> {
                            try {
                                const std::wstring map_id(wanted.begin(), wanted.end());
                                return std::make_unique<av::StaticMap>(renderer.device(),
                                    map_pack(root, map_id), map_sky(root, map_id));
                            } catch (const std::exception& error) {
                                av::log(av::LogLevel::warning, std::string("Map preload: ") + error.what());
                                return nullptr;
                            }
                        });
                        drill_preload = std::async(std::launch::async,
                                                   [&, wanted, ruleset = menus->movement_ruleset()] {
                            try {
                                auto collision = std::async(std::launch::async, [&] {
                                    preload_drill_map(root, wanted, ruleset);
                                });
                                if (!drill_draw) drill_draw.emplace(renderer.device(), root);
                                collision.get();
                            } catch (const std::exception& error) {
                                av::log(av::LogLevel::warning, std::string("Drill preload: ") + error.what());
                            }
                        });
                    }
                    if (action == MenuAction::none && id > 1 && !map_preload.valid() &&
                        !drill_preload.valid() && !terrain_load.valid()) {
                        advance_weapon_preload(wanted.empty() || wanted == tried_map ||
                                              (map && loaded_map == wanted));
                    }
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
                const bool capture_png = options.menu_capture && options.output;
                const char* capture_control = capture_png ? std::getenv("AIMVAL_TEST_MENU_CONTROL") : nullptr;
                const bool fixture_ready = !capture_control || menus->capture_open_control(capture_control);
                const bool collection_ready = !capture_png || options.menu_capture != Screen::collection ||
                    !std::getenv("AIMVAL_TEST_COLLECTION_SELECTION") ||
                    menus->capture_open_control("collection-preview-ready");
                const bool settle_capture = capture_png && std::getenv("AIMVAL_TEST_MENU_SETTLE");
                const char* playlist_scroll = std::getenv("AIMVAL_TEST_PLAYLIST_SCROLL");
                const unsigned capture_frames = options.menu_capture == Screen::drills &&
                    Menus::lobby_capture_view() == "playlist-edit" && playlist_scroll &&
                    std::string_view(playlist_scroll) == "1" ? unsigned(options.frames) :
                    settle_capture || (options.menu_capture == Screen::drills && !options.online.lobby.empty())
                        ? std::min(60u, unsigned(options.frames)) : 2u;
                if (capture_png && fixture_ready && collection_ready && menu_frames + 1 >= capture_frames &&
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
                if (display.monitor != options.window.monitor || display.borderless != options.window.borderless) {
                    // The next pass enters fullscreen again, on the new monitor.
                    renderer.set_fullscreen(false, false);
                    fullscreen_selected = false;
                    exclusive_requested = false;
                    window.set_display(options.window);
                }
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
            if (!minimized && (menus->connecting ? !background_cap :
                menu_needs_idle_wait(loop_cap, options.vsync, foreground))) {
                Sleep(12);
            }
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
                (!minimized && options.menu_capture && ++menu_frames >= options.frames)) {
                break;
            }
            if (online && action == MenuAction::swap_agent) {
                online->select_match_agent(menus->server_agent_choice());
                first_game_frame = true;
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
                            notify_chat(menus->duel_chat, fresh, MatchChatScope::match);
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
                                    const std::string seat_agent(normalize_duel_agent(
                                        player.value("agent", std::string{"vulcan"})));
                                    if (player.value("you", false)) {
                                        menus->duel_own_color = seat_color;
                                        menus->duel_own_agent = seat_agent;
                                    } else {
                                        menus->duel_opponent_color = seat_color;
                                        menus->duel_opponent_agent = seat_agent;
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
                            if (party_pick_agent && !response.contains("ticket") && !response.contains("players") &&
                                (menus->room_request.mode == "duels" || menus->room_request.mode == "duelpool")) {
                                menus->open_server_agent_picker();
                            } else {
                                if (response.contains("ticket")) menus->party_state = std::move(response);
                                action = MenuAction::connect;
                            }
                        }
                    } else {
                        for (const auto& player : response.at("players")) {
                            const int seat_color = std::clamp(player.value("color", 0), 0, 7);
                            const std::string seat_agent(normalize_duel_agent(
                                player.value("agent", std::string{"vulcan"})));
                            if (player.at("you") == true) {
                                menus->adopt_duel_name(player.at("name").get<std::string>());
                                menus->duel_own_color = seat_color;
                                menus->duel_own_agent = seat_agent;
                            } else {
                                menus->duel_opponent_color = seat_color;
                                menus->duel_opponent_agent = seat_agent;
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
                    if (party_operation == "poll") menus->duel_chat.disconnected();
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
                    party_pick_agent = command.erase("pickAgent") != 0;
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
                    if (menus->quick_host->arena())
                        active_quick_arena = std::move(menus->quick_host);
                    else
                        menus->quick_host.reset();
                    action = MenuAction::none; // The Duel wins over a drill start on the same pass.
                    menus->connecting = true;
                    menus->connecting_map = conn.map;
                    menus->loading_step = 0;
                    menus->loading_fill = -1;
                    menus->error({});
                    menus->draw_connecting(renderer, options.vsync);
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
                menus->draw_connecting(renderer, options.vsync);
                connect_started = av::monotonic_ns();
                const auto hinted_map = menus->connecting_map;
                if (!hinted_map.empty() && !map_preload.valid() && (loaded_map != hinted_map || !map)) {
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
                    if (!connection.token.expires) {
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
                        if (!connection.terrain) {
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
                        tried_map.clear();
                        if (drill_preload.valid()) {
                            load_off_window_thread([&] { drill_preload.get(); }, {}, [&] {
                                pump_loading_screen(connect_started.value_or(connect_ready_ns), 1, true, false);
                            });
                            if (quit_during_load) break;
                        }
                        stop_render_thread();
                        drill.reset();
                        if (audio) audio->stop_ambience();
                        audio.reset();
                        free_camera.reset();
                        viewmodel.reset();
                        loaded_slot_weapons = {};
                        slot_viewmodels = {};
                        slot_skins = {};
                        slot_load_status = {};
                        weapon_presentations.clear();
                        preloaded_weapon.clear();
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
                        const auto ruleset = menus->movement_ruleset();
                        const bool prepare_range = OnlineSession::has_waiting_range(connection.mode);
                        if (prepare_range && !ingame_hud) ingame_hud.emplace(renderer.device(), root);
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
                                [&](int slot) { return loadout.viewmodel_weapon(slot); }, preferences);
                            if (prepare_range) {
                                prepare_waiting_range(loaded_online_weapon == "melee" ? "vandal" : loaded_online_weapon,
                                                      loadout.weapon(1), ruleset, preferences);
                                warm_online_scene(*map, connection.map, pose.camera, pose.environment,
                                                  slot_viewmodels[loadout.active()], false);
                            }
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
                        drill_skin = slot_skins[loadout.active()];
                        viewmodel = slot_viewmodels[loadout.active()];
                        active_skin = drill_skin.id;
                        audio.emplace(root, playback, drill_skin.id);
                        update_audio_volume();
                        warm_weapon_audio();
                        (void)audio->start_ambience(connection.map);
                        if (waiting_range.audio) {
                            waiting_range.audio->set_ambience_volume(0.f);
                            (void)waiting_range.audio->start_ambience(waiting_range_map_id);
                        }
                        // A cold map can outlast the short join token.
                        connecting = std::async(std::launch::async, renew_room_token, root,
                                                std::move(connection), options.online.lobby);
                        continue;
                    }
                    online = std::make_unique<OnlineSession>(std::move(connection), root);
                    online->set_opponent_name(menus->room_request.opponent_name);
                    online->set_own_name(menus->duel_identity_name());
                    online->set_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
                    online->set_inspect_clips(inspect_clip_flags());
                    attempted_online_load.reset();
                    staged_online_map.reset();
                    if (!ingame_hud) {
                        ingame_hud.emplace(renderer.device(), root);
                    }
                    displayed.reset();
                    displayed_target.reset();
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
                menus->set_screen(menus->replay_return);
                continue;
            }
            if (action == MenuAction::finish || action == MenuAction::leave ||
                action == MenuAction::start || action == MenuAction::resume) {
                if (practice_search.valid()) {
                    practice_worker.request_stop();
                    menus->practice_hint.clear();
                }
                if (action != MenuAction::resume) {
                    practice_preview.reset();
                    practice_follow_at = 0;
                    practice_found.reset();
                    menus->practice_hint.clear();
                    menus->practice_has_result = false;
                }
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
                bool watching = action == MenuAction::start && menus->has_workshop_replay();
                if (action == MenuAction::start) {
                    selected_practice_skin.reset();
                    if (active_creator_recording) {
                        finish_creator(false);
                        continue;
                    }
                    active_creator_recording = menus->take_creator_launch();
                    menus->recording_selection(active_creator_recording ? &active_creator_recording->drill : nullptr);
                }

                // Clear even on an early continue, quit or exception.
                struct LoadingSelectionScope {
                    Menus& menu;
                    ~LoadingSelectionScope() { menu.loading_drill.reset(); }
                } loading_selection_scope{*menus};
                try {
                    const auto load_started = av::monotonic_ns();
                    bool same_map = false, warm_start = false;
                    std::string load_stages;
                    auto stage_started = load_started;
                    const auto end_stage = [&](std::string_view name) {
                        const auto now = av::monotonic_ns();
                        load_stages += std::format(", {} {:.0f} ms", name, (now - stage_started) / 1e6);
                        stage_started = now;
                    };
                    if (action == MenuAction::start) {
                        menus->connecting_map.clear();
                        tried_map.clear();
                        const auto chosen = menus->selected();
                        expected_drill_map = chosen.map;
                        same_map = chosen.map.empty() || (map && loaded_map == chosen.map);
                        // Everything slow is still loaded, so keep the last frame on screen instead.
                        warm_start = same_map && !drill_preload.valid() && drill_draw;
                        if (!warm_start) {
                            const auto& launch = menus->drill_launch_config();
                            ++menus->loading_drill_serial;
                            menus->loading_drill = LoadingDrillSelection{chosen, launch.start_weapon,
                                launch.tweaks, launch.aim_rush, !watching && !active_creator_recording};
                            menus->loading_step = 0;
                            menus->loading_fill = -1;
                            menus->draw_loading(renderer, options.vsync);
                        }
                        if (audio) audio->stop_ambience();
                        if (!same_map || chosen.map.empty()) {
                            map.reset();
                            loaded_map.clear();
                            map_environment = {};
                        }
                        free_camera.reset();
                        viewmodel.reset();
                        loaded_slot_weapons = {};
                        slot_viewmodels = {};
                        slot_skins = {};
                        slot_load_status = {};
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
                            .rank_id = launch.rank_id.empty() ? std::nullopt : std::optional(launch.rank_id),
                            .tweaks = launch.tweaks,
                            .aim_rush = launch.aim_rush,
                            .seed = auto_restart ? std::optional<std::uint32_t>(std::random_device{}()) : std::nullopt,
                            .workshop = menus->take_workshop_origin(),
                        };
                        // A shared Workshop run only replays on the drill's own seed.
                        if (session_launch.workshop && !session_launch.workshop->builtin) session_launch.seed.reset();
                        if (restart_test && auto_restart &&
                            (!session_launch.seed || chosen.id != restart_test_drill_id || !record_saved)) {
                            throw std::runtime_error("Auto restart test validation failed");
                        }
                        auto replay = session_launch.workshop ? session_launch.workshop->replay : nullptr;
                        replay_controls = {};
                        watching = static_cast<bool>(replay) || replay_test;
                        if (replay) {
                            if (watch_test) {
                                watch_report["rules"] = replay->rules();
                                watch_report["recorded"] = replay->recorded_result();
                                watch_report["map"] = chosen.map;
                            }
                            replay_controls.bar.name = session_launch.workshop->replay_name;
                            replay_controls.bar.board_score = session_launch.workshop->replay_score;
                            if (!session_launch.workshop->ranked || !replay->agent() || replay->agent()->empty() ||
                                !replay->movement_ruleset() || replay->movement_ruleset()->empty())
                                throw std::runtime_error("Invalid Workshop replay metadata");
                            session_launch.workshop->account_id.clear();
                            session_launch.apply_replay(*replay);
                            if (replay->rules() != 0)
                                replay_controls.bar.recorded_score = replay->recorded_result().at("score").get<double>();
                        }
                        if (active_creator_recording)
                            session_launch.creator_scene = std::make_shared<av::sim::DrillFile>(std::move(active_creator_recording->file));

                        std::atomic<int> load_step{0};
                        const std::function<void()> pump = [&] {
                            if (!warm_start) pump_loading_screen(load_started, load_step, false, true);
                        };
                        load_off_window_thread([&] {
                            if (drill_preload.valid()) drill_preload.get();
                            const auto preferences = active_ui_prefs();
                            std::erase_if(weapon_presentations, [&](const auto& item) {
                                const auto& loaded = item.second;
                                return loaded.request.skin_key.empty() || !loaded.model || loaded.status.fell_back ||
                                    loaded.request.selected != equipped_skin(preferences, loaded.request.skin_key);
                            });
                            // The map, its collision, the guns and the agents do not depend on each other.
                            auto map_job = std::async(std::launch::async, [&] {
                                // Finish a preload even if it is for another map: play must not overlap it.
                                if (map_preload.valid()) {
                                    auto preloaded = map_preload.get();
                                    if (std::exchange(map_preload_name, {}) == chosen.map) map = std::move(preloaded);
                                }
                                if (chosen.map.empty()) return;
                                const std::wstring map_id(chosen.map.begin(), chosen.map.end());
                                map_environment = map_poses(root / "data", map_id,
                                                            settings.fov_16_9).front().environment;
                                if (same_map) return;
                                if (!map) map = std::make_unique<av::StaticMap>(renderer.device(),
                                    map_pack(root, map_id), map_sky(root, map_id));
                                loaded_map = chosen.map;
                                load_step = 1;
                            });
                            auto draw_job = std::async(std::launch::async, [&] {
                                if (!drill_draw) drill_draw.emplace(renderer.device(), root);
                            });
                            drill.emplace(root, chosen, rank, replay ? *replay->agent() : menus->ui_prefs().agent,
                                          replay ? *replay->movement_ruleset() : menus->movement_ruleset(), std::move(session_launch));
                            if (chosen.practice_pose) {
                                const auto& view = chosen.practice_pose->view;
                                constexpr double degrees = 180.0 / std::numbers::pi;
                                drill->set_view_angles(view.yaw * degrees, view.pitch * degrees);
                            }
                            // DrillRound maps the rules 2 default agent ("none") to Jett.
                            const auto agent = drill->round().ability_state().agent;
                            if (replay && ((av::sim::agent_name(agent) != *replay->agent() &&
                                            !(replay->rules() != 0 && *replay->agent() == "none" && agent == av::sim::AgentId::jett)) ||
                                           !drill->begin_playback(std::move(*replay)))) {
                                drill.reset();
                                throw std::runtime_error("Invalid Workshop replay");
                            }
                            if (watch_test && !replay) throw std::runtime_error("Watch lost its recording");
                            if (replay_test && !watch_test) {
                                av::client::DrillRecording run(static_cast<std::uint32_t>(drill->drill_file().doc.meta.seed));
                                for (unsigned i = 0; i < 4 * av::sim::tick_rate; ++i)
                                    run.append(i, av::sim::DrillInput{.fire = i % 64 == 32});
                                if (!drill->begin_playback(std::move(run))) throw std::runtime_error("Test replay failed");
                                replay_controls.bar.name = "Ryan";
                                replay_controls.bar.board_score = 100;
                            }
                            if (watching) replay_controls.bar.size = drill->playback_size();
                            if (restart_test && auto_restart) {
                                retry_started = true;
                                record_saved = false;
                            }
                            if (options.walk_log) {
                                drill->set_walk_log(*options.walk_log);
                            }
                            end_stage("session");
                            if (!options.viewmodel.empty()) {
                                const std::string id(options.viewmodel.begin(), options.viewmodel.end());
                                weapon_presentations.insert_or_assign(drill->active_weapon(),
                                    make_weapon(WeaponLoad{{}, id, id}, true));
                            }
                            if (active_creator_recording) sync_drill_slots(preferences);
                            else if (!watching) start_with_carry();
                            const int slot = drill->active_slot();
                            const auto& held = load_weapon(drill->active_weapon(), drill->skin_key(slot),
                                drill->viewmodel_weapon(slot), preferences, true);
                            viewmodel = held.model;
                            drill_skin = held.skin;
                            active_skin = drill_skin.id;
                            if (!crosshair) crosshair.emplace(renderer.device(), root, true);
                            end_stage("weapons");
                            map_job.get();
                            end_stage("map");
                            draw_job.get();
                            drill_draw->reset(chosen.map);
                            end_stage("agents");
                        }, {}, pump);
                        if (quit_during_load) break;
                        if (chosen.type == "practice") {
                            const auto tables = root / "data/practice";
                            std::error_code error;
                            menus->practice_can_find =
                                std::filesystem::is_regular_file(tables / (chosen.map + ".stand.bin"), error) &&
                                std::filesystem::is_regular_file(tables / (chosen.map + ".reach.bin"), error);
                            if (chosen.practice_pose && chosen.practice_pose->incendiary) {
                                auto world = *drill->camera_world();
                                world.set_dynamic_triangles({});
                                const auto& player = drill->round().player();
                                const auto eye = drill->movement().interpolate(player, player, 1.0).eye;
                                auto path = av::sim::incendiary_path(eye, chosen.practice_pose->view, world);
                                if (path.landing) practice_preview = std::make_shared<const av::sim::ThrowPath>(std::move(path));
                            }
                        }
                        flash_rules = std::make_shared<const av::sim::FlashRules>(
                            drill->flash_rules());
                        if (audio) audio->restart(drill_skin.id);
                        else audio.emplace(root, playback, drill_skin.id);
                        update_audio_volume();
                        audio->preload_map_doors(drill->map_doors());
                        if (!chosen.map.empty()) (void)audio->start_ambience(chosen.map);
                        warm_weapon_audio();
                        if (!kill_banner) {
                            kill_banner.emplace(renderer.device(), root);
                        }
                        if (!ingame_hud) {
                            ingame_hud.emplace(renderer.device(), root);
                        }
                        end_stage("audio and HUD");
                    } else {
                        drill->resume();
                    }
                    if (action == MenuAction::start) {
                        if (!warm_start) finish_loading(load_started, 2);
                        if (quit_during_load) break;
                        end_stage("ready");
                        av::log(av::LogLevel::info, std::format("Drill load {} on {}: {:.0f} ms{}",
                            drill->id(), loaded_map, (av::monotonic_ns() - load_started) / 1e6, load_stages));
                    }
                    if (options.threaded) {
                        start_render_thread(id - 1);
                    }
                    menus->error({});
                    menus->set_screen(Screen::playing);
                    awaiting_escape_release = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
                    awaiting_agent_release = agent_picker_down(menus->settings().binds, [](unsigned key) {
                        return av::physical_key_down(key);
                    });
                    first_game_frame = true;
                    previous_frame_time = av::monotonic_ns();
                    round_started = previous_frame_time;
                    if (action == MenuAction::start) {
                        workshop_score_eligible = !watching && drill->workshop_origin().has_value() &&
                            !options.play_test && !options.smoke && !options.menu_flow &&
                            !options.auto_walk && !options.switch_test && !options.perf_idle &&
                            buy_script.empty();
                        // A replay starts with the drill's own weapons, so a carried loadout only counts for the score.
                        if (!watching) drill->begin_ranked_recording(workshop_score_eligible && !carried_loadout);
                        if (menus->settings().preaim_analysis && menus->selected().type != "practice" && !watching && !online &&
                            !active_creator_recording && !options.play_test && !options.smoke &&
                            !options.menu_flow && !options.auto_walk && !options.switch_test &&
                            !options.perf_idle && !options.perf_sweep && buy_script.empty())
                            drill->enable_preaim_analysis();
                    }
                } catch (const std::exception& error) {
                    if (watching) {
                        drill.reset();
                        if (audio) audio->stop_ambience();
                    }
                    if (action == MenuAction::start && (!watching || menus->has_workshop_replay()))
                        (void)menus->take_workshop_origin();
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
                    if (action == MenuAction::start) menus->set_screen(watching ? menus->replay_return : Screen::drills);
                    menus->error(error.what());
                }
            }
            if (drill && !drill->watching() && !drill->result().complete && !drill->result().playerDied &&
                action != MenuAction::finish && action != MenuAction::leave) {
                drill->advance_angle_aids(menus->settings(), false);
            }
            continue;
        }
        const bool viewing = drill && drill->watching();
        bool sought = false;
        if (viewing) {
            std::optional<std::size_t> seek;
            if (watch_test) {
                auto& bar = replay_controls.bar;
                ++watch_frame;
                bar.paused = bar.ended || watch_frame == 2;
                bar.speed = watch_frame < 4 ? 0 : 4;
                if (watch_frame == 5) seek = 1;
                if (watch_frame == 6) seek = 80;
            } else if (!replay_test) {
                POINT cursor{};
                RECT rect{};
                const bool active = window.focused() && GetCursorPos(&cursor) &&
                    ScreenToClient(window.handle(), &cursor) && GetClientRect(window.handle(), &rect) &&
                    rect.right > 0 && rect.bottom > 0;
                const auto extent = renderer.extent();
                seek = replay_controls.poll(active, float(extent.width), float(extent.height),
                    float(cursor.x) * extent.width / std::max<LONG>(1, rect.right),
                    float(cursor.y) * extent.height / std::max<LONG>(1, rect.bottom), player.binds);
                if (replay_controls.leave) {
                    stop_render_thread();
                    input.drain(false);
                    if (audio) audio->stop_ambience();
                    drill.reset();
                    menus->set_screen(menus->replay_return);
                    continue;
                }
            }
            if (seek && *seek != drill->round().tick()) {
                const bool restart_renderer = render_thread && *seek < drill->round().tick();
                if (restart_renderer) stop_render_thread();
                DrillSession::seek_playback(drill, *seek, audio ? &*audio : nullptr);
                if (restart_renderer) start_render_thread(id - 1);
                previous_frame_time = av::monotonic_ns();
                sought = true;
            }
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
            if (!renderer.wait_for_frame(&window)) {
                break;
            }
        }
        if (render_thread && !pace_online) {
            // Release the previous snapshot while the cap holds this frame's input sample.
            render_thread->begin(id);
        }
        frame.trace.record(FrameStep::sleep);
        {
            AV_TRACY_ZONE("Latency::sleep");
            latency.sleep();
        }
        marker(frame, FrameStep::simulation_start, LatencyMarker::simulation_start);
#ifdef AIMVAL_FRAME_WARP
        if (warp_benchmark) frame.benchmark_sim_start_ns = av::monotonic_ns();
#endif
        const bool ingame_chat = menus && !options.duel_preview && (online || (drill && !viewing)) &&
            (!options.smoke || test_match_chat);
        const auto* chat_duel = online && online->client().latest().duel
            ? &*online->client().latest().duel : nullptr;
        const bool chat_round_live = chat_duel && chat_duel->phase == av::net::DuelPhase::fight;
        const bool local_match_chat = online && online->match_chat_available();
        const auto chat_session = online ? std::pair(online->room_nonce(), online->client().id())
                                         : decltype(match_chat_session){};
        const auto previous_chat_session = std::exchange(match_chat_session, chat_session);
        ranks_available = local_match_chat && chat_session.second != 0;
        if (!ranks_available || previous_chat_session != chat_session) {
            player_ranks.clear();
            rank_poll_pending = false;
        }
        if (!local_match_chat || previous_chat_session != chat_session) {
            room_name_styles.clear();
            quick_opponent_style = {};
        }
        if (chat_session_ended(previous_chat_session, chat_session, bool(online))) {
            match_chat_channel.history.reset();
            match_chat_channel.pending.clear();
            match_chat_channel.next_poll = {};
            if (menus) menus->clear_match_quiet();
            if (match_chat_error_scope == MatchChatScope::match) match_chat_error.clear();
            if (menus && menus->match_chat_open() && menus->match_chat_scope() == MatchChatScope::match)
                menus->close_match_chat();
        }
        bool chat_key_enabled = ingame_chat && !match_overlay && (!input_blocked || buy_menu);
        if (menus) menus->enable_match_chat_key(chat_key_enabled, local_match_chat);
        // Both vendor waits were issued by Latency::sleep before simulation.
        // Keep the Reflex input marker directly before the raw mouse read.
        if (menus) menus->set_amd_anti_lag_available(latency.amd_available());
        frame.trace.record(FrameStep::pump_messages);
        {
            AV_TRACY_ZONE("Window::pump_messages");
            if (!window.pump_messages()) {
                break;
            }
        }
        // The window pump leaves WM_INPUT queued, so the drain below is the first read of this
        // frame's mouse reports. Reflex INPUT_SAMPLE belongs just ahead of that read.
        if (menus) menus->enable_match_chat_key(false);
        const bool pointer_released = (!match_chat_was_open && !scoreboardCursor.reacquire) ||
            (!av::physical_key_down(VK_LBUTTON) && !av::physical_key_down(VK_RBUTTON) &&
             !av::physical_key_down(VK_MBUTTON) && !input.key_down(VK_XBUTTON1) &&
             !input.key_down(VK_XBUTTON2));
        const bool chat_capturing = (menus && menus->take_match_chat_capture()) ||
            (match_chat_was_open && !pointer_released);
        if (chat_capturing && av::physical_key_down(VK_ESCAPE)) awaiting_escape_release = true;
        const bool release_ready = !scoreboardCursor.reacquire || pointer_released;
        bool community_cursor=false;
        const bool allow_capture = scoreboardCursor.capture(
            !input_blocked && !community_cursor && !chat_capturing, rosterCursor, release_ready);
        marker(frame, FrameStep::input_sample, LatencyMarker::input_sample);
        frame.trace.record(FrameStep::drain);
        const av::InputSample chat_input;
        const auto drain_input = [&]() -> const av::InputSample& {
            if (chat_capturing) {
                input.drain(false);
                return chat_input;
            }
            if (viewing || !allow_capture) return input.drain(false);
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
        auto scripted = options.play_test && !viewing && !options.switch_test &&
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
                    !input_blocked,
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
        const av::InputSample no_input;
        const auto& sample = viewing ? no_input : buy_script_open ? buy_script_sample
            : options.perf_sweep ? sweep_sample
            : options.switch_test ? switch_sample
            : options.play_test ? scripted : raw;
#ifdef AIMVAL_FRAME_WARP
        if (warp_benchmark) frame.benchmark_sample_ns = av::monotonic_ns();
#endif
        const bool suppress_escape = awaiting_escape_release;
        const bool scoreboardHeld = !viewing && window.focused() && scoreboard_bind_down(
            player.binds, sample.wheel, [&](unsigned key) {
                return input.key_down(key);
            }, sample.hwheel, sample.wheel_runs);
        if (!scoreboardHeld) dismissedRoster = false;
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
        const bool showRoster = !chat_capturing && scoreboard_visible(scoreboardMode, window.focused(), scoreboardHeld,
            testRoster || testScoreboard, uiOverlayOpen, dismissedRoster);
        const int cursor_wheel = scoreboardMenu.take_wheel();
        const bool cursorExit = rosterCursor && !suppress_escape &&
            (scoreboardMenu.take_escape() ||
             std::ranges::any_of(exit_keys, [](unsigned key) { return av::physical_key_down(key); }));
        const bool middlePressed = rosterCursor ? scoreboardMenu.take_middle() :
            std::ranges::any_of(sample.edges, [](const auto& edge) {
                return edge.down && edge.key == VK_MBUTTON;
            });
        if (online && menus && !match_chat && !ui_overlay && (!rosterCursor || scoreboardMenu.hits) &&
                ScoreboardCursor::active(showRoster, window.focused() && !scoreboardMenu.focus_interrupted(),
                    cursorExit, rosterCursor, middlePressed)) {
            frame.player_menu = scoreboardMenu.update(*online, scoreboardMode,
                menus->duel_chat, root, options.online.lobby);
        } else scoreboardMenu.reset();
        const bool suppress_cursor = scoreboardCursor.suppress(rosterCursor, bool(scoreboardMenu.hits),
            allow_capture && options.capture && window.focused(), options.capture);
        if (suppress_cursor) first_game_frame = true;
        if (cursorExit) {
            dismissedRoster = awaiting_escape_release = first_game_frame = true;
            continue;
        }
        if (online && capture_watch && arena_roster_shot && online->client().latest().arenaWaiting &&
            !online->client().watching() && online->seconds() - watchAttempt > .5) {
            for (const auto& row : online->client().roster()) {
                if (!row.opponent) continue;
                online->arena_choice(av::net::ArenaChoice::watch, row.session);
                watchAttempt = online->seconds();
                break;
            }
        }
        if (online && online->client().watching() && window.focused() && allow_capture && options.capture &&
            !match_chat && !chat_capturing && !uiOverlayOpen && !ui_overlay && !input_blocked && !showRoster && !scoreboardHeld &&
            !rosterCursor && !community_cursor && online->client().in_arena()) {
            auto& client = online->client();
            const auto clicked = [&](unsigned button) {
                return std::ranges::any_of(sample.edges, [button](const av::KeyEdge& edge) {
                    return edge.down && edge.key == button;
                });
            };
            const int direction = spectator_switch_direction(
                clicked(VK_LBUTTON), clicked(VK_RBUTTON), sample.wheel);
            if (const auto next = spectator_switch_target(client.roster(), client.id(),
                                                          client.watching(), direction))
                online->arena_choice(av::net::ArenaChoice::watch, next);
        }
        constexpr int visibleRows = 16;
        bool roster_jump = false;
        if (!showRoster) rosterSession = 0;
        if (showRoster && scoreboardMode == ScoreboardMode::arena && showArenaRoster) {
            const auto& roster = online->client().roster();
            const auto self = online->client().id();
            rosterSelection = scoreboard_selection_index(roster, rosterSession ? rosterSession : self, rosterSelection);
            const auto wheel = roster_scroll(sample, cursor_wheel, player.scroll_jump,
                window.focused(), rosterCursor || bool(scoreboardMenu.hits), [&](unsigned key) {
                    const auto jump = player.binds.find("jump");
                    return jump != player.binds.end() &&
                        std::ranges::any_of(*jump, [&](const auto& slot) { return slot == key; });
                });
            rosterSelection -= wheel.selection;
            roster_jump = wheel.jump;
            for (const auto& edge : sample.edges) {
                if (!edge.down) continue;
                if (edge.key == VK_UP) --rosterSelection;
                if (edge.key == VK_DOWN) ++rosterSelection;
                if (edge.key == VK_PRIOR) rosterSelection -= visibleRows;
                if (edge.key == VK_NEXT) rosterSelection += visibleRows;
                if (edge.key == VK_HOME) rosterSelection = 0;
                if (edge.key == VK_END) rosterSelection = int(roster.size()) - 1;
                if (edge.key == 'H') followCrosshair = !followCrosshair;
                if (edge.key >= '1' && edge.key <= '9' && (online->allowed_agents() & (1u << (edge.key - '0')))) {
                    const auto picked = static_cast<av::sim::AgentId>(edge.key - '0');
                    if (!av::sim::agent_name(picked).empty()) online->select_agent(picked);
                }
                if (online->client().latest().arenaWaiting) {
                    if (edge.key == 'P') online->arena_choice(av::net::ArenaChoice::practice);
                    if (edge.key == 'F') online->arena_choice(av::net::ArenaChoice::roam);
                }
                if (edge.key == 'V') online->arena_choice(av::net::ArenaChoice::rtv);
                if (edge.key == VK_RETURN && rosterSelection >= 0 && rosterSelection < int(roster.size())
                    && roster[rosterSelection].opponent && roster[rosterSelection].opponent != self
                    && roster[rosterSelection].session != self)
                    online->arena_choice(av::net::ArenaChoice::watch, roster[rosterSelection].session);
            }
            rosterSelection = std::clamp(rosterSelection, 0, int(roster.size()) - 1);
            rosterSession = roster[rosterSelection].session;
        }
        if (showRoster) {
            input.discard_wheel();
#ifdef AIMVAL_FRAME_WARP
            raw.clear_wheel();
#endif
        }
        if (menus) {
            menus->chat_current_server = online ? std::string(online->code()) : std::string{};
            menus->chat_online = online && online->mode() != "practice" &&
                (chat_round_live || online->match_chat_available());
        }
        if (ingame_chat && pump_ingame_chat(local_match_chat, chat_round_live, chat_session, sample,
            window.focused() && !chat_capturing && !input_blocked && !showRoster && !match_overlay && !buy_menu)) {
            input.drain(false);
            continue;
        }
        if (menus && online && options.duel_preview) {
            const auto preview_error = [&](MatchChatScope scope, std::string_view error) {
                match_chat_error = error;
                match_chat_error_at = std::chrono::steady_clock::now();
                match_chat_error_scope = scope;
            };
            if (match_chat_request.valid() &&
                match_chat_request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                try {
                    auto response = match_chat_request.get();
                    const auto fresh = menus->duel_chat.absorb(response);
                    notify_chat(menus->duel_chat, fresh, MatchChatScope::match, chat_round_live);
                    const auto& lines = menus->duel_chat.lines();
                    for (auto i = lines.size() - std::min(fresh.lines, lines.size()); i < lines.size(); ++i)
                        av::log(av::LogLevel::info, std::format("Match chat: {}: {}", lines[i].name, lines[i].text));
                } catch (const std::exception& error) {
                    menus->duel_chat.disconnected();
                    av::log(av::LogLevel::warning, std::format("Match chat: {}", error.what()));
                }
            }
            const bool chat_ready = !menus->party_state.is_null() && menus->duel_chat.supported();
            if (!match_chat_request.valid() && chat_ready) {
                std::string text;
                if (auto draft = menus->take_scoped_match_chat()) {
                    const auto kind = parse_chat_command(draft->text).kind;
                    std::string error;
                    menus->resolve_chat_command(*draft, true, error);
                    if (error.empty() && draft->scope != MatchChatScope::match &&
                        (!draft->text.empty() || !draft->operation.empty()))
                        error = "This preview only supports Match chat";
                    if (error.empty() && draft->scope == MatchChatScope::match) {
                        if (kind == ChatCommandKind::unknown && !draft->text.empty()) error = "Unknown command";
                        else if (!draft->text.empty()) {
                            text = draft->text;
                            menus->confirm_chat_send(*draft);
                        }
                    }
                    if (!error.empty()) preview_error(draft->scope, error);
                }
                if (text.empty() && test_match_chat && !std::exchange(test_match_chat_sent, true))
                    text = test_match_chat;
                const auto now = std::chrono::steady_clock::now();
                if (!text.empty() || now >= next_match_chat_poll) {
                    nlohmann::json command{{"op", text.empty() ? "poll" : "chat"},
                                           {"code", menus->party_state.at("code")},
                                           {"ticket", menus->party_state.at("ticket")},
                                           {"chatSince", menus->duel_chat.cursor()}};
                    if (!text.empty()) {
                        command["text"] = std::move(text);
                        if (menus->settings().chat_name_rgb) command["nameRgb"] = menus->settings().chat_name_rgb;
                    }
                    match_chat_request = std::async(std::launch::async, duel_lobby_request, root,
                                                    std::move(command), options.online.lobby);
                    next_match_chat_poll = now + std::chrono::seconds(1);
                }
            }
            menus->enable_match_chat_key(false, chat_ready);
            bool can_chat = chat_ready;
            const auto& chat_keys = menus->settings().binds.find("allChat");
            const bool chat_bind = chat_keys != menus->settings().binds.end() && chat_keys->is_array() &&
                any_input_press(sample, [&](unsigned key) {
                    return std::ranges::any_of(*chat_keys, [&](const auto& slot) { return slot == key; });
                });
            if (can_chat && window.focused() && !chat_capturing && !input_blocked && !showRoster && chat_bind) {
                menus->open_match_chat();
                input.drain(false);
                continue;
            }
        }
        if (std::exchange(match_chat_was_open, chat_capturing) && !chat_capturing) first_game_frame = true;
        const bool pressed_buy_bind = menus && !chat_capturing && !showRoster && !(online && online->client().watching()) &&
            any_input_press(sample, [&](unsigned key) {
                return key != awaiting_buy_release && matches_buy_bind(player.binds, key);
            });
        if (awaiting_buy_release &&
            (awaiting_buy_release >= wheel_up_key || !input.key_down(awaiting_buy_release))) {
            awaiting_buy_release = 0;
        }
        if (awaiting_escape_release && !(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) {
            awaiting_escape_release = false;
        }
        if (awaiting_agent_release && menus && !agent_picker_down(menus->settings().binds, [](unsigned key) {
                return key < wheel_up_key && av::physical_key_down(key);
            }, bool(online))) {
            awaiting_agent_release = false;
        }
        const bool practice_shortcuts = menus && drill && !online && !viewing && !showRoster &&
            !first_game_frame && !input_blocked && !match_chat && !chat_capturing && !pressed_buy_bind &&
            options.capture && !options.menu_flow && !options.play_test && window.focused() &&
            menus->selected().type == "practice";
        if (practice_shortcuts && menus->using_rml() && menus->practice_can_find &&
            practice_shortcut_pressed(player.binds, "practiceFind", sample)) {
            stop_render_thread();
            if (audio) audio->mixer.stop();
            menus->set_practice_held_key(drill->skin_key());
            menus->practice_action("practice-find");
            menus->escape();
            input.drain(false);
            continue;
        }
        const bool flow_pause = options.menu_flow &&
            ((flow_step == 1 && id == 7) || (flow_step == 2 && id == 13));
        if (flow_pause || std::ranges::any_of(sample.edges, [&](const av::KeyEdge& edge) {
            return !suppress_escape && edge.down &&
                std::ranges::find(exit_keys, edge.key) != exit_keys.end();
        })
        ) {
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
                        const auto queue_skin = [&](const char* skin) {
                            if (!menus->try_practice_skin(key, skin, {}))
                                throw std::runtime_error("Practice skin was not queued");
                            advance_practice_skin(id - 1);
                        };
                        const auto finish_skin = [&] {
                            practice_skin_job.wait();
                            advance_practice_skin(id - 1);
                        };
                        constexpr auto invalid = "__aimval_nonexistent_skin_test__";
                        queue_skin(requested);
                        queue_skin(invalid);
                        finish_skin();
                        if (slot_viewmodels[slot] != previous_model || slot_skins[slot].id != previous_id)
                            throw std::runtime_error("Superseded practice skin was installed");
                        if (practice_skin_job.valid()) finish_skin();
                        const std::string_view requested_id(requested);
                        const std::wstring requested_wide(requested_id.begin(), requested_id.end());
                        const auto expected = select_drill_skin(root, requested_wide, requested_wide);
                        queue_skin(requested);
                        finish_skin();
                        if (requested_id == "default" || expected.pack.empty() || previous_id == expected.id ||
                            !slot_viewmodels[slot] ||
                            slot_viewmodels[slot] == previous_model || slot_skins[slot].id != expected.id ||
                            &*drill != session || drill->id() != drill_id ||
                            drill->active_slot() != slot || drill->active_weapon() != weapon) {
                            throw std::runtime_error("Practice skin change regression failed");
                        }
                        const auto changed_model = slot_viewmodels[slot];
                        const auto cache = weapon_presentations.find(weapon);
                        queue_skin(invalid);
                        finish_skin();
                        if (cache == weapon_presentations.end() || cache->second.model != changed_model ||
                            cache->second.skin.id != expected.id ||
                            slot_viewmodels[slot] != changed_model || slot_skins[slot].id != expected.id ||
                            weapon_presentations.at(weapon).model != changed_model ||
                            weapon_presentations.at(weapon).skin.id != expected.id ||
                            &*drill != session || drill->id() != drill_id ||
                            drill->active_slot() != slot || drill->active_weapon() != weapon) {
                            throw std::runtime_error("Practice skin rejection regression failed");
                        }
                        practice_skin_test = {{"weapon", weapon}, {"key", key}, {"slot", slot},
                            {"previous_id", previous_id}, {"id", requested},
                            {"changed", true}, {"invalid_rejected", true}, {"superseded_discarded", true}};
                    }
                }
                menus->escape();
                input.drain(false);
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
            if (menus->cancel_host_map_picker()) {
                awaiting_escape_release = true;
                input.drain(false);
                continue;
            }
            if (menus->match_collection()) {
                menus->request_match_overlay(MatchOverlayAction::collection_back);
            } else if (menus->match_overlay_open()) {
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
        if (practice_shortcuts && practice_shortcut_pressed(player.binds, "practiceSave", sample)) {
            menus->practice_action("practice-save");
        }
        const std::uint8_t match_agent_mask = online ? online->match_agent_picker_mask() : 0;
        if (menus && (online ? match_agent_mask != 0 : bool(drill)) &&
            !options.menu_flow && !options.play_test && !awaiting_agent_release &&
            !viewing && !input_blocked && !match_chat && !chat_capturing && !showRoster &&
            !community_cursor && window.focused() &&
            agent_picker_down(player.binds, [&](unsigned binding) {
                return any_input_press(sample, [&](unsigned key) { return key == binding; });
            }, bool(online))) {
            stop_render_thread();
            if (online) {
                menus->open_match_agent_picker(match_agent_mask, online->match_agent_choice());
            } else {
                if (audio) audio->mixer.stop();
                workshop_score_eligible = false;
                menus->open_agent_picker();
            }
            input.drain(false);
            awaiting_agent_release = true;
            continue;
        }
        if (menus && online) {
            const auto& duel = online->client().latest().duel;
            const bool can_buy = online->can_buy();
            if (options.buy_menu && !buy_capture_opened && can_buy &&
                (online->waiting_to_buy() || (duel && duel->phase == av::net::DuelPhase::fight &&
                    duel->round >= buy_capture_scene))) {
                buy_capture_opened = true;
                menus->set_buy_state(duel_buy_state());
                open_buy_menu();
            } else if (menus->buy_menu_open()) {
                if (!can_buy || pressed_buy_bind) {
                    dismiss_buy_menu(0);
                    input.drain(false);
                    continue;
                }
                // The snapshot can confirm armor or a gun after the menu opened.
                menus->set_buy_state(duel_buy_state());
            } else if (pressed_buy_bind && (duel || can_buy) && !menus->match_overlay_open()) {
                if (can_buy) {
                    menus->set_buy_state(duel_buy_state());
                    open_buy_menu();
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
                    open_buy_menu();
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
        const bool allow_game_input = !viewing && !chat_capturing && !suppress_game_input && !input_blocked;
        if (inspect_test_delay >= 0 && !inspect_test_done && allow_game_input && menus &&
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
        const bool roster_overlay = !suppress_cursor && scoreboard_suppresses_combat(scoreboardMode, showRoster, showArenaRoster);
        movement_overlay = (buy_menu || roster_overlay || match_chat) && !match_overlay && options.capture && window.focused();
        const bool restore_movement = was_overlay && first_game_input && !match_overlay && !suppress_cursor &&
            options.capture && window.focused();
        auto movement = (movement_overlay && !chat_capturing) || restore_movement
            ? overlay_movement(player.binds, [&](unsigned key) {
                return roster_overlay && !buy_menu ? input.captured_key_down(key) : input.key_down(key);
              }, roster_overlay)
            : av::InputSample{};
        if (roster_overlay && !buy_menu && allow_game_input) {
            movement.dx = sample.dx;
            movement.dy = sample.dy;
        }
        if (movement_overlay && !was_overlay && drill) drill->resume();
        if (restore_movement) input.sync_movement(movement);
        av::InputSample melee_test_sample;
        if (melee_test && online && allow_game_input) {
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
        if (ingame_hud && ingame_hud->take_match_title_started() && audio &&
            player_settings().match_title_sound) {
            (void)audio->ui_sound("match_title");
        }
        frame.dx = sample.dx;
        frame.dy = sample.dy;
        frame.trace.record(FrameStep::advance);
        bool fired = false;
        std::optional<SessionPresentation> presentation;
        {
            AV_TRACY_ZONE("Sim::frame");
        const bool follow_crosshair = online && followCrosshair &&
            player.crosshair.value("showSpectatedCrosshair", true);
        bool left_handed = options.weapon_view.left_handed ||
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
                if (viewing) {
                    AV_TRACY_ZONE("Drill::advance_playback");
                    auto& bar = replay_controls.bar;
                    drill->advance_playback(replay_test ? .125 : elapsed, bar.paused || bar.dragging || sought,
                                            bar.speeds[bar.speed], audio ? &*audio : nullptr);
                    bar.tick = drill->round().tick();
                    bar.kills = drill->playback_kills();
                    bar.score = drill->result().score;
                    bar.ended = drill->playback_finished();
                    if (bar.ended) bar.paused = true;
                    frame.replay = bar;
                    if (watch_test) {
                        if (watch_frame <= 7) watch_report["ticks"].push_back(bar.tick);
                        if (!watch_report.contains("mid") && bar.tick >= bar.size / 2) {
                            watch_report["mid"] = bar.tick;
                            frame.dump_index = 1;
                        }
                        if (bar.ended && !watch_report.contains("played")) {
                            frame.dump_index = 2;
                            const auto& r = drill->result();
                            watch_report["played"] = {{"ticks", bar.tick}, {"score", r.score}, {"kills", r.kills},
                                {"hits", r.hits}, {"shots", r.shots}, {"marks", bar.kills.size()}, {"name", bar.name}};
                        }
                    } else if (replay_test && (id == 16 || id == 36)) frame.dump_index = unsigned(id);
                } else {
                    AV_TRACY_ZONE("Drill::advance");
                    drill->advance(elapsed, audio ? &*audio : nullptr);
                }
                if (inspect_test_log_frames)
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
            if (!viewing && !drill->result().complete && !drill->result().playerDied) {
                drill->advance_angle_aids(player_settings(), true);
            }
            if (drill->angle_aids().any() || drill->used_unranked_aids())
                workshop_score_eligible = false;
            const auto extent = renderer.extent();
            drill->apply_angle_aids(presentation->hud, frame.map_camera,
                                    float(extent.width) / float(std::max(1u, extent.height)));
            frame.weapon = drill->weapon_view(alpha);
            if (!local_collection_arms.empty()) frame.weapon.arms_agent = local_collection_arms;

            frame.script_target = drill->script_seeing_target();
            frame.script_shots = drill->script_shots();
            frame.hit_roll_stage = drill->hit_roll_test_stage();
            frame.drill_seconds = drill->result().time;
            frame.exact_hit_bodies = &drill->bodies();
            // AIMVAL_BOT_TICK_POSE=1 restores the tick time bot pose and clock, to A/B the fix.
            static const bool tick_time = std::getenv("AIMVAL_BOT_TICK_POSE") != nullptr;
            frame.agent_seconds = tick_time ? -1 : drill->render_seconds(alpha);
            frame.flash_rules = flash_rules;
            frame.blind = drill->blind();
            frame.map_geometry.emplace(drill->map_doors(), drill->camera_world());
            if (drill->round().abilities().hushWorld.active) {
                for (const auto& bot : drill->bots()) {
                    if (bot.alive) frame.hush_bodies.push_back({bot.id, bot.hushPulled, bot.hushLifted});
                }
            }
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
            frame.hush_world[0] = drill->round().abilities().hushWorld;
            frame.hush_tick = cloud_tick;
            if (cloud.phase == 2) {
                const double age = (cloud_tick - cloud.since + alpha) * av::sim::tick_seconds;
                const auto f = av::map_forward(frame.map_camera.yaw, frame.map_camera.pitch);
                const av::sim::Vec3 forward{f[0], f[1], f[2]};
                const auto right = glm::normalize(glm::cross(forward, av::sim::Vec3{0, 1, 0}));
                const auto up = glm::cross(right, forward);
                const auto offset = (right * -.28 + up * -.22) * std::max(0.0, 1 - age / .2);
                CloudburstVisual orb;
                orb.position = cloud.position + cloud.velocity * (alpha * av::sim::tick_seconds) + offset;
                orb.radius = .12;
                orb.age = age;
                orb.ball = true;
                frame.clouds.push_back(orb);
            }
            for (const auto& zone : cloud.zones) {
                const auto age = cloud_tick - zone.bornTick;
                if (zone.bornTick < 0) continue;
                const auto scale = av::sim::cloudburst_scale(cloud_rules, age);
                if (scale <= .002) continue;
                const double seconds = age * av::sim::tick_seconds;
                const double tele = (age - (cloud_rules.lifeTicks - cloud_rules.telegraphTicks))
                    * av::sim::tick_seconds;
                // FXC_Wushu_4_SmokeIntroLoop, SmokeDecay and SmokeEndTelegraph draw at scale 1.03.
                CloudburstVisual visual;
                visual.position = zone.position;
                visual.radius = cloud_rules.radius * scale * 1.03;
                visual.age = seconds;
                visual.telegraph = tele > 0 ? .5 + .5 * std::sin(tele * 26) : 0;
                frame.clouds.push_back(visual);
            }
            frame.living_bots.reserve(drill->bots().size());
            const auto* drill_effects = presentation->effects;
            // DrillDraw follows only live impacts belonging to this actor.
            // Unconfirmed world bursts do not use the actor pose; include any
            // confirmed bursts defensively. No simulation or hitbox changes.
            const auto needs_blood_anchor = [&](std::uint32_t actor) {
                if (!drill_effects) return false;
                return std::ranges::any_of(drill_effects->blood_impacts(), [actor](const auto& impact) {
                    return impact.actor == actor || (impact.confirmed && impact.confirmed->actor == actor);
                }) || std::ranges::any_of(drill_effects->bursts(), [actor](const auto& burst) {
                    return burst.confirmed && burst.confirmed->actor == actor;
                });
            };
            const auto pin_drill_id = [&](std::string_view value) -> std::string_view {
                if (value.empty()) return {};
                for (const auto& entry : duel_agents) {
                    if (value == entry.id) return entry.id;
                }
                for (std::string_view id : {"default", "bot", "tung", "stand", "crouch", "walk",
                    "walkE", "walkW", "walkS", "run", "runE", "runW", "runS", "crouchWalk",
                    "crouchWalkE", "crouchWalkW", "crouchWalkS", "jump", "fall",
                    "crouchJump", "crouchFall", "land"}) {
                    if (value == id) return id;
                }
                for (const auto& saved : frame.drill_appearance_storage)
                    if (*saved == value) return *saved;
                frame.drill_appearance_storage.push_back(std::make_shared<const std::string>(value));
                return *frame.drill_appearance_storage.back();
            };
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
                    const bool rig = bot.body->shape != av::sim::BodyShape::sphere && drill_draw->has_agents();
                    const auto shape_mode = drill_render_shape_mode(compact_drill_render_shapes, rig,
                        !dead_age, compact_drill_render_shapes && rig && needs_blood_anchor(bot.id));
                    std::span<const av::sim::HitShape> shapes;
                    if (shape_mode == DrillRenderShapeMode::full) {
                        shapes = drill->bodies().place(*bot.body, pose, buffer);
                        frame.blood_anchors.push_back(blood_anchor_pose(bot.id, pose.yaw, shapes));
                    } else if (shape_mode == DrillRenderShapeMode::skulls) {
                        shapes = drill->bodies().place_skulls(*bot.body, pose, buffer);
                    }
                    if (rig) {
                        ++drill_render_pose_counts[static_cast<unsigned>(shape_mode)];
                        if (shape_mode != DrillRenderShapeMode::full)
                            drill_render_shapes_avoided += av::sim::DrillBodies::shapeCount - shapes.size();
                        const auto visual = drill_actor_pose_presentation(bot, pose);
                        av::agents::Instance agent{bot.id, bot.bornTick,
                            glm::vec3(pose.position), float(pose.yaw),
                            float(bot.scale * bot.body->hitbox_scale()), float(pose.crouch),
                            pin_drill_id(bot.body->look ? std::string_view(*bot.body->look) : std::string_view{}),
                            pin_drill_id(visual.motion), {}, bot.body->weaponPose == "ads"};
                        agent.stock_weapon = !bot.heldWeapon.empty() ? bot.heldWeapon
                            : bot.body->weapon ? std::string_view(*bot.body->weapon) : std::string_view{};
                        agent.pitch = static_cast<float>(pose.pitch);
                        agent.scoped = bot.scoped;
                        agent.ads_blend = agent.ads ? 1.f : 0.f;
                        agent.velocity = glm::vec3(pose.velocity);
                        agent.has_velocity = pose.hasVelocity;
                        agent.gait_time = visual.gait_time;
                        agent.snapshot_gait = visual.snapshot_gait;
                        agent.grounded = visual.grounded;
                        agent.duel_air_time = pose.airTime;
                        apply_actor_actions(agent, drill_actor_actions(bot,
                            static_cast<double>(drill->round().tick()) - 1. + std::clamp(alpha, 0., 1.)));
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
                            place_agent_head(agent, shapes, drill->bodies(),
                                             shape_mode == DrillRenderShapeMode::skulls);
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
            online->set_own_name(menus->duel_identity_name());
            const bool was_in_range = waiting_range.active;
            online->set_roster_jump(!was_in_range && movement_overlay && roster_overlay &&
                                    allow_game_input && roster_jump);
            const auto now = av::monotonic_ns();
            const auto elapsed = frame_dump ? dump_step : static_cast<double>(now - previous_frame_time) / 1e9;
            std::optional<av::net::ShotView> seen;
            std::optional<DisplayedDuelTarget> seen_target;
            {
                std::scoped_lock lock(displayed_mutex);
                seen = displayed;
                seen_target = displayed_target;
            }
            // Reset held combat keys once before accepting movement under the overlay.
            const bool allow_input = !chat_capturing && (movement_overlay ? was_overlay
                : restore_movement || (options.capture && window.focused() && allow_game_input));
            {
                AV_TRACY_ZONE("Online::step");
                // Hidden loopback cycling has no physical input to keep its seat in the queue.
                if (test_waiting_range && arena_shot_dir)
                    online->note_arena_activity();
                online->set_observed_handedness(left_handed);
                const bool bot_duel = !menus->room_request.bot.empty();
                if (online->client().in_arena()) {
                    menus->duel_own_agent = std::string(normalize_duel_agent(menus->settings().duel_agent));
                    menus->duel_own_color = std::clamp(menus->settings().duel_color, 0, 7);
                    if (!online->client().watching()) online->set_duel_look(online->selected_agent() != av::sim::AgentId::none
                        ? online->duel_body_look() : std::string_view(menus->duel_own_agent),
                        menus->duel_own_color);
                    const auto look = online->opponent_look(menus->duel_own_color);
                    menus->duel_opponent_agent = std::string(normalize_duel_agent(look.agent));
                    menus->duel_opponent_color = look.color;
                }
                online->set_duel_colors(
                    bot_duel ? menus->settings().duel_color : menus->duel_own_color,
                    bot_duel ? (menus->settings().duel_color + 1) % 8
                        : scoreboardMode == ScoreboardMode::arena ? (menus->duel_own_color + 1) % 8
                                                                 : menus->duel_opponent_color,
                    options.online.kayo_color);
                online->set_duel_agents(
                    bot_duel ? normalize_duel_agent(menus->settings().duel_agent)
                             : normalize_duel_agent(menus->duel_own_agent),
                    bot_duel || scoreboardMode == ScoreboardMode::arena ? std::string_view("vulcan")
                             : normalize_duel_agent(menus->duel_opponent_agent));
                fired = online->step(movement_overlay || restore_movement ? movement : game_input,
                    menus->settings(), settings, elapsed,
                    seen, !was_in_range && (allow_input ||
                        inspect_test_active || !melee_test_sample.edges.empty()),
                    audio ? &*audio : nullptr, seen_target ? &*seen_target : nullptr);
            }
            const auto range_view = online->waiting_range_view(bool(waiting_range.session));
            leave_waiting_range(now);
            if (!waiting_range.active && range_view == OnlineSession::WaitingRangeView::range) {
                waiting_range.session->reset_waiting_range(waiting_range.start_weapon);
                waiting_range.active = true;
                waiting_range_paired_at = 0;
                if (audio) audio->set_ambience_volume(0.f);
            }
            auto* const range = waiting_range.active ? waiting_range.session.get() : nullptr;
            if (range) {
                auto& range_audio = *waiting_range.audio;
                range_audio.set_volume(player.volume, active_ui_prefs().sfx_volume);
                range_audio.set_announcer_volume(player.announcer_volume);
                range_audio.set_ambience_volume(player.ambience_volume);
                if (!allow_input || (movement_overlay && !was_overlay)) range->resume();
                // The online waiter already consumed the input on the activation frame.
                const auto& range_input = !allow_input || !was_in_range ? empty
                    : movement_overlay || restore_movement ? movement : game_input;
                online->note_range_activity(range_input, player);
                range->apply_input(range_input, player, settings);
                range->advance(was_in_range ? std::min(.1, elapsed) : av::sim::tick_seconds, &range_audio);
                fired = range->fired();
            } else if (inspect_test_log_frames) {
                log_inspect_test(online->weapon_view(), online->start_weapon());
            }
            frame.drill_seconds = online->seconds();
            frame.agent_seconds = online->render_seconds(online->alpha());
            previous_frame_time = now;
            if (match_overlay) menus->set_match_controls(online_match_controls());
            if (show_duel_summary()) continue;
            const auto& client = online->client();
            if (!online->handles_disconnect() && client.status() == av::net::Client::Status::timedOut) {
                stop_render_thread();
                const auto* message = client.arena_afk_kicked()
                    ? "Disconnected for inactivity" : "Game server connection timed out";
                online.reset();
                staged_online_map.reset();
                menus->set_screen(Screen::online);
                menus->error(message);
                if (options.smoke || duel_smoke || (solo && !options.capture))
                    throw std::runtime_error(message);
                continue;
            }
            frame.observing = online->client().watching() != 0;
            frame.viewpoint_actor = online->client().watching();
            const auto& wire = online->client().observed_crosshair();
            if (wire != observedWire) {
                observedWire = wire;
                auto decoded = decode_observer_crosshair(wire);
                observedProfile = decoded.is_object() ?
                    std::make_shared<const nlohmann::json>(std::move(decoded)) : nullptr;
            }
            if (frame.observing && follow_crosshair && observedProfile)
                frame.crosshair_profile = observedProfile;
            const auto actor = frame.observing ? client.observed_actor() : 0;
            const auto room_generation = client.latest().generation;
            const bool appearance_valid = frame.observing && client.observed_appearance_valid();
            const auto skins = appearance_valid ? client.observed_skins() : av::net::SlotSkins{};
            const auto arms = frame.observing ? online->duel_body_look() : std::string_view{};
            std::array<std::string, 3> watched_weapons{};
            if (frame.observing) {
                for (int slot = 0; slot < 3; ++slot)
                    watched_weapons[slot] = online->observed_slot_weapon(slot, online->alpha());
            }
            const bool changed_view_mode = frame.observing != observing_previous;
            const bool changed_appearance = changed_view_mode ||
                (frame.observing && (room_generation != observed_room_generation || actor != observed_actor ||
                    appearance_valid != observed_appearance_valid || skins != observedSkins ||
                    watched_weapons != observed_weapons || arms != observed_arms));
            if (changed_appearance) {
                observedSkins = skins;
                observed_weapons = std::move(watched_weapons);
                observed_arms = arms;
                observed_actor = actor;
                observed_room_generation = room_generation;
                observed_appearance_valid = appearance_valid;
                observing_previous = frame.observing;
                for (int slot = 0; slot < 3; ++slot) set_slot_viewmodel(slot, {}, {});
                // Clear slot bindings at an epoch change, but keep matching watched assets warm.
                if (changed_view_mode) {
                    loaded_online_weapon.clear();
                    weapon_presentations.clear();
                    preloaded_weapon.clear();
                }
            }
            if (frame.observing) {
                // A negotiated baseline can arrive after the first pose. Let legacy peers use the default.
                for (int slot = 0; !client.observed_appearance_pending() && slot < 3; ++slot) {
                    const auto& weapon = observed_weapons[slot];
                    if (weapon.empty() || loaded_slot_weapons[slot] == weapon) continue;
                    const auto key = slot == 2 ? online->skin_key(slot) : weapon;
                    const auto model = slot == 2 ? online->viewmodel_weapon(slot) : weapon;
                    WeaponLoad request{key, model, observedSkins[slot]};
                    request.observed = true;
                    request.warm_arms_agent = observed_arms;
                    if (const auto* loaded = poll_weapon(weapon, request, false)) {
                        set_slot_viewmodel(slot, weapon, *loaded);
                        if (audio) warm_weapon_audio();
                    }
                }
            } else if (!range && online->start_weapon() != loaded_online_weapon) {
                sync_slot_viewmodels(
                    [&](int slot) { return online->slot_weapon(slot); },
                    [&](int slot) { return online->skin_key(slot); },
                    [&](int slot) { return online->viewmodel_weapon(slot); }, active_ui_prefs());
                loaded_online_weapon = online->start_weapon();
                online->set_skins({slot_skins[0].id, slot_skins[1].id, slot_skins[2].id});
                online->set_inspect_clips(inspect_clip_flags());
                if (audio) warm_weapon_audio();
            }
            if (staged_online_map && online->map() == staged_online_name) {
                stop_render_thread();
                map = std::move(staged_online_map);
                loaded_map = online->map();
                map_environment = staged_online_pose->environment;
                online_wait_camera = staged_online_pose->camera;
                staged_online_name.clear();
                staged_online_pose.reset();
                drill_draw->reset(online->map());
                (void)audio->start_ambience(online->map());
                {
                    std::scoped_lock lock(displayed_mutex);
                    displayed.reset();
                    displayed_target.reset();
                }
                if (options.threaded) {
                    start_render_thread(id - 1);
                    if (!pace_online) render_thread->begin(id);
                }
            }
            // Load ids restart in arena pods. Bind requests to the full snapshot identity.
            const auto& duel = client.latest().duel;
            const auto current_load = duel && duel->phase == av::net::DuelPhase::loading
                ? std::optional<MapLoadIdentity>{{duel->loadId, duel->mapGeneration,
                    client.latest().generation, duel->loadingMap, duel->map}} : std::nullopt;
            if (!current_load) attempted_online_load.reset();
            if (current_load && current_load != attempted_online_load) {
                if (menus->match_collection()) menus->close_match_overlay();
                attempted_online_load = current_load;
                staged_online_map.reset();
                staged_online_name = duel->loadingMap;
                if (staged_online_name == online->map()) {
                    online->stage_map(*current_load, {});
                } else {
                    stop_render_thread();
                    menus->connecting_map = staged_online_name;
                    menus->loading_step = 1;
                    menus->loading_fill = -1;
                    menus->draw_connecting(renderer, options.vsync);
                    const auto staged_started = av::monotonic_ns();
                    std::shared_ptr<av::net::MovementMap> terrain;
                    try {
                        const std::wstring map_id(staged_online_name.begin(), staged_online_name.end());
                        load_off_window_thread([&] {
                            terrain = load_online_terrain(root, staged_online_name);
                            staged_online_pose = map_poses(root / "data", map_id, settings.fov_16_9).front();
                            staged_online_map = std::make_unique<av::StaticMap>(renderer.device(),
                                map_pack(root, map_id), map_sky(root, map_id));
                            if (waiting_range.session) {
                                warm_online_scene(*staged_online_map, staged_online_name, staged_online_pose->camera,
                                                  staged_online_pose->environment, viewmodel, false);
                            }
                        }, [&] {
                            const auto update = av::monotonic_ns();
                            online->step({}, menus->settings(), settings,
                                static_cast<double>(update - previous_frame_time) / 1e9, {}, false);
                            previous_frame_time = update;
                        }, [&] { pump_loading_screen(staged_started, 1, true, false); });
                        if (quit_during_load) break;
                        if (!online->stage_map(*current_load, std::move(terrain))) {
                            staged_online_map.reset();
                            staged_online_name.clear();
                        }
                    } catch (const std::exception& error) {
                        staged_online_map.reset();
                        online->fail_map_load(*current_load);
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
            // A spectator can attach directly to an already-active pod, and a client
            // can miss the final load snapshot. Recover authoritative maps without
            // sending an acknowledgement for an obsolete or nonexistent load.
            if (const auto& active = client.latest().duel; active &&
                active->phase != av::net::DuelPhase::loading && !active->map.empty() &&
                !map_layers_agree(loaded_map, online->map(), active->map)) {
                const auto target = active->map;
                const auto generation = active->mapGeneration;
                if (menus->match_collection()) menus->close_match_overlay();
                stop_render_thread();
                menus->connecting_map = target;
                menus->loading_step = 1;
                menus->loading_fill = -1;
                menus->draw_connecting(renderer, options.vsync);
                const auto started = av::monotonic_ns();
                try {
                    const std::wstring map_id(target.begin(), target.end());
                    std::shared_ptr<av::net::MovementMap> terrain;
                    std::unique_ptr<av::StaticMap> replacement;
                    std::optional<MapPose> pose;
                    load_off_window_thread([&] {
                        terrain = load_online_terrain(root, target);
                        pose = map_poses(root / "data", map_id, settings.fov_16_9).front();
                        replacement = std::make_unique<av::StaticMap>(renderer.device(),
                            map_pack(root, map_id), map_sky(root, map_id));
                        if (waiting_range.session) {
                            warm_online_scene(*replacement, target, pose->camera, pose->environment,
                                              viewmodel, false);
                        }
                    }, [&] {
                        const auto update = av::monotonic_ns();
                        online->step({}, menus->settings(), settings,
                            static_cast<double>(update - previous_frame_time) / 1e9, {}, false);
                        previous_frame_time = update;
                    }, [&] { pump_loading_screen(started, 1, true, false); });
                    if (quit_during_load) break;
                    if (online->adopt_authoritative_map(target, generation, std::move(terrain))) {
                        map = std::move(replacement);
                        loaded_map = target;
                        staged_online_map.reset();
                        staged_online_name.clear();
                        staged_online_pose.reset();
                        map_environment = pose->environment;
                        online_wait_camera = pose->camera;
                        drill_draw->reset(target);
                        (void)audio->start_ambience(target);
                        std::scoped_lock lock(displayed_mutex);
                        displayed.reset();
                        displayed_target.reset();
                    }
                } catch (const std::exception& error) {
                    av::log(av::LogLevel::warning, std::string("Map recovery: ") + error.what());
                    online.reset();
                    staged_online_map.reset();
                    staged_online_name.clear();
                    staged_online_pose.reset();
                    menus->set_screen(Screen::online);
                    menus->error("Could not synchronize the server's map: " + target);
                    continue;
                }
                menus->loading_step = 2;
                if (options.threaded) start_render_thread(id - 1);
                continue;
            }
            const auto& snapshot = client.latest();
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
            const bool arena_map_ready = client.in_arena() && !online->map().empty()
                && (!snapshot.duel
                    || (snapshot.duel->phase != av::net::DuelPhase::loading
                        && (snapshot.duel->map.empty() || snapshot.duel->map == online->map()))
                    || (snapshot.duel->phase == av::net::DuelPhase::loading
                        && (snapshot.duel->loadingMap.empty() || snapshot.duel->loadingMap == online->map())));
            const auto authority_map = snapshot.duel
                ? (snapshot.duel->phase == av::net::DuelPhase::loading
                    ? std::string_view(snapshot.duel->loadingMap) : std::string_view(snapshot.duel->map))
                : std::string_view{};
            const auto ready = client.snapshot_count()
                && map_layers_agree(loaded_map, online->map(), authority_map)
                && (arena_map_ready || !snapshot.duel ||
                    (snapshot.duel->phase != av::net::DuelPhase::waiting && snapshot.duel->round));
            frame.waiting_for_range = range_view != OnlineSession::WaitingRangeView::match;
            frame.room_ready = range || (ready && !frame.waiting_for_range);
            if (ready && !frame.observing && !snapshot.arenaWaiting && snapshot.duel &&
                snapshot.duel->phase != av::net::DuelPhase::waiting &&
                snapshot.duel->phase != av::net::DuelPhase::loading) {
                frame.waiting_range_paired_at = std::exchange(waiting_range_paired_at, 0);
            }
            frame.arenaWaiting = snapshot.arenaWaiting;
            frame.arenaFighting = snapshot.duel && snapshot.duel->phase == av::net::DuelPhase::fight;
            const double alpha = online->alpha();
            frame.map_camera = ready ? online->camera(settings.fov_16_9, alpha)
                                     : *online_wait_camera;
            if (frame.room_ready) {
                if (const auto* boundary = snapshot.active_deathmatch_boundary())
                    frame.deathmatch_boundary = *boundary;
                frame.deathmatch_walls = snapshot.deathmatchWalls;
            }
            frame.match_title = online->match_title();
            if (frame.match_title.kind == MatchTitleKind::spectator)
                frame.room_status = std::exchange(frame.match_title, {}).title;
            frame.online_frame = true;
            const auto& network = client.network_stats();
            frame.network_stats = {network.rttMs, network.packetLossPercent,
                menus->settings().show_network_rtt, menus->settings().show_packet_loss,
                online->preview() ? std::string{} : online->code()};
            if (range) {
                if (frame.match_title.empty())
                    frame.match_title = {MatchTitleKind::waiting, "Waiting for opponent"};
                const auto blend = range->alpha();
                frame.waiting_range_map = waiting_range.map;
                frame.waiting_range_environment = waiting_range.environment;
                frame.waiting_range_score = range->waiting_range_score();
                frame.map_camera = range->camera(settings.fov_16_9, blend);
                frame.weapon = range->weapon_view(blend);
                frame.drill_seconds = range->result().time;
                frame.agent_seconds = range->render_seconds(blend);
                frame.map_geometry.emplace(range->map_doors(), range->camera_world());
                presentation.emplace(range->presentation());
                presentation->hud.hide_round_timer = true;
                presentation->hud.bot_order = {};
                presentation->hud.order_total = presentation->hud.order_done = 0;
                for (const auto& bot : range->bots()) {
                    if (!bot.alive || !bot.visible) continue;
                    ++frame.visible_bots;
                    const auto pose = range->bot_draw_pose(bot, blend);
                    av::sim::DrillBodies::Shapes buffer;
                    const auto shapes = range->bodies().place(*bot.body, pose, buffer);
                    if (drill_draw->has_agents()) {
                        av::agents::Instance target{bot.id, bot.bornTick, glm::vec3(pose.position),
                            float(pose.yaw), 1.f, 0.f, waiting_range_agent, "stand", {}};
                        target.outline_color = static_cast<unsigned>(player.enemy_highlight);
                        place_agent_head(target, shapes, range->bodies());
                        frame.agents.push_back(std::move(target));
                        frame.blood_anchors.push_back(blood_anchor_pose(bot.id, pose.yaw, shapes));
                    } else frame.shapes.insert(frame.shapes.end(), shapes.begin(), shapes.end());
                }
                waiting_range.audio->listen(range->render_pose(blend));
            } else {
            frame.weapon = online->weapon_view(alpha);
            frame.weapon.spawn_protected = snapshot.protectedSpawn;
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
            // Duels: the picked agent (Vulcan + color or any of the 29 VALORANT agents) drives
            // the 1P arms, 3P body and portraits in the HUD, killfeed, scoreboard and combat report.
            int own_kayo_color = menus->duel_own_color;
            int enemy_kayo_color = menus->duel_opponent_color;
            const std::string_view own_duel_agent = !menus->room_request.bot.empty()
                ? normalize_duel_agent(menus->settings().duel_agent)
                : normalize_duel_agent(menus->duel_own_agent);
            if (snapshot.duel && !frame.observing) {
                online->set_duel_look(online->selected_agent() != av::sim::AgentId::none
                    ? online->duel_body_look() : own_duel_agent, !menus->room_request.bot.empty()
                    ? menus->settings().duel_color : menus->duel_own_color);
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
                const auto look = online->duel_body_look();
                frame.weapon.arms_agent = look;
                frame.weapon.team_tint = look == "vulcan" ? own_kayo_color : -1;
                frame.weapon.tint_enabled = look == "vulcan" && (online->force_default_model() ||
                    (options.online.kayo_tint && menus->settings().kayo_tint));
            }
            const auto nearest = ready ? online->remote_view() : std::nullopt;
            presentation.emplace(online->presentation(frame.map_camera, nearest));
            frame.map_geometry.emplace(online->map_doors(), online->camera_world());
            if (ready && online->abilities_enabled()) {
                const double effects_tick = hush_clock.advance(snapshot.tick, static_cast<double>(now) / 1e9);
                const double ahead = (effects_tick - snapshot.tick) * av::sim::tick_seconds;
                frame.hush_tick = static_cast<std::int64_t>(effects_tick);
                for (std::size_t i = 0; i < frame.hush_world.size(); ++i) {
                    auto& world = frame.hush_world[i] = online->ability_view(i == 1).hushWorld;
                    for (auto& die : world.dice) die.position += die.velocity * ahead;
                    if (world.orb) world.orb->position += world.orb->velocity * ahead;
                }
                frame.reyna_source_tick = snapshot.tick;
                for (std::size_t i = 0; i < frame.reyna_world.size(); ++i) {
                    const auto& view = online->ability_view(i == 1);
                    if (view.agent != av::sim::AgentId::reyna) continue;
                    auto& world = frame.reyna_world[i];
                    world.active = true;
                    load_reyna_rules();
                    world.orbs = view.reynaOrbs;
                    world.charges = view.reynaCharges;
                    world.devour_life = std::llround(reyna_rules->devourSeconds * av::sim::tick_rate);
                    if (view.reynaDismissing) {
                        world.dismiss_until = snapshot.tick + std::llround(view.reynaDismissSeconds * av::sim::tick_rate);
                        world.dismiss = world.dismiss_until - std::llround(reyna_rules->dismissSeconds * av::sim::tick_rate);
                    }
                    const auto& player = snapshot.players[online->client().seat() ^ static_cast<unsigned>(i)].movement;
                    world.feet = player.position;
                    world.center = player.position + av::sim::Vec3{
                        0, online->rules().capsule().half_height(player.crouchAmount), 0};
                }
                const auto other = online->ability_view(true);
                frame.hush_bodies.push_back({remote_agent_id, other.hushPulled, other.hushLifted,
                                             frame.hush_world[1].flowDashAt});
            }
            if (ready && snapshot.duel && online->abilities_enabled()) {
                frame.neon_tick = static_cast<std::int64_t>(snapshot.tick);
                for (std::size_t i = 0; i < frame.neon_world.size(); ++i) {
                    const auto seat = client.seat() ^ static_cast<unsigned>(i);
                    frame.neon_world[i] = neon_input(online->ability_view(i != 0), snapshot.players[seat].movement);
                }
                frame.raze_source_tick = snapshot.tick;
                for (std::size_t i = 0; i < frame.raze_world.size(); ++i) {
                    const auto& view = online->ability_view(i == 1);
                    if (view.agent != av::sim::AgentId::raze) continue;
                    auto& world = frame.raze_world[i];
                    world.active = true;
                    if (view.razeSatchelActive) {
                        world.satchel = av::sim::RazeSatchel{
                            .id = view.razeSatchelId, .born = -1,
                            .position = view.razeSatchelPosition,
                            .normal = view.razeSatchelNormal, .stuck = view.razeSatchelStuck};
                    } else if (view.razeSatchelBoomTick >= 0) {
                        world.satchel_blast = view.razeSatchelPosition;
                    }
                    world.satchel_blast_at = view.razeSatchelBoomTick;
                    world.armed_blast = view.razeSatchelBoomArmed;
                    if (view.razeRocketActive) {
                        world.rocket = av::sim::RazeRocket{
                            .id = view.razeRocketId, .born = view.razeRocketFireTick,
                            .position = view.razeRocketPosition,
                            .direction = view.razeRocketDirection};
                    }
                    if (view.razeRocketBoomTick >= 0) {
                        world.rocket_blast = view.razeRocketBoomPosition;
                    }
                    world.rocket_blast_at = view.razeRocketBoomTick;
                    world.launch = view.razeLatestLaunch;
                    if (world.launch && frame.raze_source_tick - world.launch->at < 8) {
                        const auto seat = online->client().seat() ^ static_cast<unsigned>(i);
                        const auto& player = snapshot.players[seat].movement;
                        const auto& capsule = online->rules().capsule();
                        world.launch_origin = player.position + av::sim::Vec3{
                            0, capsule.half_height(player.crouchAmount), 0};
                    }
                }
                const auto& duel = *snapshot.duel;
                frame.iso_tick = static_cast<std::int64_t>(snapshot.tick);
                frame.iso_duel.emplace(snapshot.generation, duel.round);
                for (const bool enemy : {false, true}) {
                    const auto& kit = online->ability_view(enemy);
                    if (kit.agent != av::sim::AgentId::iso) continue;
                    if (!scene_iso_rules) {
                        scene_iso_rules = av::sim::AbilityRules::load(
                            av::read_json(root / "data/rulesets/upstream.json")).iso;
                    }
                    const auto ticks = [](double seconds) {
                        return static_cast<std::int64_t>(std::llround(seconds / av::sim::tick_seconds));
                    };
                    const auto focusUntil = kit.isoFocused ? frame.iso_tick + ticks(kit.isoFocusSeconds) : -1;
                    const auto castAt = kit.isoHandsBusy
                        ? frame.iso_tick + ticks(kit.isoCastSeconds) - ticks(scene_iso_rules->castSeconds) : -1;
                    const auto& player = snapshot.players[client.seat() ^ static_cast<unsigned>(enemy)];
                    const auto& motion = player.movement;
                    frame.iso_actors.push_back({.id = enemy ? remote_agent_id : 0u,
                        .feet = motion.position, .yaw = motion.view.yaw,
                        .focusAt = kit.isoFocused ? focusUntil - ticks(scene_iso_rules->focusSeconds) : -1,
                        .focusUntil = focusUntil, .castAt = castAt, .local = !enemy,
                        .alive = player.id != 0 && player.weapon.health > 0, .shield = kit.isoShield});
                }
            }
            if (snapshot.duel) {
                // Scene smokes (AV19). Stand-in sphere with the real radius and timing.
                const double smoke_tick = static_cast<double>(snapshot.tick) + alpha;
                frame.jett_tick = snapshot.tick;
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
                    const bool jett = smoke.agent == av::net::smoke_agent_index("jett");
                    if (jett) {
                        // shortcut: the packet does not name the thrower, so a Jett mirror shows the friendly
                        // cloud for both. Send the seat with the next protocol change.
                        frame.jett_clouds.push_back({
                            .position = {smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                                         smoke.position[2] / 1000.0},
                            .born = smoke.form,
                            .life = std::llround(kind->duration / av::sim::tick_seconds),
                            .warning = std::llround(kind->telegraph / av::sim::tick_seconds),
                            .enemy = online->agent() != av::sim::AgentId::jett});
                        if (!scene_cloud_rules) {
                            scene_cloud_rules = av::sim::AbilityRules::load(
                                av::read_json(root / "data/rulesets/upstream.json")).jett.cloudburst;
                        }
                        scale = av::sim::cloudburst_curve_scale(
                            *scene_cloud_rules, kind->expand > 0 ? age / kind->expand : 1,
                            kind->contract > 0 ? (age - kind->duration) / kind->contract : 0);
                    } else if (age < kind->expand) {
                        scale = std::sin(age / kind->expand * std::numbers::pi / 2);
                    } else if (age > kind->duration) {
                        scale = 1 - (age - kind->duration) / kind->contract;
                    }
                    if (scale <= .002) continue;
                    CloudburstVisual visual;
                    visual.position = {smoke.position[0] / 1000.0, smoke.position[1] / 1000.0,
                                       smoke.position[2] / 1000.0};
                    visual.radius = kind->radius * scale;
                    visual.age = age;
                    visual.tint = static_cast<float>(smoke.agent + 1);
                    visual.jett = jett;
                    visual.duration = kind->duration;
                    visual.contract = kind->contract;
                    if (smoke.agent == 0 && kind->telegraph > 0 && age < kind->duration) {
                        const double warning = age - (kind->duration - kind->telegraph);
                        if (warning > 0) visual.telegraph = .55 + .45 * std::sin(warning * 17);
                    }
                    frame.clouds.push_back(visual);
                }
            }
            online->set_turn_locomotion(drill_draw ? drill_draw->locomotion() : nullptr);
            const auto actor_count = snapshot.deathmatchActive ? snapshot.deathmatch.size() : std::size_t{1};
            const auto remote_fraction = static_cast<std::uint16_t>(std::clamp(alpha * 65536, 0.0, 65535.0));
            const auto roster_time = ready && snapshot.deathmatchActive
                ? client.deathmatch_playback(remote_fraction) : av::net::ShotView{};
            for (std::size_t i = 0; ready && i < actor_count; ++i) {
                const auto* actor = snapshot.deathmatchActive ? &snapshot.deathmatch[i] : nullptr;
                if (actor && !actor->player.weapon.health) continue;
                auto remote = nearest;
                if (actor) remote = client.deathmatch_view(*actor, roster_time);
                if (!remote) continue;
                const auto actor_id = actor ? render_agent_id(actor->player.id) : remote_agent_id;
                frame.remote_view = remote->time;
                const auto& p = remote->player;
                const auto yaw = remote->yaw;
                // Advance the gait with the rendered position during snapshot gaps.
                const auto remote_seconds =
                    (static_cast<double>(remote->time.tick) + remote->time.fraction / 65536.0)
                    * av::sim::tick_seconds + remote->extrapolatedSeconds;
                const std::string_view remote_weapon = actor
                    ? (remote->dm_presentation ? std::string_view(remote->dm_presentation->weapon)
                                               : std::string_view("vandal"))
                    : online->remote_slot_weapon(int(remote->weapon.slot) - 1, remote->duel_loadout);
                const bool remote_ads = remote->weapon.ads >= 32768 || remote->weapon.zoom > 0;
                av::sim::ActorBody remote_body;
                remote_body.weapon = std::string(remote_weapon);
                if (remote_ads) remote_body.weaponPose = std::string("ads");
                av::sim::DrillBodies::Shapes storage;
                const av::sim::DrillBodies::PlayerMotion motion{
                    {p.x, p.y, p.z}, remote->velocity, yaw, remote->crouch, remote->grounded,
                    remote_seconds, remote->pitch};
                const auto pose = av::sim::DrillBodies::player_pose(motion);
                std::span<const av::sim::HitShape> placed_shapes;
                const auto full_shapes = [&] {
                    if (placed_shapes.empty()) placed_shapes = online_bodies->place(remote_body, pose, storage);
                    return placed_shapes;
                };
                const bool has_agents = drill_draw->has_agents();
                if (!has_agents) {
                    const auto shapes = full_shapes();
                    frame.shapes.insert(frame.shapes.end(), shapes.begin(), shapes.end());
                }
                if (shape_dump_dir) {
                    const auto shapes = full_shapes();
                    frame.test_shapes.assign(shapes.begin(), shapes.end());
                    av::sim::DrillBodies::Shapes staticStorage;
                    const auto staticPose = av::sim::DrillBodies::player_pose(
                        {p.x, p.y, p.z}, yaw, remote->crouch);
                    const auto statics = online_bodies->place(
                        av::sim::ActorBody{}, staticPose, staticStorage);
                    frame.test_static_shapes.assign(statics.begin(), statics.end());
                }
                // A confirmation without exact metadata still needs the current-round opponent.
                // Negotiated exact metadata also names Deathmatch player/life,
                // which deathmatch_view already checks when interpolating.
                if (presentation->effects && snapshot.duel && (actor || !client.watching()) &&
                    (!presentation->effects->blood_impacts().empty() || !presentation->effects->bursts().empty())) {
                    std::optional<ConfirmedHitAttachment> identity;
                    if (!actor && !snapshot.duel->paused &&
                        snapshot.duel->phase == av::net::DuelPhase::fight && snapshot.duel->round &&
                        client.seat() < snapshot.players.size() &&
                        snapshot.players[client.seat()].id == client.id() &&
                        snapshot.players[1 - client.seat()].id &&
                        snapshot.players[1 - client.seat()].weapon.health && remote->weapon.health &&
                        current_hit_round(snapshot.tick, snapshot.duel->roundClock, remote->time.tick)) {
                        identity = ConfirmedHitAttachment{actor_id, snapshot.players[1 - client.seat()].id,
                            snapshot.generation, snapshot.duel->round, snapshot.duel->mapGeneration};
                    } else if (actor && actor_id && actor->life && actor->player.weapon.health &&
                               remote->weapon.health) {
                        const auto same_actor = [actor_id](const av::net::DeathmatchPlayer& row) {
                            return render_agent_id(row.player.id) == actor_id;
                        };
                        if (std::ranges::count_if(snapshot.deathmatch, same_actor) == 1) {
                            identity = ConfirmedHitAttachment{actor_id, actor->player.id, snapshot.generation,
                                actor->life, snapshot.duel->mapGeneration};
                        }
                    }
                    if (identity) {
                        const auto* effects = presentation->effects;
                        const auto mine = [&](const auto& impact) { return impact.confirmed == identity; };
                        if (std::ranges::any_of(effects->blood_impacts(), mine) ||
                            std::ranges::any_of(effects->bursts(), mine)) {
                            frame.exact_hit_bodies = &*online_bodies;
                            frame.blood_anchors.push_back(actor_hit_pose(*identity, full_shapes()));
                        }
                    }
                }
                if (predicted_world_spark_enabled() && !actor && online->mode() == "duels" &&
                    snapshot.duel && !client.watching() && !snapshot.duel->paused &&
                    snapshot.duel->phase == av::net::DuelPhase::fight && snapshot.duel->round &&
                    client.seat() < snapshot.players.size() &&
                    snapshot.players[client.seat()].id == client.id() &&
                    snapshot.players[client.seat()].weapon.health &&
                    snapshot.players[1 - client.seat()].id &&
                    snapshot.players[1 - client.seat()].weapon.health && remote->weapon.health &&
                    current_hit_round(snapshot.tick, snapshot.duel->roundClock, remote->time.tick)) {
                    auto& target = frame.prediction_target.emplace();
                    target.life = {actor_id, snapshot.players[1 - client.seat()].id,
                                   snapshot.generation, snapshot.duel->round};
                    target.view = remote->time;
                    target.viewer = client.id();
                    target.map_generation = snapshot.duel->mapGeneration;
                    target.map_doors = snapshot.mapDoors;
                    frame.prediction_target_bodies = &*online_bodies;
                    // Without the animated agent pack these actual drawn
                    // analytical shapes are the visual geometry.
                    if (!has_agents && placed_shapes.size() <= target.shapes.size()) {
                        std::copy(placed_shapes.begin(), placed_shapes.end(), target.shapes.begin());
                        target.count = placed_shapes.size();
                    }
                }
                {
                    // The agent rig uses the drill actor's +Z forward convention.
                    const auto agent_yaw = static_cast<float>(yaw + std::numbers::pi);
                    const bool is_duel = !actor && snapshot.duel.has_value();
                    const auto& remote_skins = client.remote_skins();
                    // A custom player model, when the opponent has one, replaces the agent look.
                    const std::string_view remote_model = actor
                        ? (remote->dm_presentation ? std::string_view(remote->dm_presentation->model)
                                                   : actor->bot ? actor->model() : std::string_view{})
                        : std::string_view(remote_skins[av::net::playerModelSlot]);
                    const auto dm_look = actor ? av::net::parse_duel_look(remote_model) : std::nullopt;
                    // Submitted frames outlive snapshot-ring entries. Use canonical static agent IDs.
                    const auto dm_agent = dm_look ? std::ranges::find_if(duel_agents, [&](const DuelAgentInfo& entry) {
                        return dm_look->agent == entry.id;
                    }) : duel_agents.end();
                    if (is_duel) frame.duel_look_storage[1] = online->duel_look_storage(true);
                    const std::string_view remote_look = actor
                        ? (dm_agent != duel_agents.end() ? std::string_view(dm_agent->id) : std::string_view("vulcan"))
                        : is_duel ? online->duel_body_look(true)
                        : online->agent(true) != av::sim::AgentId::none ? av::sim::agent_name(online->agent(true))
                        : !online->force_default_model() && av::net::is_player_model(remote_model)
                        ? std::string_view("tung") : std::string_view{};
                    av::agents::Instance agent{actor_id, actor ? actor->life : snapshot.duel ? snapshot.duel->round : 0,
                        glm::vec3(p.x, p.y, p.z), agent_yaw, 1.f, float(remote->crouch),
                        remote_look,
                        "stand", {}};
                    if (remote->weapon.slot >= 1 && remote->weapon.slot <= 3) {
                        if (actor) {
                            if (remote->dm_presentation) agent.skin = remote->dm_presentation->skin;
                        } else agent.skin = remote_skins[remote->weapon.slot - 1];
                    }
                    agent.velocity = {float(remote->velocity.x), float(remote->velocity.y),
                                      float(remote->velocity.z)};
                    agent.has_velocity = true;
                    agent.grounded = remote->grounded;
                    agent.gait_time = remote_seconds;
                    agent.snapshot_turn = client.remote_turn(p.id, remote->time);
                    const auto shared_body = client.remote_body(p.id, remote->time);
                    agent.body_older = shared_body.older;
                    agent.body_newer = shared_body.newer;
                    agent.body_fraction = shared_body.fraction;
                    agent.body_carried_live = shared_body.carriedLive;
                    agent.duel_air_time = remote->grounded ? -1.0 : pose.airTime;
                    agent.pitch = static_cast<float>(is_duel ? pose.pitch : remote->pitch);
                    agent.ads = remote->weapon.ads >= 32768;
                    agent.scoped = remote->weapon.zoom > 0;
                    agent.ads_blend = av::agents::snapshot_ads(remote->weapon.ads, remote->weapon.zoom);
                    if (remote_weapon == "melee" || remote_weapon == "knife") {
                        agent.melee_heavy = (remote->weapon.burst & 0x80u) != 0;
                        agent.melee_combo = remote->weapon.burst & 0x7fu;
                    }
                    const double reload_dur = remote->weapon.reload > 0
                        ? online->weapon_reload_seconds(remote_weapon) : 0.;
                    const double equip_dur = remote->weapon.equip > 0
                        ? online->weapon_equip_seconds(remote->weapon.slot, remote_weapon) : 0.;
                    apply_actor_actions(agent, actor_actions(
                        remote->weapon.slot != 0 && remote->weapon.fireAge >= av::net::fireAgeBias
                            ? remote->fireSeconds : -1.,
                        remote->weapon.reload > 0, reload_dur > 0.
                            ? std::max(0., reload_dur - remote->weapon.reload * av::sim::tick_seconds) : -1.,
                        remote->weapon.equip > 0, equip_dur > 0.
                            ? std::max(0., equip_dur - remote->weapon.equip * av::sim::tick_seconds) : -1.));
                    // A Duel has one target, so a confirmed hit means this agent was hit.
                    agent.hit = !actor && presentation && presentation->crosshair.hit;
                    if (is_duel) {
                        const auto& duel = *snapshot.duel;
                        agent.dead = (duel.phase == av::net::DuelPhase::death ||
                                      duel.phase == av::net::DuelPhase::result) &&
                            duel.result.round == duel.round && duel.result.winner == duel.slot + 1;
                    }
                    agent.stock_weapon = remote_weapon;
                    agent.spawn_protected = actor && actor->protectedSpawn;
                    agent.outline_color = static_cast<unsigned>(
                        options.online.highlight.value_or(menus->settings().enemy_highlight));
                    agent.upstream_highlight = options.online.upstream_highlight;
                    if (actor && dm_look && dm_agent != duel_agents.end() && remote_look == "vulcan") {
                        agent.team_tint = dm_look->color;
                        agent.tint_enabled = true;
                    } else if (is_duel) {
                        const bool remote_vulcan = remote_look == "vulcan";
                        if (frame.observing) {
                            const auto look = online->scoreboard_look(snapshot.players[1 - client.seat()].id);
                            agent.team_tint = remote_vulcan ? look.color : -1;
                            agent.tint_enabled = agent.team_tint >= 0;
                        } else {
                            agent.team_tint = remote_vulcan ? enemy_kayo_color : -1;
                            agent.tint_enabled = remote_vulcan && (online->force_default_model() ||
                                (options.online.kayo_tint && menus->settings().kayo_tint));
                        }
                    }
                    if (actor && placed_shapes.empty()) {
                        const auto skulls = online_bodies->place_skulls(remote_body, pose, storage);
                        place_agent_head(agent, skulls, *online_bodies, true);
                    } else {
                        place_agent_head(agent, full_shapes(), *online_bodies);
                    }
                    if (const auto death = online->opponent_death_age(); !actor && death) {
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
            }
        } else {
            frame.weapon = options.weapon_view;
            frame.weapon.buddy_seconds = static_cast<double>(av::monotonic_ns() - session_start) / 1e9;
            frame.weapon.seconds = static_cast<float>(frame.weapon.buddy_seconds);
            if (options.weapon_view.ads > 0 && av::sniper_scope(options.viewmodel)) {
                frame.hud.ads = true;
                frame.hud.scope = options.weapon_view.ads;
                frame.hud.warden_scope = options.viewmodel == L"warden";
                frame.hud.tourdeforce_scope = options.viewmodel == L"tourdeforce";
            }
        }
        if (frame.observing) left_handed = frame.weapon.left_handed;
        frame.weapon.left_handed = left_handed;
        if (av::monotonic_ns() < buy_notice_until) {
            frame.match_title = {MatchTitleKind::buy_refused, std::string(av::sim::buyRefusedNotice)};
        }
        if (buy_timed_ns) {
            const auto now = av::monotonic_ns();
            ++buy_timed_frames;
            buy_timed_gap = std::max(buy_timed_gap, double(now - buy_timed_previous) / 1e6);
            buy_timed_previous = now;
            const bool equipped = drill ? drill->active_weapon() == buy_timed_item
                : waiting_range.active ? waiting_range.session->active_weapon() == buy_timed_item
                : online && loaded_online_weapon == buy_timed_item;
            if (equipped && presentation && (frame.waiting_range_map
                ? waiting_range.slots[presentation->slot].model : slot_viewmodels[presentation->slot])) {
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
            const bool range = bool(frame.waiting_range_map);
            frame.viewmodel = range ? waiting_range.slots[p.slot].model : slot_viewmodels[p.slot];
            active_skin = range ? waiting_range.slots[p.slot].skin.id : slot_skins[p.slot].id;
            frame.viewmodel_weapon = range ? waiting_range.session->slot_weapon(p.slot) : loaded_slot_weapons[p.slot];
            if (frame.observing && frame.viewmodel) frame.requested_viewmodel_skin = observedSkins[p.slot];
            if (menus && !frame.observing && !frame.weapon.is_melee && (drill || online)) {
                const auto key = range ? waiting_range.session->skin_key(p.slot)
                    : online ? online->skin_key(p.slot) : drill->skin_key(p.slot);
                const auto buddy = menus->equipped_buddy(key);
                if (key != buddy_weapon) {
                    buddy_weapon = key;
                    applied_buddy = buddy;
                    buddy_change_waits_for_equip = false;
                } else if (applied_buddy != buddy && !buddy_change_waits_for_equip) {
                    buddy_change_waits_for_equip = collection_weapon_busy();
                    if (!buddy_change_waits_for_equip) applied_buddy = buddy;
                }
                frame.weapon.gun_buddy = applied_buddy;
            }
            if (!frame.observing && !p.viewmodel_override.empty()) {
                const auto id = p.viewmodel_override;
                const auto& held = load_weapon(id, id, id, active_ui_prefs(), false);
                frame.viewmodel = held.model;
                active_skin = held.skin.id;
                frame.viewmodel_weapon = std::string(id);
                frame.weapon.gun_buddy.clear();
            }
            frame.kill_skin = active_skin;
            frame.viewmodel_skin = active_skin;
            frame.hud = p.crosshair;
            armor_points = presentation->hud.armor.value_or(0);
            frame.damage_indicator = p.damage_indicator;
            frame.ingame_hud = std::move(presentation->hud);
            // Bots without an authored look are drawn as their random agent. display_look returns static text for them.
            if (drill && !online) for (auto& agent : frame.agents) {
                if (!agent.look.empty()) continue;
                const auto bot = std::ranges::find(drill->bots(), agent.id, &av::sim::DrillBot::id);
                if (bot != drill->bots().end()) agent.look = drill->display_look(*bot);
            }
            if (menus && drill && !online && !menus->settings().minimap_drill_enemies)
                hide_enemy_markers(frame.ingame_hud.markers);
            if (online && frame.ingame_hud.active && frame.room_ready && frame.observing) {
                const auto& client = online->client();
                const auto watched = client.watching();
                if (watched && watched != client.id() && client.observed_actor() == watched) {
                    SpectatorHud card;
                    const auto& roster = client.roster();
                    if (const auto row = std::ranges::find(roster, watched, &av::net::ArenaRow::session);
                        row != roster.end()) card.player_name = row->name;
                    // The presentation snapshot aliases the watched actor's seat
                    // to the viewer id. Kit + model metadata for that observed
                    // seat are reset on a switch; never borrow viewer cosmetics.
                    const auto kit = client.kits().seats[client.seat()].agent;
                    const std::string_view kit_agent = kit != av::sim::AgentId::none
                        ? av::sim::agent_name(kit) : std::string_view{};
                    std::string model_agent;
                    int model_color = -1;
                    if (client.observed_appearance_valid()) {
                        const auto& skin = client.observed_skins()[av::net::playerModelSlot];
                        if (const auto look = av::net::parse_duel_look(skin);
                            look && (catalog.find_agent(look->agent) || look->agent == "vulcan")) {
                            model_agent = look->agent;
                            model_color = look->color;
                        }
                    }
                    const auto identity = spectator_identity(kit_agent, model_agent, model_color);
                    card.agent_id = identity.agent;
                    card.color = identity.color;
                    card.can_switch = client.in_arena() &&
                        spectator_switch_target(roster, client.id(), watched, 1) != 0;
                    frame.ingame_hud.spectator = std::move(card);
                    // Replace only the legacy spectator banner, not reconnect,
                    // refusal or other server status messages.
                    if (frame.room_status.starts_with("Watching ")) frame.room_status.clear();
                }
            }
            if (drill && !online && menus && menus->selected().type == "practice") {
                frame.ingame_hud.show_round_status = false;
                frame.ingame_hud.hide_round_timer = true;
                frame.ingame_hud.show_scores = false;
            }
            if (drill && !online && practice_preview && practice_preview->points.size() > 1) {
                if (practice_follow_at) {
                    const double elapsed = double(av::monotonic_ns() - practice_follow_at) / 1e9;
                    if (const auto sample = sample_practice_flight(*practice_preview, elapsed)) {
                        const auto over = av::sim::Vec3{0, .6, 0} - sample->direction * 1.1;
                        const auto along_boom = glm::normalize(over);
                        const double boom = glm::length(over);
                        const auto wall = drill->camera_world()->raycast_solid(sample->position, along_boom, boom);
                        const auto eye = sample->position + along_boom * (wall ? std::max(0.0, wall->distance - .1) : boom);
                        const auto aim = sample->position + sample->direction * .3 - eye;
                        frame.map_camera = {{float(eye.x), float(eye.y), float(eye.z)},
                            float(std::atan2(-aim.x, -aim.z)), float(std::atan2(aim.y, std::hypot(aim.x, aim.z))),
                            frame.map_camera.fov_16_9};
                        frame.viewmodel.reset();
                    } else if (elapsed >= practice_preview->seconds) {
                        practice_follow_at = 0;
                    }
                }
                frame.practice_preview = practice_preview;
                if (frame_dump && Menus::lobby_capture_view() == "practice" && !dumped_frames)
                    frame.dump_index = dumped_frames++;
            }
            if (online) {
                frame.blind = presentation->blind;
            }
            const auto name_style = [&](std::uint64_t session, bool self) -> NameGradient {
                if (!menus || !menus->settings().chat.name_colors) return {};
                if (!room_name_styles.empty()) {
                    char key[20];
                    const auto end = std::to_chars(key, key + sizeof key, session).ptr;
                    const auto style = room_name_styles.find(std::string_view(key, end));
                    if (style != room_name_styles.end()) return style->second;
                }
                if (self) return menus->supporter_gradient();
                return session ? quick_opponent_style : NameGradient{};
            };
            if (online) {
                const auto self = online->client().id();
                for (auto& kill : frame.ingame_hud.killfeed) {
                    kill.killer_gradient = name_style(kill.killer_session, kill.killer_session == self);
                    kill.victim_gradient = name_style(kill.victim_session, kill.victim_session == self);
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
                    hud.scoreboard = online->scoreboard_hud(player_ranks);
                } else if (scoreboardMode == ScoreboardMode::arena && online) {
                    const auto& rows = online->client().roster();
                    const auto& snapshot = online->client().latest();
                    const auto self = online->client().id();
                    const auto self_it = std::ranges::find(snapshot.players, self, &av::net::PlayerState::id);
                    const std::size_t seat = self_it != snapshot.players.end()
                        ? static_cast<std::size_t>(self_it - snapshot.players.begin())
                        : static_cast<std::size_t>(online->client().seat() % 2);
                    const auto display_weapon = [](std::string_view id) {
                        return id.empty() ? std::string("-") : scoreboard_weapon_name(id);
                    };
                    const auto own_weapon = [&] {
                        if (waiting_range.active) return display_weapon(waiting_range.session->active_weapon());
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
                    const auto name_of = [&](std::uint64_t session) -> std::string {
                        if (!session) return "-";
                        const auto it = std::ranges::find(rows, session, &av::net::ArenaRow::session);
                        if (it != rows.end() && !it->name.empty()) return it->name;
                        if (session == self) return online->own_label();
                        return std::format("Player {:04X}", session & 0xffff);
                    };
                    ScoreboardHud board;
                    board.mode = ScoreboardMode::arena;
                    board.stat_label = "Wins";
                    ScoreboardTeam team;
                    team.name = "Duels";
                    team.tone = ScoreboardTeamTone::neutral;
                    if (rows.empty()) {
                        const auto look = online->scoreboard_look(self);
                        auto row = make_scoreboard_row(self, online->own_label(), look.agent, look.color,
                            online->client().network_stats().rttMs, player_ranks);
                        row.status = snapshot.duel ? "Practice" : snapshot.arenaWaiting ? "Waiting" : "";
                        row.loadout = own_weapon();
                        row.kills = 0;
                        row.deaths = 0;
                        row.assists = online->scoreboard_assists(self);
                        row.stat = "0";
                        row.self = true;
                        row.tone = ScoreboardTeamTone::ally;
                        row.selected = true;
                        team.rows.push_back(std::move(row));
                    } else {
                        const auto count = static_cast<int>(rows.size());
                        // Network updates between input and presentation can reorder the roster.
                        rosterSelection = scoreboard_selection_index(rows, rosterSession ? rosterSession : self, rosterSelection);
                        rosterStart = std::clamp(rosterStart, rosterSelection - visibleRows + 1, rosterSelection);
                        rosterStart = std::clamp(rosterStart, 0, std::max(0, count - visibleRows));
                        const auto end = std::min(count, rosterStart + visibleRows);
                        for (int i = rosterStart; i < end; ++i) {
                            const auto& source = rows[i];
                            const auto look = online->scoreboard_look(source.session);
                            const auto ping = source.ping ? std::optional<double>(source.ping) : std::nullopt;
                            auto row = make_scoreboard_row(source.session, name_of(source.session),
                                look.agent, look.color, ping, player_ranks);
                            row.status = online->client().arena_afk(source.session) ? "AFK"
                                : source.partner == self ? "Paired" : source.challenge == self ? "Challenged you" :
                                source.spectator ? "Spectating" : source.opponent ? "Playing" : source.watching ? "Watching" :
                                source.session == self && snapshot.duel ? "Practice" : "Waiting";
                            row.loadout = source.session == self ? own_weapon()
                                : !source.weapon.empty() ? display_weapon(source.weapon)
                                : source.opponent == self ? remote_weapon() : std::string("-");
                            row.tone = free_for_all_scoreboard_tone(source.session == self);
                            row.kills = static_cast<int>(source.kills);
                            row.deaths = static_cast<int>(source.deaths);
                            row.assists = online->scoreboard_assists(source.session);
                            row.stat = std::to_string(source.wins);
                            row.self = source.session == self;
                            row.selected = i == rosterSelection;
                            team.rows.push_back(std::move(row));
                        }
                    }
                    board.teams.push_back(std::move(team));
                    if (online->abilities_enabled()) {
                        std::string next;
                        for (unsigned id = 1; id <= 9; ++id) {
                            if (!(online->allowed_agents() & (1u << id))) continue;
                            const auto agent = static_cast<av::sim::AgentId>(id);
                            if (av::sim::agent_name(agent).empty()) continue;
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
                    std::string footer = "Middle click for cursor    Right click a player to duel";
                    if (std::ranges::any_of(rows, [self](const auto& row) {
                        return row.opponent && row.session != self && row.opponent != self;
                    })) footer += "    Enter  Watch";
                    if (snapshot.arenaWaiting) footer += "    P  Bot practice    F  Free roam";
                    footer += std::format("    H  Crosshair: {}", follow_crosshair ? "Player" : "Mine");
                    board.footer = std::move(footer);
                    hud.scoreboard = std::move(board);
                }
                for (auto& team : hud.scoreboard.teams) for (auto& row : team.rows)
                    row.name_gradient = name_style(row.session, row.self);
                hud.scoreboard.hits = scoreboardMenu.hits;
                POINT pointer{};
                if (hud.scoreboard.hits && GetCursorPos(&pointer) && ScreenToClient(window.handle(), &pointer))
                    hud.scoreboard.pointer = ScoreboardPointer::Point{static_cast<int>(pointer.x),
                                                                      static_cast<int>(pointer.y)};
                if (testScoreboard && !hud.scoreboard.empty()) {
                    if (const char* role = std::getenv("AIMVAL_TEST_SCOREBOARD_MENU")) {
                        auto& popup = frame.player_menu;
                        popup.name = "Player";
                        popup.rows = ScoreboardMenu::actions(moderation_staff(nlohmann::json{{"role", role}}), false);
                        popup.hover = 0;
                        const auto extent = renderer.extent();
                        popup.x = int(extent.width) / 2 - popup.width / 2;
                        popup.y = std::max(0, (int(extent.height) - (int(popup.rows.size()) + 1) * popup.height) / 2);
                    }
                }
            }
            if ((drill && !drill->result().complete) || (online && frame.room_ready && !p.combat_report))
                frame.ingame_hud.shot_graph_mode = menus->settings().shot_graph;
            if (drill && !online && !drill->result().complete)
                frame.ingame_hud.movement_hud = menus->settings().movement_hud;
            frame.ingame_hud.minimap_rotates = menus->settings().minimap_rotates;
            if (online || (drill && !viewing)) {
                const auto now = std::chrono::steady_clock::now();
                fill_ingame_chat(frame.ingame_hud, chat_round_live, now);
            }
            // The HUD projection uses 1.5 at the default 0.9 setting.
            frame.ingame_hud.minimap_zoom = menus->settings().minimap_zoom / .6f;
            frame.ingame_hud.minimap_centered = menus->settings().minimap_centered;
            // Buff_Concuss_Base (source MinimapBlinded) affects the caught
            // viewer, not the caster who owns the Hush projectile.
            const bool concussed_viewer = online
                ? (!frame.observing || online->client().watching()) &&
                    online->client().viewed_hush_concussed()
                : drill && drill->round().abilities().hushConcussed;
            frame.ingame_hud.blinded = frame.blind.active(frame.drill_seconds) || concussed_viewer;
            frame.ingame_hud.minimap_size = menus->settings().minimap_size;
            frame.ingame_hud.minimap_cones = menus->settings().minimap_vision_cones;
            if (frame.ingame_hud.active && frame.ingame_hud.minimap_cones &&
                supports_minimap(frame.ingame_hud.map_id) && !frame.ingame_hud.dead && !frame.ingame_hud.blinded) {
                const auto* world = frame.waiting_range_map && frame.map_geometry->solid
                    ? &*frame.map_geometry->solid
                    : online ? online->camera_world() : drill ? drill->camera_world() : nullptr;
                if (world) {
                    const auto& h = frame.ingame_hud;
                    const av::sim::Vec3 eye{h.player_x, frame.map_camera.eye[1], h.player_z};
                    if (!minimap_cache || !minimap_cache->matches(*world, eye, h.player_yaw))
                        minimap_cache.emplace(*world, eye, h.player_yaw);
                    frame.ingame_hud.minimap_reach = minimap_cache->reach;
                }
            }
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
                const auto predicted = p.effects->predicted_sparks();
                if (!predicted.empty()) {
                    auto& visual = frame.predicted_sparks.emplace();
                    std::copy(predicted.begin(), predicted.end(), visual.entries.begin());
                    visual.count = predicted.size();
                }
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
        if (presentation && presentation->death_age && (!frame.observing || frame.room_ready)
        ) {
            const auto age = *presentation->death_age;
            const auto observed = frame.observing && online
                ? online->observed_presentation(online->alpha()) : std::nullopt;
            const auto now_ns = av::monotonic_ns();
            const bool started = !death_camera || age < last_death_age;
            if (started) {
                death_camera = frame.map_camera;
                if (observed) {
                    const auto& feet = observed_presentation::sample(*observed).player.movement.position;
                    death_feet = {float(feet.x), float(feet.y), float(feet.z)};
                } else {
                    death_feet = online ? online->local_feet()
                        : drill ? drill->local_feet()
                    : std::array<float, 3>{frame.map_camera.eye[0],
                                           frame.map_camera.eye[1] - 1.52f,
                                           frame.map_camera.eye[2]};
                }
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

            const double path_age = online && !observed
                ? (online->is_death_paused() ? age : age + online->alpha() * av::sim::tick_seconds)
                : age;

            if (!frame.observing) {
                av::InputSample look_sample = game_input;
                const auto test_dx = look_sample.dx;
                const auto test_dy = look_sample.dy;
                if (options.death_shot && allow_game_input && !started) {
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
            }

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
            } else if (observed || allowed <= allowed_smoothed) {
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
                if (online_duel) frame.duel_look_storage[0] = online->duel_look_storage();
                const std::string_view own_death_look = online_duel ? online->duel_body_look()
                    : drill && drill->round().abilities().agent != av::sim::AgentId::none
                    ? av::sim::agent_name(drill->round().abilities().agent) : std::string_view("vulcan");
                const bool own_is_vulcan = own_death_look == "vulcan";
                const int own_tint = own_is_vulcan
                    ? (online_duel ? frame.weapon.team_tint
                        : (menus ? menus->settings().duel_color
                                 : options.online.kayo_color.value_or(0)))
                    : -1;
                const bool own_tint_enabled = own_is_vulcan && (online_duel ? frame.weapon.tint_enabled
                    : (options.online.kayo_tint && (!menus || menus->settings().kayo_tint)));
                av::agents::Instance own{
                    0xFFFFFFF0u,
                    death_born,
                    glm::vec3(death_feet[0], death_feet[1], death_feet[2]),
                    static_cast<float>(death_camera->yaw + std::numbers::pi),
                    1.f,
                    0.f,
                    own_death_look,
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
                    const auto& duel = observed ? observed_presentation::sample(*observed).duel
                        : *online->client().latest().duel;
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
        } else {
            death_camera.reset();
            death_feet = {};
            death_look = {};
            allowed_smoothed = std::numeric_limits<float>::infinity();
            last_death_age = 0;
            last_death_frame_ns = 0;
        }
        if (presentation) frame.fade = static_cast<float>(presentation->fade);
        if (drill) {
            const double alpha = drill->alpha();
            const auto& cloud = frame.abilities.cloudburst;
            const auto& cloud_rules = drill->round().cloudburst_rules();
            const auto cloud_tick = frame.drill_tick;
            frame.jett_tick = cloud_tick;
            frame.neon_tick = cloud_tick;
            auto& neon = frame.neon_world[0] = neon_input(drill->round().abilities(), drill->round().player());
            if (neon.active) {
                neon.gear_at = frame.abilities.highGearAt;
                neon.slide_at = frame.abilities.slideAt;
                neon.slide_direction = glm::dvec2{frame.abilities.slideDirX, frame.abilities.slideDirZ};
            }
            frame.reyna_source_tick = cloud_tick;
            frame.raze_source_tick = cloud_tick;
            if (frame.abilities.agent == av::sim::AgentId::raze) {
                const auto& state = frame.abilities.raze;
                auto& world = frame.raze_world[0];
                world.active = true;
                world.satchel = state.satchel;
                world.rocket = state.rocket;
                world.satchel_blast = state.satchelBoom;
                world.satchel_blast_at = state.satchelBoomTick;
                world.armed_blast = state.satchelBoomArmed;
                world.rocket_blast = state.rocketBoom;
                world.rocket_blast_at = state.rocketBoomTick;
                if (!state.launches.empty()) {
                    world.launch = state.launches.back();
                    if (cloud_tick - world.launch->at < 8) { // a slow frame spans several ticks
                        const auto& player = drill->round().player();
                        const auto& capsule = drill->movement().capsule();
                        world.launch_origin = player.position + av::sim::Vec3{
                            0, capsule.half_height(player.crouchAmount), 0};
                    }
                }
            }
            frame.iso_tick = cloud_tick;
            if (frame.abilities.agent == av::sim::AgentId::iso) {
                const auto& iso = frame.abilities.iso;
                const auto& player = drill->round().player();
                frame.iso_actors.push_back({.id = (std::numeric_limits<unsigned>::max)(),
                    .feet = player.position, .yaw = player.view.yaw,
                    .focusAt = iso.focusAt, .focusUntil = iso.focusUntil,
                    .shieldAt = iso.shieldAt, .breakAt = iso.breakAt,
                    .castAt = iso.castUntil > cloud_tick ? iso.focusAt : -1,
                    .local = true, .alive = !drill->result().playerDied, .shield = iso.shield});
            }
            for (const auto& bot : drill->bots()) {
                if (bot.alive && (bot.isoShield || bot.isoShieldBreakTick)) {
                    const auto pose = drill->bot_draw_pose(bot, alpha);
                    const auto breakAt = bot.isoShieldBreakTick
                        ? static_cast<std::int64_t>(bot.isoShieldBreakTick) : -1;
                    frame.iso_actors.push_back({.id = bot.id, .feet = pose.position,
                        .yaw = pose.yaw + std::numbers::pi, .breakAt = breakAt,
                        .shield = bot.isoShield});
                }
            }
            if (frame.abilities.agent == av::sim::AgentId::reyna) {
                const auto& state = frame.abilities.reyna;
                auto& world = frame.reyna_world[0];
                world.active = true;
                load_reyna_rules();
                world.orbs = state.orbs;
                world.charges = state.charges;
                world.devour = state.devourAt;
                world.devour_until = state.healUntil;
                world.heal_point = state.healPoint;
                world.dismiss = state.dismissAt;
                world.dismiss_until = state.dismissUntil;
                const auto& player = drill->round().player();
                world.feet = player.position;
                world.center = player.position + av::sim::Vec3{
                    0, drill->movement().capsule().half_height(player.crouchAmount), 0};
            }
            frame.clouds.clear();
            if (cloud.phase == 2) {
                const double age = (cloud_tick - cloud.since + alpha) * av::sim::tick_seconds;
                const auto f = av::map_forward(frame.map_camera.yaw, frame.map_camera.pitch);
                const av::sim::Vec3 forward{f[0], f[1], f[2]};
                const auto right = glm::normalize(glm::cross(forward, av::sim::Vec3{0, 1, 0}));
                const auto up = glm::cross(right, forward);
                const auto offset = (right * -.28 + up * -.22) * std::max(0.0, 1 - age / .2);
                CloudburstVisual orb;
                orb.position = cloud.position + cloud.velocity * (alpha * av::sim::tick_seconds) + offset;
                orb.radius = .12;
                orb.age = age;
                orb.ball = orb.jett = true;
                frame.clouds.push_back(orb);
                frame.jett_clouds.push_back({.position = orb.position, .velocity = cloud.velocity,
                                             .born = cloud.since, .flying = true});
            }
            for (const auto& zone : cloud.zones) {
                const auto age = cloud_tick - zone.bornTick;
                if (zone.bornTick < 0) continue;
                frame.jett_clouds.push_back({.position = zone.position, .born = zone.bornTick,
                                             .life = cloud_rules.lifeTicks, .warning = cloud_rules.telegraphTicks});
                if (age < 0 || age >= cloud_rules.lifeTicks) continue;
                // The cloud holds its size for its whole life. It only closes afterwards, as in Duels.
                const auto scale = av::sim::cloudburst_curve_scale(
                    cloud_rules, cloud_rules.expandTicks > 0 ? double(age) / cloud_rules.expandTicks : 1, 0);
                if (scale <= .002) continue;
                const double seconds = age * av::sim::tick_seconds;
                const double tele = (age - (cloud_rules.lifeTicks - cloud_rules.telegraphTicks))
                    * av::sim::tick_seconds;
                CloudburstVisual visual;
                visual.position = zone.position;
                visual.radius = cloud_rules.radius * scale;
                visual.age = seconds;
                visual.telegraph = tele > 0 ? .5 + .5 * std::sin(tele * 26) : 0;
                visual.jett = true;
                frame.clouds.push_back(visual);
            }
        }
        {
            const av::sim::CollisionWorld* rope_world = nullptr;
            const av::sim::PlayerState* local_player = nullptr;
            if (drill) {
                rope_world = &drill->collision();
                local_player = &drill->round().player();
            } else if (online && online->terrain() && !frame.waiting_range_map) {
                rope_world = &online->terrain()->collision;
                local_player = &online->client().predicted().movement;
            }
            const double rope_seconds = drill ? frame.drill_seconds
                : online ? online->seconds() : 0.0;
            const bool riding = local_player && local_player->ropeIndex >= 0;
            if (riding && rope_world && frame.map_geometry && !frame.observing &&
                !frame.death_age && !free_camera) {
                const auto ropes = rope_world->ropes();
                const auto index = static_cast<std::size_t>(local_player->ropeIndex);
                if (index < ropes.size() && ropes[index].bend) {
                    const auto& rope = ropes[index];
                    const auto& camera = frame.map_camera;
                    const auto f = av::map_forward(camera.yaw, camera.pitch);
                    const av::sim::Vec3 forward{f[0], f[1], f[2]};
                    const av::sim::Vec3 right{std::cos(camera.yaw), 0, -std::sin(camera.yaw)};
                    const auto up = glm::cross(right, forward);
                    const auto& offset = rope.bend->offset;
                    const av::sim::Vec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
                    const auto hand = eye + right * offset.x + up * offset.y + forward * offset.z;
                    const auto bend = deform_rope(rope, hand, local_player->ropeTicks * av::sim::tick_seconds);
                    if (bend.radius > 0) {
                        frame.map_geometry->doors.push_back({
                            .id = rope.bend->mesh,
                            .center = {float(bend.center.x), float(bend.center.y), float(bend.center.z)},
                            .bend_radius = float(bend.radius),
                            .bend_displacement = {float(bend.displacement.x), float(bend.displacement.y),
                                                  float(bend.displacement.z)},
                        });
                    }
                }
            }
            if (sought) {
                rope_attached_audio = riding;
                rope_audio_seconds = rope_seconds;
                rope_slide_audio = 0;
            }
            const auto rope_surface = [&] {
                return rope_world ? rope_world->step_surface(local_player->position)
                                  : av::unknown_step_surface;
            };
            if (audio && local_player && riding != rope_attached_audio) {
                if (riding) audio->rope_attach(local_player->position);
                else audio->rope_detach(local_player->position, true, {}, rope_surface());
            }
            rope_attached_audio = riding;
            if (audio && local_player) {
                const double delta = std::clamp(rope_seconds - rope_audio_seconds, 0.0, .1);
                rope_audio_seconds = rope_seconds;
                const double speed = std::abs(local_player->ropeSpeed);
                if (riding && speed > .15) {
                    rope_slide_audio += delta;
                    if (rope_slide_audio >= std::clamp(2.2 / speed, .09, .6)) {
                        audio->rope_slide(local_player->position, true, {}, rope_surface());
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
                const auto* doors = drill ? &drill->map_doors() : online ? &online->map_doors() : nullptr;
                auto& action = frame.ingame_hud.use_action;
                if (hint.available) {
                    action = !hint.attached ? "ATTACH" : hint.canDetach ? "DETACH" : "";
                } else if (doors && !riding && !frame.observing && !frame.death_age &&
                           doors->switch_in_reach(local_player->position,
                               drill ? drill->camera_world() : online->camera_world())) {
                    action = "TOGGLE DOOR";
                }
                if (!action.empty()) frame.ingame_hud.use_key = use_prompt_key(menus->settings().binds);
            }
        }
        if (audio && (drill || online || free_camera) && !frame.waiting_range_map) {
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
        if (!frame.crosshair_profile) {
            refresh_crosshair_profile(player_crosshair,
                menus && (online || drill) ? player.crosshair : profile);
            frame.crosshair_profile = player_crosshair;
        }
        frame.trace.record(FrameStep::fire);
        if (fired) {
            marker(frame, FrameStep::trigger_flash, LatencyMarker::trigger_flash);
        }
        marker(frame, FrameStep::simulation_end, LatencyMarker::simulation_end);
#ifdef AIMVAL_FRAME_WARP
        if (!render_thread && options.capture && allow_capture && allow_game_input &&
            !movement_overlay && !restore_movement && !options.play_test &&
            !options.switch_test && !options.perf_sweep && player_settings().frame_warp &&
            std::abs(frame.map_camera.fov_16_9 - settings.fov_16_9) < 0.01) {
            const auto& aim = player_settings();
            auto sensitivity = settings.sens;
            if (drill) sensitivity = aim.sensitivity * drill->look_zoom(aim);
            if (online) sensitivity = aim.sensitivity * online->look_zoom(aim);
            frame.frame_warp_sensitivity = settings.yaw_per_count * sensitivity;
            frame.frame_warp_invert = (drill || online) && aim.invert_mouse_y;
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
        if (!match_collection_capture.empty() && captured) break;
        if (death_captured && !options.play_test) break;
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
                const bool practice = menus->selected().type == "practice";
                show_results(*presentation->result);
                // options.capture is mouse capture, which every real game has on.
                // Hosted Duels and lobbies are only serviced in the menus, so stay there for them.
                if (!practice && !online && !menus->quick_host && !menus->connecting && !connecting.valid() &&
                    menus->party_state.is_null() && !options.menu_flow && (!options.play_test || restart_test) &&
                    !options.smoke && !options.menu_capture && !duel_smoke && !solo &&
                    drill && !drill->playback_active()) {
                    pending_auto_restart = menus->should_auto_restart(presentation->result->stats.playerDied);
                }
                if (restart_test) {
                    if (!record_saved) throw std::runtime_error("Auto restart test record was not saved");
                    if (retry_started) break;
                    restart_test_results_at = av::monotonic_ns();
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
    // Render worker has flushed; this is a single last-HUD-draw sample, not an aggregate.
    if (ingame_hud) {
        const auto& hud_work = ingame_hud->last_work_stats();
        report["hud_work_last_draw"] = {
            {"sprite_instances", hud_work.sprite_instances}, {"sprite_runs", hud_work.sprite_runs},
            {"sprite_uploads", hud_work.sprite_uploads}, {"sprite_upload_reuses", hud_work.sprite_upload_reuses},
            {"sprite_draws", hud_work.sprite_draws}, {"minimap_uploads", hud_work.minimap_uploads},
            {"minimap_upload_reuses", hud_work.minimap_upload_reuses}, {"label_formats", hud_work.label_formats},
            {"label_measures", hud_work.label_measures}, {"label_hits", hud_work.label_hits}
        };
    }
    if (!practice_skin_test.is_null()) report["practice_skin_test"] = std::move(practice_skin_test);
    if (watch_test) {
        if (!watch_report.contains("played")) throw std::runtime_error("Watch did not reach the end of the recording");
        report["watch"] = std::move(watch_report);
    }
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
            {"incomplete", pass_profiler->incomplete_frames()},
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
    report["drill_render_pose_work"] = {
        {"compact_enabled", compact_drill_render_shapes},
        {"rig_full_evaluations", drill_render_pose_counts[0]},
        {"rig_skull_evaluations", drill_render_pose_counts[1]},
        {"rig_skipped_evaluations", drill_render_pose_counts[2]},
        {"analytical_shape_placements_avoided", drill_render_shapes_avoided}
    };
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
