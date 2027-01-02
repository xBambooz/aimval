#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {
namespace crosshair_code {

struct Field {
    std::string_view key, setting;
    double fallback, max = 0;
};

inline constexpr Field general[]{
    {"p", "adsUsePrimary", 1}, {"c", "primaryOnShotguns", 0}, {"s", "advancedOptions", 0},
};
inline constexpr Field primary_flags[]{
    {"f", "fadeWithFiringError", 1}, {"s", "showSpectatedCrosshair", 1},
};
inline constexpr Field primary[]{
    {"c", "colorIndex", 0, 8}, {"h", "outlines", 1},
    {"t", "outlineThickness", 1, 6}, {"o", "outlineOpacity", .5, 1},
    {"d", "centerDot", 0}, {"z", "centerDotThickness", 2, 6}, {"a", "centerDotOpacity", 1, 1},
    {"m", "overrideErrorOffset", 0},
    {"0b", "innerLines", 1}, {"0t", "innerThickness", 2, 10}, {"0l", "innerLength", 6, 20},
    {"0v", "innerVerticalLength", 6, 20}, {"0g", "innerVerticalSeparate", 0},
    {"0o", "innerOffset", 3, 20}, {"0a", "innerOpacity", .8, 1},
    {"0m", "innerMovementError", 0}, {"0f", "innerFiringError", 1},
    {"0s", "innerMovementErrorScale", 1, 3}, {"0e", "innerFiringErrorScale", 1, 3},
    {"1b", "outerLines", 1}, {"1t", "outerThickness", 2, 10}, {"1l", "outerLength", 2, 10},
    {"1v", "outerVerticalLength", 2, 10}, {"1g", "outerVerticalSeparate", 0},
    {"1o", "outerOffset", 10, 40}, {"1a", "outerOpacity", .35, 1},
    {"1m", "outerMovementError", 1}, {"1f", "outerFiringError", 1},
    {"1s", "outerMovementErrorScale", 1, 3}, {"1e", "outerFiringErrorScale", 1, 3},
};
inline constexpr Field sniper[]{
    {"c", "sniperColorIndex", 7, 8}, {"d", "sniperCenterDot", 1},
    {"s", "sniperDotThickness", 1, 4}, {"o", "sniperDotOpacity", .75, 1},
};

inline bool hex(std::string_view value)
{
    return std::ranges::all_of(value, [](unsigned char c) { return std::isxdigit(c); });
}

inline std::optional<double> number(std::string_view value)
{
    double result{};
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result)) return std::nullopt;
    return result;
}

} // namespace crosshair_code

inline std::optional<nlohmann::json> decode_crosshair_code(std::string_view input)
{
    using namespace crosshair_code;
    if (input.size() > 2048) return std::nullopt;
    std::string text;
    for (unsigned char c : input) if (!std::isspace(c)) text += static_cast<char>(c);
    std::vector<std::string_view> tokens;
    for (std::string_view rest = text; !rest.empty();) {
        const auto cut = rest.find(';');
        tokens.push_back(rest.substr(0, cut));
        if (cut == rest.npos) break;
        rest.remove_prefix(cut + 1);
    }
    if (tokens.empty() || tokens.front() != "0") return std::nullopt;

    using Json = nlohmann::json;
    Json root = Json::object();
    Json ads = Json::object();
    Json* target = &root;
    char section{};
    bool has_primary = false;
    bool has_ads = false;
    bool has_sniper = false;
    std::array<bool, 3> custom{};
    for (std::size_t i = 1; i < tokens.size();) {
        const auto key = tokens[i++];
        if (key == "P" || key == "A" || key == "S") {
            auto& seen = key == "P" ? has_primary : key == "A" ? has_ads : has_sniper;
            if (seen) return std::nullopt;
            seen = true;
            section = key.front();
            target = section == 'A' ? &ads : &root;
            continue;
        }
        if (key.empty() || i == tokens.size()) return std::nullopt;
        const auto value = tokens[i++];
        const Field* field = nullptr;
        const auto find = [&](const auto& fields) {
            const auto it = std::ranges::find(fields, key, &Field::key);
            if (it != std::end(fields)) field = it;
        };
        if (section == 0) find(general);
        else if (section == 'S') find(sniper);
        else {
            find(primary);
            if (section == 'P' && !field) find(primary_flags);
        }
        if (field) {
            const auto v = number(value);
            if (!v || (!field->max && *v != 0 && *v != 1)) return std::nullopt;
            if (!field->max) (*target)[field->setting] = *v != 0;
            else if (key == "c") (*target)[field->setting] = int(std::clamp(std::round(*v), 0., 8.));
            else (*target)[field->setting] = std::clamp(*v, 0., field->max);
        } else if ((key == "u" && (section == 'P' || section == 'A')) ||
                   (key == "t" && section == 'S')) {
            if ((value.size() != 6 && value.size() != 8) || !hex(value)) return std::nullopt;
            std::string color = "#" + std::string(value.substr(0, 6));
            std::ranges::transform(color, color.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            (*target)[section == 'S' ? "sniperColor" : "color"] = std::move(color);
        } else if (key == "b" && section != 0) {
            if (value != "0" && value != "1") return std::nullopt;
            custom[section == 'S' ? 2 : section == 'A' ? 1 : 0] = value == "1";
        } else if (!number(value)) {
            return std::nullopt;
        }
    }
    if (!has_primary) return std::nullopt;
    for (auto* node : {&root, &ads}) {
        if (custom[node == &ads]) (*node)["colorIndex"] = 8;
        for (const std::string line : {"inner", "outer"}) {
            if (node->contains(line + "VerticalLength") && !node->contains(line + "VerticalSeparate")) {
                (*node)[line + "VerticalSeparate"] = node->at(line + "VerticalLength").get<double>() !=
                    node->value(line + "Length", line == "inner" ? 6. : 2.);
            }
        }
    }
    if (custom[2]) root["sniperColorIndex"] = 8;
    if (has_ads) root["ads"] = std::move(ads);
    return root;
}

inline std::string encode_crosshair_code(const nlohmann::json& profile)
{
    using namespace crosshair_code;
    std::string result = "0";
    const auto add = [&](std::string_view key, std::string_view value) {
        result += ';'; result += key; result += ';'; result += value;
    };
    const auto write = [&](const auto& fields, const auto& config) {
        for (const auto& field : fields) {
            if (!field.max) {
                add(field.key, config.value(field.setting, field.fallback != 0) ? "1" : "0");
            } else {
                double fallback = field.fallback;
                if (field.key == "0v") fallback = config.value("innerLength", fallback);
                if (field.key == "1v") fallback = config.value("outerLength", fallback);
                const double value = std::clamp(config.value(field.setting, fallback), 0., field.max);
                std::array<char, 40> buffer{};
                const auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
                if (converted.ec == std::errc{}) {
                    add(field.key, {buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data())});
                }
            }
        }
    };
    const auto color = [&](const auto& config, const char* field, const char* legacy, const char* key) {
        const auto value = config.value(field, config.value(legacy, std::string{"#ffffff"}));
        if (value.size() == 7 && value.front() == '#' && hex(std::string_view(value).substr(1))) {
            std::string rgba = value.substr(1) + "FF";
            std::ranges::transform(rgba, rgba.begin(), [](unsigned char c) { return char(std::toupper(c)); });
            add(key, rgba);
        }
    };
    write(general, profile);
    result += ";P";
    write(primary, profile);
    write(primary_flags, profile);
    color(profile, "color", "customColor", "u");
    result += ";A";
    const auto ads = profile.find("ads");
    const auto defaults = nlohmann::json::object();
    const bool independent_ads = profile.value("advancedOptions", false) && !profile.value("adsUsePrimary", true);
    const auto& ads_config = ads != profile.end() && ads->is_object() ? *ads :
        independent_ads ? profile : defaults;
    write(primary, ads_config);
    color(ads_config, "color", "customColor", "u");
    result += ";S";
    write(sniper, profile);
    color(profile, "sniperColor", "sniperCustomColor", "t");
    return result;
}

} // namespace aimval
