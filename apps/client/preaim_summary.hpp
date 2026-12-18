#pragma once

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <utility>

namespace av::client {

struct PreaimSummary {
    int score;
    std::optional<double> placement;
    std::optional<int> height;
    std::size_t counted;
};

[[nodiscard]] inline std::optional<PreaimSummary> summarize_preaim(const nlohmann::json& result)
{
    if (!result.is_object()) return std::nullopt;
    constexpr std::array<std::pair<double, double>, 5> knots{{
        {1.5, 100}, {3, 80}, {6, 50}, {10, 20}, {14, 0}
    }};
    double sum = 0;
    std::size_t counted = 0;
    const auto encounters = result.find("encounters");
    if (encounters != result.end() && encounters->is_array()) {
        for (const auto& encounter : *encounters) {
            if (!encounter.is_object()) continue;
            const auto skip = encounter.find("skip");
            if (skip != encounter.end() && !skip->is_null() && *skip != false) continue;
            const auto angle = encounter.find("totalDeg");
            if (angle == encounter.end() || !angle->is_number()) continue;
            const double deg = angle->get<double>();
            if (!std::isfinite(deg)) continue;
            double points = knots.back().second;
            if (deg <= knots.front().first) points = knots.front().second;
            else for (std::size_t i = 1; i < knots.size(); ++i) {
                if (deg <= knots[i].first) {
                    const auto [x0, y0] = knots[i - 1];
                    const auto [x1, y1] = knots[i];
                    points = y0 + (deg - x0) * (y1 - y0) / (x1 - x0);
                    break;
                }
            }
            sum += points;
            ++counted;
        }
    }
    std::optional<double> placement;
    if (counted >= 2) placement = sum / static_cast<double>(counted);
    std::optional<int> height;
    const auto seconds = result.find("countedSeconds");
    const auto ok = result.find("ok");
    if (seconds != result.end() && seconds->is_number() && ok != result.end() && ok->is_number()) {
        const double duration = seconds->get<double>();
        const double share = ok->get<double>();
        if (std::isfinite(duration) && duration >= 1 && std::isfinite(share) && share >= 0 && share <= 1)
            height = static_cast<int>(std::round(share * 100));
    }
    if (!placement && !height) return std::nullopt;
    const int score = placement && height ? static_cast<int>(std::round(.7 * *placement + .3 * *height))
        : placement ? static_cast<int>(std::round(*placement)) : *height;
    return PreaimSummary{score, placement, height, counted};
}

}
