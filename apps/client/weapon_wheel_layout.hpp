#pragma once

#include <algorithm>
#include <vector>

namespace aimval {

// VALORANT weapon wheel (WBP_WeaponWheel_PC inside FirstPersonHUDPC, 1080 reference units, UMG
// scale = height / 1080): the stack is bottom right anchored 170 above the bottom edge and flush
// with the right edge. Each element (WBP_View_EquippableHUDElement_PC) is an icon and name box,
// right aligned 15 left of an 89 wide key box, with 2 of padding above and below. The key box
// holds a 28 wide ornament (line and chevron) with the selection diamond on it, then a 35 wide
// key cell. The icon scales down to fit 185 x 40; the name is 10 pt and the skin 8 pt. The
// fade out runs from 3.135 to 4.092 seconds after a slot change.
namespace wheel {
constexpr float bottom_inset = 170.f;
constexpr float key_box_w = 89.f;
constexpr float key_gap = 15.f;
constexpr float ornament_w = 28.f;
constexpr float pad_y = 2.f;
constexpr float icon_box_w = 185.f;
constexpr float icon_box_h = 40.f;
constexpr float name_px = 13.3f;
constexpr float skin_px = 10.7f;
constexpr float fade_start_seconds = 3.135f;
constexpr float fade_end_seconds = 4.092f;
constexpr float idle_alpha = 0.30f;
} // namespace wheel

struct WheelSlotInput {
    bool equipped{};
    bool has_skin{};
    float icon_w{}; // Texture pixels, 0 when the icon is missing.
    float icon_h{};
};

struct WheelRow {
    float top{};
    float icon_h{};
    float content_h{};
    float cy{};
    float total_h{};
};

struct WheelLayout {
    float column_alpha{1.f};
    float right_edge{};
    float ornament_left{};
    float ornament_w{};
    float line_x{};
    float icon_right{};
    float key_x{};
    float diamond_x{};
    std::vector<WheelRow> rows;
};

inline float wheel_icon_scale(float icon_w, float icon_h)
{
    if (icon_w <= 0.f || icon_h <= 0.f) return 1.f;
    return std::min({1.f, wheel::icon_box_w / icon_w, wheel::icon_box_h / icon_h});
}

inline float wheel_alpha(double seconds_since_slot_change)
{
    const double age = std::max(0.0, seconds_since_slot_change);
    if (age >= wheel::fade_end_seconds) return wheel::idle_alpha;
    if (age <= wheel::fade_start_seconds) return 1.f;
    const float t = static_cast<float>((age - wheel::fade_start_seconds) /
                                       (wheel::fade_end_seconds - wheel::fade_start_seconds));
    return 1.f - (1.f - wheel::idle_alpha) * t;
}

inline WheelLayout compute_wheel_layout(const std::vector<WheelSlotInput>& slots, unsigned width,
                                        unsigned height, float scale, double seconds_since_change)
{
    WheelLayout out;
    out.column_alpha = wheel_alpha(seconds_since_change);
    out.right_edge = static_cast<float>(width);
    out.ornament_w = wheel::ornament_w * scale;
    out.ornament_left = out.right_edge - wheel::key_box_w * scale;
    // The ornament texture keeps its line at 13.5 of 36 texels, the diamond is centered in the
    // ornament minus 7.5 of right padding, and the key cell starts 5 inside it plus 7 of padding.
    out.line_x = out.ornament_left + out.ornament_w * (13.5f / 36.f);
    out.diamond_x = out.ornament_left + (wheel::ornament_w - 7.5f) * .5f * scale;
    out.key_x = out.ornament_left + (wheel::ornament_w - 5.f + 7.f + 35.f * .5f) * scale;
    out.icon_right = out.right_edge - (wheel::key_box_w + wheel::key_gap) * scale;

    float total_h = 0.f;
    out.rows.reserve(slots.size());
    for (const auto& w : slots) {
        float icon_h = wheel::icon_box_h;
        if (w.icon_w > 0.f && w.icon_h > 0.f) icon_h = w.icon_h * wheel_icon_scale(w.icon_w, w.icon_h);
        const float names_h = w.equipped
            ? wheel::pad_y + wheel::name_px * 1.2f + (w.has_skin ? wheel::skin_px * 1.2f : 0.f)
            : 0.f;
        const float content_h = icon_h + names_h;
        const float row_total = (content_h + 2.f * wheel::pad_y) * scale;
        out.rows.push_back({total_h, icon_h * scale, content_h * scale, 0.f, row_total});
        total_h += row_total;
    }
    const float top_y = static_cast<float>(height) - wheel::bottom_inset * scale - total_h;
    for (auto& r : out.rows) {
        r.top += top_y;
        r.cy = r.top + r.total_h * .5f;
    }
    return out;
}

} // namespace aimval
