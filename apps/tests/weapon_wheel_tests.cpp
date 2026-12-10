#include "../client/weapon_wheel_layout.hpp"
#include <doctest/doctest.h>

using namespace aimval;

namespace {
std::vector<WheelSlotInput> loadout()
{
    return {{false, false, 304.f, 96.f}, {true, true, 188.f, 128.f}, {false, false, 420.f, 128.f}};
}
} // namespace

TEST_CASE("Weapon wheel sits flush right and 170 above the bottom at 1080p")
{
    const auto l = compute_wheel_layout(loadout(), 1920, 1080, 1.f, 0.0);
    CHECK(l.right_edge == doctest::Approx(1920.f));
    CHECK(l.icon_right == doctest::Approx(1920.f - 104.f));
    CHECK(l.line_x == doctest::Approx(1920.f - 89.f + 10.5f));
    const auto& last = l.rows.back();
    CHECK(last.top + last.total_h == doctest::Approx(1080.f - 170.f));
    // Unequipped rows are the icon scaled to fit 185 x 40 plus 2 of padding each side.
    CHECK(last.icon_h == doctest::Approx(40.f));
    CHECK(last.total_h == doctest::Approx(44.f));
    // The equipped row adds the 10 pt name and 8 pt skin lines under its icon.
    CHECK(l.rows[1].total_h == doctest::Approx(40.f + 2.f + 13.3f * 1.2f + 10.7f * 1.2f + 4.f));
    CHECK(l.rows[0].top + l.rows[0].total_h == doctest::Approx(l.rows[1].top));
}

TEST_CASE("Weapon wheel scales with height at 1440p")
{
    const auto a = compute_wheel_layout(loadout(), 1920, 1080, 1.f, 0.0);
    const auto b = compute_wheel_layout(loadout(), 2560, 1440, 1440.f / 1080.f, 0.0);
    const float k = 1440.f / 1080.f;
    CHECK(b.right_edge - b.icon_right == doctest::Approx((a.right_edge - a.icon_right) * k));
    CHECK(b.right_edge - b.key_x == doctest::Approx((a.right_edge - a.key_x) * k));
    for (std::size_t i = 0; i < a.rows.size(); ++i) {
        CHECK((1440.f - b.rows[i].top) == doctest::Approx((1080.f - a.rows[i].top) * k));
        CHECK(b.rows[i].total_h == doctest::Approx(a.rows[i].total_h * k));
    }
}

TEST_CASE("Weapon wheel fade follows the InFadeOut curve")
{
    CHECK(wheel_alpha(0.0) == doctest::Approx(1.f));
    CHECK(wheel_alpha(3.0) == doctest::Approx(1.f));
    CHECK(wheel_alpha(3.6135) < 1.f);
    CHECK(wheel_alpha(5.0) == doctest::Approx(wheel::idle_alpha));
}
