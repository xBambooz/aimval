#pragma once

#include "av/core/json.hpp"


#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace aimval {

// Data look for one default bullet tracer, loaded from data/tracers/tracers.json.
// Units are Valorant cm converted to AimVal meters by the extractor.
struct TracerColorKey {
    double t{};
    std::array<double, 3> rgb{1, 1, 1};
};

struct TracerAlphaKey {
    double t{};
    double alpha{1};
};

inline constexpr double tracer_presentation_seconds = .10;

struct TracerStyle {
    std::string id;
    bool view_3p{};
    bool depth_test{};
    bool approximate{};
    double lifetime{tracer_presentation_seconds};
    double particle_lifetime{};  // Source timing for normalized curves and strip frames.
    double width{.02};
    std::array<double, 2> start_alpha{1, 1};
    std::array<double, 3> start_color{1, 1, 1};
    // Each entry is one Cascade ColorScaleOverLife module. Modules multiply.
    std::vector<std::vector<TracerColorKey>> color_scales;
    std::vector<std::vector<TracerAlphaKey>> alpha_scales;
    std::vector<double> cycle{1};
    std::string profile_texture;
    std::string lut;
    // Material instance scalars used by the approximation.
    double exponent{1}, multiplier{1}, power{1};
    std::array<double, 3> param{0, 0, 0};
};

inline double tracer_particle_seconds(const TracerStyle& style)
{
    return std::max(style.lifetime, style.particle_lifetime);
}

// True when every alpha module is constant over life, so the beam is a flat strip.
inline bool tracer_flat_alpha(const TracerStyle& style)
{
    for (const auto& keys : style.alpha_scales) {
        if (keys.empty()) continue;
        const double first = keys.front().alpha;
        for (const auto& key : keys) {
            if (std::abs(key.alpha - first) > 1e-6) return false;
        }
    }
    return true;
}

// Only long, flat-alpha first-person defaults fade; silenced, sniper, third-person and
// custom effects keep their catalog alpha.
inline bool tracer_presentation_fade(const TracerStyle& style)
{
    return !style.view_3p && style.particle_lifetime > style.lifetime &&
           tracer_flat_alpha(style);
}

// Smooth full-to-zero fade over the visible window, 1 for effects without a fade.
inline double tracer_presentation_alpha(const TracerStyle& style, double age)
{
    if (!tracer_presentation_fade(style)) return 1;
    const double t = std::clamp(age / std::max(style.lifetime, 1e-6), 0., 1.);
    return 1 - t * t * (3 - 2 * t);
}

inline double tracer_curve_weight(double t, double last)
{
    if (t <= 0) return 0;
    if (t >= last) return last;
    return t;
}

inline std::array<double, 3> tracer_color_at(const TracerStyle& style, double age)
{
    const double t = std::clamp(age / std::max(tracer_particle_seconds(style), 1e-6), 0.0, 1.0);
    auto color = style.start_color;
    for (const auto& keys : style.color_scales) {
        if (keys.empty()) continue;
        std::array<double, 3> sample = keys.back().rgb;
        for (std::size_t i = 1; i < keys.size(); ++i) {
            if (t <= keys[i].t || i + 1 == keys.size()) {
                const double span = std::max(keys[i].t - keys[i - 1].t, 1e-9);
                const double u = std::clamp((t - keys[i - 1].t) / span, 0.0, 1.0);
                for (int c = 0; c < 3; ++c) {
                    sample[std::size_t(c)] = keys[i - 1].rgb[std::size_t(c)] +
                        (keys[i].rgb[std::size_t(c)] - keys[i - 1].rgb[std::size_t(c)]) * u;
                }
                break;
            }
        }
        for (int c = 0; c < 3; ++c) color[std::size_t(c)] *= sample[std::size_t(c)];
    }
    return color;
}

// Final HDR beam color. tracer_color_at already multiplies start_color, so apply it once
// and only add the material instance multiplier.
inline std::array<double, 3> tracer_beam_color(const TracerStyle& style, double age)
{
    const auto color = tracer_color_at(style, age);
    const double multiplier = std::max(style.multiplier, .0001);
    return {color[0] * multiplier, color[1] * multiplier, color[2] * multiplier};
}

inline double tracer_alpha_at(const TracerStyle& style, double age)
{
    const double t = std::clamp(age / std::max(tracer_particle_seconds(style), 1e-6), 0.0, 1.0);
    double alpha = 1;
    for (const auto& keys : style.alpha_scales) {
        if (keys.empty()) continue;
        double sample = keys.back().alpha;
        for (std::size_t i = 1; i < keys.size(); ++i) {
            if (t <= keys[i].t || i + 1 == keys.size()) {
                const double span = std::max(keys[i].t - keys[i - 1].t, 1e-9);
                const double u = std::clamp((t - keys[i - 1].t) / span, 0.0, 1.0);
                sample = keys[i - 1].alpha + (keys[i].alpha - keys[i - 1].alpha) * u;
                break;
            }
        }
        alpha *= sample;
    }
    return alpha;
}

inline std::uint32_t tracer_hash(std::uint64_t seed)
{
    seed = (seed ^ 0x9e3779b97f4a7c15ull) * 0xbf58476d1ce4e5b9ull;
    seed = (seed ^ (seed >> 27)) * 0x94d049bb133111ebull;
    return static_cast<std::uint32_t>(seed ^ (seed >> 31));
}

struct TracerCatalog {
    // Built-ins keep the data look valid before load() runs, including in tests and offline tools.
    TracerCatalog()
    {
        styles.emplace("tracer-1p", builtin("tracer-1p"));
        styles.emplace("tracer-3p", builtin_3p());
        styles.emplace("tracer-semi-1p", builtin("tracer-semi-1p"));
        styles["tracer-semi-1p"].cycle = {1};
    }

    std::unordered_map<std::string, TracerStyle> styles;
    std::unordered_map<std::string, std::string> weapons;
    std::unordered_map<std::string, std::string> skins;


    static TracerStyle builtin(const std::string& id)
    {
        TracerStyle style;
        style.id = id;
        style.particle_lifetime = .6;
        style.width = .02;
        style.start_alpha = {.8, 1};
        style.start_color = {1, 1, 1};
        style.color_scales = {{{0, {15, 3, .3}}, {1, {1, 1, 1}}}};
        style.alpha_scales = {{{0, 1}, {1, 1}}};
        style.cycle = {1, .1, .02, .02};
        return style;
    }

    static TracerStyle builtin_3p()
    {
        TracerStyle style = builtin("tracer-3p");
        style.view_3p = true;
        // The third-person material enables depth fade and its parent has no depth-disable
        // override, so the fallback keeps depth testing.
        style.depth_test = true;
        style.lifetime = .05;
        style.particle_lifetime = .05;
        style.width = .08;
        style.start_alpha = {.5, .8};
        style.color_scales = {{{0, {1, 1, 1}}, {1, {1, 1, 1}}}};
        style.cycle = {1, .1, .6, .1};
        return style;
    }

    static std::vector<TracerColorKey> read_color_keys(const nlohmann::json& value)
    {
        std::vector<TracerColorKey> keys;
        for (const auto& key : value) {
            if (!key.is_array() || key.size() < 4) continue;
            keys.push_back({key[0].get<double>(),
                            {key[1].get<double>(), key[2].get<double>(), key[3].get<double>()}});
        }
        return keys;
    }

    static std::vector<TracerAlphaKey> read_alpha_keys(const nlohmann::json& value)
    {
        std::vector<TracerAlphaKey> keys;
        for (const auto& key : value) {
            if (!key.is_array() || key.size() < 2) continue;
            keys.push_back({key[0].get<double>(), key[1].get<double>()});
        }
        return keys;
    }

    static TracerStyle read_style(const std::string& id, const nlohmann::json& value)
    {
        TracerStyle style;
        style.id = id;
        style.view_3p = value.value("view", std::string("1p")) == "3p";
        style.depth_test = value.value("depth_test", false);
        style.approximate = value.value("approximate", false);
        style.lifetime = value.value("lifetime", tracer_presentation_seconds);
        style.particle_lifetime = value.value("particle_lifetime", style.lifetime);
        // Previously exported rifle and pistol beams stored the 600 ms pool lifetime as visibility.
        if (!style.view_3p && !value.contains("particle_lifetime") && style.lifetime == .6)
            style.lifetime = tracer_presentation_seconds;
        style.width = value.value("width_m", .02);
        const auto alpha = value.value("start_alpha", std::array<double, 2>{1, 1});
        style.start_alpha = {alpha.at(0), alpha.at(1)};
        const auto color = value.value("start_color", std::array<double, 3>{1, 1, 1});
        style.start_color = {color.at(0), color.at(1), color.at(2)};
        for (const auto& curve : value.at("color_scale_over_life"))
            style.color_scales.push_back(read_color_keys(curve));
        for (const auto& curve : value.at("alpha_scale_over_life"))
            style.alpha_scales.push_back(read_alpha_keys(curve));
        style.cycle = value.value("intensity_cycle", std::vector<double>{1});
        if (style.cycle.empty()) style.cycle = {1};
        style.profile_texture = value.contains("profile_texture") &&
            value["profile_texture"].is_string() ? value["profile_texture"].get<std::string>() : std::string{};
        style.lut = value.contains("lut") && value["lut"].is_string()
            ? value["lut"].get<std::string>() : std::string{};
        if (const auto mi = value.find("mi"); mi != value.end()) {
            style.exponent = mi->value("exp", 1.0);
            style.multiplier = mi->value("mult", 1.0);
            style.power = mi->value("power", 1.0);
            const auto param = mi->value("param", std::array<double, 3>{0, 0, 0});
            style.param = {param.at(0), param.at(1), param.at(2)};
        }
        return style;
    }

    static TracerCatalog load(const std::filesystem::path& file,
                              [[maybe_unused]] const std::filesystem::path& local = {})
    {
        TracerCatalog catalog;
        std::ifstream stream(file, std::ios::binary);
        if (!stream) {
            std::fprintf(stderr, "tracers: %s missing, using built-in defaults once\n",
                         file.string().c_str());
            return catalog;
        }
        try {
            const auto doc = nlohmann::json::parse(stream);
            for (const auto& entry : doc.at("tracers").items()) {
                const auto& value = entry.value();
                catalog.styles[entry.key()] = read_style(entry.key(), value);
            }
            for (const auto& entry : doc.at("weapons").items())
                catalog.weapons[entry.key()] = entry.value().get<std::string>();
            for (const auto& entry : doc.at("skins").items())
                catalog.skins[entry.key()] = entry.value().get<std::string>();
        } catch (const std::exception& error) {
            std::fprintf(stderr, "tracers: cannot read %s (%s), using built-in defaults\n",
                         file.string().c_str(), error.what());
        }
        return catalog;
    }

    [[nodiscard]] const TracerStyle* find(std::string_view id) const
    {
        const auto it = styles.find(std::string(id));
        return it == styles.end() ? nullptr : &it->second;
    }

    [[nodiscard]] const TracerStyle* weapon_style(std::string_view weapon) const
    {
        if (const auto it = weapons.find(std::string(weapon)); it != weapons.end())
            return find(it->second);
        return find("tracer-1p");
    }

    [[nodiscard]] const TracerStyle* skin_style(std::string_view skin,
                                                std::string_view weapon) const
    {
        if (const auto it = skins.find(std::string(skin)); it != skins.end()) {
            if (const auto* style = find(it->second)) return style;
        }
        return weapon_style(weapon);
    }

    // Skins never replace the remote beam, so every remote shot shares this one.
    [[nodiscard]] const TracerStyle* enemy_style() const
    {
        if (const auto* style = find("tracer-3p")) return style;
        return find("tracer-1p");
    }

    // Silenced guns show no beam to anyone but the shooter.
    [[nodiscard]] bool enemy_visible(std::string_view weapon) const
    {
        const auto* style = weapon.empty() ? nullptr : weapon_style(weapon);
        return !style || style->id != "tracer-silent-1p";
    }

    // A remote beam has its own cycle. Semi-automatic guns stay at full strength.
    [[nodiscard]] double enemy_intensity(std::string_view weapon, std::uint32_t index) const
    {
        const auto* style = weapon.empty() ? nullptr : weapon_style(weapon);
        if (style && style->id == "tracer-semi-1p") return 1;
        const auto* enemy = enemy_style();
        return enemy ? intensity(*enemy, index) : 1;
    }

    // Consecutive shot index into the intensity cycle, as the blueprint names it.
    [[nodiscard]] static double intensity(const TracerStyle& style, std::uint32_t index)
    {
        if (style.cycle.empty()) return 1;
        return style.cycle[index % style.cycle.size()];
    }

    // Random start alpha seeded by the tracer id, as StartAlpha is a random range.
    [[nodiscard]] static float start_alpha(const TracerStyle& style, std::uint64_t tracer_id)
    {
        const double unit = tracer_hash(tracer_id) / 4294967296.0;
        return static_cast<float>(style.start_alpha[0] +
                                  (style.start_alpha[1] - style.start_alpha[0]) * unit);
    }
};

}  // namespace aimval
