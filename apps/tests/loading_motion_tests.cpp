#include "loading_motion.hpp"

#include <doctest/doctest.h>

using namespace aimval::loading;

TEST_CASE("Local loading uses one clock for fill and hold across slow frames")
{
    CHECK(local_fill(-1.0) == 0.f);
    CHECK(local_fill(450.0) == doctest::Approx(0.5f));
    CHECK(local_fill(900.0) == 1.f);
    CHECK_FALSE(local_complete(1179.0));
    CHECK(local_complete(1180.0));
    CHECK(local_fill(4000.0) == 1.f);
    CHECK(local_complete(4000.0));
}

TEST_CASE("staging frames keep the local fill and leave online work unknown")
{
    CHECK(stage_fill(-1.0, true) == 0.f);
    CHECK(stage_fill(450.0, true) == doctest::Approx(0.5f));
    CHECK(stage_fill(900.0, true) == 1.f);
    CHECK(stage_fill(0.0, false) == -1.f);
    CHECK(stage_fill(5000.0, false) == -1.f);
}

TEST_CASE("loading sweep crosses the track in 1.1 s")
{
    CHECK(sweep_percent(0.f, true) == doctest::Approx(-100.f));
    CHECK(sweep_percent(0.55f, true) == doctest::Approx(65.f));
    CHECK(sweep_percent(1.1f, true) == doctest::Approx(-100.f));
    CHECK(sweep_percent(0.55f + 1.1f, true) == doctest::Approx(65.f));
    CHECK(sweep_percent(0.4f, false) == doctest::Approx(0.f));
}

TEST_CASE("loading sweep stays inside both track edges")
{
    for (int ms = 0; ms <= 1100; ++ms) {
        const auto [left, right] = visible_sweep(ms / 1000.f, true);
        CHECK(left >= 0.f);
        CHECK(left <= right);
        CHECK(right <= 1.f);
        CHECK(right - left <= .45001f);
    }
    CHECK(visible_sweep(.1f, true).left == 0.f);
    CHECK(visible_sweep(.9f, true).right == 1.f);
    CHECK(visible_sweep(.9f, false).right == doctest::Approx(.45f));
}
