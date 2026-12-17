#include "../client/kill_banner.hpp"

#include <d3d11.h>
#include <doctest/doctest.h>
#include <wrl/client.h>

namespace {

Microsoft::WRL::ComPtr<ID3D11Device> make_device()
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, nullptr))) {
        return {};
    }
    return device;
}

} // namespace

TEST_CASE("kill banner config returns the exported Primordium banner")
{
    const auto device = make_device();
    REQUIRE(device.Get());
    aimval::KillBanner banner(device.Get(), std::filesystem::path(AV_TEST_SOURCE_ROOT));

    const auto hellfire = banner.config_for("hellfire");
    CHECK(hellfire.primary[0] == doctest::Approx(0.991102f));
    CHECK(hellfire.primary[1] == doctest::Approx(0.152926f));
    CHECK(hellfire.primary[2] == doctest::Approx(0.052861f));
    CHECK(hellfire.frame_primary);
    CHECK(hellfire.ring_primary);
    CHECK_FALSE(hellfire.pip_primary);
    CHECK_FALSE(hellfire.emblem_primary);
    CHECK(hellfire.pip_radius_fraction == doctest::Approx(152.f / 256.f));

    const auto ninja = banner.config_for("ninja");
    CHECK(ninja.primary[0] == doctest::Approx(0.093059f));
    CHECK(ninja.primary[2] == doctest::Approx(1.0f));
    CHECK(ninja.pip_radius_fraction == doctest::Approx(180.f / 256.f));

    const auto rose = banner.config_for("rose");
    CHECK(rose.primary[0] == doctest::Approx(0.947307f));
    CHECK(rose.pip_radius_fraction == doctest::Approx(140.f / 256.f));

    // KillBannerData_Fallen: PrimaryColor 46A78D, KillWheel_Slice_Radius 140.
    const auto fallen = banner.config_for("fallen");
    CHECK(fallen.primary[1] == doctest::Approx(0.38643f));
    CHECK(fallen.frame_primary);
    CHECK(fallen.pip_radius_fraction == doctest::Approx(140.f / 256.f));

    // Skins without a banner family keep the default green config.
    const auto fallback = banner.config_for("missing-banner");
    CHECK(fallback.primary[0] == doctest::Approx(0.06301f));
    CHECK(fallback.primary[1] == doctest::Approx(1.0f));
    CHECK(fallback.primary[2] == doctest::Approx(0.520996f));
}
