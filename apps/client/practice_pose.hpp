#pragma once

#include "av/sim/movement.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <string_view>
#include <nlohmann/json.hpp>

namespace aimval {

struct PracticePose {
    av::sim::Vec3 feet;
    av::sim::ViewAngles view;
    bool incendiary{};
};

[[nodiscard]] inline nlohmann::json practice_lineup_file(std::string_view map, const PracticePose& pose)
{
    return {{"format", "aimval-lineup"}, {"version", 1}, {"map", map},
            {"feet", {pose.feet.x, pose.feet.y, pose.feet.z}},
            {"yaw", std::remainder(pose.view.yaw, 2 * std::numbers::pi)},
            {"pitch", pose.view.pitch}, {"incendiary", true}};
}

[[nodiscard]] inline std::optional<PracticePose> read_practice_lineup_file(
    const nlohmann::json& file, std::string_view map)
{
    if (!file.is_object() || !file.contains("format") || file["format"] != "aimval-lineup" ||
        !file.contains("version") || file["version"] != 1 || !file.contains("map") || file["map"] != nlohmann::json(map) ||
        !file.contains("incendiary") || file["incendiary"] != true) return {};
    const auto coords = file.find("feet");
    const auto yaw_value = file.find("yaw");
    const auto pitch_value = file.find("pitch");
    if (coords == file.end() || !coords->is_array() || coords->size() != 3 ||
        yaw_value == file.end() || !yaw_value->is_number() ||
        pitch_value == file.end() || !pitch_value->is_number()) return {};
    // Coordinate range from openVaim v2.0.0, app/lineups-store.js:26-32 (data/ui/upstream-license.txt).
    if (!std::ranges::all_of(*coords, [](const auto& value) {
            return value.is_number() && value >= -1000.0 && value <= 1000.0;
        })) return {};
    const auto feet = coords->get<std::array<double, 3>>();
    const auto yaw = yaw_value->get<double>();
    const auto pitch = pitch_value->get<double>();
    if (!(std::abs(yaw) <= 7.0) || !(std::abs(pitch) <= std::numbers::pi / 2)) return {};
    return PracticePose{{feet[0], feet[1], feet[2]}, {yaw, pitch}, true};
}

} // namespace aimval
