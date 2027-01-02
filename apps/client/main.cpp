#include "client.hpp"
#include "player_screens.hpp"
#include "av/render/scene_target.hpp"
#include "map_offscreen.hpp"
#include "smoke_capture.hpp"
#include "startup_files.hpp"

#include "av/core/buddies.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "player_data.hpp"
#include "migration.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>

#ifdef _WIN32
// Ask NVIDIA Optimus and AMD switchable-graphics drivers to select the dedicated GPU.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace aimval {
namespace {

unsigned number(std::wstring_view value)
{
    if (value.empty() || !std::ranges::all_of(value, [](wchar_t c) {
        return c >= L'0' && c <= L'9';
    })) {
        throw std::runtime_error("Expected an unsigned number");
    }
    return static_cast<unsigned>(std::stoul(std::wstring(value)));
}

float real(std::wstring_view value)
{
    const std::wstring text(value);
    std::size_t used{};
    const float result = std::stof(text, &used);
    if (used != text.size() || !std::isfinite(result)) {
        throw std::runtime_error("Expected a number");
    }
    return result;
}

Options parse(int argc, wchar_t** argv)
{
    Options result;
    bool view_seconds_set = false;
    std::wstring menu_screen_name;
    std::optional<std::array<int, 2>> menu_size;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view flag = argv[i];
        const auto arg = [&]() -> std::wstring_view {
            if (++i >= argc) {
                throw std::runtime_error("Missing command line value");
            }
            return argv[i];
        };

        if (flag == L"--join") {
            const auto code = arg();
            if (code.size() != 6 || code.find_first_not_of(
                L"23456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghjklmnpqrstuvwxyz") != code.npos) {
                throw std::runtime_error("Invalid room code");
            }
            result.join_code.emplace();
            for (const auto character : code) result.join_code->push_back(static_cast<char>(character));
        } else if (flag == L"--duel-preview") {
            result.duel_preview = std::filesystem::path(arg());
        } else if (flag == L"--movement-ruleset") {
            const auto value = arg();
            if (value != L"valorant" && value != L"upstream") {
                throw std::runtime_error("--movement-ruleset must be valorant or upstream");
            }
            result.movement_ruleset = std::string(value.begin(), value.end());
        } else if (OnlineLaunch::accepts(flag)) {
            result.online.set(flag, arg());
        } else if (flag == L"--shot" || flag == L"--bench" || flag == L"--verify-pvs" ||
            flag == L"--free-camera") {
            if (result.map_mode != MapMode::none) {
                throw std::runtime_error("Choose one map mode");
            }
            result.map_mode = flag == L"--shot" ? MapMode::shot :
                flag == L"--bench" ? MapMode::bench :
                flag == L"--verify-pvs" ? MapMode::verify_pvs : MapMode::free_camera;
            result.map = arg();
            if (result.map_mode == MapMode::shot) {
                result.pose = number(arg());
            }
        } else if (flag == L"--hold-bench-poses") {
            result.hold_bench_poses = true;
        } else if (flag == L"--deathmatch-barrier-test") {
            const auto x = real(arg()), z = real(arg()), radius = real(arg());
            result.deathmatch_barrier_test = av::net::make_deathmatch_boundary(1, x, z, radius);
            if (!result.deathmatch_barrier_test)
                throw std::runtime_error("--deathmatch-barrier-test expects a center X, center Z and positive radius in meters");
        } else if (flag == L"--deathmatch-wall-test") {
            const av::net::DeathmatchWall wall{real(arg()), real(arg()), real(arg()), real(arg()), real(arg()), real(arg())};
            const auto standing = number(arg());
            if (!wall.valid() || standing > 1)
                throw std::runtime_error("--deathmatch-wall-test expects ax az bx bz y height and standing (0 or 1)");
            result.deathmatch_wall_test = av::net::DeathmatchWallState{1, 1, static_cast<std::uint64_t>(standing),
                std::make_shared<const std::vector<av::net::DeathmatchWall>>(std::initializer_list{wall})};
        } else if (flag == L"--turn-check") {
            result.turn_check = true;
        } else if (flag == L"--pvs-eyes") {
            const auto value = number(arg());
            if (value < 8 || value > 2000) {
                throw std::runtime_error("--pvs-eyes must be between 8 and 2000");
            }
            result.pvs_eyes = value;
        } else if (flag == L"--viewmodel") {
            result.viewmodel = arg();
            if (result.viewmodel.empty()) {
                throw std::runtime_error("Expected a viewmodel id");
            }
        } else if (flag == L"--gun-buddy") {
            const auto id = arg();
            const auto buddy = std::ranges::find_if(av::buddies, [&](const auto& entry) {
                return entry.has_model() && std::ranges::equal(id, entry.id);
            });
            if (buddy == av::buddies.end()) throw std::runtime_error("Unknown or unavailable --gun-buddy id");
            result.weapon_view.gun_buddy = buddy->id;
        } else if (flag == L"--state") {
            result.viewmodel_state = arg();
        } else if (flag == L"--view-seconds") {
            // Dev aid for captures: the viewmodel clock, so looping idle motion can be sampled.
            result.weapon_view.seconds = real(arg());
            view_seconds_set = true;
        } else if (flag == L"--arms-agent") {
            const auto agent = arg();
            if (agent.empty() || agent.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-") != agent.npos) {
                throw std::runtime_error("--arms-agent requires a valid agent ID");
            }
            result.weapon_view.arms_agent.assign(agent.begin(), agent.end());
        } else if (flag == L"--viewmodel-fov") {
            result.weapon_view.fov_horizontal = real(arg());
            if (result.weapon_view.fov_horizontal < 10 ||
                result.weapon_view.fov_horizontal > 170) {
                throw std::runtime_error("--viewmodel-fov must be between 10 and 170");
            }
        } else if (flag == L"--left-hand") {
            result.weapon_view.left_handed = true;
        } else if (flag == L"--crosshair") {
            result.crosshair = std::filesystem::path(arg());
        } else if (flag == L"--auto-walk") {
            const std::wstring direction(arg());
            Options::AutoWalk walk;
            if (direction == L"forward") walk.forward = 1;
            else if (direction == L"back") walk.forward = -1;
            else if (direction == L"left") walk.strafe = -1;
            else if (direction == L"right") walk.strafe = 1;
            else throw std::runtime_error("--auto-walk must be forward, back, left or right");
            walk.seconds = real(arg());
            if (walk.seconds <= 0 || walk.seconds > 60) {
                throw std::runtime_error("--auto-walk seconds must be between 0 and 60");
            }
            if (result.auto_walk) walk.view = result.auto_walk->view;
            result.auto_walk = walk;
        } else if (flag == L"--auto-fire") {
            result.auto_fire = true;
        } else if (flag == L"--auto-walk-view") {
            const double yaw = real(arg());
            const double pitch = real(arg());
            if (!result.auto_walk) result.auto_walk.emplace();
            result.auto_walk->view = std::array{yaw, pitch};
        } else if (flag == L"--sequence") {
            result.sequence = std::filesystem::path(arg());
        } else if (flag == L"--agent-shot") {
            result.agent_shot = std::filesystem::path(arg());
        } else if (flag == L"--eye") {
            result.eye = std::array<float, 3>{real(arg()), real(arg()), real(arg())};
        } else if (flag == L"--yaw") {
            result.yaw_degrees = real(arg());
        } else if (flag == L"--pitch") {
            result.pitch_degrees = real(arg());
        } else if (flag == L"--out") {
            result.output = std::filesystem::path(arg());
        } else if (flag == L"--death-shot") {
            result.death_shot = std::filesystem::path(arg());
        } else if (flag == L"--smoke-vfx-capture") {
            result.smoke_vfx_capture = std::filesystem::path(arg());
        } else if (flag == L"--aa") {
            const auto value = arg();
            if (value == L"none") result.anti_aliasing = 0;
            else if (value == L"fxaa") result.anti_aliasing = 1;
            else if (value == L"msaa2") result.anti_aliasing = 2;
            else if (value == L"msaa4") result.anti_aliasing = 3;
            else throw std::runtime_error("--aa must be none, fxaa, msaa2 or msaa4");
            result.map_video.samples = av::aa_samples(*result.anti_aliasing);
        } else if (flag == L"--af") {
            const auto value = number(arg());
            if (!av::valid_anisotropy(value)) throw std::runtime_error("--af must be 1, 2, 4, 8 or 16");
            result.map_video.anisotropy = value;
        } else if (flag == L"--valorant-lighting") {
            result.map_video.valorant_lighting = true;
        } else if (flag == L"--no-kayo-tint") {
            result.online.kayo_tint = false;
        } else if (flag == L"--kayo-arms" || flag == L"--no-kayo-arms") {
            result.kayo_arms = flag == L"--kayo-arms";
        } else if (flag == L"--upstream-highlight") {
            result.online.upstream_highlight = true;
        } else if (flag == L"--no-skybox") {
            result.map_video.skybox = false;
        } else if (flag == L"--msaa") {
            result.map_video.samples = number(arg());
            if (result.map_video.samples != 1 && result.map_video.samples != 2 &&
                result.map_video.samples != 4 && result.map_video.samples != 8) {
                throw std::runtime_error("--msaa must be 1, 2, 4 or 8");
            }
        } else if (flag == L"--render-scale") {
            const auto value = std::wstring(arg());
            std::size_t used{};
            result.map_video.scale = std::stof(value, &used);
            if (used != value.size() || !std::isfinite(result.map_video.scale) ||
                result.map_video.scale < .25f || result.map_video.scale > 2) {
                throw std::runtime_error("--render-scale must be between 0.25 and 2");
            }
        } else if (flag == L"--no-pvs") {
            result.pvs = false;
        } else if (flag == L"--no-shadows") {
            result.map_video.shadows = false;
        } else if (flag == L"--no-shadow-cascades") {
            result.map_video.shadow_cascades = false;
        } else if (flag == L"--no-far-shadow-cache") {
            result.map_video.cache_far_shadow = false;
        } else if (flag == L"--film-curve") {
            result.map_video.film_curve = true;
        } else if (flag == L"--no-ssao") {
            result.map_video.ssao = false;
        } else if (flag == L"--no-map-vfx") {
            result.map_video.map_vfx = false;
        } else if (flag == L"--map-seconds") {
            const auto value = real(arg());
            if (!std::isfinite(value) || value < 0 || value > 3600) {
                throw std::runtime_error("--map-seconds must be between 0 and 3600");
            }
            result.map_video.vfx_seconds = value;
        } else if (flag == L"--shot-size") {
            const auto value = arg();
            const auto x = value.find(L'x');
            if (x == value.npos) throw std::runtime_error("--shot-size expects WIDTHxHEIGHT");
            const auto width = number(value.substr(0, x));
            const auto height = number(value.substr(x + 1));
            if (width < 640 || width > 7680 || height < 480 || height > 4320) {
                throw std::runtime_error("--shot-size is outside the supported capture range");
            }
            result.shot_size = std::array{static_cast<unsigned>(width),
                                          static_cast<unsigned>(height)};
        } else if (flag == L"--agent-shadows") {
            const auto value = arg();
            if (value == L"off") result.agent_shadows = av::AgentShadowMode::off;
            else if (value == L"blob" || value == L"capsules") result.agent_shadows = av::AgentShadowMode::blob;
            else throw std::runtime_error("--agent-shadows must be off or blob");
        } else if (flag == L"--d3d-debug") {
            result.d3d_debug = true;
        } else if (flag == L"--menu-flow") {
            result.menu_flow = true;
        } else if (flag == L"--rml-ui") {
            result.rml_ui = true;
        } else if (flag == L"--imgui-ui") {
            result.rml_ui = false;
        } else if (flag == L"--play-test") {
            result.play_test = std::filesystem::path(arg()).string();
        } else if (flag == L"--play-test-fixed-step") {
            result.play_test_fixed_step = true;
        } else if (flag == L"--dump") {
            result.pvs_dump = true;
        } else if (flag == L"--perf-idle") {
            result.perf_idle = true;
        } else if (flag == L"--perf-sweep") {
            result.perf_sweep = true;
        } else if (flag == L"--profile-passes") {
            result.profile_passes = true;
        } else if (flag == L"--walk-log") {
            result.walk_log = std::filesystem::path(arg());
        } else if (flag == L"--switch-test") {
            result.switch_test = true;
        } else if (flag == L"--lang") {
            result.language = std::filesystem::path(arg()).string();
        } else if (flag == L"--menu-screen") {
            const auto value = arg();
            menu_screen_name = std::wstring(value);
            if (value.starts_with(L"welcome-") || value == L"supporter-picker" || value == L"supporter-locked" ||
                value == L"supporter-chat" || value == L"supporter-scoreboard") {
                result.menu_capture = Screen::drills;
            } else if (value == L"drills" || value == L"lobby") {
                result.menu_capture = Screen::drills;
            } else if (value == L"lobby-picker" || value == L"lobby-stats" || value == L"lobby-weapon" ||
                       value == L"lobby-board" || value == L"lobby-board-full" ||
                       value == L"home" || value == L"practice" || value == L"lobby-home" || value == L"lobby-minimized" ||
                       value == L"playlists" || value == L"playlist-edit" || value == L"updates") {
                result.menu_capture = Screen::drills;
                result.rml_ui = true;
            } else if (value == L"account-modal" || value == L"account-card" ||
                       value == L"account-panel" || value == L"account-duels-signed-out") {
                result.menu_capture = Screen::drills;
                result.rml_ui = true;
            } else if (value == L"openvaim-import") {
                result.menu_capture = Screen::settings;
                result.rml_ui = true;
            } else if (value == L"settings" || value == L"sens" || value == L"sensitivity" ||
                       value == L"crosshair" || value == L"keybinds" || value == L"video" ||
                       value == L"audio" || value == L"language" || value == L"appearance" || value == L"import" ||
                       value == L"import-preview" || value == L"pause-match-settings" || value == L"pause-local-settings") {
                result.menu_capture = Screen::settings;
            } else if (value == L"collection" || value == L"practice-collection" || value == L"buddies-anonymous" || value == L"buddies-locked" || value == L"buddies-earned") {
                result.menu_capture = Screen::collection;
            } else if (value == L"calibration" || value == L"calibration-dashboard" ||
                       value == L"calibration-setup" || value == L"calibration-gameplay" ||
                       value == L"calibration-recovery") {
                result.menu_capture = Screen::calibration;
                result.rml_ui = true;
            } else if (value == L"creator" || value == L"creator-detailed" || value == L"workshop" ||
                       value == L"workshop-week" || value == L"workshop-scores" || value == L"workshop-ranked" ||
                       value == L"workshop-anonymous" || value == L"workshop-publish") {
                result.menu_capture = Screen::creator;
            } else if (value == L"online") {
                result.menu_capture = Screen::online;
            } else if (value == L"servers" || value == L"standings" || value == L"profile") {
                result.menu_capture = Screen::servers;
            } else if (value == L"duel-setups") {
                result.menu_capture = Screen::duel_setups;
                result.rml_ui = true;
            } else if (value == L"agent-picker" || value == L"agent_picker") {
                result.menu_capture = Screen::agent_picker;
            } else if (value == L"server-agent-picker") {
                result.menu_capture = Screen::server_agent_picker;
                result.rml_ui = true;
            } else if (value == L"pause" || value == L"practice-pause") {
                result.menu_capture = Screen::pause;
            } else if (value == L"match-overlay" || value == L"overlay" || value == L"pause-match-local" ||
                       value == L"pause-match-host" || value == L"pause-match-guest" ||
                       value == L"pause-match-online" || value == L"pause-host-map-picker") {
                result.menu_capture = Screen::match_overlay;
                result.rml_ui = true;
            } else if (value == L"results") {
                result.menu_capture = Screen::results;
            } else if (value == L"playlist-result" || value == L"replay") {
                result.menu_capture = Screen::results;
                result.rml_ui = true;
            } else if (value == L"loading") {
                result.menu_capture = Screen::loading;
                result.rml_ui = true;
            } else if (value == L"movement-result" || value == L"preaim-result") {
                result.menu_capture = Screen::results;
                result.rml_ui = true;
            } else if (value == L"connecting") {
                result.menu_capture = Screen::connecting;
                result.rml_ui = true;
            } else if (value == L"combat-report") {
                result.menu_capture = Screen::combat_report;
                result.rml_ui = true;
            } else if (value == L"buy_menu" || value == L"buy-menu") {
                result.menu_capture = Screen::buy_menu;
                result.rml_ui = true;
            } else if (value == L"duel-summary") {
                result.menu_capture = Screen::duel_summary;
                result.rml_ui = true;
            } else if (value == L"duel-lobby") {
                // Needs --lobby and --join <code>: the capture waits for the joined lobby.
                result.menu_capture = Screen::duel_lobby;
                result.rml_ui = true;
            } else {
                throw std::runtime_error("Unknown menu screen");
            }
        } else if (flag == L"--buy-menu") {
            result.buy_menu = true;
        } else if (flag == L"--menu-size") {
            const auto value = arg();
            const auto x = value.find(L'x');
            if (x == value.npos) throw std::runtime_error("--menu-size expects WIDTHxHEIGHT");
            const auto width = number(value.substr(0, x));
            const auto height = number(value.substr(x + 1));
            if (width < 640 || width > 7680 || height < 480 || height > 4320) {
                throw std::runtime_error("--menu-size is outside the supported capture range");
            }
            menu_size = std::array{static_cast<int>(width), static_cast<int>(height)};
        } else if (flag == L"--frames") {
            result.frames = number(arg());
            if (!result.frames) {
                throw std::runtime_error("--frames must be positive");
            }
        } else if (flag == L"--monitor") {
            const auto value = arg();
            result.window.monitor = value == L"secondary" ? std::nullopt
                : std::optional{number(value)};
            result.video_overrides.monitor = true;
        } else if (flag == L"--pipeline") {
            const auto value = arg();
            if (value != L"valorant" && value != L"lowest") {
                throw std::runtime_error("--pipeline must be valorant or lowest");
            }
            result.threaded = value == L"valorant";
            result.video_overrides.pipeline = true;
        } else if (flag == L"--render-mt-workers") {
            const auto value = arg();
            if (value.empty() || value.size() > 2 ||
                !std::ranges::all_of(value, [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })) {
                throw std::runtime_error("--render-mt-workers requires 0 to 16");
            }
            unsigned workers = 0;
            for (const wchar_t ch : value) workers = workers * 10 + static_cast<unsigned>(ch - L'0');
            if (workers > 16) throw std::runtime_error("--render-mt-workers requires 0 to 16");
            result.render_mt_workers = workers;
        } else if (flag == L"--render-mt") {
            const auto value = arg();
            if (!std::ranges::all_of(value, [](wchar_t ch) { return ch >= 0 && ch <= 127; })) {
                throw std::runtime_error("--render-mt requires ASCII mode:mask");
            }
            result.render_mt_request = av::render_mt::parse(std::string(value.begin(), value.end()));
            if (!result.render_mt_request) {
                throw std::runtime_error("--render-mt requires legacy:0, cpu_parallel:mask or deferred_experimental:mask");
            }
        } else if (flag == L"--reflex") {
            const auto value = arg();
            if (value == L"off") {
                result.reflex = av::ReflexMode::off;
            } else if (value == L"on") {
                result.reflex = av::ReflexMode::on;
            } else if (value == L"boost") {
                result.reflex = av::ReflexMode::boost;
            } else {
                throw std::runtime_error("--reflex must be off, on or boost");
            }
            result.video_overrides.reflex = true;
        } else if (flag == L"--fps-cap") {
            result.cap_fps = number(arg());
            result.video_overrides.fps_cap = true;
        } else if (flag == L"--no-capture") {
            result.capture = false;
        } else if (flag == L"--windowed") {
            result.window.borderless = false;
        } else if (flag == L"--stretched") {
            result.stretched = true;
        } else if (flag == L"--vsync") {
            result.vsync = true;
        } else if (flag == L"--smoke") {
            result.smoke = true;
        } else if (flag == L"--latency-report") {
            result.latency_report = true;
        } else {
            throw std::runtime_error("Unknown command line option");
        }
    }
    if (aimval::Options::env_flag_true(std::getenv("AIMVAL_TEST_DRILL_IDLE")) &&
        !result.drill_idle_measurement(true)) {
        throw std::runtime_error(
            "AIMVAL_TEST_DRILL_IDLE requires --play-test without --smoke, --perf-idle, "
            "--switch-test, --auto-walk or --play-test-fixed-step");
    }
    if (result.play_test_fixed_step && (!result.play_test || !result.smoke)) {
        throw std::runtime_error("--play-test-fixed-step requires --play-test and --smoke");
    }
    if (result.perf_idle && ((!result.play_test && result.online.solo.map.empty() &&
                              !result.duel_preview) ||
                             result.switch_test || result.auto_walk)) {
        throw std::runtime_error(
            "--perf-idle requires --play-test, --solo-duel or --duel-preview without scripted movement");
    }
    if (result.perf_sweep && !result.perf_idle) {
        throw std::runtime_error("--perf-sweep requires --perf-idle");
    }
    if (result.walk_log && !result.play_test) {
        throw std::runtime_error("--walk-log requires --play-test");
    }
    if (result.switch_test && !result.play_test) {
        throw std::runtime_error("--switch-test requires --play-test");
    }
    if (!result.weapon_view.gun_buddy.empty() &&
        (result.map_mode != MapMode::shot || result.viewmodel.empty())) {
        throw std::runtime_error("--gun-buddy requires --shot and --viewmodel");
    }
    if (result.sequence && (result.map_mode != MapMode::shot || result.viewmodel_state)) {
        throw std::runtime_error("--sequence requires --shot without --state");
    }
    if (result.auto_walk && (result.auto_walk->seconds <= 0 ||
        (!result.play_test && result.online.solo.map.empty() && !result.join_code &&
         !result.duel_preview))) {
        throw std::runtime_error("--auto-walk needs a direction and --play-test, --solo-duel, --duel-preview or --join");
    }
    if (result.auto_fire && !result.auto_walk) {
        throw std::runtime_error("--auto-fire needs --auto-walk");
    }
    if (result.agent_shot && result.map_mode != MapMode::shot && result.map_mode != MapMode::bench) {
        throw std::runtime_error("--agent-shot requires --shot or --bench");
    }
    if (result.turn_check && (result.map_mode != MapMode::shot || !result.output ||
        result.sequence || result.agent_shot || result.crosshair || result.weapon_view.ads > 0)) {
        throw std::runtime_error("--turn-check requires --shot MAP POSE --out DIRECTORY, optionally with a hip-fire viewmodel");
    }
    if (result.deathmatch_wall_test &&
        ((result.map_mode != MapMode::shot && result.map_mode != MapMode::bench) || result.sequence || result.turn_check ||
        result.deathmatch_barrier_test)) throw std::runtime_error("--deathmatch-wall-test requires a single --shot or --bench");
    if (result.deathmatch_barrier_test &&
        ((result.map_mode != MapMode::shot && result.map_mode != MapMode::bench) || result.sequence || result.turn_check))
        throw std::runtime_error("--deathmatch-barrier-test requires a single --shot or --bench");
    const bool arena_capture = result.smoke && result.join_code && std::getenv("AIMVAL_TEST_ARENA_SHOT");
    if (result.shot_size && result.map_mode != MapMode::shot && result.map_mode != MapMode::bench &&
        !result.death_shot && result.online.solo.map.empty() && !arena_capture) {
        throw std::runtime_error("--shot-size requires a supported capture mode");
    }
    if (result.viewmodel_state) {
        const bool solo_capture = !result.online.solo.map.empty() && result.output.has_value();
        if (!solo_capture && (result.viewmodel.empty() ||
            (result.map_mode != MapMode::shot && result.map_mode != MapMode::free_camera))) {
            throw std::runtime_error("--state requires --shot/--free-camera and --viewmodel or a solo Duel PNG capture");
        }
        if (solo_capture && *result.viewmodel_state != L"idle" &&
            *result.viewmodel_state != L"fire" && *result.viewmodel_state != L"reload" &&
            *result.viewmodel_state != L"ads" && *result.viewmodel_state != L"ads-fire") {
            throw std::runtime_error("Solo Duel --state must be idle, fire, reload, ads or ads-fire");
        }
        const auto& state = *result.viewmodel_state;
        const bool numbered_swing = state.size() == 5 && state.starts_with(L"fire") &&
            state.back() >= L'2' && state.back() <= L'5';
        if (state == L"fire" || state == L"ads-fire" || state == L"alt-fire" ||
            numbered_swing || state == L"heavy") {
            result.weapon_view.is_melee = numbered_swing || state == L"heavy";
            result.weapon_view.fire_heavy = state == L"alt-fire" || state == L"heavy";
            result.weapon_view.melee_combo = numbered_swing ? static_cast<unsigned>(state.back() - L'1') : 0;
            result.weapon_view.melee_heavy = *result.viewmodel_state == L"heavy";
            if (*result.viewmodel_state == L"ads-fire") {
                result.weapon_view.ads = 1;
            }
            if (!view_seconds_set) {
                result.weapon_view.seconds = 1.f / 30.f;
            }
            result.weapon_view.fire_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : 1.f / 30;
        } else if (*result.viewmodel_state == L"walk") {
            if (!view_seconds_set) {
                result.weapon_view.seconds = .35f;
            }
            result.weapon_view.moving = .75f;
            result.weapon_view.warmup_seconds = .6f;
        } else if (*result.viewmodel_state == L"run") {
            if (!view_seconds_set) {
                result.weapon_view.seconds = .35f;
            }
            result.weapon_view.moving = 1;
            result.weapon_view.warmup_seconds = .6f;
        } else if (*result.viewmodel_state == L"jump") {
            if (!view_seconds_set) {
                result.weapon_view.seconds = .5f;
            }
            result.weapon_view.moving = .5f;
            result.weapon_view.grounded = false;
            result.weapon_view.vertical_speed = 3;
            result.weapon_view.warmup_seconds = .6f;
        } else if (*result.viewmodel_state == L"crouch") {
            result.weapon_view.crouch_alpha = 1;
            result.weapon_view.warmup_seconds = static_cast<float>(result.weapon_view.seconds);
        } else if (*result.viewmodel_state == L"reload") {
            result.weapon_view.reload_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : .35f;
        } else if (state == L"equip") {
            result.weapon_view.equip_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : .35f;
        } else if (*result.viewmodel_state == L"inspect") {
            result.weapon_view.inspect_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : 1.5f;
        } else if (*result.viewmodel_state == L"kunai") {
            result.weapon_view.melee_kunai = true;
        } else if (*result.viewmodel_state == L"kunai-fire") {
            result.weapon_view.melee_kunai = true;
            if (!view_seconds_set) {
                result.weapon_view.seconds = 1.f / 30.f;
            }
            result.weapon_view.fire_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : 1.f / 30.f;
        } else if (*result.viewmodel_state == L"kunai-heavy") {
            result.weapon_view.melee_kunai = true;
            result.weapon_view.melee_heavy = true;
            if (!view_seconds_set) {
                result.weapon_view.seconds = 1.f / 30.f;
            }
            result.weapon_view.fire_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : 1.f / 30.f;
        } else if (*result.viewmodel_state == L"kunai-inspect") {
            result.weapon_view.melee_kunai = true;
            result.weapon_view.inspect_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : .5f;
        } else if (*result.viewmodel_state == L"to-kunai") {
            result.weapon_view.melee_transform = true;
            result.weapon_view.melee_from_kunai = false;
            result.weapon_view.melee_kunai = true;
            result.weapon_view.inspect_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : 1.5f;
        } else if (*result.viewmodel_state == L"to-katana") {
            result.weapon_view.melee_transform = true;
            result.weapon_view.melee_from_kunai = true;
            result.weapon_view.melee_kunai = false;
            result.weapon_view.inspect_seconds = view_seconds_set
                ? static_cast<float>(result.weapon_view.seconds) : 1.0f;
        } else if (*result.viewmodel_state == L"ads") {
            result.weapon_view.ads = 1;
        } else if (*result.viewmodel_state != L"idle") {
            throw std::runtime_error(
                "--state must be idle, walk, run, jump, fire, alt-fire, fire2 to fire5, heavy, reload, equip, "
                "inspect, kunai, kunai-fire, kunai-heavy, kunai-inspect, to-kunai, to-katana or ads");
        }
    }
    if (!result.viewmodel.empty() && (result.map_mode == MapMode::bench ||
                                     result.map_mode == MapMode::verify_pvs)) {
        throw std::runtime_error("--viewmodel requires --shot or a windowed session");
    }
    if (result.crosshair && (result.map_mode == MapMode::bench ||
                            result.map_mode == MapMode::verify_pvs)) {
        throw std::runtime_error("--crosshair requires --shot or a windowed session");
    }
    result.online.validate();
    const bool solo = !result.online.solo.map.empty();
    const bool duel_smoke = !result.online.smoke_role.empty();
    if (duel_smoke) {
        if (result.join_code || result.duel_preview || solo || result.play_test ||
            result.menu_capture || result.menu_flow || result.map_mode != MapMode::none) {
            throw std::runtime_error("--duel-smoke requires its own session");
        }
        result.capture = false;
    }
    if (solo && (result.join_code || result.duel_preview || result.play_test ||
                 result.menu_capture || result.menu_flow || result.map_mode != MapMode::none)) {
        throw std::runtime_error("--solo-duel requires its own session");
    }
    if (solo && result.output) {
        if (result.smoke || result.latency_report || result.weapon_view.seconds < 0) {
            throw std::runtime_error("Solo Duel PNG capture requires a nonnegative delay and no report flags");
        }
        result.capture = false;
    }
    if (result.death_shot) {
        if ((!solo && !result.duel_preview && !result.play_test && !result.join_code) || result.smoke ||
            result.death_shot->extension() != L".png" ||
            result.weapon_view.seconds < 0 || result.weapon_view.seconds >= 2) {
            throw std::runtime_error("--death-shot requires a PNG path, a Duel or play test, and a delay under 2 seconds");
        }
        result.capture = false;
    }
    const bool non_menu_mode = result.smoke || result.latency_report ||
                               result.map_mode != MapMode::none;
    const int menu_argc = argc - static_cast<int>(result.kayo_arms.has_value());
    result.use_menus = menu_argc == 1 || (menu_argc == 3 && !result.online.lobby.empty()) ||
                       result.menu_capture || result.menu_flow || result.play_test ||
                       result.join_code || result.duel_preview || solo || duel_smoke ||
                       (result.movement_ruleset && !non_menu_mode);
    if (result.menu_capture || result.menu_flow) {
        result.capture = false;
        result.window.borderless = false;
        if (result.menu_flow) result.frames = 0;
        else if (!result.frames) result.frames = 180;
    }
    if (result.play_test) {
        result.capture = false;
        result.window.borderless = true;
        result.window.no_activate = true;
        if (!result.output) {
            throw std::runtime_error("--play-test requires --out <report.json>");
        }
    }
    if (result.smoke || !result.capture) {
        result.capture = false;
        result.window.no_activate = true;
    }
    if (result.smoke) {
        result.window.borderless = result.play_test.has_value();
    }
    if (result.menu_capture == Screen::settings) {
        if (result.rml_ui) {
            result.menu_tab = menu_screen_name == L"crosshair" ? 1 :
                menu_screen_name == L"keybinds" ? 2 : menu_screen_name == L"video" ? 3 :
                menu_screen_name == L"audio" ? 4 : menu_screen_name == L"language" ? 5 : menu_screen_name == L"appearance" ? 6 :
                0;
        } else {
            result.menu_tab = menu_screen_name == L"keybinds" ? 1 :
                menu_screen_name == L"video" ? 2 : menu_screen_name == L"audio" ? 3 :
                menu_screen_name == L"import" ? 4 : 0;
        }
    }
    if (menu_screen_name == L"import" || menu_screen_name == L"import-preview") {
        result.menu_capture = Screen::drills;
        aimval::Menus::configure_startup_import(menu_screen_name == L"import"
            ? aimval::StartupImport::capture : aimval::StartupImport::capture_preview);
    }
    if (menu_screen_name.starts_with(L"welcome-")) {
        if (!result.output) throw std::runtime_error("Welcome captures require --out");
        const std::pair<std::wstring_view, aimval::StartupImport> steps[]{
            {L"welcome-news", aimval::StartupImport::welcome_news},
            {L"welcome-online", aimval::StartupImport::welcome_online},
            {L"welcome-tips", aimval::StartupImport::welcome_tips},
            {L"welcome-import", aimval::StartupImport::welcome_import}
        };
        const auto step = std::ranges::find(steps, menu_screen_name, [](const auto& entry) { return entry.first; });
        if (step == std::end(steps)) throw std::runtime_error("Unknown welcome capture step");
        result.rml_ui = true;
        aimval::Menus::configure_startup_import(step->second);
    }
    if (menu_size && (!result.menu_capture || result.smoke)) {
        throw std::runtime_error("--menu-size requires --menu-screen");
    }
    if (menu_size) {
        result.menu_size = {static_cast<unsigned>((*menu_size)[0]),
                            static_cast<unsigned>((*menu_size)[1])};
        result.window.borderless = true;
    }
    const auto* replay_mode = std::getenv("AIMVAL_TEST_REPLAY");
    const bool watch_test = result.smoke && result.play_test && replay_mode &&
        std::string_view(replay_mode) == "watch";
    const bool match_chat_capture = result.smoke && result.join_code && std::getenv("AIMVAL_TEST_MATCH_CHAT_SHOT");
    const bool match_collection_capture = solo && result.output && std::getenv("AIMVAL_TEST_MATCH_COLLECTION");
    if (match_collection_capture) result.threaded = false;
    if ((result.menu_capture && result.output) || watch_test || match_chat_capture || match_collection_capture || arena_capture) {
        result.window.hidden = true;
        result.window.no_activate = true;
    }
    if (result.menu_capture || result.menu_flow || result.play_test || result.smoke) {
        result.select_capture_monitor();
    }
    Menus::configure_duel_panel(result.online.lobby,
        result.menu_capture == Screen::servers ||
            ((result.menu_capture == Screen::drills || result.menu_capture == Screen::online) &&
             !result.online.lobby.empty()), menu_size);
    const bool buddies_capture = menu_screen_name == L"buddies-anonymous" || menu_screen_name == L"buddies-locked" || menu_screen_name == L"buddies-earned";
    if (menu_screen_name == L"workshop-week" && !result.output) throw std::runtime_error("Workshop captures require --out");
    if (buddies_capture && !result.output) throw std::runtime_error("Buddies captures require --out");
    if (menu_screen_name.starts_with(L"pause-") && !result.output)
        throw std::runtime_error("Pause fixtures require --out");
    if (menu_screen_name.starts_with(L"supporter-") && !result.output)
        throw std::runtime_error("Supporter captures require --out");
    Menus::configure_lobby_capture(
        (menu_screen_name.starts_with(L"supporter-") || menu_screen_name == L"movement-result" || menu_screen_name == L"preaim-result" || menu_screen_name == L"openvaim-import" || menu_screen_name == L"standings" || menu_screen_name == L"profile" ||
         menu_screen_name == L"lobby-picker" || menu_screen_name == L"lobby-stats" || menu_screen_name == L"lobby-weapon" ||
         menu_screen_name == L"lobby-board" || menu_screen_name == L"lobby-board-full" ||
         menu_screen_name == L"replay" ||
         menu_screen_name == L"home" || menu_screen_name == L"practice" || menu_screen_name == L"drills" || menu_screen_name == L"lobby" ||
         menu_screen_name == L"lobby-home" || menu_screen_name == L"lobby-minimized" ||
         menu_screen_name == L"practice-pause" || menu_screen_name == L"practice-collection" || menu_screen_name.starts_with(L"pause-") ||
         menu_screen_name == L"playlists" || menu_screen_name == L"playlist-edit" || menu_screen_name == L"updates" ||
         menu_screen_name == L"playlist-result" || menu_screen_name.starts_with(L"calibration-") ||
         menu_screen_name == L"creator-detailed" ||
         menu_screen_name == L"workshop" || menu_screen_name == L"workshop-week" || menu_screen_name == L"workshop-scores" || menu_screen_name == L"workshop-ranked" || menu_screen_name == L"workshop-anonymous" || menu_screen_name == L"workshop-publish" || buddies_capture)
            ? std::string(menu_screen_name.begin(), menu_screen_name.end())
            : std::string{});
    if (watch_test) Menus::configure_lobby_capture("watch");
    if (menu_screen_name == L"account-modal") Menus::configure_account_capture("modal");
    else if (menu_screen_name == L"account-card") Menus::configure_account_capture("card");
    else if (menu_screen_name == L"account-panel") Menus::configure_account_capture("panel");
    else if (menu_screen_name == L"account-duels-signed-out" || menu_screen_name == L"home" ||
             menu_screen_name.starts_with(L"lobby-board"))
        Menus::configure_account_capture("duels-signed-out");
    Menus::configure_combat_report_fixture(result.menu_capture == Screen::combat_report);
    Menus::configure_duel_summary_fixture(result.menu_capture == Screen::duel_summary);
    return result;
}

Settings read_settings(const std::filesystem::path& data)
{
    const auto config = av::read_json(data / "latency.json");
    const Settings settings{
        config.at("lag").get<unsigned>(),
        config.at("capFps").get<unsigned>(),
        config.at("smokeCapFps").get<unsigned>(),
        config.at("smokeFrames").get<unsigned>(),
        config.at("limiterSpinUs").get<unsigned>(),
        config.at("traceFrames").get<unsigned>(),
        config.at("yawDegreesPerCount").get<double>(),
        config.at("sensitivity").get<double>(),
        config.at("pitchLimit").get<double>(),
        config.at("horizontalFov16x9").get<double>(),
    };
    if (settings.lag > settings.trace_frames || settings.trace_frames == 0 ||
        settings.trace_frames > 4096 || !settings.smoke_frames || !settings.smoke_cap_fps ||
        !std::isfinite(settings.sens) || settings.sens <= 0 ||
        !std::isfinite(settings.yaw_per_count) || settings.yaw_per_count <= 0 ||
        !std::isfinite(settings.pitch_limit) || settings.pitch_limit <= 0 ||
        settings.pitch_limit >= 90 ||
        !std::isfinite(settings.fov_16_9) || settings.fov_16_9 <= 0 ||
        settings.fov_16_9 >= 180) {
        throw std::runtime_error("Invalid data/latency.json");
    }
    return settings;
}

}
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
#else
int main(int argc, char** arguments)
#endif
{
    std::filesystem::path root;
    std::filesystem::path logs;
#ifndef _WIN32
    setenv("DXVK_WSI_DRIVER", "SDL3", 0); // DXVK does not pick one by itself.
    setenv("DXVK_CONFIG", "dxgi.hideNvidiaGpu = False", 0); // Reflex needs the real vendor.
#endif
    try {
        root = av::executable_folder();
        const auto* local = _wgetenv(L"LOCALAPPDATA");
        const auto fallback = local && *local ? std::filesystem::path(local) / "AimVal" / "logs"
                                              : std::filesystem::path{};
        logs = aimval::open_startup_log(root, fallback);
#ifdef _WIN32
        int argc = 0;
        const std::unique_ptr<wchar_t*, decltype(&LocalFree)>
            argv(CommandLineToArgvW(GetCommandLineW(), &argc), &LocalFree);
        if (!argv) {
            throw std::runtime_error("CommandLineToArgvW failed");
        }
        auto options = aimval::parse(argc, argv.get());
#else
        std::vector<std::wstring> wide;
        for (int i = 0; i < argc; ++i) wide.push_back(std::filesystem::path(arguments[i]).wstring());
        std::vector<wchar_t*> argv;
        for (auto& argument : wide) argv.push_back(argument.data());
        argv.push_back(nullptr);
        auto options = aimval::parse(argc, argv.data());
#endif
        wchar_t menu_backend[2]{};
        if (GetEnvironmentVariableW(L"AIMVAL_RML_UI", menu_backend, 2) == 1) {
            if (menu_backend[0] == L'0') {
                options.rml_ui = false;
            } else if (menu_backend[0] == L'1') {
                options.rml_ui = true;
            }
        }
        const auto data = root / "data";
        auto settings = aimval::read_settings(data);
        settings.kayo_arms_override = options.kayo_arms;
        if (!options.online.solo.map.empty() && options.output && options.viewmodel_state) {
            settings.duel_capture_pose = {options.weapon_view.fire_seconds,
                                          options.weapon_view.reload_seconds,
                                          options.weapon_view.ads};
        }
        if (options.smoke_vfx_capture) {
            aimval::run_smoke_vfx_capture(*options.smoke_vfx_capture, root);
            return 0;
        }
        if (options.map_mode != aimval::MapMode::none &&
            options.map_mode != aimval::MapMode::free_camera) {
            const auto config = options.render_mt_selection();
            av::log(av::LogLevel::info, "render-mt requested=" +
                av::render_mt::serialize(config.requested) +
                " effective=legacy:0 fallback=offscreen_not_installed");
            aimval::run_map_offscreen(options, settings, root);
            return 0;
        }
        if (options.smoke && options.frames == 0) {
            options.frames = settings.smoke_frames;
        }
        const auto binds = av::read_json(data / "input" / "default-binds.json");
        if (options.use_menus) {
            const bool solo = !options.online.solo.map.empty();
            aimval::PlayerSettings defaults;
            defaults.chat.animate_names = !aimval::ui_reduced_motion();
            defaults.sensitivity = settings.sens;
            defaults.cap = static_cast<int>(settings.cap_fps);
            defaults.binds = binds;
            if constexpr (!aimval::legacy_video_controls_enabled) {
                aimval::apply_competitive_low_profile(defaults);
            }
            if (options.menu_capture || options.menu_flow || options.play_test || options.auto_walk || options.death_shot ||
                ((options.join_code || options.duel_preview) && options.smoke) ||
                (solo && !options.capture) || !options.online.smoke_role.empty()) {
                defaults.volume = 0;
                if (options.play_test) {
                    defaults.rank = 1;
                }
                // Captures start from defaults so they stay deterministic. A capture that
                // needs a non default player or UI setting (tracers, shooting error, angle
                // aids, agent) points AIMVAL_PLAYER_SETTINGS at its own settings file.
                const auto* capture_settings = _wgetenv(L"AIMVAL_PLAYER_SETTINGS");
                if (capture_settings && *capture_settings) {
                    options.settings_file = capture_settings;
                    options.player = aimval::load_player_settings(capture_settings, defaults);
                } else {
                    options.player = defaults;
                }
                // Capture fixtures may change player preferences, but cannot silently
                // reactivate legacy lighting through an old settings file.
                aimval::enforce_competitive_lighting(*options.player);
            } else {
                options.settings_file = aimval::player_settings_path();
                const auto profile = options.settings_file.parent_path();
                const std::filesystem::path previous_files[]{
                    options.settings_file, aimval::ui_preferences_path(options.settings_file),
                    profile / "hours-played.json", profile / "drills.sqlite3"
                };
                const bool existing_profile = std::ranges::any_of(previous_files, [](const auto& file) {
                    std::error_code error;
                    return std::filesystem::exists(file, error) || error;
                });
                try {
                    // Runs before settings, history and Creator state open for this process.
                    const auto backup =
                        aimval::create_player_backup(aimval::player_data_root(), "launch");
                    for (const auto& skipped : aimval::player_backup_skipped(backup)) {
                        av::log(av::LogLevel::warning,
                                "Player data backup skipped " + skipped);
                    }
                } catch (const std::exception& error) {
                    av::log(av::LogLevel::warning,
                            std::string("Player data backup skipped: ") + error.what());
                }
                try {
                    aimval::consume_pending_migration(aimval::player_data_root(),
                                                      aimval::upstream_profile_root());
                } catch (const std::exception& error) {
                    av::log(av::LogLevel::warning,
                            std::string("Pending import failed: ") + error.what());
                }
                options.player = aimval::load_startup_settings(options.settings_file, defaults);
                aimval::enforce_competitive_lighting(*options.player);
                options.apply_saved_video(*options.player, GetSystemMetrics(SM_CMONITORS));
                if (!solo && !options.join_code && !options.duel_preview && !options.smoke &&
                    options.online.smoke_role.empty()) {
                    aimval::Menus::configure_startup_import(existing_profile
                        ? aimval::StartupImport::returning_player : aimval::StartupImport::new_player);
                }
            }
        }
        if (options.player) {
            if (options.anti_aliasing) options.player->anti_aliasing = *options.anti_aliasing;
            if (options.map_video.anisotropy != 1) options.player->anisotropic_filtering = options.map_video.anisotropy;
        }
        {
            const auto config = options.render_mt_selection();
            av::log(av::LogLevel::info, "render-mt requested=" + av::render_mt::serialize(config.requested) +
                " effective=" + av::render_mt::serialize(config.effective) +
                " fallback=" + std::string(av::render_mt::fallback_name(config.reason)));
        }
        const auto report = aimval::run(options, settings, binds);
        if (options.smoke || options.latency_report || options.menu_flow || options.play_test ||
            !options.online.smoke_role.empty()) {
            std::ofstream output(options.output.value_or(root / "smoke-report.json"));
            output << report.dump(2) << '\n';
            output.close();
            if (!output) {
                throw std::runtime_error("Cannot write smoke-report.json");
            }
        }
        if (options.menu_flow && (report.at("frames") != 12 ||
                                  report.at("marker_order_ok") != true)) {
            return 1;
        }
        if (options.drill_idle_measurement()) {
            if (!aimval::Options::valid_drill_idle_report(report)) {
                return 1;
            }
        } else if (options.play_test && !options.smoke && !options.switch_test &&
            (report.at("marker_order_ok") != true || report.at("drill").at("complete") != true ||
             (!options.death_shot && report.at("drill").at("hits") == 0) ||
             report.at("drill").at("record_saved") != true)) {
            return 1;
        }
        if (options.switch_test &&
            (report.at("marker_order_ok") != true || report.at("switch_test").size() != 3)) {
            return 1;
        }
        return options.smoke && (report.at("frames") != options.frames ||
            report.at("marker_order_ok") != true) ? 1 : 0;
    } catch (const std::exception& error) {
        if (!logs.empty()) {
            std::ofstream(logs / "client-error.txt") << error.what() << '\n';
        }
#ifndef _WIN32
        std::fprintf(stderr, "aimval: %s\n", error.what());
#endif
        return 1;
    }
}
