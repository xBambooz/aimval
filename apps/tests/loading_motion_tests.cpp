#include "loading_motion.hpp"
#include "menu_theme.hpp"
#include "../client/drill_session.hpp"
#include "../client/minimap_site_label.hpp"
#include <doctest/doctest.h>
#include <limits>

using namespace aimval::loading;

TEST_CASE("Cinematic loading art zoom is bounded and never rewinds")
{
    CHECK(cinematic_zoom(-2.f, true) == 1.f);
    CHECK(cinematic_zoom(0.f, true) == 1.f);
    CHECK(cinematic_zoom(1.f, true) > 1.f);
    CHECK(cinematic_zoom(12.f, true) == doctest::Approx(max_art_zoom));
    CHECK(cinematic_zoom(600.f, true) == doctest::Approx(max_art_zoom));
    CHECK(cinematic_zoom(6.f, false) == 1.f);
    CHECK(cinematic_zoom(std::numeric_limits<float>::infinity(), true) == 1.f);
    float previous = 1.f;
    for (int i=0; i<60*30; ++i) {
        const auto z = cinematic_zoom(i / 60.f, true);
        CHECK(z >= previous);
        CHECK(z <= max_art_zoom);
        previous = z;
    }
}
TEST_CASE("Loading status follows actual readiness, not elapsed art time")
{
    CHECK(ready_marker(false) < 0.f);
    CHECK(ready_marker(true) == 1.f);
    CHECK(status_pulse(.5f, false) == 1.f);
    for (int i=0;i<100;++i) {
        const auto p = status_pulse(i / 60.f, true);
        CHECK(p >= .439f);
        CHECK(p <= 1.f);
    }
}
TEST_CASE("Loading and gameplay minimaps share exact site callout IDs")
{
    using aimval::minimap_site_letter;
    CHECK(minimap_site_letter("ascent:a-site") == 'A');
    CHECK(minimap_site_letter("ascent:b-site") == 'B');
    CHECK(minimap_site_letter("haven:c-site") == 'C');
    CHECK(minimap_site_letter("a-site") == char{});
    CHECK(minimap_site_letter("ascent:a-main") == char{});
    CHECK(minimap_site_letter("haven:d-site") == char{});
    CHECK(minimap_site_letter("haven:A-site") == char{});
}

TEST_CASE("Cinematic loading hero texture remains white under all menu themes")
{
    for (const auto& theme : aimval::themes) {
        const auto css = aimval::themed_asset("player.rcss",
            ".loading-photo { image-color: #ffffffff; }", theme);
        CHECK(css.ends_with(".loading-photo { image-color: #ffffffff; }\n"));
    }
}

TEST_CASE("Loading preview shares the real practice and arena scene loader")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    aimval::Drill practice;
    practice.id = "loading-practice-test";
    practice.name = "Practice";
    practice.map = "ascent";
    practice.type = "practice";
    practice.weapon = "vandal";
    practice.duration = 60;
    const auto plan = aimval::build_loading_drill_plan(root, practice, {});
    REQUIRE(plan.map);
    CHECK(*plan.map == practice.map);
    REQUIRE(plan.starts.size() == 1);
    CHECK(plan.bots.empty());

    aimval::Drill arena;
    arena.id = "aimval-arena";
    arena.name = "Arena";
    arena.file = "arena.json";
    const auto arena_plan = aimval::build_loading_drill_plan(root, arena, {});
    CHECK_FALSE(arena_plan.map);
    REQUIRE_FALSE(arena_plan.starts.empty());
    arena.map = "ascent"; // Catalog mismatch must not produce misleading art.
    CHECK_THROWS((void)aimval::build_loading_drill_plan(root, arena, {}));
}
