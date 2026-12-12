#include "smoke_capture.hpp"

#include "drill_draw.hpp"
#include "map_offscreen.hpp"
#include "smoke_draw.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace aimval {
namespace {

void require(HRESULT result, const char* what)
{
    if (FAILED(result)) throw std::runtime_error(std::string("Smoke VFX capture: ") + what);
}

} // namespace

void run_smoke_vfx_capture(const std::filesystem::path& out, const std::filesystem::path& root)
{
    std::filesystem::create_directories(out);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                              D3D11_SDK_VERSION, &device, nullptr, &context),
            "create device");

    constexpr unsigned width = 1280, height = 720;
    D3D11_TEXTURE2D_DESC color_desc{};
    color_desc.Width = width;
    color_desc.Height = height;
    color_desc.MipLevels = color_desc.ArraySize = color_desc.SampleDesc.Count = 1;
    color_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    color_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> color;
    require(device->CreateTexture2D(&color_desc, nullptr, &color), "color texture");
    ComPtr<ID3D11RenderTargetView> target;
    require(device->CreateRenderTargetView(color.Get(), nullptr, &target), "color view");

    D3D11_TEXTURE2D_DESC depth_desc{};
    depth_desc.Width = width;
    depth_desc.Height = height;
    depth_desc.MipLevels = depth_desc.ArraySize = depth_desc.SampleDesc.Count = 1;
    depth_desc.Format = DXGI_FORMAT_D32_FLOAT;
    depth_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> depth_texture;
    require(device->CreateTexture2D(&depth_desc, nullptr, &depth_texture), "depth texture");
    ComPtr<ID3D11DepthStencilView> depth;
    require(device->CreateDepthStencilView(depth_texture.Get(), nullptr, &depth), "depth view");

    SmokeDraw smoke(device.Get(), root);
    if (!smoke.available(0)) {
        throw std::runtime_error("Smoke VFX capture: the omen pack is missing under "
                                 + (root / "effects/smokes").string());
    }

    av::MapCamera camera;
    camera.eye = {0.f, 2.1f, 9.f};
    camera.yaw = 0.f;
    camera.pitch = -0.06f;
    const float clear[4]{0.055f, 0.065f, 0.08f, 1.f};
    const std::array<std::pair<const char*, double>, 6> ages{{
        {"forming-0.2", 0.2}, {"forming-0.7", 0.7}, {"holding-2.5", 2.5},
        {"holding-13.5", 13.5}, {"dispersing-15.4", 15.4}, {"dispersing-16.0", 16.0}}};
    for (const auto& [label, age] : ages) {
        context->ClearRenderTargetView(target.Get(), clear);
        context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        CloudburstVisual cloud;
        cloud.position = {0, 0, 0};
        cloud.radius = 4.1;
        cloud.age = age;
        cloud.tint = 1; // omen
        cloud.duration = 14.7;
        cloud.contract = 1.0;
        smoke.draw(context.Get(), target.Get(), depth.Get(), width, height, camera, {cloud});
        const auto file = out / (std::string("omen-") + label + ".png");
        save_render_target_png(file, device.Get(), context.Get(), target.Get());
        std::printf("smoke %s\n", file.string().c_str());
    }
}

} // namespace aimval
