#include "crosshair.hpp"
#include "../../game/screens/crosshair_presets.hpp"
#include "../../game/services/crosshair_code.hpp"

#include <algorithm>
#include <cmath>
#include "../client/drill_session.hpp"
#include "../client/shader_once.hpp"
#include "shader_bytecode.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <d3d11.h>
#include <wrl/client.h>

#include <cstring>
#include <future>
#include <numbers>

namespace {

struct Pixels {
    std::array<std::uint32_t, 16 * 16> data{};
    // Red channel, relative to the screen centre.
    int at(int x, int y) const { return data[(y + 8) * 16 + x + 8] & 255; }
};

Pixels render_crosshair(const nlohmann::json& profile)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    D3D11_TEXTURE2D_DESC desc{16, 16, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                              D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11Texture2D> copy;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(image.Get(), nullptr, &target)));
    constexpr float white[4]{1, 1, 1, 1};
    context->ClearRenderTargetView(target.Get(), white);
    av::Crosshair(device.Get(), {}, false)
        .draw(context.Get(), target.Get(), 16, 16, profile, {});
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &copy)));
    context->CopyResource(copy.Get(), image.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    Pixels result;
    for (int y = 0; y < 16; ++y)
        std::memcpy(&result.data[y * 16],
                    static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, 64);
    context->Unmap(copy.Get(), 0);
    return result;
}

}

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
#ifdef _WIN32 // vkd3d-shader writes no debug info.
    CHECK(debug->GetBufferSize() > plain->GetBufferSize());
#endif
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
    REQUIRE(parts.size() == 10);
    const std::array<float, 4> dot{-1, -1, 1, 1};
    CHECK(parts.back().bounds == dot);
    CHECK(parts.back().color[3] == 1);

    // No arm shows: only the dot is white inside the black outline.
    const auto pixels = render_crosshair(profile);
    const auto within = [](int v, int half) { return v >= -half && v < half; };
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x)
            if (within(x, 1) || within(y, 1)) // the two arms
                CHECK((pixels.at(x, y) == 255) == (within(x, 1) && within(y, 1)));
}

TEST_CASE("a zero-gap plus without a center dot keeps a solid center")
{
    const nlohmann::json profile{
        {"innerLength", 4}, {"innerThickness", 2}, {"innerOffset", 0}, {"innerOpacity", 1},
        {"innerFiringError", false}, {"outerLines", false}, {"outlineOpacity", 1.f},
    };
    const auto pixels = render_crosshair(profile);
    for (int v = -4; v < 4; ++v) {
        CHECK(pixels.at(v, 0) == 255);
        CHECK(pixels.at(0, v) == 255);
    }
}

TEST_CASE("every dot size and outline thickness covers the lines around the dot")
{
    for (int size = 1; size <= 6; ++size)
        for (int edge = 1; edge <= 6; ++edge) {
            CAPTURE(size);
            CAPTURE(edge);
            const nlohmann::json profile{
                {"centerDot", true}, {"centerDotThickness", size}, {"innerLength", 1},
                {"innerThickness", 4}, {"innerOffset", 0}, {"innerOpacity", 1},
                {"innerFiringError", false}, {"outerLines", false},
                {"outlineThickness", edge}, {"outlineOpacity", 1.f},
            };
            const auto pixels = render_crosshair(profile);
            const int low = -(size / 2);
            for (int y = std::max(-8, low - edge); y < std::min(8, low + size + edge); ++y)
                for (int x = std::max(-8, low - edge); x < std::min(8, low + size + edge); ++x) {
                    const bool dot = x >= low && x < low + size && y >= low && y < low + size;
                    CHECK(pixels.at(x, y) == (dot ? 255 : 0));
                }
        }
}

TEST_CASE("1-4-0 dot crosshair draws VALORANT's white 2x2, black ring and soft outer edge")
{
    const nlohmann::json profile{
        {"centerDot", true}, {"centerDotThickness", 2}, {"centerDotOpacity", 1},
        {"innerLength", 1}, {"innerThickness", 4}, {"innerOffset", 0}, {"innerOpacity", 1},
        {"innerFiringError", false}, {"outerLines", false}, {"outlineOpacity", .77f},
    };
    const auto pixels = render_crosshair(profile);
    // Over white: 255 bare, 59 under one black layer, 14 under two.
    constexpr std::array<std::string_view, 8> expected{
        "........", "..++++..", ".+####+.", ".+#WW#+.",
        ".+#WW#+.", ".+####+.", "..++++..", "........"};
    for (int row = 0; row < 8; ++row)
        for (int column = 0; column < 8; ++column) {
            CAPTURE(row);
            CAPTURE(column);
            const char want = expected[row][column];
            const int value = pixels.at(column - 4, row - 4);
            CHECK(std::abs(value - (want == '+' ? 59 : want == '#' ? 14 : 255)) <= 1);
        }
}

TEST_CASE("crosshair preview rectangles match all gameplay color channels")
{
    const nlohmann::json dot{
        {"centerDot", true}, {"centerDotThickness", 2}, {"innerLength", 1},
        {"innerThickness", 4}, {"innerOffset", 0}, {"innerOpacity", 1},
        {"innerFiringError", false}, {"outerLines", false}, {"outlineOpacity", .77f},
    };
    const auto tenz = std::ranges::find(aimval::crosshair_presets, "TenZ",
                                        &aimval::CrosshairPreset::name);
    REQUIRE(tenz != std::end(aimval::crosshair_presets));
    const auto preset = aimval::decode_crosshair_code(tenz->code);
    REQUIRE(preset.has_value());
    auto no_dot = dot;
    no_dot["centerDot"] = false;
    for (const auto* profile : std::array<const nlohmann::json*, 3>{&dot, &*preset, &no_dot}) {
        CAPTURE(profile->dump());
        const auto parts = av::crosshair_draw_rects(*profile, {});
        REQUIRE_FALSE(parts.empty());
        const auto actual = render_crosshair(*profile);
        for (int y = -8; y < 8; ++y) {
            for (int x = -8; x < 8; ++x) {
                std::array<float, 3> preview{1, 1, 1};
                for (const auto& part : parts) {
                    const auto& bounds = part.bounds;
                    const auto& color = part.color;
                    if (x + .5f < bounds[0] || x + .5f >= bounds[2] ||
                        y + .5f < bounds[1] || y + .5f >= bounds[3]) {
                        continue;
                    }
                    const float alpha = std::round(color[3] * 255) / 255;
                    for (std::size_t channel = 0; channel < preview.size(); ++channel) {
                        preview[channel] = preview[channel] * (1 - alpha) +
                            std::round(color[channel] * 255) / 255 * alpha;
                    }
                }
                const auto pixel = actual.data[(y + 8) * 16 + x + 8];
                for (std::size_t channel = 0; channel < preview.size(); ++channel) {
                    CHECK(std::abs(int((pixel >> (8 * channel)) & 255) -
                                   int(std::lround(preview[channel] * 255))) <= 1);
                }
            }
        }
    }
}
