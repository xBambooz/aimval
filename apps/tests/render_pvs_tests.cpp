#include "av/core/json.hpp"
#include "av/render/static_map.hpp"

#include <doctest/doctest.h>

#include <DirectXCollision.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <limits>
#include <numbers>
#include <random>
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

TEST_CASE("Large Summit roof stays visible in merged PVS cells")
{
    const auto pack = content_root() / "maps" / "plummet.pack";
    Offscreen output;
    if (!fs::is_regular_file(pack) || !output.create()) {
        MESSAGE("Skipped Summit roof PVS check: map pack or hardware D3D11 is unavailable");
        return;
    }

    av::StaticMap map(output.device.Get(), pack);
    const std::array<float, 3> eye{42.f, -1.5f, -122.f};
    const auto hidden = map.pvs_hidden_batches(eye);
    CHECK_FALSE(std::ranges::any_of(hidden, [&](unsigned batch) {
        return map.batch_label(batch) ==
               "PLUM_Shell_Garden_AMain_Building01_Roof01__c2083#2083 | MI_Rad_Roof_Playspace_01";
    }));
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
                FAIL_CHECK(std::format("PVS changed {} pixels at eye {} {} {} yaw {}",
                                       static_cast<std::size_t>(changed), camera.eye[0],
                                       camera.eye[1], camera.eye[2], camera.yaw));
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

TEST_CASE("Plane pre-test frustum culling matches BoundingFrustum::Intersects")
{
    using namespace DirectX;
    std::mt19937 rng(20261224u);
    std::uniform_real_distribution<float> pos(-200.f, 200.f);
    std::uniform_real_distribution<float> yaw_dist(-std::numbers::pi_v<float>, std::numbers::pi_v<float>);
    std::uniform_real_distribution<float> pitch_dist(-1.4f, 1.4f);
    std::uniform_real_distribution<float> roll_dist(-0.5f, 0.5f);
    std::uniform_real_distribution<float> fov_dist(60.f, 120.f);
    std::uniform_real_distribution<float> aspect_dist(1.2f, 2.4f);
    std::uniform_real_distribution<float> extent_dist(0.05f, 80.f);
    std::uniform_real_distribution<float> small_extent(0.05f, 12.f);
    std::uniform_real_distribution<float> dist_along(0.2f, 2600.f);
    std::uniform_real_distribution<float> offset(-150.f, 150.f);

    unsigned checked = 0;
    unsigned disjoint_hits = 0;
    unsigned contains_hits = 0;
    unsigned fallback_hits = 0;
    unsigned mismatches = 0;

    for (int pose = 0; pose < 32; ++pose) {
        const XMFLOAT3 eye_f{pos(rng), pos(rng), pos(rng)};
        const float yaw = yaw_dist(rng);
        const float pitch = pitch_dist(rng);
        const float roll = pose % 4 == 0 ? 0.f : roll_dist(rng);
        const float fov_16_9 = pose % 4 == 0 ? 103.f : fov_dist(rng);
        const float aspect = pose % 4 == 0 ? 16.f / 9.f : aspect_dist(rng);
        const auto dir_arr = av::map_forward(yaw, pitch);
        const XMVECTOR eye = XMLoadFloat3(&eye_f);
        const XMVECTOR forward = XMVectorSet(dir_arr[0], dir_arr[1], dir_arr[2], 0.f);
        const XMVECTOR world_up = XMVectorSet(0.f, 1.f, 0.f, 0.f);
        XMMATRIX view = XMMatrixLookToRH(eye, forward, world_up);
        if (roll != 0.f) view = view * XMMatrixRotationZ(roll);
        const float tan_y = std::tan(fov_16_9 * (std::numbers::pi_v<float> / 360.f)) * 9.f / 16.f;
        const XMMATRIX projection = XMMatrixPerspectiveFovRH(
            std::atan(tan_y) * 2.f, aspect, av::map_camera_near, av::map_camera_far);

        BoundingFrustum local_frustum;
        BoundingFrustum frustum;
        BoundingFrustum::CreateFromMatrix(local_frustum, projection, true);
        local_frustum.Transform(frustum, XMMatrixInverse(nullptr, view));
        XMVECTOR planes[6]{};
        frustum.GetPlanes(&planes[0], &planes[1], &planes[2], &planes[3], &planes[4], &planes[5]);

        const auto compare = [&](const char* kind, const BoundingBox& box) {
            ++checked;
            const auto containment = box.ContainedBy(
                planes[0], planes[1], planes[2], planes[3], planes[4], planes[5]);
            bool fast = false;
            if (containment == DISJOINT) {
                ++disjoint_hits;
                fast = false;
            } else if (containment == CONTAINS) {
                ++contains_hits;
                fast = true;
            } else {
                ++fallback_hits;
                fast = frustum.Intersects(box);
            }
            const bool exact = frustum.Intersects(box);
            if (fast != exact) {
                ++mismatches;
                float min_abs_margin = std::numeric_limits<float>::infinity();
                for (const auto& p : planes) {
                    const float d = XMVectorGetX(XMVector4Dot(
                        XMVectorSet(box.Center.x, box.Center.y, box.Center.z, 1.f), p));
                    const float r = XMVectorGetX(XMVector3Dot(
                        XMLoadFloat3(&box.Extents), XMVectorAbs(p)));
                    min_abs_margin = (std::min)(min_abs_margin, (std::min)(std::abs(d - r), std::abs(d + r)));
                }
                MESSAGE("Mismatch (" << kind << ") pose=" << pose
                        << " containment=" << static_cast<int>(containment)
                        << " fast=" << fast << " exact=" << exact
                        << " min_margin=" << min_abs_margin
                        << " center=(" << box.Center.x << ',' << box.Center.y << ',' << box.Center.z << ')'
                        << " extents=(" << box.Extents.x << ',' << box.Extents.y << ',' << box.Extents.z << ')'
                        << " eye=(" << eye_f.x << ',' << eye_f.y << ',' << eye_f.z << ')'
                        << " yaw=" << yaw << " pitch=" << pitch << " roll=" << roll
                        << " fov=" << fov_16_9 << " aspect=" << aspect);
            }
        };

        // Random world boxes around the camera.
        for (int i = 0; i < 200; ++i) {
            const float d = dist_along(rng);
            const XMVECTOR c = eye + forward * d + XMVectorSet(offset(rng), offset(rng), offset(rng), 0.f);
            BoundingBox box;
            XMStoreFloat3(&box.Center, c);
            box.Extents = {extent_dist(rng), extent_dist(rng), extent_dist(rng)};
            compare("random", box);
        }

        // Boxes straddling each of the six frustum planes.
        XMFLOAT3 corners[BoundingFrustum::CORNER_COUNT]{};
        frustum.GetCorners(corners);
        constexpr int plane_corners[6][4] = {
            {0, 1, 2, 3}, // near
            {4, 5, 6, 7}, // far
            {1, 2, 6, 5}, // right
            {0, 3, 7, 4}, // left
            {0, 1, 5, 4}, // top
            {3, 2, 6, 7}, // bottom
        };
        std::uniform_real_distribution<float> unit(0.f, 1.f);
        for (int p = 0; p < 6; ++p) {
            for (int k = 0; k < 12; ++k) {
                const float u = unit(rng);
                const float v = unit(rng);
                const XMVECTOR c0 = XMLoadFloat3(&corners[plane_corners[p][0]]);
                const XMVECTOR c1 = XMLoadFloat3(&corners[plane_corners[p][1]]);
                const XMVECTOR c2 = XMLoadFloat3(&corners[plane_corners[p][2]]);
                const XMVECTOR c3 = XMLoadFloat3(&corners[plane_corners[p][3]]);
                const XMVECTOR pt = XMVectorLerp(XMVectorLerp(c0, c1, u), XMVectorLerp(c3, c2, u), v);
                BoundingBox box;
                XMStoreFloat3(&box.Center, pt);
                box.Extents = {small_extent(rng), small_extent(rng), small_extent(rng)};
                compare("straddle", box);
            }
        }

        // Large boxes that contain the entire frustum.
        XMVECTOR center = XMVectorZero();
        for (const auto& corner : corners) center += XMLoadFloat3(&corner);
        center *= 1.f / 8.f;
        for (int k = 0; k < 8; ++k) {
            BoundingBox box;
            XMStoreFloat3(&box.Center, center + XMVectorSet(offset(rng), offset(rng), offset(rng), 0.f));
            const float big = 4000.f + extent_dist(rng) * 10.f;
            box.Extents = {big, big, big};
            compare("containing", box);
        }

        // Boxes behind the camera.
        for (int k = 0; k < 32; ++k) {
            const float back = 5.f + extent_dist(rng) * 3.f;
            const XMVECTOR c = eye - forward * back + XMVectorSet(offset(rng) * 0.2f, offset(rng) * 0.2f, offset(rng) * 0.2f, 0.f);
            BoundingBox box;
            XMStoreFloat3(&box.Center, c);
            box.Extents = {small_extent(rng), small_extent(rng), small_extent(rng)};
            compare("behind", box);
        }

        // Boxes beyond the far plane.
        for (int k = 0; k < 16; ++k) {
            const float far_d = av::map_camera_far + 20.f + extent_dist(rng) * 3.f;
            const XMVECTOR c = eye + forward * far_d + XMVectorSet(offset(rng), offset(rng), offset(rng), 0.f);
            BoundingBox box;
            XMStoreFloat3(&box.Center, c);
            box.Extents = {small_extent(rng), small_extent(rng), small_extent(rng)};
            compare("beyond_far", box);
        }
    }

    CHECK(disjoint_hits > 0);
    CHECK(contains_hits > 0);
    CHECK(fallback_hits > 0);
    CHECK_MESSAGE(mismatches == 0, "Checked " << checked << " boxes, mismatches=" << mismatches);
}

