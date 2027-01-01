#include "map_session.hpp"
#include "player_settings.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/skin_family.hpp"
#include "av/core/json.hpp"
#include "av/core/clock.hpp"
#include "av/input/raw_input.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <stdexcept>

namespace aimval {
namespace fs = std::filesystem;
namespace {

void validate_id(std::wstring_view id)
{
    if (id.empty() || id.size() > 64 || id.find_first_not_of(
            L"abcdefghijklmnopqrstuvwxyz0123456789_-") != std::wstring::npos) {
        throw std::runtime_error("Invalid map id");
    }
}

std::array<float, 3> hex_color(const std::string& value)
{
    if (value.size() != 7 || value.front() != '#' ||
        value.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) {
        throw std::runtime_error("Invalid map sky color");
    }
    const auto rgb = std::stoul(value.substr(1), nullptr, 16);
    return {static_cast<float>((rgb >> 16) & 255) / 255,
            static_cast<float>((rgb >> 8) & 255) / 255,
            static_cast<float>(rgb & 255) / 255};
}


}

fs::path map_pack(const fs::path& root, const std::wstring& map)
{
    validate_id(map);
    const fs::path file = fs::path("maps") / (map + L".pack");
    if (const auto configured = _wgetenv(L"AIMVAL_CONTENT")) {
        const auto path = fs::path(configured) / file;
        if (fs::is_regular_file(path)) {
            return path;
        }
        throw std::runtime_error("Map pack missing from AIMVAL_CONTENT: " + path.string());
    }
    for (auto path = root; ; path = path.parent_path()) {
        const auto candidate = av::pack_root(path) / file;
        if (fs::is_regular_file(candidate)) {
            return candidate;
        }
        if (path == path.root_path() || path.empty()) {
            break;
        }
    }
    throw std::runtime_error("Map pack was not found: " + file.string());
}

// WindowShield and RespawningWallPlate, Update Health Material: LinearColorLerp by life to the fifth.
std::array<float, 3> damaged_door_glow(double life)
{
    const auto blend = static_cast<float>(std::pow(std::clamp(life, 0.0, 1.0), 5));
    return {2 * (1 - blend), 2 * blend, 1.147283f * blend};
}

std::vector<av::MapDoorTransform> map_door_transforms(const av::sim::MapDoors& doors)
{
    std::vector<av::MapDoorTransform> result;
    const auto append_stages = [&](const av::sim::DoorHealth& health, const av::MapDoorTransform& rest,
                                   std::string_view broken_mesh = {}) {
        const auto append = [&](std::string_view id, bool visible) {
            auto pose = rest;
            pose.id = id;
            if (!visible) {
                pose.progress = 1;
                pose.rotate = false;
                pose.slide = {};
                pose.lift = -1000;
                pose.offset = 0;
            }
            result.push_back(std::move(pose));
        };
        append(rest.id, health.stages.empty() ? !health.broken() : health.stage == 0);
        for (std::size_t i = 0; i < health.stages.size(); ++i) {
            append(health.stages[i].mesh, health.stage == i + 1);
        }
        if (!broken_mesh.empty()) append(broken_mesh, health.broken());
    };
    for (const auto& door : doors.doors()) {
        const auto slide = door.parts.empty() ? av::sim::Vec3{} : door.parts.front().translation;
        append_stages(door.health, {
            .id = door.id,
            .center = {static_cast<float>(door.center.x), static_cast<float>(door.center.y),
                       static_cast<float>(door.center.z)},
            .progress = static_cast<float>(door.openness()),
            .angle = static_cast<float>(-door.angle),
            .slide = {static_cast<float>(slide.x), static_cast<float>(slide.z)},
            .lift = static_cast<float>(slide.y),
            .rotate = door.kind == av::sim::DoorKind::rotate,
            .glow = door.damageLights && door.health.stage ? damaged_door_glow(door.health.life())
                                                           : std::array<float, 3>{},
        });
        av::MapDoorTransform target_pose;
        if (door.shootable) target_pose.id = door.shootable->mesh;
        for (std::size_t i = 0; i < door.switchPress.size(); ++i) {
            const auto& press = door.switchPress[i];
            if (press.mesh.empty()) continue;
            const auto& pivot = door.switches[i];
            av::MapDoorTransform press_pose{
                .id = press.mesh,
                .center = {float(pivot.x), float(pivot.y), float(pivot.z)},
                .progress = float(door.switch_press_amount(press)),
                .angle = float(press.angle),
                .rotate = press.angle != 0,
                .axis = {float(press.axis.x), float(press.axis.y), float(press.axis.z)},
                .offset = float(press.offset),
            };
            if (press.mesh == target_pose.id) target_pose = std::move(press_pose);
            else result.push_back(std::move(press_pose));
        }
        if (door.shootable)
            append_stages(door.shootable->health, target_pose, door.shootable->brokenMesh);
        if (door.switches.empty()) continue;
        // Switch lights come as a ready and a used copy. The other one waits far below the map.
        const bool ready = av::sim::MapDoors::switch_ready(door);
        result.push_back({.id = door.id + "-light-ready", .progress = 1, .lift = ready ? 0.f : -1000.f});
        result.push_back({.id = door.id + "-light-used", .progress = 1, .lift = ready ? -1000.f : 0.f});
    }
    return result;
}

MapDrawGeometry::MapDrawGeometry(const av::sim::MapDoors& map_doors,
                                 const av::sim::ProjectileWorld* world)
    : doors(map_door_transforms(map_doors))
{
    if (world) solid.emplace(*world);
}

fs::path map_collision_path(const fs::path& root, std::string_view map)
{
    const auto name = fs::path("aim-maps") / (std::string(map) + ".collision.json");
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        if (const auto file = av::FileLayers::from_content(dir).resolve(name)) return *file;
        if (dir == dir.root_path()) break;
    }
    throw std::runtime_error("Missing map collision: " + name.string());
}

#include <apps/client/map_atmosphere.inc>

fs::path viewmodel_pack(const fs::path& root, const std::wstring& id)
{
    validate_id(id);
    const auto name = id == L"vandal" ? L"default-vandal" : id;
    const auto filename = name + L".pack";
    const std::string selection(name.begin(), name.end());
    fs::path replacement;
    try {
        const auto registry = av::data_file(root, "data/skins/registry.json");
        if (fs::is_regular_file(registry)) {
            const auto catalog = av::read_json(registry);
            for (const auto& skin : catalog.at("skins")) {
                for (const auto& variant : skin.at("variants")) {
                    if (variant.value("collection_alias", "") != selection) continue;
                    const auto canonical = variant.at("id").get<std::string>();
                    if (!canonical.empty() && canonical.size() <= 64 &&
                        canonical.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == canonical.npos) {
                        replacement = canonical + ".pack";
                    }
                }
            }
        }
    } catch (const std::exception&) {
        // A broken registry still allows the installed legacy pack to load.
    }
    if (replacement.empty() && av::skin::has_full_standard_pack(selection)) {
        replacement = name + L"-standard.pack";
    }
    const auto find = [&](const fs::path& directory) -> fs::path {
        std::error_code error;
        if (!replacement.empty()) {
            const auto full_import = directory / replacement;
            if (fs::is_regular_file(full_import, error)) return full_import;
        }
        const auto candidate = directory / filename;
        return fs::is_regular_file(candidate, error) ? candidate : fs::path{};
    };
    if (const auto configured = _wgetenv(L"AIMVAL_CONTENT")) {
        if (auto candidate = find(fs::path(configured) / "viewmodels"); !candidate.empty())
            return candidate;
    }
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        for (const auto& directory : {av::pack_root(dir) / "viewmodels",
                                      dir / "content" / "viewmodels",
                                      dir / "assets-local" / "content" / "viewmodels"}) {
            if (auto candidate = find(directory); !candidate.empty()) return candidate;
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    throw std::runtime_error("Viewmodel pack was not found: " + fs::path(name).string());
}

std::vector<MapPose> map_poses(const fs::path& data, const std::wstring& map, double fov)
{
    validate_id(map);
    const auto document = av::read_json(data / "render" / "poses.json");
    const auto key = fs::path(map).string();
    const auto& entry = document.at("maps").at(key);
    std::vector<MapPose> result;
    for (const auto& pose : entry) {
        MapPose value;
        const auto& env = pose.at("environment");
        value.camera.eye = pose.at("eye").get<std::array<float, 3>>();
        value.camera.yaw = pose.at("yaw").get<float>();
        value.camera.pitch = pose.at("pitch").get<float>();
        value.camera.fov_16_9 = static_cast<float>(fov);
        value.environment.sky = hex_color(env.at("skyColor").get<std::string>());
        // openVaim app/site/next/js/BiMsX6Xn.js:4164 (f74986c), r0 environment scales.
        const bool authored_scale = env.value("lightingVersion", 0) >= 2;
        value.environment.ambient = authored_scale ? env.value("ambientIntensity", 1.0f) : 1;
        value.environment.key = authored_scale ? env.value("keyLightIntensity", 1.0f) : 1;

        if (!std::ranges::all_of(value.camera.eye, [](float v) {
                return std::isfinite(v) && std::abs(v) < 100'000;
            }) || !std::isfinite(value.camera.yaw) ||
            std::abs(value.camera.pitch) >= std::numbers::pi_v<float> / 2 ||
            !std::isfinite(value.camera.pitch)) {
            throw std::runtime_error("Invalid map pose");
        }
        result.push_back(value);
    }
    if (result.empty()) {
        throw std::runtime_error("Map has no camera poses");
    }
    return result;
}

nlohmann::json draw_counts(const av::MapDrawStats& counts)
{
    return {{"drawn", counts.drawn}, {"pvs_hidden", counts.pvs_hidden},
            {"frustum_hidden", counts.frustum_hidden}, {"tiny_hidden", counts.tiny_hidden},
            {"occluded", counts.occluded},
            {"triangles", counts.triangles},
            {"opaque_draw_calls", counts.opaque_draw_calls},
            {"opaque_draws_saved", counts.opaque_draws_saved},
            {"visibility_camera_entries_moved", counts.visibility_camera_entries_moved},
            {"visibility_depth_entries_skipped", counts.visibility_depth_entries_skipped},
            {"visibility_prepare_ns", counts.visibility_prepare_ns},
            {"map_shader_diagnostics", counts.map_shader_diagnostics},
            {"map_shader_local_lights", counts.map_shader_diagnostics ? nlohmann::json(counts.map_shader_local_lights) : nlohmann::json(nullptr)},
            {"map_shader_unlayered_eligible", counts.map_shader_diagnostics ? nlohmann::json(counts.map_shader_unlayered_eligible) : nlohmann::json(nullptr)},
            {"map_shader_unlayered_draws", counts.map_shader_diagnostics ? nlohmann::json(counts.map_shader_unlayered_draws) : nlohmann::json(nullptr)},
            {"map_shader_standard_draws", counts.map_shader_diagnostics ? nlohmann::json(counts.map_shader_standard_draws) : nlohmann::json(nullptr)},
            {"map_shader_arena_draws", counts.map_shader_diagnostics ? nlohmann::json(counts.map_shader_arena_draws) : nlohmann::json(nullptr)},
            {"map_shader_general_draws", counts.map_shader_diagnostics ? nlohmann::json(counts.map_shader_general_draws) : nlohmann::json(nullptr)}};
}

FreeCamera::FreeCamera(const fs::path& data, const nlohmann::json& binds,
                       const av::MapCamera& start) : camera_(start)
{
    const auto tuning = av::read_json(data / "render" / "free-camera.json");
    speed_ = tuning.at("metersPerSecond").get<double>();
    fast_multiplier_ = tuning.at("fastMultiplier").get<double>();
    constexpr std::array actions{"moveForward", "moveBack", "moveLeft", "moveRight",
                                 "jump", "crouch", "walk"};
    for (std::size_t i = 0; i < actions.size(); ++i) {
        keys_[i] = binds.at(actions[i]).get<std::vector<unsigned>>();
    }
}

void FreeCamera::step(const av::InputSample& input, double yaw_degrees, double pitch_degrees)
{
    const auto now = av::monotonic_ns();
    const double elapsed = previous_ ? std::min(0.1, static_cast<double>(now - *previous_) / 1e9)
                                     : 0;
    previous_ = now;
    for (const auto& edge : input.edges) {
        if (edge.key < held_.size()) {
            held_.set(edge.key, edge.down);
        }
    }
    const auto pressed = [&](unsigned i) -> int {
        return std::ranges::any_of(keys_[i], [&](unsigned key) {
            return key < held_.size() && held_.test(key);
        });
    };
    constexpr double radians = std::numbers::pi / 180;
    camera_.yaw = static_cast<float>(yaw_degrees * radians);
    camera_.pitch = static_cast<float>(pitch_degrees * radians);
    const auto forward = av::map_forward(camera_.yaw, camera_.pitch);
    const auto right = av::map_forward(camera_.yaw - std::numbers::pi_v<float> / 2, 0);
    const auto z = pressed(0) - pressed(1);
    const auto x = pressed(3) - pressed(2);
    const auto y = pressed(4) - pressed(5);
    const auto speed = static_cast<float>(elapsed * speed_ *
        (pressed(6) ? fast_multiplier_ : 1) / std::max(1.0, std::sqrt(x*x + y*y + z*z)));
    for (unsigned axis = 0; axis < 3; ++axis) {
        camera_.eye[axis] += (forward[axis] * z + right[axis] * x) * speed;
    }
    camera_.eye[1] += y * speed;
}

}
