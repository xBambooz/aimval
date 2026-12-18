#include "av/render/d3d11_renderer.hpp"
#include "av/render/scene_target.hpp"
#include "av/platform/window.hpp"
#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "agents/ground_shadows.hpp"
#include "../client/drill_draw.hpp"
#include "../../engine/render/src/map_data.hpp"
#include "../../engine/render/src/map_depth_layer.hpp"
#include "../../engine/render/src/map_pvs.hpp"
#include "../../engine/render/src/map_vfx.hpp"
#include "../../engine/render/src/shadow_cascades.hpp"
#include "../../engine/render/shader_bytecode.hpp"
#include "av/render/spatial_lighting.hpp"
#include "av/sim/collision.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <DirectXCollision.h>
#include <DirectXMath.h>
#include <doctest/doctest.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include <ostream>
#include <set>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;

TEST_CASE("map PVS leaves all batches visible outside baked cells")
{
    const nlohmann::json bake = {{"cell", 1}, {"layer", 1},
                                 {"batches", {"visible", "hidden"}},
                                 {"cells", {{"0,0,0", "AQ=="}}}};
    const av::map_detail::Pvs pvs(bake);
    const std::array<unsigned, 1> hidden{1};
    CHECK_FALSE(av::map_detail::Pvs::visible(pvs.mask({0.5f, 0.5f, 0.5f}), hidden));
    CHECK(av::map_detail::Pvs::visible(pvs.mask({1.5f, 0.5f, 0.5f}), hidden));
    CHECK(av::map_detail::Pvs::visible(pvs.mask({1.5f, 0.5f, 0.5f}), hidden));
}

TEST_CASE("map frustum contains every point the projection shows")
{
    using namespace DirectX;
    constexpr float near_plane = 0.02f;
    constexpr float far_plane = 200;
    constexpr float fov = 1.2f;
    constexpr float aspect = 16.f / 9.f;
    const auto projection = XMMatrixPerspectiveFovRH(fov, aspect, near_plane, far_plane);
    const float headings[]{0.f, .7f, 1.5707964f, 2.4f, 3.1415927f, 4.2f, 4.712389f, 5.6f};
    const float pitches[]{1.45f, .9f, .3f, 0.f, -.3f, -.9f, -1.45f};
    unsigned shown_total = 0;
    unsigned missed = 0;
    XMFLOAT3 first_missed{};
    float first_yaw{}, first_pitch{};
    for (const float yaw : headings) {
        for (const float pitch : pitches) {
            const auto eye = XMVectorSet(5, 3, -7, 1);
            const auto forward = XMVectorSet(-std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                                             -std::cos(yaw) * std::cos(pitch), 0);
            const auto view = XMMatrixLookToRH(eye, forward, XMVectorSet(0, 1, 0, 0));
            BoundingFrustum local;
            BoundingFrustum world;
            BoundingFrustum::CreateFromMatrix(local, projection, true);
            local.Transform(world, XMMatrixInverse(nullptr, view));
            for (int x = -40; x <= 40; ++x) {
                for (int y = -20; y <= 20; ++y) {
                    for (int z = -40; z <= 40; ++z) {
                        const auto point = XMVectorSet(5 + x * 2.5f, 3 + y * 2.5f, -7 + z * 2.5f, 1);
                        const auto clip = XMVector4Transform(point, view * projection);
                        const float w = XMVectorGetW(clip);
                        const float nx = XMVectorGetX(clip);
                        const float ny = XMVectorGetY(clip);
                        const float nz = XMVectorGetZ(clip);
                        // Clearly inside, so no boundary epsilon decides the answer.
                        const bool shown = w > 0 && std::abs(nx) < w * .999f &&
                                           std::abs(ny) < w * .999f && nz > w * .001f &&
                                           nz < w * .999f;
                        if (!shown) {
                            continue;
                        }
                        ++shown_total;
                        if (world.Contains(point) == DISJOINT) {
                            ++missed;
                            if (missed == 1) {
                                XMStoreFloat3(&first_missed, point);
                                first_yaw = yaw;
                                first_pitch = pitch;
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK(shown_total > 1000);
    CHECK(missed == 0);
    if (missed) {
        MESSAGE("first missed point " << first_missed.x << ' ' << first_missed.y << ' '
                                      << first_missed.z << " at yaw " << first_yaw << " pitch "
                                      << first_pitch);
    }
}

TEST_CASE("Map, arena and agent shadow shaders compile")
{
    constexpr char source[] =
#include "agents/ground_shadow_shader.inc"
#include "src/sun_shadow_shader.inc"
#include "../../engine/render/src/map_shader.inc"
    ;
    constexpr char arena[] =
#include "agents/ground_shadow_shader.inc"
#include "src/ssao_shader.inc"
#include "../client/drill_geometry_shader.inc"
    ;
    constexpr char agent[] =
#include "src/sun_shadow_shader.inc"
#include "agents/agent_shader.inc"
    ;
    const auto compile = [](std::string_view text, const char* entry, const char* profile) {
        CAPTURE(std::string_view(entry));
        ComPtr<ID3DBlob> code, errors;
        const auto hr = D3DCompile(text.data(), text.size(), nullptr, nullptr, nullptr, entry,
                                   profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        INFO((errors ? std::string_view(static_cast<const char*>(errors->GetBufferPointer()))
                     : std::string_view{}));
        CHECK(SUCCEEDED(hr));
    };
    for (const char* entry : {"map_vs", "screen_vs", "map_ps", "cutout_ps", "shadow_ps",
                              "copy_ps", "sky_ps", "decode_ps", "map_vfx_vs",
                              "map_vfx_ps", "coverage_ps", "cutout_coverage_ps"}) {
        compile(source, entry, std::string_view(entry).ends_with("_vs") ? "vs_5_0" : "ps_5_0");
    }
    for (const auto shader : {arena, agent}) {
        compile(shader, "vs", "vs_5_0");
        compile(shader, "ps", "ps_5_0");
    }
    compile(arena, "screen_vs", "vs_5_0");
    compile(arena, "ssao_ps", "ps_5_0");
}

namespace {
namespace assets = av::assets;

void fixture_blob(assets::Pack& pack, std::string_view id, std::string_view name,
                  std::string_view data)
{
    const auto bytes = std::as_bytes(std::span(data));
    pack.blobs.push_back({"aim-maps/" + std::string(id) + "." + std::string(name),
                          {bytes.begin(), bytes.end()}});
}

assets::Pack map_fixture(std::string_view id)
{
    assets::Pack pack;
    auto& material = pack.scene.materials.emplace_back();
    material.base_color = {0.1f, 0.1f, 0.1f, 1};
    auto& mesh = pack.scene.meshes.emplace_back();
    mesh.name = "panel";
    auto& primitive = mesh.primitives.emplace_back();
    primitive.material = 0;
    for (const auto vertex : std::array{
            std::array{-5.0f, -5.0f, -4.0f}, std::array{5.0f, -5.0f, -4.0f},
            std::array{5.0f, 5.0f, -4.0f}, std::array{-5.0f, 5.0f, -4.0f}}) {
        auto& v = primitive.vertices.emplace_back();
        v.position = vertex;
        v.normal = {0, 0, 1};
    }
    primitive.indices = {0, 1, 2, 0, 2, 3};
    auto& node = pack.scene.nodes.emplace_back();
    node.name = "panel";
    node.mesh = 0;
    node.local = node.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    pack.scene.roots = {0};
    auto& image = pack.images.emplace_back();
    image.name = "aim-maps/mask.png";
    image.texture.mips.push_back({1, 1, {255, 255, 255, 255}});
    fixture_blob(pack, id, "lightmaps.json", R"({"inst":{},"atlases":{}})");
    fixture_blob(pack, id, "pvs.json", R"({"cell":1,"layer":1,"batches":[],"cells":{}})");
    fixture_blob(pack, id, "lights.json", R"({"lights":[],"fogs":[]})");
    return pack;
}
}

TEST_CASE("map culling keeps a batch within one PVS cell of the eye")
{
    // The baked mask says the camera panel is not visible from its cell. The bake stores one
    // mask per x,z column and repeats it on every y layer, so a cell whose column was sampled
    // on a lower floor misses what stands at the eye. It must stay drawn there.
    auto pack = map_fixture("cull-fixture");
    const std::string pvs = R"({"cell":4,"layer":4,"batches":["panel||1|2"],
                                 "cells":{"0,0,-1":"AA==","0,0,5":"AA=="}})";
    for (auto& blob : pack.blobs) {
        if (blob.name == "aim-maps/cull-fixture.pvs.json") {
            blob.bytes.assign(reinterpret_cast<const std::byte*>(pvs.data()),
                              reinterpret_cast<const std::byte*>(pvs.data() + pvs.size()));
        }
    }
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "cull-fixture.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, pack);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::StaticMap map(device.Get(), path);
    constexpr unsigned size = 32;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    av::MapVideo video;
    video.shadows = false;
    av::MapCamera camera;
    camera.eye = {0, 0, -2};
    const auto close_view = map.draw(context.Get(), target.Get(), size, size, camera, {}, video,
                                     true);
    CHECK(close_view.drawn == 1);
    CHECK(close_view.pvs_hidden == 0);
    camera.eye = {0, 0, 20};
    const auto far_view = map.draw(context.Get(), target.Get(), size, size, camera, {}, video,
                                   true);
    CHECK(far_view.pvs_hidden == 1);
    CHECK(far_view.drawn == 0);
}

TEST_CASE("Map material blend renders linear tint and preserves legacy grass")
{
    constexpr auto id = "material-blend-fixture";
    auto pack = map_fixture(id);
    auto& source = pack.scene.materials.front();
    source.name = "Stone_GrassBlend";
    source.base_color = {.5f, .5f, .5f, 1};
    source.base_color_texture.texture = 0;
    source.double_sided = true;
    auto& base = pack.scene.textures.emplace_back();
    base.srgb = true;
    base.mips.push_back({1, 1, {128, 128, 128, 255}});
    auto& layer = pack.scene.textures.emplace_back();
    layer.srgb = true;
    layer.mips.push_back({2, 2, {255, 0, 0, 255, 0, 255, 0, 255,
                                 0, 0, 255, 255, 255, 255, 255, 255}});
    auto& grass = pack.images.emplace_back();
    grass.name = std::string("aim-maps/") + id + ".layer-grass.png";
    grass.texture.srgb = true;
    grass.texture.mips.push_back({1, 1, {0, 255, 0, 255}});
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
        vertex.color = {.5f, .25f, 0, .25f};
        vertex.uv0 = {.125f, .375f};
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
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

    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / (std::string(id) + ".pack");
    std::filesystem::create_directories(path.parent_path());
    const auto render = [&](const char* mode, const char* extras, bool enhanced = false) {
        source.extras = extras;
        assets::write_pack(path, pack);
        REQUIRE(_putenv_s("AIMVAL_MAP_DEBUG_VIEW", mode) == 0);
        av::StaticMap map(device.Get(), path);
        REQUIRE(_putenv_s("AIMVAL_MAP_DEBUG_VIEW", "") == 0);
        av::MapVideo video;
        video.shadows = video.ssao = false;
        video.valorant_lighting = enhanced;
        av::MapCamera camera;
        camera.eye = {0, 0, -2};
        CHECK(map.draw(context.Get(), target.Get(), size, size, camera, {}, video, false).drawn == 1);
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto* center = static_cast<const unsigned char*>(mapped.pData)
            + size / 2 * mapped.RowPitch + size / 2 * 4;
        const std::array<int, 3> rgb{center[0], center[1], center[2]};
        context->Unmap(staging.Get(), 0);
        return rgb;
    };
    constexpr auto blend = R"({"aimvalBlend":{"layerColor":1,"layerTint":[0.25,0.5,1],
                                               "layerScale":2,"channel":1,"invert":true}})";
    const auto mask = render("layer_mask", blend);
    CHECK(mask == std::array<int, 3>{191, 191, 191});
    // sRGB 128 decodes to .21586. The linear base tint applies once, and scaled UV
    // hits the blue texel center. The shader uses green vertex data only as a mask.
    const auto albedo = render("albedo", blend);
    CHECK(albedo[0] == 7);
    CHECK(albedo[1] == 7);
    CHECK(std::abs(albedo[2] - 198) <= 1);
    for (bool enhanced : {false, true}) {
        CAPTURE(enhanced);
        const auto inside = render("albedo", blend, enhanced);
        for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
            vertex.uv0[1] -= .5f;
        }
        CHECK(render("albedo", blend, enhanced) == inside);
        for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
            vertex.uv0[1] += .5f;
        }
    }
    layer.mips.front().bytes[11] = 128;
    constexpr auto painted = R"({"aimvalBlend":{"layerColor":1,"layerScale":2,"channel":3,
                                                  "invert":false,"maskPower":2}})";
    // .25 vertex coverage times (128 / 255)^2, shared by color and normal blending.
    CHECK(render("layer_mask", painted) == std::array<int, 3>{16, 16, 16});
    CHECK(render("layer_mask", blend) == mask);
    layer.mips.front().bytes[11] = 255;
    const auto legacy = render("albedo", "{}");
    CHECK(legacy[0] == 14);
    CHECK(std::abs(legacy[1] - 141) <= 1);
    CHECK(legacy[2] == 14);

    // With full diffuse alpha the inverted texture mask contributes zero.
    CHECK(render("layer_mask", R"({"aimvalBlend":{"layerColor":1,"paintBlend":true,"flatBlendPower":2,"flatBlendInvert":true}})")
          == std::array<int, 3>{16, 16, 16});
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) vertex.color[3] = .75f;
    // The authored negative exponent keeps coverage above one before raising it to the power.
    const auto negative = render("layer_mask",
        R"({"aimvalBlend":{"layerColor":1,"paintBlend":true,"flatBlendPower":-2}})");
    CHECK(std::abs(negative[0] - 113) <= 1);
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) vertex.color[3] = .25f;

    source.emissive = {0, 1, 0};
    auto& alpha = pack.scene.textures.front().mips.front().bytes[3];
    alpha = 128;
    constexpr auto glow = R"({"aimvalEmissiveFromAlpha":true})";
    const auto raw_glow = render("", glow, true);
    const auto powered = render("", R"({"aimvalEmissiveFromAlpha":true,"aimvalOpacityPower":2})", true);
    alpha = 64;
    const auto reference = render("", glow, true);
    CHECK(powered[1] < raw_glow[1]);
    CHECK(std::abs(powered[1] - reference[1]) <= 1);
    alpha = 255;
    source.emissive = {};
    CHECK(render("albedo", R"({"aimvalBlend":{"layerColor":8}})") == legacy);
    source.name = "Stone_M1_RoughStoneTilesGrassBlend_MI";
    CHECK(render("layer_mask", "{}") == mask);

    source.name = "painted_arch";
    source.base_color = {1, 1, 1, 1};
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
        vertex.color = {1, 1, 1, 1};
        vertex.uv0 = {.25f, .25f};
    }
    auto& tex = pack.scene.textures.front();
    tex.srgb = false;
    tex.mips.front() = {2, 2, {100, 100, 100, 255, 110, 110, 110, 255,
                               110, 110, 110, 255, 110, 110, 110, 255}};
    constexpr auto old = R"({"fromOldBuild":true})";
    const auto unfiltered = render("albedo", "{}", true);
    const auto smooth = render("albedo", old, true);
    CHECK(smooth[0] > unfiltered[0]);
    CHECK(smooth[0] <= 110);
    CHECK(render("albedo", old, false) == render("albedo", "{}", false));

    constexpr auto paint = R"({"aimvalBlend":{"layerColor":1,"paintBlend":true}})";
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) vertex.color[3] = .32f;
    // A alpha 1 gives .32 / .4 = .8, remapped to .3. B alpha zero gives no coverage.
    CHECK(std::abs(render("layer_mask", paint)[0] - 77) <= 1);
    CHECK(std::abs(render("layer_mask", R"({"aimvalBlend":{"layerColor":1,"paintBlend":true,"opacityB":0.5}})")[0] - 38) <= 1);
    layer.mips.front().bytes[3] = 0;
    CHECK(render("layer_mask", R"({"aimvalBlend":{"layerColor":1,"paintBlend":true,"useLayerAlpha":true}})")[0] == 0);
    layer.mips.front().bytes[3] = 255;
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
        vertex.color = {.25f, .25f, 1, 0};
    }
    constexpr auto overlay = R"({"aimvalBlend":{"layerColor":1,"paintBlend":true,"overlayColor":1}})";
    CHECK(render("albedo", overlay) == std::array<int, 3>{200, 0, 0});
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) vertex.color = {1, 1, 1, 1};
    const auto original = tex.mips.front();
    tex.mips.front() = {1, 1, {100, 100, 100, 255}};
    constexpr auto projected = R"({"aimvalBlend":{"layerColor":1,"worldTextureScale":256,
                                                   "channel":3,"invert":false,"maskPower":2}})";
    for (size_t i = 3; i < layer.mips.front().bytes.size(); i += 4) layer.mips.front().bytes[i] = 128;
    CHECK(std::abs(render("layer_mask", projected)[0] - 64) <= 1);
    const auto projected_color = render("albedo", projected);
    CHECK(projected_color != unfiltered);
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) vertex.uv0[0] += .5f;
    CHECK(render("albedo", projected) == projected_color);
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) vertex.uv0[0] -= .5f;
    for (size_t i = 3; i < layer.mips.front().bytes.size(); i += 4) layer.mips.front().bytes[i] = 255;

    source.name = "fixture__VB";
    source.alpha_mode = assets::AlphaMode::mask;
    tex.mips.front() = {1, 1, {128, 128, 128, 128}};
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
        vertex.color[3] = .5f;
    }
    CHECK(render("layer_mask", old)[0] == 64);
    CHECK(render("layer_mask", R"({"aimvalOverlayMaskPower":2})")[0] == 32);
    tex.mips.front() = original;
    source.name = "painted_arch";
    source.alpha_mode = assets::AlphaMode::opaque;
    for (auto& vertex : pack.scene.meshes.front().primitives.front().vertices) {
        vertex.color[3] = 1;
    }
    // Unlit source materials glow with color times emissive and take no lighting.
    constexpr auto unlit = R"({"aimvalUnlit":true})";
    source.emissive = {0, 0, 0};
    CHECK(render("", unlit) == std::array<int, 3>{0, 0, 0});
    source.emissive = {1, 1, 1};
    const auto glowing = render("", unlit);
    CHECK(glowing[0] > 0);
    CHECK(glowing[0] == glowing[1]);
    constexpr auto alpha_glow = R"({"aimvalUnlit":true,"aimvalEmissiveFromAlpha":true})";
    const auto lit_texture = tex.mips.front();
    tex.mips.front() = {1, 1, {0, 0, 0, 128}};
    CHECK(render("", alpha_glow)[0] > render("", unlit)[0]);
    tex.mips.front().bytes[3] = 0;
    CHECK(render("", alpha_glow) == std::array<int, 3>{0, 0, 0});
    tex.mips.front() = lit_texture;
    source.emissive = {0, 0, 0};

    pack.scene.nodes.front().name = "panel#1";
    pack.images.push_back({"aim-maps/irr.png", {}});
    pack.images.back().texture.mips.push_back({1, 1, {190, 140, 180, 255}});
    pack.images.push_back({"aim-maps/sh.png", {}});
    pack.images.back().texture.mips.push_back({1, 1, {128, 128, 128, 255}});
    pack.blobs.erase(pack.blobs.begin());
    const auto lit = [&](bool packed, float gain) {
        fixture_blob(pack, id, "lightmaps.json", nlohmann::json{
            {"inst", {{"1", {{"a", 0}, {"cs", {1, 1}}, {"cb", {0, 0}}}}}},
            {"atlases", {{"0", {{"irr", "irr.png"}, {"sh", "sh.png"}}}}},
            {"K", gain}, {"shRange", 0}, {"shL0", 1},
            {"encoding", packed ? "packed-exponent-alpha-v1" : ""}
        }.dump());
        auto pixel = render("", "{}", true);
        pack.blobs.pop_back();
        return pixel;
    };
    CHECK(lit(true, 2)[1] > lit(false, 2)[1]);
    CHECK(lit(true, 18)[2] < lit(false, 18)[2]);
    pack.images[pack.images.size() - 2].texture.mips.front().bytes = {150, 150, 150, 255};
    CHECK(lit(true, 2) == lit(false, 2));
}

TEST_CASE("map batch dump records bounds and submitted triangles")
{
    auto pack = map_fixture("dump-fixture");
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "dump-fixture.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, pack);
    const auto dump = std::filesystem::path(AV_TEST_SCRATCH) / "dump-fixture-batches.json";
    std::filesystem::remove(dump);
    // The dump is an offline capture aid, so the map keeps CPU geometry only when this is set
    // before construction.
    REQUIRE(_putenv_s("AIMVAL_BATCH_DUMP", dump.string().c_str()) == 0);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::StaticMap map(device.Get(), path);
    constexpr unsigned size = 32;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    av::MapVideo video;
    video.shadows = false;
    av::MapCamera camera;
    camera.eye = {0, 0, 0};
    camera.yaw = 0;
    (void)map.draw(context.Get(), target.Get(), size, size, camera, {}, video, true);
    REQUIRE(_putenv_s("AIMVAL_BATCH_DUMP", "") == 0);

    std::ifstream stream(dump);
    REQUIRE(stream.good());
    const auto report = nlohmann::json::parse(stream);
    CHECK(report.at("yaw").get<float>() == 0);
    CHECK(report.at("drawn_batches").get<unsigned>() == 1);
    CHECK(report.at("drawn_triangles").get<unsigned>() == 2);
    CHECK(report.at("behind_triangles").get<unsigned>() == 0);
    CHECK(report.at("crossing_triangles").get<unsigned>() == 0);
    const auto& batch = report.at("batches").front();
    CHECK(batch.at("triangles").get<unsigned>() == 2);
    CHECK(batch.at("extents").size() == 3);
    CHECK(batch.at("center").size() == 3);
}

namespace {
// Five coplanar panels at distinct depths, each with its own material so the importer keeps
// them in separate draw batches. The camera looks down -Z from the origin.
assets::Pack map_occlusion_fixture(std::string_view id)
{
    assets::Pack pack;
    auto& mesh = pack.scene.meshes.emplace_back();
    mesh.name = "panels";
    const auto add_panel = [&](float z, float half, float alpha, bool cutout) {
        const auto material_index = static_cast<unsigned>(pack.scene.materials.size());
        auto& material = pack.scene.materials.emplace_back();
        material.name = "panel" + std::to_string(material_index);
        material.base_color = {0.2f + 0.1f * material_index, 0.2f, 0.2f, alpha};
        if (cutout) {
            material.alpha_mode = assets::AlphaMode::mask;
            material.alpha_cutoff = 0.5f;
        }
        auto& primitive = mesh.primitives.emplace_back();
        primitive.material = material_index;
        for (const auto corner : std::array{
                 std::array{-half, -half, z}, std::array{half, -half, z},
                 std::array{half, half, z}, std::array{-half, half, z}}) {
            auto& vertex = primitive.vertices.emplace_back();
            vertex.position = corner;
            vertex.normal = {0, 0, 1};
        }
        primitive.indices = {0, 1, 2, 0, 2, 3};
    };
    // Maps draw two-sided, so a reversed panel still covers samples. Zero geometric coverage
    // comes from a degenerate panel instead: it is submitted by its box and rasterizes nothing.
    add_panel(-4, 5, 1, false);   // visible
    add_panel(-8, 2, 1, false);   // hidden behind the occluder
    add_panel(-6, 0, 1, false);   // degenerate, zero coverage
    add_panel(-5, 2, 0, true);    // cutout alpha 0, zero coverage
    add_panel(-7, 2, 1, true);    // cutout alpha 1, hidden behind the occluder
    auto& node = pack.scene.nodes.emplace_back();
    node.name = "panels";
    node.mesh = 0;
    node.local = node.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    pack.scene.roots = {0};
    fixture_blob(pack, id, "lightmaps.json", R"({"inst":{},"atlases":{}})");
    fixture_blob(pack, id, "pvs.json", R"({"cell":1,"layer":1,"batches":[],"cells":{}})");
    fixture_blob(pack, id, "lights.json", R"({"lights":[],"fogs":[]})");
    return pack;
}
} // namespace

TEST_CASE("map occlusion depth attribution separates visible, hidden and zero coverage")
{
    auto pack = map_occlusion_fixture("occlusion-fixture");
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "occlusion-fixture.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, pack);
    const auto dump = std::filesystem::path(AV_TEST_SCRATCH) / "occlusion-fixture-batches.json";
    std::filesystem::remove(dump);
    REQUIRE(_putenv_s("AIMVAL_BATCH_DUMP", dump.string().c_str()) == 0);
    // The attribution re-renders submitted batches at a reduced resolution; it is opt in and
    // never runs in a normal frame.
    REQUIRE(_putenv_s("AIMVAL_DEPTH_ATTRIBUTION", "1") == 0);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    constexpr unsigned size = 64;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    av::StaticMap map(device.Get(), path);
    av::MapVideo video;
    video.shadows = false;
    video.map_culling = false;  // The 64 px target would tiny cull the far panels.
    av::MapCamera camera;
    camera.eye = {0, 0, 0};
    camera.yaw = 0;

    const auto run = [&](unsigned samples) {
        video.samples = samples;
        (void)map.draw(context.Get(), target.Get(), size, size, camera, {}, video, true);
        std::ifstream stream(dump);
        REQUIRE(stream.good());
        return nlohmann::json::parse(stream);
    };
    const auto find_panel = [](const nlohmann::json& report, float z) -> const nlohmann::json& {
        for (const auto& batch : report.at("batches")) {
            if (std::abs(batch.at("center")[2].get<float>() - z) < 0.01f) {
                return batch;
            }
        }
        throw std::runtime_error("missing panel at z " + std::to_string(z));
    };

    for (const unsigned samples : {1u, 4u}) {
        CAPTURE(samples);
        const auto report = run(samples);
        REQUIRE(report.contains("attribution"));
        const auto& attribution = report.at("attribution");
        CHECK(attribution.at("width").get<unsigned>() == size);
        CHECK(attribution.at("height").get<unsigned>() == size);
        CHECK(attribution.at("samples").get<unsigned>() == samples);
        CHECK(attribution.at("opaque_batches").get<unsigned>() == 5);
        CHECK(attribution.at("zero_coverage_batches").get<unsigned>() >= 2);
        CHECK(attribution.at("hidden_batches").get<unsigned>() >= 2);
        CHECK(attribution.at("visible_samples").get<unsigned>() > 0);

        const auto& visible = find_panel(report, -4);
        CHECK(visible.at("attribution").get<std::string>() == "visible");
        CHECK(visible.at("covered_samples").get<unsigned>() > 0);
        CHECK(visible.at("visible_samples").get<unsigned>() > 0);
        CHECK_FALSE(visible.at("alpha_tested").get<bool>());

        const auto& hidden = find_panel(report, -8);
        CHECK(hidden.at("attribution").get<std::string>() == "hidden");
        CHECK(hidden.at("covered_samples").get<unsigned>() > 0);
        CHECK(hidden.at("visible_samples").get<unsigned>() == 0);
        CHECK_FALSE(hidden.at("alpha_tested").get<bool>());

        const auto& degenerate = find_panel(report, -6);
        CHECK(degenerate.at("attribution").get<std::string>() == "zero_coverage");
        CHECK(degenerate.at("covered_samples").get<unsigned>() == 0);
        CHECK(degenerate.at("visible_samples").get<unsigned>() == 0);

        const auto& transparent = find_panel(report, -5);
        CHECK(transparent.at("alpha_tested").get<bool>());
        CHECK(transparent.at("attribution").get<std::string>() == "zero_coverage");
        CHECK(transparent.at("covered_samples").get<unsigned>() == 0);

        const auto& cutout = find_panel(report, -7);
        CHECK(cutout.at("alpha_tested").get<bool>());
        CHECK(cutout.at("attribution").get<std::string>() == "hidden");
        CHECK(cutout.at("covered_samples").get<unsigned>() > 0);
        CHECK(cutout.at("visible_samples").get<unsigned>() == 0);
    }
    REQUIRE(_putenv_s("AIMVAL_DEPTH_ATTRIBUTION", "") == 0);
    REQUIRE(_putenv_s("AIMVAL_BATCH_DUMP", "") == 0);
}

TEST_CASE("Sky background leaves map lighting inputs unchanged")
{
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "sky-lighting.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, map_fixture("sky-lighting"));
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::StaticMap map(device.Get(), path);
    av::MapVideo video;
    video.skybox = false;
    CHECK_FALSE(map.has_lightmaps());
    const auto original = map.viewmodel_lighting({}, {}, video);
    video.skybox = true;
    const auto autumn = map.viewmodel_lighting({}, {}, video);
    CHECK(original.sun_color == autumn.sun_color);
    CHECK(original.sky_color == autumn.sky_color);
    CHECK(original.sun_direction == autumn.sun_direction);
    CHECK(original.local_count == autumn.local_count);
    CHECK_FALSE(original.ambient_valid);
    CHECK_FALSE(autumn.ambient_valid);
    CHECK_NOTHROW(av::StaticMap(device.Get(), path,
                                path.parent_path() / "missing-sky.jpg"));
}

TEST_CASE("viewmodel lighting carries a baked indoor probe even when the sun and sky are off")
{
    const auto srgb_to_linear = [](float value) {
        return value <= .04045f ? value / 12.92f
                                : std::pow((value + .055f) / 1.055f, 2.4f);
    };
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "indoor-probe.pack";
    std::filesystem::create_directories(path.parent_path());
    auto pack = map_fixture("indoor-probe");
    pack.scene.nodes.front().name = "panel#1";
    for (auto& blob : pack.blobs) {
        if (blob.name == "aim-maps/indoor-probe.lightmaps.json") {
            const std::string data = R"({
                "inst":{"1":{"a":0,"cs":[1,1],"cb":[0,0]}},
                "atlases":{"0":{"irr":"irr.png","sh":"sh.png"}},
                "K":2,"shRange":1,"shL0":1
            })";
            blob.bytes.assign(reinterpret_cast<const std::byte*>(data.data()),
                              reinterpret_cast<const std::byte*>(data.data() + data.size()));
        }
    }
    pack.images.push_back({"aim-maps/irr.png", {}});
    pack.images.back().texture.mips.push_back({1, 1, {90, 100, 110, 255}});
    pack.images.push_back({"aim-maps/sh.png", {}});
    pack.images.back().texture.mips.push_back({1, 1, {127, 127, 127, 255}});
    assets::write_pack(path, pack);

    ComPtr<ID3D11Device> device;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, nullptr)));
    av::StaticMap map(device.Get(), path);
    av::MapVideo video;
    av::MapEnvironment dark;
    CHECK(map.has_lightmaps());
    dark.key = 0;
    dark.ambient = 0;
    const av::MapCamera camera{{0, 0, -1}, 0, 0};
    const auto lighting = map.viewmodel_lighting(camera, dark, video);
    CHECK(lighting.valid);
    CHECK(lighting.sun_color == std::array<float, 3>{0, 0, 0});
    CHECK(lighting.sky_color == std::array<float, 3>{0, 0, 0});
    CHECK(lighting.ambient_valid);
    CHECK(lighting.ambient_irradiance[0] ==
          doctest::Approx(srgb_to_linear(90 / 255.f) * 2.f));
    CHECK(lighting.ambient_irradiance[1] ==
          doctest::Approx(srgb_to_linear(100 / 255.f) * 2.f));
    CHECK(lighting.ambient_irradiance[2] ==
          doctest::Approx(srgb_to_linear(110 / 255.f) * 2.f));
    CHECK(lighting.ambient_l0 == doctest::Approx(1.f));
    for (const float channel : lighting.ambient_sh) {
        CHECK(channel == doctest::Approx(127 / 255.f * 2.f - 1.f));
    }
}

TEST_CASE("Map VFX sprites keep their spawn offsets as particles age and new ones spawn")
{
    auto pack = map_fixture("sprite-fixture");
    fixture_blob(pack, "sprite-fixture", "visual.json", R"({"vfx":[
        {"kind":"sprite","position":[10,0,0],"size":[2,2,1],"spread":[3,0,1],
         "velocity":[0,-1,0],"rate":2,"lifetime":3,"grow":2,"layers":[{"texture":"mask.png"}]}
    ]})");
    av::map_detail::MapVfxSystem effects(pack, "sprite-fixture");
    REQUIRE(effects.emitters.size() == 1);
    CHECK(effects.emitters[0].data.sprite);
    CHECK(effects.emitters[0].count == 6);
    effects.update(5.25f, 1, {}, {0, 0, -1});
    REQUIRE(effects.draws.size() == 6);
    std::vector<float> xs;
    for (const auto& draw : effects.draws) {
        CHECK(std::abs(draw.position[0] - 10) <= 3);
        CHECK(std::abs(draw.position[2]) <= 1);
        CHECK(draw.position[1] == doctest::Approx(-draw.age));
        xs.push_back(draw.position[0]);
    }
    CHECK(std::ranges::any_of(xs, [&](float x) { return std::abs(x - xs.front()) > 0.01f; }));
    // Track a surviving particle across the next spawn boundary.
    const auto youngest = std::ranges::min_element(effects.draws, {}, &av::vfx_cpu::MapDraw::age);
    const auto position = youngest->position;
    const auto age = youngest->age;
    effects.update(5.65f, 1, {}, {0, 0, -1});
    REQUIRE(effects.draws.size() == 6);
    const auto same = std::ranges::find_if(effects.draws, [&](const auto& draw) {
        return std::abs(draw.age - age - 0.4f) < 1e-3f;
    });
    REQUIRE(same != effects.draws.end());
    CHECK(same->position[0] == doctest::Approx(position[0]));
    CHECK(same->position[1] == doctest::Approx(position[1] - 0.4f));
    CHECK(same->position[2] == doctest::Approx(position[2]));
}

TEST_CASE("Map VFX cards fade against scene depth and switch off at either sample count")
{
    auto pack = map_fixture("visual-fixture");
    fixture_blob(pack, "visual-fixture", "visual.json", R"({"vfx":[
        {"kind":"card","position":[0,0,-3.5],"size":[2,2,1],"color":[0,5,0,1],
         "depthFade":2,"layers":[{"texture":"mask.png"},{"texture":"mask.png","speed":[0,0.3]}]},
        {"kind":"particle","mesh":"panel","position":[0,0,-6],"size":[0.2,0.2,0.2],
         "velocity":[0,1,0],"rate":4,"lifetime":2,"displacement":0.25,
         "layers":[{"texture":"mask.png"}]}
    ]})");
    av::map_detail::MapVfxSystem effects(pack, "visual-fixture");
    effects.update(1.1f, 0.5f, {}, {0, 0, -1});
    REQUIRE(effects.draws.size() == 5);
    CHECK(effects.draws.front().emitter == 1);
    CHECK(effects.draws.front().position[1] == doctest::Approx(0.1f));
    effects.update(1.3f, 0.5f, {}, {0, 0, -1});
    CHECK(effects.draws.front().position[1] == doctest::Approx(0.3f));
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "visual-fixture.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, pack);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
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
    av::MapVideo video;
    video.shadows = false;
    const auto sample_green = [&](float density, bool enabled) {
        video.map_vfx_density = density;
        video.map_vfx = enabled;
        CHECK(map.draw(context.Get(), target.Get(), size, size, {}, {}, video, false, -1).drawn == 1);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto* bytes = static_cast<const unsigned char*>(mapped.pData);
        const unsigned green = bytes[size / 2 * mapped.RowPitch + size / 2 * 4 + 1];
        context->Unmap(staging.Get(), 0);
        return green;
    };
    for (unsigned samples : {1u, 4u}) {
        video.samples = samples;
        const auto baseline = sample_green(1, false);
        const auto half = sample_green(0.5f, true);
        const auto full = sample_green(1, true);
        CHECK(half > baseline);
        CHECK(full > half);
        CHECK(full < 220);
        CHECK(sample_green(0, true) == baseline);
        CHECK(sample_green(1, false) == baseline);
    }
}

TEST_CASE("Map without visual sidecar preserves the pre-section 6 WARP pixels")
{
    bool baked = false;
    SUBCASE("Unbaked textured emission") { baked = false; }
    SUBCASE("Baked textured material") { baked = true; }

    auto pack = map_fixture("legacy-visual-fixture");
    auto& material = pack.scene.materials.front();
    material.emissive = {.12f, .25f, .06f};
    material.emissive_texture.texture = 0;
    pack.scene.textures.emplace_back().mips.push_back({1, 1, {127, 211, 31, 255}});
    if (baked) {
        material.metallic_roughness_texture.texture = 1;
        pack.scene.textures.emplace_back().mips.push_back({1, 1, {255, 100, 200, 255}});
        pack.scene.nodes.front().name = "panel#1";
        pack.blobs.erase(pack.blobs.begin()); // Replace the fixture's empty lightmaps.
        fixture_blob(pack, "legacy-visual-fixture", "lightmaps.json", R"({
            "inst":{"1":{"a":0,"cs":[1,1],"cb":[0,0]}},
            "atlases":{"0":{"irr":"irr.png","sh":"sh.png"}},
            "K":2,"shRange":1,"shL0":1
        })");
        pack.images.push_back({"aim-maps/irr.png", {}});
        pack.images.back().texture.mips.push_back({1, 1, {90, 100, 110, 255}});
        pack.images.push_back({"aim-maps/sh.png", {}});
        pack.images.back().texture.mips.push_back({1, 1, {127, 127, 127, 255}});
    }
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "legacy-visual-fixture.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, pack);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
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

    av::MapVideo video;
    const auto pixels = [&](const av::agents::GroundShadows* shadows = nullptr) {
        CHECK(map.draw(context.Get(), target.Get(), size, size, {}, {}, video, false, -1,
                       {}, shadows).drawn == 1);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        // FNV-1a over the tightly packed RGBA8 pixels, excluding row padding.
        std::uint64_t hash = 14695981039346656037ull;
        const auto* bytes = static_cast<const unsigned char*>(mapped.pData);
        for (unsigned y = 0; y < size; ++y) {
            for (unsigned x = 0; x < size * 4; ++x) {
                hash = (hash ^ bytes[y * mapped.RowPitch + x]) * 1099511628211ull;
            }
        }
        const auto center = bytes[size / 2 * mapped.RowPitch + size / 2 * 4 + 1];
        context->Unmap(staging.Get(), 0);
        return std::pair{hash, center};
    };
    // Captured with the StaticMap renderer and shader at b641eab, before visual sidecars.
    const auto pre_section_6 = baked ? 788411573228901157ull : 15259778034869050149ull;
    video.map_vfx = false;
    CHECK(pixels().first == pre_section_6);
    video.map_vfx = true;
    const auto unshadowed = pixels();
    CHECK(unshadowed.first == pre_section_6);

    if (baked) {
        return;
    }
    av::agents::GroundShadows shadows(AV_TEST_SOURCE_ROOT);
    av::agents::Instance caster{.position = {.25f, -.5f, -3.55f}};
    shadows.prepare(context.Get(), av::AgentShadowMode::blob, {&caster, 1}, {});
    CHECK(pixels(&shadows).first == pre_section_6);
    {
        aimval::DrillDraw drill_draw(device.Get(), std::filesystem::path(AV_TEST_SOURCE_ROOT));
        const std::array floor{
            av::sim::Triangle{av::sim::Vec3{-4, 0, -4}, av::sim::Vec3{4, 0, -4},
                              av::sim::Vec3{4, 0, 4}},
            av::sim::Triangle{av::sim::Vec3{-4, 0, -4}, av::sim::Vec3{4, 0, 4},
                              av::sim::Vec3{-4, 0, 4}},
        };
        const av::MapCamera floor_cam{{0, 2.f, 0}, 0, -.78539816f};
        const auto floor_center = [&](av::AgentShadowMode mode, float caster_y) {
            av::agents::Instance foot_caster{.position = {0.f, caster_y, -2.f}};
            drill_draw.prepare_agent_shadows(context.Get(), mode, {&foot_caster, 1}, floor_cam);
            constexpr float sky[]{.07f, .10f, .13f, 1};
            context->ClearRenderTargetView(target.Get(), sky);
            drill_draw.draw(context.Get(), target.Get(), nullptr, size, size, floor_cam, {}, floor,
                            {}, 0, {}, {}, {}, {}, {}, {}, {}, 1, false);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->CopyResource(staging.Get(), texture.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto* bytes = static_cast<const unsigned char*>(mapped.pData);
            const unsigned green = bytes[size / 2 * mapped.RowPitch + size / 2 * 4 + 1];
            context->Unmap(staging.Get(), 0);
            return green;
        };
        const int baseline_green = static_cast<int>(floor_center(av::AgentShadowMode::off, 0.f));
        CHECK(baseline_green > 50);
        for (const float height : {0.f, 0.5f}) {
            const float t = std::clamp((height - .1f) / 1.4f, 0.f, 1.f);
            const float fade = 1.f - t * t * (3.f - 2.f * t);
            const int expected = static_cast<int>(std::lround(baseline_green * (1.f - .35f * fade)));
            const int actual = static_cast<int>(floor_center(av::AgentShadowMode::blob, height));
            CHECK(std::abs(actual - expected) <= 2);
        }
    }
    const auto passes = [&](float x) {
        av::MapCamera camera;
        camera.eye[0] = x;
        return map.draw(context.Get(), target.Get(), size, size, camera, {}, video, false)
            .shadow_passes;
    };
    (void)passes(0);
    // An unchanged view reuses every cascade; any move refits and redraws the near two.
    CHECK(passes(0) == 0);
    CHECK(passes(.5f) == 2);
    CHECK(passes(1.5f) == 3);
    CHECK(passes(1.5f) == 0);
    CHECK(passes(2.f) == 2);
    video.cache_far_shadow = false;
    CHECK(passes(2.f) == 1);
    CHECK(passes(2.f) == 0);
    CHECK(passes(3.f) == 3);
}

TEST_CASE("Map atlas gain preserves authored values")
{
    assets::Pack pack;
    for (const auto name : {"irr.png", "sh.png"}) {
        pack.images.push_back({"aim-maps/" + std::string(name), {}});
        pack.images.back().texture.mips.push_back({1, 1, {128, 128, 128, 255}});
    }
    const auto atlas_of = [&](const char* map, const char* encoding, float atlas_k) {
        nlohmann::json metadata;
        metadata["inst"] = nlohmann::json::object();
        metadata["atlases"] = {{"0", {{"irr", "irr.png"}, {"sh", "sh.png"}}}};
        metadata["K"] = 32.f;
        metadata["shRange"] = 1.f;
        metadata["shL0"] = 1.f;
        metadata["encoding"] = encoding;
        if (map) {
            metadata["map"] = map;
        }
        if (atlas_k > 0) {
            metadata["atlases"]["0"]["K"] = atlas_k;
        }
        const auto atlases = av::map_detail::read_atlases(pack, metadata);
        REQUIRE(atlases.size() == 1);
        return atlases.front();
    };
    // The shader owns the shared highlight response, so no map or encoding rescales the
    // bake: every fixed exposure range and directional decode keeps its authored value.
    for (const char* map : std::array<const char*, 4>{nullptr, "rook", "triad", "ascent"}) {
        for (const char* encoding : {"packed-exponent-alpha-v1", "legacy"}) {
            CAPTURE(map);
            CAPTURE(encoding);
            const auto atlas = atlas_of(map, encoding, 0);
            const bool packed = std::string_view(encoding) == "packed-exponent-alpha-v1";
            CHECK(atlas.k == doctest::Approx(32.f));
            CHECK(atlas.range == doctest::Approx(1.f));
            CHECK(atlas.l0 == doctest::Approx(1.f));
            CHECK(atlas.packed == packed);
        }
    }
    // A per-atlas K override replaces the shared K and stays unscaled.
    CHECK(atlas_of("rook", "packed-exponent-alpha-v1", 8.f).k == doctest::Approx(8.f));
}

TEST_CASE("Duplicate map geometry inherits a finer chart only when its triangles and lightmap UVs match")
{
    auto pack = map_fixture("duplicate-lightmap");
    auto& scene = pack.scene;
    scene.materials.front().name = "panel";
    auto& panel = scene.meshes.front().primitives.front();
    panel.vertices[0].uv1 = {0, 0};
    panel.vertices[1].uv1 = {1, 0};
    panel.vertices[2].uv1 = {1, 1};
    panel.vertices[3].uv1 = {0, 1};
    panel.vertices[0].color[0] = .25f;
    scene.nodes.front().name = "panel#1";
    const auto duplicate = scene.nodes.front();
    auto& donor = scene.nodes.emplace_back(duplicate);
    donor.name = "panel__c2#2";
    donor.mesh = 1;
    const auto mesh = scene.meshes.front();
    auto& donor_panel = scene.meshes.emplace_back(mesh).primitives.front();
    donor_panel.indices = {0, 3, 2, 2, 1, 0};
    donor_panel.vertices[0].color[0] = .75f;
    scene.roots.push_back(1);
    auto metadata = nlohmann::json::parse(R"({
        "atlases":{"0":{"w":256,"h":128}},
        "inst":{
            "1":{"a":0,"cs":[0.125,0.125],"cb":[0,0]},
            "2":{"a":0,"cs":[0.5,0.5],"cb":[0.25,0.25]}
        }
    })");
    const auto check = [&](float expected_offset) {
        const auto geometry = av::map_detail::build_geometry(scene, metadata, {});
        REQUIRE(geometry.batches.size() == 1);
        REQUIRE(geometry.vertices.size() == 4);
        CHECK(geometry.batches.front().atlas == 0);
        CHECK(geometry.batches.front().label.find("panel#1") != std::string::npos);
        CHECK(geometry.vertices.front().surface.color[0] == .25f);
        CHECK(geometry.vertices.front().light_uv[0] == expected_offset);
    };
    check(0);
    metadata[av::map_detail::duplicate_lightmap_charts] = true;
    check(.25f);
    donor_panel.vertices[0].uv1 = {.125f, 0};
    check(0);
    donor_panel.vertices[0].uv1 = {0, 0};
    donor_panel.indices = {0, 1, 3, 1, 2, 3};
    check(0);
}

TEST_CASE("Lightmap chart prefilter smooths inside each chart and keeps alpha and padding")
{
    using namespace av::map_detail;
    const auto make_texture = [](unsigned width, unsigned height) {
        av::assets::Texture texture;
        texture.format = av::assets::TextureFormat::rgba8;
        texture.mips.push_back({width, height, std::vector<std::uint8_t>(
            static_cast<std::size_t>(width) * height * 4, 0)});
        return texture;
    };
    const auto metadata = nlohmann::json{
        {"inst", {{"1", {{"a", 0}, {"cs", {0.5, 0.5}}, {"cb", {0.0, 0.0}}}}}}};
    {
        auto sharp = make_texture(8, 8);
        sharp.mips.front().bytes[0] = 255;
        auto hq = metadata;
        hq["toneSlope"] = .4859;
        for (bool srgb : {false, true}) {
            CHECK(prefilter_lightmap_charts(sharp, hq, 0, srgb).mips.front().bytes ==
                  sharp.mips.front().bytes);
            CHECK(prefilter_lightmap_charts(sharp, metadata, 0, srgb).mips.front().bytes[0] < 255);
        }
    }
    // Constant chart: sRGB prefilter must not sRGB-decode and drop the alpha exponent byte.
    {
        auto source = make_texture(8, 8);
        auto& input = source.mips.front().bytes;
        for (unsigned y = 0; y < 4; ++y) {
            for (unsigned x = 0; x < 4; ++x) {
                const auto at = (y * 8 + x) * 4;
                input[at] = input[at + 1] = input[at + 2] = 128;
                input[at + 3] = 250;
            }
        }
        input[(5 * 8 + 5) * 4] = 9;
        input[3] = 251;
        const auto filtered = prefilter_lightmap_charts(source, metadata, 0, true);
        const auto& bytes = filtered.mips.front().bytes;
        CHECK(bytes[3] == 251);
        CHECK(bytes[(1 * 8 + 1) * 4 + 3] == 250);
        CHECK(bytes[(1 * 8 + 1) * 4] == 128);
        CHECK(bytes[(5 * 8 + 5) * 4] == 9);
    }
    // A single bright texel spreads to its neighbours and leaves other charts and padding alone.
    {
        auto source = make_texture(8, 8);
        auto& bytes = source.mips.front().bytes;
        bytes[(1 * 8 + 1) * 4] = 200;
        bytes[(1 * 8 + 1) * 4 + 3] = 250;
        bytes[(6 * 8 + 6) * 4] = 77;
        bytes[(6 * 8 + 6) * 4 + 3] = 255;
        const auto meta = nlohmann::json{{"inst", {{"1", {{"a", 0}, {"cs", {0.5, 0.5}},
                                                          {"cb", {0.0, 0.0}}}}}}};
        const auto filtered = prefilter_lightmap_charts(source, meta, 0, false);
        const auto& out = filtered.mips.front().bytes;
        CHECK(out[(0 * 8 + 1) * 4] > 0);
        CHECK(out[(1 * 8 + 1) * 4] < 200);
        CHECK(out[(1 * 8 + 1) * 4 + 3] == 250);
        CHECK(out[(6 * 8 + 6) * 4] == 77);
        CHECK(out[(6 * 8 + 6) * 4 + 3] == 255);
        CHECK(prefilter_lightmap_charts(source, meta, 1, false).mips.front().bytes ==
              source.mips.front().bytes);
    }
    // The narrow static-sun filter softens the edge without spreading it two texels.
    {
        auto source = make_texture(32, 32);
        auto& bytes = source.mips.front().bytes;
        for (unsigned y = 0; y < 16; ++y) {
            for (unsigned x = 8; x < 16; ++x) bytes[(y * 32 + x) * 4] = 180;
        }
        const auto narrow = prefilter_lightmap_charts(source, metadata, 0, false, 1);
        const auto wide = prefilter_lightmap_charts(source, metadata, 0, false);
        CHECK(narrow.mips.front().bytes[7 * 4] == 60);
        CHECK(narrow.mips.front().bytes[6 * 4] == 0);
        CHECK(wide.mips.front().bytes[6 * 4] > 0);
    }
}

TEST_CASE("Shadow cascade projections cover the camera slices and blend overlap")
{
    using namespace av::map_detail;
    CHECK(cascade_splits == std::array{8.f, 24.f, 60.f});
    CHECK(cascade_blend_start(0) == doctest::Approx(7.21f));
    CHECK(cascade_blend_start(1) == doctest::Approx(22.4f));
    CHECK(cascade_blend_start(2) == doctest::Approx(56.4f));
    const auto eye = XMVectorSet(3, 5, -4, 1);
    const auto view = XMMatrixLookToRH(eye, XMVectorSet(.4f, -.1f, 1, 0),
                                       XMVectorSet(0, 1, 0, 0)) * XMMatrixRotationZ(.3f);
    const auto projection = XMMatrixPerspectiveFovRH(1, 2, camera_near, 200);
    const auto sun = XMVector3Normalize(XMVectorSet(1, 2, 1, 0));
    const BoundingBox map_bounds{{0, 0, 0}, {100, 100, 100}};
    for (unsigned index = 0; index < cascade_splits.size(); ++index) {
        const auto fit = fit_shadow_cascade(index, view, projection, shadow_light_view(sun), map_bounds);
        // The slice sits in front of the camera: a right handed view looks down -z. Built from
        // the projection's own half angles, not from the frustum type under test.
        const float near_distance = index ? cascade_blend_start(index - 1) : camera_near;
        const float far_distance = cascade_splits[index];
        const float half_x = 1.f / XMVectorGetX(projection.r[0]);
        const float half_y = 1.f / XMVectorGetY(projection.r[1]);
        std::vector<XMFLOAT3> corners;
        for (const float distance : {near_distance, far_distance}) {
            for (const float sx : {-1.f, 1.f}) {
                for (const float sy : {-1.f, 1.f}) {
                    corners.push_back({sx * half_x * distance, sy * half_y * distance, -distance});
                }
            }
        }
        corners.push_back({0, 0, -.5f * (near_distance + far_distance)});
        for (const auto& corner : corners) {
            const auto world = XMVector3TransformCoord(XMLoadFloat3(&corner),
                                                       XMMatrixInverse(nullptr, view));
            const auto clip = XMVector3TransformCoord(world, XMLoadFloat4x4(&fit.matrix));
            CHECK(std::abs(XMVectorGetX(clip)) < 1.f);
            CHECK(std::abs(XMVectorGetY(clip)) < 1.f);
            CHECK(XMVectorGetZ(clip) > 0.f);
            CHECK(XMVectorGetZ(clip) < 1.f);
            XMFLOAT3 caster_center;
            XMStoreFloat3(&caster_center, world + sun * 10);
            BoundingBox caster_light_space;
            BoundingBox{caster_center, {.1f, .1f, .1f}}.Transform(caster_light_space,
                                                                 shadow_light_view(sun));
            CHECK(fit.casters.Intersects(caster_light_space));
        }
    }
}

TEST_CASE("Arena SSAO darkens a junction and tracer depth respects the wall")
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    aimval::DrillDraw draw(device.Get(), std::filesystem::path(AV_TEST_SCRATCH));
    constexpr unsigned width = 161, height = 103;
    D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    using av::sim::Triangle;
    using av::sim::Vec3;
    const Vec3 left{-4, 0, -3}, right{4, 0, -3};
    const std::array blocks{
        Triangle{left, right, Vec3{4, 0, 2}}, Triangle{left, Vec3{4, 0, 2}, Vec3{-4, 0, 2}},
        Triangle{left, right, Vec3{4, 3, -3}}, Triangle{left, Vec3{4, 3, -3}, Vec3{-4, 3, -3}},
    };
    const av::MapCamera camera{{0, 1.3f, .25f}, 0, -.2f};
    const auto render = [&](bool ssao, std::span<const aimval::DrillTracer> tracers = {},
                            double age = 0.) {
        constexpr float sky[]{.07f, .10f, .13f, 1};
        context->ClearRenderTargetView(target.Get(), sky);
        draw.draw(context.Get(), target.Get(), nullptr, width, height, camera, {}, blocks, {}, age,
                  {}, tracers, {}, {}, {}, {}, {}, 1, ssao);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<unsigned char> pixels;
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
            pixels.insert(pixels.end(), row, row + width * 4);
        }
        context->Unmap(staging.Get(), 0);
        return pixels;
    };
    const auto baseline = render(false);
    const auto occluded = render(true);
    unsigned changed = 0;
    for (std::size_t i = 0; i < baseline.size(); i += 4) {
        changed += baseline[i] > occluded[i];
    }
    CHECK(changed > width);
    CHECK(render(false) == baseline);
    // Tracer pixel regression: a profiled beam behind the wall is depth tested out in third
    // person, drawn in front, and gone once its 0.05 s life ends. First person ignores depth.
    aimval::TracerStyle third_person;
    third_person.id = "tracer-3p";
    third_person.view_3p = true;
    third_person.depth_test = true;
    third_person.lifetime = .05;
    third_person.width = .12;
    third_person.start_alpha = {1, 1};
    aimval::TracerStyle first_person = third_person;
    first_person.id = "tracer-1p";
    first_person.view_3p = false;
    first_person.depth_test = false;
    first_person.lifetime = .60;
    const auto beam_pixels = [&](const aimval::TracerStyle& style, double z, double age) {
        aimval::DrillTracer tracer;
        tracer.id = 1;
        tracer.start = {-1.5, .5, z};
        tracer.end = {1.5, .5, z};
        tracer.seconds = 0;
        tracer.style = &style;
        const auto pixels = render(false, std::span(&tracer, 1), age);
        unsigned beam_count = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            int diff = 0;
            for (std::size_t c = 0; c < 3; ++c) {
                diff = std::max(diff, std::abs(int(pixels[i + c]) - int(baseline[i + c])));
            }
            beam_count += diff > 2;
        }
        return beam_count;
    };
    CHECK(beam_pixels(third_person, -2., 0) > 20);
    CHECK(beam_pixels(third_person, -4., 0) == 0);
    CHECK(beam_pixels(third_person, -2., .05) == 0);
    CHECK(beam_pixels(first_person, -4., 0) > 20);
    CHECK(beam_pixels(first_person, -4., .10) == 0);
}

TEST_CASE("Arena SSAO fades out within 1 m of the camera")
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    aimval::DrillDraw draw(device.Get(), std::filesystem::path(AV_TEST_SCRATCH));
    constexpr unsigned width = 161, height = 103;
    D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    using av::sim::Triangle;
    using av::sim::Vec3;
    const Vec3 left{-4, 0, -3}, right{4, 0, -3};
    const std::array blocks{
        Triangle{left, right, Vec3{4, 0, 2}}, Triangle{left, Vec3{4, 0, 2}, Vec3{-4, 0, 2}},
        Triangle{left, right, Vec3{4, 3, -3}}, Triangle{left, Vec3{4, 3, -3}, Vec3{-4, 3, -3}},
    };
    const av::MapCamera camera{{0, .15f, -2.85f}, 0, -.2f};
    const auto render = [&](bool ssao) {
        constexpr float sky[]{.07f, .10f, .13f, 1};
        context->ClearRenderTargetView(target.Get(), sky);
        draw.draw(context.Get(), target.Get(), nullptr, width, height, camera, {}, blocks, {}, 0,
                  {}, {}, {}, {}, {}, {}, {}, 1, ssao);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<unsigned char> pixels;
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
            pixels.insert(pixels.end(), row, row + width * 4);
        }
        context->Unmap(staging.Get(), 0);
        return pixels;
    };
    const auto baseline = render(false);
    const auto occluded = render(true);
    int max_diff = 0;
    for (std::size_t i = 0; i < baseline.size(); i += 4) {
        max_diff = std::max(max_diff, std::abs(int(baseline[i]) - int(occluded[i])));
    }
    CHECK(max_diff <= 2);
}

TEST_CASE("Cloudburst shader renders a visible zone")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto textures = av::pack_root(root) / "effects/local/jett-smoke";
    if (!std::filesystem::exists(textures / "puff.png") ||
        !std::filesystem::exists(textures / "wind.png")) {
        MESSAGE("Cloudburst masks are not imported");
        return;
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    aimval::DrillDraw draw(device.Get(), root);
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
    constexpr float black[]{0, 0, 0, 1};
    context->ClearRenderTargetView(target.Get(), black);
    const std::array clouds{aimval::CloudburstVisual{{0, 0, -5}, 2, 1, 0, false}};
    draw.draw(context.Get(), target.Get(), nullptr, size, size, {}, {}, {}, {}, 0,
              {}, {}, {}, {}, {}, {}, {}, 1, false, false, {}, 0, {}, 0, clouds);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto* center = static_cast<const unsigned char*>(mapped.pData)
        + size / 2 * mapped.RowPitch + size / 2 * 4;
    CHECK(center[0] > 0);
    context->Unmap(staging.Get(), 0);
}

TEST_CASE("Scene AA resolves all sample modes, resizes and switches FXAA live")
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                   D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION,
                                   &device, nullptr, &context);
    if (FAILED(hr))
    {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &device, nullptr, &context);
    }
    REQUIRE(SUCCEEDED(hr));
    ComPtr<ID3D11InfoQueue> debug;
    device.As(&debug);
    av::SceneTarget scene;
    for (unsigned size : {32u, 64u})
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = size;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> output;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &output)));
        ComPtr<ID3D11RenderTargetView> target;
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(output.Get(), nullptr, &target)));
        for (int mode : {0, 3, 1, 2, 0})
        {
            scene.reset(device.Get(), size, size, av::aa_samples(mode), mode == 1);
            CHECK(scene.samples() == av::aa_samples(mode));
            CHECK(av::target_samples(scene.target()) == scene.samples());
            const float color[]{.25f, .5f, .75f, 1};
            context->ClearRenderTargetView(scene.target(), color);
            scene.finish(context.Get(), target.Get());
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> readback;
            REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)));
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->CopyResource(readback.Get(), output.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto *pixel = static_cast<const unsigned char *>(mapped.pData);
            CHECK(pixel[0] == 64);
            CHECK(pixel[1] == 128);
            CHECK(pixel[2] == 191);
            context->Unmap(readback.Get(), 0);
            context->ClearRenderTargetView(scene.target(), color);
            scene.finish(context.Get(), target.Get(), .5f);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->CopyResource(readback.Get(), output.Get());
            REQUIRE(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            pixel = static_cast<const unsigned char *>(mapped.pData);
            CHECK(pixel[0] == 32);
            CHECK(pixel[1] == 64);
            CHECK(pixel[2] == 96);
            context->Unmap(readback.Get(), 0);
            context->ClearRenderTargetView(scene.target(), color);
            scene.finish(context.Get(), target.Get(), 1);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->CopyResource(readback.Get(), output.Get());
            REQUIRE(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            pixel = static_cast<const unsigned char *>(mapped.pData);
            CHECK(pixel[0] == 0);
            CHECK(pixel[1] == 0);
            CHECK(pixel[2] == 0);
            context->Unmap(readback.Get(), 0);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            desc.CPUAccessFlags = 0;
        }
    }
    if (debug)
    {
        for (UINT64 i = 0; i < debug->GetNumStoredMessages(); ++i)
        {
            SIZE_T size{};
            debug->GetMessage(i, nullptr, &size);
            std::vector<unsigned char> storage(size);
            auto *message = reinterpret_cast<D3D11_MESSAGE *>(storage.data());
            REQUIRE(SUCCEEDED(debug->GetMessage(i, message, &size)));
            INFO(message->pDescription);
            CHECK(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING);
        }
    }
}

TEST_CASE("Scene render scale upscales to the full back buffer")
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                   D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION,
                                   &device, nullptr, &context);
    if (FAILED(hr))
    {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &device, nullptr, &context);
    }
    REQUIRE(SUCCEEDED(hr));
    struct Fit
    {
        unsigned scene_width, scene_height, output_width, output_height;
    };
    for (const Fit fit : {Fit{16, 8, 32, 32}, Fit{24, 24, 32, 32}, Fit{64, 64, 32, 32}})
    {
        CAPTURE(fit.scene_width);
        CAPTURE(fit.output_width);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = fit.output_width;
        desc.Height = fit.output_height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> output;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &output)));
        ComPtr<ID3D11RenderTargetView> target;
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(output.Get(), nullptr, &target)));
        unsigned width{}, height{};
        av::target_extent(target.Get(), width, height);
        CHECK(width == fit.output_width);
        CHECK(height == fit.output_height);

        av::SceneTarget scene;
        scene.reset(device.Get(), fit.scene_width, fit.scene_height, 1, false);
        const float color[]{.25f, .5f, .75f, 1};
        context->ClearRenderTargetView(scene.target(), color);
        const float black[]{0, 0, 0, 1};
        context->ClearRenderTargetView(target.Get(), black);
        scene.finish(context.Get(), target.Get());

        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> readback;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)));
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(readback.Get(), output.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto* base = static_cast<const unsigned char*>(mapped.pData);
        const auto pixel = [&](unsigned x, unsigned y) {
            return base + y * mapped.RowPitch + x * 4;
        };
        for (const auto [px, py] : {std::pair{0u, 0u},
                                    std::pair{fit.output_width - 1, 0u},
                                    std::pair{0u, fit.output_height - 1},
                                    std::pair{fit.output_width - 1, fit.output_height - 1},
                                    std::pair{fit.output_width / 2, fit.output_height / 2}})
        {
            CAPTURE(px);
            CAPTURE(py);
            const auto* value = pixel(px, py);
            CHECK(std::abs(int(value[0]) - 64) <= 1);
            CHECK(std::abs(int(value[1]) - 128) <= 1);
            CHECK(std::abs(int(value[2]) - 191) <= 1);
        }
        context->Unmap(readback.Get(), 0);
    }
}

TEST_CASE("Texture filtering changes preserve addressing and mip limits")
{
    ComPtr<ID3D11Device> device;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, nullptr)));
    D3D11_SAMPLER_DESC desc{};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    desc.AddressV = D3D11_TEXTURE_ADDRESS_MIRROR;
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> state;
    REQUIRE(SUCCEEDED(device->CreateSamplerState(&desc, &state)));
    for (unsigned value : {16u, 8u, 4u, 2u, 1u})
    {
        av::set_texture_filter(device.Get(), state, value);
        state->GetDesc(&desc);
        CHECK((desc.MaxAnisotropy == value || (value == 1 && desc.MaxAnisotropy == 0)));
        CHECK(desc.Filter ==
              (value == 1 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_ANISOTROPIC));
        CHECK(desc.AddressU == D3D11_TEXTURE_ADDRESS_WRAP);
        CHECK(desc.AddressV == D3D11_TEXTURE_ADDRESS_MIRROR);
        CHECK(desc.AddressW == D3D11_TEXTURE_ADDRESS_CLAMP);
        CHECK(desc.MaxLOD == D3D11_FLOAT32_MAX);
    }
}

TEST_CASE("D3D11Renderer recreates its swap chain and recovers cleanly")
{
    // A scheduled task under an S4U logon has no visible window station, and DXGI refuses
    // window swap chains there with DXGI_ERROR_NOT_CURRENTLY_AVAILABLE.
    USEROBJECTFLAGS flags{};
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr)
        || !(flags.dwFlags & WSF_VISIBLE)) {
        MESSAGE("Swap chain test requires an interactive window station");
        return;
    }
    av::Window window(av::WindowOptions{1, true, true, true});
    av::D3D11Renderer renderer(window.handle(), false, SIZE{320, 180});
    REQUIRE(renderer.target() != nullptr);
    REQUIRE(renderer.recreate_swapchain());
    // The released view's address can be reused, so only check that a new target exists.
    CHECK(renderer.target() != nullptr);
    CHECK(renderer.resize());
    renderer.wait_for_frame();
    const float bg[]{0.1f, 0.2f, 0.3f, 1.0f};
    renderer.clear(bg);
    (void)renderer.present(false);
}

TEST_CASE("DXGI device loss classification and controlled failure message")
{
    using av::DxgiFailureKind;
    CHECK(av::classify_dxgi_result(S_OK) == DxgiFailureKind::none);
    CHECK(av::classify_dxgi_result(S_FALSE) == DxgiFailureKind::none);
    CHECK(av::classify_dxgi_result(DXGI_STATUS_OCCLUDED) == DxgiFailureKind::occluded);
    CHECK(av::classify_dxgi_result(DXGI_ERROR_WAS_STILL_DRAWING) == DxgiFailureKind::would_block);

    // Ordinary mode/call transitions stay distinct from device loss so swap chain recovery still runs.
    CHECK(av::classify_dxgi_result(DXGI_STATUS_MODE_CHANGED) == DxgiFailureKind::swapchain_lost);
    CHECK(av::classify_dxgi_result(DXGI_ERROR_INVALID_CALL) == DxgiFailureKind::swapchain_lost);

    CHECK(av::classify_dxgi_result(DXGI_ERROR_DEVICE_REMOVED) == DxgiFailureKind::device_lost);
    CHECK(av::classify_dxgi_result(DXGI_ERROR_DEVICE_RESET) == DxgiFailureKind::device_lost);
    CHECK(av::classify_dxgi_result(DXGI_ERROR_DEVICE_HUNG) == DxgiFailureKind::device_lost);
    CHECK(av::classify_dxgi_result(DXGI_ERROR_DRIVER_INTERNAL_ERROR) == DxgiFailureKind::device_lost);

    CHECK(av::classify_dxgi_result(E_OUTOFMEMORY) == DxgiFailureKind::other_error);
    CHECK(av::classify_dxgi_result(DXGI_ERROR_ACCESS_DENIED) == DxgiFailureKind::other_error);

    const av::DeviceRemovedError err(DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_HUNG, "Present");
    CHECK(err.status() == DXGI_ERROR_DEVICE_REMOVED);
    CHECK(err.reason() == DXGI_ERROR_DEVICE_HUNG);
    const std::string what = err.what();
    CHECK(what.find("Present") != std::string::npos);
    CHECK(what.find("DXGI_ERROR_DEVICE_REMOVED") != std::string::npos);
    CHECK(what.find("DXGI_ERROR_DEVICE_HUNG") != std::string::npos);
    CHECK(what.find("0x887A0005") != std::string::npos);
    CHECK(what.find("0x887A0006") != std::string::npos);

    const std::string fallback = av::format_device_removed_message(
        nullptr, DXGI_ERROR_DEVICE_RESET, E_FAIL);
    CHECK(fallback.find("D3D11") != std::string::npos);
    CHECK(fallback.find("DXGI_ERROR_DEVICE_RESET") != std::string::npos);
    CHECK(fallback.find("HRESULT") != std::string::npos);
}

TEST_CASE("Map vertex paint keeps graded opacity without changing cutouts")
{
    using av::assets::AlphaMode;
    using av::map_detail::surface_alpha;
    CHECK(surface_alpha("plaster__VB", AlphaMode::mask) == AlphaMode::blend);
    CHECK(surface_alpha("plaster__VB", AlphaMode::opaque) == AlphaMode::opaque);
    CHECK(surface_alpha("foliage", AlphaMode::mask) == AlphaMode::mask);
    CHECK(surface_alpha("trim__VB_extra", AlphaMode::mask) == AlphaMode::mask);
}

TEST_CASE("Map materials get a stable depth state that puts decals over finish over trim over surface")
{
    using av::assets::AlphaMode;
    using namespace av::map_detail;
    const auto layer = [](const char* name, AlphaMode mode) { return depth_layer(name, mode); };
    CHECK(layer("wall_concrete", AlphaMode::opaque) == 0);
    CHECK(depth_sub("Trim_M0_Academy_Modern_Interior_01_Bright_MI") !=
          depth_sub("Trim_M0_Academy_Modern_Interior_01_MI"));
    CHECK(layer("fence_trim", AlphaMode::blend) == 1);
    CHECK(layer("floor_decal_dirt", AlphaMode::opaque) == decal_depth_layer);
    CHECK(layer("floor_Paint__VB", AlphaMode::opaque) == 4);
    CHECK(layer("floor_Paint__VB", AlphaMode::opaque) > layer("fence_trim", AlphaMode::blend));
    CHECK(layer("floor_decal_dirt", AlphaMode::opaque) > layer("floor_Paint__VB", AlphaMode::opaque));
    CHECK(layer("wall_concrete__VB", AlphaMode::opaque) == 2);
    CHECK(layer("wall_concrete__VA", AlphaMode::opaque) == 1);
    for (const char* name : {"a", "wall_concrete", "floor_Paint__VB", "trim_x__MIX"}) {
        for (const auto mode : {AlphaMode::opaque, AlphaMode::blend, AlphaMode::mask}) {
            for (unsigned salt = 0; salt < 3; ++salt) {
                const auto state = depth_state(name, mode, salt);
                CHECK(state < depth_state_count);
                CHECK(state == depth_state(name, mode, salt));
                CHECK(state / depth_sub_count == depth_layer(name, mode));
            }
        }
    }
}

TEST_CASE("Wall murals outrank opaque overlays and the salt finish separates wood trim")
{
    using av::assets::AlphaMode;
    using namespace av::map_detail;
    const auto layer = [](std::string_view name, AlphaMode mode) {
        return depth_layer(name, mode);
    };
    const auto upper = [](std::string_view name) {
        std::string result(name);
        std::ranges::transform(result, result.begin(), [](unsigned char c) {
            return static_cast<char>(std::toupper(c));
        });
        return result;
    };
    // build/validation/map-lighting-layers/before/rook-audit.txt lines 5 and 8.
    struct MuralPair
    {
        const char* mural;
        const char* wall;
    };
    constexpr MuralPair pairs[] = {
        {"Mural_0_M0_MuralEBlueIris_MI", "Castle_BricksToWeatheredBricks_M0_BlendA_Overlay_MI1"},
        {"Mural_0_M0_FlowerCorner_MI", "Stone_M1_CastleStoneTrimA_Overlay_01_MI"},
    };
    for (const auto& pair : pairs) {
        CAPTURE(pair.mural);
        CAPTURE(pair.wall);
        for (const auto mode : {AlphaMode::opaque, AlphaMode::blend, AlphaMode::mask}) {
            CHECK(layer(pair.mural, mode) > layer(pair.wall, mode));
            CHECK(layer(upper(pair.mural), mode) > layer(upper(pair.wall), mode));
            for (unsigned salt = 0; salt < 4; ++salt) {
                const auto mural = depth_state(pair.mural, mode, salt);
                const auto wall = depth_state(pair.wall, mode, salt);
                CHECK(mural < depth_state_count);
                CHECK(wall < depth_state_count);
                // The mural layer is above the wall layer, so the hash cannot tie them.
                CHECK(mural / depth_sub_count > wall / depth_sub_count);
                CHECK(mural > wall);
            }
        }
    }
    // The explicit salt finish is an overlay of the plain wood trim.
    const char* plain = "Wood_M0_VillageWoodTrimB_02_M";
    const char* salt = "Wood_M0_VillageWoodTrimB_02_Salt_MI";
    for (const auto mode : {AlphaMode::opaque, AlphaMode::blend, AlphaMode::mask}) {
        CHECK(layer(salt, mode) > layer(plain, mode));
        CHECK(layer(upper(salt), mode) > layer(upper(plain), mode));
        for (unsigned salt_index = 0; salt_index < 4; ++salt_index) {
            CHECK(depth_state(salt, mode, salt_index) > depth_state(plain, mode, salt_index));
        }
    }
    // A name that only contains "salt" is not the finish.
    CHECK(layer("SaltTools_0_M0_DollyCartA_MI", AlphaMode::opaque) == 0);
    CHECK(layer("Ground_M0_SaltGroundDirt_Blend", AlphaMode::opaque) == 0);
    // Variant suffixes keep their order and stay in the existing states for every named
    // material, including the mural cap at the top layer.
    for (const char* name : {pairs[0].mural, pairs[0].wall, pairs[1].mural, pairs[1].wall,
                             plain, salt}) {
        CAPTURE(name);
        const auto base = layer(name, AlphaMode::opaque);
        const auto mix = layer((std::string(name) + "__MIX").c_str(), AlphaMode::opaque);
        const auto va = layer((std::string(name) + "__VA").c_str(), AlphaMode::opaque);
        const auto vb = layer((std::string(name) + "__VB").c_str(), AlphaMode::opaque);
        CHECK(mix < depth_layer_count);
        CHECK(va < depth_layer_count);
        CHECK(vb < depth_layer_count);
        CHECK(mix >= base);
        CHECK(va >= base);
        CHECK(vb >= mix);
        CHECK(vb >= va);
    }
    // Uppercase names take the same layers.
    for (const char* name : {pairs[0].mural, pairs[1].mural, plain, salt}) {
        for (const auto mode : {AlphaMode::opaque, AlphaMode::blend, AlphaMode::mask}) {
            CHECK(layer(upper(name), mode) == layer(name, mode));
        }
    }
}

TEST_CASE("Chalk wall decals stay above every wall overlay variant")
{
    using av::assets::AlphaMode;
    using namespace av::map_detail;
    // Corrode B Site wall at (16.5 5.3 4.0), from the Rook pack ray read:
    // FrenchVillage_1_Chalk26 is 1.9 mm in front of the wall surface.
    constexpr std::array walls{
        "Village_MortarToVillageStoneTrimSaltBlend_M0_BlendA_Overlay_MI",
        "Village_MortarToVillageStoneTrimSaltBlend_M0_BlendA_Overlay_MI__A",
        "Village_MortarToVillageStoneTrimSaltBlend_M0_BlendA_Overlay_MI__VB",
        "Castle_BricksToWeatheredBricks_M0_BlendA_Overlay_MI1"};
    constexpr std::array decals{
        "FrenchVillage_M0_ChalkDrawingA_MI",
        "FrenchVillage_M0_ChalkDrawingB_MI",
        "FrenchVillage_M0_ChalkDrawingC_MI",
        "FrenchVillage_M0_ChalkDrawingC_MI__VB",
        "Mural_0_M0_MuralEBlueIris_MI",
        "Mural_0_M0_FlowerCorner_MI",
        "Puddles_M1_WallLeak01_MI",
        "M_Cloth_Decal_A"};
    for (const auto mode : {AlphaMode::opaque, AlphaMode::blend, AlphaMode::mask}) {
        for (const char* decal : decals) {
            CAPTURE(decal);
            CHECK(depth_layer(decal, mode) == decal_depth_layer);
            for (const char* wall : walls) {
                CAPTURE(wall);
                CHECK(depth_layer(decal, mode) > depth_layer(wall, mode));
                for (unsigned salt = 0; salt < 4; ++salt) {
                    const auto decal_state = depth_state(decal, mode, salt);
                    const auto wall_state = depth_state(wall, mode, salt);
                    CHECK(decal_state < depth_state_count);
                    CHECK(wall_state < depth_state_count);
                    CHECK(decal_state > wall_state);
                }
            }
        }
    }
    // Wall finishes keep their paint and variant ordering below the decal layer.
    CHECK(depth_layer("floor_Paint__VB", AlphaMode::opaque) == 4);
    CHECK(depth_layer("floor__A", AlphaMode::opaque) == depth_layer("floor", AlphaMode::opaque));
    CHECK(depth_layer("Village_BricksToPlasterSaltOverlay_M0_BlendA_Overlay_MI__VB",
                      AlphaMode::opaque) == 4);
    CHECK(depth_layer("floor_decal_dirt", AlphaMode::opaque) == 5);
}

TEST_CASE("Map shader keeps low-graphics normal scale and shades static sunlight with mapped normals")
{
    const auto shader = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "engine/render/shaders/static_map.hlsl";
    std::ifstream input(shader);
    REQUIRE(input.is_open());
    const std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    CHECK(source.find("cross(normal, dy) * tx.x + cross(dx, normal) * ty.x") != std::string::npos);
    CHECK(source.find("authoredNormal * (hasAuthoredNormal && !front ? -1 : 1)") != std::string::npos);
    CHECK(source.find("bakeNormal = (flags.x & 1024) ? authoredNormal : geometric") != std::string::npos);
    CHECK(source.find("if (valorant && has_baked_sun() && !(flags.x & 1024)) bakeNormal = normal;") !=
          std::string::npos);
    CHECK(source.find("valorant_light(input, normal, geometric, bakeNormal, color.rgb, ao)") !=
          std::string::npos);
    constexpr std::string_view baked = "baked_diffuse(input.lightUV, bakeNormal)";
    const auto firstBake = source.find(baked);
    REQUIRE(firstBake != std::string::npos);
    const auto secondBake = source.find(baked, firstBake + baked.size());
    REQUIRE(secondBake != std::string::npos);
    CHECK(source.find(baked, secondBake + baked.size()) != std::string::npos);
    CHECK(source.find("baked_diffuse(input.lightUV, geometric)") == std::string::npos);
    CHECK(source.find("baked_diffuse(input.lightUV, normal)") == std::string::npos);
    constexpr std::string_view scale = "bump.xy *= surface.z * .25;";
    const auto base = source.find(scale);
    REQUIRE(base != std::string::npos);
    CHECK(source.find(scale, base + scale.size()) != std::string::npos);
}

TEST_CASE("Map sun bake uses the active directional light and skips static sunlight")
{
    using av::map_detail::read_lighting;
    auto metadata = nlohmann::json::parse(R"({"fogs":[],"lights":[
        {"kind":"directional","visible":false,"affectsWorld":true},
        {"kind":"directional","visible":true,"affectsWorld":true,"intensity":7,
         "loc":[0,0,0],"rot":[-30,90,0],"color":[255,255,255]}
    ]})");
    const auto sun = read_lighting(metadata);
    CHECK(sun.sun_static);
    CHECK_FALSE(sun.bake_sun_shadows);
    CHECK(sun.sun.direction[0] == doctest::Approx(-std::sqrt(.75f)));
    CHECK(sun.sun.direction[1] == doctest::Approx(.5f));
    CHECK(sun.sun.direction[2] == doctest::Approx(0.f));

    auto& directional = metadata["lights"][1];
    directional["mobility"] = "EComponentMobility::Static";
    CHECK_FALSE(read_lighting(metadata).bake_sun_shadows);
    directional["mobility"] = "EComponentMobility::Movable";
    CHECK_FALSE(read_lighting(metadata).sun_static);
    CHECK(read_lighting(metadata).bake_sun_shadows);
    directional["castShadows"] = false;
    CHECK_FALSE(read_lighting(metadata).bake_sun_shadows);
}

TEST_CASE("Map sun is the brightest directional light, not the first")
{
    using av::map_detail::read_lighting;
    // Ascent lists a dim upward editor directional before its intensity 7 sun.
    const auto metadata = nlohmann::json::parse(R"({"fogs":[],"lights":[
        {"kind":"directional","visible":true,"affectsWorld":true,"intensity":1,
         "loc":[0,0,0],"rot":[20,-130,0],"color":[255,255,255]},
        {"kind":"directional","visible":true,"affectsWorld":true,"intensity":7,
         "loc":[0,0,0],"rot":[-30,90,0],"color":[255,210,151]},
        {"kind":"directional","visible":true,"affectsWorld":true,"intensity":2,
         "loc":[0,0,0],"rot":[-60,0,0],"color":[255,255,255]}
    ]})");
    const auto sun = read_lighting(metadata).sun;
    CHECK(sun.intensity == doctest::Approx(7 * .45f));
    CHECK(sun.direction[1] == doctest::Approx(.5f));
}

TEST_CASE("Map VFX cards fade at the quad border in both shader sources")
{
    constexpr std::string_view fade = "alpha *= smoothstep(0, .22, edge.x) * smoothstep(0, .3, edge.y);";
    const auto shader = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "engine/render/shaders/static_map.hlsl";
    std::ifstream input(shader);
    REQUIRE(input.is_open());
    const std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    CHECK(source.find(fade) != std::string::npos);
    const std::string_view include =
#include "../../engine/render/src/map_shader.inc"
        ;
    CHECK(include.find(fade) != std::string_view::npos);
}

TEST_CASE("Phase 02 invalid lightmap atlas falls back explicitly without crashing")
{
    auto pack = map_fixture("phase02-invalid-atlas");
    pack.scene.nodes.front().name = "panel#1";
    pack.blobs.erase(pack.blobs.begin());
    fixture_blob(pack, "phase02-invalid-atlas", "lightmaps.json", R"({
        "inst":{"1":{"a":0,"cs":[1,1],"cb":[0,0]}},
        "atlases":{"0":{"irr":"missing-irr.png","sh":"missing-sh.png"}},
        "K":2,"shRange":1,"shL0":1
    })");
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "phase02-invalid-atlas.pack";
    std::filesystem::create_directories(path.parent_path());
    assets::write_pack(path, pack);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::StaticMap map(device.Get(), path);
    constexpr unsigned size = 16;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    av::MapVideo video;
    CHECK(map.draw(context.Get(), target.Get(), size, size, {}, {}, video, false).drawn == 1);
}

TEST_CASE("Phase 03 spatial lighting with CollisionWorld BVH blocks light bleed across an opaque wall")
{
    // Wall plane at x = 0 spanning y in [-2, 4], z in [-2, 2].
    const std::array<av::sim::Triangle, 2> wall{{
        {{{0, -2, -2}, {0, 4, -2}, {0, 4, 2}}},
        {{{0, -2, -2}, {0, 4, 2}, {0, -2, 2}}},
    }};
    av::sim::CollisionWorld occluders(wall);
    av::SpatialLightingIndex index;
    auto add_sample = [&](std::array<float, 3> pos, std::array<float, 3> irr) {
        av::SpatialLightingSample s;
        s.position = pos;
        s.irradiance = irr;
        s.l0 = 1.f;
        s.confidence = 1.f;
        s.valid = true;
        s.provenance = av::SpatialLightingProvenance::baked_surface_approximation;
        index.add(s);
    };
    add_sample({-1.f, 1.f, 0.f}, {1.f, 0.f, 0.f});
    add_sample({1.f, 1.f, 0.f}, {0.f, 0.f, 1.f});
    auto visible = [&](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        const av::sim::Vec3 origin{a[0], a[1], a[2]};
        const av::sim::Vec3 delta{double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
        const double dist = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (dist <= 0.0001) return true;
        return !occluders.ray_blocked(origin, delta / dist, dist - 0.0001);
    };
    const auto left = index.sample({-0.1f, 1.f, 0.f}, visible);
    const auto right = index.sample({0.1f, 1.f, 0.f}, visible);
    REQUIRE(left.valid);
    REQUIRE(right.valid);
    CHECK(left.irradiance[0] > 0.99f);
    CHECK(left.irradiance[2] < 0.01f);
    CHECK(right.irradiance[2] > 0.99f);
    CHECK(right.irradiance[0] < 0.01f);
}

TEST_CASE("Phase 04 and 06 shader library compiles production and candidate entries")
{
    auto agent_lib = av::ShaderBytecode::from_library("agent");
    auto viewmodel_lib = av::ShaderBytecode::from_library("viewmodel");
    auto map_lib = av::ShaderBytecode::from_library("static_map");
    CHECK(static_cast<bool>(agent_lib.get("ps", "ps_5_0")));
    CHECK(static_cast<bool>(agent_lib.get("ps_low_candidate", "ps_5_0")));
    CHECK(static_cast<bool>(viewmodel_lib.get("ps_main", "ps_5_0")));
    CHECK(static_cast<bool>(viewmodel_lib.get("ps_low_candidate", "ps_5_0")));
    CHECK(static_cast<bool>(map_lib.get("map_ps", "ps_5_0")));
}

namespace {
// One square per entry, facing +z, with its center at `center`.
struct MapSquare {
    const char* material;
    std::array<float, 3> center;
    float half;
};

av::map_detail::Geometry square_map(const std::vector<MapSquare>& squares)
{
    av::assets::Scene scene;
    for (const auto& square : squares) {
        const auto id = static_cast<std::uint32_t>(scene.meshes.size());
        av::assets::Primitive primitive;
        primitive.material = id;
        primitive.indices = {0, 1, 2, 0, 2, 3};
        for (const auto corner : {std::array{-1.f, -1.f}, {1.f, -1.f}, {1.f, 1.f}, {-1.f, 1.f}}) {
            auto& vertex = primitive.vertices.emplace_back();
            vertex.position = {square.center[0] + corner[0] * square.half,
                               square.center[1] + corner[1] * square.half, square.center[2]};
            vertex.normal = {0, 0, 1};
        }
        const auto name = "Floor_" + std::to_string(id);
        scene.materials.push_back({square.material});
        scene.meshes.push_back({name, {std::move(primitive)}});
        constexpr std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        scene.nodes.push_back({name, id, av::assets::no_index, identity, identity, {}});
        scene.roots.push_back(id);
    }
    return av::map_detail::build_geometry(scene, nullptr, nullptr, false);
}

int square_depth(const av::map_detail::Geometry& geometry, unsigned material)
{
    const auto batch = std::ranges::find(geometry.batches, material,
                                         &av::map_detail::Batch::material);
    REQUIRE(batch != geometry.batches.end());
    return static_cast<int>(batch->depth);
}
}

TEST_CASE("map depth order keeps the surface that stands in front on top")
{
    using namespace av::map_detail;
    using av::assets::AlphaMode;
    const auto named = [](const char* name) {
        return static_cast<int>(depth_state(name, AlphaMode::opaque));
    };
    REQUIRE(named("Board_Paint_MI") > named("Paper_MI"));

    // Paper 2 mm in front of a board whose name carries a higher bias.
    auto map = square_map({{"Board_Paint_MI", {5, 5, 5}, 2}, {"Paper_MI", {5.3f, 5, 5.002f}, .1f}});
    CHECK(square_depth(map, 1) > square_depth(map, 0));
    // On one plane the names still decide.
    map = square_map({{"Board_Paint_MI", {5, 5, 5}, 2}, {"Paper_MI", {5.3f, 5, 5}, .1f}});
    CHECK(square_depth(map, 0) > square_depth(map, 1));
    // Surfaces that never overlap keep the state of their name.
    map = square_map({{"Board_Paint_MI", {5, 5, 5}, 2}, {"Paper_MI", {5.3f, 5, 5.5f}, .1f}});
    CHECK(square_depth(map, 0) == named("Board_Paint_MI"));
    CHECK(square_depth(map, 1) == named("Paper_MI"));
    // Two papers that overlap the board in a stack stay in authored order.
    map = square_map({{"Wall_Mural_MI", {5, 5, 5}, 2}, {"Paper_MI", {5.3f, 5, 5.002f}, .1f},
                      {"Pin_MI", {5.3f, 5, 5.004f}, .05f}});
    CHECK(square_depth(map, 1) > square_depth(map, 0));
    CHECK(square_depth(map, 2) > square_depth(map, 1));
    // Raised surfaces take no slope bias, which would pull them through nearby edges.
    for (const auto& batch : map.batches) CHECK(batch.slope == 0);
    // A floor decal authored just behind its floor still shows.
    map = square_map({{"Floor_MI", {5, 5, 5.002f}, 2}, {"Decal_Arrow_MI", {5.3f, 5, 5}, .1f}});
    CHECK(square_depth(map, 1) > square_depth(map, 0));
}

TEST_CASE("map pieces that meet at a border overlap instead of leaving a crack")
{
    const auto map = square_map({{"A_MI", {5, 5, 5}, 1}, {"B_MI", {7.0003f, 5, 5}, 1}});
    float left = -100;
    float right = 100;
    for (const auto& batch : map.batches) {
        for (auto i = batch.start; i < batch.start + batch.count; ++i) {
            const auto& position = map.vertices[map.indices[i]].surface.position;
            CHECK(position[2] == 5.f);
            if (batch.material == 0) left = std::max(left, position[0]);
            else right = std::min(right, position[0]);
        }
    }
    CHECK(left > right);
    CHECK(left == doctest::Approx(6.001f).epsilon(1e-5));
}

TEST_CASE("map pieces on one plane stay joined and draw in layer order")
{
    using namespace av::map_detail;
    av::assets::Scene scene;
    const auto add = [&](const char* material, float x0, float x1, float z0, float z1) {
        const auto id = static_cast<std::uint32_t>(scene.meshes.size());
        const auto known = std::ranges::find(scene.materials, material, &av::assets::Material::name);
        av::assets::Primitive primitive;
        primitive.material = static_cast<std::uint32_t>(known - scene.materials.begin());
        if (known == scene.materials.end()) scene.materials.push_back({material});
        primitive.indices = {0, 2, 1, 0, 3, 2};
        for (const auto& [x, z] : {std::pair{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}}) {
            auto& vertex = primitive.vertices.emplace_back();
            vertex.position = {x, 5, z};
            vertex.normal = {0, 1, 0};
        }
        const auto name = "Floor_" + std::to_string(id);
        scene.meshes.push_back({name, {std::move(primitive)}});
        constexpr std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        scene.nodes.push_back({name, id, av::assets::no_index, identity, identity, {}});
        scene.roots.push_back(id);
    };
    // A stair tread, the trim that shares its edge, and a small plate inside the tread.
    add("Tread_Paint_MI", 1, 5, 1, 5);
    add("Trim_MI", 5, 6, 1, 5);
    add("Plate_MI", 2, 3, 2, 3);
    // A second plate of the same material over part of the first one.
    add("Plate_MI", 2.2f, 3.1f, 2.2f, 3.1f);
    const auto map = build_geometry(scene, nullptr, nullptr, false);
    for (const auto& vertex : map.vertices) CHECK(vertex.surface.position[1] == 5.f);
    REQUIRE(depth_state("Tread_Paint_MI", av::assets::AlphaMode::opaque) >
            depth_state("Plate_MI", av::assets::AlphaMode::opaque));
    CHECK(square_depth(map, 2) > square_depth(map, 0));
    std::set<unsigned> plates;
    for (const auto& batch : map.batches) if (batch.material == 2) plates.insert(batch.depth);
    CHECK(plates.size() == 2);
}

TEST_CASE("Map build_geometry respects DM_Low detail manifest and per-instance vertex colors")
{
    using namespace av::map_detail;
    av::assets::Scene scene;
    scene.materials.push_back({"Stone_M1_RoughStoneTilesGrassBlend_MI"});

    auto add_quad = [&](const std::string& name, float x0) {
        av::assets::Primitive prim;
        prim.material = 0;
        prim.indices = {0, 1, 2};
        prim.vertices = {
            {{x0, 0.f, 0.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f, 1.f}, {0.f, 0.f}},
            {{x0 + 1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f, 1.f}, {1.f, 0.f}},
            {{x0, 0.f, 1.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f, 1.f}, {0.f, 1.f}},
        };
        const auto mesh_idx = static_cast<std::uint32_t>(scene.meshes.size());
        const auto node_idx = static_cast<std::uint32_t>(scene.nodes.size());
        scene.meshes.push_back({name, {std::move(prim)}});
        constexpr std::array<float, 16> id{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        scene.nodes.push_back({name, mesh_idx, av::assets::no_index, id, id, {}});
        scene.roots.push_back(node_idx);
    };

    add_quad("Papers_1_Ground#1", 0.f);
    add_quad("Plant_0_GroundLeavesA#2", 5.f);
    add_quad("Floor_Garden#3", 10.f);

    // Without detail manifest, both small disposable props are stripped (only Floor_Garden remains).
    const auto default_geom = build_geometry(scene, nullptr, nullptr, true);
    CHECK(default_geom.vertices.size() == 3);

    // With DM_Low manifest keeping Papers_1_Ground and dropping Plant_0_GroundLeavesA,
    // Papers_1_Ground + Floor_Garden survive (6 vertices).
    const json detail = {
        {"version", 1},
        {"mode", "dm_low"},
        {"keep", {"Papers_1_Ground"}},
        {"drop", {"Plant_0_GroundLeavesA"}},
    };
    const json vcolors = {
        {"version", 1},
        {"space", "studio-m"},
        {"tolerance", 0.05f},
        {"instances", {
            {"Floor_Garden#3", {
                {"mode", "world_points"},
                {"points", {
                    {10.01f, 0.f, 0.f, 0.1f, 0.2f, 0.3f, 1.f},
                    {11.0f, 0.f, 0.f, 0.4f, 0.5f, 0.6f, 1.f},
                }},
            }},
        }},
    };
    const auto filtered = build_geometry(scene, nullptr, nullptr, true, detail, vcolors);
    CHECK(filtered.vertices.size() == 6);
    auto with_hidden = detail;
    with_hidden["version"] = 2;
    with_hidden["instances"] = {{"Floor_Garden#3", "hidden"}};
    const auto full_detail = build_geometry(scene, nullptr, nullptr, false);
    const auto hidden_at_full_detail = build_geometry(scene, nullptr, nullptr, false, with_hidden);
    CHECK(hidden_at_full_detail.vertices.size() + 3 == full_detail.vertices.size());
    bool found_painted = false;
    for (const auto& v : filtered.vertices) {
        if (std::abs(v.surface.position[0] - 10.f) < 0.01f &&
            std::abs(v.surface.position[2]) < 0.01f) {
            CHECK(v.surface.color[0] == doctest::Approx(0.1f));
            CHECK(v.surface.color[1] == doctest::Approx(0.2f));
            CHECK(v.surface.color[2] == doctest::Approx(0.3f));
            found_painted = true;
        }
    }
    CHECK(found_painted);
    scene.materials.front().extras = R"({"aimvalBlend":{"paintBlend":true}})";
    const json paint = {{"instances", {{scene.materials.front().name,
        {{"points", {{10.f, 0.f, 0.f, .61f, .57f, 1.f, .35f}}}}}}}};
    const auto layers = build_geometry(scene, nullptr, nullptr, true, detail, vcolors, paint);
    for (const auto& v : layers.vertices) {
        const auto& p = v.surface.position;
        const bool matched = std::abs(p[0] - 10.f) < .01f && std::abs(p[2]) < .01f;
        CHECK(v.surface.color[3] == (matched ? .35f : 0.f));
        if (matched) {
            CHECK(v.surface.color[0] == doctest::Approx(.61f));
            CHECK(v.surface.color[1] == doctest::Approx(.57f));
        }
    }

    // optional_map_json returns null when absent and parses cleanly when present.
    av::assets::Pack pack;
    CHECK(optional_map_json(pack, "triad.detail.json").is_null());
    const std::string payload = R"({"version":1,"mode":"dm_low","keep":["Papers_1_Ground"]})";
    pack.blobs.push_back({"aim-maps/triad.detail.json",
                          std::vector<std::byte>(
                              reinterpret_cast<const std::byte*>(payload.data()),
                              reinterpret_cast<const std::byte*>(payload.data()) + payload.size())});
    const auto parsed = optional_map_json(pack, "triad.detail.json");
    REQUIRE(parsed.is_object());
    CHECK(parsed.at("mode") == "dm_low");

    // vertex_array mode passes linear values through once without sRGB conversion.
    const json array_vcolors = {
        {"version", 1},
        {"instances", {
            {"Floor_Garden#3", {
                {"mode", "vertex_array"},
                {"colors", {
                    {0.25f, 0.5f, 0.75f, 1.0f},
                    {0.25f, 0.5f, 0.75f, 1.0f},
                    {0.25f, 0.5f, 0.75f, 1.0f},
                }},
            }},
        }},
    };
    const auto linear_geom = build_geometry(scene, nullptr, nullptr, true, detail, array_vcolors);
    bool found_linear = false;
    for (const auto& v : linear_geom.vertices) {
        if (std::abs(v.surface.position[0] - 10.f) < 0.01f &&
            std::abs(v.surface.position[2]) < 0.01f) {
            CHECK(v.surface.color[0] == doctest::Approx(0.25f));
            CHECK(v.surface.color[1] == doctest::Approx(0.5f));
            CHECK(v.surface.color[2] == doctest::Approx(0.75f));
            CHECK(v.surface.color[3] == doctest::Approx(1.0f));
            found_linear = true;
        }
    }
    CHECK(found_linear);

    auto shifted = scene.nodes[1];
    shifted.name = "Plant_0_GroundLeavesA__c4#4";
    shifted.world[12] = 12.f;
    scene.nodes.push_back(shifted);
    scene.roots.push_back(3);
    json instance_detail = detail;
    instance_detail["version"] = 2;
    instance_detail["keep"].push_back("Plant_0_GroundLeavesA");
    instance_detail.erase("drop");
    instance_detail["instances"] = {{scene.nodes[1].name, "keep"}, {shifted.name, "drop"}};
    auto instance_geom = build_geometry(scene, nullptr, nullptr, true, instance_detail);
    CHECK(instance_geom.vertices.size() == 9);
    CHECK(std::ranges::any_of(instance_geom.vertices, [](const auto& v) {
        return std::abs(v.surface.position[0] - 5.f) < .005f;
    }));
    CHECK(std::ranges::none_of(instance_geom.vertices, [](const auto& v) {
        return v.surface.position[0] >= 12.f;
    }));
    CHECK(build_geometry(scene, nullptr, nullptr, false, instance_detail).vertices.size() == 12);
    instance_detail["drop"] = {"Plant_0_GroundLeavesA"};
    CHECK(build_geometry(scene, nullptr, nullptr, true, instance_detail).vertices.size() == 9);
    scene.nodes[3].name = scene.nodes[1].name;
    CHECK(build_geometry(scene, nullptr, nullptr, true, instance_detail).vertices.size() == 6);
}

TEST_CASE("Map vertex paint resolves transformed points and preserves ambiguous colors")
{
    using namespace av::map_detail;
    av::assets::Scene scene;
    av::assets::Primitive prim;
    prim.indices = {0, 1, 2};
    prim.vertices.resize(3);
    for (auto& vertex : prim.vertices) {
        vertex.color = {0.75f, 0.75f, 0.75f, 1.f};
    }
    prim.vertices[1].position[0] = 1.f;
    prim.vertices[2].position[2] = 1.f;
    scene.meshes.push_back({"Floor", {prim}});
    std::array<float, 16> matrix{0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 20, 2, -10, 1};
    scene.nodes.push_back({"Floor#1", 0, av::assets::no_index, matrix, matrix, {}});
    matrix[12] = 30.f;
    scene.nodes.push_back({"Floor#2", 0, av::assets::no_index, matrix, matrix, {}});
    scene.roots = {0, 1};
    const json points = {
        {"instances", {{"floor", {{"points", {
            {20.f, 2.f, -10.f, 0.25f, 0.f, 0.f, 1.f},
            {20.f, 2.f, -10.f, 0.25f, 0.f, 0.f, 1.f},
            {20.f, 2.f, -11.f, 0.25f, 0.f, 0.f, 1.f},
            {20.f, 2.f, -11.f, 0.5f, 0.f, 0.f, 1.f},
            {21.02f, 2.f, -10.f, 0.5f, 0.f, 0.f, 1.f},
            {21.f, 2.f, -10.f, 0.125f, 0.f, 0.f, 1.f},
        }}}}}},
    };
    // Open borders move by a millimeter.
    const auto close_to = [](float value, float place) { return std::abs(value - place) < .005f; };
    auto geom = build_geometry(scene, nullptr, nullptr, true, {}, points);
    REQUIRE(geom.vertices.size() == 6);
    for (const auto& v : geom.vertices) {
        const auto& pos = v.surface.position;
        const float expected = close_to(pos[0], 20) && close_to(pos[2], -10) ? 0.25f
            : close_to(pos[0], 21) ? 0.125f : 0.75f;
        CHECK(v.surface.color[0] == doctest::Approx(expected));
    }
    const json array = {{"mode", "vertex_array"}, {"colors", {
        {0.25f, 0.f, 0.f, 1.f}, {0.5f, 0.f, 0.f, 1.f}, {0.125f, 0.f, 0.f, 1.f},
    }}};
    const json arrays = {{"instances", {{"Floor#1", array}, {"floor", array}}}};
    geom = build_geometry(scene, nullptr, nullptr, true, {}, arrays);
    REQUIRE(geom.vertices.size() == 6);
    for (const auto& v : geom.vertices) {
        const auto& pos = v.surface.position;
        const float expected = close_to(pos[0], 20) ? (close_to(pos[2], -10) ? 0.25f : 0.5f)
            : close_to(pos[0], 21) ? 0.125f : 0.75f;
        CHECK(v.surface.color[0] == doctest::Approx(expected));
    }
    scene.nodes[1].name = scene.nodes[0].name;
    geom = build_geometry(scene, nullptr, nullptr, true, {}, arrays);
    CHECK(std::ranges::all_of(geom.vertices, [](const auto& v) {
        return v.surface.color[0] == 0.75f;
    }));
}
