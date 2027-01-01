#include "../client/weapon_wheel_layout.hpp"
#include "../client/hud_render_cache.hpp"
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

TEST_CASE("HUD sprite runs preserve alpha order and upload reuse compares exact per-instance bytes")
{
    HudSpriteBatch<int> batch;
    const auto a = hud_sprite_instance({10, 20, 30, 40}, 1920, 1080, {1, 1, 1, .5f});
    const auto b = hud_sprite_instance({20, 30, 40, 50}, 1920, 1080, {.5f, 1, 1, .7f},
                                       .2f, true, true);
    batch.append(1, a);
    batch.append(1, b);
    batch.append(2, a);
    batch.append(1, b); // not merged across a different texture
    batch.append(0, a); // missing sprite
    REQUIRE(batch.instances().size() == 4);
    REQUIRE(batch.runs().size() == 3);
    CHECK(batch.runs()[0].first == 0);
    CHECK(batch.runs()[0].count == 2);
    CHECK(batch.runs()[1].texture == 2);
    CHECK(batch.runs()[2].first == 3);
    CHECK_FALSE(batch.upload_matches());
    batch.remember_upload();
    CHECK(batch.upload_matches());

    batch.begin();
    batch.append(3, a);
    batch.append(3, b);
    batch.append(3, a);
    batch.append(3, b);
    CHECK(batch.upload_matches()); // texture selection is live, instance bytes unchanged
    REQUIRE(batch.runs().size() == 1);
    CHECK(batch.runs()[0].texture == 3);
    batch.begin();
    batch.append(3, a);
    batch.append(3, b);
    batch.append(3, a);
    auto changed = b;
    changed.tint[3] = .71f;
    batch.append(3, changed);
    CHECK_FALSE(batch.upload_matches());
    batch.remember_upload();
    batch.invalidate_upload(); // device allocation/map failure
    CHECK_FALSE(batch.upload_matches());
}

TEST_CASE("HUD exact upload and text metrics invalidate immediately on value, size or font changes")
{
    HudExactUploadCache<HudSpriteInstance> upload;
    auto value = hud_sprite_instance({10, 20, 30, 40}, 1920, 1080, {1, 1, 1, 1});
    CHECK_FALSE(upload.matches(value));
    upload.remember(value);
    CHECK(upload.matches(value));
    value.xform[1] = -0.f; // exact byte difference, not numerical equality
    CHECK_FALSE(upload.matches(value));
    upload.remember(value);
    upload.invalidate();
    CHECK_FALSE(upload.matches(value));

    HudLabelCache<int> label;
    HudWorkStats stats;
    int font_a{}, font_b{};
    const auto fmt = [](int n) { return std::to_string(n); };
    const auto measure = [](const std::string& text) { return std::array{float(text.size() * 12), 18.f}; };
    CHECK(label.get(100, &font_a, 18, fmt, measure, &stats).text == "100");
    CHECK(label.get(100, &font_a, 18, fmt, measure, &stats).extent[0] == 36.f);
    CHECK(stats.label_formats == 1);
    CHECK(stats.label_measures == 1);
    CHECK(stats.label_hits == 1);
    CHECK(label.get(99, &font_a, 18, fmt, measure, &stats).text == "99");
    CHECK(label.get(99, &font_b, 18, fmt, measure, &stats).text == "99");
    CHECK(label.get(99, &font_b, 24, fmt, measure, &stats).text == "99");
    CHECK(stats.label_formats == 2);
    CHECK(stats.label_measures == 4);

    HudLabelCache<std::string> key;
    const auto format_key = [](std::string_view k) { return std::string(k); };
    CHECK(key.get(std::string_view("C"), &font_a, 10, format_key, measure).text == "C");
    CHECK(key.get(std::string_view("MOUSE4"), &font_a, 10, format_key, measure).text == "MOUSE4");
}
