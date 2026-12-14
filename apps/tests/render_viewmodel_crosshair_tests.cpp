#include "crosshair.hpp"
#include "shader_bytecode.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <future>

TEST_CASE("shader bytecode is shared across concurrent loads and keyed by entry and profile")
{
    constexpr auto source = R"(
        float4 red() : SV_Target { return float4(1, 0, 0, 1); }
        float4 blue() : SV_Target { return float4(0, 0, 1, 1); }
    )";
    av::ShaderBytecode cache(source, "buy shader cache test");
    auto concurrent = std::async(std::launch::async, [&] { return cache.get("red", "ps_5_0"); });
    const auto red = cache.get("red", "ps_5_0");
    REQUIRE(red->GetBufferSize() > 0);
    CHECK(concurrent.get().GetBufferPointer() == red.GetBufferPointer());
    CHECK(cache.get("red", "ps_5_0").GetBufferPointer() == red.GetBufferPointer());
    CHECK(cache.get("red", "ps_4_0").GetBufferPointer() != red.GetBufferPointer());
    CHECK(cache.get("blue", "ps_5_0").GetBufferPointer() != red.GetBufferPointer());
}

TEST_CASE("rendered crosshair uses imported ADS and error settings")
{
    const nlohmann::json profile{
        {"advancedOptions", true}, {"adsUsePrimary", false},
        {"ads", {
            {"colorIndex", 8}, {"customColor", "#0a80ff"}, {"outlines", false},
            {"innerOffset", 4.f}, {"innerMovementError", true}, {"innerMovementErrorScale", 2},
            {"innerFiringError", true}, {"innerFiringErrorScale", .5f},
            {"innerVerticalSeparate", true}, {"innerVerticalLength", 10}, {"outerLines", false},
        }},
    };
    av::CrosshairInput input;
    input.ads = true;
    input.movement_error_px = 3;
    input.firing_error_px = 4;
    input.fade = .5f;
    const auto result = av::crosshair_rects(profile, input);
    REQUIRE(result.size() == 4);
    CHECK(result[1].bounds[0] == 12);
    CHECK(result[2].bounds[1] == -22);
    CHECK(result[2].color[3] == doctest::Approx(.4f));
    CHECK(result[2].color[1] == doctest::Approx(128.f / 255));
    CHECK(av::sniper_scope(L"warden"));
    CHECK(av::sniper_scope(L"tourdeforce"));
    CHECK_FALSE(av::sniper_scope(L"bandit"));
}
