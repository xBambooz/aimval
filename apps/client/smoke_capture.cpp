#include "smoke_capture.hpp"

#include "drill_draw.hpp"
#include "jett_world_fx.hpp"
#include "map_offscreen.hpp"
#include "smoke_draw.hpp"

#include "av/net/smokes.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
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

    SmokeDraw smoke(device.Get(), av::pack_root(root));
    if (!smoke.available(0)) {
        throw std::runtime_error("Smoke VFX capture: the purple smoke renderer is unavailable");
    }

    av::MapCamera camera;
    camera.eye = {0.f, 2.1f, 9.f};
    camera.yaw = 0.f;
    camera.pitch = -0.06f;
    const float clear[4]{0.055f, 0.065f, 0.08f, 1.f};
    const std::array<std::pair<const char*, double>, 6> ages{{
        {"forming-0.2", 0.2}, {"forming-0.7", 0.7}, {"holding-2.5", 2.5},
        {"holding-13.5", 13.5}, {"dispersing-15.4", 15.4}, {"dispersing-16.0", 16.0}}};
    // Tint is the smoke agent + 1.
    const std::array<std::pair<const char*, int>, 2> agents{{{"omen", 0}, {"clove", 1}}};
    for (const auto& [agent, index] : agents) {
        if (!smoke.available(index, true)) continue;
        for (const auto& [label, age] : ages) {
            context->ClearRenderTargetView(target.Get(), clear);
            context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
            CloudburstVisual cloud;
            cloud.position = {0, 0, 0};
            cloud.radius = 4.1;
            cloud.age = age;
            cloud.tint = float(index + 1);
            cloud.duration = 14.7;
            cloud.contract = 1.0;
            if (index == 0) {
                // The scene renderer passes an already animated radius to procedural smoke.
                if (age < .5) cloud.radius *= std::sin(age / .5 * std::numbers::pi / 2);
                const double warning = age - (cloud.duration - 1.5);
                if (warning > 0 && age < cloud.duration) {
                    cloud.telegraph = .55 + .45 * std::sin(warning * 17);
                }
                if (age > cloud.duration) {
                    cloud.radius *= std::max(0., 1 - (age - cloud.duration) / cloud.contract);
                }
            }
            smoke.draw(context.Get(), target.Get(), depth.Get(), width, height, camera, {cloud});
            const auto file = out / (std::string(agent) + "-" + label + ".png");
            save_render_target_png(file, device.Get(), context.Get(), target.Get());
            std::printf("smoke %s\n", file.string().c_str());
        }
    }
    context->ClearRenderTargetView(target.Get(), clear);
    context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
    camera.eye = {0.f, 1.2f, 0.f};
    CloudburstVisual purple;
    purple.radius = 4.1;
    purple.age = 2.5;
    purple.tint = 1;
    smoke.draw(context.Get(), target.Get(), depth.Get(), width, height, camera, {purple});
    save_render_target_png(out / "omen-inside.png", device.Get(), context.Get(), target.Get());

    ComPtr<ID3D11Texture2D> spare;
    require(device->CreateTexture2D(&color_desc, nullptr, &spare), "spare texture");
    ComPtr<ID3D11RenderTargetView> warmup; // frames before the captured one
    require(device->CreateRenderTargetView(spare.Get(), nullptr, &warmup), "spare view");
    ComPtr<ID3D11Texture2D> spare_depth_texture; // their own depth, or a solid body hides behind its earlier self
    require(device->CreateTexture2D(&depth_desc, nullptr, &spare_depth_texture), "spare depth texture");
    ComPtr<ID3D11DepthStencilView> warmup_depth;
    require(device->CreateDepthStencilView(spare_depth_texture.Get(), nullptr, &warmup_depth), "spare depth view");

    // Jett drill Cloudburst through the real drill draw path, at the sim's own radius per age.
    DrillDraw drill(device.Get(), root);
    const auto source = root / "data/rulesets/upstream.json";
    std::ifstream stream(source);
    const auto rules = av::sim::AbilityRules::load(nlohmann::json::parse(stream)).jett.cloudburst;
    // AIMVAL_JETT_FX_DIR draws the clouds with that effect pack in place of the stand-in.
    std::optional<JettWorldFx> effects;
    if (const char* dir = std::getenv("AIMVAL_JETT_FX_DIR")) effects.emplace(device.Get(), dir);
    const std::array<av::sim::Triangle, 2> floor{
        av::sim::Triangle{glm::vec3{-40, 0, -40}, glm::vec3{-40, 0, 40}, glm::vec3{40, 0, 40}},
        av::sim::Triangle{glm::vec3{-40, 0, -40}, glm::vec3{40, 0, 40}, glm::vec3{40, 0, -40}}};
    const auto jett = [&](std::string label, double age, bool inside, bool ball = false,
                          const av::net::SmokeKind* scene = nullptr, float distance = 0) {
        context->ClearRenderTargetView(target.Get(), clear);
        context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        CloudburstVisual cloud;
        cloud.position = {0, 1.5, inside ? 1. : -2.};
        camera.eye = {0.f, 1.5f, inside ? 1.5f : 9.f};
        if (distance > 0) camera.eye[2] = float(cloud.position.z) + distance;
        camera.pitch = 0.f;
        const auto ticks = static_cast<std::int64_t>(age / av::sim::tick_seconds);
        cloud.radius = ball ? .12 : ticks >= rules.lifeTicks ? 0
            : rules.radius * av::sim::cloudburst_curve_scale(rules, double(ticks) / rules.expandTicks, 0);
        cloud.age = age;
        cloud.ball = ball;
        const double telegraph = (ticks - (rules.lifeTicks - rules.telegraphTicks)) * av::sim::tick_seconds;
        if (telegraph > 0) cloud.telegraph = .5 + .5 * std::sin(telegraph * 26);
        if (scene) {
            cloud.tint = float(*av::net::smoke_agent_index("jett") + 1);
            cloud.radius = scene->radius * av::sim::cloudburst_curve_scale(
                rules, age / scene->expand, (age - scene->duration) / scene->contract);
            cloud.duration = scene->duration;
            cloud.contract = scene->contract;
        }
        if (effects) {
            effects->reset();
            JettCloud state{.position = cloud.position, .born = 0,
                            .life = scene ? std::llround(scene->duration / av::sim::tick_seconds) : rules.lifeTicks,
                            .warning = rules.telegraphTicks, .enemy = scene != nullptr, .flying = ball};
            drill.draw(context.Get(), target.Get(), depth.Get(), width, height, camera, {}, floor, {}, age,
                       {}, {}, {}, {}, {}, {}, {}, 1, false, false);
            if (ball) state.velocity = {8, 0, 0};
            for (std::int64_t tick = 0; tick <= ticks; tick += 1) {
                if (ball) state.position.x = -8 * (age - tick * av::sim::tick_seconds);
                const bool last = tick + 1 > ticks;
                const std::span<const JettCloud> shown{&state, state.flying || tick < state.life ? 1u : 0u};
                if (last || tick % 2 == 0) {
                    if (!last) context->ClearDepthStencilView(warmup_depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
                    effects->draw(context.Get(), last ? target.Get() : warmup.Get(),
                                  last ? depth.Get() : warmup_depth.Get(), width, height, camera,
                                  tick, shown);
                }
            }
            const glm::dvec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
            if (!cloud.ball && glm::distance(cloud.position, eye) < cloud.radius) {
                drill.draw_clouds(context.Get(), target.Get(), depth.Get(), width, height, camera, {&cloud, 1});
            }
        } else if (ball) {
            for (const double x : {-1.8, -1.2, -.6}) {
                cloud.position.x = x;
                drill.draw(context.Get(), target.Get(), depth.Get(), width, height, camera, {}, {}, {}, age,
                           {}, {}, {}, {}, {}, {}, {}, 1, false, false, {}, 0, {}, 0, {&cloud, 1});
            }
            context->ClearRenderTargetView(target.Get(), clear);
            context->ClearDepthStencilView(depth.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
            cloud.position.x = 0;
        }
        if (!effects) {
            drill.draw(context.Get(), target.Get(), depth.Get(), width, height, camera, {}, floor, {}, age,
                       {}, {}, {}, {}, {}, {}, {}, 1, false, false, {}, 0, {}, 0, {&cloud, 1});
        }
        const auto file = out / ("jett-cloudburst-" + label + ".png");
        save_render_target_png(file, device.Get(), context.Get(), target.Get());
        std::printf("smoke %s base radius %.3f\n", file.string().c_str(), cloud.radius);
    };
    jett("forming-0.1", .1, false);
    jett("forming-0.3", .3, false);
    jett("full-1.0", 1.0, false);
    jett("telegraph-2.0", 2.0, false);
    jett("fading-2.31", 2.31, false);
    jett("inside-1.0", 1.0, true);
    jett("inside-2.4", 2.4, true);
    if (effects) {
        for (const auto& [label, age] : {std::pair{"gone-2.7", 2.7}, {"gone-2.80", 2.8}, {"gone-2.85", 2.85},
                                         {"gone-2.90", 2.9}, {"gone-2.95", 2.95}, {"gone-3.05", 3.05}}) {
            jett(label, age, false);
        }
    }
    jett("flight-0.3", .3, false, true);

    const auto smoke_rules = av::net::SmokeTable::load(root / "data/rulesets/smokes.json");
    if (const auto* scene = smoke_rules.find(*av::net::smoke_agent_index("jett")); scene && smoke.available(3, true)) {
        for (const auto& [label, distance] : {std::pair{"3.34", 3.34f}, {"3.36", 3.36f}, {"3.46", 3.46f}}) {
            jett(std::string("drill-") + label, 1.0, false, false, nullptr, distance);
            jett(std::string("duel-") + label, 1.0, false, false, scene, distance);
        }
        jett("duel-forming-0.1", .1, false, false, scene);
        jett("duel-forming-0.3", .3, false, false, scene);
        jett("duel-full-1.0", 1.0, false, false, scene);
        jett("duel-telegraph-2.25", 2.25, false, false, scene);
        jett("duel-fading-2.87", 2.87, false, false, scene);
        jett("duel-inside-1.0", 1.0, true, false, scene);
    }
}

} // namespace aimval
