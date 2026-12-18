#include "av/assets/pack.hpp"
#include "av/render/static_map.hpp"

#include <d3d11.h>
#include <doctest/doctest.h>
#include <wrl/client.h>

TEST_CASE("Plain map renders a base surface and ignores optional visual payloads")
{
    namespace assets = av::assets;
    using Microsoft::WRL::ComPtr;
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "plain-map.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::Pack pack;
    pack.scene.materials.emplace_back().base_color = {1, 0, 0, 1};
    pack.scene.materials.front().double_sided = true;
    auto& primitive = pack.scene.meshes.emplace_back().primitives.emplace_back();
    primitive.material = 0;
    for (const auto p : {std::array{-5.f, -5.f, -4.f}, std::array{5.f, -5.f, -4.f},
                         std::array{0.f, 5.f, -4.f}}) {
        auto& vertex = primitive.vertices.emplace_back();
        vertex.position = p;
        vertex.normal = {0, 0, 1};
        vertex.color = {1, 1, 1, 1};
    }
    primitive.indices = {0, 1, 2};
    auto& node = pack.scene.nodes.emplace_back();
    node.mesh = 0;
    node.local = node.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    pack.scene.roots = {0};
    const auto blob = [&](std::string name, std::string_view text) {
        const auto bytes = std::as_bytes(std::span(text));
        pack.blobs.push_back({"aim-maps/plain-map." + name, {bytes.begin(), bytes.end()}});
    };
    blob("pvs.json", R"({"cell":1,"layer":1,"batches":[],"cells":{}})");
    blob("lights.json", R"({"lights":[],"fogs":[]})");
    blob("visual.json", "unknown payload");
    blob("future-section", "unknown payload");
    assets::write_pack(path, pack);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                                       0, D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::StaticMap map(device.Get(), path);
    constexpr unsigned size = 32;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                            D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));

    const auto stats = map.draw(context.Get(), target.Get(), size, size, {}, {}, {}, false);
    CHECK(stats.drawn == 1);
    CHECK(stats.shadow_passes == 0);
    CHECK_FALSE(map.has_lightmaps());
    CHECK_FALSE(map.spatial_lighting({}).valid);
    CHECK_FALSE(av::read_map_height_fog(path.parent_path(), "ascent"));
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE pixels{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &pixels)));
    const auto* center = static_cast<const unsigned char*>(pixels.pData) +
                         (size / 2) * pixels.RowPitch + (size / 2) * 4;
    CHECK(center[0] > 100);
    CHECK(center[1] == 0);
    CHECK(center[2] == 0);
    context->Unmap(staging.Get(), 0);
}
