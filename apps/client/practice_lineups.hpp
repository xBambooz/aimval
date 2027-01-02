#pragma once

#include "av/sim/hitscan.hpp"
#include "av/sim/throws.hpp"
#include "av/input/input_sample.hpp"
#include "av/input/keys.hpp"
#include "practice_pose.hpp"
#include "scroll_input.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <glm/geometric.hpp>
#include <limits>
#include <numbers>
#include <nlohmann/json.hpp>
#include <stop_token>

namespace aimval {

inline bool practice_shortcut_pressed(const nlohmann::json& binds, const char* action,
                                      const av::InputSample& input)
{
    const auto keys = binds.find(action);
    if (keys == binds.end() || !keys->is_array()) return false;
    return any_input_press(input, [&](unsigned key) {
        return std::ranges::any_of(*keys, [&](const auto& slot) { return slot == key; });
    });
}

// openVaim v2.0.0, app/lineup-keys-setting.js:17,21. MIT, Copyright (c) 2026 unkwsr.
// See data/ui/upstream-license.txt.
inline constexpr unsigned practice_landing_key = 0x76; // F7
inline constexpr unsigned practice_hud_key = 0x79; // F10

[[nodiscard]] inline bool practice_tool_key_available(const nlohmann::json& binds, unsigned key)
{
    return std::none_of(binds.begin(), binds.end(), [key](const auto& keys) {
        return keys.is_array() && std::any_of(keys.begin(), keys.end(), [key](const auto& code) { return code == key; });
    });
}

struct PracticeFlightSample {
    av::sim::Vec3 position;
    av::sim::Vec3 direction;
};

inline std::optional<PracticeFlightSample> sample_practice_flight(const av::sim::ThrowPath& flight, double seconds)
{
    if (!std::isfinite(seconds) || flight.points.size() != flight.times.size() || flight.times.size() < 2 ||
        seconds < flight.times.front() || seconds >= flight.times.back()) return {};
    const auto after = std::ranges::upper_bound(flight.times, seconds);
    const auto right = static_cast<std::size_t>(after - flight.times.begin());
    const auto left = right - 1;
    const auto delta = flight.points[right] - flight.points[left];
    const double distance = glm::length(delta);
    if (distance <= 1e-6) return {};
    const double progress = (seconds - flight.times[left]) / (flight.times[right] - flight.times[left]);
    return PracticeFlightSample{flight.points[left] + delta * progress, delta / distance};
}

inline std::vector<av::sim::Vec3> read_lineup_stands(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::array<std::uint32_t, 2> header{};
    if (!file.read(reinterpret_cast<char*>(header.data()), sizeof header) ||
        header[0] != 0x31545341 || header[1] > 100000) return {};

    std::vector<av::sim::Vec3> stands;
    stands.reserve(header[1]);
    for (std::uint32_t i = 0; i < header[1]; ++i) {
        std::array<float, 4> row{};
        if (!file.read(reinterpret_cast<char*>(row.data()), sizeof row) ||
            !std::ranges::all_of(row, [](float value) { return std::isfinite(value); })) return {};
        stands.emplace_back(row[0], row[1], row[2]);
    }
    if (file.peek() != std::char_traits<char>::eof()) return {};
    return stands;
}

inline bool lineup_target_reachable(const std::filesystem::path& path, av::sim::Vec3 target)
{
    std::ifstream file(path, std::ios::binary);
    std::array<std::uint32_t, 2> header{};
    if (!file.read(reinterpret_cast<char*>(header.data()), sizeof header) ||
        header[0] != 0x31435241 || header[1] > 1000000) return false;

    std::array<std::int16_t, 3> row{};
    bool reachable = false;
    for (std::uint32_t i = 0; i < header[1]; ++i) {
        if (!file.read(reinterpret_cast<char*>(row.data()), sizeof row)) return false;
        reachable |= std::abs(row[1] / 100.0 - target.y) < .6 &&
            std::hypot(row[0] / 100.0 - target.x, row[2] / 100.0 - target.z) < .7;
    }
    return reachable && file.peek() == std::char_traits<char>::eof();
}

inline std::optional<PracticePose> find_incendiary_lineup(
    const av::sim::ProjectileWorld& projectiles, const av::sim::CollisionWorld& collision,
    const av::sim::Capsule& capsule, double eye_height, av::sim::Vec3 current, av::sim::Vec3 target,
    std::vector<av::sim::Vec3> stands, std::stop_token stop)
{
    using av::sim::Vec3;
    constexpr double radians = std::numbers::pi / 180;
    constexpr double within = 1.5;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    const auto expired = [&] { return stop.stop_requested() || std::chrono::steady_clock::now() >= deadline; };
    std::ranges::sort(stands, {}, [&](Vec3 feet) { return glm::distance(feet, current); });

    std::optional<PracticePose> result;
    double best = within;
    const Vec3 half{0, capsule.halfHeight, 0};
    for (Vec3 feet : stands) {
        if (expired()) break;
        const double away = std::hypot(target.x - feet.x, target.z - feet.z);
        if (away < 4 || away > 110 || collision.in_kill_volume(feet)) continue;
        const auto stand = collision.move(feet + half, {}, capsule, true);
        if (!stand.grounded || glm::distance(stand.center, feet + half) > .05) continue;
        feet = stand.center - half;

        const double yaw = std::atan2(feet.x - target.x, feet.z - target.z);
        const Vec3 eye = feet + Vec3{0, eye_height, 0};
        const auto miss = [&](av::sim::ViewAngles view) {
            const auto path = av::sim::incendiary_path(eye, view, projectiles);
            return path.landing ? glm::distance(*path.landing, target) : std::numeric_limits<double>::infinity();
        };
        for (const double offset : {0., -4., 4., -8., 8.}) {
            for (double pitch = -25; pitch <= 82 && !expired(); pitch += 3) {
                av::sim::ViewAngles aim{yaw + offset * radians, pitch * radians};
                double error = miss(aim);
                if (error > best + 2) continue;
                for (const double step : {1., .4, .15}) {
                    const auto before = aim;
                    for (const auto& [x, y] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                        if (expired()) break;
                        const av::sim::ViewAngles test{before.yaw + x * step * radians,
                                                      before.pitch + y * step * radians};
                        if (const auto next = miss(test); next < error) {
                            error = next;
                            aim = test;
                        }
                    }
                }
                if (error < best) {
                    result = PracticePose{feet, aim, true};
                    best = error;
                }
                if (best <= .25) return result;
            }
        }
    }
    return stop.stop_requested() ? std::nullopt : result;
}

} // namespace aimval
