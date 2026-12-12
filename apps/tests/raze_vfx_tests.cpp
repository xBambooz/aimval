#include "../client/raze_vfx.hpp"

#include "av/core/file_layers.hpp"

#include <d3d11.h>
#include <stb_image_write.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <doctest/doctest.h>
#include <filesystem>
#include <vector>

namespace {

struct Target {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
};

constexpr unsigned kWidth = 640, kHeight = 360;
constexpr float kBackground[4]{0.08f, 0.10f, 0.12f, 1.0f};

// Reads the target back, writes it as a PNG and returns how many pixels left the background.
int lit_pixels(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* texture,
               const std::filesystem::path& png)
{
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4);
    for (unsigned row = 0; row < kHeight; ++row) {
        std::memcpy(pixels.data() + static_cast<std::size_t>(row) * kWidth * 4,
                    static_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch,
                    static_cast<std::size_t>(kWidth) * 4);
    }
    context->Unmap(staging.Get(), 0);
    int lit = 0;
    const int bg[3]{20, 26, 31};
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        const int d = std::abs(pixels[i] - bg[0]) + std::abs(pixels[i + 1] - bg[1])
            + std::abs(pixels[i + 2] - bg[2]);
        if (d > 30) ++lit;
    }
    std::filesystem::create_directories(png.parent_path());
    CHECK(stbi_write_png(png.string().c_str(), int(kWidth), int(kHeight), 4, pixels.data(),
                         int(kWidth * 4)) != 0);
    return lit;
}

} // namespace

TEST_CASE("Raze VFX loads the openVaim particle systems and draws blasts and the rocket")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto systems = av::FileLayers::upward(root).resolve("local/raze-vfx/systems.json");
    if (!systems) {
        MESSAGE("local/raze-vfx is not installed; skipping");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    aimval::RazeVfx vfx(device.Get(), systems->parent_path());
    REQUIRE(vfx.ready());

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kWidth;
    desc.Height = kHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Target target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target.texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(target.texture.Get(), nullptr, &target.view)));
    av::MapCamera camera;
    camera.eye = {0, 1.6f, 0};
    camera.pitch = -0.1f;
    const auto out = root / "build/validation/raze-vfx";
    const auto frame = [&](double now, const char* name) {
        context->ClearRenderTargetView(target.view.Get(), kBackground);
        vfx.draw(context.Get(), target.view.Get(), nullptr, kWidth, kHeight, camera, now);
        return lit_pixels(device.Get(), context.Get(), target.texture.Get(), out / name);
    };

    CHECK(frame(0.0, "empty.png") == 0);

    vfx.satchel_boom({0, 0.5f, -6}, 0.0, false, true);
    const int satchel = frame(0.2, "satchel-boom-0.2s.png");
    CHECK(satchel > 500);

    vfx.clear();
    // The rocket starts at its follow point, so set_follow comes first (as in AgentWorldFx).
    vfx.set_follow(7, {1.5f, 1.2f, -8});
    vfx.rocket(7, 0.0, true);
    for (int i = 1; i <= 12; ++i) {
        vfx.set_follow(7, {1.5f - 0.25f * float(i), 1.2f, -8});
        if (i < 12) {
            context->ClearRenderTargetView(target.view.Get(), kBackground);
            vfx.draw(context.Get(), target.view.Get(), nullptr, kWidth, kHeight, camera,
                     double(i) / 30.0);
        }
    }
    const int rocket = frame(12.0 / 30.0, "rocket-trail.png");
    CHECK(rocket > 50);

    vfx.rocket_boom({-1.5f, 1.2f, -8}, 0.5, true);
    const int boom = frame(0.7, "rocket-boom-0.2s.png");
    CHECK(boom > 500);
    MESSAGE("lit pixels: satchel " << satchel << ", rocket " << rocket << ", rocket boom " << boom);
}
