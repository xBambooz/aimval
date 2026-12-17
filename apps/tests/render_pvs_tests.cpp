#include "av/core/json.hpp"
#include "av/render/static_map.hpp"

#include <doctest/doctest.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

constexpr unsigned width = 960;
constexpr unsigned height = 540;
constexpr unsigned sampled_eyes = 24;

struct Offscreen {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11RenderTargetView> target;

    bool create()
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, &context))) {
            return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color)) &&
               SUCCEEDED(device->CreateRenderTargetView(color.Get(), nullptr, &target));
    }

    std::vector<unsigned char> pixels()
    {
        D3D11_TEXTURE2D_DESC desc;
        color->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), color.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<unsigned char> bytes(static_cast<std::size_t>(width) * height * 4);
        for (unsigned row = 0; row < height; ++row) {
            std::copy_n(static_cast<const unsigned char*>(mapped.pData) +
                            static_cast<std::size_t>(row) * mapped.RowPitch,
                        width * 4, bytes.data() + static_cast<std::size_t>(row) * width * 4);
        }
        context->Unmap(staging.Get(), 0);
        return bytes;
    }
};

fs::path source_root() { return fs::path(AV_TEST_SOURCE_ROOT); }

fs::path content_root()
{
    if (const auto configured = std::getenv("AIMVAL_CONTENT")) {
        return configured;
    }
    return source_root() / "content";
}

std::vector<av::MapCamera> probes(const nlohmann::json& poses, const std::string& map,
                                  const std::vector<std::array<float, 3>>& eyes)
{
    constexpr float quarter = 1.5707964f;
    std::vector<av::MapCamera> result;
    for (const auto& pose : poses.at("maps").at(map)) {
        av::MapCamera camera;
        camera.eye = pose.at("eye").get<std::array<float, 3>>();
        camera.yaw = pose.at("yaw").get<float>();
        camera.pitch = pose.at("pitch").get<float>();
        result.push_back(camera);
    }
    for (const auto& eye : eyes) {
        for (unsigned heading = 0; heading < 4; ++heading) {
            av::MapCamera camera;
            camera.eye = eye;
            camera.yaw = quarter * static_cast<float>(heading);
            camera.pitch = heading % 2 ? -.2f : .1f;
            result.push_back(camera);
        }
    }
    return result;
}

}

TEST_CASE("Bind barrier and wall panel stay visible beyond the object PVS samples")
{
    const auto pack = content_root() / "maps" / "duality.pack";
    Offscreen output;
    if (!fs::is_regular_file(pack) || !output.create()) {
        MESSAGE("Skipped Bind barrier check: map pack or hardware D3D11 is unavailable");
        return;
    }

    av::StaticMap map(output.device.Get(), pack);
    av::MapCamera camera;
    camera.pitch = .1f;
    const std::pair<std::array<float, 3>, const char*> views[] = {
        {{-3.8268001f, 1.6742122f, -64.2496033f}, "Kingdom_3_ConstructionBarrier__c2686#2686 |"},
        {{-54.3824f, 2.839532f, -77.83f}, "Kingdom_0_WallPanelTopA__c3356#3356 |"},
    };

    av::MapVideo video;
    video.vfx_seconds = 5.f;
    video.map_culling = false;
    for (const auto& [eye, label] : views) {
        CAPTURE(label);
        camera.eye = eye;
        const auto hidden = map.pvs_hidden_batches(eye);
        CHECK_FALSE(hidden.empty());
        CHECK_FALSE(std::ranges::any_of(hidden, [&](unsigned batch) {
            return map.batch_label(batch).starts_with(label);
        }));
        const auto stats = map.draw(output.context.Get(), output.target.Get(), width, height,
                                    camera, {}, video, true);
        CHECK(stats.pvs_hidden > 0);
        const auto with_pvs = output.pixels();
        (void)map.draw(output.context.Get(), output.target.Get(), width, height, camera, {}, video,
                       false);
        CHECK(with_pvs == output.pixels());
    }
}

// The baked PVS must never remove a batch that reaches the picture. Every probe renders with
// PVS on and off and the pixels must match exactly. Probes are the authored poses plus
// standing eyes sampled on the floor of interior PVS cells, four headings each.
TEST_CASE("map PVS never culls a visible batch at sampled positions" * doctest::timeout(1800))
{
    const auto maps = av::read_json(source_root() / "data" / "maps.json").at("maps");
    const auto poses = av::read_json(source_root() / "data" / "render" / "poses.json");
    const auto content = content_root() / "maps";
    Offscreen output;
    // openVaim 1.5.0 ships these maps with a null PVS bake, so there is nothing to compare.
    const std::set<std::string> unbaked{"aimrush1", "aimrush2", "fastreflex"};
    unsigned hidden_total = 0;
    for (const auto& [id, info] : maps.items()) {
        CAPTURE(id);
        const auto pack = content / (id + ".pack");
        if (!fs::is_regular_file(pack)) {
            MESSAGE("Skipping missing map pack " << pack.string());
            continue;
        }
        if (!output.device && !output.create()) {
            MESSAGE("Skipped map PVS test: no hardware D3D11 adapter");
            return;
        }
        const auto eyes = av::sample_pvs_eyes(pack, sampled_eyes);
        if (eyes.empty() && unbaked.contains(id)) {
            continue;
        }
        CHECK(eyes.size() >= sampled_eyes / 2);
        av::StaticMap map(output.device.Get(), pack);
        const av::MapEnvironment environment;
        av::MapVideo video;
        video.vfx_seconds = 1.f;  // Compare culling at the same point in animated materials.
        video.map_culling = false;  // Tiny cull hides small batches on purpose; test PVS alone.
        unsigned compared = 0;
        for (const auto& camera : probes(poses, id, eyes)) {
            const auto draw = [&](bool pvs) {
                return map.draw(output.context.Get(), output.target.Get(), width, height, camera,
                                environment, video, pvs);
            };
            const auto stats = draw(true);
            const auto with_pvs = output.pixels();
            (void)draw(false);
            const auto without_pvs = output.pixels();
            hidden_total += stats.pvs_hidden;
            ++compared;
            if (with_pvs != without_pvs) {
                const auto changed = std::ranges::count_if(
                    std::views::iota(std::size_t{0}, with_pvs.size() / 4), [&](std::size_t i) {
                        return !std::equal(with_pvs.begin() + i * 4, with_pvs.begin() + i * 4 + 4,
                                           without_pvs.begin() + i * 4);
                    });
                FAIL_CHECK("PVS changed " << changed << " pixels at eye " << camera.eye[0] << ' '
                           << camera.eye[1] << ' ' << camera.eye[2] << " yaw " << camera.yaw);
            }
        }
        CHECK(compared >= 10 + sampled_eyes / 2 * 4);
    }
    if (!output.device) {
        MESSAGE("Skipped map PVS test: no map packs at " << content.string());
        return;
    }
    CHECK_MESSAGE(hidden_total > 0, "PVS culled nothing, so the comparison proves nothing");
}
