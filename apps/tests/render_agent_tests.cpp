#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "agents/agent_data.hpp"
#include "net_client_fixture.hpp"
#include "agents/pose_preparation.hpp"
#include "av/render/render_mt/render_jobs.hpp"
#include <thread>
#include "agents/death_clips.hpp"
#include "agents/agent_renderer.hpp"
#include "../client/agent_death_presentation.hpp"
#include "agents/ground_shadows.hpp"
#include "agents/kayo_face.hpp"
#include "agents/kayo_tints.hpp"
#include "sources.hpp"
#include "vfx/corpse_puck.hpp"

#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/assets/pack.hpp"
#include "av/net/client_types.hpp"
#include "av/sim/drill_body.hpp"
#include "av/sim/movement.hpp"

#include <doctest/doctest.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <numbers>
#include <stdexcept>
#include <stb_image_write.h>
#include <wincrypt.h>
#include <wrl/client.h>

namespace {
using namespace av::agents;
using nlohmann::json;

constexpr int turn_parents[]{-1, 0, 1, 1, 1, 4};
constexpr unsigned turn_animated[]{1, 2, 3};
constexpr float quarter_turn = std::numbers::pi_v<float> / 2;
constexpr float fixture_start_degrees = 40.f;
constexpr float fixture_crouch_start_degrees = 30.f;
constexpr float fixture_rate = 2.5f;
constexpr float fixture_max_twist_degrees = 100.f;

Pose turn_fixture_pose(bool crouched = false)
{
    Pose pose;
    const float hip = crouched ? 52.f : 80.f;
    pose.joints[1].translation = {0, 0, hip};
    pose.joints[2].translation = {-17, 6, -hip};
    pose.joints[3].translation = {17, -6, -hip};
    pose.joints[4].translation = {3, 4, 22};
    pose.joints[5].translation = {9, 7, 28};
    pose.joints[4].rotation = glm::angleAxis(.2f, glm::vec3(0, 1, 0));
    return pose;
}

std::string turn_base64(std::span<const std::int16_t> data)
{
    const auto* bytes = reinterpret_cast<const BYTE*>(data.data());
    const auto length = static_cast<DWORD>(data.size_bytes());
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD size{};
    REQUIRE(CryptBinaryToStringA(bytes, length, flags, nullptr, &size));
    std::string encoded(size, '\0');
    REQUIRE(CryptBinaryToStringA(bytes, length, flags, encoded.data(), &size));
    encoded.resize(size);
    return encoded;
}

Locomotion turn_fixture(bool with_turns = true, const char* missing = nullptr)
{
    const auto clip = [](float angle, bool crouched = false) {
        const auto base = turn_fixture_pose(crouched);
        std::vector<std::int16_t> translations, rotations;
        constexpr unsigned intervals = 32;
        for (unsigned i = 0; i <= intervals; ++i) {
            const float phase = static_cast<float>(i) / intervals;
            const auto up = glm::vec3(0, 0, 1);
            for (unsigned bone : turn_animated) {
                auto p = base.joints[bone].translation;
                if (bone != 1 && angle != 0) {
                    // The two feet trade support halfway through this original test step.
                    const bool steps_first = (bone == 3) == (angle > 0);
                    const float progress = std::clamp(2 * phase - (steps_first ? 0.f : 1.f), 0.f, 1.f);
                    const auto landing = glm::angleAxis(-angle, up) * p;
                    p = glm::angleAxis(angle * phase, up) * glm::mix(p, landing, progress);
                    p.z += 8 * std::sin(std::numbers::pi_v<float> * progress);
                }
                for (unsigned axis = 0; axis < 3; ++axis) {
                    translations.push_back(static_cast<std::int16_t>(std::lround(p[axis] * 128)));
                }
                rotations.insert(rotations.end(), {0, 0, 0, 32767});
            }
        }
        return json{{"frames", intervals + 1}, {"length", 1}, {"t", turn_base64(translations)},
                    {"q", turn_base64(rotations)}};
    };
    const auto idle = clip(0);
    const json set{{"samples", {{{"clip", "idle"}, {"x", 0}, {"y", 0}}}}};
    json doc{{"legs", {{"slots", {0, 1, 2}}, {"tScale", 128}, {"clips", {{"idle", idle}}},
                       {"sets", {{"stand", set}, {"crouch", set}}}}}};
    if (with_turns) {
        const auto clips = [&](bool crouched) -> json {
            return {{"idle", clip(0, crouched)}, {"left45", clip(quarter_turn / 2, crouched)},
                    {"left90", clip(quarter_turn, crouched)}, {"right45", clip(-quarter_turn / 2, crouched)},
                    {"right90", clip(-quarter_turn, crouched)}};
        };
        doc["turns"] = {{"tScale", 128}, {"stand", clips(false)}, {"crouch", clips(true)},
                        {"startAngleDegrees", {{"stand", fixture_start_degrees}, {"crouch", fixture_crouch_start_degrees}}},
                        {"playRate", fixture_rate},
                        {"maxTwistDegrees", fixture_max_twist_degrees}};
        const std::string_view omitted = missing ? missing : "";
        if (omitted == "legacy") {
            doc["turns"]["startAngleDegrees"] = fixture_start_degrees;
        } else if (omitted == "stand" || omitted == "crouch") {
            doc["turns"]["startAngleDegrees"].erase(missing);
        } else if (missing) {
            doc["turns"].erase(missing);
        }
    }
    return Locomotion::load(doc, std::size(turn_animated));
}

auto turn_matrices(const Pose& pose, float yaw)
{
    std::array<glm::mat4, std::size(turn_parents)> out;
    const auto model = stage({}, yaw, 1, 0);
    for (unsigned i = 0; i < out.size(); ++i) {
        auto joint = glm::mat4_cast(pose.joints[i].rotation);
        joint[3] = glm::vec4(pose.joints[i].translation, 1);
        out[i] = (turn_parents[i] < 0 ? model : out[turn_parents[i]]) * joint;
    }
    return out;
}
}

TEST_CASE("Planted turns hold heading, finish steps, reverse, wrap and agree across frame rates")
{
    const auto nav = turn_fixture();
    const auto& settings = *nav.turn_settings();
    PlantedTurn turn;
    turn.reset(0);
    turn.update(.5f, .2, true, false, settings, 1, .075f);
    CHECK(turn.heading == 0);
    CHECK(turn.step.direction == 0);
    turn.update(1.f, .15, true, false, settings, 1, .075f);
    CHECK(turn.step.direction == 1);
    turn.update(-1.f, .004, true, false, settings, 1, .075f);
    CHECK(turn.step.direction == -1);
    CHECK(turn.outgoing.direction == 1);
    CHECK(turn.outgoing_weight == doctest::Approx(.648f));
    const float target = -1.f;
    turn.update(target, .25, true, false, settings, 1, .075f);
    turn.update(target, .25, true, false, settings, 1, .075f);
    CHECK(turn.heading == doctest::Approx(target));

    const float pi = std::numbers::pi_v<float>;
    turn.reset(pi - .2f);
    turn.update(-pi + .2f, .1, true, false, settings, 1, .075f);
    CHECK(turn.step.direction == 0);
    CHECK(turn.heading == doctest::Approx(pi - .2f));
    turn.update(-pi + .7f, .25, true, false, settings, 1, .075f);
    CHECK(turn.step.direction == 1);
    turn.update(-pi + .7f, .25, true, false, settings, 1, .075f);
    CHECK(turn.heading == doctest::Approx(-pi + .7f));

    const auto simulate = [&](int fps) {
        PlantedTurn turn;
        turn.reset(0);
        for (int i = 0; i < fps / 3; ++i) turn.update(quarter_turn, 1.0 / fps, true, false, settings, 1, .075f);
        return turn;
    };
    const auto slow = simulate(30);
    const auto fast = simulate(240);
    CHECK(slow.heading == doctest::Approx(fast.heading));
    CHECK(slow.step.phase == doctest::Approx(fast.step.phase));
    turn.update(.1f, .01, false, false, settings, 1, .075f);
    CHECK(turn.heading != doctest::Approx(.1f));
    turn.update(.1f, .075, false, false, settings, 1, .075f);
    CHECK(turn.heading == doctest::Approx(.1f));

    turn.reset(0);
    turn.update(2.6f, 0, true, false, settings, 1, .075f);
    CHECK(2.6f - turn.heading == doctest::Approx(settings.max_twist));
    CHECK(turn.step.angle == doctest::Approx(quarter_turn));
}

TEST_CASE("Planted turns land at the moving aim across yaw wrap")
{
    const auto nav = turn_fixture();
    for (const float direction : {-1.f, 1.f}) {
        for (const bool crouched : {false, true}) {
            PlantedTurn turn;
            turn.reset(direction * glm::radians(120.f));
            const auto settings = *nav.turn_settings();
            for (int frame = 1; frame <= 24; ++frame) {
                const float yaw = glm::radians(direction * (165.f + frame * 1.5f));
                turn.update(yaw, 1. / 60, true, crouched, settings, nav.turn_seconds(), .075f);
            }
            CHECK(turn.heading == doctest::Approx(direction * glm::radians(-159.f)));
        }
    }
}

TEST_CASE("Planted turn flicks across 180 degrees keep the active step direction")
{
    const auto nav = turn_fixture();
    REQUIRE(nav.turn_settings());
    const auto& settings = *nav.turn_settings();
    for (const int direction : {-1, 1}) {
        PlantedTurn before;
        before.reset(0);
        before.update(glm::radians(direction * 75.f), .125, true, false, settings, nav.turn_seconds(), .075f);
        REQUIRE(before.step.direction == direction);
        const float yaw = glm::radians(direction * -145.f);
        const float full_turn = 2 * std::numbers::pi_v<float>;
        REQUIRE(direction * (yaw - before.heading) + full_turn > std::numbers::pi_v<float>);
        auto expected = before;
        expected.update(yaw, .125, true, false, settings, nav.turn_seconds(), .075f);
        CHECK(expected.step.phase > before.step.phase);
        CHECK(expected.step.direction == direction);
        CHECK(expected.step.angle == before.step.angle);
        CHECK(expected.outgoing.direction == 0);
        CHECK(direction * std::remainder(expected.heading - before.heading, full_turn) > 0);
        for (const int fps : {32, 64, 128, 240}) {
            CAPTURE(fps);
            auto turn = before;
            for (int i = 0; i < fps / 8; ++i) {
                turn.update(yaw, 1.0 / fps, true, false, settings, nav.turn_seconds(), .075f);
                CHECK(turn.step.direction == direction);
            }
            CHECK(turn.heading == doctest::Approx(expected.heading));
            CHECK(turn.step.phase == doctest::Approx(expected.step.phase));
            CHECK(direction * std::remainder(turn.heading - yaw, full_turn) < 0);
        }
    }
}

TEST_CASE("Planted turns use each stance angle without interrupting a step on stance change")
{
    const auto nav = turn_fixture();
    REQUIRE(nav.turn_settings());
    const auto& settings = *nav.turn_settings();
    const float between = glm::radians(35.f);
    PlantedTurn turn;
    turn.reset(0);
    turn.update(between, .05, true, false, settings, 1, .075f);
    CHECK(turn.step.direction == 0);
    turn.update(between, .05, true, true, settings, 1, .075f);
    CHECK(turn.step.direction == 1);

    turn.reset(0);
    turn.update(quarter_turn, .2, true, false, settings, 1, .075f);
    const auto before = turn.step;
    // Changing stance at a held yaw lets the active clip reach its endpoint.
    turn.update(quarter_turn, .01, true, true, settings, 1, .075f);
    CHECK(turn.step.direction == before.direction);
    CHECK(turn.step.angle == before.angle);
    CHECK(turn.step.phase > before.phase);
    turn.update(quarter_turn, .3, true, true, settings, 1, .075f);
    CHECK(turn.step.direction == 0);

    // A held yaw across the old and new thresholds can now start a step.
    turn.reset(0);
    turn.update(between, .01, true, false, settings, 1, .075f);
    CHECK(turn.step.direction == 0);
    turn.update(between, .01, true, true, settings, 1, .075f);
    CHECK(turn.step.direction == 1);
}

TEST_CASE("Planted turn samples cross yaw wrap and retain the outgoing step on reversal")
{
    const auto nav = turn_fixture();
    const auto& settings = *nav.turn_settings();
    const float pi = std::numbers::pi_v<float>;
    PlantedTurn a;
    a.reset(pi - .1f);
    auto b = a;
    b.reset(-pi + .1f);
    CHECK(PlantedTurn::sample(a, b, .5f).heading == doctest::Approx(pi));

    a.reset(0);
    a.update(1.f, .15, true, false, settings, 1, .075f);
    b = a;
    b.update(-1.f, 1. / 128, true, false, settings, 1, .075f);
    const auto sample = PlantedTurn::sample(a, b, .5f);
    CHECK(sample.step.direction == -1);
    CHECK(sample.outgoing.direction == 1);
    CHECK(sample.step.phase == doctest::Approx(b.step.phase * .5f));
    CHECK(sample.outgoing_weight > b.outgoing_weight);
}

TEST_CASE("Planted turns preserve upper transforms and pin both support feet")
{
    const auto nav = turn_fixture();
    const auto& settings = *nav.turn_settings();
    constexpr unsigned frames = static_cast<unsigned>(240 / fixture_rate);
    for (const float yaw : {-quarter_turn, quarter_turn}) {
        const bool crouched = yaw < 0;
        const auto base = turn_fixture_pose(crouched);
        PlantedTurn turn;
        turn.reset(0);
        const auto before = turn_matrices(base, 0);
        const auto after = turn_matrices(base, yaw);
        float slip_cm = 0;
        for (unsigned frame = 0; frame <= frames; ++frame) {
            turn.update(yaw, frame == 0 ? 0 : 1.0 / 240, true, crouched, settings, nav.turn_seconds(), .075f);
            auto pose = base;
            nav.apply_turn(pose, turn_parents, turn_animated, turn, yaw, crouched ? 1.f : 0.f);
            const auto actual = turn_matrices(pose, yaw);
            for (unsigned bone : {4u, 5u}) {
                for (unsigned column = 0; column < 4; ++column) {
                    CHECK(glm::length(actual[bone][column] - after[bone][column]) < 1e-5f);
                }
            }
            const unsigned support = yaw > 0 ? 2 : 3;
            const bool first = frame < frames && turn.step.phase <= .5f;
            const auto foot = first ? support : 5 - support;
            const auto wanted = first ? before[foot][3] : after[foot][3];
            slip_cm = std::max(slip_cm, 100 * glm::length(actual[foot][3] - wanted));
        }
        MESSAGE("Right turn ", yaw < 0, ", support slip in cm ", slip_cm);
        CHECK(slip_cm <= 3);
    }

    const auto base = turn_fixture_pose();
    auto pose = base;
    PlantedTurn turn;
    turn.reset(0);
    turn.update(.5f, .25, true, false, settings, 1, .075f);
    nav.apply_turn(pose, turn_parents, turn_animated, turn, .5f, 0);
    const auto rotated = turn_matrices(pose, .5f);
    const auto initial = turn_matrices(base, 0);
    for (unsigned foot : {2u, 3u}) CHECK(glm::length(rotated[foot][3] - initial[foot][3]) < 1e-5f);

    pose = base;
    turn.update(quarter_turn, .25, true, false, settings, 1, .075f);
    for (const auto missing : {static_cast<const char*>(nullptr), "startAngleDegrees", "stand", "crouch", "legacy",
                              "playRate", "maxTwistDegrees"}) {
        const auto disabled = turn_fixture(missing != nullptr, missing);
        CHECK_FALSE(disabled.turn_settings().has_value());
        disabled.apply_turn(pose, turn_parents, turn_animated, turn, quarter_turn, 0);
        CHECK(turn_matrices(pose, quarter_turn) == turn_matrices(base, quarter_turn));
    }
}

TEST_CASE("Agent navigation leaves constant clips out of the gait clock")
{
    const auto load = [](std::span<const std::int16_t> translations, double length) {
        std::vector<std::int16_t> rotations;
        const auto frames = translations.size() / 3;
        for (std::size_t i = 0; i < frames; ++i) {
            rotations.insert(rotations.end(), {0, 0, 0, static_cast<std::int16_t>(i % 2 ? -32767 : 32767)});
        }
        const json clip{{"frames", frames}, {"length", length},
                        {"t", turn_base64(translations)}, {"q", turn_base64(rotations)}};
        const json set{{"samples", {{{"clip", "sample"}, {"x", 0}, {"y", 0}, {"rate", 2}}}}};
        return Locomotion::load(json{{"legs", {{"slots", {0}}, {"clips", {{"sample", clip}}},
                                              {"sets", {{"stand", set}, {"crouch", set}}}}}}, 1);
    };
    constexpr std::int16_t constant[]{0, 0, 5, 0, 0, 5, 0, 0, 5};
    for (const std::size_t frames : {1u, 2u, 3u}) {
        CAPTURE(frames);
        const auto nav = load(std::span(constant).first(3 * frames), frames == 1 ? 0. : .5);
        const auto weights = nav.set_weights(Locomotion::Layer::legs, false, {});
        REQUIRE(weights.size() == 1);
        CHECK(nav.cycle_rate(Locomotion::Layer::legs, weights) == 0);
        Pose pose;
        constexpr unsigned bones[]{0};
        nav.apply(Locomotion::Layer::legs, pose, bones, weights, .75, 1);
        CHECK(pose.joints[0].translation.z == 5);
    }

    constexpr std::int16_t moving[]{0, 0, 5, 0, 0, 10, 0, 0, 5};
    const auto nav = load(moving, .5);
    const auto weights = nav.set_weights(Locomotion::Layer::legs, false, {});
    REQUIRE(weights.size() == 1);
    CHECK(nav.cycle_rate(Locomotion::Layer::legs, weights) == doctest::Approx(4.0));
}

TEST_CASE("Agent navigation blends neighboring directions on one gait phase")
{
    using namespace av::agents;
    using nlohmann::json;
    const auto clip = [](std::string_view translations, double length) {
        return json{{"frames", 2}, {"length", length}, {"t", translations}, {"q", "AAAAAAAA/38AAAAAAAD/fw=="}};
    };
    const json samples = {
        {{"clip", "idle"}, {"x", 0}, {"y", 0}},
        {{"clip", "forward"}, {"x", 0}, {"y", 300}},
        {{"clip", "right"}, {"x", 300}, {"y", 0}}
    };
    const json set = {{"samples", samples}, {"weightSpeed", 7.5}};
    const json legs = {{"slots", {0}}, {"sets", {{"stand", set}, {"crouch", set}}},
        {"clips", {{"idle", clip("AAAAAAAAAAAAAAAA", 1.0 / 60)},
                   {"forward", clip("AAAAAAAAAAAUAAAA", 1.0)},
                   {"right", clip("AAAAAAAACgAAAAAA", 1.0)}}}};
    const auto navigation = Locomotion::load(json{{"legs", legs}}, 1);
    const auto forward = navigation.set_weights(Locomotion::Layer::legs, false, {0, 300});
    const auto diagonal = navigation.set_weights(Locomotion::Layer::legs, false, {212.132f, 212.132f});
    REQUIRE(forward.size() == 1);
    REQUIRE(diagonal.size() == 2);
    CHECK(diagonal.front().weight == doctest::Approx(.5f));
    CHECK(diagonal.back().weight == doctest::Approx(.5f));
    CHECK(navigation.cycle_rate(Locomotion::Layer::legs, diagonal) == doctest::Approx(1.0));
    const auto slow = navigation.set_weights(Locomotion::Layer::legs, false, {0, 30});
    REQUIRE(slow.size() == 2);
    CHECK(navigation.cycle_rate(Locomotion::Layer::legs, slow) == doctest::Approx(1.0));
    const auto idle = navigation.set_weights(Locomotion::Layer::legs, false, {});
    CHECK(navigation.cycle_rate(Locomotion::Layer::legs, idle) == 0.0);
    Pose pose{};
    constexpr unsigned joints[]{0};
    navigation.apply(Locomotion::Layer::legs, pose, joints, diagonal, .5, 1.f);
    CHECK(pose.joints.front().translation.x == doctest::Approx(2.5f));
    CHECK(pose.joints.front().translation.y == doctest::Approx(5.f));
    SampleWeights blend;
    blend.update(forward, 7.5, 0.0);
    const auto transition = blend.update(diagonal, 7.5, .02);
    REQUIRE(transition.size() == 2);
    CHECK(transition.back().weight == doctest::Approx(.15f));

    // Reuse the same buffers across a direction change and a reset.
    auto target = diagonal;
    navigation.set_weights(Locomotion::Layer::legs, false, {0, 300}, target);
    REQUIRE(target.size() == 1);
    const auto settled = blend.update(target, 7.5f, .1);
    REQUIRE(settled.size() == 1);
    CHECK(settled.front().clip == forward.front().clip);
    blend.reset();
    blend.update(idle, 7.5f, 0);
    const auto resumed = blend.update(target, 7.5f, .02);
    REQUIRE(resumed.size() == 2);
    CHECK(resumed.front().weight == doctest::Approx(.15f));
    CHECK(resumed.back().clip == idle.front().clip);
}

TEST_CASE("Agent shadow config loads and caster uploads follow the selected mode")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto config = load_ground_shadows(root / "data/render/agent-shadow.json");
    CHECK(config.contact_strength == doctest::Approx(.35f));
    CHECK(config.blob_diameter == doctest::Approx(1.1f));
    CHECK(config.blob_opacity == doctest::Approx(.35f));
    CHECK(config.blob_soft_edge == doctest::Approx(.35f));
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    GroundShadows shadows(root);
    std::array<Instance, 2> agents{};
    agents[1].position = {100, 0, 0};
    for (const auto mode : {av::AgentShadowMode::blob, av::AgentShadowMode::off}) {
        shadows.prepare(context.Get(), mode, agents, {});
        const auto params = shadows.parameters();
        CHECK(params.count == (mode == av::AgentShadowMode::off ? 0 : 1));
        if (params.count) {
            CHECK(params.mode == static_cast<unsigned>(mode));
            CHECK(shadows.view() != nullptr);
            CHECK(params.blob[0] == doctest::Approx(.55f));
        }
    }
}

TEST_CASE("corpse puck initializes with extracted assets")
{
    const auto assets = av::FileLayers::upward(AV_TEST_SOURCE_ROOT).resolve(
        "vfx/corpse/gltf/ShooterGame/Content/VFX/Meshes/ChinaCorpse_SM.glb");
    if (!assets) {
        MESSAGE("Corpse puck test requires extracted local assets");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    av::vfx::CorpsePuck puck(device.Get(), AV_TEST_SOURCE_ROOT);
    REQUIRE(puck.available());

    constexpr unsigned size = 128;
    D3D11_TEXTURE2D_DESC color_desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color_tex, staging_tex, depth_tex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &color_tex)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color_tex.Get(), nullptr, &rtv)));
    color_desc.Usage = D3D11_USAGE_STAGING;
    color_desc.BindFlags = 0;
    color_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &staging_tex)));
    D3D11_TEXTURE2D_DESC depth_desc{size, size, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&depth_desc, nullptr, &depth_tex)));
    REQUIRE(SUCCEEDED(device->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv)));

    const float bg[]{0.f, 0.f, 0.f, 1.f};
    context->ClearRenderTargetView(rtv.Get(), bg);
    context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
    const D3D11_VIEWPORT vp{0.f, 0.f, float(size), float(size), 0.f, 1.f};
    context->RSSetViewports(1, &vp);

    av::agents::Instance actor{};
    actor.id = 1;
    actor.position = {0.f, 0.f, -1.6f};
    actor.look = "jett";
    actor.dead = true;
    actor.corpse_puck = true;
    actor.puck_age = 0.5f;
    const av::MapCamera camera{{0.f, 0.7f, 0.f}, 0.f, -0.35f};
    puck.draw(context.Get(), rtv.Get(), dsv.Get(), size, size, camera, {&actor, 1});

    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->CopyResource(staging_tex.Get(), color_tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto* src = static_cast<const unsigned char*>(mapped.pData);
    unsigned lit_pixels = 0;
    for (unsigned y = 0; y < size; ++y) {
        const auto* row = src + y * mapped.RowPitch;
        for (unsigned x = 0; x < size; ++x) {
            if (row[x * 4] > 10 || row[x * 4 + 1] > 10 || row[x * 4 + 2] > 10) {
                ++lit_pixels;
            }
        }
    }
    context->Unmap(staging_tex.Get(), 0);
    CHECK(lit_pixels > 50);
}

TEST_CASE("agent packs fall back to repo content when the launcher pack root has no agents")
{
    namespace fs = std::filesystem;
    struct Environment {
        std::wstring content = _wgetenv(L"AIMVAL_CONTENT") ? _wgetenv(L"AIMVAL_CONTENT") : L"";
        std::wstring packs = _wgetenv(L"AIMVAL_PACK_ROOT") ? _wgetenv(L"AIMVAL_PACK_ROOT") : L"";
        ~Environment() {
            _wputenv_s(L"AIMVAL_CONTENT", content.c_str());
            _wputenv_s(L"AIMVAL_PACK_ROOT", packs.c_str());
        }
    } restore;
    const auto root = fs::path(AV_TEST_SCRATCH) / "agent-pack-fallback";
    fs::remove_all(root);
    const auto fallback = root / "content/agents";
    const auto configured = root / "assets-local/content";
    fs::create_directories(fallback);
    fs::create_directories(configured / "agents");
    std::ofstream(fallback / "rig.pack").put('x');
    _wputenv_s(L"AIMVAL_CONTENT", L"");
    _wputenv_s(L"AIMVAL_PACK_ROOT", configured.c_str());

    CHECK(av::agents::find_packs(root / "build/dev/apps/client") == fallback);
    std::ofstream(configured / "agents/rig.pack").put('x');
    CHECK(av::agents::find_packs(root / "build/dev/apps/client") == configured / "agents");
    const auto override_folder = root / "data/overrides/content/agents";
    fs::create_directories(override_folder);
    std::ofstream(override_folder / "hush.pack").put('x');
    CHECK(fs::equivalent(av::agents::find_model_pack(root, configured / "agents", "hush"),
                         override_folder / "hush.pack"));
    CHECK(av::agents::find_model_pack(root, configured / "agents", "../hush").empty());
    std::ofstream(configured / "agents/omen.pack").put('x');
    CHECK(av::agents::find_model_pack(root, configured / "agents", "omen") == configured / "agents/omen.pack");
    _wputenv_s(L"AIMVAL_PACK_ROOT", L"");
    CHECK(av::agents::find_packs(root / "build/dev/apps/client") == fallback);
    fs::remove_all(root);
}

TEST_CASE("agent clips follow template motion and actor-relative velocity")
{
    using namespace av::agents;
    CHECK(direction({0, 3}, 0, "left") == "forward");
    CHECK(direction({-3, 0}, 0, "forward") == "right");
    CHECK(direction({3, 0}, 0, "forward") == "left");
    CHECK(direction({0, -3}, 0, "forward") == "back");
    CHECK(direction({-3, 3}, 0, "right") == "right");
    CHECK(motion("stand", true, true, "right") == "runE");
    CHECK(motion("crouch", true, false, "back") == "crouchWalkS");
    CHECK(motion("stand", false, false, "back") == "stand");
    const auto root = stage({1, 2, 3}, 0, 2, .05f);
    const auto tip = root * glm::vec4(0, 0, 100, 1);
    CHECK(tip.x == doctest::Approx(1));
    CHECK(tip.y == doctest::Approx(3.9f));
    CHECK(tip.z == doctest::Approx(3));
}

TEST_CASE("agent body LOD follows the render camera and keeps both passes on the same mesh")
{
    namespace fs = std::filesystem;
    using namespace av::agents;
    const auto root = fs::path(AV_TEST_SCRATCH) / "body-lod";
    const auto folder = root / "content/agents";
    const auto staged = root / "staged";
    fs::create_directories(folder);
    fs::create_directories(staged);
    struct Fixture {
        fs::path root;
        std::wstring content = _wgetenv(L"AIMVAL_CONTENT") ? _wgetenv(L"AIMVAL_CONTENT") : L"";
        ~Fixture() {
            _wputenv_s(L"AIMVAL_CONTENT", content.c_str());
            std::error_code ignored;
            fs::remove_all(root, ignored);
        }
    } fixture{root};
    REQUIRE(_wputenv_s(L"AIMVAL_CONTENT", folder.parent_path().c_str()) == 0);

    const auto bytes_of = [](std::string_view value) {
        const auto bytes = std::as_bytes(std::span(value));
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    };
    const auto save = [](const fs::path& file, auto bytes) {
        std::ofstream stream(file, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        REQUIRE(stream.good());
    };
    const auto bind = json{{"parents", {-1, 0, 1, 0}},
        {"t", turn_base64(std::array<std::int16_t, 12>{})},
        {"q", turn_base64(std::array<std::int16_t, 16>{
            0, 0, 0, 32767, 0, 0, 0, 32767, 0, 0, 0, 32767, 0, 0, 0, 32767})}};
    const auto idle = json{{"t", json::array({0, 0})}, {"q", json::array({0, 0})}};
    const auto rig = json{{"bind", bind}, {"names", {"Root", "Neck", "Head", "R_WeaponPoint"}},
        {"animated", json::array()}, {"bases", {{"idle", idle}}}, {"tracks", json::object()},
        {"clips", {{"stand", {{"base", "idle"}, {"frames", 1}, {"duration", 1}, {"ground", 0}}}}},
        {"phoenix", json::object()}, {"bot", json::object()}};
    av::assets::Pack rig_pack;
    rig_pack.blobs = {{"rig.json", bytes_of(rig.dump())}, {"models.bin", {std::byte{0}}}};
    av::assets::write_pack(folder / "rig.pack", rig_pack);

    const auto append = [](std::vector<std::byte>& bin, const auto& values) {
        const auto at = bin.size();
        const auto bytes = std::as_bytes(std::span(values));
        bin.insert(bin.end(), bytes.begin(), bytes.end());
        return at;
    };
    const auto body = [&](std::vector<std::byte>& bin, const auto& indices, unsigned count) {
        const std::int16_t positions[]{0, 600, 300, 0, -600, 300, 0, -600, 1500, 0, 600, 1500, 0, 0, 900};
        const std::int8_t normals[]{127, 0, 0, 127, 0, 0, 127, 0, 0, 127, 0, 0, 127, 0, 0};
        const std::uint8_t weights[]{255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0};
        const auto layout = {append(bin, std::span(positions, count * 3)),
            append(bin, std::span(normals, count * 3)), append(bin, std::vector<std::uint16_t>(count * 2)),
            append(bin, std::vector<std::uint8_t>(count * 4)),
            append(bin, std::span(weights, count * 4)), append(bin, indices)};
        return json{{"verts", count}, {"tris", std::size(indices) / 3}, {"layout", layout}};
    };
    std::vector<std::byte> base_binary, lod_binary;
    const std::uint16_t base_indices[]{0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4};
    const std::uint16_t medium_indices[]{0, 1, 2, 2, 3, 0};
    const std::uint16_t low_indices[]{0, 1, 2};
    auto base = body(base_binary, base_indices, 5);
    base["layout"].push_back(append(base_binary, std::array{
        glm::mat4(1), glm::mat4(1), glm::mat4(1), glm::mat4(1)}));
    auto level1 = body(lod_binary, medium_indices, 4);
    level1.update({{"screenSize", .10}, {"hysteresis", .02}});
    auto level2 = body(lod_binary, low_indices, 3);
    level2.update({{"screenSize", .04}, {"hysteresis", .01}});
    const json manifest{{"center", {0, 0, 90}}, {"radius", 100}, {"levels", {level1, level2}}};
    save(staged / "mesh.json", base.dump());
    save(staged / "mesh.bin", base_binary);
    save(staged / "body-lods.json", manifest.dump());
    save(staged / "body-lods.bin", lod_binary);
    const unsigned char rgba[]{205, 210, 215, 255};
    REQUIRE(stbi_write_png((staged / "fixture-albedo.png").string().c_str(), 1, 1, 4, rgba, 4));
    const auto input = av::import::Sources(root, false).staged_agent(staged, "fixture");
    auto pack = input.build(input.key());
    av::assets::write_pack(folder / "default.pack", pack);
    std::erase_if(pack.blobs, [](const auto& blob) { return blob.name == "body-lods.bin"; });
    av::assets::write_pack(folder / "broken.pack", pack);
    std::erase_if(pack.blobs, [](const auto& blob) { return blob.name == "body-lods.json"; });
    av::assets::write_pack(folder / "legacy.pack", pack);

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> gpu;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));
    constexpr unsigned size = 256;
    const D3D11_TEXTURE2D_DESC color{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&color, nullptr, &texture)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    const D3D11_QUERY_DESC query_desc{D3D11_QUERY_PIPELINE_STATISTICS, 0};
    ComPtr<ID3D11Query> query;
    REQUIRE(SUCCEEDED(gpu->CreateQuery(&query_desc, &query)));

    Renderer renderer(gpu.Get(), root);
    REQUIRE(renderer.available());
    Instance actor{1, 1, {}, 0.f, 1.f, 0.f, "default", "stand"};
    actor.outline = false;
    double seconds = 1;
    const auto draw = [&](float distance, float fov = 103.f) {
        const av::MapCamera camera{{0, .9f, distance}, 0, 0, fov};
        const float clear[]{0, 0, 0, 1};
        context->ClearRenderTargetView(target.Get(), clear);
        context->Begin(query.Get());
        renderer.draw(context.Get(), target.Get(), nullptr, size, size, camera, {}, false,
                      seconds += .05, {&actor, 1});
        context->End(query.Get());
        context->Flush();
        D3D11_QUERY_DATA_PIPELINE_STATISTICS stats{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        HRESULT result;
        do {
            result = context->GetData(query.Get(), &stats, sizeof(stats), 0);
            if (result == S_FALSE) std::this_thread::yield();
        } while (result == S_FALSE && std::chrono::steady_clock::now() < deadline);
        REQUIRE(result == S_OK);
        REQUIRE(renderer.posed_rig(actor.id));
        return stats;
    };
    const auto close = draw(5);
    CHECK(close.IAPrimitives == 4);
    CHECK(close.PSInvocations > 0);
    const auto close_pose = *renderer.posed_rig(actor.id);
    CHECK(draw(16).IAPrimitives == 4);
    CHECK(draw(20).IAPrimitives == 2);
    CHECK(draw(16).IAPrimitives == 2);
    CHECK(draw(16).IAPrimitives == 2);
    CHECK(draw(20, 50).IAPrimitives == 4);
    CHECK(draw(50).IAPrimitives == 1);
    CHECK(draw(32).IAPrimitives == 2);
    CHECK(renderer.posed_rig(actor.id)->model == close_pose.model);
    CHECK(renderer.posed_rig(actor.id)->joints == close_pose.joints);
    CHECK(draw(5).IAPrimitives == 4);
    ++actor.born;
    CHECK(draw(16).IAPrimitives == 2);
    actor.xray = true;
    CHECK(draw(5).IAPrimitives == 8);
    CHECK(draw(50).IAPrimitives == 2);
    actor.look = "legacy";
    CHECK(draw(50).IAPrimitives == 8);
    actor.look = "broken";
    CHECK(draw(50).IAPrimitives == 8);
    actor.look = "default";
    CHECK(draw(16).IAPrimitives == 4);
}

TEST_CASE("local upstream agent packs decode and share animated poses")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent pack decode requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    std::optional<Rig> kayo_rig;
    if (fs::is_regular_file(content / "kayo-rig.pack")) {
        kayo_rig.emplace(content / "kayo-rig.pack");
    }
    unsigned models = 0;
    for (const auto& file : fs::directory_iterator(content)) {
        const auto id = file.path().stem().string();
        if (file.path().extension() == ".pack" && id.starts_with("weapon-")) {
            const auto meshes = rig.weapon(file.path());
            CHECK_FALSE(meshes.empty());
            for (const auto& mesh : meshes) {
                CHECK_FALSE(mesh.vertices.empty());
                CHECK_FALSE(mesh.indices.empty());
            }
        } else if (file.path().extension() == ".pack" && id != "rig" && id != "kayo-rig") {
            const auto& mesh_rig = id == "kayo" && kayo_rig ? *kayo_rig : rig;
            const auto mesh = mesh_rig.mesh(file.path());
            CHECK(mesh.vertices.size() > 0);
            CHECK(mesh.indices.size() > 0);
            CHECK(mesh.albedo.srgb);
            CHECK_FALSE(mesh.orm.srgb);
            ++models;
        }
    }
    REQUIRE(models > 0);
    const auto stand = rig.pose(rig.clip("stand", false, false), 0, 0);
    const auto crouch = rig.pose(rig.clip("stand", false, false), 0, 1);
    const auto mix = rig.pose(rig.clip("stand", false, false), 0, .5f);
    const auto run = rig.clip("runE", true, true);
    CHECK(run == "runE:vandal:ads");
    const auto first = rig.pose(run, 0, 0);
    const auto later = rig.pose(run, .15, 0);
    bool moved = false;
    for (unsigned i = 0; i < max_bones; ++i) {
        moved |= first.joints[i].translation != later.joints[i].translation;
    }
    CHECK(moved);
    std::array<glm::mat4, max_bones> matrices{};
    const auto head_y = [&](const Pose& pose) {
        rig.matrices(pose, matrices);
        return (stage({}, 0, 1, pose.ground) * matrices[rig.head()])[3].y;
    };
    CHECK(head_y(stand) > head_y(mix));
    CHECK(head_y(mix) > head_y(crouch));
}

TEST_CASE("death clips hold the last sample")
{
    using namespace av::agents;
    const auto rig_path = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents/rig.pack";
    const auto clips_path = av::FileLayers::upward(AV_TEST_SOURCE_ROOT).resolve("local/bot-death-clips.json");
    if (!std::filesystem::is_regular_file(rig_path) || !clips_path) {
        MESSAGE("Death clips test requires upstream clips and agent rig pack");
        return;
    }
    Rig rig(rig_path);
    const auto pack = av::read_json(*clips_path);
    REQUIRE(pack.at("clips").size() == 27);
    CHECK(pick_death_clip(pack, "Headshot", "Front", 79) == "Head_Front_SM");
    CHECK(pick_death_clip(pack, "Headshot", "Front", 80) == "Head_Front_LG");
    CHECK(pick_death_clip(pack, "Normal", "Front", 29) == "Body_Front_SM");
    CHECK(pick_death_clip(pack, "Normal", "Front", 30) == "Body_Front_LG");
    CHECK(pick_death_clip(pack, "Legshot", "Left", 1) == "Leg_Left_LG");
    CHECK(damage_side(0, 0, 1) == "Front");
    CHECK(damage_side(0, 0, -1) == "Rear");
    CHECK(damage_side(0, 1, 0) == "Left");
    CHECK(damage_side(0, -1, 0) == "Right");
    rig.add_clips(pack);
    CHECK(rig.has_death_clip("Head_Front_SM"));
    CHECK_FALSE(rig.has_death_clip("Missing_Clip"));
    CHECK(rig.death_hides_gun("Head_Front_SM", 0.5));
    CHECK_FALSE(rig.death_hides_gun("Head_Front_SM", 2.0));
    for (const auto& [name, clip] : pack.at("clips").items()) {
        const auto duration = clip.at("duration").get<double>();
        const auto frames = clip.at("frames").get<unsigned>();
        const auto last = rig.pose("death:" + name, duration * (frames - 1) / frames, 0);
        const auto held = rig.pose("death:" + name, duration + 5, 0);
        for (unsigned i = 0; i < max_bones; ++i) {
            CHECK(last.joints[i].translation == held.joints[i].translation);
            CHECK(last.joints[i].rotation == held.joints[i].rotation);
        }
    }
}

TEST_CASE("agent idle and crouch head roots match drill head volumes")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent head alignment requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto rules = fs::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json";
    const auto bodies = av::sim::DrillBodies::load(rules);
    const auto body = av::sim::ActorBody{.weapon = "vandal"};
    std::array<glm::mat4, max_bones> matrices{};
    for (float crouch : {0.f, .5f, 1.f}) {
        av::sim::DrillBodies::Shapes buffer;
        const auto shapes = bodies.place(body, {{}, 0, 1, crouch}, buffer);
        std::vector<HeadCapsule> caps;
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            const auto& shape = shapes[i];
            if (shape.zone == av::sim::HitZone::head && bodies.is_skull(i)) {
                const auto axis = shape.orientation * av::sim::Vec3(0, 1, 0);
                caps.push_back({glm::vec3(shape.center), glm::vec3(axis),
                                float(shape.radius), float(shape.halfLength)});
            }
        }
        for (const auto gait : {"stand", "walk", "run", "runE", "runW", "runS"}) {
            float closest = 0;
            for (unsigned frame = 0; frame < 20; ++frame) {
                const auto pose = rig.pose(rig.clip(gait, true, false), frame / 40., crouch);
                rig.matrices(pose, matrices);
                const auto model = stage({}, 0, 1, pose.ground);
                rig.align_head(model, matrices, caps);
                const auto head = glm::vec3((model * matrices[rig.head()])[3]);
                float error = 10;
                for (std::size_t i = 0; i < shapes.size(); ++i) {
                    const auto& shape = shapes[i];
                    if (shape.zone == av::sim::HitZone::head && bodies.is_skull(i)) {
                        auto offset = glm::inverse(shape.orientation) *
                            (glm::dvec3(head) - shape.center);
                        offset.y -= std::clamp(offset.y, -shape.halfLength, shape.halfLength);
                        error = std::min(error, float(glm::length(offset) - shape.radius));
                    }
                }
                closest = std::max(closest, error);
            }
            INFO(std::string_view(gait), " crouch ", crouch);
            CHECK(closest == doctest::Approx(0).epsilon(.005));
        }
    }
}

TEST_CASE("KAY/O Vulcan tint table loads 8 teams with 1P and 3P values and 4 enemy highlights")
{
    const auto table = av::agents::load_kayo_tints(AV_TEST_SOURCE_ROOT);
    REQUIRE(table.teams.size() == 8);
    REQUIRE(table.highlights.size() == 4);

    const std::array<std::string_view, 8> expected_ids{
        "purple", "blue", "cyan", "green", "yellow", "orange", "pink", "red"};
    for (int i = 0; i < 8; ++i) {
        const auto* team = table.find_team(i);
        REQUIRE(team != nullptr);
        CHECK(team->id == expected_ids[i]);
        CHECK(table.find_team(expected_ids[i]) == team);
        CHECK_FALSE(team->source_1p.empty());
        CHECK_FALSE(team->source_3p.empty());
    }
    // Teams 2, 6 and 7 (1-based: Blue, Orange, Pink) differ between 1P and 3P.
    CHECK(table.find_team("blue")->tint_1p != table.find_team("blue")->tint_3p);
    CHECK(table.find_team("orange")->tint_1p != table.find_team("orange")->tint_3p);
    CHECK(table.find_team("pink")->tint_1p != table.find_team("pink")->tint_3p);
    // Other 5 teams share 1P and 3P tint values.
    CHECK(table.find_team("purple")->tint_1p == table.find_team("purple")->tint_3p);
    CHECK(table.find_team("red")->tint_1p == table.find_team("red")->tint_3p);

    CHECK(table.find_highlight(0)->id == "red");
    CHECK(table.find_highlight(1)->id == "purple");
    CHECK(table.find_highlight(2)->id == "yellow-deuteranopia");
    CHECK(table.find_highlight(3)->id == "yellow-protanopia");
}

TEST_CASE("Agent enemy highlight selects exact color or yellow HDR source and gain")
{
    const auto table = av::agents::load_kayo_tints(AV_TEST_SOURCE_ROOT);
    constexpr std::array red{1.f, .1f, .1f};
    constexpr std::array purple{.42f, .07f, .7f};
    constexpr std::array olive{.348958f, .19019f, .011042f};
    constexpr std::array yellow{1.f, .838799f, .00091f};
    constexpr std::array source{red, purple, olive, olive};
    constexpr std::array highlight{red, purple, yellow, yellow};
    for (int i = 0; i < 4; ++i) {
        CAPTURE(i);
        const auto* option = table.find_highlight(i);
        REQUIRE(option);
        const bool is_yellow = i >= 2;
        CHECK(option->source_linear == source[i]);
        CHECK(option->highlight_linear == highlight[i]);
        CHECK(option->highlight_gain == (is_yellow ? 6.f : 1.f));

        const auto exact = option->outline(false);
        CHECK(exact.linear == highlight[i]);
        CHECK(exact.gain == 1.f);
        CHECK_FALSE(exact.hdr);

        const auto comparison = option->outline(true);
        CHECK(comparison.linear == source[i]);
        CHECK(comparison.gain == (is_yellow ? 6.f : 1.f));
        CHECK(comparison.hdr == is_yellow);
    }

}

TEST_CASE("Agent nextBotXray draws highlight silhouette behind occluder and keeps visible parts normal")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto packs = find_packs(root);
    if (packs.empty() || !fs::is_regular_file(packs / "default.pack") ||
        !fs::is_regular_file(packs / "rig.pack")) {
        MESSAGE("Agent nextBotXray render test requires content/agents/default.pack");
        return;
    }

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));

    constexpr unsigned size = 128;
    D3D11_TEXTURE2D_DESC color_desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color_tex, staging_tex, depth_tex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &color_tex)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color_tex.Get(), nullptr, &rtv)));
    color_desc.Usage = D3D11_USAGE_STAGING;
    color_desc.BindFlags = 0;
    color_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &staging_tex)));

    D3D11_TEXTURE2D_DESC depth_desc{size, size, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&depth_desc, nullptr, &depth_tex)));
    REQUIRE(SUCCEEDED(device->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv)));

    // Minimal shader to draw an opaque wall covering the left half of the viewport (NDC x in [-1, 0]).
    constexpr char wall_shader[] = R"(
        float4 vs(uint id : SV_VERTEXID) : SV_POSITION {
            const float2 p[6] = {
                float2(-1, -1), float2(-1, 1), float2(0, 1),
                float2(-1, -1), float2(0, 1), float2(0, -1)
            };
            return float4(p[id], 0.1, 1.0);
        }
        float4 ps() : SV_TARGET { return float4(0.05, 0.10, 0.35, 1.0); }
    )";
    Microsoft::WRL::ComPtr<ID3DBlob> wall_vs_blob, wall_ps_blob;
    REQUIRE(SUCCEEDED(D3DCompile(wall_shader, sizeof(wall_shader) - 1, "wall", nullptr, nullptr,
                                 "vs", "vs_5_0", 0, 0, &wall_vs_blob, nullptr)));
    REQUIRE(SUCCEEDED(D3DCompile(wall_shader, sizeof(wall_shader) - 1, "wall", nullptr, nullptr,
                                 "ps", "ps_5_0", 0, 0, &wall_ps_blob, nullptr)));
    Microsoft::WRL::ComPtr<ID3D11VertexShader> wall_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> wall_ps;
    REQUIRE(SUCCEEDED(device->CreateVertexShader(
        wall_vs_blob->GetBufferPointer(), wall_vs_blob->GetBufferSize(), nullptr, &wall_vs)));
    REQUIRE(SUCCEEDED(device->CreatePixelShader(
        wall_ps_blob->GetBufferPointer(), wall_ps_blob->GetBufferSize(), nullptr, &wall_ps)));

    const auto* hdr = std::getenv("render.yellow_outline_hdr");
    const std::string previous_hdr = hdr ? hdr : "";
    _putenv_s("render.yellow_outline_hdr", "1");
    Renderer renderer(device.Get(), root);
    _putenv_s("render.yellow_outline_hdr", previous_hdr.c_str());
    REQUIRE(renderer.available());
    const av::MapCamera camera{{0.f, 1.0f, 3.0f}, 0.f, 0.f};
    const av::MapEnvironment env{};

    const auto render_frame = [&](bool xray, unsigned outline_color, bool duel = false) {
        const float bg[]{0.f, 0.f, 0.f, 1.f};
        context->ClearRenderTargetView(rtv.Get(), bg);
        context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        ID3D11RenderTargetView* targets[]{rtv.Get()};
        context->OMSetRenderTargets(1, targets, dsv.Get());
        context->OMSetDepthStencilState(nullptr, 0);
        context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        const D3D11_VIEWPORT vp{0.f, 0.f, float(size), float(size), 0.f, 1.f};
        context->RSSetViewports(1, &vp);
        context->RSSetState(nullptr);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(wall_vs.Get(), nullptr, 0);
        context->PSSetShader(wall_ps.Get(), nullptr, 0);
        context->Draw(6, 0);

        Instance bot{};
        bot.id = 1;
        bot.born = 1;
        bot.position = {0.f, 0.f, -1.5f};
        bot.look = duel ? "kayo" : "default";
        bot.motion = "stand";
        bot.weapon = duel ? "" : "vandal";
        bot.outline = true;
        bot.outline_color = outline_color;
        bot.xray = xray;
        renderer.draw(context.Get(), rtv.Get(), dsv.Get(), size, size, camera, env, false, 1.0,
                      {&bot, 1});

        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging_tex.Get(), color_tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<unsigned char> pixels(size * size * 4);
        const auto* src = static_cast<const unsigned char*>(mapped.pData);
        for (unsigned y = 0; y < size; ++y) {
            std::memcpy(&pixels[y * size * 4], src + y * mapped.RowPitch, size * 4);
        }
        context->Unmap(staging_tex.Get(), 0);
        return pixels;
    };

    const auto baseline = render_frame(false, 0);
    const auto red_xray = render_frame(true, 0);
    const auto purple_xray = render_frame(true, 1);
    // With no gun, every lit pixel on the open side belongs to the agent.
    const auto body_pixels = [&](unsigned color) {
        const auto pixels = render_frame(false, color, true);
        unsigned count = 0;
        for (unsigned y = 0; y < size; ++y)
            for (unsigned x = size / 2 + 1; x < size; ++x) {
                const auto i = (y * size + x) * 4;
                if (pixels[i] || pixels[i + 1] || pixels[i + 2]) ++count;
            }
        return count;
    };
    const auto red_body = body_pixels(0);
    REQUIRE(red_body > 100);
    CHECK(body_pixels(2) >= red_body * 0.95);

    // Wall color on the occluded left half should remain untouched when xray is off.
    const unsigned char wall_r = baseline[0];
    const unsigned char wall_g = baseline[1];
    const unsigned char wall_b = baseline[2];
    CHECK(wall_b > wall_r);

    bool left_diff_red = false;
    bool left_red_glow = false;
    bool left_purple_glow = false;
    bool right_bot_drawn = false;
    bool right_identical = true;
    for (unsigned y = 0; y < size; ++y) {
        for (unsigned x = 0; x < size; ++x) {
            const std::size_t idx = (y * size + x) * 4;
            if (x < size / 2 - 1) {
                CHECK(baseline[idx] == wall_r);
                CHECK(baseline[idx + 1] == wall_g);
                CHECK(baseline[idx + 2] == wall_b);
                if (red_xray[idx] != wall_r || red_xray[idx + 1] != wall_g ||
                    red_xray[idx + 2] != wall_b) {
                    left_diff_red = true;
                    if (red_xray[idx] > wall_r + 20 && red_xray[idx] > red_xray[idx + 2]) {
                        left_red_glow = true;
                    }
                    if (purple_xray[idx + 2] > purple_xray[idx + 1] + 20 &&
                        purple_xray[idx] > purple_xray[idx + 1] + 10 &&
                        purple_xray[idx + 2] > red_xray[idx + 2]) {
                        left_purple_glow = true;
                    }
                }
            } else if (x > size / 2 + 1) {
                if (baseline[idx] > 0 || baseline[idx + 1] > 0 || baseline[idx + 2] > 0) {
                    right_bot_drawn = true;
                }
                if (red_xray[idx] != baseline[idx] || red_xray[idx + 1] != baseline[idx + 1] ||
                    red_xray[idx + 2] != baseline[idx + 2]) {
                    right_identical = false;
                }
            }
        }
    }
    CHECK(left_diff_red);
    CHECK(left_red_glow);
    CHECK(left_purple_glow);
    CHECK(right_bot_drawn);
    CHECK(right_identical);
}

TEST_CASE("Agents project depth like the map so a far bot stays in front of the wall behind it")
{
    using namespace av::agents;
    using namespace DirectX;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto packs = find_packs(root);
    if (packs.empty() || !fs::is_regular_file(packs / "default.pack") ||
        !fs::is_regular_file(packs / "rig.pack")) {
        MESSAGE("Agent depth render test requires content/agents/default.pack");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    constexpr unsigned size = 128;
    D3D11_TEXTURE2D_DESC color_desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color_tex, staging_tex, depth_tex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &color_tex)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color_tex.Get(), nullptr, &rtv)));
    color_desc.Usage = D3D11_USAGE_STAGING;
    color_desc.BindFlags = 0;
    color_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &staging_tex)));
    D3D11_TEXTURE2D_DESC depth_desc{size, size, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&depth_desc, nullptr, &depth_tex)));
    REQUIRE(SUCCEEDED(device->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv)));

    // A full-screen wall 33 m from the eye, at the depth the map pass writes for it.
    const auto map_projection = XMMatrixPerspectiveFovRH(1, 1, av::map_camera_near, av::map_camera_far);
    const auto clip = XMVector4Transform(XMVectorSet(0, 0, -33, 1), map_projection);
    const float wall_depth = XMVectorGetZ(clip) / XMVectorGetW(clip);
    const std::string wall_shader = "float4 vs(uint id : SV_VERTEXID) : SV_POSITION {"
        " float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), " +
        std::to_string(wall_depth) + ", 1); }"
        " float4 ps() : SV_TARGET { return float4(0, 0, 1, 1); }";
    Microsoft::WRL::ComPtr<ID3DBlob> vs_blob, ps_blob;
    REQUIRE(SUCCEEDED(D3DCompile(wall_shader.data(), wall_shader.size(), "wall", nullptr, nullptr,
                                 "vs", "vs_5_0", 0, 0, &vs_blob, nullptr)));
    REQUIRE(SUCCEEDED(D3DCompile(wall_shader.data(), wall_shader.size(), "wall", nullptr, nullptr,
                                 "ps", "ps_5_0", 0, 0, &ps_blob, nullptr)));
    Microsoft::WRL::ComPtr<ID3D11VertexShader> wall_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> wall_ps;
    REQUIRE(SUCCEEDED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                                 nullptr, &wall_vs)));
    REQUIRE(SUCCEEDED(device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
                                                nullptr, &wall_ps)));

    const float bg[]{0.f, 0.f, 0.f, 1.f};
    context->ClearRenderTargetView(rtv.Get(), bg);
    context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
    ID3D11RenderTargetView* targets[]{rtv.Get()};
    context->OMSetRenderTargets(1, targets, dsv.Get());
    const D3D11_VIEWPORT vp{0.f, 0.f, float(size), float(size), 0.f, 1.f};
    context->RSSetViewports(1, &vp);
    context->RSSetState(nullptr);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(wall_vs.Get(), nullptr, 0);
    context->PSSetShader(wall_ps.Get(), nullptr, 0);
    context->Draw(3, 0);

    Renderer renderer(device.Get(), root);
    REQUIRE(renderer.available());
    av::MapCamera camera{{0.f, 1.f, 3.f}, 0.f, 0.f};
    camera.fov_16_9 = 20;
    Instance bot{};
    bot.id = 1;
    bot.born = 1;
    bot.position = {0.f, 0.f, -27.f}; // 30 m from the eye
    bot.look = "default";
    bot.motion = "stand";
    renderer.draw(context.Get(), rtv.Get(), dsv.Get(), size, size, camera, av::MapEnvironment{},
                  false, 1.0, {&bot, 1});
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->CopyResource(staging_tex.Get(), color_tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    unsigned bot_pixels = 0;
    for (unsigned y = 0; y < size; ++y) {
        const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
        for (unsigned x = 0; x < size; ++x) {
            const auto* p = row + x * 4;
            if (p[0] || p[1] || p[2] != 255) ++bot_pixels;
        }
    }
    context->Unmap(staging_tex.Get(), 0);
    CHECK(bot_pixels > 20);
    CHECK(bot_pixels < size * size / 4);
}

TEST_CASE("snapshot-driven gait selects walk, run, crouch, jump, fall, and land clips")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent gait test requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    GaitState state;
    CHECK(advance_gait(state, {0, 0, 0}, {0, 0, 0}, true, true, 0, 0,
        "stand", "vandal", false, true, 1, 1, 1.0, rig) == "stand:vandal");
    CHECK(advance_gait(state, {0, 0, 0}, {0, 0, 2.5f}, true, true, 0, 0,
        "stand", "vandal", false, true, 1, 1, 1.05, rig) == "walk:vandal");
    CHECK(advance_gait(state, {0, 0, 0}, {-5.4f, 0, 0}, true, true, 0, 0,
        "stand", "vandal", false, true, 1, 1, 1.10, rig) == "runE:vandal");
    CHECK(advance_gait(state, {0, 0, 0}, {0, 0, -5.0f}, true, true, 0, 0,
        "stand", "vandal", true, true, 1, 1, 1.15, rig) == "runS:vandal:ads");

    const auto jump_clip = advance_gait(state, {0, 0, 0}, {0, 4.0f, 0}, true, false, 0, 0,
        "stand", "vandal", false, true, 1, 1, 1.20, rig);
    CHECK(jump_clip == "jump:vandal");
    CHECK_NOTHROW((void)rig.pose(jump_clip, 0.1, 0.f));
    CHECK_NOTHROW((void)rig.pose(jump_clip, 0.1, 1.f));

    const auto fall_clip = advance_gait(state, {0, 0, 0}, {0, -3.5f, 0}, true, false, 0, 1.f,
        "stand", "vandal", false, true, 1, 1, 1.25, rig);
    CHECK(fall_clip == "crouchFall:vandal");
    CHECK_NOTHROW((void)rig.pose(fall_clip, 0.1, 1.f));

    CHECK(advance_gait(state, {0, 0, 0}, {0, 0, 0}, true, true, 0, 0,
        "stand", "vandal", false, true, 1, 1, 1.30, rig) == "land:vandal");

    GaitState rewound;
    state.running = true;
    state.move_direction = "right";
    const auto sample_strafe = [&](GaitState& sample) {
        return advance_gait(sample, {}, {4.0f, 0, 0}, true, true, 0, 0,
            "stand", "vandal", false, true, 1, 1, 1.325, rig, 1.325);
    };
    CHECK(sample_strafe(state) == "walkW:vandal");
    CHECK(sample_strafe(rewound) == "walkW:vandal");
    CHECK(state.clock == rewound.clock);
    CHECK(rewound.at == 1.325);

    // Legacy A/B switch falls back to position-delta velocity.
    GaitState legacy;
    (void)advance_gait(legacy, {0, 0, 0}, {0, 0, 0}, true, true, 0, 0,
        "stand", "vandal", false, false, 1, 1, 1.0, rig);
    CHECK(advance_gait(legacy, {0, 0, 0.25f}, {0, 0, 0}, true, true, 0, 0,
        "stand", "vandal", false, false, 1, 1, 1.05, rig) == "run:vandal");
}

TEST_CASE("Online jump clips run from takeoff and running resumes on landing")
{
    using namespace av::agents;
    const auto packs = find_packs(AV_TEST_SOURCE_ROOT);
    if (packs.empty()) return;
    const Rig rig(packs / "rig.pack");
    // Two match clocks far apart must draw the same jump, and a landed runner must match one
    // who never left the ground.
    float landed_alpha = 0;
    const auto play = [&](double start, bool ads, std::string_view hold = "vandal") {
        BodyAnimation state;
        std::vector<Pose> poses;
        for (int frame = 0; frame < 90; ++frame) {
            const double seconds = start + frame / 60.;
            const bool grounded = frame < 20 || frame >= 60;
            const glm::vec3 velocity{0, grounded ? 0.f : 3.f, 5.4f};
            auto clip = advance_gait(state.gait, {}, velocity, true, grounded, 0, 0, "stand",
                                     hold, ads, true, 1, 1, seconds, rig, seconds);
            poses.push_back(animate_body(state,
                {1, velocity, 0, 1, 0, true, grounded, false, false, "stand", ads ? 1.f : 0.f, seconds},
                std::move(clip), hold, {}, rig, seconds));
            if (frame == 60) landed_alpha = state.loco_alpha;
        }
        return poses;
    };
    const auto apart = [](const Pose& a, const Pose& b) {
        float most = 0;
        for (std::size_t i = 0; i < a.joints.size(); ++i) {
            most = std::max(most, 1 - std::abs(glm::dot(a.joints[i].rotation, b.joints[i].rotation)));
        }
        return most;
    };
    for (const bool ads : {false, true}) {
        const auto early = play(10., ads);
        // Legs keep running through the landing instead of ramping up from the standing pose.
        if (rig.locomotion()) CHECK(landed_alpha == 1.f);
        const auto late = play(1000.9, ads);
        for (int frame = 40; frame < 60; ++frame) CHECK(apart(early[frame], late[frame]) < 1e-4f);
    }
    // A knife jump also starts from takeoff, whatever its standing idle does.
    const auto knife_early = play(10., false, "melee");
    const auto knife_late = play(1000.9, false, "melee");
    for (int frame = 40; frame < 60; ++frame) CHECK(apart(knife_early[frame], knife_late[frame]) < 1e-4f);
}

TEST_CASE("Melee skins without their own hold use the stock knife hold")
{
    using namespace av::agents;
    CHECK(hold_weapon("melee", "suit-of-aeris-standard", true) == "melee");
    CHECK(hold_weapon("melee", "karambit", false) == "melee");
    CHECK(hold_weapon("vandal", "kuronami-vandal-black", true) == "vandal");
    CHECK(snapshot_ads(0, 0) == 0.f);
    CHECK(snapshot_ads(0, 1) == 1.f);
    CHECK(snapshot_ads(65535, 1) == 1.f);
}

TEST_CASE("Duel opponents strafe, reverse, walk and aim without skipping a pose")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Duel strafe pose test requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    const auto rules = av::sim::MovementRules::load_ruleset(data / "rulesets", "valorant");
    const std::array<av::sim::Triangle, 2> floor{{
        {{{-90, 0, -90}, {-90, 0, 90}, {90, 0, -90}}},
        {{{-90, 0, 90}, {90, 0, 90}, {90, 0, -90}}}
    }};
    const av::sim::CollisionWorld world(floor);
    const auto bodies = av::sim::DrillBodies::load(data / "rulesets/upstream-drills.json");

    // Fastest joint, in meters per second relative to the body, over one second of each input.
    struct Phase { double forward, strafe; bool walk; float ads; };
    constexpr Phase phases[]{{0, 1, false, 0}, {0, -1, false, 0}, {0, 1, false, 0}, {1, 1, false, 0},
                             {1, -1, false, 0}, {0, 0, false, 0}, {0, 1, true, 0}, {0, 1, false, 0},
                             {0, -1, true, 1}, {0, 1, false, 1}, {-1, 0, false, 0}, {-1, 1, false, 0}};
    const auto fastest = [&](bool snapshot) {
        av::sim::PlayerState player;
        GaitState gait;
        std::array<glm::mat4, max_bones> last{};
        float peak = 0, ads = 0;
        std::size_t worst = 0;
        int worst_tick = 0;
        int tick = 0;
        for (const auto& phase : phases) {
            for (int i = 0; i < 128; ++i, ++tick) {
                av::sim::MovementInput input;
                input.forward = phase.forward;
                input.strafe = phase.strafe;
                input.walk = phase.walk;
                rules.step(player, input, world, {rules.weapon_run_speed("vandal")});
                ads = std::clamp(ads + (phase.ads > ads ? .04f : -.04f), 0.f, 1.f);
                const double seconds = 50 + tick / 128.0;
                const glm::vec3 velocity(player.velocity);
                const auto pose = snapshot
                    ? snapshot_pose(rig, velocity, true, 0, 0, "vandal", ads, seconds, 0)
                    : rig.pose(advance_gait(gait, {}, velocity, true, true, 0, 0, "stand", "vandal",
                                            ads >= .5f, true, 1, 1, seconds, rig, seconds),
                               seconds, 0.f, -1.);
                std::array<glm::mat4, max_bones> joints{};
                // The neck follows the hitbox skull, so pose it the way the renderer and server do.
                av::sim::ActorBody body;
                body.weapon = "vandal";
                if (ads >= .5f) body.weaponPose = "ads";
                av::sim::DrillBodies::Shapes storage;
                const auto place = av::sim::DrillBodies::player_pose(
                    {{}, player.velocity, 0, 0, true, seconds, 0});
                const auto shapes = bodies.place(body, place, storage);
                std::array<HeadCapsule, 3> head{};
                std::size_t skull = 0;
                for (std::size_t k = 0; k < shapes.size() && skull < head.size(); ++k) {
                    if (shapes[k].zone != av::sim::HitZone::head || !bodies.is_skull(k)) continue;
                    head[skull++] = {glm::vec3(shapes[k].center),
                        glm::vec3(shapes[k].orientation * av::sim::Vec3(0, 1, 0)),
                        static_cast<float>(shapes[k].radius), static_cast<float>(shapes[k].halfLength)};
                }
                glm::mat4 model;
                prepare_pose_matrices(rig, pose, {}, float(place.yaw), 1.f, 0.f, true, 0.f, head, {},
                                      model, joints, {});
                for (auto& joint : joints) joint = model * joint;
                if (tick) {
                    for (std::size_t j = 0; j < rig.bone_names().size(); ++j) {
                        const float speed = glm::distance(glm::vec3(joints[j][3]),
                                                          glm::vec3(last[j][3])) * 128;
                        if (speed > peak) { peak = speed; worst = j; worst_tick = tick; }
                    }
                }
                last = joints;
            }
        }
        MESSAGE("fastest ", rig.bone_names()[worst], " at tick ", worst_tick, ": ", peak, " m/s");
        return peak;
    };
    const float before = fastest(false), after = fastest(true);
    // Clip switching threw a toe 1.4 m in one tick. A run cycle alone moves joints about 13 m/s.
    CHECK(after < 32.f);
    CHECK(after < before * .25f);
}

TEST_CASE("Every ruleset gun has its own 3P hold pose with both hands on the gun")
{
    using namespace av::agents;
    const auto packs = find_packs(AV_TEST_SOURCE_ROOT);
    if (packs.empty()) {
        MESSAGE("3P grip audit requires aimval_import --agents");
        return;
    }
    const Rig rig(packs / "rig.pack");
    const auto names = rig.bone_names();
    const auto rules = av::read_json(std::filesystem::path(AV_TEST_SOURCE_ROOT) /
                                     "data/rulesets/upstream-weapons.json");
    // Every agent draws over this one rig and differs only in shoulder width: one narrow, one wide.
    for (const auto& entry : rules.at("weapons")) {
        const auto id = entry.at("id").get<std::string>();
        if (weapon_action_class(id).empty() || id == "melee" || id == "headhunter" || id == "tourdeforce") continue;
        CAPTURE(id);
        const auto hold = resolve_hold(rig, id);
        CHECK(hold == weapon_hold(id));
        const auto meshes = rig.weapon(packs / ("weapon-" + id + ".pack"));
        for (const auto* motion : {"stand", "crouch", "walk"}) for (const auto* agent : {"jett", "breach"}) {
            CAPTURE(motion);
            CAPTURE(agent);
            std::array<glm::mat4, max_bones> joints{};
            auto pose = rig.pose(rig.clip_for_hold(motion, hold, false), 0., 0.f);
            rig.set_shoulders(pose, agent);
            rig.matrices(pose, joints);
            if (std::string_view(motion) == "crouch") {
                std::array<glm::mat4, max_bones> vandal{};
                rig.matrices(rig.pose(rig.clip_for_hold(motion, "vandal", false), 0., 0.f), vandal);
                // A crouched gun is held near the Vandal's height, not at standing height.
                CHECK(joints[rig.weapon_bone()][3].z < vandal[rig.weapon_bone()][3].z + 30.f);
            }
            // The game's left hand IK target: L_Weapon_HandTarget plus the L_Weapon_HandOffset
            // value along the weapon's axes, after the right hand moves to its own target. The walk
            // gait track does not carry these target bones.
            if (std::string_view(motion) != "walk") {
                const auto at = [&](std::string_view name) {
                    const auto bone = std::ranges::find(names, name);
                    REQUIRE(bone != names.end());
                    return joints[std::size_t(bone - names.begin())];
                };
                const auto target = at("L_Weapon_HandTarget");
                const auto offset = glm::vec3(glm::inverse(target) * at("L_Weapon_HandOffset")[3]);
                const auto wanted = glm::vec3(target[3]) +
                    glm::mat3(joints[rig.weapon_bone()]) * offset +
                    glm::vec3(at("R_Hand")[3] - at("R_Weapon_HandTarget")[3]);
                CHECK(glm::distance(wanted, glm::vec3(at("L_Hand")[3])) < 3.f);
            }
            // Gun vertices are stored in R_WeaponPoint space, in cm.
            const auto to_gun = glm::inverse(joints[rig.weapon_bone()]);
            for (const auto* finger : {"R_Thumb2", "R_Index2", "R_Middle2", "R_Ring2",
                                       "L_Thumb2", "L_Index2", "L_Middle2", "L_Ring2"}) {
                CAPTURE(finger);
                const auto bone = std::ranges::find(names, finger);
                REQUIRE(bone != names.end());
                const auto at = glm::vec3(to_gun * joints[std::size_t(bone - names.begin())][3]);
                float nearest = 1000.f;
                for (const auto& mesh : meshes) {
                    for (const auto& vertex : mesh.vertices) {
                        nearest = std::min(nearest, glm::distance(at, vertex.position));
                    }
                }
                CHECK(nearest < 9.f);
            }
        }
    }
}

TEST_CASE("Stock Vandal support fingers wrap around the magazine without shifting the gun or feet")
{
    using namespace av::agents;
    const auto packs = find_packs(AV_TEST_SOURCE_ROOT);
    if (packs.empty()) return;
    const Rig rig(packs / "rig.pack");
    const auto names = rig.bone_names();
    const auto bone = [&](std::string_view name) {
        const auto it = std::ranges::find(names, name);
        REQUIRE(it != names.end());
        return std::size_t(it - names.begin());
    };
    for (const auto* motion : {"stand", "walk", "run", "crouch"}) {
        CAPTURE(motion);
        auto pose = rig.pose(rig.clip_for_hold(motion, "vandal", false), .16, 0.f);
        std::array<glm::mat4, max_bones> before{}, after{};
        rig.matrices(pose, before);
        rig.grip_vandal_magazine(pose);
        rig.matrices(pose, after);
        for (const auto* name : {"R_WeaponPoint", "R_Hand", "L_Foot", "R_Foot"}) {
            CHECK(before[bone(name)] == after[bone(name)]);
        }
        const auto inv = glm::inverse(after[rig.weapon_bone()]);
        const auto finger = [&](std::string_view name) { return inv * after[bone(name)][3]; };
        // The top of the supplied magazine spans both sides of x=0 and ends near z=28 cm.
        CHECK(finger("L_Middle1").x > 1.7f);
        CHECK(finger("L_Middle2").x < -1.7f);
        CHECK(finger("L_Middle2").z > 28.f);
        CHECK(finger("L_Middle3").z < 28.f);
    }
}

TEST_CASE("Third-person upper-body locomotion moves the weapon and preserves the jump root")
{
    using namespace av::agents;
    const auto packs = find_packs(AV_TEST_SOURCE_ROOT);
    if (packs.empty()) return;
    const Rig rig(packs / "rig.pack");
    if (!rig.has_clip("upper:walk")) return;

    const auto weapon = [&](const Pose& pose) {
        std::array<glm::mat4, max_bones> joints{};
        rig.matrices(pose, joints);
        return glm::vec3(joints[rig.weapon_bone()][3]);
    };
    for (const auto* motion : {"walk", "run", "crouchWalk", "jump", "crouchJump", "land"}) {
        INFO(motion);
        REQUIRE(rig.has_clip(std::string("upper:") + motion));
        const auto clip = rig.clip_for_hold(motion, "vandal", false);
        const auto start = rig.pose(clip, 0., 0.f, 0.);
        const auto moved = rig.pose(clip, .16, 0.f, .16);
        CHECK(glm::distance(weapon(start), weapon(moved)) > .5f);
    }
    const auto jump = rig.clip_for_hold("jump", "vandal", false);
    const auto start_upper = rig.pose(jump, .2, 0.f, 0.);
    const auto later_upper = rig.pose(jump, .2, 0.f, .2);
    CHECK(start_upper.joints[0].translation == later_upper.joints[0].translation);
    CHECK(glm::distance(weapon(start_upper), weapon(later_upper)) > .5f);

    for (const auto* hold : {"vandal", "melee", "pistol"}) {
        if (!rig.has_hold(hold)) continue;
        const auto idle = rig.pose(rig.clip_for_hold("stand", hold, false), 0., 0.f);
        const auto airborne = rig.pose(rig.clip_for_hold("jump", hold, false), .2, 0.f, .2);
        const auto& grip = idle.joints[rig.weapon_bone()];
        const auto& airborne_grip = airborne.joints[rig.weapon_bone()];
        CHECK(glm::distance(grip.translation, airborne_grip.translation) < .01f);
        CHECK(std::abs(glm::dot(grip.rotation, airborne_grip.rotation)) > .9999f);
    }
}

TEST_CASE("Every gun class keeps its hold and sways while running")
{
    using namespace av::agents;
    const auto packs = find_packs(AV_TEST_SOURCE_ROOT);
    if (packs.empty()) return;
    Rig rig(packs / "rig.pack");
    if (!rig.locomotion() || !rig.locomotion()->has_upper_body()) return;
    if (!rig.drawn()) rig.set_drawn({{"drawn", nlohmann::json::object()}});
    const auto rules = av::read_json(std::filesystem::path(AV_TEST_SOURCE_ROOT) /
                                     "data/rulesets/upstream-weapons.json");
    for (const auto& entry : rules.at("weapons")) {
        const auto id = entry.at("id").get<std::string>();
        const auto hold = std::string(resolve_hold(rig, id));
        if (hold.empty() || hold == "hmg" || hold.starts_with("melee")) continue;
        CAPTURE(id);
        for (const bool ads : {false, true}) {
            CAPTURE(ads);
            // Gun position in the right hand and in the world, halfway through a second of running.
            BodyAnimation animation;
            BodyActor actor;
            actor.born = 1;
            actor.has_velocity = true;
            actor.velocity = {0, 0, 5.4f};
            actor.motion = "stand";
            std::vector<glm::vec3> gun;
            std::array<glm::mat4, max_bones> joints{};
            for (int frame = 0; frame <= 90; ++frame) {
                const double now = frame / 60.;
                const auto& pose = animate_body(animation, actor,
                    rig.clip_for_hold("run", hold, ads), hold, {}, rig, now);
                rig.matrices(pose, joints);
                if (frame >= 45) gun.emplace_back(joints[rig.weapon_bone()][3]);
            }
            float travel = 0;
            for (const auto& at : gun) travel = std::max(travel, glm::distance(at, gun.front()));
            CHECK(travel > .2f);
            // The Duel server's hit-tested pose is unchanged: a non-Vandal gun keeps its gait clip.
            if (hold != "vandal" || ads) {
                BodyAnimation server;
                BodyActor hit = actor;
                hit.hitbox_pose = true;
                animate_body(server, hit, rig.clip_for_hold("run", hold, ads), hold, {}, rig, 0.);
                CHECK(server.clip == rig.clip_for_hold("run", hold, ads));
            }
            CHECK(travel < 25.f);
            std::array<glm::mat4, max_bones> still{};
            rig.matrices(rig.pose(rig.clip_for_hold("stand", hold, ads), 0., 0.f), still);
            const auto hand = [&](const char* name) {
                const auto names = rig.bone_names();
                return std::size_t(std::ranges::find(names, name) - names.begin());
            };
            // Both hands stay where the still hold has them on the gun.
            for (const auto* name : {"R_Hand", "L_Hand"}) {
                const auto bone = hand(name);
                const auto on_gun = [&](const auto& pose) {
                    return glm::vec3(glm::inverse(pose[rig.weapon_bone()]) * pose[bone][3]);
                };
                CHECK(glm::distance(on_gun(joints), on_gun(still)) < 4.f);
            }
        }
    }
}

TEST_CASE("The blend grid keeps samples and mixes between them like Unreal")
{
    av::agents::BlendGrid grid;
    grid.half = 200;
    grid.cells = 4;
    grid.points = {{0, 0}, {200, 0}, {0, 200}, {-200, 0}, {0, -200}};
    grid.triangulate();
    CHECK(grid.triangles.size() == 4);
    std::array<float, 5> weights{};
    grid.sample({200, 0}, weights);
    CHECK(weights[1] == doctest::Approx(1));
    grid.sample({50, 50}, weights);
    CHECK(weights[0] == doctest::Approx(.5f));
    CHECK(weights[1] == doctest::Approx(.25f));
    CHECK(weights[2] == doctest::Approx(.25f));
    grid.sample({900, 0}, weights);
    CHECK(weights[1] == doctest::Approx(1));
}

TEST_CASE("Drawn movement never changes the pose the Duel server hit-tests")
{
    using namespace av::agents;
    const auto packs = find_packs(AV_TEST_SOURCE_ROOT);
    if (packs.empty()) return;
    const Rig plain(packs / "rig.pack");
    if (!plain.locomotion()) return;

    // Synthetic clips that bend every joint, so any leak into a pose is visible.
    const auto base64 = [](const std::vector<std::int16_t>& values) {
        constexpr std::string_view digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string bytes(values.size() * 2, '\0'), out;
        std::memcpy(bytes.data(), values.data(), bytes.size());
        for (std::size_t i = 0; i < bytes.size(); i += 3) {
            std::uint32_t word = 0;
            for (std::size_t n = 0; n < 3; ++n)
                word = word << 8 | (i + n < bytes.size() ? std::uint8_t(bytes[i + n]) : 0);
            for (int n = 0; n < 4; ++n)
                out += i + n <= bytes.size() ? digits[(word >> (18 - 6 * n)) & 63] : '=';
        }
        return out;
    };
    std::vector<std::int16_t> t, q;
    for (std::size_t i = 0; i < 2 * plain.animated().size(); ++i) {
        t.insert(t.end(), {0, 0, 64});
        q.insert(q.end(), {8000, 0, 0, 31770});
    }
    const nlohmann::json clip{{"frames", 2}, {"length", .667}, {"t", base64(t)}, {"q", base64(q)}};
    nlohmann::json doc{{"tScale", 64}, {"jump", {{"centre", clip}, {"north", clip}, {"south", clip},
                                                 {"east", clip}, {"west", clip}}}};
    for (const auto* name : {"stop", "landLower", "landUpper", "crouchLand", "jumpAdd", "crouchJumpAdd",
                             "crouchJump", "fall", "crouchFall", "meleeJumpAdd"}) doc[name] = clip;
    doc["blends"]["reload:ak"] = {0.0, 0.5};
    auto pack = av::assets::read_pack(packs / "rig.pack");
    const auto manifest = std::ranges::find(pack.blobs, "rig.json", &av::assets::PackedBlob::name);
    REQUIRE(manifest != pack.blobs.end());
    const auto* bytes = reinterpret_cast<const char*>(manifest->bytes.data());
    auto description = nlohmann::json::parse(bytes, bytes + manifest->bytes.size());
    auto& navigation = description.at("navigation");
    navigation["drawn"] = std::move(doc);
    for (const auto* layer : {"legs", "upper"}) {
        for (const auto* stance : {"stand", "crouch"}) {
            navigation.at(layer).at("sets").at(stance)["grid"] = {{"half", 720}, {"cells", 4}};
        }
    }
    const auto json = description.dump();
    const auto encoded = std::as_bytes(std::span(json));
    manifest->bytes.assign(encoded.begin(), encoded.end());
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "drawn-movement-test.pack";
    std::filesystem::create_directories(path.parent_path());
    av::assets::write_pack(path, pack);
    const Rig drawn(path);
    std::filesystem::remove(path);
    REQUIRE(drawn.drawn());
    if (drawn.has_clip("reload:ak")) {
        // Montage blends are drawn only: the server keeps action_weight.
        CHECK(drawn.action_weight("reload:ak", 0.) == plain.action_weight("reload:ak", 0.));
        CHECK(drawn.drawn_action_weight("reload:ak", 0.) == 1.f);
    }

    struct Step { float speed, vertical; bool grounded; float crouch; };
    const std::array steps{Step{5.4f, 0, true, 0}, Step{0, 0, true, 0}, Step{4, 4, false, 0},
        Step{4, -4, false, 0}, Step{4, 0, true, 0}, Step{0, 0, true, 0}, Step{2, -4, false, 1},
        Step{0, 0, true, 1}};
    for (const auto* hold : {"vandal", "pistol", "hmg", "melee"}) {
        CAPTURE(hold);
        BodyAnimation before, after, seen, unseen;
        GaitState gaits[4];
        bool differs = false;
        double now = 0;
        for (const auto& step : steps) {
            for (int frame = 0; frame < 12; ++frame, now += 1. / 60) {
                BodyActor actor;
                actor.born = 1;
                actor.has_velocity = true;
                actor.velocity = {0, step.vertical, step.speed};
                actor.grounded = step.grounded;
                actor.crouch = step.crouch;
                actor.motion = "stand";
                const auto run = [&](const Rig& rig, BodyAnimation& state, GaitState& gait, bool hit) {
                    actor.hitbox_pose = hit;
                    const auto name = advance_gait(gait, {}, actor.velocity, true, actor.grounded, 0,
                        actor.crouch, "stand", hold, false, true, 1, 0, now, rig, now);
                    return animate_body(state, actor, name, hold, {}, rig, now);
                };
                const auto server = run(plain, before, gaits[0], true);
                const auto same = run(drawn, after, gaits[1], true);
                CHECK(std::memcmp(&server, &same, sizeof(Pose)) == 0);
                const auto visible = run(drawn, seen, gaits[2], false);
                const auto without = run(plain, unseen, gaits[3], false);
                differs |= std::memcmp(&visible, &without, sizeof(Pose)) != 0;
                const auto rewound = snapshot_pose(plain, actor.velocity, actor.grounded, 0, actor.crouch,
                    hold, 0.f, now, -1.);
                const auto rewound_drawn = snapshot_pose(drawn, actor.velocity, actor.grounded, 0,
                    actor.crouch, hold, 0.f, now, -1.);
                CHECK(std::memcmp(&rewound, &rewound_drawn, sizeof(Pose)) == 0);
            }
        }
        CHECK(differs);
    }
}

TEST_CASE("upper-body aim pitch tilts head and weapon bone without moving feet")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent pitch test requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto pose = rig.pose(rig.clip("stand", true, false), 0, 0);
    std::array<glm::mat4, max_bones> flat{}, up{}, down{};
    rig.matrices(pose, flat);
    up = flat;
    down = flat;
    rig.apply_pitch(up, 0.6f);
    rig.apply_pitch(down, -0.6f);

    const auto world_pos = [&](const std::array<glm::mat4, max_bones>& j, unsigned bone) {
        return glm::vec3(stage({}, 0, 1, pose.ground) * j[bone][3]);
    };
    // Looking up lifts the weapon bone and tilts the head back (-Z in +Z-forward space).
    CHECK(world_pos(up, rig.weapon_bone()).y > world_pos(flat, rig.weapon_bone()).y);
    CHECK(world_pos(down, rig.weapon_bone()).y < world_pos(flat, rig.weapon_bone()).y);
    CHECK(world_pos(up, rig.head()).z < world_pos(flat, rig.head()).z);
    CHECK(world_pos(down, rig.head()).z > world_pos(flat, rig.head()).z);
    // Root/Splitter (index 2) stays stationary.
    CHECK(world_pos(up, 2).y == doctest::Approx(world_pos(flat, 2).y));
}

TEST_CASE("Moving Duel opponents animate their legs when snapshots omit the body pose")
{
    using namespace av::net;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const auto packs = find_packs(root);
    if (!std::filesystem::is_regular_file(packs / "rig.pack") ||
        !std::filesystem::is_regular_file(packs / "default.pack")) {
        MESSAGE("Duel opponent leg animation requires local agent packs");
        return;
    }
    const Rig rig(packs / "rig.pack");
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                       D3D11_SDK_VERSION, &device, nullptr, &context)));
    constexpr unsigned size = 128;
    const D3D11_TEXTURE2D_DESC color{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    Renderer renderer(device.Get(), root);
    REQUIRE(renderer.available());

    Tag key{};
    auto [client, unused] = av::net::test::connect_client(random_secret(), random_tag(), 1, key);
    Snapshot snap{1, {PlayerState{1, 0, 0}, PlayerState{2, 0, 0}}};
    snap.generation = 1;
    snap.duel.emplace();
    snap.duel->round = 1;
    snap.duel->phase = DuelPhase::fight;
    auto& opponent = snap.players[1];
    opponent.weapon.health = 10000;
    opponent.movement.position.z = -3;
    opponent.movement.grounded = true;
    snap.bodyPose = snapshot_body(opponent.id, rig, rig.pose("stand:vandal", 0, 0));
    REQUIRE(snap.bodyPose);
    const auto send = [&] {
        const auto body = encode_snapshot(snap, 0, {});
        REQUIRE_FALSE(body.empty());
        client.receive(seal(Kind::snapshot, {1, snap.tick + 1, 0}, body, key), snap.tick);
        REQUIRE(client.latest().tick == snap.tick);
    };
    send();
    const auto initial = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1}).newer;
    REQUIRE(initial);

    // A planted idle may hold the authoritative key through an omission,
    // but an authored reload must not be hidden behind that same key.
    snap.bodyPose.reset();
    snap.tick += 4;
    send();
    const auto heldIdle = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1});
    REQUIRE(heldIdle.newer == initial);
    CHECK(heldIdle.carriedLive);
    const av::MapCamera actionCamera{{0.f, 1.f, 5.f}, 0.f, 0.f};
    Instance planted{2, 1, glm::vec3(opponent.movement.position),
                     std::numbers::pi_v<float>, 1, 0, "default", "stand", "vandal"};
    planted.has_velocity = true;
    planted.grounded = true;
    planted.body_newer = heldIdle.newer;
    planted.body_carried_live = heldIdle.carriedLive;
    planted.gait_time = snap.tick * av::sim::tick_seconds;
    renderer.draw(context.Get(), target.Get(), nullptr, size, size, actionCamera, {}, false,
                  planted.gait_time, {&planted, 1});
    const auto* idleRig = renderer.posed_rig(planted.id);
    REQUIRE(idleRig);
    REQUIRE(rig.weapon_bone() < idleRig->bone_count);
    const glm::vec3 idleWeapon = glm::vec3(idleRig->joints[rig.weapon_bone()][3]);
    opponent.weapon.reload = 64;
    snap.tick += 4;
    send();
    const auto heldAction = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1});
    REQUIRE(heldAction.newer == initial);
    CHECK(heldAction.carriedLive);
    planted.body_newer = heldAction.newer;
    planted.body_carried_live = heldAction.carriedLive;
    planted.gait_time = snap.tick * av::sim::tick_seconds;
    planted.reloading = true;
    planted.reload_seconds = 1.f;
    renderer.draw(context.Get(), target.Get(), nullptr, size, size, actionCamera, {}, false,
                  planted.gait_time, {&planted, 1});
    const auto* reloadRig = renderer.posed_rig(planted.id);
    REQUIRE(reloadRig);
    CHECK(glm::length(glm::vec3(reloadRig->joints[rig.weapon_bone()][3]) - idleWeapon) > .01f);
    opponent.weapon.reload = 0;
    renderer.reset();

    // Arena live bouts use the same snapshots as hosted Duels.
    constexpr std::string_view probes[]{"Pelvis", "L_Hip", "L_Knee", "L_Foot"};
    const auto names = renderer.bone_names();
    std::array<std::size_t, std::size(probes)> bones{};
    for (std::size_t i = 0; i < bones.size(); ++i) {
        const auto found = std::ranges::find(names, probes[i]);
        REQUIRE(found != names.end());
        bones[i] = std::size_t(found - names.begin());
    }
    const av::MapCamera camera{{0.f, 1.f, 5.f}, 0.f, 0.f};
    Instance actor{2, 1, {}, std::numbers::pi_v<float>, 1, 0, "default", "stand", "vandal"};
    actor.has_velocity = true;
    opponent.movement.velocity.z = -5;
    snap.bodyPose.reset();
    constexpr Tick stride = 4;
    for (auto phase : {DuelPhase::fight, DuelPhase::death, DuelPhase::result}) {
        CAPTURE(static_cast<int>(phase));
        snap.duel->phase = phase;
        if (phase != DuelPhase::fight) {
            snap.duel->result.reason = DuelEnd::elimination;
            snap.duel->result.round = snap.duel->round;
            snap.duel->result.winner = 2;
            snap.players[0].weapon.health = 0;
        }
        opponent.movement.position.z = -3;
        renderer.reset();
        std::array<glm::quat, std::size(probes)> previous{};
        std::array<float, std::size(probes)> peak{};
        for (unsigned frame = 0; frame < 32; ++frame) {
            snap.tick += stride;
            opponent.movement.position.z += opponent.movement.velocity.z * stride * av::sim::tick_seconds;
            send();
            const auto& movement = client.latest().players[1].movement;
            actor.position = glm::vec3(movement.position);
            actor.velocity = glm::vec3(movement.velocity);
            actor.grounded = movement.grounded;
            actor.gait_time = snap.tick * av::sim::tick_seconds;
            const auto shared = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1});
            CHECK_FALSE(shared.newer);
            actor.body_older = shared.older;
            actor.body_newer = shared.newer;
            actor.body_fraction = shared.fraction;
            renderer.draw(context.Get(), target.Get(), nullptr, size, size, camera, {}, false,
                          actor.gait_time, {&actor, 1});
            const auto* posed = renderer.posed_rig(actor.id);
            REQUIRE(posed);
            for (std::size_t i = 0; i < bones.size(); ++i) {
                const auto rotation = glm::normalize(glm::quat_cast(posed->joints[bones[i]]));
                if (frame >= 10) {
                    const float cosine = std::clamp(std::abs(glm::dot(rotation, previous[i])), 0.f, 1.f);
                    peak[i] = std::max(peak[i], 2.f * std::acos(cosine));
                }
                previous[i] = rotation;
            }
        }
        for (std::size_t i = 0; i < bones.size(); ++i) {
            MESSAGE(probes[i] << " peak adjacent-frame rotation " << peak[i] << " rad");
            CHECK(peak[i] > .01f);
        }
        const auto between = client.remote_body(opponent.id,
            {snap.tick - stride / 2, 0, snap.tick + 1, snap.tick + 1 - stride});
        CHECK_FALSE(between.newer);

    }

    // A stationary survivor may hold a result pose, while a corpse
    // retains its last pose even with residual velocity in the snapshot.
    for (auto phase : {DuelPhase::death, DuelPhase::result}) {
        snap.duel->phase = phase;
        opponent.weapon.health = 10000;
        snap.duel->result.winner = 2;
        snap.players[0].weapon.health = 0;
        opponent.movement.velocity = {};
        ++snap.tick;
        send();
        const auto idle = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1});
        CHECK(idle.newer == initial);
        CHECK_FALSE(idle.carriedLive);
        opponent.weapon.health = 0;
        snap.duel->result.winner = 1;
        snap.players[0].weapon.health = 10000;
        opponent.movement.velocity.z = -5;
        ++snap.tick;
        send();
        const auto corpse = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1});
        CHECK(corpse.newer == initial);
        CHECK_FALSE(corpse.carriedLive);
    }
}

TEST_CASE("Repeated snapshot body keys cannot freeze a walking agent")
{
    using namespace av::net;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const auto packs = find_packs(root);
    if (!std::filesystem::is_regular_file(packs / "rig.pack") ||
        !std::filesystem::is_regular_file(packs / "default.pack")) {
        MESSAGE("Snapshot gait regression requires local agent packs");
        return;
    }
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                       D3D11_SDK_VERSION, &device, nullptr, &context)));
    constexpr unsigned size = 64;
    const D3D11_TEXTURE2D_DESC color{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    Renderer renderer(device.Get(), root);
    REQUIRE(renderer.available());
    const Rig rig(packs / "rig.pack");
    const auto names = rig.bone_names();
    const auto foot = std::size_t(std::ranges::find(names, "L_Foot") - names.begin());
    REQUIRE(foot < names.size());

    Tag key{};
    auto [client, unused] = av::net::test::connect_client(random_secret(), arenaRoomId, 10, key);
    Snapshot snap{1, {PlayerState{1, 0, 0}, PlayerState{2, 0, 0}}};
    snap.generation = 1;
    snap.duel.emplace();
    snap.duel->round = 1;
    snap.duel->phase = DuelPhase::fight;
    snap.duel->weapon = snap.duel->otherWeapon = "vandal";
    snap.duel->map = "ascent";
    auto& opponent = snap.players[1];
    opponent.weapon.health = 10000;
    opponent.movement.grounded = true;
    opponent.movement.velocity.z = -2.97;
    const av::MapCamera camera{{0.f, 1.f, 5.f}, 0.f, 0.f};
    const auto registry = av::read_json(root / "data/rulesets/upstream-weapons.json");
    for (const auto& entry : registry.at("weapons")) {
        const auto weapon = entry.at("id").get<std::string>();
        CAPTURE(weapon);
        const auto hold = resolve_hold(rig, weapon);
        snap.bodyPose = snapshot_body(opponent.id, rig, rig.pose(rig.clip_for_hold("stand", hold, false), 0, 0));
        REQUIRE(snap.bodyPose);
        for (const std::string_view mode : {"Duel", "observed Duel", "Deathmatch", "observed Deathmatch"}) {
            CAPTURE(mode);
            const bool observed = mode.starts_with("observed");
            snap.arenaWaiting = observed;
            snap.deathmatchActive = mode.ends_with("Deathmatch");
            renderer.reset();
            Instance actor{2, 1, {}, std::numbers::pi_v<float>, 1, 0, "default", "stand", weapon};
            actor.has_velocity = true;
            glm::vec3 previous{};
            float peak = 0;
            for (unsigned frame = 0; frame < 24; ++frame) {
                // Deathmatch has no shared body key. Duel can send the same pose on every tick.
                snap.tick += 4;
                opponent.movement.position.z = -2 + frame * 4 * av::sim::tick_seconds * -2.97;
                if (snap.deathmatchActive) snap.deathmatch = {{opponent, 1}};
                else snap.deathmatch.clear();
                const auto body = encode_snapshot(snap, 0, {});
                REQUIRE_FALSE(body.empty());
                client.receive(seal(observed ? Kind::arenaView : Kind::snapshot,
                                    {10, snap.tick + 1, observed ? 1u : 0u}, body, key), snap.tick);
                REQUIRE(client.latest().tick == snap.tick);
                CHECK(client.watching() == (observed ? 1u : 0u));
                const auto& movement = snap.deathmatchActive ? client.latest().deathmatch.at(0).player.movement
                    : client.latest().players[1].movement;
                actor.position = glm::vec3(movement.position);
                actor.velocity = glm::vec3(movement.velocity);
                actor.grounded = movement.grounded;
                actor.gait_time = snap.tick * av::sim::tick_seconds;
                const auto shared = client.remote_body(opponent.id, {snap.tick, 0, snap.tick + 1, snap.tick + 1});
                REQUIRE(bool(shared.newer) == !snap.deathmatchActive);
                actor.body_older = shared.older;
                actor.body_newer = shared.newer;
                actor.body_fraction = shared.fraction;
                actor.body_carried_live = shared.carriedLive;
                renderer.draw(context.Get(), target.Get(), nullptr, size, size, camera, {}, false,
                              actor.gait_time, {&actor, 1});
                const auto* posed = renderer.posed_rig(actor.id);
                REQUIRE(posed);
                const glm::vec3 current(posed->joints[foot][3]);
                if (frame > 14) peak = std::max(peak, glm::distance(current, previous));
                previous = current;
            }
            CHECK(peak > .01f);
        }
    }
}

TEST_CASE("3P navigation transition fades match TP_Core_AnimGraph_v2")
{
    using namespace av::agents;
    const auto death = navigation_transition_fade("run:vandal", "death", true);
    CHECK(death.duration == doctest::Approx(.05f));
    CHECK(death.linear);

    const auto fall_land = navigation_transition_fade("fall:vandal", "land:vandal", false);
    CHECK(fall_land.duration == doctest::Approx(.05f));
    CHECK_FALSE(fall_land.linear);

    const auto land_jump = navigation_transition_fade("land:vandal", "jump:vandal", false);
    CHECK(land_jump.duration == doctest::Approx(0.f));

    const auto jump_fall = navigation_transition_fade("jump:vandal", "fall:vandal", false);
    CHECK(jump_fall.duration == doctest::Approx(.25f));
    CHECK_FALSE(jump_fall.linear);

    const auto move_idle = navigation_transition_fade("run:vandal", "stand:vandal", false);
    CHECK(move_idle.duration == doctest::Approx(.075f));
    CHECK_FALSE(move_idle.linear);

    const auto idle_move = navigation_transition_fade("stand:vandal", "walk:vandal", false);
    CHECK(idle_move.duration == doctest::Approx(.20f));
    CHECK_FALSE(idle_move.linear);

    const auto move_jump = navigation_transition_fade("run:vandal", "jump:vandal", false);
    CHECK(move_jump.duration == doctest::Approx(.20f));
    CHECK_FALSE(move_jump.linear);
}

TEST_CASE("all Duel weapons have 3P packs and missing weapon or skin falls back to stock")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent weapon audit requires aimval_import --agents");
        return;
    }
    std::set<std::string, std::less<>> available;
    for (const auto& entry : fs::directory_iterator(content)) {
        const auto name = entry.path().stem().string();
        if (entry.path().extension() == ".pack" && name.starts_with("weapon-")) {
            available.insert(name.substr(7));
        }
    }
    const Rig rig(content / "rig.pack");
    const auto duels = av::read_json(fs::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/duels.json");
    std::vector<std::string> all_duel_weapons;
    for (const auto& tier : duels.at("loadouts")) {
        for (const auto& w : tier.at("weapons")) {
            const auto id = w.get<std::string>();
            all_duel_weapons.push_back(id);
            INFO("Duel weapon ", id);
            CHECK(available.contains(id));
            CHECK(resolve_weapon_pack(available, id, id) == id);
            const auto meshes = rig.weapon(content / ("weapon-" + id + ".pack"));
            CHECK_FALSE(meshes.empty());
            if (id == "warden" || id == "bandit") {
                for (const auto& mesh : meshes) {
                    CHECK_FALSE(mesh.vertices.empty());
                    CHECK_FALSE(mesh.indices.empty());
                    REQUIRE_FALSE(mesh.albedo.mips.empty());
                    CHECK(mesh.albedo.mips.front().width > 1);
                }
            }
        }
    }
    const auto pos = [&](std::string_view id) {
        return std::find(all_duel_weapons.begin(), all_duel_weapons.end(), id);
    };
    REQUIRE(pos("bandit") != all_duel_weapons.end());
    REQUIRE(pos("warden") != all_duel_weapons.end());
    CHECK(pos("ghost") < pos("bandit"));
    CHECK(pos("bandit") < pos("sheriff"));
    CHECK(pos("guardian") < pos("warden"));
    CHECK(pos("warden") < pos("phantom"));
    CHECK(pos("phantom") < pos("vandal"));
    CHECK(resolve_weapon_pack(available, "prelude-chaos-vandal-blue", "vandal") ==
          (available.contains("prelude-chaos-vandal-blue") ? "prelude-chaos-vandal-blue" : "vandal"));
    CHECK(resolve_weapon_pack(available, "prelude-chaos-vandal-blue") ==
          (available.contains("prelude-chaos-vandal-blue") ? "prelude-chaos-vandal-blue" : "vandal"));
    available.erase("melee");
    CHECK(resolve_weapon_pack(available, "melee", "classic") == "classic");
    CHECK(resolve_weapon_pack(available, "melee").empty());
    CHECK(resolve_weapon_pack(available, "", "").empty());
}

TEST_CASE("Every ruleset weapon selects its own 3P hold and action clips")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    struct Families {
        std::string_view hold, action;
    };
    const std::map<std::string_view, Families> expected{
        {"ares", {"lmg", "lmg"}}, {"bandit", {"pistol", "compact"}},
        {"bladestorm", {"melee", ""}}, {"bucky", {"pumpshotgun", "pumpshotgun"}},
        {"bulldog", {"burst", "burst"}}, {"classic", {"pistol", "basepistol"}},
        {"frenzy", {"autopistol", "autopistol"}}, {"ghost", {"luger", "luger"}},
        {"guardian", {"dmr", "dmr"}}, {"headhunter", {"headhunter", "revolver"}},
        {"judge", {"autoshotgun", "autoshotgun"}}, {"marshal", {"leversniper", "leversniper"}},
        {"melee", {"melee_tactical", "melee"}}, {"odin", {"hmg", "hmg"}},
        {"operator", {"boltsniper", "boltsniper"}}, {"outlaw", {"doublesniper", "doublesniper"}},
        {"phantom", {"carbine", "carbine"}}, {"sheriff", {"revolver", "revolver"}},
        {"shorty", {"slim", "slim"}}, {"spectre", {"mp5", "mp5"}},
        {"stinger", {"vector", "vector"}}, {"tourdeforce", {"tourdeforce", "boltsniper"}},
        {"vandal", {"vandal", "ak"}}, {"warden", {"battlerifle", "battlerifle"}},
    };
    const auto root = fs::path(AV_TEST_SOURCE_ROOT);
    const auto rules = av::read_json(root / "data/rulesets/upstream-weapons.json");
    std::set<std::string, std::less<>> weapons;
    for (const auto& entry : rules.at("weapons")) {
        const auto id = entry.at("id").get<std::string>();
        CAPTURE(id);
        REQUIRE(weapons.insert(id).second);
        REQUIRE(expected.contains(id));
        CHECK(weapon_hold(id) == expected.at(id).hold);
        CHECK(weapon_action_class(id) == expected.at(id).action);
    }
    REQUIRE(weapons.size() == expected.size());

    const av::import::Sources sources(root, false);
    if (!sources.agents().contains("rig")) {
        MESSAGE("3P clip audit requires the local rig importer inputs");
        return;
    }
    const auto path = fs::path(AV_TEST_SCRATCH) / "weapon-anim-audit/rig.pack";
    fs::create_directories(path.parent_path());
    const auto input = sources.agent("rig");
    av::assets::write_pack(path, input.build(input.key()));
    const Rig rig(path);
    CHECK(resolve_hold(rig, "bandit") == "pistol");
    CHECK(resolve_weapon_pack({"vandal", "melee"}, "bladestorm", "bladestorm").empty());
    const bool local_reload_clips = rig.has_clip("reload:ak");
    const bool local_equip_clips = rig.has_clip("equip:ak");
    if (!local_reload_clips || !local_equip_clips) {
        MESSAGE("Local action overlays are absent; hold and action family mappings are still checked");
    }
    constexpr std::string_view gait[] = {
        "stand", "crouch", "jump", "fall", "crouchJump", "crouchFall", "land",
        "walk", "walkE", "walkESE", "walkNE", "walkNW", "walkS", "walkSE", "walkSW", "walkW", "walkWSW",
        "run", "runE", "runS", "runW", "crouchWalk", "crouchWalkE", "crouchWalkS", "crouchWalkW",
    };
    for (const auto& [id, families] : expected) {
        CAPTURE(id);
        const auto hold = resolve_hold(rig, id);
        REQUIRE(hold == families.hold);
        for (const auto motion : gait) {
            CAPTURE(motion);
            for (const bool ads : {false, true}) {
                const auto key = std::string(motion) + ":" + std::string(hold);
                const auto aimed = key + ":ads";
                CHECK(rig.clip_for_hold(motion, hold, ads) == (ads && rig.has_clip(aimed) ? aimed : key));
            }
        }
        const auto action = std::string(families.action);
        const auto reload = "reload:" + action;
        const bool reloadable = !action.empty() && action != "melee";
        if (local_reload_clips || !reloadable) {
            CHECK(select_reload_clip(rig, id) == (reloadable ? reload : ""));
        }
        const auto equip = "equip:" + action;
        if (local_equip_clips || action.empty()) {
            CHECK(select_equip_clip(rig, id, false) == (action.empty() ? "" : equip));
        }
        if (!local_equip_clips || action.empty()) continue;
        const auto fast = "equipfast:" + (id == "bandit" ? std::string("luger") :
            id == "warden" ? std::string("carbine") : action);
        CHECK(select_equip_clip(rig, id, true) == fast);
        if (id == "melee") {
            CHECK_FALSE(select_melee_attack_clip(rig, 0, false).empty());
            continue;
        }
        const auto fire_class = id == "bandit" ? std::string("luger") : id == "warden" ? std::string("ak") :
            id == "headhunter" ? std::string("headhunter") : action;
        const auto fire = "fire:" + fire_class;
        const auto scoped = "firezoomed:" + fire_class;
        const bool sniper = action == "boltsniper" || action == "leversniper" || action == "doublesniper";
        CHECK(select_fire_clip(rig, id, false) == fire);
        CHECK(select_fire_clip(rig, id, true) == (sniper ? scoped : fire));
        REQUIRE(rig.clip_duration(fire) > 0.);
        const auto base = rig.pose(rig.clip_for_hold("stand", hold, false), 0.0, 0.f);
        const auto shot = rig.overlay_upper(base, fire, .07, rig.action_weight(fire, .07));
        CHECK(std::ranges::any_of(rig.animated(), [&](const auto bone) {
            const auto& a = base.joints[bone];
            const auto& b = shot.joints[bone];
            return glm::distance(a.translation, b.translation) > .001f ||
                std::abs(glm::dot(glm::normalize(a.rotation), glm::normalize(b.rotation))) < .99999f;
        }));
        const auto pelvis = std::ranges::find(rig.bone_names(), "Pelvis") - rig.bone_names().begin();
        CHECK(shot.joints[pelvis].translation == base.joints[pelvis].translation);
        CHECK(shot.joints[pelvis].rotation == base.joints[pelvis].rotation);
    }
}

TEST_CASE("queued agent keeps its held weapon and skin IDs")
{
    av::agents::Instance queued;
    {
        std::string skin = "kuronami";
        std::string stock = "melee";
        av::agents::Instance submitted;
        submitted.skin = skin;
        submitted.stock_weapon = stock;
        queued = std::move(submitted);
        skin = "changed";
        stock = "vandal";
    }
    CHECK(queued.skin == "kuronami");
    CHECK(queued.stock_weapon == "melee");
}

TEST_CASE("remote skin uses its own 3P pack, falls back to stock and carries no VFX")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto repo_agents = fs::path(AV_TEST_SOURCE_ROOT) / "content/agents";
    const auto pack_agents = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    const auto rig_folder = fs::is_regular_file(pack_agents / "rig.pack") ? pack_agents
        : fs::is_regular_file(repo_agents / "rig.pack") ? repo_agents : fs::path{};
    if (rig_folder.empty()) {
        MESSAGE("Agent skin audit requires aimval_import --skins");
        return;
    }
    const auto skin_file = [&](const fs::path& folder) {
        return folder / ("weapon-prelude-chaos-vandal-blue.pack");
    };
    const auto pack_file = fs::is_regular_file(skin_file(pack_agents)) ? skin_file(pack_agents)
        : skin_file(repo_agents);
    std::set<std::string, std::less<>> stock;
    for (const auto* id : {"vandal", "phantom", "classic"}) {
        stock.insert(id);
    }
    constexpr std::string_view skin = "prelude-chaos-vandal-blue";

    // A viewer without the opponent's local pack uses the stock weapon silently.
    CHECK(resolve_skin_pack(stock, skin, "vandal", "vandal") == "vandal");
    CHECK(resolve_skin_pack(stock, skin, "classic", "classic") == "classic");
    CHECK(resolve_skin_pack(stock, "", "vandal", "vandal") == "vandal");

    auto available = stock;
    available.insert(std::string(skin));
    CHECK(resolve_skin_pack(available, skin, "vandal", "vandal") == skin);
    // A skin for another slot never replaces that slot's base weapon.
    CHECK(resolve_skin_pack(available, skin, "classic", "classic") == "classic");
    CHECK(resolve_skin_pack(available, skin, "melee", "melee").empty());
    // Melee skins match the melee slot; ability weapons never fall back to vandal when present.
    available.insert("melee");
    available.insert("ruined-king-blade-green");
    available.insert("headhunter");
    available.insert("tourdeforce");
    available.insert("bladestorm");
    CHECK(resolve_skin_pack(available, "ruined-king-blade-green", "melee", "melee") ==
          "ruined-king-blade-green");
    CHECK(resolve_skin_pack(available, skin, "melee", "melee") == "melee");
    CHECK(resolve_skin_pack(available, "headhunter", "melee", "melee") == "melee");
    CHECK(resolve_skin_pack(available, "bladestorm", "melee", "melee") == "melee");
    CHECK_FALSE(skin_matches_slot("bladestorm", "melee", "melee"));
    CHECK(resolve_skin_pack(available, "default", "melee", "melee") == "melee");
    CHECK(resolve_weapon_pack(available, "headhunter", "headhunter") == "headhunter");
    CHECK(resolve_weapon_pack(available, "tourdeforce", "tourdeforce") == "tourdeforce");
    CHECK(weapon_hold("headhunter") == "headhunter");
    CHECK(weapon_hold("tourdeforce") == "tourdeforce");
    CHECK(weapon_hold("phantom") == "carbine");
    CHECK(weapon_hold("bulldog") == "burst");
    CHECK(weapon_hold("guardian") == "dmr");
    CHECK(weapon_hold("warden") == "battlerifle");
    CHECK(weapon_hold("spectre") == "mp5");
    CHECK(weapon_hold("stinger") == "vector");
    CHECK(weapon_hold("ares") == "lmg");
    CHECK(weapon_hold("odin") == "hmg");
    CHECK(weapon_hold("operator") == "boltsniper");
    CHECK(weapon_hold("marshal") == "leversniper");
    CHECK(weapon_hold("outlaw") == "doublesniper");
    CHECK(weapon_hold("bucky") == "pumpshotgun");
    CHECK(weapon_hold("judge") == "autoshotgun");
    CHECK(weapon_hold("champions-2024-blade") == "melee_sword");
    CHECK(weapon_hold("champions-2024-jade-sword") == "melee_sword");
    CHECK(weapon_hold("onimaru-kunitsuna-standard") == "melee_sword");
    CHECK(weapon_hold("ruined-king-blade-green") == "melee_sword");
    CHECK(weapon_hold("prime-axe") == "melee_aggressive");
    CHECK(weapon_hold("soulstrife") == "melee_aggressive");
    CHECK(weapon_hold("xenohunter-knife") == "melee_tactical");
    CHECK(weapon_hold("phaseguard-splitter") == "melee_tactical");
    CHECK(weapon_hold("champions-2021-karambit") == "melee_fury");
    CHECK(weapon_hold("blackmarket-butterfly") == "melee_fury");
    CHECK(weapon_hold("rgx-11z-pro-firefly-standard") == "melee_fury");
    CHECK(weapon_hold("prime-kunai") == "melee_fury");
    CHECK(weapon_hold("silkleaf-fan") == "melee_fury");
    CHECK(weapon_hold("vct-2026-sigil-standard") == "melee_fury");
    CHECK(weapon_hold("melee") == "melee_tactical");
    CHECK(weapon_hold("knife") == "melee_tactical");
    CHECK(weapon_action_class("headhunter") == "revolver");
    CHECK(weapon_action_class("tourdeforce") == "boltsniper");

    if (!fs::is_regular_file(pack_file)) {
        MESSAGE("Prelude 3P skin pack is not imported; run aimval_import --skins");
        return;
    }
    const auto pack = av::assets::read_pack(pack_file);
    const auto mesh_blob = std::ranges::find(pack.blobs, "mesh.json", &av::assets::PackedBlob::name);
    REQUIRE(mesh_blob != pack.blobs.end());
    const auto text = std::string_view(reinterpret_cast<const char*>(mesh_blob->bytes.data()),
                                      mesh_blob->bytes.size());
    const auto manifest = nlohmann::json::parse(text);
    // Packs imported since 2026-12-28 carry the magazine as its own part after the same two.
    const bool magazine = manifest.at("parts").size() == 3;
    REQUIRE(manifest.at("parts").size() == (magazine ? 3 : 2));
    if (magazine) CHECK(manifest.at("parts")[2].at("name") == "magazine");
    CHECK(manifest.at("parts")[0].at("name") == "body");
    CHECK(manifest.at("parts")[1].at("name") == "decal");
    CHECK(manifest.at("parts")[1].at("alphaCutoff").get<float>() > 0.f);
    for (const auto& part : manifest.at("parts")) {
        const auto name = part.at("name").get<std::string>();
        CHECK(name.find("emissive") == std::string::npos);
        CHECK(name.find("vfx") == std::string::npos);
    }
    for (const auto& blob : pack.blobs) {
        CHECK(blob.name.find("vfx") == std::string::npos);
        CHECK(blob.name.find("emissive") == std::string::npos);
        CHECK(blob.name.find("audio") == std::string::npos);
        CHECK(blob.name.find("muzzle") == std::string::npos);
        CHECK(blob.name.find("tracer") == std::string::npos);
    }
    const Rig rig(rig_folder / "rig.pack");
    const auto parts = rig.weapon(pack_file);
    REQUIRE(parts.size() == manifest.at("parts").size());
    if (magazine) CHECK(parts[2].vertices.size() == 856);
    CHECK(parts[0].alpha_cutoff == 0.f);
    CHECK_FALSE(parts[0].double_sided);
    CHECK(parts[1].alpha_cutoff == doctest::Approx(.3333f));
    CHECK(parts[1].double_sided);
    CHECK(parts[0].vertices.size() == 13247);
    CHECK(parts[1].vertices.size() == 112);
    CHECK(weapon_mesh_has_surface(parts) == (manifest.at("posScale").get<float>() > 1.f));

    const auto vm_folder = rig_folder.parent_path() / "viewmodels";
    REQUIRE(fs::is_directory(vm_folder));
    const auto vandalParts = rig.weapon_from_viewmodel(
        vm_folder / "default-vandal.pack", "default-vandal", false);
    REQUIRE(vandalParts.size() == 2);
    CHECK(vandalParts[1].indices.size() == 1076 * 3);
    CHECK_FALSE(vandalParts[1].vertices.empty());
    REQUIRE(fs::is_regular_file(vm_folder / "blackthorn-vandal-blue.pack"));
    const auto bt = rig.weapon_from_viewmodel(
        vm_folder / "blackthorn-vandal-blue.pack", "blackthorn-vandal-blue", false);
    REQUIRE(bt.size() >= 3);
    for (const auto& mesh : bt) {
        CHECK_FALSE(mesh.vertices.empty());
        CHECK_FALSE(mesh.indices.empty());
        REQUIRE_FALSE(mesh.albedo.mips.empty());
        CHECK(mesh.albedo.mips.front().width > 1);
        CHECK(mesh.albedo.mips.front().height > 1);
    }
    REQUIRE(fs::is_regular_file(vm_folder / "xenohunter-knife.pack"));
    const auto xk = rig.weapon_from_viewmodel(
        vm_folder / "xenohunter-knife.pack", "xenohunter-knife", true);
    CHECK_FALSE(xk.empty());
    for (const auto& mesh : xk) {
        CHECK_FALSE(mesh.vertices.empty());
        CHECK_FALSE(mesh.indices.empty());
        REQUIRE_FALSE(mesh.albedo.mips.empty());
        CHECK(mesh.albedo.mips.front().width > 1);
        CHECK(mesh.albedo.mips.front().height > 1);
    }
    if (fs::is_regular_file(vm_folder / "kuronami.pack")) {
        CHECK_THROWS(rig.weapon_from_viewmodel(vm_folder / "kuronami.pack", "kuronami", true));
    }
    for (const char* bfly : {"blackmarket-butterfly", "orange-butterfly", "rgx-11z-pro-firefly-standard"}) {
        const auto p = vm_folder / (std::string(bfly) + ".pack");
        if (!fs::is_regular_file(p)) continue;
        INFO("Butterfly melee pack ", std::string_view(bfly));
        const auto meshes = rig.weapon_from_viewmodel(p, bfly, true);
        CHECK_FALSE(meshes.empty());
        for (const auto& mesh : meshes) {
            CHECK_FALSE(mesh.vertices.empty());
            CHECK_FALSE(mesh.indices.empty());
        }
    }
    for (const char* sword : {"champions-2024-blade", "champions-2024-jade-sword", "onimaru-kunitsuna-standard"}) {
        const auto p = vm_folder / (std::string(sword) + ".pack");
        if (!fs::is_regular_file(p)) continue;
        INFO("Sword melee pack ", std::string_view(sword));
        const auto meshes = rig.weapon_from_viewmodel(p, sword, true);
        CHECK_FALSE(meshes.empty());
        for (const auto& mesh : meshes) {
            CHECK_FALSE(mesh.vertices.empty());
            CHECK_FALSE(mesh.indices.empty());
        }
    }
    const av::import::Sources sources(AV_TEST_SOURCE_ROOT, false);
    std::size_t loaded_all = 0;
    for (const auto& entry : fs::directory_iterator(vm_folder)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".pack") continue;
        const auto id = entry.path().stem().string();
        if (id == "kuronami" || id == "jett" || id == "bladestorm" || id == "viewmodel" ||
            id == "native-held-rifles" || id == "evori-familiar" ||
            id.find("jettview") != id.npos || id.ends_with("-jett") ||
            id.find("player-arms") != id.npos ||
            id.find("-kit") != id.npos || id.find("-fx") != id.npos || id.find("-mvp") != id.npos ||
            id.starts_with("smoke-")) {
            continue;
        }
        const bool is_melee = id == "knife" || skin_matches_slot(id, "melee", "melee");
        INFO("3P viewmodel load audit: ", id, " melee=", is_melee);
        std::vector<Mesh> meshes;
        try {
            meshes = rig.weapon_from_viewmodel(entry.path(), id, is_melee);
        } catch (const std::runtime_error& error) {
            if (!is_melee || std::string_view(error.what()) != "Dual melee viewmodel is unsupported in 3P") throw;
            const auto name = "weapon-" + id + ".pack";
            auto model = pack_agents / name;
            if (!fs::is_regular_file(model)) model = repo_agents / name;
            if (!fs::is_regular_file(model)) {
                REQUIRE(sources.has_skin3p(id));
                model = fs::path(AV_TEST_SCRATCH) / "dual-melee-audit" / name;
                fs::create_directories(model.parent_path());
                const auto input = sources.skin3p(id);
                av::assets::write_pack(model, input.build(input.key()));
            }
            const auto meshes = rig.weapon(model);
            REQUIRE(weapon_mesh_has_surface(meshes));
            for (const auto& mesh : meshes) {
                for (const auto& vertex : mesh.vertices) {
                    CHECK(vertex.joints[0] == rig.weapon_bone());
                }
            }
            MESSAGE("Dual melee 3P surface verified: ", id);
            continue;
        }
        CHECK_FALSE(meshes.empty());
        ++loaded_all;
    }
    CHECK(loaded_all > 50);
    REQUIRE(fs::is_regular_file(vm_folder / "headhunter.pack"));
    const auto hh = rig.weapon_from_viewmodel(
        vm_folder / "headhunter.pack", "headhunter", false);
    CHECK_FALSE(hh.empty());
    bool hh_textured = false;
    for (const auto& mesh : hh) {
        CHECK_FALSE(mesh.vertices.empty());
        CHECK_FALSE(mesh.indices.empty());
        REQUIRE_FALSE(mesh.albedo.mips.empty());
        if (mesh.albedo.mips.front().width > 1 && mesh.albedo.mips.front().height > 1) {
            hh_textured = true;
        }
    }
    CHECK(hh_textured);
}

TEST_CASE("melee follows the visible 3P weapon pack into the armed gait clip")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent melee alignment test requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    const std::set<std::string, std::less<>> weapons{"vandal", "classic"};
    CHECK(resolve_weapon_pack(weapons, "melee", {}).empty());
    CHECK(resolve_weapon_pack(weapons, "knife", {}).empty());
    // A real melee pack uses the knife hold (the game's melee idle), not the unarmed pose.
    const std::set<std::string, std::less<>> knife_available{"vandal", "melee"};
    REQUIRE(resolve_weapon_pack(knife_available, "melee", {}) == "melee");
    CHECK(resolve_weapon_pack(knife_available, "knife", {}) == "melee");
    CHECK(skin_matches_slot("reaver-butterfly-knife-standard", "knife"));
    CHECK(hold_weapon("knife", "reaver-butterfly-knife-standard", true) ==
          "reaver-butterfly-knife-standard");
    GaitState unarmed;
    CHECK(advance_gait(unarmed, {0, 0, 0}, {0, 0, 0}, true, true, 0, 0,
        "stand", "melee", false, true, 1, 1, 1.0, rig) == "stand:melee_tactical");
    GaitState sidearm;
    CHECK(advance_gait(sidearm, {0, 0, 0}, {0, 0, 0}, true, true, 0, 0,
        "stand", "classic", false, true, 1, 1, 1.0, rig) == "stand:pistol");
    GaitState revolver;
    CHECK(advance_gait(revolver, {0, 0, 0}, {0, 0, 0}, true, true, 0, 0,
        "walk", "sheriff", false, true, 1, 1, 1.0, rig) == "walk:revolver");
    // The crouched gait keeps the hold.
    CHECK(rig.has_hold("pistol"));
    CHECK(rig.has_hold("melee_tactical"));
    CHECK_NOTHROW((void)rig.pose("walk:pistol", .3, 1.f));
    CHECK(weapon_hold("prelude-chaos-vandal-blue") == "vandal");
    CHECK(weapon_hold("phantom") == "carbine");
}


TEST_CASE("local KAY/O pack loads on the runtime rig and carries a team mask")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    const auto local = fs::path(AV_TEST_SOURCE_ROOT) / "assets-local/content/agents/kayo.pack";
    if (!fs::is_regular_file(local)) {
        MESSAGE("Extracted mesh check requires aimval_import --agent-rig");
        return;
    }
    const auto rig = Rig(content / "rig.pack");
    const auto kayo_pack = av::assets::read_pack(local);
    const auto parse_blob = [](const std::vector<std::byte>& bytes) {
        const auto* text = reinterpret_cast<const char*>(bytes.data());
        return nlohmann::json::parse(text, text + bytes.size());
    };
    const auto mesh_blob = std::ranges::find(kayo_pack.blobs, "mesh.json", &av::assets::PackedBlob::name);
    REQUIRE(mesh_blob != kayo_pack.blobs.end());
    const auto description = parse_blob(mesh_blob->bytes);
    if (!description.contains("mask")) {
        MESSAGE("Staged kayo.pack is the upstream mesh without a tint mask");
        return;
    }
    const auto mesh = rig.mesh(local);
    CHECK(mesh.vertices.size() > 8000);
    CHECK_FALSE(mesh.mask.mips.empty());
    CHECK(mesh.mask.mips.front().width > 1);
    CHECK(mesh.mask.mips.front().height > 1);
    CHECK(mesh.inverse_bind.size() <= max_bones);
}

TEST_CASE("KAY/O face config loads and atlas UV math maps frames to grid cells")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto config = load_kayo_face_config(root);
    CHECK(config.columns == 8);
    CHECK(config.rows == 4);
    CHECK(config.visor_uv_seed.x == doctest::Approx(0.806f));
    CHECK(config.visor_uv_seed.y == doctest::Approx(0.4165f));
    CHECK(config.visor_triangles == 67);
    CHECK(config.visor_vertices == 44);
    CHECK(config.sphere_center.x == doctest::Approx(0.f));
    CHECK(config.sphere_center.y == doctest::Approx(-4.97f));
    CHECK(config.sphere_center.z == doctest::Approx(6.78f));
    CHECK(config.sphere_radius == doctest::Approx(9.35f));
    CHECK(config.face_arc.x == doctest::Approx(13.5f));
    CHECK(config.face_arc.y == doctest::Approx(10.0f));
    CHECK(config.glitch_hz == doctest::Approx(10.f));
    CHECK(config.glitch_uv_scale == doctest::Approx(0.015f));
    CHECK(find_kayo_face_atlas(root, config.atlas_path).has_value());

    const auto uv0 = face_frame_uv(0, config.columns, config.rows);
    CHECK(uv0.x == doctest::Approx(0.f));
    CHECK(uv0.y == doctest::Approx(0.f));

    const auto uv9 = face_frame_uv(9, config.columns, config.rows);
    CHECK(uv9.x == doctest::Approx(1.f / 8.f));
    CHECK(uv9.y == doctest::Approx(1.f / 4.f));

    const auto uv31 = face_frame_uv(31, config.columns, config.rows);
    CHECK(uv31.x == doctest::Approx(7.f / 8.f));
    CHECK(uv31.y == doctest::Approx(3.f / 4.f));

    const auto& idle = config.state(FaceState::idle);
    CHECK(face_frame_index(idle, 0.0) == idle.start_frame);
    CHECK(face_frame_index(idle, 1.0 / idle.fps) == idle.start_frame + 1);
    const auto& death = config.state(FaceState::death);
    CHECK(face_frame_index(death, 10.0) == death.start_frame + death.frame_count - 1);

    const auto g0 = face_glitch_uv(idle, config.glitch_hz, config.glitch_uv_scale, 0.01, 1);
    const auto g1 = face_glitch_uv(idle, config.glitch_hz, config.glitch_uv_scale, 0.05, 1);
    const auto g2 = face_glitch_uv(idle, config.glitch_hz, config.glitch_uv_scale, 0.11, 1);
    CHECK(g0.x == doctest::Approx(g1.x));
    CHECK(g0.y == doctest::Approx(g1.y));
    CHECK((g0.x != g2.x || g0.y != g2.y));
}

TEST_CASE("KAY/O face state machine transitions across idle, fire, ADS, hit react and death")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto config = load_kayo_face_config(root);
    FaceRuntime rt;

    CHECK(step_face_state(rt, config, 1.00, 1, false, false, false, false) == FaceState::idle);
    CHECK(step_face_state(rt, config, 1.10, 1, true, false, false, false) == FaceState::ads);
    CHECK(step_face_state(rt, config, 1.20, 1, true, true, false, false) == FaceState::fire);
    CHECK(step_face_state(rt, config, 1.40, 1, true, false, false, false) == FaceState::fire);
    CHECK(step_face_state(rt, config, 1.56, 1, true, false, false, false) == FaceState::ads);

    CHECK(step_face_state(rt, config, 1.60, 1, true, false, true, false) == FaceState::hit_react);
    CHECK(step_face_state(rt, config, 1.75, 1, true, false, false, false) == FaceState::hit_react);
    CHECK(step_face_state(rt, config, 1.81, 1, false, false, false, false) == FaceState::idle);

    CHECK(step_face_state(rt, config, 2.00, 1, false, true, true, true) == FaceState::death);
    CHECK(step_face_state(rt, config, 2.50, 1, false, false, false, true) == FaceState::death);

    // New round (born changes) resets state back to idle.
    CHECK(step_face_state(rt, config, 3.00, 2, false, false, false, false) == FaceState::idle);
}

TEST_CASE("KAY/O face holds the fired expression for its configured duration")
{
    using namespace av::agents;
    KayoFaceConfig config;
    config.has_ads_fire = true;
    config.states[static_cast<std::size_t>(FaceState::fire)].hold_seconds = 2.f;
    config.states[static_cast<std::size_t>(FaceState::ads_fire)].hold_seconds = 0.5f;
    FaceRuntime runtime;

    CHECK(step_face_state(runtime, config, 1.0, 1, true, true, false, false) == FaceState::ads_fire);
    CHECK(step_face_state(runtime, config, 1.25, 1, false, false, false, false) == FaceState::ads_fire);
    CHECK(step_face_state(runtime, config, 1.5, 1, true, false, false, false) == FaceState::ads);

    CHECK(step_face_state(runtime, config, 2.0, 1, false, true, false, false) == FaceState::fire);
    CHECK(step_face_state(runtime, config, 3.0, 1, true, false, false, false) == FaceState::fire);
    CHECK(step_face_state(runtime, config, 4.0, 1, false, false, false, false) == FaceState::idle);
}

TEST_CASE("KAY/O face visor projection extracts 67-triangle island and maps spherical UVs")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto content = find_packs(root);
    if (content.empty() || !fs::is_regular_file(content / "kayo.pack")) {
        MESSAGE("KAY/O visor projection requires content/agents/kayo.pack");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto mesh = rig.mesh(content / "kayo.pack");
    const auto config = load_kayo_face_config(root);
    const auto visor = build_visor_face(mesh, rig.head(), config);
    REQUIRE(visor.has_value());
    CHECK(visor->indices.size() == 67u * 3u);
    CHECK(visor->vertices.size() == 44u);

    const glm::vec3 target(0.f, -5.0f, 6.78f + 9.35f);
    std::size_t nearest = 0;
    float best_d2 = 1e9f;
    float min_x = 1e9f, max_x = -1e9f, min_y = 1e9f, max_y = -1e9f;
    std::size_t left_most = 0, right_most = 0, top_most = 0, bottom_most = 0;
    for (std::size_t i = 0; i < visor->vertices.size(); ++i) {
        const auto& v = visor->vertices[i];
        float hw = 0.f;
        for (std::size_t k = 0; k < 4; ++k) {
            if (v.joints[k] == rig.head()) {
                hw += v.weights[k];
            }
        }
        CHECK(hw == doctest::Approx(1.f).epsilon(0.01f));
        const glm::vec3 local =
            glm::vec3(mesh.inverse_bind[rig.head()] * glm::vec4(v.position, 1.f));
        const glm::vec3 delta = local - target;
        const float d2 = glm::dot(delta, delta);
        if (d2 < best_d2) {
            best_d2 = d2;
            nearest = i;
        }
        if (local.x < min_x) { min_x = local.x; left_most = i; }
        if (local.x > max_x) { max_x = local.x; right_most = i; }
        if (local.y < min_y) { min_y = local.y; top_most = i; }
        if (local.y > max_y) { max_y = local.y; bottom_most = i; }
    }
    CHECK(visor->vertices[nearest].uv.x == doctest::Approx(0.5f).epsilon(0.05f));
    CHECK(visor->vertices[nearest].uv.y == doctest::Approx(0.5f).epsilon(0.05f));
    CHECK(visor->vertices[right_most].uv.x > visor->vertices[left_most].uv.x);
    CHECK(visor->vertices[bottom_most].uv.y > visor->vertices[top_most].uv.y);
}


TEST_CASE("KAY/O glitched visor sheet stages static O and X cells")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    if (!face_glitched_sheet_enabled()) {
        MESSAGE("agents.face_sheet disables the glitched visor sheet");
        return;
    }
    const auto sheet = find_kayo_local_face_file(root);
    const auto glitched = av::FileLayers::upward(root).resolve(
        "agent-effects/kayo-face-vulcan.json");
    const auto standard = find_kayo_standard_local_face_file(root);
    if (!glitched && !standard) {
        MESSAGE("Local visor sheets are not staged");
        return;
    }
    REQUIRE(glitched.has_value());
    REQUIRE(standard.has_value());
    REQUIRE(sheet.has_value());
    CHECK(fs::equivalent(*sheet, *glitched));
    const auto config = read_kayo_face_config(*glitched);
    const auto& idle = config.state(FaceState::idle);
    const auto& hit = config.state(FaceState::hit_react);
    CHECK(idle.columns == 2);
    CHECK(idle.rows == 1);
    CHECK(idle.frame_count == 1);
    CHECK(idle.start_frame == 0);
    CHECK(hit.start_frame == 1);
    // Damage only swaps the O glyph for the X; the visor keeps the idle colors.
    CHECK(hit.color_a == idle.color_a);
    CHECK(hit.color_b == idle.color_b);
    CHECK(hit.atlas_path == idle.atlas_path);
    CHECK(face_frame_index(idle, 12.0) == 0);
    CHECK(face_frame_index(hit, 12.0) == 1);
    // The helmet texture shows the O; this crop supplies the X.
    CHECK(find_kayo_face_atlas(root, "agent-effects/kayo-visor-x.png").has_value());

    for (const auto& descriptor : {*glitched, *standard}) {
        CAPTURE(descriptor.string());
        const auto face = read_kayo_face_config(descriptor);
        CHECK_FALSE(face.mesh_path.empty());
        CHECK_FALSE(face.pixel_mask_path.empty());
        CHECK(find_kayo_face_atlas(root, face.mesh_path).has_value());
        CHECK(find_kayo_face_atlas(root, face.pixel_mask_path).has_value());
        for (const auto& state : face.states) {
            if (!state.visible) continue;
            CAPTURE(state.atlas_path);
            CHECK(find_kayo_face_atlas(root, state.atlas_path).has_value());
        }
    }
}

TEST_CASE("KAY/O face supports separate flipbooks for ADS fire and hides on death")
{
    using namespace av::agents;
    const auto file = std::filesystem::temp_directory_path() / "aimval-face-state-test.json";
    const auto state = nlohmann::json{{"startFrame", 0}, {"frameCount", 6}, {"fps", 12},
        {"loop", true}, {"atlas", "idle.png"}, {"columns", 3}, {"rows", 2}, {"holdSeconds", .3}};
    auto states = nlohmann::json{{"idle", state}, {"fire", state}, {"ads", state},
        {"ads_fire", state}, {"hit_react", state}, {"death", state}};
    states["ads_fire"]["atlas"] = "scoped-fire.png";
    states["death"]["visible"] = false;
    {
        std::ofstream output(file);
        output << nlohmann::json{{"mesh", "visor.glb"}, {"localOffset", {0, -4.5, 11}},
            {"localRotationDeg", {0, 0, 0}}, {"states", states}};
    }
    const auto config = read_kayo_face_config(file);
    std::filesystem::remove(file);
    CHECK(config.state(FaceState::idle).columns == 3);
    CHECK(config.state(FaceState::idle).rows == 2);
    CHECK(config.state(FaceState::ads_fire).atlas_path == "scoped-fire.png");
    CHECK_FALSE(config.state(FaceState::death).visible);
    FaceRuntime runtime;
    CHECK(step_face_state(runtime, config, 0, 1, true, true, false, false) == FaceState::ads_fire);
    CHECK(step_face_state(runtime, config, 1, 1, false, true, false, false) == FaceState::fire);
    CHECK(step_face_state(runtime, config, 2, 1, false, false, false, true) == FaceState::death);
}

TEST_CASE("death puck swap timing and fade render across ragdoll and 2s swap")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root = AV_TEST_SOURCE_ROOT;
    const auto assets = av::FileLayers::upward(root).resolve(
        "vfx/corpse/gltf/ShooterGame/Content/VFX/Meshes/ChinaCorpse_SM.glb");
    const auto packs = find_packs(root);
    if (!assets || packs.empty() || !fs::is_regular_file(packs / "default.pack")) {
        MESSAGE("Death puck swap timing test requires corpse assets and default.pack");
        return;
    }

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    Renderer agents(device.Get(), root);
    av::vfx::CorpsePuck puck(device.Get(), root);
    REQUIRE(agents.available());
    REQUIRE(puck.available());

    constexpr unsigned size = 128;
    D3D11_TEXTURE2D_DESC color_desc{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color_tex, staging_tex, depth_tex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &color_tex)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(color_tex.Get(), nullptr, &rtv)));
    color_desc.Usage = D3D11_USAGE_STAGING;
    color_desc.BindFlags = 0;
    color_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color_desc, nullptr, &staging_tex)));
    D3D11_TEXTURE2D_DESC depth_desc{size, size, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&depth_desc, nullptr, &depth_tex)));
    REQUIRE(SUCCEEDED(device->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv)));

    const av::MapCamera camera{{0.f, 0.85f, 0.f}, 0.f, -0.35f};
    const av::MapEnvironment env{};
    const auto render_sum = [&](const Instance& inst, bool draw_agent, bool draw_puck) {
        const float bg[]{0.f, 0.f, 0.f, 1.f};
        context->ClearRenderTargetView(rtv.Get(), bg);
        context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        const D3D11_VIEWPORT vp{0.f, 0.f, float(size), float(size), 0.f, 1.f};
        context->RSSetViewports(1, &vp);
        if (draw_agent) {
            agents.draw(context.Get(), rtv.Get(), dsv.Get(), size, size, camera, env, false, 1.0,
                        {&inst, 1});
        }
        if (draw_puck) {
            puck.draw(context.Get(), rtv.Get(), dsv.Get(), size, size, camera, {&inst, 1});
        }
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging_tex.Get(), color_tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto* src = static_cast<const unsigned char*>(mapped.pData);
        std::uint64_t sum = 0;
        for (unsigned y = 0; y < size; ++y) {
            const auto* row = src + y * mapped.RowPitch;
            for (unsigned x = 0; x < size; ++x) {
                sum += row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2];
            }
        }
        context->Unmap(staging_tex.Get(), 0);
        return sum;
    };

    Instance pre_swap{};
    pre_swap.id = 7;
    pre_swap.born = 1;
    pre_swap.position = {0.f, 0.f, -1.8f};
    pre_swap.look = "jett";
    pre_swap.weapon = "vandal";
    pre_swap.dead = true;
    pre_swap.death_age = 0.5f;
    pre_swap.corpse_puck = false;
    CHECK(render_sum(pre_swap, true, false) > 0);
    CHECK(render_sum(pre_swap, false, true) == 0);

    Instance at_swap = pre_swap;
    at_swap.death_age = 2.0f;
    at_swap.corpse_puck = true;
    at_swap.puck_age = 0.0f;
    CHECK(render_sum(at_swap, true, false) == 0);
    const auto fresh_puck = render_sum(at_swap, false, true);
    CHECK(fresh_puck > 0);

    Instance faded = at_swap;
    faded.death_age = 5.0f;
    faded.puck_age = 3.0f;
    const auto faded_puck = render_sum(faded, false, true);
    CHECK(faded_puck > 0);
    CHECK(faded_puck < fresh_puck);
}


TEST_CASE("render MT live actor preparation matches serial renderer on warm rigs")
{
    using namespace av::agents;
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    const auto packs = find_packs(root);
    if (!std::filesystem::is_regular_file(packs / "rig.pack") ||
        !std::filesystem::is_regular_file(packs / "default.pack")) {
        MESSAGE("SKIP: live pose parity requires agent packs");
        return;
    }
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                    nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
    constexpr unsigned size = 128;
    const D3D11_TEXTURE2D_DESC color{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color, nullptr, &texture)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    av::render_mt::JobPoolConfig config;
    config.workers = 2;
    config.min_grain = 1;
    config.inline_threshold = 1;
    av::render_mt::RenderJobPool jobs(config);
    Renderer serial(device.Get(), root), batched(device.Get(), root);
    REQUIRE(serial.available());
    REQUIRE(batched.available());
    batched.set_pose_jobs(&jobs);
    const av::MapCamera camera{{0.f, 1.f, 5.f}, 0.f, 0.f};
    std::array<Instance, 2> actors{
        Instance{1, 1, {-.5f, 0.f, -2.f}, 0.f, 1.f, 0.f, "default", "stand", "vandal"},
        Instance{2, 1, { .5f, 0.f, -2.f}, 0.f, 1.f, 0.f, "default", "stand", "vandal"}};
    const auto draw = [&](Renderer& renderer, double seconds) {
        renderer.draw(context.Get(), target.Get(), nullptr, size, size, camera, {},
                      false, seconds, actors);
    };
    const auto compare = [](const glm::mat4& a, const glm::mat4& b) {
        for (unsigned c = 0; c < 4; ++c) for (unsigned r = 0; r < 4; ++r)
            CHECK(a[c][r] == doctest::Approx(b[c][r]).epsilon(1e-5));
    };
    for (unsigned i = 0; i < 8; ++i) {
        actors[0].pitch = .02f * i;
        actors[1].yaw = .03f * i;
        actors[1].reloading = i >= 3;
        actors[1].reload_seconds = i >= 3 ? .02f * (i - 3) : -1.f;
        draw(serial, 1. + .02 * i);
        draw(batched, 1. + .02 * i);
        CHECK(serial.last_pose_batch_count() == 0);
        CHECK(batched.last_pose_batch_count() == (i ? 2 : 0));
        for (const auto& actor : actors) {
            const auto* a = serial.posed_rig(actor.id);
            const auto* b = batched.posed_rig(actor.id);
            REQUIRE(a);
            REQUIRE(b);
            REQUIRE(a->bone_count == b->bone_count);
            compare(a->model, b->model);
            for (std::size_t j = 0; j < a->bone_count; ++j) compare(a->joints[j], b->joints[j]);
        }
    }
    actors[0].xray = true;
    draw(batched, 1.2);
    CHECK(batched.last_pose_batch_count() == 0);
}

TEST_CASE("render MT resolved actor pose batch preserves legacy matrices and sockets")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("SKIP: native pose parity requires local agent rig.pack");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto pack = av::assets::read_pack(content / "rig.pack");
    const auto manifest = std::ranges::find(pack.blobs, "rig.json", &av::assets::PackedBlob::name);
    REQUIRE(manifest != pack.blobs.end());
    const auto* json = reinterpret_cast<const char*>(manifest->bytes.data());
    const auto parents = nlohmann::json::parse(json, json + manifest->bytes.size())
        .at("bind").at("parents").get<std::vector<int>>();
    struct Key {
        unsigned frame, generation;
        bool operator==(const Key&) const = default;
    };
    struct Range {
        std::size_t begin, end;
        std::stop_token stop;
        bool stop_requested() const { return stop.stop_requested(); }
    };
    struct Metrics { bool cancelled; };
    const auto dispatch = [](std::size_t n, auto&& fn, std::stop_token stop) {
        {
            std::jthread thread([&] { fn(Range{0,n/2,stop}); });
            fn(Range{n/2,n,stop});
        }
        return Metrics{stop.stop_requested()};
    };
    std::array<ActorPoseRequest, 6> requests{};
    const auto stand = rig.clip("stand", true, false);
    const auto ads = rig.clip("runE", true, true);
    const auto reload = select_reload_clip(rig, "vandal");
    const auto equip = select_equip_clip(rig, "vandal", true);
    for (unsigned i = 0; i < requests.size(); ++i) {
        auto& x = requests[i];
        x.id = i + 1;
        x.born = i + 7;
        x.available = i != 5;
        x.pose = rig.blend(rig.pose(stand, 0., 0.f),
                           rig.pose(ads, .12, .5f), float(i) / 5.f);
        if (i == 2 && !reload.empty()) x.pose = rig.overlay_upper(x.pose, reload, .12, .6f);
        if (i == 3 && !equip.empty()) x.pose = rig.overlay_upper(x.pose, equip, .1, .7f);
        x.position = {float(i), 1.f, -2.f};
        x.yaw = .1f * i;
        x.pitch = .08f * i;
        x.roll = i == 4 ? .6f : 0.f;
        x.aim_pitch_enabled = i != 4;
        x.bone_count = max_bones;
        x.inverse_bind.fill(glm::mat4(1));
    }
    ActorPoseBatch<Key> batch(8);
    const auto compute = [&](const ActorPoseRequest& in, ActorPoseOutput& out) {
        return compute_actor_pose(&rig, in, out);
    };
    const Key key{42, 1};
    CHECK(batch.prepare(key, requests, dispatch, compute).completed == 5);
    auto slots = batch.results(key);
    REQUIRE(slots.size() == requests.size());
    CHECK_FALSE(slots[5].ready);
    const auto compare = [](const glm::mat4& a, const glm::mat4& b) {
        for (unsigned c=0;c<4;++c) for (unsigned r=0;r<4;++r)
            CHECK(a[c][r] == doctest::Approx(b[c][r]).epsilon(1e-5));
    };
    for (unsigned i=0; i<5; ++i) {
        const auto& x=requests[i];
        REQUIRE(slots[i].ready);
        CHECK(slots[i].id == x.id);
        CHECK(slots[i].born == x.born);
        const auto model = stage(x.position,x.yaw,x.scale,x.pose.ground,x.roll);
        std::array<glm::mat4,max_bones> joints{};
        for (std::size_t j = 0; j < parents.size(); ++j) {
            const auto& joint = x.pose.joints[j];
            const auto local = glm::translate(glm::mat4(1), joint.translation) *
                               glm::mat4_cast(joint.rotation);
            joints[j] = parents[j] >= 0 ? joints[parents[j]] * local : local;
        }
        if (x.aim_pitch_enabled) rig.apply_pitch(joints,x.pitch);
        rig.align_head(model,joints,x.head);
        compare(model,slots[i].value.model);
        for (unsigned j=0;j<max_bones;++j) {
            compare(joints[j],slots[i].value.joints[j]);
            compare(joints[j]*x.inverse_bind[j],slots[i].value.palette[j]);
        }
        const auto bone=rig.weapon_bone();
        const glm::vec3 muzzle{1.f,2.f,3.f};
        const auto expected=glm::vec3(model*joints[bone]*glm::vec4(muzzle,1));
        const auto actual=pose_world_socket(slots[i].value.model,slots[i].value.joints[bone],muzzle);
        for (unsigned j=0;j<3;++j) CHECK(actual[j] == doctest::Approx(expected[j]).epsilon(1e-5));
    }
    CHECK(batch.results(Key{42,2}).empty());
    batch.invalidate();
    CHECK(batch.prepare(Key{43,2}, requests, dispatch,
        [](const ActorPoseRequest& x, ActorPoseOutput& out) {
            return compute_actor_pose(nullptr,x,out);
        }).completed == 0);
}


TEST_CASE("Deathmatch 3P spawn protection shader renders blue overlay")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const fs::path root(AV_TEST_SOURCE_ROOT);
    const fs::path content = av::pack_root(root) / "agents";
    if (!fs::is_regular_file(content / "rig.pack")) {
        MESSAGE("Agent render requires aimval_import --agents");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, &context))) return;
    constexpr unsigned size = 512;
    const D3D11_TEXTURE2D_DESC color{size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    const D3D11_TEXTURE2D_DESC depth{size, size, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0},
                                    D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> colorTex, depthTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> colorView;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depthView;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&color, nullptr, &colorTex)));
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&depth, nullptr, &depthTex)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(colorTex.Get(), nullptr, &colorView)));
    REQUIRE(SUCCEEDED(device->CreateDepthStencilView(depthTex.Get(), nullptr, &depthView)));

    Renderer renderer(device.Get(), root);
    if (!renderer.available()) return;
    const av::MapCamera camera{{0.f, 1.0f, 2.2f}, 0.f, 0.f};
    Instance actor{1, 1, {0.f, 0.f, 0.f}, 0.f, 1.f, 0.f, "jett", "stand", "vandal"};
    const fs::path out_dir = root / "build/tmp/dm-spawn";
    fs::create_directories(out_dir);

    auto render_and_count_blue = [&](bool invuln, const char* file) -> std::size_t {
        const float clear[4] = {0.09f, 0.11f, 0.14f, 1.f};
        context->ClearRenderTargetView(colorView.Get(), clear);
        context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        context->OMSetRenderTargets(1, colorView.GetAddressOf(), depthView.Get());
        D3D11_VIEWPORT vp{0.f, 0.f, float(size), float(size), 0.f, 1.f};
        context->RSSetViewports(1, &vp);
        actor.spawn_protected = invuln;
        if (invuln) {
            renderer.draw(context.Get(), colorView.Get(), depthView.Get(), size, size, camera,
                          av::MapEnvironment{}, false, 0.2, {&actor, 1});
            context->ClearRenderTargetView(colorView.Get(), clear);
            context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        }
        renderer.draw(context.Get(), colorView.Get(), depthView.Get(), size, size, camera,
                      av::MapEnvironment{}, false, invuln ? 0.8 : 0.1, {&actor, 1});
        auto sd = color;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&sd, nullptr, &staging)));
        context->CopyResource(staging.Get(), colorTex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<std::uint8_t> pixels(size * size * 4);
        std::size_t blue = 0;
        for (unsigned row = 0; row < size; ++row) {
            const auto* src = static_cast<const std::uint8_t*>(mapped.pData) + row * mapped.RowPitch;
            std::memcpy(pixels.data() + row * size * 4, src, size * 4);
            for (unsigned col = 0; col < size; ++col) {
                const auto r = src[col * 4], g = src[col * 4 + 1], b = src[col * 4 + 2];
                if (b > r + 40 && b > 140) ++blue;
            }
        }
        context->Unmap(staging.Get(), 0);
        CHECK(stbi_write_png((out_dir / file).string().c_str(), int(size), int(size), 4,
                             pixels.data(), int(size * 4)) != 0);
        return blue;
    };

    const auto off_blue = render_and_count_blue(false, "dm-3p-invuln-off.png");
    const auto on_blue = render_and_count_blue(true, "dm-3p-invuln-on.png");
    if (av::FileLayers::upward(root).resolve("vfx/invuln/hologram.png")) {
        CHECK(on_blue > off_blue);
    }
}
