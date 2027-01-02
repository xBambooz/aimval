#pragma once

#include "chat_color.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <map>
#include <string>

namespace aimval {

struct NameMotion {
    static constexpr int min_speed = 25, max_speed = 200, min_scale = 50, max_scale = 200;
    int speed = 100, scale = 100;
    bool right = true;
    bool operator==(const NameMotion&) const = default;
};

struct NameGradient {
    std::array<std::uint32_t, 3> colors{};
    NameMotion motion{};
    bool animated{};
    bool operator==(const NameGradient&) const = default;
    constexpr auto& operator[](std::size_t i) { return colors[i]; }
    constexpr auto operator[](std::size_t i) const { return colors[i]; }
};
using NameGradients = std::map<std::string, NameGradient, std::less<>>;

inline constexpr std::array<NameGradient, 3> name_gradient_presets{{
    {{0xff999c, 0xffc193, 0xffed9c}},
    {{0x90dfbc, 0x90c9ff, 0xc2eaff}},
    {{0xe6ff94, 0xa4f49c, 0x90e8da}},
}};

inline void read_name_motion(NameGradient& gradient, const nlohmann::json& motion)
{
    if (!gradient[0] || !motion.is_object()) return;
    const auto read = [&](const char* field, int low, int high) {
        const auto value = motion.find(field);
        if (value == motion.end() || !value->is_number_integer()) return 0;
        const auto number = value->get<double>();
        return number >= low && number <= high ? static_cast<int>(number) : 0;
    };
    const auto speed = read("speed", NameMotion::min_speed, NameMotion::max_speed);
    const auto scale = read("scale", NameMotion::min_scale, NameMotion::max_scale);
    const auto direction = motion.find("direction");
    if (speed && scale && direction != motion.end() && (*direction == "left" || *direction == "right")) {
        gradient.motion = {speed, scale, *direction == "right"};
        const auto enabled = motion.find("enabled");
        gradient.animated = enabled == motion.end() || *enabled == true;
    }
}

inline NameGradient read_name_gradient(const nlohmann::json& node)
{
    if (!node.is_array() || node.size() != 3) return {};
    NameGradient colors{};
    for (std::size_t i = 0; i < colors.colors.size(); ++i) {
        if (!node[i].is_number_unsigned()) return {};
        const auto rgb = node[i].get<std::uint64_t>();
        if (rgb > 0xffffff || !readable_chat_color(static_cast<std::uint32_t>(rgb))) return {};
        colors[i] = static_cast<std::uint32_t>(rgb);
    }
    return colors;
}

inline NameGradients read_name_gradients(const nlohmann::json& result, const char* field, const char* motion_field)
{
    NameGradients styles;
    const auto node = result.find(field);
    if (node == result.end() || !node->is_object()) return styles;
    const auto motion = result.find(motion_field);
    for (auto it = node->begin(); it != node->end(); ++it) {
        auto style = read_name_gradient(*it);
        if (!style[0]) continue;
        if (motion != result.end() && motion->is_object()) {
            if (const auto found = motion->find(it.key()); found != motion->end()) read_name_motion(style, *found);
        }
        styles.emplace(it.key(), style);
    }
    return styles;
}

inline double name_gradient_phase(const NameGradient& style, double seconds)
{
    // At 100% one full cycle takes six seconds.
    const double turns = seconds * style.motion.speed / 600.0;
    const double phase = (turns - std::floor(turns)) * 2.0;
    return style.motion.right ? -phase : phase;
}

inline float moving_gradient_position(float position, float scale, double phase)
{
    // Mirror the stops so the last and first samples meet without a jump.
    const double x = position * scale + phase;
    const double wave = x - 2.0 * std::floor(x * .5);
    return static_cast<float>(1.0 - std::abs(wave - 1.0));
}

inline std::uint32_t gradient_rgb(const NameGradient& gradient, float position)
{
    constexpr float middle = .35f;
    const int start = position < middle ? 0 : 1;
    const float amount = std::clamp(start == 0 ? position / middle : (position - middle) / (1 - middle), 0.f, 1.f);
    std::uint32_t rgb = 0;
    for (int shift : {16, 8, 0}) {
        const float from = float((gradient[start] >> shift) & 255);
        const float to = float((gradient[start + 1] >> shift) & 255);
        rgb |= static_cast<std::uint32_t>(std::lround(std::lerp(from, to, amount))) << shift;
    }
    return rgb;
}

} // namespace aimval
