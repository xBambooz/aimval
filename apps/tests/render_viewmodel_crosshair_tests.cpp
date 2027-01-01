#include "crosshair.hpp"
#include "../client/drill_session.hpp"
#include "../client/shader_once.hpp"
#include "shader_bytecode.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <future>
#include <numbers>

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

TEST_CASE("client shader cache shares bytecode and preserves compile flags")
{
    constexpr char source[] = "float4 main() : SV_Target { return float4(.25, .5, .75, 1); }";
    const auto compile = [&](UINT flags) {
        Microsoft::WRL::ComPtr<ID3DBlob> bytecode;
        av::client::compile_shader_once(source, sizeof(source) - 1, "shader cache test",
                                        "main", "ps_5_0", flags, &bytecode, nullptr);
        return bytecode;
    };
    auto concurrent = std::async(std::launch::async, [&] { return compile(0); });
    const auto plain = compile(0);
    REQUIRE(plain);
    CHECK(concurrent.get().Get() == plain.Get());

    const auto debug = compile(D3DCOMPILE_DEBUG);
    REQUIRE(debug);
    CHECK(debug->GetBufferSize() > plain->GetBufferSize());
}

TEST_CASE("session crosshair fades only the upper inner line with recoil pitch")
{
    const auto input = [](double degrees) {
        av::sim::WeaponState gun{};
        gun.shotRecoil.pitch = degrees * std::numbers::pi / 180;
        return aimval::SessionPresentation({}, gun, 0).crosshair;
    };
    CHECK(input(-1).fade == 0);
    CHECK(input(0).fade == 0);
    CHECK(input(3).fade == 1);
    CHECK(input(4).fade == 1);
    nlohmann::json profile{{"innerOpacity", 1.f}, {"outerLines", false}, {"outlineOpacity", .5f}};
    const auto parts = av::crosshair_rects(profile, input(1.5));
    REQUIRE(parts.size() == 8);
    CHECK(parts[2].color[3] == doctest::Approx(.25f));
    CHECK(parts[6].color[3] == doctest::Approx(.5f));
    CHECK(parts[7].color[3] == 1);
    CHECK(av::crosshair_rects(profile, input(3)).size() == 6);
    profile["fadeWithFiringError"] = false;
    const auto disabled = av::crosshair_rects(profile, input(3));
    REQUIRE(disabled.size() == 8);
    CHECK(disabled[6].color[3] == 1);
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

TEST_CASE("rendered crosshair matches the zero-offset Valorant dot profile")
{
    nlohmann::json profile{
        {"centerDot", true}, {"centerDotThickness", 2}, {"centerDotOpacity", 1},
        {"innerLines", true}, {"innerLength", 2}, {"innerThickness", 2},
        {"innerOffset", 0}, {"innerOpacity", 1}, {"innerFiringError", false},
        {"outerLines", false}, {"outlines", true}, {"outlineOpacity", .81f},
    };
    const auto parts = av::crosshair_rects(profile, {});
    REQUIRE(parts.size() == 2);
    const std::array<float, 4> dot{-1, -1, 1, 1};
    CHECK(parts.back().bounds == dot);
    CHECK(parts.back().color[3] == 1);

    profile["innerOffset"] = 1;
    CHECK(av::crosshair_rects(profile, {}).size() == 10);
}
