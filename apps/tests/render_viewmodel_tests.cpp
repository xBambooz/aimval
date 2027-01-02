#include <engine/render/viewmodel/accessory_tail.hpp>
#include <engine/render/viewmodel/accessory_body.hpp>
#include "viewmodel/fpgraph.hpp"
#include "viewmodel/legacy_player_arms.hpp"
#include "viewmodel/muzzle.hpp"
#include "viewmodel/pendulum.hpp"
#include "viewmodel/procedural.hpp"
#include "viewmodel/rig.hpp"
#include "viewmodel/viewmodel.hpp"
#include "viewmodel/viewmodel_palette_state.hpp"
#include "viewmodel/zoom_anim.hpp"
#include "texture_upload_cache.hpp"
#include "../client/drill_session.hpp"
#include "../client/map_session.hpp"
#include "../../game/screens/collection_catalog.hpp"

#include "av/assets/pack.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/skin_family.hpp"
#include "av/core/sight.hpp"
#include "av/sim/movement.hpp"
#include "av/sim/weapons.hpp"

#include <d3d11.h>
#include <doctest/doctest.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>


TEST_CASE("A mounted pendulum stays still at constant speed after four hours")
{
    using namespace av::vm;
    const PendulumBody body{{1.f, 1.4f}, 10.f, .025f, glm::mat3{.001f}};
    const auto upright = glm::angleAxis(-glm::half_pi<float>(), glm::vec3{1, 0, 0});
    constexpr glm::vec3 gravity{0, -9.80665f, 0};
    for (int fps : {144, 500}) {
        CAPTURE(fps);
        PendulumState precise;
        PendulumState rounded;
        float precise_peak = 0;
        float rounded_peak = 0;
        for (int frame = 0; frame <= fps * 2; ++frame) {
            const double elapsed = static_cast<double>(frame) / fps;
            av::ViewmodelInput input;
            input.buddy_seconds = 4 * 3600 + elapsed;
            input.seconds = static_cast<float>(input.buddy_seconds);
            const PendulumMount mount{{2 * elapsed, 0, 0}, upright};
            precise_peak = std::max(precise_peak, glm::length(
                step_pendulum(precise, body, mount, input.buddy_seconds, gravity)));
            rounded_peak = std::max(rounded_peak, glm::length(
                step_pendulum(rounded, body, mount, input.seconds, gravity)));
        }
        CHECK(precise_peak < 1e-5f);
        CHECK(rounded_peak > .01f);
    }
}

TEST_CASE("A mounted pendulum tracks gravity, swings and stops within its joint limits")
{
    using namespace av::vm;
    const PendulumBody body{{1.f, 1.4f}, 10.f, .025f, glm::mat3{.001f}};
    constexpr glm::vec3 gravity{0, -9.80665f, 0};
    const auto mount_at = [](double t, double amplitude = .012) {
        const double pulse = t < .2 ? amplitude * std::pow(std::sin(std::numbers::pi * t / .2), 4) : 0.;
        const auto upright = glm::angleAxis(-glm::half_pi<float>(), glm::vec3{1, 0, 0});
        return PendulumMount{{pulse, 0, 0}, upright *
            glm::angleAxis(static_cast<float>(pulse * 10), glm::vec3{0, 1, 0})};
    };
    const auto trace = [&](int fps, double amplitude) {
        PendulumState state;
        std::vector<glm::vec2> samples;
        for (int frame = 0; frame <= fps * 2; ++frame) {
            const double t = static_cast<double>(frame) / fps;
            const auto angles = step_pendulum(state, body, mount_at(t, amplitude), t, gravity);
            CHECK(std::isfinite(angles.x));
            CHECK(std::isfinite(angles.y));
            CHECK(std::abs(angles.x) <= body.limits.x);
            CHECK(std::abs(angles.y) <= body.limits.y);
            if (frame % (fps / 20) == 0) samples.push_back(angles);
        }
        return samples;
    };
    const auto slow = trace(60, .012);
    const auto fast = trace(500, .012);
    CHECK(glm::length(slow.front()) < 1e-6f);
    CHECK(glm::length(slow[4]) > .04f);
    CHECK(glm::length(slow.back()) < .002f);
    REQUIRE(slow.size() == fast.size());
    for (std::size_t i = 0; i < slow.size(); ++i) {
        CHECK(glm::length(slow[i] - fast[i]) < .035f);
    }
    const auto sharp_slow = trace(60, .03);
    const auto sharp_fast = trace(500, .03);
    for (std::size_t i = 0; i < sharp_slow.size(); ++i) {
        CHECK(glm::length(sharp_slow[i] - sharp_fast[i]) < .085f);
    }

    const PendulumBody constrained{{.15f, .15f}, body.damping, body.center, body.inertia};
    const auto mount = mount_at(0);
    const auto free_swing = [&](int fps) {
        PendulumState free;
        step_pendulum(free, body, mount, 0, gravity);
        free.angles.y = .5f;
        for (int frame = 1; frame <= fps / 2; ++frame) {
            step_pendulum(free, body, mount, static_cast<double>(frame) / fps, gravity);
        }
        return free.angles;
    };
    CHECK(glm::length(free_swing(60) - free_swing(500)) < 1e-5f);
    PendulumState state;
    step_pendulum(state, constrained, mount, 0, gravity);
    const auto side = gravity + glm::vec3{40, 0, 0};
    for (int frame = 1; frame <= 120; ++frame) {
        const auto angles = step_pendulum(state, constrained, mount, frame / 60., side);
        if (frame > 60) CHECK(angles.y == -constrained.limits.y);
    }
    CHECK(glm::length(step_pendulum(state, constrained, mount, 1, gravity)) < 1e-6f);
    CHECK(glm::length(step_pendulum(state, constrained, mount, 8, gravity)) < 1e-6f);
    CHECK(glm::length(step_pendulum(state, constrained, mount, 8.01, gravity, true)) < 1e-6f);
    auto invalid = mount;
    invalid.position.x = std::numeric_limits<double>::quiet_NaN();
    CHECK(step_pendulum(state, constrained, invalid, 8.02, gravity) == glm::vec2{});
}


TEST_CASE("Only exact legacy arm-only exports may infer a contiguous mesh range")
{
    using av::vm::implicit_legacy_arm_mesh;
    CHECK(implicit_legacy_arm_mesh("chamber-player-arms", 9159, 14822, 455292));
    CHECK(implicit_legacy_arm_mesh("jett-player-arms", 11178, 17116, 549816));
    CHECK(implicit_legacy_arm_mesh("neon-player-arms", 6246, 10818, 314748));
    CHECK_FALSE(implicit_legacy_arm_mesh("chamber-player-arms", 9159, 14822, 455291));
    CHECK_FALSE(implicit_legacy_arm_mesh("chamber-player-arms", 9159, 14822, 455293));
    CHECK_FALSE(implicit_legacy_arm_mesh("unknown-player-arms", 9159, 14822, 455292));
    CHECK_FALSE(implicit_legacy_arm_mesh("chamber-abilities-player-arms", 9159, 14822, 455292));
    CHECK_FALSE(implicit_legacy_arm_mesh("chamber-player-arms", 9158, 14822, 455252));
}


TEST_CASE("model texture uploads share only matching content, options and devices")
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> gpu, other_gpu;
    for (auto** device : {gpu.GetAddressOf(), other_gpu.GetAddressOf()}) {
        REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, device, nullptr, nullptr)));
    }
    using View = ComPtr<ID3D11ShaderResourceView>;
    int uploads = 0;
    const auto acquire = [&](ID3D11Device* device, const av::assets::Texture& input,
                             bool color = false, bool flip = false) {
        return av::reuse_texture_upload<View>(device, input, color, flip, [&] {
            ++uploads;
            const D3D11_TEXTURE2D_DESC desc{1, 1, 1, 1,
                color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM,
                {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
            const D3D11_SUBRESOURCE_DATA pixels{input.mips[0].bytes.data(), 4, 0};
            ComPtr<ID3D11Texture2D> resource;
            REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, &pixels, &resource)));
            View view;
            REQUIRE(SUCCEEDED(device->CreateShaderResourceView(resource.Get(), nullptr, &view)));
            return view;
        });
    };
    const av::assets::Texture first{av::assets::TextureFormat::rgba8, false, {{1, 1, {1, 2, 3, 4}}}};
    auto second = first;
    auto same = acquire(gpu.Get(), first);
    CHECK(acquire(gpu.Get(), second)->Get() == same->Get());
    CHECK(uploads == 1);
    second.mips[0].bytes[1]++;
    CHECK(acquire(gpu.Get(), second)->Get() != same->Get());
    CHECK(acquire(gpu.Get(), first, true)->Get() != same->Get());
    CHECK(acquire(gpu.Get(), first, false, true)->Get() != same->Get());
    CHECK(acquire(other_gpu.Get(), first)->Get() != same->Get());
    CHECK(uploads == 5);
    const std::weak_ptr<const View> lifetime = same;
    same.reset();
    CHECK(lifetime.expired());
    CHECK(acquire(gpu.Get(), first)->Get() != nullptr);
    CHECK(uploads == 6);
}


TEST_CASE("viewmodel idle grips keep both wrists at the authored weapon-relative positions")
{
    struct Grip {
        const char* id;
        glm::vec3 right;
        glm::vec3 left;
    };
    // First-frame wrist minus gun Root, in camera metres, from the FP_Core idle
    // sequences and the WeaponPoint socket on R_WeaponMaster.
    const Grip vandal{"default-vandal", {.04137f, -.04335f, .06603f},
                      {-.02218f, .00321f, -.33898f}};
    const Grip grips[]{
        vandal,
        {"phantom", {.04567f, -.03414f, .06659f}, {-.01413f, .01312f, -.32588f}},
        {"classic", {.03338f, -.03696f, .06013f}, {-.03527f, -.07383f, .03330f}},
        {"ghost", {.03303f, -.03627f, .06237f}, {-.03943f, -.07321f, .03552f}},
        {"sheriff", {.03640f, -.03365f, .07547f}, {-.03586f, -.07948f, .08040f}},
        {"prime-vandal", vandal.right, vandal.left},
        {"kuronami-vandal-standard", vandal.right, vandal.left},
    };
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    for (const auto& grip : grips) {
        CAPTURE(grip.id);
        const auto path = source / "content/viewmodels" / (std::string(grip.id) + ".pack");
        if (!std::filesystem::exists(path)) continue;
        if (!gpu) {
            REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                nullptr, 0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
        }
        av::Viewmodel model(gpu.Get(), path, source, grip.id);
        for (const bool mirrored : {false, true}) {
            CAPTURE(mirrored);
            av::ViewmodelInput input;
            input.native_graph_frame = true;
            input.left_handed = mirrored;
            model.prepare(input);
            const auto root = model.gun_bone_view_position("Root");
            REQUIRE(root);
            const auto check_wrist = [&](const char* name, glm::vec3 expected) {
                CAPTURE(name);
                const auto wrist = model.ability_socket(name);
                REQUIRE(wrist);
                if (mirrored) expected.x = -expected.x;
                const glm::vec3 offset{(*wrist)[12] - (*root)[0], (*wrist)[13] - (*root)[1],
                                       (*wrist)[14] - (*root)[2]};
                CHECK(glm::length(offset - expected) < .0001f);
            };
            check_wrist("R_Hand", grip.right);
            check_wrist("L_Hand", grip.left);
        }
    }
}

TEST_CASE("viewmodel hip and ADS movement keep both wrists fixed in weapon socket space")
{
    using namespace av::vm;
    Rig rig;
    rig.names = {"Root", "WeaponGameOverride", "R_WeaponMaster", "L_Weapon_HandOffset",
                 "R_Weapon_HandTarget", "L_Shoulder", "L_Elbow", "L_Hand",
                 "R_Shoulder", "R_Elbow", "R_Hand"};
    rig.parents = {-1, 0, 1, 2, 2, 0, 5, 6, 0, 8, 9};
    rig.bind.resize(rig.names.size());
    rig.bind[5].position = {0.f, -10.f, 0.f};
    rig.bind[6].position = {20.f, -10.f, 0.f};
    rig.bind[7].position = {20.f, 10.f, 0.f};
    rig.bind[8].position = {0.f, 10.f, 0.f};
    rig.bind[9].position = {20.f, 10.f, 0.f};
    rig.bind[10].position = {20.f, -10.f, 0.f};
    const auto ik = find_arm_ik_rig(rig);
    const int socket = rig.index("R_WeaponMaster");
    REQUIRE(ik.valid());
    REQUIRE(socket >= 0);
    const auto grip = sample_wrist_grip(rig.bind, rig, ik, socket);
    const auto idle_world = rig.world(rig.bind);
    for (const float ads : {0.f, .5f, 1.f}) {
        CAPTURE(ads);
        auto pose = rig.bind;
        pose[socket].position = {-2.f, 1.f, 0.f};
        pose[socket].rotation = glm::angleAxis(.03f, glm::vec3{0.f, 0.f, 1.f});
        pose[6].rotation = glm::angleAxis(.10f, glm::vec3{0.f, 0.f, 1.f});
        pose[9].rotation = glm::angleAxis(-.20f, glm::vec3{0.f, 0.f, 1.f});
        const auto animated_world = rig.world(pose);
        ProceduralOffset lean{};
        lean.alpha = 1.f;
        lean.translation_rig = {-1.f, 0.f, 1.f};
        apply_wgo_procedural(pose, rig, ik, lean, {}, {}, ads, &grip);
        const auto world = rig.world(pose);
        const auto expected_socket = glm::vec3(animated_world[socket][3]) +
            lean.translation_rig * (1.f - ads);
        CHECK(glm::length(glm::vec3(world[socket][3]) - expected_socket) < .001f);
        const auto inverse_socket = glm::inverse(world[socket]);
        for (const auto& arm : ik.arms) {
            CAPTURE(arm.hand);
            const auto offset = glm::inverse(idle_world[socket]) * idle_world[arm.hand];
            const auto drifted = glm::inverse(animated_world[socket]) * animated_world[arm.hand];
            REQUIRE(glm::length(glm::vec3(drifted[3] - offset[3])) > .1f);
            const auto result = inverse_socket * world[arm.hand];
            CHECK(glm::length(glm::vec3(result[3] - offset[3])) < .001f);
            CHECK(glm::abs(glm::dot(glm::quat_cast(result), glm::quat_cast(offset))) > .99999f);
        }
    }
}

TEST_CASE("viewmodel fallback weapon root matches exported weapon socket poses")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto packs = source / "content/viewmodels";
    const auto scratch = std::filesystem::path(AV_TEST_SCRATCH);
    const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    struct Reference {
        const char* id;
        std::array<float, 3> idle;
        std::array<float, 3> first_shot;
        std::array<float, 3> second_shot;
    };
    // Camera-relative Root at the exported FP_Core_Skeleton WeaponPoint socket on the animated
    // R_WeaponMaster bone, at idle and 1/30 s after shots 0.1 s apart.
    const Reference references[] = {
        {"bandit", {.18178f, -.15621f, -.54431f}, {.18141f, -.16201f, -.50736f},
            {.18137f, -.16205f, -.50700f}},
        {"ghost", {.18178f, -.15620f, -.54431f}, {.18165f, -.15576f, -.52644f},
            {.18161f, -.15580f, -.52609f}},
        {"default-vandal", {.13761f, -.19111f, -.26920f}, {.13686f, -.19177f, -.26728f},
            {.13686f, -.19186f, -.26692f}},
        {"sheriff", {}, {.15886f, -.13723f, -.47176f}, {}},
        {"knife", {}, {.41740f, -.21413f, -.72529f}, {}},
    };
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    for (const auto& reference : references) {
        CAPTURE(std::string(reference.id));
        const auto filename = std::string(reference.id) + ".pack";
        if (!std::filesystem::exists(packs / filename)) {
            continue; // Stock viewmodel packs are optional in asset-free test checkouts.
        }
        if (!gpu) {
            REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
        }
        auto pack = av::assets::read_pack(packs / filename);
        const auto it = std::ranges::find(pack.blobs,
            "aim-viewmodel/" + std::string(reference.id) + ".json", &av::assets::PackedBlob::name);
        REQUIRE(it != pack.blobs.end());
        auto manifest = nlohmann::json::parse(it->bytes.begin(), it->bytes.end());
        // Read the root through the public muzzle query without changing the pose or skinning.
        for (auto& name : manifest["gun"]["skeleton"]["names"]) {
            if (name == "Muzzle" || name == "MuzzlePoint") name = "TestMuzzle";
            if (name == "Root") name = "Muzzle";
        }
        manifest.erase("silencer");
        const auto json_bytes = manifest.dump();
        it->bytes.resize(json_bytes.size());
        std::memcpy(it->bytes.data(), json_bytes.data(), json_bytes.size());
        std::filesystem::create_directories(scratch);
        const auto path = scratch / ("s21-" + suffix + "-" + filename);
        av::assets::write_pack(path, pack);
        av::Viewmodel model(gpu.Get(), path, source, reference.id);
        std::filesystem::remove(path);
        const auto check = [&](const av::ViewmodelInput& input, const std::array<float, 3>& expected) {
            model.prepare(input);
            const auto position = model.muzzle_view_position();
            REQUIRE(position.has_value());
            for (std::size_t axis = 0; axis < expected.size(); ++axis) {
                CAPTURE(axis);
                CAPTURE((*position)[axis]);
                const float tolerance = std::string_view(reference.id) == "knife" ? .0001f : .00002f;
                CHECK(std::abs((*position)[axis] - expected[axis]) < tolerance);
            }
        };
        const bool first_only = std::string_view(reference.id) == "sheriff" ||
            std::string_view(reference.id) == "knife";
        if (!first_only) check({}, reference.idle);
        av::ViewmodelInput shot;
        shot.seconds = shot.fire_seconds = 1.f / 30.f;
        shot.is_melee = std::string_view(reference.id) == "knife";
        check(shot, reference.first_shot);
        shot.seconds += .1f;
        shot.fire_burst_span = shot.fire_interval_seconds = .1f;
        shot.fire_burst_index = 1;
        if (!first_only) check(shot, reference.second_shot);
        if (std::string_view(reference.id) == "knife") {
            shot.seconds = shot.fire_seconds = 1.f / 30.f;
            shot.melee_combo = 0;
            model.prepare(shot);
            const auto first = model.muzzle_view_position();
            REQUIRE(first);
            shot.melee_combo = 1;
            model.prepare(shot);
            const auto second = model.muzzle_view_position();
            REQUIRE(second);
            CHECK(*first != *second);
            shot.melee_combo = 2;
            model.prepare(shot);
            REQUIRE(model.muzzle_view_position());
            CHECK(*model.muzzle_view_position() != *first);
            CHECK(*model.muzzle_view_position() != *second);
            shot.melee_combo = 3;
            model.prepare(shot);
            REQUIRE(model.muzzle_view_position());
            CHECK(*model.muzzle_view_position() == *first);
            shot.melee_heavy = true;
            model.prepare(shot);
            REQUIRE(model.muzzle_view_position());
            CHECK(*model.muzzle_view_position() != *first);
            CHECK(*model.muzzle_view_position() != *second);
        }
        if (std::string_view(reference.id) == "bandit") {
            av::ViewmodelInput movement;
            movement.forward_speed = 4.f;
            movement.right_speed = 3.f;
            movement.moving = 1.f;
            movement.zoomable = false;
            movement.warmup_seconds = .6f;
            check(movement, {.17822f, -.16336f, -.52124f});
        }
        if (std::string_view(reference.id) == "default-vandal" &&
            std::filesystem::exists(std::filesystem::path(AV_UPSTREAM_DIR) /
                "app/site/aim-ads/viewmodel.fpgraph.f955f486d1.json")) {
            av::ViewmodelInput native_idle;
            native_idle.native_graph_frame = true;
            // Live native graph frames keep the R_WeaponMaster (WeaponPoint) child transform
            // instead of snapping up to WeaponGameOverride.
            check(native_idle, reference.idle);

            av::ViewmodelInput native_shot;
            native_shot.native_graph_frame = true;
            native_shot.seconds = native_shot.fire_seconds = 1.f / 30.f;
            model.prepare(native_shot);
            const auto pos = model.muzzle_view_position();
            REQUIRE(pos.has_value());
            // Recoil kick moves R_WeaponMaster back toward the camera (+Z) while keeping its Y.
            CHECK((*pos)[2] > reference.idle[2] + 0.03f);
            CHECK(std::abs((*pos)[1] - reference.idle[1]) < 0.005f);
        }
    }
}

TEST_CASE("Xenohunter melee selects each motion by combo")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto path = source / "content/viewmodels/xenohunter-knife.pack";
    if (!std::filesystem::exists(path)) {
        MESSAGE("Xenohunter pack is not available");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
        0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    auto pack = av::assets::read_pack(path);
    const auto it = std::ranges::find(pack.blobs, "aim-viewmodel/xenohunter-knife.json",
                                      &av::assets::PackedBlob::name);
    REQUIRE(it != pack.blobs.end());
    auto manifest = nlohmann::json::parse(it->bytes.begin(), it->bytes.end());
    for (auto& name : manifest["gun"]["skeleton"]["names"]) {
        if (name == "Muzzle" || name == "MuzzlePoint") name = "TestMuzzle";
        if (name == "Root") name = "Muzzle";
    }
    const auto bytes = manifest.dump();
    it->bytes.resize(bytes.size());
    std::memcpy(it->bytes.data(), bytes.data(), bytes.size());
    const auto scratch = std::filesystem::path(AV_TEST_SCRATCH);
    std::filesystem::create_directories(scratch);
    const auto temp = scratch / ("xenohunter-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pack");
    av::assets::write_pack(temp, pack);
    av::Viewmodel model(gpu.Get(), temp, source, "xenohunter-knife");
    std::filesystem::remove(temp);
    av::ViewmodelInput input;
    input.is_melee = true;
    input.seconds = input.fire_seconds = .2f;
    std::array<std::array<float, 3>, 7> positions;
    for (unsigned i = 0; i < positions.size(); ++i) {
        input.melee_combo = i;
        model.prepare(input);
        REQUIRE(model.muzzle_view_position());
        positions[i] = *model.muzzle_view_position();
        for (unsigned j = 0; j < i; ++j) CHECK(positions[i] != positions[j]);
    }
    input.melee_combo = 7;
    model.prepare(input);
    REQUIRE(model.muzzle_view_position());
    CHECK(*model.muzzle_view_position() == positions[0]);
}
TEST_CASE("melee montage curves mute the movement and aim layers separately")
{
    const auto mute = av::vm::LayerMute::read(nlohmann::json::parse(
        R"({"duration":1.0,"disable":{"additive":[1,1,0],"spring":[1,0,0]}})"));
    using av::vm::LayerMute;
    CHECK(LayerMute::at(mute.additive, .25f, mute.duration) == doctest::Approx(1.f));
    CHECK(LayerMute::at(mute.additive, .75f, mute.duration) == doctest::Approx(.5f));
    CHECK(LayerMute::at(mute.spring, .25f, mute.duration) == doctest::Approx(.5f));
    CHECK(LayerMute::at(LayerMute::read(nlohmann::json{{"duration", 1.f}}).spring, 0, 1) == 0.f);

    // One bone: a held run offset of 2 cm on x and an aim offset of 4 cm on y.
    const std::array<float, 14> held{2, 0, 0, 0, 0, 0, 1, 0, 4, 0, 0, 0, 0, 1};
    const auto manifest = nlohmann::json::parse(R"({"tScale":100,"qScale":32767,
        "slots":{"walkAdd":"run","runAdd":"run"},
        "offsets":{"run.anim":[0,0],"run.hold":[0,28],"aim.anim":[0,0],"aim.hold":[28,28]},
        "clips":{"run":{"frames":1,"duration":1,"bones":[],"hold":["b"]},
                 "aim":{"frames":1,"duration":1,"bones":[],"hold":["b"]}},
        "blendSpaces":{"aimPrimary":{"axes":[{"min":-90,"max":90,"grid":1},{"min":-90,"max":90,"grid":1}],
            "samples":["aim"],"grid":[[[0,1]],[[0,1]],[[0,1]],[[0,1]]]}}})");
    av::vm::Rig rig;
    rig.names = {"b"};
    rig.parents = {-1};
    rig.bind = {{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}}};
    const av::vm::FpGraph graph(manifest, std::as_bytes(std::span(held)), rig, true);
    auto pose = rig.bind;
    graph.apply(pose, rig, 0, 1, 0, {}, nullptr, .5f, {}, 1.f, .25f);
    CHECK(pose[0].position.x == doctest::Approx(1.f));
    CHECK(pose[0].position.y == doctest::Approx(1.f));
    CHECK(av::vm::gun_motion_tuning("melee").primary_stiffness == doctest::Approx(500.f));
}

TEST_CASE("knife crouch and stand clips follow the crouch transition rules")
{
    using Crouch = av::vm::FpGraphState::Crouch;
    constexpr float frame = 1.f / 60.f;
    av::vm::FpGraphState state;
    state.crouch_in_length = .5666667f;
    state.crouch_out_length = .9f;
    const auto run = [&](int frames, float step) {
        for (int i = 0; i < frames; ++i) {
            const float alpha = std::clamp(state.last_crouch_alpha + step, 0.f, 1.f);
            state.update(frame, 0.f, 5.4f, true, alpha);
        }
    };
    run(5, 0.f);
    CHECK(state.crouch == Crouch::none);
    run(1, .2f);
    CHECK(state.crouch == Crouch::in);
    CHECK(state.crouch_in_time == 0.f);
    run(12, .2f);
    CHECK(state.crouch_weights().x == doctest::Approx(1.f));
    run(60, 0.f); // Holding the crouch ends the clip and never restarts it.
    CHECK(state.crouch == Crouch::none);
    CHECK(state.crouch_weights().x == 0.f);
    run(1, -.2f);
    CHECK(state.crouch == Crouch::out);
    run(12, -.2f);
    CHECK(state.crouch_weights().y == doctest::Approx(1.f));
    run(60, 0.f);
    CHECK(state.crouch == Crouch::none);

    av::vm::FpGraphState gun; // Graphs without the clips never enter a transition.
    gun.update(frame, 0.f, 5.4f, true, .2f);
    CHECK(gun.crouch == Crouch::none);
}

TEST_CASE("fpgraph resolves nested hip slots and applies HermiteCubic move_blend")
{
    std::array<float, 28> held{
        1.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, // idleAdd: +1 X
        3.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, // walkAdd: +3 X
        0.f, 2.f, 0.f, 0.f, 0.f, 0.f, 1.f, // crouchInAdd
        0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, // aim
    };
    const auto manifest = nlohmann::json::parse(R"({
        "tScale":1,"qScale":1,
        "offsets":{
            "idle.anim":[0,0],"idle.hold":[0,28],
            "walk.anim":[0,0],"walk.hold":[28,28],
            "cin.anim":[0,0],"cin.hold":[56,28],
            "aim.anim":[0,0],"aim.hold":[84,28]},
        "slots":{"hip":{"idleAdd":"idle","walkAdd":"walk","crouchInAdd":"cin"},"alt":{}},
        "clips":{
            "idle":{"bones":[],"hold":["b"],"frames":1,"duration":1},
            "walk":{"bones":[],"hold":["b"],"frames":1,"duration":1},
            "cin":{"bones":[],"hold":["b"],"frames":1,"duration":0.5,"rate":1},
            "aim":{"bones":[],"hold":["b"],"frames":1,"duration":1}},
        "blendSpaces":{"aimPrimary":{"axes":[{"min":-1,"max":1,"grid":1},{"min":-1,"max":1,"grid":1}],
            "samples":["aim"],"grid":[[[0,1]],[[0,1]],[[0,1]],[[0,1]]]}}})");
    av::vm::Rig rig;
    rig.names = {"b"};
    rig.parents = {-1};
    rig.bind = {{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}}};
    const av::vm::FpGraph graph(manifest, std::as_bytes(std::span(held)), rig, true);
    CHECK(graph.slot_length("crouchInAdd") == doctest::Approx(0.5f));

    av::vm::FpGraphState state;
    state.move_blend = 0.25f;
    auto pose = rig.bind;
    // Raw moving=1.0 is ignored when state is provided; smoothstep(0.25) = 0.15625.
    graph.apply(pose, rig, 0.f, 1.f, 0.f, {}, &state, 1.f);
    const float expected_x = 1.f * (1.f - 0.15625f) + 3.f * 0.15625f;
    CHECK(pose[0].position.x == doctest::Approx(expected_x));
}

TEST_CASE("fpgraph matches upstream bone transforms")
{
    const auto* fixture = std::getenv("AIMVAL_FPGRAPH_FIXTURE");
    if (!fixture) {
        return; // The Node-backed CTest case supplies the fixture.
    }
    const auto reference = av::read_json(fixture);
    const auto base = reference.at("graph").get<std::string>();
    const auto* upstream = std::getenv("AIMVAL_UPSTREAM");
    const auto root = upstream ? std::filesystem::path(upstream)
                               : std::filesystem::path(AV_UPSTREAM_DIR);
    const auto model = av::read_json(root / "app/site/aim-viewmodel/default-vandal.json");
    const auto rig = av::vm::read_rig(model.at("arms").at("skeleton"));
    const auto manifest = av::read_json(base + ".json");
    const auto bytes = av::assets::read_asset_bytes(base + ".bin");
    const av::vm::FpGraph graph(manifest, bytes, rig, false);
    const auto compare = [&](const av::vm::Pose& pose, const nlohmann::json& expected) {
        REQUIRE(pose.size() == expected.size());
        for (std::size_t i = 0; i < pose.size(); ++i) {
            const auto v = expected.at(i).get<std::array<float, 10>>();
            CAPTURE(rig.names[i]);
            CHECK(glm::length(pose[i].position - glm::vec3{v[0], v[1], v[2]}) < .0002f);
            auto q = glm::quat{v[6], v[3], v[4], v[5]};
            if (glm::dot(pose[i].rotation, q) < 0) {
                q = -q;
            }
            CHECK(glm::length(pose[i].rotation - q) < .00002f);
            CHECK(glm::length(pose[i].scale - glm::vec3{v[7], v[8], v[9]}) < .00001f);
        }
    };

    for (const auto& test : reference.at("cases")) {
        CAPTURE(test.value("name", test.value("space", "")));
        av::vm::Pose pose;
        if (test.contains("space")) {
            const auto input = test.at("input").get<std::array<float, 2>>();
            pose = graph.aim(test.at("space").get<std::string>(), {input[0], input[1]});
        } else {
            pose = graph.clip(test.at("name").get<std::string>(), test.at("time").get<float>());
        }
        compare(pose, test.at("bones"));
        auto local = rig.bind;
        av::vm::apply_delta(local, pose, rig, test.at("weight").get<float>());
        compare(local, test.at("localPose"));
    }
}

TEST_CASE("viewmodel aim-lag spring converges, clamps, and mirrors")
{
    av::vm::AimLagSpring spring;
    CHECK(spring.aim_yaw() == doctest::Approx(0.0f));
    CHECK(spring.aim_pitch() == doctest::Approx(0.0f));

    spring.add_delta(20.0f, -10.0f);
    CHECK(spring.active());
    CHECK(spring.aim_yaw() == doctest::Approx(-15.0f));
    CHECK(spring.aim_pitch() == doctest::Approx(7.5f));

    for (int i = 0; i < 120; ++i) {
        spring.step(1.0f / 60.0f);
    }
    CHECK_FALSE(spring.active());
    CHECK(spring.aim_yaw() == doctest::Approx(0.0f).epsilon(0.01));
    CHECK(spring.aim_pitch() == doctest::Approx(0.0f).epsilon(0.01));

    spring.add_delta(500.0f, -500.0f);
    CHECK(spring.aim_yaw() == doctest::Approx(-89.0f));
    CHECK(spring.aim_pitch() == doctest::Approx(89.0f));
}

TEST_CASE("viewmodel procedural lean, lowering curve, ADS attenuation, and left-handed mirror")
{
    CHECK(av::vm::procedural_bob_curve(0.0f) == doctest::Approx(0.0f));
    CHECK(av::vm::procedural_bob_curve(0.2f) == doctest::Approx(0.0f));
    CHECK(av::vm::procedural_bob_curve(0.6f) > 0.0f);
    CHECK(av::vm::procedural_bob_curve(0.6f) < 1.0f);
    CHECK(av::vm::procedural_bob_curve(1.0f) == doctest::Approx(1.0f));

    const auto lower_hip = av::vm::procedural_lower(5.4f, 5.4f, false, 0.0f);
    CHECK(lower_hip.alpha == doctest::Approx(0.8f));
    CHECK(lower_hip.translation_rig.x == doctest::Approx(-5.0f));
    CHECK(lower_hip.translation_rig.z == doctest::Approx(-1.25f));
    CHECK(lower_hip.pitch_deg == doctest::Approx(0.5f));

    const auto lower_zoomable = av::vm::procedural_lower(5.4f, 5.4f, true, 0.0f);
    CHECK(lower_zoomable.alpha == doctest::Approx(1.0f));

    const auto lower_half_ads = av::vm::procedural_lower(5.4f, 5.4f, true, 0.5f);
    CHECK(lower_half_ads.alpha == doctest::Approx(0.5f));
    CHECK(av::vm::procedural_lower(5.4f, 5.4f, true, 1.0f).alpha == doctest::Approx(0.0f));

    const auto lean_rh = av::vm::procedural_lean(2.0f, 4.0f, false, false);
    const auto lean_lh = av::vm::procedural_lean(2.0f, 4.0f, true, true);
    CHECK(lean_rh.alpha == doctest::Approx(0.67f));
    CHECK(lean_lh.alpha == doctest::Approx(1.0f));
    CHECK(lean_lh.translation_rig.y == doctest::Approx(-lean_rh.translation_rig.y));
    CHECK(lean_lh.roll_deg == doctest::Approx(-lean_rh.roll_deg));
    CHECK(lean_lh.pitch_deg == doctest::Approx(lean_rh.pitch_deg));
}

TEST_CASE("viewmodel skin locomotion inherits only missing stock airborne clips")
{
    const std::array<float, 14> held{
        0.f, 2.f, 0.f, 0.f, 0.f, 0.f, 1.f,
        0.f, -4.f, 0.f, 0.f, 0.f, 0.f, 1.f,
    };
    auto manifest = nlohmann::json::parse(R"({
        "tScale":1,"qScale":1,
        "offsets":{"jump.anim":[0,0],"jump.hold":[0,28],"land.anim":[0,0],"land.hold":[28,28]},
        "slots":{"jumpAdd":"jump","jumpLandAdd":"land"},
        "clips":{"jump":{"bones":[],"hold":["root"],"frames":1,"duration":1},
                 "land":{"bones":[],"hold":["root"],"frames":1,"duration":1}}
    })");
    av::vm::Rig rig;
    rig.names = {"root"};
    rig.parents = {-1};
    rig.bind.resize(1);
    const auto bytes = std::as_bytes(std::span(held));
    const av::vm::FpGraph stock(manifest, bytes, rig, true);
    manifest["slots"] = nlohmann::json::object();
    SUBCASE("skin has neither clip") {
        manifest["clips"].clear();
    }
    SUBCASE("skin has its own jump") {
        manifest["slots"]["jumpAdd"] = "land";
        manifest["clips"].erase("jump");
    }
    av::vm::FpGraph skin(manifest, bytes, rig, true);
    skin.inherit_airborne(stock);
    av::vm::FpGraphState state;
    const auto offset = [&] {
        auto pose = rig.bind;
        skin.apply(pose, rig, 0.f, 0.f, 0.f, {}, &state);
        return pose[0].position.y;
    };
    CHECK(offset() == doctest::Approx(0.f));
    state.jump_blend = 1.f;
    CHECK(offset() == doctest::Approx(manifest["slots"].empty() ? 2.f : -4.f));
    state.jump_blend = 0.f;
    state.land_blend = 1.f;
    CHECK(offset() == doctest::Approx(-2.f));
}

TEST_CASE("viewmodel stock Vandal graph animates jump and landing for skins without a graph")
{
    const auto root = std::filesystem::path(AV_UPSTREAM_DIR) / "app/site";
    const auto routes = av::read_json(std::filesystem::path(AV_TEST_SOURCE) / "data/render/viewmodel-graphs.json");
    const auto base = root / routes.at("ads").at("viewmodel").get<std::string>();
    if (!std::filesystem::exists(base.string() + ".json")) return;
    const auto model = av::read_json(root / "aim-viewmodel/default-vandal.json");
    const auto rig = av::vm::read_rig(model.at("arms").at("skeleton"));
    const av::vm::FpGraph graph(av::read_json(base.string() + ".json"),
        av::assets::read_asset_bytes(base.string() + ".bin"), rig, false);
    av::vm::FpGraphState state;
    const auto sample = [&] {
        auto pose = rig.bind;
        graph.apply(pose, rig, 0.f, 0.f, 0.f, {}, &state);
        return rig.world(pose);
    };
    const auto idle = sample();
    state.jump_time = .1f;
    state.jump_blend = 1.f;
    CHECK(sample() != idle);
    state.jump_blend = 0.f;
    state.land_time = .1f;
    state.land_blend = 1.f;
    CHECK(sample() != idle);
}

TEST_CASE("viewmodel landing blends from the airborne pose without a contact snap")
{
    // The landing starts with a nonzero offset, as an additive clip can.
    const std::array<float, 14> held{
        0.f, 2.f, 0.f, 0.f, 0.f, .01745f, .99985f,
        0.f, -5.f, 0.f, 0.f, 0.f, -.01745f, .99985f,
    };
    auto manifest = nlohmann::json::parse(R"({
        "tScale":1,"qScale":1,
        "offsets":{"jump.anim":[0,0],"jump.hold":[0,28],"land.anim":[0,0],"land.hold":[28,28]},
        "slots":{"jumpAdd":"jump","jumpLandAdd":"land"},
        "clips":{"jump":{"bones":[],"hold":["root"],"frames":1,"duration":1,"loop":false},
                 "land":{"bones":[],"hold":["root"],"frames":1,"duration":1,"loop":false}}
    })");
    av::vm::Rig rig;
    rig.names = {"root", "muzzle", "hand"};
    rig.parents = {-1, 0, 0};
    rig.bind.resize(3);
    rig.bind[1].position = {10.f, 0.f, 0.f};
    rig.bind[2].position = {-5.f, 0.f, 0.f};
    const auto bytes = std::as_bytes(std::span(held));
    const av::vm::FpGraph authored(manifest, bytes, rig, true);
    manifest["slots"] = nlohmann::json::object();
    const av::vm::FpGraph fallback(manifest, bytes, rig, true);
    const auto neutral = rig.world(rig.bind);

    for (const int hz : {60, 120}) {
        const float dt = 1.f / hz;
        for (const float speed : {0.f, 4.f}) {
            CAPTURE(hz);
            CAPTURE(speed);
            av::vm::FpGraphState state;
            auto previous = neutral;
            for (int i = -hz / 3; i <= hz; ++i) {
                CAPTURE(i);
                const bool grounded = i >= 0 && i != 3;
                state.update(dt, speed, 5.4f, grounded, 0.f);
                auto pose = rig.bind;
                authored.apply(pose, rig, 0.f, 0.f, 0.f, {}, &state);
                auto fallback_pose = rig.bind;
                fallback.apply(fallback_pose, rig, 0.f, 0.f, 0.f, {}, &state);
                CHECK(rig.world(fallback_pose) == neutral);
                const auto world = rig.world(pose);
                for (std::size_t bone = 0; bone < world.size(); ++bone) {
                    const float delta = glm::distance(glm::vec3(world[bone][3]),
                                                      glm::vec3(previous[bone][3]));
                    const float cosine = std::abs(glm::dot(glm::quat_cast(world[bone]),
                                                          glm::quat_cast(previous[bone])));
                    if (i == 0) {
                        CHECK(delta < .65f);
                    }
                    CHECK(delta < 120.f * dt);
                    CHECK(cosine > std::cos(glm::radians(65.f * dt) * .5f));
                    CHECK(glm::distance(glm::vec3(world[bone][3]),
                                        glm::vec3(neutral[bone][3])) < 2.8f);
                }
                if (i == 0) {
                    CHECK(state.land_blend > 0.f);
                }
                if (i == 4) {
                    CHECK(state.land_time == doctest::Approx(4.f * dt));
                }
                previous = world;
            }
            CHECK(previous == neutral);
        }
    }
}

TEST_CASE("viewmodel re-equip discards a cached jump or landing")
{
    for (const bool holster_during_landing : {false, true}) {
        CAPTURE(holster_during_landing);
        av::vm::FpGraphState state;
        state.update(.05f, 0.f, 5.4f, false, 0.f);
        state.update(.05f, 0.f, 5.4f, false, 0.f);
        REQUIRE_FALSE(state.was_grounded);
        REQUIRE(state.jump_time > 0.f);
        if (holster_during_landing) {
            state.update(.05f, 0.f, 5.4f, true, 0.f);
            REQUIRE(state.land_blend > 0.f);
        }

        for (const auto [elapsed, equip_restarted] :
             {std::pair{.4f, true}, std::pair{.4f, false}, std::pair{.05f, true}}) {
            CAPTURE(elapsed);
            CAPTURE(equip_restarted);
            auto resumed = state;
            const float dt = resumed.begin_frame(elapsed, equip_restarted, true);
            resumed.update(dt, 0.f, 5.4f, true, 0.f);
            resumed.update(1.f / 60.f, 0.f, 5.4f, true, 0.f);
            CHECK(resumed.was_grounded);
            CHECK_FALSE(resumed.landing);
            CHECK(resumed.airborne_time == 0.f);
            CHECK(resumed.jump_time == 0.f);
            CHECK(resumed.jump_blend == 0.f);
            CHECK(resumed.land_time == 0.f);
            CHECK(resumed.land_blend == 0.f);
        }
    }
}

TEST_CASE("viewmodel landing camera shake envelope and melee airborne dip")
{
    constexpr float dip = 0.02f;
    av::vm::LandingCameraShake shake;
    shake.trigger(0.20f);
    CHECK_FALSE(shake.active());

    CHECK(shake.fall_distance(-10.f, true, -9.f, false) == 0.f);
    CHECK(shake.fall_distance(-9.f, false, -8.f, false) == 0.f);
    CHECK(shake.fall_distance(-8.f, false, -9.f, false) == 0.f);
    shake.trigger(shake.fall_distance(-9.f, false, -10.f, true));
    CHECK(shake.fall_distance(-10.f, true, -10.f, true) == 0.f);
    REQUIRE(shake.active());
    shake.advance(0.05f);
    const auto peak = shake.sample();
    CHECK(peak.eye_y_m == doctest::Approx(-dip));
    CHECK(peak.roll_rad == doctest::Approx(0.5f * std::numbers::pi_v<float> / 180.0f));

    shake.advance(0.0625f);
    const auto mid = shake.sample();
    CHECK(mid.eye_y_m == doctest::Approx(-dip / 2));

    shake.advance(0.07f);
    CHECK_FALSE(shake.active());
    CHECK(shake.sample().eye_y_m == doctest::Approx(0.0f));

    av::vm::MeleeAirborneState melee;
    for (int i = 0; i < 20; ++i) {
        melee.update(0.02f, false, -5.0f);
    }
    CHECK(melee.lift() > 0.02f);
    CHECK(melee.pitch() > 0.04f);
    for (int i = 0; i < 40; ++i) {
        melee.update(0.02f, true, 0.0f);
    }
    CHECK(melee.lift() == doctest::Approx(0.0f).epsilon(0.001));
    CHECK(melee.pitch() == doctest::Approx(0.0f).epsilon(0.001));
}

TEST_CASE("victim hit roll classes follow the damage type camera mods")
{
    using av::vm::HitRollKind;
    using av::vm::hit_roll_kind;
    for (const auto* id : {"vandal", "phantom", "bulldog", "warden", "guardian", "sheriff", "operator", "marshal",
                           "outlaw", "headhunter", "tourdeforce", "ares"}) {
        CAPTURE(id);
        CHECK(hit_roll_kind(id, true) == HitRollKind::rifle);
        CHECK(hit_roll_kind(id, false) == HitRollKind::none);
    }
    for (const auto* id : {"classic", "ghost", "frenzy", "spectre", "stinger"}) {
        CAPTURE(id);
        CHECK(hit_roll_kind(id, true) == HitRollKind::pistol);
        CHECK(hit_roll_kind(id, false) == HitRollKind::none);
    }
    for (const auto* id : {"bucky", "judge", "shorty"}) {
        CAPTURE(id);
        CHECK(hit_roll_kind(id, true) == HitRollKind::shotgun);
        CHECK(hit_roll_kind(id, false) == HitRollKind::none);
    }
    // BasePawn.ShouldAimPunch: Odin plays the machine gun roll on a non headshot hit, Ares has no body roll.
    CHECK(hit_roll_kind("odin", false) == HitRollKind::machine_gun);
    CHECK(hit_roll_kind("ares", false) == HitRollKind::none);
    CHECK(hit_roll_kind("odin", true) == HitRollKind::rifle);
    CHECK(hit_roll_kind("knife", true) == HitRollKind::none);
    CHECK(hit_roll_kind("", true) == HitRollKind::none);
}

TEST_CASE("victim hit roll parameters match the HitRollEffect assets")
{
    using av::vm::HitRollKind;
    const auto& rifle = av::vm::hit_roll_params(HitRollKind::rifle);
    CHECK(rifle.duration == doctest::Approx(0.2f));
    CHECK(rifle.blend_in == doctest::Approx(0.05f));
    CHECK(rifle.blend_out == doctest::Approx(0.15f));
    CHECK(rifle.pitch_deg == doctest::Approx(4.5f));
    CHECK(rifle.roll_deg == doctest::Approx(5.0f));
    const auto& tagged = av::vm::hit_roll_params(HitRollKind::land_tagged);
    CHECK(tagged.pitch_deg == doctest::Approx(-3.0f));
    CHECK(tagged.roll_deg == doctest::Approx(12.0f));
    CHECK(av::vm::hit_roll_params(HitRollKind::pistol).roll_deg == doctest::Approx(4.0f));
    CHECK(av::vm::hit_roll_params(HitRollKind::shotgun).roll_deg == doctest::Approx(1.75f));
    CHECK(av::vm::hit_roll_params(HitRollKind::machine_gun).pitch_deg == doctest::Approx(3.0f));
}

TEST_CASE("victim hit roll envelope and roll direction")
{
    constexpr float deg = std::numbers::pi_v<float> / 180.0f;
    av::vm::HitRollShake shake;
    CHECK_FALSE(shake.on_hit("vandal", false, 0.25f));
    CHECK_FALSE(shake.active());

    REQUIRE(shake.on_hit("vandal", true, 0.25f));
    CHECK(shake.sample().pitch_rad == doctest::Approx(0.0f));
    shake.advance(0.05f);
    const auto peak = shake.sample();
    CHECK(peak.pitch_rad == doctest::Approx(4.5f * deg));
    CHECK(peak.yaw_rad == doctest::Approx(0.35f * deg));
    CHECK(peak.roll_rad == doctest::Approx(5.0f * deg));
    shake.advance(0.075f);
    CHECK(shake.sample().pitch_rad == doctest::Approx(2.25f * deg));
    shake.advance(0.08f);
    CHECK_FALSE(shake.active());
    CHECK(shake.sample().pitch_rad == 0.0f);
    CHECK(shake.sample().roll_rad == 0.0f);

    // A phase of 0.75 rolls the other way.
    av::vm::HitRollShake other;
    REQUIRE(other.on_hit("vandal", true, 0.75f));
    other.advance(0.05f);
    CHECK(other.sample().roll_rad == doctest::Approx(-5.0f * deg));
    CHECK(other.sample().pitch_rad == doctest::Approx(4.5f * deg));

    // The pistol roll blends out for longer than its duration, so it peaks below the full amplitude.
    av::vm::HitRollShake pistol;
    REQUIRE(pistol.on_hit("classic", true, 0.25f));
    pistol.advance(0.0375f);
    CHECK(pistol.sample().pitch_rad == doctest::Approx(3.25f * deg * (0.225f - 0.0375f) / 0.2625f));
}

TEST_CASE("victim hit rolls wait 0.75 s between rolls and Odin rolls on body hits")
{
    av::vm::HitRollShake shake;
    REQUIRE(shake.on_hit("vandal", true, 0.25f));
    shake.advance(0.5f);
    CHECK_FALSE(shake.on_hit("vandal", true, 0.25f));
    // A hit that plays no roll does not restart the window.
    CHECK_FALSE(shake.on_hit("vandal", false, 0.25f));
    shake.advance(0.24f);
    CHECK_FALSE(shake.on_hit("vandal", true, 0.25f));
    shake.advance(0.02f);
    CHECK(shake.on_hit("vandal", true, 0.25f));

    av::vm::HitRollShake odin;
    REQUIRE(odin.on_hit("odin", false, 0.25f));
    odin.advance(0.025f);
    CHECK(odin.sample().pitch_rad == doctest::Approx(3.0f * std::numbers::pi_v<float> / 180.0f));
    odin.advance(0.1f);
    CHECK_FALSE(odin.on_hit("odin", false, 0.25f));

    shake.reset();
    CHECK(shake.on_hit("classic", true, 0.25f));
}

TEST_CASE("landing while tagged adds the larger roll scaled by the landing curve")
{
    constexpr float deg = std::numbers::pi_v<float> / 180.0f;
    av::vm::HitRollShake shake;
    shake.on_land_tagged(0.20f, 0.25f);
    CHECK_FALSE(shake.active());

    shake.on_land_tagged(2.0f, 0.25f);
    REQUIRE(shake.active());
    shake.advance(0.025f);
    const auto s = shake.sample();
    CHECK(s.roll_rad == doctest::Approx(12.0f * deg * (0.4f - 0.025f) / 0.375f));
    CHECK(s.pitch_rad == doctest::Approx(-3.0f * deg));
    shake.advance(0.4f);
    CHECK_FALSE(shake.active());

    // Both rolls add, and the hit roll cooldown does not gate the landing roll.
    av::vm::HitRollShake both;
    REQUIRE(both.on_hit("vandal", true, 0.25f));
    both.on_land_tagged(2.0f, 0.25f);
    both.advance(0.05f);
    CHECK(both.sample().pitch_rad == doctest::Approx((4.5f - 3.0f * (0.4f - 0.05f) / 0.375f) * deg));
}

TEST_CASE("tagged landing shake plays once per active hit tag across bhop landings")
{
    av::vm::HitRollShake shake;
    av::sim::PlayerState player;
    av::sim::apply_hit_tag(player, 0);
    REQUIRE(av::sim::tag_scale(player) < 1.0);

    int started = 0;
    for (int hop = 0; hop < 6; ++hop) {
        // Airborne frames pause hitTagElapsed, matching movement.cpp.
        player.grounded = false;
        shake.note_tag(av::sim::tag_scale(player) < 1.0);
        // Each bhop touches the ground for one tick.
        player.grounded = true;
        player.hitTagElapsed += av::sim::tick_seconds;
        REQUIRE(av::sim::tag_scale(player) < 1.0);
        if (shake.on_land_tagged(3.0f, 0.25f)) {
            ++started;
            CHECK(hop == 0);
        }
        shake.note_tag(av::sim::tag_scale(player) < 1.0);
        shake.advance(0.5f);
    }
    CHECK(started == 1);
}

TEST_CASE("fresh damage hit while airborne re-arms the tagged landing shake")
{
    av::vm::HitRollShake shake;
    av::sim::PlayerState player;
    av::sim::apply_hit_tag(player, 0);
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));
    shake.advance(0.5f);

    // A new hit refreshes the tag while airborne and re-arms the one-shot roll.
    player.grounded = false;
    av::sim::apply_hit_tag(player, 0);
    CHECK(player.hitTagElapsed == doctest::Approx(0.0));
    shake.on_tag_hit();
    shake.note_tag(av::sim::tag_scale(player) < 1.0);
    player.grounded = true;
    player.hitTagElapsed += av::sim::tick_seconds;
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));
}

TEST_CASE("tag expiry clears the tagged landing latch for a later hit")
{
    av::vm::HitRollShake shake;
    av::sim::PlayerState player;
    av::sim::apply_hit_tag(player, 0);
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));
    shake.advance(0.5f);

    player.hitTagType = -1;
    player.hitTagElapsed = 0;
    REQUIRE(av::sim::tag_scale(player) == 1.0);
    shake.note_tag(av::sim::tag_scale(player) < 1.0);

    av::sim::apply_hit_tag(player, 0);
    shake.on_tag_hit();
    shake.note_tag(av::sim::tag_scale(player) < 1.0);
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));
}

TEST_CASE("tagged landing deadzone does not consume the latch and reset clears it")
{
    av::vm::HitRollShake shake;
    CHECK_FALSE(shake.on_land_tagged(0.25f, 0.25f));
    CHECK_FALSE(shake.active());
    // The deadzone landing did not consume the one-shot latch.
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.75f));

    shake.note_tag(true);
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));
    shake.note_tag(false);
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));

    shake.reset();
    CHECK(shake.on_land_tagged(3.0f, 0.25f));
    CHECK_FALSE(shake.on_land_tagged(3.0f, 0.25f));
}

TEST_CASE("victim hit roll phase generator stays in range")
{
    av::vm::HitRollShake shake;
    float lo = 1.0f;
    float hi = 0.0f;
    for (int i = 0; i < 1000; ++i) {
        const float p = shake.next_phase();
        REQUIRE(p >= 0.0f);
        REQUIRE(p < 1.0f);
        lo = std::min(lo, p);
        hi = std::max(hi, p);
    }
    CHECK(lo < 0.1f);
    CHECK(hi > 0.9f);
}

TEST_CASE("viewmodel landing camera dip saturates at the largest fall scale")
{
    constexpr float dip = 0.02f;
    for (const float fall_distance : {5.0f, 30.0f}) {
        CAPTURE(fall_distance);
        av::vm::LandingCameraShake shake;
        shake.trigger(fall_distance);
        REQUIRE(shake.active());
        shake.advance(0.025f);
        CHECK(shake.sample().eye_y_m == doctest::Approx(-dip));
        shake.advance(0.025f);
        CHECK(shake.sample().eye_y_m == doctest::Approx(-2 * dip));
        CHECK(shake.sample().roll_rad == doctest::Approx(std::numbers::pi_v<float> / 180.0f));
        shake.advance(0.0625f);
        CHECK(shake.sample().eye_y_m == doctest::Approx(-dip));
        shake.advance(0.0625f);
        CHECK_FALSE(shake.active());
        CHECK(shake.sample().eye_y_m == 0.0f);
        CHECK(shake.sample().roll_rad == 0.0f);
    }
}

TEST_CASE("DrillSession full jump camera arc reaches and recovers from its landing dip")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const aimval::Drill arena{"aimval-arena", "Arena", "", "arena", "vandal", "arena.json"};
    aimval::DrillSession session(source, arena, 0);
    aimval::PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    aimval::Settings settings{};
    settings.pitch_limit = 89;
    constexpr double frame = 1.0 / 240.0;
    for (int i = 0; i < 120; ++i) {
        session.advance(frame, nullptr);
    }
    const float standing = session.camera(103).eye[1];
    av::InputSample down, up;
    const auto jump = player.binds.at("jump").at(0).get<unsigned>();
    down.edges.push_back({jump, true, 0});
    up.edges.push_back({jump, false, 0});
    session.apply_input(down, player, settings);
    session.apply_input(up, player, settings);
    float previous = standing;
    float highest = standing;
    float lowest = standing;
    float largest_step = 0.0f;
    for (int i = 0; i < 480; ++i) {
        session.advance(frame, nullptr);
        const float eye = session.camera(103).eye[1];
        highest = std::max(highest, eye);
        lowest = std::min(lowest, eye);
        largest_step = std::max(largest_step, std::abs(eye - previous));
        previous = eye;
    }
    CHECK(highest > standing + 0.8f);
    constexpr float dip = 0.02f;
    const float expected_dip = dip * (highest - standing - 0.25f) / 1.75f;
    CHECK(standing - lowest == doctest::Approx(expected_dip).epsilon(0.08));
    CHECK(largest_step < 0.06f);
    CHECK(previous == doctest::Approx(standing));
}

TEST_CASE("viewmodel recoil kick-back decays over 0.25s")
{
    CHECK(av::vm::procedural_recoil_kick(-0.1f, 2.0f, 1.0f, 5.0f, 10, false).kick_alpha ==
          doctest::Approx(0.0f));

    const auto start = av::vm::procedural_recoil_kick(0.0f, 2.0f, 1.0f, 5.0f, 10, false);
    CHECK(start.kick_alpha == doctest::Approx(1.0f));
    CHECK(start.loco_scale == doctest::Approx(0.4f));
    CHECK(start.kick_back_cm == doctest::Approx(-4.0f));
    CHECK(start.pitch_deg == doctest::Approx(0.56f));
    CHECK(start.yaw_deg == doctest::Approx(0.6f));

    const auto mirrored = av::vm::procedural_recoil_kick(0.0f, 2.0f, 1.0f, 5.0f, 10, true);
    CHECK(mirrored.yaw_deg == doctest::Approx(-0.6f));

    const auto mid = av::vm::procedural_recoil_kick(0.125f, 2.0f, 1.0f, 5.0f, 10, false);
    CHECK(mid.kick_alpha == doctest::Approx(0.75f));

    const auto end = av::vm::procedural_recoil_kick(0.25f, 2.0f, 1.0f, 5.0f, 10, false);
    CHECK(end.kick_alpha == doctest::Approx(0.0f));
    CHECK(end.loco_scale == doctest::Approx(1.0f));
}

TEST_CASE("viewmodel motion tuning follows upstream's weapon table and movement states")
{
    const auto vandal = av::vm::gun_motion_tuning("prelude-chaos-vandal");
    CHECK(vandal.fire_blend_out == doctest::Approx(0.25f));
    CHECK(vandal.secondary_stiffness == doctest::Approx(220.0f));
    const auto phantom = av::vm::gun_motion_tuning("phantom");
    CHECK(phantom.fire_blend_out == doctest::Approx(0.1f));
    CHECK(phantom.kick_distance == doctest::Approx(0.5f));
    CHECK(av::vm::gun_motion_tuning("guardian").secondary_stiffness == doctest::Approx(775.0f));
    CHECK(av::vm::gun_motion_tuning("classic").primary_stiffness == doctest::Approx(400.0f));
    CHECK(av::vm::gun_motion_tuning("classic").secondary_stiffness == doctest::Approx(1000.0f));
    CHECK(av::vm::gun_motion_tuning("ghost").secondary_stiffness == doctest::Approx(1050.0f));
    CHECK(av::vm::gun_motion_tuning("sheriff").primary_stiffness == doctest::Approx(400.0f));
    CHECK(av::vm::gun_motion_tuning("sheriff").secondary_stiffness == doctest::Approx(900.0f));
    CHECK(av::vm::gun_motion_tuning("frenzy").secondary_stiffness == doctest::Approx(1100.0f));
    CHECK(av::vm::gun_motion_tuning("bucky").primary_stiffness == doctest::Approx(500.0f));
    CHECK(av::vm::gun_motion_tuning("judge").primary_stiffness == doctest::Approx(290.0f));

    CHECK(av::vm::procedural_recoil_kick(0.0f, 2.0f, 1.0f, 5.0f, 10, false, 3.0f).kick_back_cm ==
          doctest::Approx(-12.0f));

    // Walking and crouching reach full movement weight at their own top speed.
    CHECK(av::vm::movement_alpha(5.4f, 5.4f, false, false, 1.0f) == doctest::Approx(1.0f));
    CHECK(av::vm::movement_alpha(5.4f * 0.6f, 5.4f, false, true, 1.0f) == doctest::Approx(1.0f));
    CHECK(av::vm::movement_alpha(5.4f * 0.35f, 5.4f, true, false, 1.0f) == doctest::Approx(1.0f));
    CHECK(av::vm::movement_alpha(5.4f * 0.76f, 5.4f, false, false, 0.76f) ==
          doctest::Approx(1.0f));
    CHECK(av::vm::movement_alpha(1.0f, 0.0f, false, false, 1.0f) == doctest::Approx(0.0f));
}

TEST_CASE("viewmodel aim sway secondary spring trails the primary")
{
    av::vm::AimSway sway;
    sway.configure("vandal");
    // A right turn: upstream's last minus current yaw is negative, which drives the east pose.
    sway.add_delta(-10.0f, 0.0f);
    sway.step(0);
    CHECK(sway.primary().aim_yaw() == doctest::Approx(7.5f));
    CHECK(sway.secondary().aim_yaw() == doctest::Approx(7.5f));
    for (int i = 0; i < 6; ++i) {
        sway.step(1.0f / 60.0f);
    }
    CHECK(sway.secondary().aim_yaw() > sway.primary().aim_yaw() + 1.0f);

    sway.configure("vandal");
    CHECK(sway.secondary().active());
    sway.configure("phantom");
    CHECK_FALSE(sway.secondary().active());
}

TEST_CASE("viewmodel aim sway keeps the 240 FPS response at other frame rates")
{
    using av::vm::AimSway;
    const auto tuning = av::vm::gun_motion_tuning("vandal");
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto pack = source / "content/viewmodels/default-vandal.pack";
    std::optional<av::Viewmodel> before;
    std::optional<av::Viewmodel> after;
    if (std::filesystem::is_regular_file(pack)) {
        Microsoft::WRL::ComPtr<ID3D11Device> gpu;
        REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
            0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
        before.emplace(gpu.Get(), pack, source, "default-vandal");
        after.emplace(gpu.Get(), pack, source, "default-vandal");
    }
    const auto project = [](av::Viewmodel& model, const av::vm::AimLagSpring& primary,
                            const av::vm::AimLagSpring& secondary, float time) {
        av::ViewmodelInput input;
        input.native_graph_frame = true;
        input.seconds = input.equip_seconds = 5.f + time;
        input.fov_horizontal = 103.f;
        input.aim_yaw = primary.aim_yaw();
        input.aim_pitch = primary.aim_pitch();
        input.aim_yaw2 = secondary.aim_yaw();
        input.aim_pitch2 = secondary.aim_pitch();
        model.prepare(input);
        const auto muzzle = model.muzzle_view_position();
        REQUIRE(muzzle);
        const float scale = 1280.f / (-(*muzzle)[2] * std::tan(glm::radians(103.f) / 2));
        return glm::vec2{1280.f + (*muzzle)[0] * scale, 720.f - (*muzzle)[1] * scale};
    };
    for (const auto timing : {AimSway::InputTiming::before_step, AimSway::InputTiming::after_step}) {
        for (const int fps : {60, 240, 480, 500, 1000, 0}) {
            CAPTURE(fps);
            AimSway sway;
            sway.configure("vandal");
            av::vm::AimLagSpring primary{tuning.primary_stiffness, tuning.primary_damping};
            av::vm::AimLagSpring secondary{tuning.secondary_stiffness, tuning.secondary_damping};
            auto old_primary = primary;
            auto old_secondary = secondary;
            float worst_px = 0.f;
            float worst_px_per_second = 0.f;
            glm::vec2 last_error{};
            for (int segment = 0; segment < 10; ++segment) {
                const float yaw_rate = segment < 4 ? 800.f : segment < 7 ? -300.f : 0.f;
                const float pitch_rate = yaw_rate / 4;
                constexpr std::array uncapped{0.00045, 0.00070, 0.00110, 0.00125, 0.00150};
                const int frames = fps ? fps / 20 : 50;
                for (int sample = 0; sample < frames; ++sample) {
                    const double dt = fps ? 1.0 / fps : uncapped[sample % uncapped.size()];
                    const float dy = static_cast<float>(yaw_rate * dt);
                    const float dp = static_cast<float>(pitch_rate * dt);
                    if (yaw_rate != 0) sway.add_delta(dy, dp);
                    sway.step(dt, timing);
                    for (auto* spring : {&old_primary, &old_secondary}) {
                        const float old_dt = static_cast<float>(dt);
                        if (timing == AimSway::InputTiming::after_step) spring->step(old_dt);
                        spring->add_delta(dy, dp);
                        if (timing == AimSway::InputTiming::before_step) spring->step(old_dt);
                    }
                }
                for (int sample = 0; sample < 12; ++sample) {
                    for (auto* spring : {&primary, &secondary}) {
                        if (timing == AimSway::InputTiming::after_step) spring->step(1.f / 240);
                        spring->add_delta(yaw_rate / 240, pitch_rate / 240);
                        if (timing == AimSway::InputTiming::before_step) spring->step(1.f / 240);
                    }
                }
                if (fps == 240) {
                    CHECK(sway.primary().aim_yaw() == primary.aim_yaw());
                    CHECK(sway.primary().aim_pitch() == primary.aim_pitch());
                    CHECK(sway.secondary().aim_yaw() == secondary.aim_yaw());
                    CHECK(sway.secondary().aim_pitch() == secondary.aim_pitch());
                }
                CHECK(sway.primary().aim_yaw() == doctest::Approx(primary.aim_yaw()).epsilon(2e-5));
                CHECK(sway.primary().aim_pitch() == doctest::Approx(primary.aim_pitch()).epsilon(2e-5));
                CHECK(sway.secondary().aim_yaw() == doctest::Approx(secondary.aim_yaw()).epsilon(2e-5));
                CHECK(sway.secondary().aim_pitch() == doctest::Approx(secondary.aim_pitch()).epsilon(2e-5));
                if (before) {
                    const float time = (segment + 1) / 20.f;
                    const auto old_px = project(*before, old_primary, old_secondary, time);
                    const auto new_px = project(*after, sway.primary(), sway.secondary(), time);
                    const auto error = new_px - old_px;
                    worst_px = std::max(worst_px, glm::length(error));
                    worst_px_per_second = std::max(worst_px_per_second, glm::length(error - last_error) * 20);
                    last_error = error;
                }
            }
            if (before) {
                if (fps == 240) CHECK(worst_px == 0.f);
                MESSAGE(std::string_view{timing == AimSway::InputTiming::before_step ? "Drill" : "Online"},
                        " cadence ", fps, " max old/new muzzle px ", worst_px,
                        ", 50 ms interval velocity delta px/s ", worst_px_per_second);
            }
        }
    }
}

TEST_CASE("fpgraph fire montage is additive and blends out")
{
    const std::filesystem::path root = AV_UPSTREAM_DIR;
    const auto base = root / "app/site/aim-ads/viewmodel.fpgraph.f955f486d1";
    const auto model_path = root / "app/site/aim-viewmodel/default-vandal.json";
    if (!std::filesystem::exists(base.string() + ".json") || !std::filesystem::exists(model_path)) {
        return;
    }
    const auto rig = av::vm::read_rig(av::read_json(model_path).at("arms").at("skeleton"));
    const auto bytes = av::assets::read_asset_bytes(base.string() + ".bin");
    const av::vm::FpGraph graph(av::read_json(base.string() + ".json"), bytes, rig, false);
    REQUIRE(graph.has_fire());

    const auto moved = [&](float seconds) {
        auto pose = rig.bind;
        graph.apply_fire(pose, rig, seconds, 0.0f, 0.25f);
        float largest = 0.0f;
        for (std::size_t i = 0; i < pose.size(); ++i) {
            largest = std::max(largest, glm::length(pose[i].position - rig.bind[i].position));
            largest = std::max(largest, 1.0f - std::abs(glm::dot(pose[i].rotation,
                                                                 rig.bind[i].rotation)));
        }
        return largest;
    };
    CHECK(moved(0.05f) > 1e-4f);
    CHECK(moved(0.4f) == doctest::Approx(0.0f));
    CHECK(moved(-1.0f) == doctest::Approx(0.0f));
}

TEST_CASE("DrillSession interpolates sub-tick alpha between 0 and 1")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const aimval::Drill arena{"aimval-arena", "Arena", "", "arena", "vandal", "arena.json"};
    aimval::DrillSession session(source, arena, 0);

    session.advance(0.01, nullptr);
    const double first_alpha = session.alpha();
    CHECK(first_alpha > 0.0);
    CHECK(first_alpha < 1.0);

    const auto v0 = session.weapon_view(0.0);
    const auto v_mid = session.weapon_view(0.5);
    const auto v1 = session.weapon_view(1.0);
    CHECK(v1.seconds > v0.seconds);
    CHECK(v_mid.seconds == doctest::Approx(0.5f * (v0.seconds + v1.seconds)));
}

TEST_CASE("Queued map frame retains the door pose and sight line from submission")
{
    av::sim::MapDoor door;
    door.id = "test-door";
    const av::sim::Triangle barrier{glm::vec3{-1, 0, 0}, glm::vec3{1, 0, 0}, glm::vec3{0, 2, 0}};
    av::sim::DoorPart part;
    part.closed.push_back(barrier);
    part.translation = {3, 0, 0};
    door.parts.push_back(std::move(part));
    av::sim::MapDoors doors;
    doors.add(std::move(door));
    av::sim::CollisionWorld collision;
    av::sim::ProjectileWorld solid;
    doors.write_collision(collision, &solid);
    const std::array<av::sim::Triangle, 1> cover{barrier};
    solid = solid.with_blocks(cover);
    const auto queued = aimval::MapDrawGeometry(doors, &solid);

    REQUIRE(doors.set_open("test-door", true, true));
    doors.write_collision(collision, &solid);
    solid = solid.with_blocks({});
    const auto next = aimval::MapDrawGeometry(doors, &solid);

    REQUIRE(queued.doors.size() == 1);
    REQUIRE(next.doors.size() == 1);
    REQUIRE(queued.solid);
    REQUIRE(next.solid);
    CHECK(queued.doors.front().progress == 0.f);
    CHECK(next.doors.front().progress == 1.f);
    CHECK_FALSE(queued.solid->sight_clear({0, 0.5, 2}, {0, 0.5, -2}));
    CHECK(next.solid->sight_clear({0, 0.5, 2}, {0, 0.5, -2}));
}

TEST_CASE("Melee skin receives the inspect and alternate inputs from a drill")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    aimval::DrillSession session(source, {"aimval-arena", "Arena", "", "arena", "vandal", "arena.json"}, 0);
    aimval::PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    aimval::Settings settings{};
    const auto press = [&](const char* action) {
        av::InputSample sample;
        const auto key = player.binds.at(action).at(0).get<unsigned>();
        sample.edges.push_back({key, true, 0});
        sample.edges.push_back({key, false, 0});
        session.apply_input(sample, player, settings);
    };
    press("equipMelee");
    for (int i = 0; i < 20; ++i) session.advance(0.1, nullptr);
    REQUIRE(session.weapon_view().is_melee);
    press("inspect");
    session.advance(0.1, nullptr);
    CHECK(session.weapon_view(1).inspect_seconds > 0);
    press("ads");
    session.advance(0.1, nullptr);
    CHECK(session.weapon_view(1).fire_seconds >= 0);
    CHECK(session.weapon_view(1).fire_heavy);
    press("equipPrimary");
    session.advance(0.1, nullptr);
    press("equipMelee");
    session.advance(0.1, nullptr);
    REQUIRE(session.weapon_view(1).is_melee);
    CHECK(session.weapon_view(1).fire_tick == -1);
}

TEST_CASE("Gun inspect obeys equip and action cancellation in a drill")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    aimval::DrillSession session(source, {"aimval-arena", "Arena", "", "arena", "vandal", "arena.json"}, 0);
    session.set_inspect_clips({true, false, false});
    aimval::PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    aimval::Settings settings{};
    const auto press = [&](const char* action) {
        av::InputSample sample;
        const auto key = player.binds.at(action).at(0).get<unsigned>();
        sample.edges.push_back({key, true, 0});
        sample.edges.push_back({key, false, 0});
        session.apply_input(sample, player, settings);
    };
    press("equipMelee");
    session.advance(.1, nullptr);
    press("equipPrimary");
    session.advance(.1, nullptr);
    press("inspect");
    CHECK(session.weapon_view(1).inspect_seconds < 0);
    for (int i = 0; i < 20; ++i) session.advance(.1, nullptr);
    press("inspect");
    session.advance(.1, nullptr);
    CHECK(session.weapon_view(1).inspect_seconds >= 0);
    press("fire");
    CHECK(session.weapon_view(1).inspect_seconds < 0);
    session.advance(.1, nullptr);
    press("inspect");
    CHECK(session.weapon_view(1).inspect_seconds >= 0);
    // The Esc menu pauses the drill and resumes it; the inspect keeps its clock.
    const auto before_menu = session.weapon_view(1).inspect_seconds;
    session.resume();
    CHECK(session.weapon_view(1).inspect_seconds == doctest::Approx(before_menu));
    press("ads");
    CHECK(session.weapon_view(1).inspect_seconds < 0);
    press("equipMelee");
    session.advance(.1, nullptr);
    CHECK(session.weapon_view(1).is_melee);
    CHECK(session.weapon_view(1).inspect_seconds < 0);
}

TEST_CASE("Prelude pack contains both inspect clips")
{
    for (const auto* variant : {"standard", "green", "white", "blue"}) {
        const auto id = std::string("prelude-chaos-vandal-") + variant;
        std::filesystem::path path;
        try {
            path = aimval::viewmodel_pack(AV_TEST_SOURCE_ROOT, std::filesystem::path(id).wstring());
        } catch (const std::runtime_error&) {
            continue;
        }
        const auto pack = av::assets::read_pack(path);
        const auto manifest = std::ranges::find(pack.blobs,
            "aim-viewmodel/" + id + ".json", &av::assets::PackedBlob::name);
        REQUIRE(manifest != pack.blobs.end());
        const auto json = nlohmann::json::parse(manifest->bytes.begin(), manifest->bytes.end());
        CHECK(json.at("anims").contains("armsInspect"));
        CHECK(json.at("anims").contains("gunInspect"));

        // The sessions gate inspect on this flag, so the loaded model must report the clip.
        Microsoft::WRL::ComPtr<ID3D11Device> gpu;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &gpu, nullptr, &context)));
        const av::Viewmodel model(gpu.Get(), path, AV_TEST_SOURCE_ROOT, id);
        CHECK(model.has_inspect());
    }
}


TEST_CASE("Viewmodel tolerates absent optional material and skin effects")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));

    // 3 verts * (12 + 12 + 8 + 4 + 4) + 3 indices * 2 = 126 bytes per mesh.
    constexpr std::size_t mesh_bytes = 3 * (12 + 12 + 8 + 4 + 4) + 6;
    std::vector<std::byte> bin(mesh_bytes * 2);
    const auto write_indices = [&](std::size_t offset) {
        const std::array<std::uint16_t, 3> idx{0, 1, 2};
        std::memcpy(bin.data() + offset + mesh_bytes - 6, idx.data(), sizeof(idx));
    };
    write_indices(0);
    write_indices(mesh_bytes);

    const nlohmann::json manifest = {
        {"toViewQuat", {0.0, 0.0, 0.0, 1.0}},
        {"camera", {0.0, 0.0, 0.0}},
        {"attach", {{"bone", "R_WeaponPoint"}, {"q", {0.0, 0.0, 0.0, 1.0}}}},
        {"gun", {
            {"verts", 3}, {"tris", 1},
            {"skeleton", {{"names", {"Root"}}, {"parents", {-1}}, {"t", {0, 0, 0}}, {"q", {0, 0, 0, 1}}}},
            {"groups", {{{"start", 0}, {"count", 3}, {"materialIndex", 0}},
                        {{"start", 0}, {"count", 3}, {"materialIndex", 1}}}}
        }},
        {"arms", {
            {"verts", 3}, {"tris", 1},
            {"skeleton", {{"names", {"R_WeaponPoint"}}, {"parents", {-1}}, {"t", {0, 0, 0}}, {"q", {0, 0, 0, 1}}}}
        }},
        {"anims", nlohmann::json::object()},
        {"offsets", {{"gun.mesh", {0, mesh_bytes}}, {"arms.mesh", {mesh_bytes, mesh_bytes}}}},
        {"skinMaterials", {
            {{"alphaMode", "OPAQUE"}, {"materialMaps", {
                {"map", nullptr}, {"normalMap", nullptr}, {"roughnessMap", nullptr},
                {"metalnessMap", nullptr}, {"aoMap", nullptr}
            }}},
            {{"alphaMode", "BLEND"},
             {"iridescence", {{"mode", nullptr}, {"intensity", nullptr}}},
             {"materialMaps", {
                {"roughnessMap", nullptr}, {"metalnessMap", nullptr}, {"aoMap", nullptr},
                {"emissiveMap", nullptr}, {"iridescenceMask", nullptr}, {"iridescenceGradient", nullptr}
            }}}
        }}
    };
    const auto text = manifest.dump();
    std::vector<std::byte> json_bytes(text.size());
    std::memcpy(json_bytes.data(), text.data(), text.size());

    av::assets::Pack pack;
    pack.blobs.push_back({"aim-viewmodel/null-maps-test.json", std::move(json_bytes)});
    pack.blobs.push_back({"aim-viewmodel/null-maps-test.bin", std::move(bin)});

    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto pack_path = std::filesystem::path(AV_TEST_SCRATCH) /
        ("null-maps-viewmodel-" + std::to_string(suffix) + ".pack");
    std::filesystem::create_directories(pack_path.parent_path());
    av::assets::write_pack(pack_path, pack);

    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    CHECK_NOTHROW(av::Viewmodel(gpu.Get(), pack_path, source, "null-maps-test"));


    std::error_code ignored;
    std::filesystem::remove(pack_path, ignored);
}

TEST_CASE("Agent accessories loop on their own bones and leave the hands alone")
{
    using namespace av::vm;
    const auto rig = read_rig({{"names", {"Root", "Hand", "Charm"}}, {"parents", {-1, 0, 1}},
        {"t", {0, 0, 0, 0, 1, 0, 0, 1, 0}}, {"q", {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1}}});
    const std::array<float, 20> keys{0, 1, 0, 0, 0, 0, 1, 1, 1, 1, 2, 1, 0, 0, 0, 0, 1, .1f, .1f, .1f};
    const auto bytes = std::as_bytes(std::span(keys));
    nlohmann::json manifest = {{"anims", {{"accessoryIdle", {{"bones", {"Charm"}}, {"frames", 2},
        {"duration", 10}, {"format", "trs32"}}}}}, {"offsets", {{"accessoryIdle.anim", {0, 80}}}}};
    const auto clip = read_accessory_idle(manifest, bytes, rig);
    REQUIRE(clip);
    // Half way through the first loop and the second.
    for (const float seconds : {5.f, 15.f}) {
        auto pose = rig.bind;
        pose[1].position.x = 3;
        clip->sample(seconds, true, pose);
        CHECK(pose[1].position.x == 3);
        CHECK(pose[2].position.x == doctest::Approx(1));
        CHECK(pose[2].scale.x == doctest::Approx(.55));
    }
    // Most arm packs have none.
    CHECK_FALSE(read_accessory_idle({{"offsets", nlohmann::json::object()}}, {}, rig));
    manifest["anims"]["accessoryIdle"]["bones"] = {7};
    CHECK_THROWS((void)read_accessory_idle(manifest, bytes, rig));
}

TEST_CASE("viewmodel accessory body settles inside authored limits at 60 and 240 fps")
{
    av::vm::AccessoryBody spec;
    spec.center = {0, 3, 0};
    spec.inverse_inertia = glm::mat3{.01f};
    spec.linear_min = {0, -1.5f, 0};
    spec.linear_max = {0, 1.f, 0};
    spec.angular_min = glm::radians(glm::vec3{0, -10, 0});
    spec.angular_max = glm::radians(glm::vec3{20, 20, 15});
    spec.gravity_scale = 2;
    const glm::quat identity{1, 0, 0, 0};
    const auto run = [&](int fps) {
        av::vm::AccessoryBodyState state;
        std::vector<av::vm::AccessoryBodyPose> frames;
        for (int i = 0; i <= fps * 3; ++i) {
            const double t = static_cast<double>(i) / fps;
            const float step = static_cast<float>(std::max(0., std::min(.5, t - .25)));
            const auto pose = av::vm::step_accessory_body(state, spec, {step * 120, step * 10, 0},
                                                          identity, t, false);
            CHECK(glm::all(glm::greaterThanEqual(pose.translation, spec.linear_min)));
            CHECK(glm::all(glm::lessThanEqual(pose.translation, spec.linear_max)));
            CHECK(glm::all(glm::greaterThanEqual(pose.angles, spec.angular_min)));
            CHECK(glm::all(glm::lessThanEqual(pose.angles, spec.angular_max)));
            if (i % (fps / 60) == 0) frames.push_back(pose);
        }
        CHECK(glm::length(state.velocity.angles) < 1e-3f);
        CHECK(glm::length(state.velocity.translation) < 1e-3f);
        CHECK(state.pose.translation.y < 0);
        // The runtime routes equips, respawns, camera cuts and agent switches to this reset.
        const auto reset = av::vm::step_accessory_body(state, spec, {200, 200, 100}, identity, 3.01, true);
        CHECK(reset.angles == glm::vec3{0});
        CHECK(reset.translation == glm::vec3{0});
        CHECK(state.velocity.angles == glm::vec3{0});
        CHECK(state.velocity.translation == glm::vec3{0});
        return frames;
    };
    av::vm::AccessoryLifecycle lifecycle;
    CHECK(lifecycle.begin({0, 0, 0}, 1, 1, false, false));
    CHECK_FALSE(lifecycle.begin({.1f, 0, 0}, 2, 2, false, false));
    CHECK(lifecycle.begin({.1f, 0, 0}, 0, 2, false, false)); // Equip
    CHECK(lifecycle.begin({2, 0, 0}, 1, 3, false, false)); // Teleport
    CHECK(lifecycle.begin({2, 0, 0}, 2, 4, true, false)); // Respawn
    CHECK_FALSE(lifecycle.begin({2, 0, 0}, 3, 5, true, false));
    lifecycle.active = false;
    CHECK(lifecycle.begin({2, 0, 0}, 4, 6, true, false)); // Agent or fallback switch
    const auto slow = run(60);
    const auto fast = run(240);
    REQUIRE(slow.size() == fast.size());
    for (std::size_t i = 0; i < slow.size(); ++i) {
        CHECK(glm::length(slow[i].angles - fast[i].angles) < 1e-3f);
        CHECK(glm::length(slow[i].translation - fast[i].translation) < 1e-3f);
    }
}

TEST_CASE("viewmodel accessory tail settles and respects the same limits at 60 and 240 fps")
{
    const av::vm::AccessoryTailSpec spec{2.f, .25f, .2f, glm::radians(10.f), 0.f, 1. / 60, {0, 0, 0}};
    const glm::vec3 forward{1, 0, 0};
    const glm::vec3 plane{0, 0, 1};
    const auto run = [&](int fps) {
        av::vm::AccessoryTailState state;
        std::vector<glm::vec3> samples;
        bool moved = false;
        for (int frame = 0; frame <= fps * 3; ++frame) {
            const auto t = double(frame) / fps;
            const auto slide = 3.f * static_cast<float>(std::min({t, 1. - t, .25}));
            const auto direction = av::vm::step_accessory_tail(state, spec,
                {0, t > 1. ? 0.f : slide, 0}, forward, t, {0, 0, 0}, {1, 0, 0, 0}, plane, {});
            CHECK(glm::dot(direction, forward) >= std::cos(spec.angle) - 1e-5f);
            CHECK(std::abs(direction.z) < 1e-5f);
            moved |= std::abs(direction.y) > .01f;
            if (frame % (fps / 60) == 0) samples.push_back(direction);
        }
        CHECK(moved);
        CHECK(glm::length(samples.back() - forward) < 1e-4f);
        return samples;
    };
    const av::vm::AccessoryPlane contact{{0, -.1f, 0}, {0, 1, 0}};
    const auto constrained = av::vm::constrain_accessory_tail(spec, {2, -1, 0}, {0, 0, 0},
        forward, plane, std::span(&contact, 1));
    CHECK(glm::length(constrained) == doctest::Approx(1.f));
    CHECK(constrained.y * spec.length == doctest::Approx(-.1f));
    const auto slow = run(60);
    const auto fast = run(240);
    REQUIRE(slow.size() == fast.size());
    for (std::size_t i = 0; i < slow.size(); ++i)
        CHECK(glm::length(slow[i] - fast[i]) < 1e-4f);
}

TEST_CASE("kayo 1p arm bone map preserves hardware bones at bind pose")
{
    const nlohmann::json source_spec = {
        {"names", {"Root", "L_Elbow", "R_Elbow"}},
        {"parents", {-1, 0, 0}},
        {"t", {0, 0, 0,  10, 0, 0,  -10, 0, 0}},
        {"q", {0, 0, 0, 1,  0, 0, 0, 1,  0, 0, 0, 1}}
    };
    const nlohmann::json target_spec = {
        {"names", {"Root", "L_Elbow", "L_ElbowPlate", "R_Elbow", "R_KnifeCartridge"}},
        {"parents", {-1, 0, 1, 0, 3}},
        {"t", {0, 0, 0,  8, 0, 0,  0, 2, 0,  -10, 0, 0,  0, -3, 0}},
        {"q", {0, 0, 0, 1,  0, 0, 0, 1,  0, 0, 0, 1,  0, 0, 0, 1,  0, 0, 0, 1}}
    };
    const auto source_rig = av::vm::read_rig(source_spec);
    const auto target_rig = av::vm::read_rig(target_spec);
    const auto bone_map = av::vm::map_arm_bones(target_rig, source_rig);
    REQUIRE(bone_map.size() == 5);
    CHECK(bone_map[0] == 0);
    CHECK(bone_map[1] == 1);
    CHECK(bone_map[2] == -1);
    CHECK(bone_map[3] == 2);
    CHECK(bone_map[4] == -1);

    auto animated = source_rig.bind;
    animated[1].position = {15.f, 5.f, 0.f};
    animated[1].rotation = {0.f, 0.f, 0.f, 1.f};
    animated[1].scale = {2.f, 2.f, 2.f};
    animated[2].position.y = 1.f;
    const auto remapped = av::vm::remap_arm_pose(target_rig, source_rig, animated, bone_map);
    CHECK(remapped[1].position == target_rig.bind[1].position);
    CHECK(remapped[1].rotation == animated[1].rotation);
    CHECK(remapped[1].scale == target_rig.bind[1].scale);
    CHECK(remapped[2].position == glm::vec3{0.f, 2.f, 0.f});
    const auto world = target_rig.world(remapped);
    CHECK(glm::vec3(world[2][3]) == glm::vec3{8.f, -2.f, 0.f});
    CHECK(glm::vec3(world[4][3]) == glm::vec3{-10.f, -2.f, 0.f});

    const auto kayo_pack_path = std::filesystem::path(AV_TEST_SOURCE_ROOT) /
        "content-src/packs/viewmodels/kayo-player-arms.pack";
    if (std::filesystem::is_regular_file(kayo_pack_path)) {
        const auto pack = av::assets::read_pack(kayo_pack_path);
        const auto json_it = std::ranges::find(
            pack.blobs, "aim-viewmodel/kayo-player-arms.json", &av::assets::PackedBlob::name);
        REQUIRE(json_it != pack.blobs.end());
        const auto manifest = nlohmann::json::parse(
            reinterpret_cast<const char*>(json_it->bytes.data()),
            reinterpret_cast<const char*>(json_it->bytes.data() + json_it->bytes.size()));
        const auto rig = av::vm::read_rig(manifest.at("arms").at("skeleton"));
        CHECK(rig.names.size() == 128);
        CHECK(manifest.at("arms").at("verts").get<int>() == 12522);
        CHECK(manifest.at("arms").at("tris").get<int>() == 18458);
        const auto mask_it = std::ranges::find(
            pack.images, "aim-viewmodel/kayo-player-arms-mask.png", &av::assets::PackedImage::name);
        CHECK(mask_it != pack.images.end());
    }
}


TEST_CASE("melee motion manifest follows upstream skin mapping")
{
    using av::melee::motion_stem;
    CHECK(motion_stem("knife") == "melee.knife.b996f03cc9");
    CHECK(motion_stem("xenohunter-knife") == "xenohunter-knife.motions");
    CHECK(motion_stem("kuronami") == "kuronami.motions");
    CHECK(motion_stem("kuronami-jettview") == "kuronami.motions");
    CHECK(motion_stem("kuronami-vandal-standard").empty());
    CHECK(motion_stem("kuronami-vandal-white").empty());
    CHECK(motion_stem("kuronami-sheriff-white").empty());
    CHECK(motion_stem("vct-2026-sigil-green") == "vct-2026-sigil.motions");
    CHECK(motion_stem("champions-2021-karambit") == "champions-2021-karambit.motions");
    CHECK(motion_stem("champions-2024-blade") == "champions-2024-blade.motions");
    CHECK(motion_stem("blackmarket-butterfly") == "blackmarket-butterfly.motions");
    CHECK(motion_stem("prime-axe-crowbar") == "prime-axe.motions");
    CHECK(motion_stem("silkleaf-fan") == "silkleaf-fan.motions");
    CHECK(motion_stem("damascus-karambit").empty());
    CHECK(motion_stem("vandal").empty());
}

TEST_CASE("melee inspect weights follow the base knife blend seconds")
{
    using av::melee::montage_time;
    using av::melee::montage_weight;
    constexpr float duration = 3.21667f;
    constexpr float blend_in = .2f;
    constexpr float blend_out = .2f;
    CHECK(montage_weight(-.01f, duration, blend_in, blend_out, false) == 0.f);
    CHECK(montage_weight(.1f, duration, blend_in, blend_out, false) == doctest::Approx(.5f));
    CHECK(montage_weight(1.5f, duration, blend_in, blend_out, false) == doctest::Approx(1.f));
    CHECK(montage_weight(duration - .1f, duration, blend_in, blend_out, false) ==
          doctest::Approx(.5f));
    CHECK(montage_weight(duration, duration, blend_in, blend_out, false) == 0.f);
    // Kuronami loops after its loop start and keeps full weight.
    CHECK(montage_weight(2.f, 1.23f, .08f, .12f, true) == doctest::Approx(1.f));
    CHECK(montage_time(1.5f, 1.23f, .28f, true) == doctest::Approx(.55f));
    CHECK(montage_time(1.f, 1.23f, .28f, true) == doctest::Approx(1.f));
}

TEST_CASE("melee inspect stays live until a later shot, reload, equip or ADS")
{
    using av::melee::inspect_running;
    constexpr float duration = 3.21667f;
    CHECK(inspect_running(1.f, duration, -1.f, -1.f, -1.f, 0.f));
    CHECK_FALSE(inspect_running(-1.f, duration, -1.f, -1.f, -1.f, 0.f));
    CHECK_FALSE(inspect_running(duration, duration, -1.f, -1.f, -1.f, 0.f));
    // A shot at inspect start or later cancels; an older shot does not.
    CHECK_FALSE(inspect_running(1.f, duration, .5f, -1.f, -1.f, 0.f));
    CHECK(inspect_running(1.f, duration, 1.5f, -1.f, -1.f, 0.f));
    CHECK_FALSE(inspect_running(1.f, duration, -1.f, .5f, -1.f, 0.f));
    CHECK_FALSE(inspect_running(1.f, duration, -1.f, -1.f, .5f, 0.f));
    CHECK_FALSE(inspect_running(1.f, duration, -1.f, -1.f, -1.f, .1f));
    // The looping skin has no end time until another input cancels it.
    CHECK(inspect_running(4.f, 1.23f, -1.f, -1.f, -1.f, 0.f, true));
}

TEST_CASE("viewmodel animation rejects non-finite transforms before pose sampling")
{
    using nlohmann::json;
    av::vm::Rig rig;
    rig.names = {"A"};
    rig.parents = {-1};
    rig.bind.resize(1);
    const auto spec = json::parse(R"({"frames":1,"duration":1,"bones":["A"]})");
    std::array<float, 7> frame{0, 0, 0, 0, 0, 0, 1};
    const auto bytes = std::as_bytes(std::span(frame));
    CHECK(av::vm::read_clip(spec, bytes, rig).count == 1);
    frame[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK_THROWS_AS((void)av::vm::read_clip(spec, bytes, rig), std::runtime_error);
    frame[0] = 0;
    frame[6] = std::numeric_limits<float>::infinity();
    CHECK_THROWS_AS((void)av::vm::read_clip(spec, bytes, rig), std::runtime_error);

    const auto manifest = json::parse(R"({"tScale":1,"qScale":1,
        "offsets":{"x.anim":[0,0],"x.hold":[0,0],"x.scale":[0,12]}})");
    const auto scaled = json::parse(R"({"frames":1,"duration":1,"bones":[],"hold":[],"scaleBones":["A"]})");
    frame[2] = std::numeric_limits<float>::infinity();
    CHECK_THROWS_AS((void)av::vm::read_packed_clip(manifest, bytes, "x", scaled, rig, false),
                    std::runtime_error);
}

TEST_CASE("melee montage decode applies 16 bit scales and hold bones")
{
    using nlohmann::json;
    av::vm::Rig rig;
    rig.names = {"A", "B"};
    rig.parents = {-1, -1};
    rig.bind = {av::vm::Bone{}, av::vm::Bone{}};
    const std::vector<std::int16_t> anim{
        100, 0, 0, 0, 0, 0, 32767,
        300, 0, 0, 0, 0, 0, 32767,
    };
    const std::vector<float> hold{1, 2, 3, 0, 0, 0, 1};
    std::vector<std::byte> bytes((anim.size() + hold.size()) * sizeof(float));
    std::memcpy(bytes.data(), anim.data(), anim.size() * sizeof(std::int16_t));
    std::memcpy(bytes.data() + anim.size() * sizeof(std::int16_t), hold.data(),
                hold.size() * sizeof(float));
    const json manifest{
        {"tScale", 100}, {"qScale", 32767},
        {"offsets", {{"inspect.anim", {0, anim.size() * sizeof(std::int16_t)}},
                     {"inspect.hold", {anim.size() * sizeof(std::int16_t),
                                       hold.size() * sizeof(float)}}}},
    };
    const json spec{
        {"frames", 2}, {"duration", 1.0}, {"bones", json::array({"A"})},
        {"hold", json::array({"B"})},
    };
    const auto clip = av::vm::read_montage_clip(manifest, bytes, "inspect", spec, rig);
    av::vm::Pose pose = rig.bind;
    clip.sample(.5f, false, pose);
    CHECK(pose[0].position.x == doctest::Approx(2.f));
    CHECK(pose[1].position == glm::vec3{1, 2, 3});
    CHECK(pose[1].rotation.w == doctest::Approx(1.f));
    CHECK(pose[0].rotation.w == doctest::Approx(1.f));
}


TEST_CASE("compressed melee montage samples the authored loop and remapped timeline")
{
    using nlohmann::json;
    av::vm::Rig rig;
    rig.names = {"A"};
    rig.parents = {-1};
    rig.bind.resize(1);
    const std::array<std::int16_t, 21> anim{
        0, 0, 0, 0, 0, 0, 32767,
        100, 0, 0, 0, 0, 0, 32767,
        200, 0, 0, 0, 0, 0, 32767,
    };
    const auto bytes = std::as_bytes(std::span(anim));
    const json manifest{{"tScale", 100}, {"qScale", 32767},
        {"offsets", {{"inspect.anim", {0, bytes.size()}}}}};
    json spec{{"frames", 3}, {"duration", 2.f}, {"loopStart", 1.f},
        {"bones", json::array({"A"})}};
    const auto clip = av::vm::read_montage_clip(manifest, bytes, "inspect", spec, rig);
    auto pose = rig.bind;
    clip.sample(.5f, false, pose);
    CHECK(pose[0].position.x == doctest::Approx(.5f));
    clip.sample(2.25f, false, pose);
    CHECK(pose[0].position.x == doctest::Approx(1.25f));
    clip.sample(4.25f, false, pose);
    CHECK(pose[0].position.x == doctest::Approx(1.25f));

    spec.erase("loopStart");
    spec["timeMap"] = json::array({json::array({0.f, 0.f}),
                                   json::array({1.f, .5f}),
                                   json::array({2.f, 1.f})});
    const auto mapped = av::vm::read_montage_clip(manifest, bytes, "inspect", spec, rig);
    mapped.sample(1.f, false, pose);
    CHECK(pose[0].position.x == doctest::Approx(.5f));
}


TEST_CASE("collection sights route by skin and gun")
{
    using av::sight::Device;
    using av::sight::route;
    // port: app/site/aim-ads/reflex/device-runtime.mjs:7 and DXHU7cEs.js:182 @91eb5be
    const auto reddot = route("ares", "", "ares.gun.png", true);
    CHECK(reddot.device == Device::red_dot);
    CHECK(reddot.manifest == "aim-ads/reflex/reddot");
    CHECK(reddot.binary == "aim-ads/reflex/reddot.bin");
    CHECK(reddot.body_texture.empty()); // the shared device embeds its map
    CHECK(reddot.mesh_visible);
    // RGX Yellow has a sight body in its gun mesh and uses the shared projector.
    const auto skin = route("viewmodel", "rgx-vandal-yellow", "rgx-vandal-yellow-fmodel-color.png",
                            true);
    CHECK(skin.device == Device::red_dot);
    CHECK_FALSE(skin.mesh_visible);
    CHECK(skin.reticle);
    CHECK(route("phantom", "", "phantom.gun.png", false).mesh_visible);

    // port: app/site/aim-ads/reflex/gaia-runtime.mjs:13-22 @91eb5be
    const auto gaia = route("viewmodel", "gaia-vandal-white", "gaia-vandal-white-color.png", true);
    CHECK(gaia.device == Device::gaia);
    CHECK(gaia.variant == "white");
    CHECK(gaia.manifest == "aim-viewmodel/gaia-reflex");
    CHECK(gaia.binary == "aim-viewmodel/gaia-reflex.mesh.bin");
    CHECK(gaia.body_texture == "aim-viewmodel/gaia-reflex-white-color.png");
    CHECK(gaia.normal_texture == "aim-viewmodel/gaia-reflex-white-normal.png");
    CHECK(gaia.orm_texture == "aim-viewmodel/gaia-reflex-white-orm.png");
    CHECK(gaia.mesh_visible);
    // The crystal reticle and wing projectors share one mask in every variant and ship in the pack.
    CHECK(gaia.projector_texture == "aim-viewmodel/gaia-reflex-projector.png");
    const auto gaia_packs = av::sight::device_packs();
    const auto gaia_pack = std::ranges::find(gaia_packs, "gaia-reflex-white",
                                             &av::sight::DevicePack::id);
    REQUIRE(gaia_pack != gaia_packs.end());
    CHECK(std::ranges::find(gaia_pack->files, gaia.projector_texture) != gaia_pack->files.end());
    CHECK(route("viewmodel", "gaia-vandal-orange", "", true).variant == "orange");
    CHECK(route("viewmodel", "gaia-vandal-blue", "", true).variant == "blue");

    const auto prime = route("viewmodel", "prime-vandal-yellow", "", true);
    CHECK(prime.device == Device::prime);
    CHECK(prime.variant == "yellow");
    CHECK(prime.emissive_texture == "aim-viewmodel/prime-reflex-yellow-emissive.png");
    CHECK(route("viewmodel", "prime-vandal", "", true).variant == "standard");

    CHECK(route("viewmodel", "rogue-vandal", "", true).device == Device::rogue);
    CHECK(route("viewmodel", "rogue-vandal-white", "", true).variant == "white");
    CHECK(route("viewmodel", "evori-vandal-pink", "", true).device == Device::evori);
    CHECK(route("viewmodel", "evori-vandal-pink", "", true).variant == "pink");
    CHECK(route("phantom", "oni-phantom", "", true).device == Device::oni);
    CHECK(route("viewmodel", "champions-vandal-mvp", "", true).device == Device::champions);
    CHECK(route("viewmodel", "champions-vandal-mvp", "", true).manifest ==
          "aim-viewmodel/champions-2021-reflex");
    CHECK(route("viewmodel", "champions-vandal-mvp", "", true).binary == "aim-ads/reflex/reddot.bin");

    CHECK(route("phantom", "mystbloom-phantom-blue", "", true).device == Device::mystbloom);
    CHECK(route("phantom", "mystbloom-phantom", "", true).ring_texture ==
          "aim-viewmodel/mystbloom-ads-ring.png");

    // Chromas that ship only a manifest borrow their family mesh.
    CHECK(av::skin::shared_stem("mystbloom-phantom-purple") == "mystbloom-phantom");
    CHECK(av::skin::shared_stem("phaseguard-splitter-blue") == "phaseguard-splitter");
    CHECK(av::skin::shared_stem("prime-vandal") == "prime-vandal");
    CHECK(av::skin::pack_alias("half-life-crowbar") == "prime-axe-crowbar");

    // Every device has its own pack beside the viewmodels, named from its manifest and variant.
    // port: app/site/aim-ads/reflex/gaia-runtime.mjs:13 (packed device files) @91eb5be
    const auto packs = av::sight::device_packs();
    const auto pack_id = [&](std::string_view id) {
        return std::ranges::find(packs, id, &av::sight::DevicePack::id) != packs.end();
    };
    CHECK(pack_id("reddot"));
    CHECK(pack_id("gaia-reflex-white"));
    CHECK(pack_id("gaia-reflex-orange"));
    CHECK(pack_id("gaia-reflex-blue"));
    CHECK(pack_id("prime-reflex-standard"));
    CHECK(pack_id("prime-reflex-yellow"));
    CHECK(pack_id("kuronami-reflex-black-red"));
    CHECK(pack_id("primordium-reflex-cobalt"));
    CHECK(pack_id("rogue-reflex-white"));
    CHECK(pack_id("evori-reflex-pink"));
    CHECK(pack_id("oni-reflex"));
    CHECK(pack_id("champions-2021-reflex"));
    for (const auto& pack : packs) {
        CHECK(!pack.id.empty());
        CHECK(!pack.files.empty());
        for (const auto& file : pack.files) {
            CHECK(!file.empty());
        }
    }

    const auto kuronami = route("viewmodel", "kuronami-vandal-black-red", "", true);
    CHECK(kuronami.device == Device::kuronami);
    CHECK(kuronami.variant == "black-red");
    CHECK(kuronami.reticle_texture == "aim-viewmodel/kuronami-reflex-reticle.png");
    // No standalone Kuronami White or Purple sight pack ships.
    CHECK(route("viewmodel", "kuronami-vandal-unshipped", "", true).device == Device::red_dot);
    CHECK(route("viewmodel", "kuronami-vandal-white", "", true).reticle);

    const auto primordium = route("viewmodel", "primordium-vandal-cobalt", "", true);
    CHECK(primordium.device == Device::primordium);
    CHECK(primordium.variant == "cobalt");
    CHECK(primordium.reticle_texture == "aim-viewmodel/primordium-reflex-reticle.png");
    CHECK(primordium.fire_texture == "aim-viewmodel/primordium-reflex-fire.png");
    CHECK(primordium.smoke_texture == "aim-viewmodel/primordium-reflex-smoke.png");
    CHECK(primordium.flow_texture == "aim-viewmodel/primordium-reflex-flow.png");
    CHECK(route("viewmodel", "primordium-vandal", "", true).variant == "base");

    // Unsighted guns and melee carry no device.
    CHECK(route("headhunter", "headhunter", "headhunter-color.png", true).device == Device::none);
    CHECK(route("ghost", "smite-ghost", "", true).device == Device::none);
    CHECK(route("knife", "", "knife.png", false).device == Device::none);

    // port: DXHU7cEs.js:35 (reflexMount.position.z) @91eb5be. The rail table only applies to a
    // gun without a first person graph.
    CHECK(route("ares", "", "ares.gun.png", false).mount_z == doctest::Approx(-2.574f));
    CHECK(route("spectre", "", "spectre.gun.png", false).mount_z == doctest::Approx(-3.004f));
    CHECK(route("odin", "", "odin.gun.png", false).mount_z == doctest::Approx(-3.976f));
    CHECK(route("ares", "", "ares.gun.png", true).mount_z == doctest::Approx(0.f));
    CHECK(route("phantom", "blastx-phantom", "", true).mount_z == doctest::Approx(3.f));

    CHECK(route("ares", "", "ares.gun.png", false).reticle);
    CHECK(route("ares", "", "ares.gun.png", true).reticle);
    CHECK(route("viewmodel", "rgx-vandal-yellow", "rgx-vandal-yellow-fmodel-color.png", false)
              .reticle);
}

TEST_CASE("Collection and registry ADS skins resolve to shipped sight variants")
{
    using av::sight::pack_id;
    using av::sight::route;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    struct Expected {
        std::string_view skin;
        std::string_view pack;
    };
    constexpr Expected custom[] = {
        {"gaia-vandal-white", "gaia-reflex-white"},
        {"gaia-vandal-orange", "gaia-reflex-orange"},
        {"gaia-vandal-blue", "gaia-reflex-blue"},
        {"gaia-s-vengeance-vandal-standard", "gaia-reflex-white"},
        {"gaia-s-vengeance-vandal-v1", "gaia-reflex-blue"},
        {"gaia-s-vengeance-vandal-v2", "gaia-reflex-green"},
        {"gaia-s-vengeance-vandal-v3", "gaia-reflex-orange"},
        {"prime-vandal", "prime-reflex-standard"},
        {"prime-vandal-standard", "prime-reflex-standard"},
        {"prime-vandal-blue", "prime-reflex-blue"},
        {"prime-vandal-orange", "prime-reflex-orange"},
        {"prime-vandal-yellow", "prime-reflex-yellow"},
        {"prime-guardian", "prime-reflex-standard"},
        {"prime-guardian-standard", "prime-reflex-standard"},
        {"prime-guardian-orange", "prime-reflex-orange"},
        {"prime-guardian-blue", "prime-reflex-blue"},
        {"prime-guardian-yellow", "prime-reflex-yellow"},
        {"rogue-vandal", "rogue-reflex-standard"},
        {"rogue-vandal-standard", "rogue-reflex-standard"},
        {"rogue-vandal-v1", "rogue-reflex-v1"},
        {"rogue-vandal-v2", "rogue-reflex-v2"},
        {"rogue-vandal-v3", "rogue-reflex-v3"},
        {"rogue-vandal-white", "rogue-reflex-white"},
        {"evori-vandal-pink", "evori-reflex-pink"},
        {"primordium-vandal", "primordium-reflex-base"},
        {"primordium-vandal-standard", "primordium-reflex-base"},
        {"primordium-vandal-cobalt", "primordium-reflex-cobalt"},
        {"primordium-vandal-v1", "primordium-reflex-venom"},
        {"primordium-vandal-v2", "primordium-reflex-cobalt"},
        {"primordium-vandal-v3", "primordium-reflex-gold"},
        {"kuronami-vandal-standard", "kuronami-reflex-standard"},
        {"kuronami-vandal-black-red", "kuronami-reflex-black-red"},
        {"kuronami-vandal-purple", "kuronami-reflex-purple"},
        {"kuronami-vandal-white", "kuronami-reflex-white"},
        {"blackthorn-vandal-standard", "blackthorn-reflex-standard"},
        {"blackthorn-vandal-gold", "blackthorn-reflex-gold"},
        {"blackthorn-vandal-blue", "blackthorn-reflex-blue"},
        {"blackthorn-vandal-purple", "blackthorn-reflex-purple"},
        {"forsaken-vandal-standard", "forsaken-reflex-standard"},
        {"forsaken-vandal-gold", "forsaken-reflex-gold"},
        {"champions-vandal", "champions-2021-reflex"},
        {"champions-vandal-mvp", "champions-2021-reflex"},
        {"oni-phantom", "oni-reflex"},
        {"oni-phantom-standard", "oni-reflex"},
        {"oni-phantom-black", "oni-reflex-black"},
        {"oni-phantom-green", "oni-reflex-green"},
        {"oni-phantom-white", "oni-reflex-white"},
        {"mystbloom-phantom", "mystbloom-reflex"},
        {"mystbloom-phantom-standard", "mystbloom-reflex"},
        {"mystbloom-phantom-blue", "mystbloom-reflex-blue"},
        {"mystbloom-phantom-orange", "mystbloom-reflex-orange"},
        {"mystbloom-phantom-purple", "mystbloom-reflex-purple"},
        {"mystbloom-phantom-v1", "mystbloom-reflex-blue"},
        {"mystbloom-phantom-v2", "mystbloom-reflex-orange"},
        {"mystbloom-phantom-v3", "mystbloom-reflex-purple"},
    };
    const auto packs = av::sight::device_packs();
    const auto check_skin = [&](std::string_view weapon, std::string_view skin) {
        CAPTURE(weapon);
        CAPTURE(skin);
        const auto stem = weapon == "vandal" ? "viewmodel" : weapon;
        const auto found = std::ranges::find(custom, skin, &Expected::skin);
        const auto expected = found == std::end(custom) ? "reddot" : found->pack;
        const auto standalone = route(stem, skin, "", true);
        CHECK(pack_id(standalone) == expected);
        CHECK(standalone.mesh_visible == (standalone.device != av::sight::Device::red_dot ||
                                          skin.empty()));
        CHECK(standalone.reticle);
        CHECK(std::ranges::find(packs, expected, &av::sight::DevicePack::id) != packs.end());
        const auto baked = route(stem, skin, "", true, true);
        CHECK(pack_id(baked) == expected);
        CHECK(baked.mesh_visible == (baked.device == av::sight::Device::blackthorn ||
                                     baked.device == av::sight::Device::forsaken));
        CHECK(baked.reticle);
    };
    for (const auto& stem : {"viewmodel", "phantom", "guardian", "bulldog",
                             "spectre", "stinger", "ares", "odin"}) {
        check_skin(stem, "");
    }
    for (const auto& weapon : aimval::CollectionCatalog::load(root).weapons) {
        if (!av::sight::shared_red_dot_stem(weapon.id)) continue;
        for (const auto& skin : weapon.skins) check_skin(weapon.id, skin.id);
    }
    for (const auto& data : {root / "data", root / "private/data"}) {
        const auto file = data / "skins/registry.json";
        if (!std::filesystem::is_regular_file(file)) continue;
        const auto registry = av::read_json(file);
        for (const auto& family : registry.at("skins")) {
            const auto weapon = family.at("weapon").get<std::string>();
            if (!av::sight::shared_red_dot_stem(weapon)) continue;
            for (const auto& variant : family.at("variants")) {
                check_skin(weapon, variant.at("id").get<std::string>());
            }
        }
    }
    CHECK(route("phantom", "blastx-phantom-standard", "", true).mount_z == 3.f);
    // The full import carries its own sight bones, so the old rail offset would lower the reticle.
    CHECK(route("phantom", "blastx-phantom-standard", "", true, true).mount_z == 0.f);
    CHECK(pack_id(route("phantom", "mystbloom-phantom-unshipped", "", true)) == "reddot");
    CHECK(av::sight::skin_sight("vandal", "kuronami-vandal-standard").device ==
          av::sight::Device::kuronami);
}


TEST_CASE("Every registered chroma of a gun with a custom sight keeps that sight family")
{
    using av::sight::Device;
    using av::sight::route;
    const auto check_chroma = [](std::string_view weapon, std::string_view family,
                                 std::string_view id) {
        const auto standard = route(weapon, family, "", true);
        if (standard.device == Device::none || standard.device == Device::red_dot) return;
        CAPTURE(id);
        CHECK(route(weapon, id, "", true).device == standard.device);
    };
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    for (const auto& data : {root / "data", root / "private/data"}) {
        const auto file = data / "skins/registry.json";
        if (!std::filesystem::is_regular_file(file)) continue;
        const auto registry = av::read_json(file);
        for (const auto& entry : registry.at("skins")) {
            const auto weapon = entry.at("weapon").get<std::string>();
            if (weapon == "melee") continue;
            const auto family = entry.at("family").get<std::string>();
            for (const auto& variant : entry.at("variants")) {
                check_chroma(weapon, family, variant.at("id").get<std::string>());
            }
        }
    }
    // Gun additions from the 0.3.2 chroma audit, including the new CYRAX family.
    struct Addition {
        std::string_view weapon;
        std::string_view family;
        std::initializer_list<std::string_view> chromas;
    };
    const Addition additions[] = {
        {"sheriff", "singularity-sheriff", {"blue", "red", "purple"}},
        {"phantom", "rgx-11z-pro-phantom", {"v2"}},
        {"vandal", "dolmir-s-revenge-vandal", {"v1", "v2"}},
        {"phantom", "blastx-phantom", {"v1", "v2", "v3"}},
        {"phantom", "helix-phantom", {"v1", "v2", "v3"}},
        {"phantom", "recon-phantom", {"v1", "v2", "v3"}},
        {"vandal", "prime-vandal", {"orange", "blue", "yellow"}},
        {"phantom", "mystbloom-phantom", {"v1", "v2", "v3"}},
        {"phantom", "oni-phantom", {"black", "green", "white"}},
        {"sheriff", "kuronami-sheriff", {"v1", "v2", "v3"}},
        {"ghost", "phaseguard-ghost", {"v1", "v2", "v3"}},
        {"operator", "rogue-operator", {"v1", "v2", "v3"}},
        {"vandal", "solarstride-vandal", {"v1", "v2", "v3"}},
        {"vandal", "rogue-vandal", {"v1", "v2", "v3"}},
        {"guardian", "prime-guardian", {"orange", "blue", "yellow"}},
        {"vandal", "singularity-vandal", {"v1", "v2", "v3"}},
        {"bandit", "aeris-bandit", {"v1", "v2", "v3"}},
        {"bandit", "rogue-bandit", {"v1", "v2", "v3"}},
        {"bandit", "reaver-bandit", {"v1", "v2", "v3"}},
        {"vandal", "cyrax-vandal", {"standard", "v1", "v2", "v3"}},
    };
    for (const auto& [weapon, family, chromas] : additions) {
        for (const auto chroma : chromas) {
            check_chroma(weapon, family, std::string{family} + "-" + std::string{chroma});
        }
    }
}

TEST_CASE("Primordium Vandal and shared Vandals expose inspect and Primordium sight textures")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto primordium_pack = root / "content/viewmodels/primordium-vandal.pack";
    const auto champions_pack = root / "content/viewmodels/champions-vandal.pack";
    const auto mvp_pack = root / "content/viewmodels/champions-vandal-mvp.pack";
    if (!std::filesystem::is_regular_file(primordium_pack) ||
        !std::filesystem::is_regular_file(mvp_pack)) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, nullptr))) {
        return;
    }
    av::Viewmodel primordium(device.Get(), primordium_pack, root, "primordium-vandal");
    CHECK(primordium.has_inspect());
    if (std::filesystem::is_regular_file(champions_pack)) {
        av::Viewmodel champions(device.Get(), champions_pack, root, "champions-vandal");
        CHECK(champions.has_inspect());
    }
    av::ViewmodelInput input;
    input.ads = 1.f;
    input.seconds = .4f;
    primordium.prepare(input);
    const auto sight = primordium.sight_info();
    REQUIRE(sight.has_value());
    CHECK(sight->device == "primordium");
    CHECK(sight->visible);
    CHECK(sight->reticle);
}

TEST_CASE("collection sight fold follows the ADS blend")
{
    using av::sight::Fold;
    constexpr float open_duration = .25f;
    constexpr float close_duration = .25f;
    av::sight::OpenState state;
    state.update(0.f, 0.f);
    CHECK_FALSE(state.open);
    state.update(1.f, .5f);
    CHECK(state.open);
    CHECK(state.open_at == doctest::Approx(.5f));
    // The open clip runs for its montage, then openIdle holds frame zero.
    auto pose = av::sight::fold(.6f, true, state.open_at, -1.f, open_duration, close_duration);
    CHECK(pose.clip == Fold::Clip::open);
    CHECK(pose.time == doctest::Approx(.1f));
    pose = av::sight::fold(.8f, true, state.open_at, -1.f, open_duration, close_duration);
    CHECK(pose.clip == Fold::Clip::idle);
    CHECK(pose.time == doctest::Approx(0.f));
    // Releasing ADS plays the close clip, then the bind pose.
    state.update(0.f, 2.f);
    CHECK_FALSE(state.open);
    CHECK(state.close_at == doctest::Approx(2.f));
    pose = av::sight::fold(2.1f, false, -1.f, state.close_at, open_duration, close_duration);
    CHECK(pose.clip == Fold::Clip::close);
    CHECK(pose.time == doctest::Approx(.1f));
    pose = av::sight::fold(2.3f, false, -1.f, state.close_at, open_duration, close_duration);
    CHECK(pose.clip == Fold::Clip::bind);
    // A device without montage durations snaps between openIdle and bind.
    pose = av::sight::fold(.2f, true, .1f, -1.f, 0.f, 0.f);
    CHECK(pose.clip == Fold::Clip::idle);
    pose = av::sight::fold(.2f, false, -1.f, .1f, 0.f, 0.f);
    CHECK(pose.clip == Fold::Clip::bind);

    // port: DXHU7cEs.js:182 (adsBlend > 0.01) and gaia-runtime.mjs:103 (fade) @91eb5be
    CHECK(av::sight::ads_open(.0101f));
    CHECK_FALSE(av::sight::ads_open(.01f));
    CHECK(av::sight::gaia_fade(.5f, .5f) == doctest::Approx(0.f));
    CHECK(av::sight::gaia_fade(.5f, .625f) == doctest::Approx(.5f));
    CHECK(av::sight::gaia_fade(.5f, 2.f) == doctest::Approx(1.f));
    CHECK(av::sight::gaia_fade(-1.f, 2.f) == doctest::Approx(0.f));
}

TEST_CASE("collection sight device loads on the Reflex socket and opens with ADS")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto packs = source / "content/viewmodels";
    const auto sights = source / "content/sights";
    if (!std::filesystem::exists(packs / "ares.pack") ||
        !std::filesystem::exists(sights / "reddot.pack")) {
        return; // Shared content is optional in asset-free test checkouts.
    }

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));

    av::Viewmodel ares(gpu.Get(), packs / "ares.pack", source, "ares");
    auto info = ares.sight_info();
    REQUIRE(info.has_value());
    CHECK(info->device == "red-dot");
    CHECK(info->socket == "Reflex");
    CHECK(info->vertices == 772);
    CHECK_FALSE(info->open);
    CHECK(info->visible);

    av::ViewmodelInput input;
    input.ads = 1;
    ares.prepare(input);
    info = ares.sight_info();
    REQUIRE(info.has_value());
    CHECK(info->open);
    input.seconds = .3f;
    ares.prepare(input);
    CHECK(ares.sight_info()->open);

    if (std::filesystem::exists(packs / "prime-guardian.pack") &&
        std::filesystem::exists(sights / "prime-reflex-standard.pack")) {
        av::Viewmodel prime(gpu.Get(), packs / "prime-guardian.pack", source, "prime-guardian");
        const auto device = prime.sight_info();
        REQUIRE(device);
        CHECK(device->device == "prime");
        CHECK_FALSE(device->visible);
        CHECK(device->reticle);
    }

    // The default Vandal uses the shared skeletal device.
    if (std::filesystem::exists(packs / "viewmodel.pack")) {
        av::Viewmodel vandal(gpu.Get(), packs / "viewmodel.pack", source, "viewmodel");
        const auto device = vandal.sight_info();
        REQUIRE(device.has_value());
        CHECK(device->device == "red-dot");
        CHECK(device->reticle);
    }
    // The legacy Gaia uses the whole sight pack. The import keeps its own sight body.
    if (std::filesystem::exists(packs / "gaia-vandal-white.pack") &&
        std::filesystem::exists(sights / "gaia-reflex-white.pack")) {
        av::Viewmodel gaia(gpu.Get(), packs / "gaia-vandal-white.pack", source,
                           "gaia-vandal-white");
        const auto device = gaia.sight_info();
        REQUIRE(device.has_value());
        CHECK(device->device == "gaia");
        CHECK(device->socket == "Reflex");
        CHECK(device->vertices == 149);
        CHECK(device->visible);
    }
    if (std::filesystem::exists(packs / "gaia-s-vengeance-vandal-standard.pack") &&
        std::filesystem::exists(sights / "gaia-reflex-white.pack")) {
        av::Viewmodel gaia(gpu.Get(), packs / "gaia-s-vengeance-vandal-standard.pack", source,
                           "gaia-s-vengeance-vandal-standard");
        const auto device = gaia.sight_info();
        REQUIRE(device.has_value());
        CHECK(device->device == "gaia");
        CHECK_FALSE(device->visible);
        CHECK(device->reticle);
    }
    // Champions reuses the shared red dot geometry with its own manifest and maps.
    if (std::filesystem::exists(packs / "champions-vandal.pack") &&
        std::filesystem::exists(sights / "champions-2021-reflex.pack")) {
        av::Viewmodel champions(gpu.Get(), packs / "champions-vandal.pack", source,
                                "champions-vandal");
        const auto device = champions.sight_info();
        REQUIRE(device.has_value());
        CHECK(device->device == "champions");
        CHECK(device->vertices == 772);
        CHECK(device->visible);
    }
}

TEST_CASE("Gun equip effects follow the last completed hand clip until a new equip")
{
    using enum av::sim::HandClip;
    aimval::HandTracker tracker;
    av::ViewmodelInput model;
    const auto frame = [&](av::sim::HandPose pose, double now, float age = 30.f, float fire = -1.f) {
        model.equip_seconds = age;
        return tracker.apply(pose, now, model.ability, model.equip_seconds, fire);
    };
    CHECK(frame({}, 1) == "equip");
    frame({jettQ}, 2);
    CHECK(frame({}, 3) == "fastEquip");
    CHECK(frame({}, 3.25) == "fastEquip");
    CHECK(model.equip_seconds == 0.25f);
    CHECK(frame({}, 3.5, 0.1f) == "equip");
    CHECK(model.equip_seconds == 0.1f);
    frame({hushC}, 4);
    frame({hushXPop}, 5);
    CHECK(frame({}, 6) == "instantEquip");
    CHECK(frame({}, 1) == "equip");
    frame({jettCOutro}, 7);
    CHECK(frame({jettCOutro, 13}, 7.1, 0.05f) == "equip");
    CHECK(model.equip_seconds == 0.05f);
    frame({isoE}, 8);
    CHECK(frame({}, 8.5, 0.1f) == "equip");
    frame({razeQ}, 9);
    CHECK(frame({}, 9.5, 30.f, 0.1f) == "equip");
    frame({neonE}, 10);
    CHECK(frame({}, 11) == "equip");
}

TEST_CASE("Hush first person bones advance with the ability clock from installed packs")
{
    namespace fs = std::filesystem;
    const fs::path source = AV_TEST_SOURCE_ROOT;
    const auto gun = source / "content/viewmodels/default-vandal.pack";
    const auto assets = av::FileLayers::upward(source);
    const auto arms = assets.resolve("content/viewmodels/hush-player-arms.pack");
    const auto ability = assets.resolve("content/viewmodels/hush-abilities-player-arms.pack");
    if (!arms || !ability || !fs::is_regular_file(gun)) {
        MESSAGE("Hush bone playback requires local Hush arm and ability packs and the Vandal");
        return;
    }
    const auto root = fs::path(AV_TEST_SCRATCH) / "hush-bone-playback";
    const auto installed = root / "data/overrides/content/viewmodels";
    fs::create_directories(installed);
    for (const auto& file : {*arms, *ability})
        fs::copy_file(file, installed / file.filename(), fs::copy_options::overwrite_existing);
    fs::create_directories(root / "data/render");
    fs::copy_file(source / "data/render/viewmodel-graphs.json", root / "data/render/viewmodel-graphs.json",
                  fs::copy_options::overwrite_existing);

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    av::Viewmodel model(gpu.Get(), gun, root, "default-vandal");
    aimval::HandTracker tracker;
    av::ViewmodelInput input;
    input.arms_agent = "hush";
    const auto pose = [&](int ticks) {
        tracker.apply({av::sim::HandClip::hushQEquip, ticks},
                      10.0 + ticks * av::sim::tick_seconds, input.ability, input.equip_seconds);
        model.prepare(input);
        return model.ability_socket("L_Hand");
    };
    const auto first = pose(24);
    const auto second = pose(48);
    REQUIRE(first);
    REQUIRE(second);
    CHECK_FALSE(model.muzzle_view_position());
    CHECK(glm::distance(glm::vec3{(*first)[12], (*first)[13], (*first)[14]},
                        glm::vec3{(*second)[12], (*second)[13], (*second)[14]}) > .001f);
}

TEST_CASE("viewmodel hides the ADS reticle while an ability owns the hands")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto ares_pack = source / "content/viewmodels/ares.pack";
    if (!std::filesystem::is_regular_file(ares_pack) ||
        !std::filesystem::is_regular_file(source / "content/sights/reddot.pack")) return;

    const auto dir = std::filesystem::path(AV_TEST_SCRATCH) / "ability-hides-sight";
    std::filesystem::create_directories(dir);
    const auto gun = dir / ares_pack.filename();
    std::filesystem::copy_file(ares_pack, gun, std::filesystem::copy_options::overwrite_existing);
    constexpr std::string_view manifest = R"({
        "tScale":1,"qScale":1,
        "offsets":{"hold.anim":[0,0],"hold.hold":[0,0]},
        "clips":{"hold":{"bones":[],"hold":[],"frames":1,"duration":1}},
        "montages":{"test.hold":{"length":1,"segments":[{"clip":"hold","to":1}]}}
    })";
    const auto bytes = std::as_bytes(std::span(manifest.data(), manifest.size()));
    av::assets::Pack ability;
    ability.blobs.push_back({"aim-viewmodel/test-abilities-player-arms.json",
                             {bytes.begin(), bytes.end()}});
    ability.blobs.push_back({"aim-viewmodel/test-abilities-player-arms.bin", {std::byte{0}}});
    av::assets::write_pack(dir / "test-abilities-player-arms.pack", ability);

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    av::Viewmodel ares(gpu.Get(), gun, source, "ares");
    av::ViewmodelInput input;
    input.ads = 1.f;
    ares.prepare(input);
    REQUIRE(ares.muzzle_view_position());
    REQUIRE(ares.sight_info());
    REQUIRE(ares.sight_info()->reticle);
    REQUIRE(ares.sight_info()->open);

    input.seconds = .05f;
    input.ability = {"test.hold", .05f, 1};
    ares.prepare(input);
    REQUIRE_FALSE(ares.muzzle_view_position());
    CHECK_FALSE(ares.sight_info()->open);

    input.seconds = .1f;
    input.ability = {};
    ares.prepare(input);
    CHECK(ares.sight_info()->open);
}

TEST_CASE("Forsaken Vandal routes to the Fallen skeletal sight")
{
    using av::sight::Device;
    for (const std::string chroma : {"standard", "gold"}) {
        const auto route = av::sight::route("viewmodel", "forsaken-vandal-" + chroma, "", true);
        CHECK(route.device == Device::forsaken);
        CHECK(route.variant == chroma);
        CHECK(route.manifest == "aim-viewmodel/forsaken-reflex");
        CHECK(route.thorns_texture == "aim-viewmodel/forsaken-reflex-" + chroma + "-thorns-color.png");
        CHECK(route.reticle_texture == "aim-viewmodel/forsaken-reflex-reticle.png");
        CHECK(route.mesh_visible);
        // FXC_RedDot_Fallen_VFX replaces ADS_Base_ProjectionPannel_VFX with its own core frame.
        CHECK_FALSE(av::sight::lens_holo_reticle(route.device));
        CHECK(av::sight::pack_id(route) == "forsaken-reflex-" + chroma);
    }
    CHECK(av::sight::route("phantom", "forsaken-vandal-gold", "", true).device != Device::forsaken);
    const auto packs = av::sight::device_packs();
    CHECK(std::ranges::find(packs, "forsaken-reflex-gold", &av::sight::DevicePack::id) != packs.end());
}

TEST_CASE("Blackthorn Vandal routes to the Rose skeletal sight and opens with ADS")
{
    using av::sight::Device;
    for (const std::string chroma : {"standard", "gold", "blue", "purple"}) {
        const auto route = av::sight::route("viewmodel", "blackthorn-vandal-" + chroma, "", true);
        CHECK(route.device == Device::blackthorn);
        CHECK(route.variant == chroma);
        CHECK(route.manifest == "aim-viewmodel/blackthorn-reflex");
        CHECK(route.binary == "aim-viewmodel/blackthorn-reflex.mesh.bin");
        CHECK(route.body_texture == "aim-viewmodel/blackthorn-reflex-" + chroma + "-color.png");
        CHECK(route.thorns_texture ==
              "aim-viewmodel/blackthorn-reflex-" + chroma + "-thorns-color.png");
        CHECK(route.reticle_texture == "aim-viewmodel/blackthorn-reflex-reticle.png");
        CHECK(route.projector_texture == "aim-viewmodel/blackthorn-reflex-projector.png");
        CHECK(route.mesh_visible);
        CHECK(av::sight::lens_holo_reticle(route.device));
        CHECK(av::sight::pack_id(route) == "blackthorn-reflex-" + chroma);
    }
    CHECK(av::sight::route("viewmodel", "blackthorn-vandal-pink", "", true).device != Device::blackthorn);
    CHECK(av::sight::route("phantom", "blackthorn-vandal-blue", "", true).device != Device::blackthorn);
    const auto packs = av::sight::device_packs();
    const auto pack = std::ranges::find(packs, "blackthorn-reflex-blue", &av::sight::DevicePack::id);
    REQUIRE(pack != packs.end());
    CHECK(std::ranges::find(pack->files, "aim-viewmodel/blackthorn-reflex-blue-thorns-orm.png") !=
          pack->files.end());

    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto viewmodels = source / "content/viewmodels/blackthorn-vandal-blue.pack";
    if (!std::filesystem::exists(viewmodels) ||
        !std::filesystem::exists(source / "content/sights/blackthorn-reflex-blue.pack")) {
        return; // The skin is optional in asset-free test checkouts.
    }
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    av::Viewmodel blue(gpu.Get(), viewmodels, source, "blackthorn-vandal-blue");
    auto info = blue.sight_info();
    REQUIRE(info.has_value());
    CHECK(info->device == "blackthorn");
    CHECK(info->socket == "Reflex");
    CHECK(info->vertices == 510);
    CHECK(info->visible);
    CHECK(info->reticle);
    CHECK_FALSE(info->open);
    av::ViewmodelInput input;
    input.ads = 1;
    blue.prepare(input);
    CHECK(blue.sight_info()->open);
}

TEST_CASE("collection sight device resolves from its pack without the upstream folder")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto packs = source / "content/viewmodels";
    const auto sights = source / "content/sights";
    if (!std::filesystem::exists(packs / "gaia-vandal-white.pack") ||
        !std::filesystem::exists(sights / "gaia-reflex-white.pack")) {
        return;
    }
    // Only the packed device can answer here, the same as a release install with no upstream.
    const auto empty = std::filesystem::temp_directory_path() / "aimval-sight-no-upstream";
    std::error_code error;
    std::filesystem::create_directories(empty, error);
    const auto previous = std::getenv("AIMVAL_UPSTREAM");
    const std::string saved = previous ? previous : "";
    _putenv_s("AIMVAL_UPSTREAM", empty.string().c_str());

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    av::Viewmodel gaia(gpu.Get(), packs / "gaia-vandal-white.pack", source,
                       "gaia-vandal-white");
    const auto info = gaia.sight_info();
    _putenv_s("AIMVAL_UPSTREAM", saved.c_str());
    REQUIRE(info.has_value());
    CHECK(info->device == "gaia");
    CHECK(info->socket == "Reflex");
    CHECK(info->vertices == 149);
    CHECK(info->visible);
}

TEST_CASE("Naru Kami viewmodel switches form mesh and montages per naru-kami.mjs")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto path = source / "content/viewmodels/naru-kami.pack";
    if (!std::filesystem::exists(path)) {
        MESSAGE("naru-kami pack is not available");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
        0, D3D11_SDK_VERSION, &gpu, nullptr, &context)));

    auto pack = av::assets::read_pack(path);
    const auto it = std::ranges::find(pack.blobs, "aim-viewmodel/naru-kami.json",
                                      &av::assets::PackedBlob::name);
    REQUIRE(it != pack.blobs.end());
    auto manifest = nlohmann::json::parse(it->bytes.begin(), it->bytes.end());
    // Alias Root to Muzzle so muzzle_view_position() observes the animated gun pose.
    for (auto& name : manifest["gun"]["skeleton"]["names"]) {
        if (name == "Root") name = "Muzzle";
    }
    const auto bytes = manifest.dump();
    it->bytes.resize(bytes.size());
    std::memcpy(it->bytes.data(), bytes.data(), bytes.size());
    const auto scratch = std::filesystem::path(AV_TEST_SCRATCH);
    std::filesystem::create_directories(scratch);
    const auto temp = scratch / ("naru-kami-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pack");
    av::assets::write_pack(temp, pack);
    av::Viewmodel model(gpu.Get(), temp, source, "naru-kami");
    std::filesystem::remove(temp);

    av::ViewmodelInput katana_idle;
    katana_idle.is_melee = true;
    model.prepare(katana_idle);
    const auto katana_idle_pos = model.muzzle_view_position();
    REQUIRE(katana_idle_pos);

    av::ViewmodelInput kunai_idle;
    kunai_idle.is_melee = true;
    kunai_idle.melee_kunai = true;
    model.prepare(kunai_idle);
    const auto kunai_idle_pos = model.muzzle_view_position();
    REQUIRE(kunai_idle_pos);
    CHECK(*kunai_idle_pos != *katana_idle_pos);

    // Katana attack4 vs Kunai attack3 (combo 3 wraps to attack1 in kunai form).
    av::ViewmodelInput katana_atk;
    katana_atk.is_melee = true;
    katana_atk.seconds = katana_atk.fire_seconds = .25f;
    katana_atk.melee_combo = 3;
    model.prepare(katana_atk);
    const auto katana_atk4 = model.muzzle_view_position();
    REQUIRE(katana_atk4);

    av::ViewmodelInput kunai_atk1;
    kunai_atk1.is_melee = true;
    kunai_atk1.melee_kunai = true;
    kunai_atk1.seconds = kunai_atk1.fire_seconds = .25f;
    kunai_atk1.melee_combo = 0;
    model.prepare(kunai_atk1);
    const auto kunai_atk1_pos = model.muzzle_view_position();
    REQUIRE(kunai_atk1_pos);
    CHECK(*kunai_atk1_pos != *katana_atk4);

    // Transform montages toKunai and toKatana play and differ from idle and regular inspect.
    av::ViewmodelInput to_kunai;
    to_kunai.is_melee = true;
    to_kunai.melee_transform = true;
    to_kunai.melee_from_kunai = false;
    to_kunai.melee_kunai = true;
    to_kunai.seconds = to_kunai.inspect_seconds = 1.5f;
    model.prepare(to_kunai);
    const auto to_kunai_pos = model.muzzle_view_position();
    REQUIRE(to_kunai_pos);
    CHECK(*to_kunai_pos != *katana_idle_pos);

    // Equipping resets form back to katana even if melee_kunai was left set.
    av::ViewmodelInput equipped;
    equipped.is_melee = true;
    equipped.melee_kunai = true;
    equipped.equip_seconds = 1.5f;
    model.prepare(equipped);
    const auto equipped_pos = model.muzzle_view_position();
    REQUIRE(equipped_pos);
    CHECK(*equipped_pos == *katana_idle_pos);

    for (const char* variant : {"naru-kami-purple", "naru-kami-white", "naru-kami-black"}) {
        const auto variant_path = source / "content/viewmodels" / (std::string(variant) + ".pack");
        if (std::filesystem::exists(variant_path)) {
            CHECK_NOTHROW(av::Viewmodel(gpu.Get(), variant_path, source, variant));
        }
    }
}

TEST_CASE("Naru Kami viewmodel swaps Kunai_J and Katana_J visibility at swap timing")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));

    const auto append_bytes = [](std::vector<std::byte>& dst, const void* src, std::size_t size) {
        const auto offset = dst.size();
        dst.resize(offset + size);
        std::memcpy(dst.data() + offset, src, size);
        return std::array<std::size_t, 2>{offset, size};
    };

    // Build two quads on gun rig: Katana_J on left (x=-15..-5 cm), Kunai_J on right (x=+5..+15 cm).
    std::vector<glm::vec3> gun_pos{
        {-15, -5, -40}, {-5, -5, -40}, {-5, 5, -40}, {-15, 5, -40},
        {5, -5, -40}, {15, -5, -40}, {15, 5, -40}, {5, 5, -40},
    };
    std::vector<glm::vec3> gun_nrm(8, glm::vec3{0, 0, 1});
    std::vector<glm::vec2> gun_uv(8, glm::vec2{0.5f, 0.5f});
    std::vector<std::array<std::uint8_t, 4>> gun_joints{
        {2, 0, 0, 0}, {2, 0, 0, 0}, {2, 0, 0, 0}, {2, 0, 0, 0},
        {1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0},
    };
    std::vector<std::array<std::uint8_t, 4>> gun_weights(8, std::array<std::uint8_t, 4>{255, 0, 0, 0});
    std::vector<std::uint16_t> gun_idx{0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};

    std::vector<std::byte> gun_mesh_bytes;
    append_bytes(gun_mesh_bytes, gun_pos.data(), gun_pos.size() * sizeof(glm::vec3));
    append_bytes(gun_mesh_bytes, gun_nrm.data(), gun_nrm.size() * sizeof(glm::vec3));
    append_bytes(gun_mesh_bytes, gun_uv.data(), gun_uv.size() * sizeof(glm::vec2));
    append_bytes(gun_mesh_bytes, gun_joints.data(), gun_joints.size() * 4);
    append_bytes(gun_mesh_bytes, gun_weights.data(), gun_weights.size() * 4);
    append_bytes(gun_mesh_bytes, gun_idx.data(), gun_idx.size() * sizeof(std::uint16_t));

    // Tiny hidden triangle for arms mesh.
    std::vector<glm::vec3> arms_pos{{0, 0, 50}, {1, 0, 50}, {0, 1, 50}};
    std::vector<glm::vec3> arms_nrm(3, glm::vec3{0, 0, 1});
    std::vector<glm::vec2> arms_uv(3, glm::vec2{0.5f, 0.5f});
    std::vector<std::array<std::uint8_t, 4>> arms_joints(3, std::array<std::uint8_t, 4>{0, 0, 0, 0});
    std::vector<std::array<std::uint8_t, 4>> arms_weights(3, std::array<std::uint8_t, 4>{255, 0, 0, 0});
    std::vector<std::uint16_t> arms_idx{0, 1, 2};

    std::vector<std::byte> arms_mesh_bytes;
    append_bytes(arms_mesh_bytes, arms_pos.data(), arms_pos.size() * sizeof(glm::vec3));
    append_bytes(arms_mesh_bytes, arms_nrm.data(), arms_nrm.size() * sizeof(glm::vec3));
    append_bytes(arms_mesh_bytes, arms_uv.data(), arms_uv.size() * sizeof(glm::vec2));
    append_bytes(arms_mesh_bytes, arms_joints.data(), arms_joints.size() * 4);
    append_bytes(arms_mesh_bytes, arms_weights.data(), arms_weights.size() * 4);
    append_bytes(arms_mesh_bytes, arms_idx.data(), arms_idx.size() * sizeof(std::uint16_t));

    const std::array<float, 14> idle_anim{
        0, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 0, 0, 0, 1,
    };

    std::vector<std::byte> bin;
    const auto gun_range = append_bytes(bin, gun_mesh_bytes.data(), gun_mesh_bytes.size());
    const auto arms_range = append_bytes(bin, arms_mesh_bytes.data(), arms_mesh_bytes.size());
    const auto idle_range = append_bytes(bin, idle_anim.data(), sizeof(idle_anim));
    const auto kunai_idle_range = append_bytes(bin, idle_anim.data(), sizeof(idle_anim));

    const nlohmann::json manifest{
        {"camera", {0, 0, 0}},
        {"toViewQuat", {0, 0, 0, 1}},
        {"attach", {{"bone", "R_WeaponPoint"}, {"q", {0, 0, 0, 1}}}},
        {"arms", {
            {"verts", 3}, {"tris", 1}, {"texture", "arms.png"},
            {"skeleton", {{"names", {"R_WeaponPoint"}}, {"parents", {-1}},
                          {"t", {0, 0, 0}}, {"q", {0, 0, 0, 1}}}},
        }},
        {"gun", {
            {"verts", 8}, {"tris", 4}, {"texture", "gun.png"},
            {"skeleton", {{"names", {"Root", "Kunai_J", "Katana_J"}}, {"parents", {-1, 0, 0}},
                          {"t", {0, 0, 0, 0, 0, 0, 0, 0, 0}},
                          {"q", {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1}}}},
        }},
        {"anims", {
            {"armsIdle", {{"frames", 2}, {"duration", 1.0}, {"bones", {0}}}},
        }},
        {"skinMaterials", nlohmann::json::array({{
            {"baseColorFactor", {1, 1, 1, 1}},
            {"emissiveFactor", {1, 1, 1}},
        }})},
        {"naruKami", {
            {"kunaiIdle", {{"frames", 2}, {"duration", 1.0}, {"bones", {0}}}},
            {"start", "katana"},
            {"swap", {{"katana", 1.22}, {"kunai", 0.55}}},
            {"bones", {{"kunai", "Kunai_J"}, {"katana", "Katana_J"}}},
        }},
        {"offsets", {
            {"gun.mesh", gun_range},
            {"arms.mesh", arms_range},
            {"armsIdle.anim", idle_range},
            {"kunaiIdle.anim", kunai_idle_range},
        }},
    };

    av::assets::Pack pack;
    const auto json_str = manifest.dump();
    pack.blobs.push_back({"aim-viewmodel/naru-synth.json",
                          std::vector<std::byte>(reinterpret_cast<const std::byte*>(json_str.data()),
                                                 reinterpret_cast<const std::byte*>(json_str.data() + json_str.size()))});
    pack.blobs.push_back({"aim-viewmodel/naru-synth.bin", std::move(bin)});
    pack.images.push_back({"aim-viewmodel/arms.png",
        av::assets::Texture{av::assets::TextureFormat::rgba8, true, {{1, 1, {255, 255, 255, 255}}}}});
    pack.images.push_back({"aim-viewmodel/gun.png",
        av::assets::Texture{av::assets::TextureFormat::rgba8, true, {{1, 1, {255, 255, 255, 255}}}}});

    const auto pack_path = std::filesystem::path(AV_TEST_SCRATCH) /
        ("naru-synth-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pack");
    std::filesystem::create_directories(pack_path.parent_path());
    av::assets::write_pack(pack_path, pack);
    av::Viewmodel model(gpu.Get(), pack_path, AV_TEST_SOURCE_ROOT, "naru-synth");
    std::filesystem::remove(pack_path);

    D3D11_TEXTURE2D_DESC rt_desc{};
    rt_desc.Width = 64;
    rt_desc.Height = 32;
    rt_desc.MipLevels = 1;
    rt_desc.ArraySize = 1;
    rt_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rt_desc.SampleDesc.Count = 1;
    rt_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> rt;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&rt_desc, nullptr, &rt)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(rt.Get(), nullptr, &rtv)));
    rt_desc.BindFlags = 0;
    rt_desc.Usage = D3D11_USAGE_STAGING;
    rt_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&rt_desc, nullptr, &staging)));

    const auto sample_sides = [&](const av::ViewmodelInput& in) {
        const float clear[4]{0, 0, 0, 1};
        context->ClearRenderTargetView(rtv.Get(), clear);
        model.draw(context.Get(), rtv.Get(), 64, 32, in);
        context->CopyResource(staging.Get(), rt.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + 16 * mapped.RowPitch;
        const bool left_lit = row[20 * 4] > 40;  // Katana_J at x=-10 cm
        const bool right_lit = row[44 * 4] > 40; // Kunai_J at x=+10 cm
        context->Unmap(staging.Get(), 0);
        return std::pair{left_lit, right_lit};
    };

    // Idle starts as katana.
    av::ViewmodelInput in;
    in.is_melee = true;
    CHECK(sample_sides(in) == std::pair{true, false});

    // Transforming katana -> kunai keeps katana visible before 1.22 s and swaps at 1.22 s.
    in.melee_transform = true;
    in.melee_from_kunai = false;
    in.melee_kunai = true;
    in.inspect_seconds = 1.21f;
    CHECK(sample_sides(in) == std::pair{true, false});
    in.inspect_seconds = 1.22f;
    CHECK(sample_sides(in) == std::pair{false, true});

    // Transforming kunai -> katana keeps kunai visible before 0.55 s and swaps at 0.55 s.
    in.melee_from_kunai = true;
    in.melee_kunai = false;
    in.inspect_seconds = 0.54f;
    CHECK(sample_sides(in) == std::pair{false, true});
    in.inspect_seconds = 0.55f;
    CHECK(sample_sides(in) == std::pair{true, false});
}


TEST_CASE("viewmodel reload fades the actual last sample and its socket into live idle")
{
    using av::vm::Pose;
    using av::vm::ReloadBlend;
    using Phase = ReloadBlend::Phase;
    ReloadBlend blend;
    Pose arms(1), gun(1);
    glm::mat4 motion{1};
    glm::mat4 socket = glm::mat4_cast(glm::angleAxis(glm::radians(90.f), glm::vec3{0, 1, 0}));
    socket[3].x = 8.f;
    arms[0].position.x = 2.f;
    blend.update(0.f, Phase::reload, arms, gun, motion);
    arms[0].position.x = 4.f;
    gun[0].scale.y = .2f;
    motion[3].z = 2.f;
    blend.update(.5f, Phase::reload, arms, gun, motion);
    const auto idle = [&](float seconds, float x) {
        arms = Pose(1);
        arms[0].position.x = x;
        gun = Pose(1);
        motion = glm::mat4{1};
        blend.update(seconds, Phase::idle, arms, gun, motion);
        return blend.blend_socket(glm::mat4{1}, socket);
    };
    CHECK(idle(.5f, 0.f) == socket);
    CHECK(arms[0].position.x == 4.f);
    CHECK(gun[0].scale.y == doctest::Approx(.2f));
    CHECK(motion[3].z == 2.f);
    const auto halfway = idle(.56f, 2.f);
    CHECK(arms[0].position.x == doctest::Approx(3.f));
    CHECK(gun[0].scale.y == doctest::Approx(.6f));
    CHECK(motion[3].z == doctest::Approx(1.f));
    CHECK(halfway[3].x == doctest::Approx(4.f));
    CHECK(halfway[0].x == doctest::Approx(std::sqrt(.5f)));
    CHECK(glm::length(glm::vec3{halfway[0]}) == doctest::Approx(1.f));
    CHECK(idle(.56f, 2.f) == halfway); // paused clock
    CHECK(idle(.63f, 3.f) == glm::mat4{1});
    CHECK(arms[0].position.x == 3.f);
    CHECK(gun[0].scale.y == 1.f);
    CHECK(motion[3].z == 0.f);
}

TEST_CASE("viewmodel reload fade is time based and cannot reappear after interruption")
{
    using av::vm::Pose;
    using av::vm::ReloadBlend;
    using Phase = ReloadBlend::Phase;
    for (const int fps : {30, 60, 120, 144, 240, 480}) {
        CAPTURE(fps);
        ReloadBlend blend;
        Pose arms(1), gun(1);
        glm::mat4 motion{1};
        const auto sample = [&](float seconds, Phase phase, float x) {
            arms[0].position.x = x;
            blend.update(seconds, phase, arms, gun, motion);
            return arms[0].position.x;
        };
        float last = sample(0.f, Phase::reload, 1.f);
        for (int frame = 1; frame <= std::ceil(.12f * fps); ++frame) {
            const float seconds = static_cast<float>(frame) / fps;
            const float value = sample(seconds, Phase::idle, 0.f);
            CHECK(value < last);
            CHECK(last - value < .45f);
            if (seconds < .12f) CHECK(value > 0.f);
            last = value;
        }
        CHECK(last == 0.f);
        CHECK(sample(1.f, Phase::reload, 4.f) == 4.f);
        CHECK(sample(1.04f, Phase::reload, 2.f) == 2.f);
        CHECK(sample(1.04f, Phase::idle, 0.f) == 2.f);
        CHECK(sample(1.05f, Phase::interrupt, 5.f) == 5.f);
        CHECK(sample(1.06f, Phase::idle, 0.f) == 0.f);
        CHECK(sample(2.f, Phase::reload, 1.f) == 1.f);
        CHECK(sample(1.99f, Phase::idle, 0.f) == 0.f); // clock rewind
        CHECK(sample(2.01f, Phase::idle, 0.f) == 0.f);
    }
}

TEST_CASE("viewmodel reload fade stays continuous across a half turn in live idle")
{
    using av::vm::ReloadBlend;
    ReloadBlend blend;
    av::vm::Pose arms(1), gun(1);
    glm::mat4 motion{1};
    blend.update(0.f, ReloadBlend::Phase::reload, arms, gun, motion);
    const auto idle = [&](float seconds, float degrees) {
        arms[0].rotation = glm::angleAxis(glm::radians(degrees), glm::vec3{0, 1, 0});
        blend.update(seconds, ReloadBlend::Phase::idle, arms, gun, motion);
        return arms[0].rotation;
    };
    const auto before = idle(.059f, 179.9f);
    const auto after = idle(.061f, -179.9f);
    CHECK(std::abs(glm::dot(before, after)) > .995f);
    CHECK(glm::length(after) == doctest::Approx(1.f));
}

TEST_CASE("viewmodel reload keeps motion and a moving socket on the same arc through a half turn")
{
    using av::vm::ReloadBlend;
    ReloadBlend blend;
    av::vm::Pose arms(1), gun(1);
    glm::mat4 motion{1};
    blend.update(0.f, ReloadBlend::Phase::reload, arms, gun, motion);
    const auto idle = [&](float seconds, float degrees) {
        const auto live = glm::mat4_cast(glm::angleAxis(glm::radians(degrees), glm::vec3{0, 1, 0}));
        motion = live;
        blend.update(seconds, ReloadBlend::Phase::idle, arms, gun, motion);
        return blend.blend_socket(glm::mat4{1}, live);
    };
    const auto socket_before = idle(.059f, 179.9f);
    const auto motion_before = motion;
    const auto socket_after = idle(.061f, -179.9f);
    CHECK(glm::dot(socket_before[0], socket_after[0]) > .99f);
    CHECK(glm::dot(motion_before[0], motion[0]) > .99f);
    CHECK(idle(.13f, 90.f) == glm::mat4{1});
}

TEST_CASE("viewmodel reload keeps the attachment continuous when the client clears its timer")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    for (const auto* id : {"default-vandal", "prelude-chaos-vandal-standard",
                           "prelude-chaos-vandal-green", "prelude-chaos-vandal-white",
                           "prelude-chaos-vandal-blue"}) {
        CAPTURE(std::string(id));
        const auto filename = std::string(id) + ".pack";
        std::filesystem::path path;
        for (const auto& root : {av::pack_root(source), source / "content", source / "assets-local/content"}) {
            const auto candidate = root / "viewmodels" / filename;
            if (std::filesystem::is_regular_file(candidate)) { path = candidate; break; }
        }
        if (path.empty()) continue; // Optional local packs. The math tests above always run.
        if (!gpu) {
            REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
        }
        av::Viewmodel model(gpu.Get(), path, source, id);
        av::ViewmodelInput in;
        in.native_graph_frame = true;
        in.seconds = 3.f;
        model.prepare(in);
        const auto idle = model.muzzle_view_position();
        REQUIRE(idle);
        in.reload_seconds = 1.f; // End partway through a clip to expose any reset to bind or idle.
        model.prepare(in);
        const auto before = model.muzzle_view_position();
        REQUIRE(before);
        REQUIRE(*before != *idle);
        in.reload_seconds = -1.f;
        model.prepare(in); // The exact same timestamp must preserve the last rendered pose.
        const auto after = model.muzzle_view_position();
        REQUIRE(after);
        for (int axis = 0; axis < 3; ++axis) {
            CHECK(std::abs((*after)[axis] - (*before)[axis]) < .0001f);
        }
        in.seconds += .06f;
        model.prepare(in);
        const auto middle = model.muzzle_view_position();
        REQUIRE(middle);
        CHECK(*middle != *after);
        in.seconds += .07f;
        model.prepare(in);
        const auto settled = model.muzzle_view_position();
        REQUIRE(settled);
        CHECK(*settled != *middle);
    }
}

TEST_CASE("viewmodel Blackthorn gun bones settle by the end of equip")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    constexpr auto id = "blackthorn-vandal-standard";
    const auto path = av::pack_root(root) / "viewmodels/blackthorn-vandal-standard.pack";
    if (!std::filesystem::is_regular_file(path)) return; // Optional local skin pack.
    const auto pack = av::assets::read_pack(path);
    const auto manifest = std::ranges::find(pack.blobs,
        "aim-viewmodel/blackthorn-vandal-standard.json", &av::assets::PackedBlob::name);
    REQUIRE(manifest != pack.blobs.end());
    const auto spec = nlohmann::json::parse(manifest->bytes.begin(), manifest->bytes.end());
    const auto names = spec.at("gun").at("skeleton").at("names").get<std::vector<std::string>>();
    const auto equip = std::ranges::find(pack.blobs,
        "aim-viewmodel/blackthorn-vandal-standard.equip.json", &av::assets::PackedBlob::name);
    REQUIRE(equip != pack.blobs.end());
    const auto draw = nlohmann::json::parse(equip->bytes.begin(), equip->bytes.end());
    const auto duration = [&](const char* rig) {
        const auto& clip = draw.at(rig);
        return clip.at("duration").get<float>() / clip.value("rate", 1.f);
    };
    const float end = std::max(duration("arms"), duration("gun"));

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    for (const float pitch : {0.f, -20.f, -30.f}) {
        CAPTURE(pitch);
        av::Viewmodel model(gpu.Get(), path, root, id);
        av::ViewmodelInput in;
        in.native_graph_frame = true;
        in.aim_pitch = in.aim_pitch2 = pitch;
        in.equip_seconds = end - 9.f / 60.f;
        in.seconds = 6.85f + in.equip_seconds;
        model.prepare(in);
        const auto settled_reflex = model.gun_bone_view_position("Reflex");
        REQUIRE(settled_reflex);
        const auto displacement = [](const auto& a, const auto& b) {
            return glm::length(glm::vec3{b[0] - a[0], b[1] - a[1], b[2] - a[2]});
        };
        for (int frame = -8; frame < 0; ++frame) {
            in.equip_seconds = end + static_cast<float>(frame) / 60.f;
            in.seconds = 6.85f + in.equip_seconds;
            model.prepare(in);
            const auto reflex = model.gun_bone_view_position("Reflex");
            REQUIRE(reflex);
            CHECK(displacement(*settled_reflex, *reflex) < .002f);
        }
        // Hidden bones can animate through the draw, so compare every bone across its endpoint.
        in.equip_seconds = end - .0001f;
        in.seconds = 6.85f + in.equip_seconds;
        model.prepare(in);
        std::vector<std::array<float, 3>> settled;
        for (const auto& name : names) {
            const auto position = model.gun_bone_view_position(name);
            REQUIRE(position);
            settled.push_back(*position);
        }
        for (int frame = 0; frame <= 8; ++frame) {
            in.equip_seconds = end + static_cast<float>(frame) / 60.f;
            in.seconds = 6.85f + in.equip_seconds;
            model.prepare(in);
            for (std::size_t i = 0; i < names.size(); ++i) {
                CAPTURE(names[i]);
                const auto next = model.gun_bone_view_position(names[i]);
                REQUIRE(next);
                CHECK(displacement(settled[i], *next) < .002f);
            }
        }
    }
}

TEST_CASE("viewmodel equip hands over to idle without a slide while looking down")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    std::filesystem::path path;
    for (const auto& root : {av::pack_root(source), source / "content", source / "assets-local/content"}) {
        const auto candidate = root / "viewmodels" / "default-vandal.pack";
        if (std::filesystem::is_regular_file(candidate)) { path = candidate; break; }
    }
    if (path.empty()) return; // Optional local pack.
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
        0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    av::Viewmodel level(gpu.Get(), path, source, "default-vandal");
    av::Viewmodel down(gpu.Get(), path, source, "default-vandal");
    av::ViewmodelInput in;
    in.native_graph_frame = true;
    std::optional<glm::vec3> last;
    float worst = 0.f;
    for (int frame = 0; frame < 60 * 3; ++frame) {
        const float t = static_cast<float>(frame) / 60.f;
        in.seconds = 3.f + t;
        in.equip_seconds = t;
        in.aim_pitch = in.aim_pitch2 = 0.f;
        level.prepare(in);
        in.aim_pitch = in.aim_pitch2 = -30.f;
        down.prepare(in);
        const auto a = level.muzzle_view_position();
        const auto b = down.muzzle_view_position();
        REQUIRE(a);
        REQUIRE(b);
        // What looking down adds to the gun must not change suddenly once the draw has settled.
        const glm::vec3 added{(*b)[0] - (*a)[0], (*b)[1] - (*a)[1], (*b)[2] - (*a)[2]};
        if (last && t > .9f) worst = std::max(worst, glm::length(added - *last));
        last = added;
    }
    CHECK(worst < .002f);
}

TEST_CASE("viewmodel idle breathing sways gently in idle and blends out on active states")
{
    // Pure math check: 0 at seconds == 0 and blend == 0; millimetres and fraction of a degree in idle.
    const auto zero_t = av::vm::procedural_idle_breathing(0.f, 1.f);
    CHECK(zero_t.alpha == 0.f);
    CHECK(zero_t.translation_rig == glm::vec3{0.f});
    CHECK(zero_t.pitch_deg == 0.f);

    const auto zero_b = av::vm::procedural_idle_breathing(0.9f, 0.f);
    CHECK(zero_b.alpha == 0.f);
    CHECK(zero_b.translation_rig == glm::vec3{0.f});

    const auto inhale = av::vm::procedural_idle_breathing(0.9f, 1.f);
    const auto exhale = av::vm::procedural_idle_breathing(2.7f, 1.f);
    CHECK(inhale.alpha == doctest::Approx(1.f));
    CHECK(inhale.translation_rig.y > 0.001f);
    CHECK(inhale.translation_rig.y < 0.005f);
    CHECK(exhale.translation_rig.y < -0.001f);
    CHECK(std::abs(inhale.pitch_deg) > 0.05f);
    CHECK(std::abs(inhale.pitch_deg) < 1.0f);

    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    const auto find_pack = [&](std::string_view id) -> std::filesystem::path {
        const auto name = std::string(id) + ".pack";
        for (const auto& candidate : {
                 av::pack_root(source) / "viewmodels" / name,
                 source / "content/viewmodels" / name,
                 source / "assets-local/content/viewmodels" / name}) {
            if (std::filesystem::is_regular_file(candidate)) return candidate;
        }
        return {};
    };

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    for (const auto* id : {"default-vandal", "champions-2024-jade-sword"}) {
        const auto path = find_pack(id);
        if (path.empty()) continue;
        if (!gpu) {
            REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
                0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
        }
        auto pack = av::assets::read_pack(path);
        const auto it = std::ranges::find(pack.blobs,
            "aim-viewmodel/" + std::string(id) + ".json", &av::assets::PackedBlob::name);
        REQUIRE(it != pack.blobs.end());
        auto manifest = nlohmann::json::parse(it->bytes.begin(), it->bytes.end());
        for (auto& name : manifest["gun"]["skeleton"]["names"]) {
            if (name == "Muzzle" || name == "MuzzlePoint") name = "TestMuzzle";
            if (name == "Root") name = "Muzzle";
        }
        manifest.erase("silencer");
        const auto json_bytes = manifest.dump();
        it->bytes.resize(json_bytes.size());
        std::memcpy(it->bytes.data(), json_bytes.data(), json_bytes.size());
        const auto scratch = std::filesystem::path(AV_TEST_SCRATCH);
        std::filesystem::create_directories(scratch);
        const auto temp = scratch / ("breath-" + std::string(id) + ".pack");
        av::assets::write_pack(temp, pack);
        av::Viewmodel model(gpu.Get(), temp, source, id);
        std::filesystem::remove(temp);

        const bool melee = std::string_view(id) == "champions-2024-jade-sword";
        av::ViewmodelInput base;
        base.is_melee = melee;
        if (melee) {
            av::ViewmodelInput equip = base;
            equip.seconds = equip.equip_seconds = .3f;
            model.prepare(equip);
            const auto equip_pos = model.muzzle_view_position();
            REQUIRE(equip_pos);
            equip.inspect_seconds = .2f;
            model.prepare(equip);
            const auto inspect_pos = model.muzzle_view_position();
            REQUIRE(inspect_pos);
            CHECK(av::melee::montage_weight(.2f, 3.f, .2f, .2f, false) > 0.f);
            CHECK(*inspect_pos != *equip_pos);
        }
        model.prepare(base);
        const auto p0 = model.muzzle_view_position();
        REQUIRE(p0);

        av::ViewmodelInput up = base;
        up.seconds = 0.9f;
        model.prepare(up);
        const auto p_up = model.muzzle_view_position();
        REQUIRE(p_up);

        av::ViewmodelInput down = base;
        down.seconds = 2.7f;
        model.prepare(down);
        const auto p_down = model.muzzle_view_position();
        REQUIRE(p_down);

        // Breathing moves the viewmodel by a few millimetres across the 3.6 s cycle.
        CHECK((*p_up)[1] > (*p0)[1] + 0.001f);
        CHECK((*p_down)[1] < (*p0)[1] - 0.001f);
        CHECK(std::abs((*p_up)[1] - (*p0)[1]) < 0.01f);

        // Smooth blend out when transitioning from idle to moving (verified on melee without locomotion,
        // where moving doesn't introduce its own walkAdd vertical bob).
        if (melee) {
            av::ViewmodelInput moving = up;
            moving.moving = 1.f;
            model.prepare(up);
            moving.seconds = 0.95f;
            model.prepare(moving);
            const auto early_move = model.muzzle_view_position();
            REQUIRE(early_move);
            for (int k = 1; k <= 12; ++k) {
                moving.seconds = 0.95f + k * 0.05f;
                model.prepare(moving);
            }
            const auto settled_move = model.muzzle_view_position();
            REQUIRE(settled_move);
            CHECK(std::abs((*early_move)[1] - (*p0)[1]) > std::abs((*settled_move)[1] - (*p0)[1]));

            // Non-idle states (equip, fire, inspect, ads) cancel breathing on fresh entry.
            for (const auto make_active : {
                     +[](av::ViewmodelInput v) { v.equip_seconds = 0.2f; return v; },
                     +[](av::ViewmodelInput v) { v.fire_seconds = 0.05f; return v; },
                     +[](av::ViewmodelInput v) { v.inspect_seconds = 0.5f; return v; },
                     +[](av::ViewmodelInput v) { v.ads = 1.f; return v; },
                 }) {
                av::ViewmodelInput active = make_active(up);
                av::ViewmodelInput compare = make_active(base);
                av::ViewmodelInput t_prev = active;
                t_prev.seconds = 10.f;
                model.prepare(t_prev);
                model.prepare(active);
                const auto pos_active = model.muzzle_view_position();
                t_prev = compare;
                t_prev.seconds = 10.f;
                model.prepare(t_prev);
                model.prepare(compare);
                const auto pos_compare = model.muzzle_view_position();
                REQUIRE(pos_active);
                REQUIRE(pos_compare);
                CHECK((*pos_active)[0] == doctest::Approx((*pos_compare)[0]).epsilon(1e-5));
                CHECK((*pos_active)[1] == doctest::Approx((*pos_compare)[1]).epsilon(1e-5));
                CHECK((*pos_active)[2] == doctest::Approx((*pos_compare)[2]).epsilon(1e-5));
            }
        }
    }
}

TEST_CASE("viewmodel ADS during the draw clip reaches the ADS placement")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    std::filesystem::path path;
    for (const auto& candidate : {
             av::pack_root(source) / "viewmodels" / "default-vandal.pack",
             source / "content/viewmodels/default-vandal.pack",
             source / "assets-local/content/viewmodels/default-vandal.pack"}) {
        if (std::filesystem::is_regular_file(candidate)) { path = candidate; break; }
    }
    if (path.empty()) return;
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
        0, D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    auto pack = av::assets::read_pack(path);
    const auto it = std::ranges::find(pack.blobs, "aim-viewmodel/default-vandal.json",
        &av::assets::PackedBlob::name);
    REQUIRE(it != pack.blobs.end());
    auto manifest = nlohmann::json::parse(it->bytes.begin(), it->bytes.end());
    for (auto& name : manifest["gun"]["skeleton"]["names"]) {
        if (name == "Muzzle" || name == "MuzzlePoint") name = "TestMuzzle";
        if (name == "Root") name = "Muzzle";
    }
    manifest.erase("silencer");
    const auto json_bytes = manifest.dump();
    it->bytes.resize(json_bytes.size());
    std::memcpy(it->bytes.data(), json_bytes.data(), json_bytes.size());
    const auto scratch = std::filesystem::path(AV_TEST_SCRATCH);
    std::filesystem::create_directories(scratch);
    const auto temp = scratch / "ads-equip-vandal.pack";
    av::assets::write_pack(temp, pack);

    // Zoom advances during the draw clip in the sim; the gun must settle in the same placement
    // as a gun whose draw clip already ended.
    const auto settle = [&](float equip_start) {
        av::Viewmodel model(gpu.Get(), temp, source, "default-vandal");
        std::optional<std::array<float, 3>> last;
        for (int k = 0; k <= 30; ++k) {
            av::ViewmodelInput in;
            in.native_graph_frame = true;
            in.seconds = 0.1f + k * 0.02f;
            in.equip_seconds = equip_start + k * 0.02f;
            in.ads = std::min(1.f, k / 8.f);
            in.zoom_scale = 1.f;
            model.prepare(in);
            last = model.muzzle_view_position();
        }
        return last;
    };
    const auto during_draw = settle(0.f);
    const auto after_draw = settle(30.f);
    std::filesystem::remove(temp);
    REQUIRE(during_draw);
    REQUIRE(after_draw);
    for (int axis = 0; axis < 3; ++axis) {
        CHECK(std::abs((*during_draw)[axis] - (*after_draw)[axis]) < 0.002f);
    }
}

namespace {
struct RestoreEnvironment {
    std::string name;
    bool existed{};
    std::string value;
    explicit RestoreEnvironment(const char* key) : name(key)
    {
        if (const char* current = std::getenv(key)) {
            existed = true;
            value = current;
        }
    }
    ~RestoreEnvironment()
    {
        _putenv_s(name.c_str(), existed ? value.c_str() : "");
    }
    void clear() { _putenv_s(name.c_str(), ""); }
};

std::vector<std::byte> viewmodel_test_quad(float half_size, float z_cm)
{
    std::vector<std::byte> bytes(4 * 40 + 12);
    const std::array<glm::vec3, 4> pos{
        glm::vec3{-half_size, -half_size, z_cm}, glm::vec3{half_size, -half_size, z_cm},
        glm::vec3{half_size, half_size, z_cm}, glm::vec3{-half_size, half_size, z_cm}};
    const std::array<glm::vec3, 4> norm{
        glm::vec3{0, 0, 1}, glm::vec3{0, 0, 1}, glm::vec3{0, 0, 1}, glm::vec3{0, 0, 1}};
    const std::array<glm::vec2, 4> uvs{
        glm::vec2{0, 0}, glm::vec2{1, 0}, glm::vec2{1, 1}, glm::vec2{0, 1}};
    std::memcpy(bytes.data(), pos.data(), sizeof(pos));
    std::memcpy(bytes.data() + 4 * 12, norm.data(), sizeof(norm));
    std::memcpy(bytes.data() + 4 * 24, uvs.data(), sizeof(uvs));
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[4 * 36 + i * 4] = std::byte{255};
    }
    const std::array<std::uint16_t, 6> idx{0, 1, 2, 0, 2, 3};
    std::memcpy(bytes.data() + 4 * 40, idx.data(), sizeof(idx));
    return bytes;
}

std::filesystem::path write_viewmodel_test_pack(
    const std::filesystem::path& dir, std::string_view id, const nlohmann::json& skin_materials,
    bool buddy_socket = false)
{
    const auto gun = viewmodel_test_quad(50.f, -50.f);
    const auto arms = viewmodel_test_quad(50.f, -100.f);
    nlohmann::json manifest = {
        {"toViewQuat", {0.0, 0.0, 0.0, 1.0}},
        {"camera", {0.0, 0.0, 0.0}},
        {"attach", {{"bone", "R_WeaponPoint"}, {"q", {0.0, 0.0, 0.0, 1.0}}}},
        {"gun", {
            {"verts", 4}, {"tris", 2},
            {"skeleton", {{"names", {"Root"}}, {"parents", {-1}},
                          {"t", {0, 0, 0}}, {"q", {0, 0, 0, 1}}}}
        }},
        {"arms", {
            {"verts", 4}, {"tris", 2},
            {"skeleton", {{"names", {"R_WeaponPoint"}}, {"parents", {-1}},
                          {"t", {0, 0, 0}}, {"q", {0, 0, 0, 1}}}}
        }},
        {"anims", nlohmann::json::object()},
        {"offsets", {{"gun.mesh", {0, gun.size()}},
                     {"arms.mesh", {gun.size(), arms.size()}}}},
        {"skinMaterials", skin_materials}
    };
    if (buddy_socket) {
        manifest["gun"]["skeleton"] = {{"names", {"Root", "Gun_Buddy"}}, {"parents", {-1, 0}},
            {"t", {0, 0, 0, 0, 0, 0}}, {"q", {0, 0, 0, 1, 0, 0, 0, 1}}};
    }
    const auto text = manifest.dump();
    av::assets::Pack pack;
    pack.blobs.push_back({"aim-viewmodel/" + std::string(id) + ".json",
        {reinterpret_cast<const std::byte*>(text.data()),
         reinterpret_cast<const std::byte*>(text.data() + text.size())}});
    std::vector<std::byte> bin;
    bin.insert(bin.end(), gun.begin(), gun.end());
    bin.insert(bin.end(), arms.begin(), arms.end());
    pack.blobs.push_back({"aim-viewmodel/" + std::string(id) + ".bin", std::move(bin)});
    const auto path = dir / (std::string(id) + ".pack");
    av::assets::write_pack(path, pack);
    return path;
}

std::vector<std::uint8_t> draw_viewmodel_pixels(ID3D11Device* gpu, ID3D11DeviceContext* context,
    av::Viewmodel& model, const av::ViewmodelInput& input, unsigned width, unsigned height)
{
    D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(texture.Get(), nullptr, &rtv)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &staging)));
    const float clear[4]{0, 0, 0, 1};
    context->ClearRenderTargetView(rtv.Get(), clear);
    model.draw(context, rtv.Get(), width, height, input);
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    std::vector<std::uint8_t> pixels(width * height * 4);
    for (unsigned y = 0; y < height; ++y) {
        const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        std::memcpy(pixels.data() + y * width * 4, row, width * 4);
    }
    context->Unmap(staging.Get(), 0);
    return pixels;
}

std::array<std::uint8_t, 4> draw_viewmodel_center(ID3D11Device* gpu, ID3D11DeviceContext* context,
    av::Viewmodel& model, const av::ViewmodelInput& input)
{
    constexpr unsigned size = 32;
    const auto pixels = draw_viewmodel_pixels(gpu, context, model, input, size, size);
    const auto offset = (size / 2 * size + size / 2) * 4;
    return {pixels[offset], pixels[offset + 1], pixels[offset + 2], pixels[offset + 3]};
}
}

TEST_CASE("Bandit skin viewmodels use the Bandit locomotion route")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    const auto root = std::filesystem::path(AV_TEST_SCRATCH) /
        ("bandit-graph-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto graph = root / "data/overrides/aim-viewmodel/paper.loco";
    std::filesystem::create_directories(graph.parent_path());
    std::filesystem::create_directories(root / "data/render");
    std::ofstream(root / "data/render/viewmodel-graphs.json") <<
        R"({"ads":{},"locomotion":{"bandit":"aim-viewmodel/paper.loco"}})";
    std::ofstream(graph.string() + ".bin", std::ios::binary).close();
    // Installed assets have a full Bandit equip that this one bone rig cannot play.
    std::ofstream(graph.parent_path() / "bandit.equip.json") << "{}";
    std::ofstream(graph.parent_path() / "bandit.equip.bin", std::ios::binary).close();
    const auto materials = nlohmann::json::array({
        {{"name", "paper"}, {"unlitColor", {.2f, .3f, .4f}}}
    });

    for (const auto* id : {"bandit", "paper-bandit", "paper-bandit-blue"}) {
        CAPTURE(id);
        const auto pack = write_viewmodel_test_pack(root, id, materials);
        std::ofstream(graph.string() + ".json") << R"({"slots":{},"clips":{}})";
        CHECK_NOTHROW(av::Viewmodel(gpu.Get(), pack, root, id));
        // An invalid graph proves which route was read without relying on external assets.
        std::ofstream(graph.string() + ".json") << "{";
        CHECK_THROWS_AS(av::Viewmodel(gpu.Get(), pack, root, id), nlohmann::json::parse_error);
    }
    std::filesystem::remove_all(root);
}

TEST_CASE("optional gun buddy selections preserve weapon rendering")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));
    const auto dir = std::filesystem::path(AV_TEST_SCRATCH) /
        ("buddy-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto buddy_dir = dir / "buddies";
    std::filesystem::create_directories(dir / "viewmodels");
    std::filesystem::create_directories(buddy_dir);
    const nlohmann::json materials = nlohmann::json::array({
        {{"name", "solid"}, {"unlitColor", {.08f, .35f, .42f}}, {"doubleSided", false}}
    });
    const auto path = write_viewmodel_test_pack(dir / "viewmodels", "buddy-test", materials, true);
    const auto quad = viewmodel_test_quad(20.f, -30.f);
    const nlohmann::json buddy = {
        {"mesh", {{"verts", 4}, {"tris", 2}}},
        {"skeleton", {{"names", {"Root", "Ring"}}, {"parents", {-1, 0}},
                      {"t", {0, 0, 0, 0, 0, 0}}, {"q", {0, 0, 0, 1, 0, 0, 0, 1}}}},
        {"offsets", {{"mesh.mesh", {0, quad.size()}}}},
    };
    const nlohmann::json table{
        {"limits", {{"swingDegrees", 80}, {"twistDegrees", 85}, {"angularDamping", 10},
                    {"centerMetres", .025}, {"inertiaPerMass", {{.001, 0, 0}, {0, .001, 0}, {0, 0, .001}}}}},
        {"skins", {{"buddy-test", {{"mesh", "fixture"}, {"parent", "Root"}, {"position", {0, 0, 0}},
                                   {"rotation", {0, 0, 0, 1}}, {"scale", {1, 1, 1}}, {"materials", materials}}}}},
        {"charms", {{"immortal", {{"mesh", "fixture"}, {"materials", materials}}},
                    {"radiant", {{"mesh", "missing"}, {"materials", materials}}},
                    {"aimval", {{"mesh", "fixture"}, {"materials", materials}}},
                    {"riot-fist", {{"mesh", "fixture"}, {"materials", materials}}}}},
    };
    std::ofstream(buddy_dir / "mounts.json") << table;
    std::ofstream(buddy_dir / "fixture.json") << buddy;
    std::ofstream(buddy_dir / "fixture.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(quad.data()), quad.size());
    RestoreEnvironment saved_assets("AIMVAL_ASSETS");
    REQUIRE(_putenv_s("AIMVAL_ASSETS", dir.string().c_str()) == 0);
    av::Viewmodel model(gpu.Get(), path, AV_TEST_SOURCE_ROOT, "buddy-test");
    av::ViewmodelInput input;
    model.prepare(input);
    const auto baseline = draw_viewmodel_center(gpu.Get(), context.Get(), model, input);
    CHECK((baseline[0] + baseline[1] + baseline[2]) > 0);
    for (const char* selection : {"../radiant", "invalid", "radiant", "none", ""}) {
        INFO(selection);
        input.gun_buddy = selection;
        CHECK_NOTHROW(model.prepare(input));
        CHECK(draw_viewmodel_center(gpu.Get(), context.Get(), model, input) == baseline);
    }
    D3D11_QUERY_DESC query_desc{D3D11_QUERY_PIPELINE_STATISTICS, 0};
    Microsoft::WRL::ComPtr<ID3D11Query> query;
    REQUIRE(SUCCEEDED(gpu->CreateQuery(&query_desc, &query)));
    auto primitives = [&](const char* selection) {
        input.gun_buddy = selection;
        model.prepare(input);
        context->Begin(query.Get());
        draw_viewmodel_center(gpu.Get(), context.Get(), model, input);
        context->End(query.Get());
        context->Flush();
        D3D11_QUERY_DATA_PIPELINE_STATISTICS stats{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        HRESULT result;
        do { result = context->GetData(query.Get(), &stats, sizeof(stats), 0); }
        while (result == S_FALSE && std::chrono::steady_clock::now() < deadline);
        CHECK(result == S_OK);
        return stats.IAPrimitives;
    };
    const auto baseline_primitives = primitives("none");
    CHECK(primitives("immortal") > baseline_primitives);
    CHECK(primitives("aimval") > baseline_primitives);
    CHECK(primitives("riot-fist") == baseline_primitives);
    CHECK(primitives("radiant") == baseline_primitives);
    CHECK(primitives("none") == baseline_primitives);
    CHECK(draw_viewmodel_center(gpu.Get(), context.Get(), model, input) == baseline);
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}


TEST_CASE("Parity viewmodel packs load and render without error")
{
    const std::filesystem::path source = AV_TEST_SOURCE_ROOT;
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &ctx)));

    D3D11_TEXTURE2D_DESC rt_desc{};
    rt_desc.Width = 64;
    rt_desc.Height = 64;
    rt_desc.MipLevels = 1;
    rt_desc.ArraySize = 1;
    rt_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rt_desc.SampleDesc.Count = 1;
    rt_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> rt;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&rt_desc, nullptr, &rt)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(rt.Get(), nullptr, &rtv)));

    for (const char* id : {
             "bandit", "warden", "headhunter", "rogue-vandal", "solarstride-vandal-blue",
             "vct-2025-vandal", "champions-vandal-mvp", "champions-2024-blade",
             "vct-2026-sigil-americas-mvp", "evori-vandal-pink", "recon-phantom",
             "gaia-vandal-blue", "mystbloom-phantom", "soulstrife", "prime-kunai",
             "phaseguard-splitter"}) {
        const auto path = source / "content/viewmodels" / (std::string(id) + ".pack");
        if (!std::filesystem::is_regular_file(path)) continue;
        av::Viewmodel vm(gpu.Get(), path, source, id);
        av::ViewmodelInput in;
        in.seconds = 0.5f;
        in.ads = 0.8f;
        in.equip_seconds = 0.4f;
        in.inspect_seconds = 0.5f;
        in.fire_seconds = 0.1f;
        vm.prepare(in);
        vm.draw(ctx.Get(), rtv.Get(), 64, 64, in);
        CHECK(vm.muzzle_view_position().has_value() == (std::string_view(id) != "champions-2024-blade" &&
              std::string_view(id) != "vct-2026-sigil-americas-mvp" &&
              std::string_view(id) != "soulstrife" && std::string_view(id) != "prime-kunai" &&
              std::string_view(id) != "phaseguard-splitter"));
    }
}

namespace {
std::filesystem::path write_pin_scale_test_pack(const std::filesystem::path& dir, bool looping_idle = false)
{
    const auto gun_mesh = viewmodel_test_quad(50.f, -50.f);
    const auto arms_mesh = viewmodel_test_quad(50.f, -100.f);
    const auto floats = [](std::initializer_list<float> values) {
        std::vector<std::byte> bytes(values.size() * sizeof(float));
        std::memcpy(bytes.data(), values.begin(), bytes.size());
        return bytes;
    };
    const auto arms_idle = floats({0, 0, 0, 0, 0, 0, 1});
    const auto gun_idle = floats({
        0, 0, 0, 0, 0, 0, 1,
        5, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 0, 0, 0, 1,
        looping_idle ? 25.f : 5.f, 0, 0, 0, 0, 0, 1,
    });
    const auto gun_fire = floats({
        0, 0, 0, 0, 0, 0, 1,
        5, 0, 0, 0, 0, 0, 1,
        0, 0, 100, 0, 0, 0, 1,
        55, 0, 0, 0, 0, 0, 1,
    });
    std::vector<std::byte> bin;
    nlohmann::json offsets = nlohmann::json::object();
    const auto append = [&](const char* name, const std::vector<std::byte>& bytes) {
        offsets[name] = {bin.size(), bytes.size()};
        bin.insert(bin.end(), bytes.begin(), bytes.end());
    };
    append("gun.mesh", gun_mesh);
    append("arms.mesh", arms_mesh);
    append("armsIdle.anim", arms_idle);
    append("gunIdle.anim", gun_idle);
    append("gunFire.anim", gun_fire);
    if (looping_idle) {
        append("gunReload.anim", gun_fire);
        append("armsInspect.anim", arms_idle);
        append("gunInspect.anim", gun_fire);
    }
    const nlohmann::json materials = nlohmann::json::array({
        {{"name", "matte"}, {"baseColorTexture", false}, {"normalTexture", false},
         {"ormTexture", false}, {"baseColorFactor", {1, 1, 1, 1}},
         {"roughness", 1}, {"metalness", 0}}
    });
    nlohmann::json manifest = {
        {"toViewQuat", {0.0, 0.0, 0.0, 1.0}},
        {"camera", {0.0, 0.0, 0.0}},
        {"attach", {{"bone", "MasterWeapon"}, {"q", {0.0, 0.0, 0.0, 1.0}}}},
        {"gun", {
            {"verts", 4}, {"tris", 2},
            {"skeleton", {
                {"names", {"Root", "Mag_Rotator", "Muzzle"}},
                {"parents", {-1, -1, -1}},
                {"t", {0, 0, 0, 5, 0, 0, 0, 0, 0}},
                {"q", {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1}}}}
        }},
        {"arms", {
            {"verts", 4}, {"tris", 2},
            {"skeleton", {{"names", {"MasterWeapon"}}, {"parents", {-1}},
                          {"t", {0, 0, 0}}, {"q", {0, 0, 0, 1}}}}
        }},
        {"anims", {
            {"armsIdle", {{"frames", 1}, {"duration", 0.1f}, {"bones", {0}}}},
            {"gunIdle", {{"frames", 2}, {"duration", 0.1f}, {"bones", {0, 1}}}},
            {"gunFire", {{"frames", 2}, {"duration", 0.2f}, {"bones", {0, 1}}}}
        }},
        {"gunIdlePins", {"Mag_Rotator"}},
        {"scaleFireToInterval", true},
        {"skinMaterials", materials},
        {"offsets", offsets}
    };
    if (looping_idle) {
        auto& anims = manifest["anims"];
        anims["gunIdle"]["keepDuringActions"] = {"Mag_Rotator"};
        anims["gunReload"] = anims["gunFire"];
        anims["gunInspect"] = anims["gunFire"];
        anims["armsInspect"] = anims["armsIdle"];
        anims["armsInspect"]["duration"] = .4f;
        anims["gunInspect"]["duration"] = .4f;
    }
    const auto text = manifest.dump();
    av::assets::Pack pack;
    pack.blobs.push_back({"aim-viewmodel/pin-scale.json",
        {reinterpret_cast<const std::byte*>(text.data()),
         reinterpret_cast<const std::byte*>(text.data() + text.size())}});
    pack.blobs.push_back({"aim-viewmodel/pin-scale.bin", std::move(bin)});
    const std::string equip = looping_idle
        ? R"({"gun":{"format":"trs32","frames":1,"duration":0.2,"bones":[0,1]},"offsets":{"gun.anim":[0,80]}})"
        : R"({"gun":{"format":"trs32","frames":1,"duration":0.2,"bones":[0]},"offsets":{"gun.anim":[0,40]}})";
    pack.blobs.push_back({"aim-viewmodel/pin-scale.equip.json",
        {reinterpret_cast<const std::byte*>(equip.data()),
         reinterpret_cast<const std::byte*>(equip.data() + equip.size())}});
    pack.blobs.push_back({"aim-viewmodel/pin-scale.equip.bin", looping_idle
        ? floats({0, 0, 20, 0, 0, 0, 1, 1, 1, 1, 55, 0, 0, 0, 0, 0, 1, 1, 1, 1})
        : floats({0, 0, 20, 0, 0, 0, 1, 1, 1, 1})});
    const auto path = dir / "pin-scale.pack";
    av::assets::write_pack(path, pack);
    return path;
}

std::vector<std::uint8_t> render_viewmodel_pixels(ID3D11Device* gpu, ID3D11DeviceContext* context,
                                                  av::Viewmodel& model, const av::ViewmodelInput& input)
{
    constexpr unsigned size = 64;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(texture.Get(), nullptr, &rtv)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &staging)));
    const float clear[4]{0, 0, 0, 0};
    context->ClearRenderTargetView(rtv.Get(), clear);
    model.draw(context, rtv.Get(), size, size, input);
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    std::vector<std::uint8_t> pixels(size * size * 4);
    for (unsigned y = 0; y < size; ++y) {
        std::memcpy(pixels.data() + y * size * 4,
                    static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch,
                    size * 4);
    }
    context->Unmap(staging.Get(), 0);
    return pixels;
}
}

TEST_CASE("viewmodel equip keeps the final gun pose continuous into idle")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::path(AV_TEST_SCRATCH) / ("equip-handoff-" + std::to_string(suffix));
    std::filesystem::create_directories(dir);
    av::Viewmodel model(gpu.Get(), write_pin_scale_test_pack(dir), AV_TEST_SOURCE_ROOT, "pin-scale");

    av::ViewmodelInput in;
    in.native_graph_frame = true;
    in.moving = 1.f;
    model.prepare(in);
    const auto idle = model.gun_bone_view_position("Root");
    REQUIRE(idle);
    in.seconds = 1.f;
    in.equip_seconds = .199f;
    model.prepare(in);
    const auto drawn = model.gun_bone_view_position("Root");
    REQUIRE(drawn);
    REQUIRE(std::abs((*drawn)[2] - (*idle)[2]) > .1f);

    in.equip_seconds = .2f;
    model.prepare(in);
    CHECK(model.gun_bone_view_position("Root") == drawn);
    in.seconds += .06f;
    in.equip_seconds += .06f;
    model.prepare(in);
    const auto halfway = model.gun_bone_view_position("Root");
    REQUIRE(halfway);
    CHECK((*halfway)[2] == doctest::Approx(((*drawn)[2] + (*idle)[2]) * .5f));
    in.seconds += .07f;
    in.equip_seconds += .07f;
    model.prepare(in);
    CHECK(model.gun_bone_view_position("Root") == idle);
}

TEST_CASE("viewmodel loops opted-in gun idle bones during actions")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::path(AV_TEST_SCRATCH) /
        ("looping-idle-test-" + std::to_string(suffix));
    std::filesystem::create_directories(dir);
    const auto path = write_pin_scale_test_pack(dir, true);
    av::Viewmodel model(gpu.Get(), path, AV_TEST_SOURCE_ROOT, "pin-scale");

    av::ViewmodelInput input;
    SUBCASE("idle") {}
    SUBCASE("movement") { input.moving = 1.f; }
    SUBCASE("ADS") { input.ads = 1.f; }
    SUBCASE("equip") { input.equip_seconds = .05f; }
    SUBCASE("inspect") { input.inspect_seconds = .15f; }
    SUBCASE("fire") { input.fire_seconds = .15f; }
    SUBCASE("reload") { input.reload_seconds = .15f; }

    const auto distance = [&](float time) {
        input.seconds = time;
        model.prepare(input);
        const auto rotor = model.gun_bone_view_position("Mag_Rotator");
        const auto muzzle = model.gun_bone_view_position("Muzzle");
        REQUIRE(rotor.has_value());
        REQUIRE(muzzle.has_value());
        return std::hypot((*rotor)[0] - (*muzzle)[0], (*rotor)[1] - (*muzzle)[1],
                          (*rotor)[2] - (*muzzle)[2]);
    };
    const float start = distance(0.f);
    CHECK(distance(.05f) > start * 1.5f);
    CHECK(distance(.1f) == doctest::Approx(start));
}

TEST_CASE("viewmodel gunIdlePins keeps pinned bones idle and scaleFireToInterval scales fire time")
{
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::path(AV_TEST_SCRATCH) /
        ("pin-scale-test-" + std::to_string(suffix));
    std::filesystem::create_directories(dir);
    const auto path = write_pin_scale_test_pack(dir);
    av::Viewmodel model(gpu.Get(), path, AV_TEST_SOURCE_ROOT, "pin-scale");

    av::ViewmodelInput idle;
    idle.seconds = 0.f;
    model.prepare(idle);
    const auto idle_mag = model.gun_bone_view_position("Mag_Rotator");
    const auto idle_root = model.gun_bone_view_position("Root");
    REQUIRE(idle_mag.has_value());
    REQUIRE(idle_root.has_value());

    av::ViewmodelInput fire;
    fire.seconds = 0.f;
    fire.fire_seconds = 0.03f;
    fire.fire_interval_seconds = 0.06f;
    model.prepare(fire);
    const auto fire_mag = model.gun_bone_view_position("Mag_Rotator");
    const auto fire_root = model.gun_bone_view_position("Root");
    REQUIRE(fire_mag.has_value());
    REQUIRE(fire_root.has_value());
    // gunIdle frame zero holds Mag_Rotator even though gunFire moves it.
    CHECK(*fire_mag == *idle_mag);
    // The scaled fire clip is half way through its 0.2 s length at 0.03 s of a 0.06 s interval.
    CHECK(std::abs((*fire_root)[2] - (*idle_root)[2]) > 0.1f);

    av::ViewmodelInput reference = fire;
    reference.fire_seconds = 0.1f;
    reference.fire_interval_seconds = 0.2f;
    model.prepare(reference);
    const auto reference_root = model.gun_bone_view_position("Root");
    REQUIRE(reference_root.has_value());
    for (int axis = 0; axis < 3; ++axis) {
        CHECK((*reference_root)[axis] == doctest::Approx((*fire_root)[axis]));
    }

    av::ViewmodelInput raw = fire;
    raw.fire_interval_seconds = 0.2f;
    model.prepare(raw);
    const auto raw_root = model.gun_bone_view_position("Root");
    REQUIRE(raw_root.has_value());
    CHECK(std::abs((*raw_root)[2] - (*idle_root)[2]) <
          std::abs((*fire_root)[2] - (*idle_root)[2]) * 0.5f);

    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

TEST_CASE("Odin magazine stays pinned to its idle pose while the gun fires")
{
    const auto source = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto path = source / "content/viewmodels/odin.pack";
    if (!std::filesystem::is_regular_file(path)) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    av::Viewmodel odin(gpu.Get(), path, source, "odin");
    av::ViewmodelInput idle;
    idle.seconds = 0.f;
    odin.prepare(idle);
    const auto idle_mag = odin.gun_bone_view_position("Mag_Rotator");
    const auto idle_muzzle = odin.gun_bone_view_position("Muzzle");
    REQUIRE(idle_mag.has_value());
    REQUIRE(idle_muzzle.has_value());

    av::ViewmodelInput fire;
    fire.seconds = 0.f;
    fire.fire_seconds = 0.04f;
    fire.fire_interval_seconds = 1.f / 12.f;
    fire.native_graph_frame = true;
    odin.prepare(fire);
    const auto fire_mag = odin.gun_bone_view_position("Mag_Rotator");
    const auto fire_muzzle = odin.gun_bone_view_position("Muzzle");
    REQUIRE(fire_mag.has_value());
    REQUIRE(fire_muzzle.has_value());
    // Root recoil moves the whole gun; the pinned mag and muzzle keep their idle offset.
    for (int axis = 0; axis < 3; ++axis) {
        CHECK((*fire_mag)[axis] - (*fire_muzzle)[axis] ==
              doctest::Approx((*idle_mag)[axis] - (*idle_muzzle)[axis]).epsilon(0.001));
    }
}

TEST_CASE("lens holo reticle loads for Prime, Rogue, Evori, Oni and Champions sights")
{
    using Device = av::sight::Device;
    CHECK(av::sight::lens_holo_reticle(Device::red_dot));
    CHECK(av::sight::lens_holo_reticle(Device::prime));
    CHECK(av::sight::lens_holo_reticle(Device::rogue));
    CHECK(av::sight::lens_holo_reticle(Device::evori));
    CHECK(av::sight::lens_holo_reticle(Device::oni));
    CHECK(av::sight::lens_holo_reticle(Device::champions));
    CHECK_FALSE(av::sight::lens_holo_reticle(Device::gaia));
    CHECK_FALSE(av::sight::lens_holo_reticle(Device::kuronami));
    CHECK_FALSE(av::sight::lens_holo_reticle(Device::primordium));
    CHECK_FALSE(av::sight::lens_holo_reticle(Device::mystbloom));
    CHECK_FALSE(av::sight::lens_holo_reticle(Device::none));

    const auto source = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    struct Case {
        const char* id;
        const char* device;
        const char* sight_pack;
    };
    constexpr Case cases[] = {
        {"prime-vandal", "prime", "prime-reflex-standard"},
        {"rogue-vandal", "rogue", "rogue-reflex-standard"},
        {"evori-vandal-pink", "evori", "evori-reflex-pink"},
        {"oni-phantom", "oni", "oni-reflex"},
        {"champions-vandal", "champions", "champions-2021-reflex"},
    };
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    bool any = false;
    for (const auto& entry : cases) {
        const auto model_pack = source / "content/viewmodels" / (std::string(entry.id) + ".pack");
        const auto sight_pack = source / "content/sights" / (std::string(entry.sight_pack) + ".pack");
        if (!std::filesystem::is_regular_file(model_pack) ||
            !std::filesystem::is_regular_file(sight_pack)) {
            continue;
        }
        any = true;
        CAPTURE(entry.id);
        if (!gpu) {
            REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
        }
        av::Viewmodel model(gpu.Get(), model_pack, source, entry.id);
        const auto info = model.sight_info();
        REQUIRE(info.has_value());
        CHECK(info->device == entry.device);
        CHECK(info->visible);
        CHECK(info->reticle);
        av::ViewmodelInput ads;
        ads.seconds = 0.4f;
        ads.ads = 1.f;
        model.prepare(ads);
        const auto open = model.sight_info();
        REQUIRE(open.has_value());
        CHECK(open->reticle);
    }
    if (!any) {
        MESSAGE("Lens reticle checks require the local viewmodel and sight packs");
    }
}

TEST_CASE("Frenzy pack resolves through the content fallback and renders")
{
    const auto source = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto pack = source / "content/viewmodels/frenzy.pack";
    if (!std::filesystem::is_regular_file(pack)) {
        MESSAGE("Frenzy pack is not available");
        return;
    }
    RestoreEnvironment saved_root("AIMVAL_PACK_ROOT");
    RestoreEnvironment saved_content("AIMVAL_CONTENT");
    saved_root.clear();
    saved_content.clear();
    const auto resolved = aimval::viewmodel_pack(source, L"frenzy");
    CHECK(std::filesystem::equivalent(resolved, pack));

    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));
    av::Viewmodel model(gpu.Get(), resolved, source, "frenzy");
    av::ViewmodelInput input;
    input.native_graph_frame = true;
    input.seconds = 0.2f;
    model.prepare(input);
    REQUIRE(model.muzzle_view_position().has_value());
    const auto pixels = render_viewmodel_pixels(gpu.Get(), context.Get(), model, input);
    std::uint64_t lit = 0;
    for (std::size_t i = 0; i + 2 < pixels.size(); i += 4) {
        lit += pixels[i] + pixels[i + 1] + pixels[i + 2];
    }
    CHECK(lit > 0);

    const auto absent = aimval::select_drill_skin(source, L"no_such_gun", L"");
    CHECK(absent.pack.empty());
}


TEST_CASE("Tour de Force ADS draws the amber scope overlay")
{
    const auto source = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));
    av::Crosshair hud(gpu.Get(), source, true);
    constexpr unsigned size = 64;
    D3D11_TEXTURE2D_DESC desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(texture.Get(), nullptr, &rtv)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &staging)));
    const float clear[4]{0, 0, 0, 0};
    context->ClearRenderTargetView(rtv.Get(), clear);
    av::CrosshairInput input;
    input.scope = 1.f;
    input.ads = true;
    input.tourdeforce_scope = true;
    const nlohmann::json profile = {
        {"advancedOptions", true}, {"sniperCenterDot", false}
    };
    hud.draw(context.Get(), rtv.Get(), size, size, profile, input);
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto* row = static_cast<const std::uint8_t*>(mapped.pData) +
        (size / 2) * mapped.RowPitch;
    const std::array<int, 3> center{row[(size / 2) * 4], row[(size / 2) * 4 + 1],
                                    row[(size / 2) * 4 + 2]};
    context->Unmap(staging.Get(), 0);
    CHECK(center[0] > 80);
    CHECK(center[0] > center[2]);
    CHECK(center[1] > center[2]);
}

TEST_CASE("viewmodel mesh palettes are reused only until another palette is written")
{
    using av::vm::MeshPaletteKind;
    using av::vm::MeshPaletteState;
    MeshPaletteState state;
    CHECK(state.needs_upload(MeshPaletteKind::arms));
    CHECK_FALSE(state.needs_upload(MeshPaletteKind::arms));
    CHECK(state.needs_upload(MeshPaletteKind::custom_arms));
    CHECK(state.needs_upload(MeshPaletteKind::gun));
    CHECK_FALSE(state.needs_upload(MeshPaletteKind::gun));
    CHECK(state.needs_upload(MeshPaletteKind::spare_magazine));
    CHECK(state.needs_upload(MeshPaletteKind::gun)); // A normal grip after the override.
    CHECK_FALSE(state.needs_upload(MeshPaletteKind::gun));
    state.invalidate(); // Ability prop (or other shared buffer work).
    CHECK(state.needs_upload(MeshPaletteKind::gun));
    MeshPaletteState next_frame;
    CHECK(next_frame.needs_upload(MeshPaletteKind::gun));
}

TEST_CASE("zoom transitions start on each flip and additive fire keeps the aimed pose")
{
    av::vm::ZoomTransition zoom;
    zoom.update(0.f, 0.f);
    CHECK(zoom.started < 0.f);
    zoom.update(.3f, .1f);
    CHECK(zoom.zoomed);
    CHECK(zoom.started == doctest::Approx(.1f));
    zoom.update(1.f, .2f);
    CHECK(zoom.started == doctest::Approx(.1f));
    zoom.update(.7f, .5f);
    CHECK_FALSE(zoom.zoomed);
    CHECK(zoom.started == doctest::Approx(.5f));
    zoom.update(1.f, 0.f); // A rewound clock (replay seek) is a settled state, not a transition.
    CHECK(zoom.started < 0.f);

    av::vm::Pose aimed(1), idle(1), fire(1);
    aimed[0].position = {5, 0, 0};
    idle[0].position = {1, 0, 0};
    fire[0].position = {1, 2, 0};
    av::vm::add_fire_delta(aimed, idle, fire);
    CHECK(aimed[0].position.x == doctest::Approx(5.f));
    CHECK(aimed[0].position.y == doctest::Approx(2.f));
}

TEST_CASE("every zoomable gun resolves its aimed pose, fire clip, zoom in and zoom out")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    if (!std::filesystem::is_regular_file(root / "content/viewmodels/viewmodel.pack")) return;
    const auto rules = av::sim::WeaponRules::load(
        root / "data/rulesets/upstream-weapons.json", root / "data/rulesets/upstream.json");
    std::ifstream registry(root / "data/rulesets/upstream-weapons.json");
    const auto weapons = nlohmann::json::parse(registry).at("weapons");
    const auto layers = av::FileLayers::from_content(root);
    int guns = 0;
    for (const auto& entry : weapons) {
        const auto id = entry.at("id").get<std::string>();
        const auto& weapon = rules.weapon(id);
        if (weapon.levels.empty()) continue;
        ++guns;
        CAPTURE(id);
        const auto stem = id == "vandal" ? std::string("viewmodel") : id;
        const auto pack = av::assets::read_pack(root / "content/viewmodels" / (stem + ".pack"));
        const auto blob = std::ranges::find(pack.blobs, "aim-viewmodel/" + stem + ".json",
                                            &av::assets::PackedBlob::name);
        REQUIRE(blob != pack.blobs.end());
        auto anims = nlohmann::json::parse(blob->bytes.begin(), blob->bytes.end()).at("anims");
        if (const auto extra = layers.resolve("aim-viewmodel/" + stem + ".zoom.json")) {
            std::ifstream stream(*extra);
            anims.update(nlohmann::json::parse(stream).at("anims"));
        }
        const auto source = [&](const char* key) {
            return anims.contains(key) ? anims.at(key).value("source", std::string{}) : std::string{};
        };
        const auto pose = source("armsAds");
        const auto fire = anims.contains("armsAdsFire") ? source("armsAdsFire") : source("armsFire");
        const auto zoom_in = source("armsAdsIn");
        const auto zoom_out = source("armsAdsOut");
        CHECK_FALSE(pose.empty());
        CHECK_FALSE(fire.empty());
        // The game authors zoom montages for these only; every other gun blends on its zoom curve.
        CHECK(zoom_in.empty() != (id == "odin" || id == "headhunter" || id == "tourdeforce"));
        CHECK(zoom_out.empty() != (id == "headhunter" || id == "tourdeforce"));
        CHECK(weapon.zoomInSeconds > 0);
        // The game's release curve has coincident keys on the snipers, so their zoom out is instant.
        const bool instant_release = id == "operator" || id == "warden" || id == "marshal" ||
            id == "outlaw" || id == "tourdeforce";
        CHECK((weapon.zoomOutSeconds == 0) == instant_release);
        MESSAGE(id << ": aimed " << pose << ", fire " << fire
                   << ", in " << (zoom_in.empty() ? "zoom curve" : zoom_in)
                   << ", out " << (zoom_out.empty() ? "zoom curve" : zoom_out));
    }
    CHECK(guns == 14);
}

TEST_CASE("a shot while aimed still moves the arms on guns without an animation graph")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, nullptr)));
    for (const std::string id : {"warden", "operator", "marshal", "outlaw", "headhunter", "tourdeforce"}) {
        const auto path = root / "content/viewmodels" / (id + ".pack");
        if (!std::filesystem::is_regular_file(path)) continue;
        CAPTURE(id);
        const auto muzzle = [&](float fire) {
            av::Viewmodel model(gpu.Get(), path, root, id);
            av::ViewmodelInput in;
            in.native_graph_frame = true;
            in.capture_legacy_ads = true; // Leaves out the procedural kick: the clips alone must move.
            in.seconds = 5.f;
            in.ads = 1.f;
            in.fire_seconds = fire;
            model.prepare(in);
            return model.muzzle_view_position();
        };
        const auto still = muzzle(-1.f);
        const auto shot = muzzle(.08f);
        REQUIRE(still);
        REQUIRE(shot);
        float moved = 0.f;
        for (int axis = 0; axis < 3; ++axis) moved += std::abs((*shot)[axis] - (*still)[axis]);
        // The game's Headhunter ADS_Fire moves no arm bone: its kick is the gun clip and the punch.
        if (id == "headhunter") CHECK(moved < 1e-5f);
        else CHECK(moved > 1e-3f);
    }
}


// The sight's distance from the camera is the aimed arm pose. The game blueprints name one clip per gun
// (IdleBaseAnimSlot1P LoadedAltModeAsset); a made-up pose once sat the Bulldog 19% too small.
TEST_CASE("every aimable gun holds the aimed pose its game blueprint names")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const auto models = av::pack_root(root) / "viewmodels";
    if (!std::filesystem::is_regular_file(models / "viewmodel.pack")) return;
    struct Pose { std::string source; std::vector<std::array<float, 7>> bones; };
    const auto aimed = [&](const std::string& stem) {
        const auto pack = av::assets::read_pack(models / (stem + ".pack"));
        const auto blob = [&](const std::string& name) -> const auto& {
            const auto found = std::ranges::find(pack.blobs, name, &av::assets::PackedBlob::name);
            REQUIRE(found != pack.blobs.end());
            return found->bytes;
        };
        const auto& text = blob("aim-viewmodel/" + stem + ".json");
        const auto manifest = nlohmann::json::parse(text.begin(), text.end());
        const auto& spec = manifest.at("anims").at("armsAds");
        const std::size_t stride = spec.value("format", "") == "trs32" ? 40 : 28;
        const auto offset = manifest.at("offsets").at("armsAds.anim").at(0).get<std::size_t>();
        const auto& bytes = blob("aim-viewmodel/" + stem + ".bin");
        Pose pose{spec.value("source", ""), std::vector<std::array<float, 7>>(spec.at("bones").size())};
        REQUIRE(offset + pose.bones.size() * stride <= bytes.size());
        for (std::size_t i = 0; i < pose.bones.size(); ++i)
            std::memcpy(pose.bones[i].data(), bytes.data() + offset + i * stride, sizeof(pose.bones[i]));
        return pose;
    };
    const auto rifle = aimed("viewmodel");
    const std::string ak = "FP_Core_AK_S0_AltIdlePose";
    const std::map<std::string, std::string> clips{
        {"vandal", ak}, {"phantom", ak}, {"bulldog", ak}, {"guardian", ak}, {"warden", ak},
        {"marshal", ak}, {"spectre", ak}, {"stinger", ak}, {"ares", "FP_Core_LMG_S0_AltIdlePose"},
        {"odin", "FP_Core_HMG_S0_ADSIdlePose"}, {"operator", "FP_Core_Boltsniper_S0_AltIdlePose"},
        {"outlaw", "FP_Core_Doublesniper_S0_AltIdlePose"}};
    std::ifstream registry(root / "data/rulesets/upstream-weapons.json");
    int checked = 0;
    const auto weapons = nlohmann::json::parse(registry).at("weapons");
    const auto rules = av::sim::WeaponRules::load(
        root / "data/rulesets/upstream-weapons.json", root / "data/rulesets/upstream.json");
    std::vector<std::pair<std::string, std::string>> packs{
        {"oni-phantom", "phantom"}, {"prime-guardian", "guardian"}};
    for (const auto& entry : weapons) {
        const auto id = entry.at("id").get<std::string>();
        // The two Chamber guns aim with their own ability clips.
        if (rules.weapon(id).levels.empty() || id == "headhunter" || id == "tourdeforce") continue;
        REQUIRE(clips.contains(id));
        packs.emplace_back(id == "vandal" ? "viewmodel" : id, id);
    }
    for (const auto& [stem, gun] : packs) {
        if (!std::filesystem::is_regular_file(models / (stem + ".pack"))) continue;
        CAPTURE(stem);
        const auto pose = aimed(stem);
        CHECK(pose.source == clips.at(gun));
        ++checked;
        if (clips.at(gun) != ak) continue;
        REQUIRE(pose.bones.size() == rifle.bones.size());
        float worst = 0.f;
        for (std::size_t i = 0; i < pose.bones.size(); ++i)
            for (std::size_t j = 0; j < 7; ++j)
                worst = std::max(worst, std::abs(pose.bones[i][j] - rifle.bones[i][j]));
        CHECK(worst < 1e-4f);
    }
    MESSAGE("aimed poses checked: " << checked);
}

TEST_CASE("default guns with tritium sight dots draw them with their own material")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const auto models = av::pack_root(root) / "viewmodels";
    if (!std::filesystem::is_regular_file(models / "viewmodel.pack")) return;
    // Every 1P gun mesh with a Tritium_MI slot, less the Spectre whose second slot is a holo lens.
    for (const std::string id : {"odin", "ares", "phantom", "judge", "bucky", "frenzy", "classic", "ghost",
             "sheriff", "shorty", "bandit", "guardian", "outlaw", "marshal", "stinger", "warden"}) {
        if (!std::filesystem::is_regular_file(models / (id + ".pack"))) continue;
        CAPTURE(id);
        const auto pack = av::assets::read_pack(models / (id + ".pack"));
        const auto blob = std::ranges::find(pack.blobs, "aim-viewmodel/" + id + ".json",
                                            &av::assets::PackedBlob::name);
        REQUIRE(blob != pack.blobs.end());
        const auto manifest = nlohmann::json::parse(blob->bytes.begin(), blob->bytes.end());
        const auto groups = manifest.at("gun").value("groups", nlohmann::json::array());
        CHECK(std::ranges::any_of(groups, [](const auto& group) {
            return group.value("materialIndex", 0) == 1 && group.value("count", 0) > 0;
        }));
        const auto materials = manifest.value("skinMaterials", nlohmann::json::array());
        REQUIRE(materials.size() > 1);
        const auto glow = materials.at(1).value("emissiveFactor", std::vector<float>{0, 0, 0});
        CHECK((materials.at(1).contains("unlitColor") || glow.at(0) > 0));
    }
}

