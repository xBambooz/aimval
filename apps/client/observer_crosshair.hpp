#pragma once

#include <nlohmann/json.hpp>
#include <cmath>
#include <iterator>
#include <string>
#include <string_view>

namespace aimval {
// Only renderer settings travel to spectators. Keep profile names and other local metadata private.
inline constexpr const char* observer_fields[] = {
    "advancedOptions", "adsUsePrimary", "primaryOnShotguns", "fadeWithFiringError",
    "sniperCenterDot", "overrideErrorOffset", "centerDot", "outlines",
    "innerLines", "innerVerticalSeparate", "innerMovementError", "innerFiringError",
    "outerLines", "outerVerticalSeparate", "outerMovementError", "outerFiringError",
    "colorIndex", "sniperColorIndex", "sniperDotThickness", "sniperDotOpacity",
    "centerDotThickness", "centerDotOpacity", "outlineThickness", "outlineOpacity",
    "innerLength", "innerVerticalLength", "innerThickness", "innerOpacity",
    "innerMovementErrorScale", "innerFiringErrorScale", "innerOffset",
    "outerLength", "outerVerticalLength", "outerThickness", "outerOpacity",
    "outerMovementErrorScale", "outerFiringErrorScale", "outerOffset",
    "color", "customColor", "sniperColor", "sniperCustomColor"
};

inline std::string encode_observer_crosshair(const nlohmann::json& profile)
{
    auto values = nlohmann::json::array();
    for (const auto* section : {&profile, profile.contains("ads") ? &profile.at("ads") : nullptr}) {
        if (!section || !section->is_object()) break;
        for (const auto* field : observer_fields) {
            const auto value = section->find(field);
            if (value == section->end()) values.push_back(nullptr);
            else if (value->is_number_float()) values.push_back(std::round(value->get<double>() * 100) / 100);
            else values.push_back(*value);
        }
    }
    return values.dump();
}

inline nlohmann::json decode_observer_crosshair(std::string_view wire)
{
    constexpr auto count = std::size(observer_fields);
    if (wire.empty() || wire.size() > 768) return nullptr;
    const auto values = nlohmann::json::parse(wire, nullptr, false);
    if (!values.is_array() || (values.size() != count && values.size() != 2 * count)) return nullptr;
    auto result = nlohmann::json::object();
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto& value = values[i];
        if (value.is_null()) continue;
        const auto field = i % count;
        if (field < 16 ? !value.is_boolean() : field < 38 ?
            (!value.is_number() || value.get<double>() < 0 || value.get<double>() > 100) :
            (!value.is_string() || value.get_ref<const std::string&>().size() > 9)) return nullptr;
        (i < count ? result : result["ads"])[observer_fields[field]] = value;
    }
    return result;
}
}
