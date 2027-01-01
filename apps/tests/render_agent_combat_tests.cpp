#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "agents/agent_data.hpp"
#include "agents/agent_renderer.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include "av/core/file_layers.hpp"
#include "av/net/combat_loadout.hpp"
#include "av/net/moves.hpp"
#include "av/sim/drill_body.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/weapons.hpp"

#include <doctest/doctest.h>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>

namespace {

using av::sim::HitZone;

const av::sim::WeaponRules& rules()
{
    static const auto dir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    static const auto result = av::sim::WeaponRules::load(dir / "upstream-weapons.json",
                                                         dir / "upstream.json");
    return result;
}

// A vandal shot from the front at height y, resolved by the real hitscan.
std::optional<HitZone> zone_at(std::span<const av::sim::HitShape> shapes, double y, double x)
{
    const std::array target{av::sim::ShotTarget{1, shapes}};
    const auto shot = av::sim::hitscan(av::sim::ProjectileWorld{}, rules(),
                                       rules().weapon("vandal"), {x, y, 3}, {0, 0, -1}, target);
    return shot.first ? shot.first->zone : std::nullopt;
}

}

TEST_CASE("KAY/O chin: a shot 1/8 head height below it is a headshot, 1/3 below is not")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack") || !fs::is_regular_file(content / "kayo.pack")) {
        MESSAGE("Chin check requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto mesh = rig.mesh(content / "kayo.pack");
    const auto pose = rig.pose(rig.clip("stand", true, false), 0., 0.f);
    std::array<glm::mat4, max_bones> matrices{};
    rig.matrices(pose, matrices);
    const auto model = stage({}, 0, 1, pose.ground);
    float chin = 1e9f, top = -1e9f;
    glm::vec3 chin_point{};
    for (const auto& vertex : mesh.vertices) {
        unsigned best = 0;
        for (unsigned i = 1; i < 4; ++i) {
            if (vertex.weights[i] > vertex.weights[best]) best = i;
        }
        if (vertex.joints[best] != rig.head() || vertex.weights[best] < .9f) continue;
        const auto joint = vertex.joints[best];
        const auto p = glm::vec3(model * matrices[joint] * mesh.inverse_bind[joint] *
                                 glm::vec4(vertex.position, 1));
        if (p.y < chin) {
            chin = p.y;
            chin_point = p;
        }
        top = std::max(top, p.y);
    }
    const double head_height = top - chin;
    REQUIRE(head_height > .2);

    const auto rules = fs::path(AV_TEST_SOURCE_ROOT) / "data/rulesets/upstream-drills.json";
    const auto bodies = av::sim::DrillBodies::load(rules);
    av::sim::DrillBodies::Shapes buffer;
    const auto shapes = bodies.place(av::sim::ActorBody{.weapon = "vandal"}, {}, buffer);

    const double x = chin_point.x;
    const double eighth_below = chin - head_height / 8;
    const double third_below = chin - head_height / 3;
    INFO("chin y ", chin, " head height ", head_height);
    // Before the Neck shape became a head zone this shot returned body.
    CHECK(zone_at(shapes, chin + head_height / 4, x) == HitZone::head);
    CHECK(zone_at(shapes, eighth_below, x) == HitZone::head);
    CHECK(zone_at(shapes, third_below, x) == HitZone::body);
    CHECK(zone_at(shapes, chin - head_height * .6, x) == HitZone::body);
}

TEST_CASE("Third-person weapon muzzle sits at the barrel tip, well away from the neck")
{
    using namespace av::agents;
    namespace fs = std::filesystem;
    const auto content = av::pack_root(AV_TEST_SOURCE_ROOT) / "agents";
    if (!fs::is_regular_file(content / "rig.pack") ||
        !fs::is_regular_file(content / "weapon-vandal.pack")) {
        MESSAGE("Muzzle check requires aimval_import --agents");
        return;
    }
    const Rig rig(content / "rig.pack");
    const auto parts = rig.weapon(content / "weapon-vandal.pack");
    const auto muzzle = weapon_muzzle(parts);
    REQUIRE(muzzle);

    const auto pose = rig.pose(rig.clip("stand", true, false), 0., 0.f);
    std::array<glm::mat4, max_bones> matrices{};
    rig.matrices(pose, matrices);
    const auto model = stage({}, 0, 1, pose.ground);
    const auto world = glm::vec3(model * matrices[rig.weapon_bone()] * glm::vec4(*muzzle, 1));
    const auto grip = glm::vec3((model * matrices[rig.weapon_bone()])[3]);
    const auto neck = glm::vec3((model * matrices[rig.head()])[3]);
    INFO("muzzle ", world.x, " ", world.y, " ", world.z, " grip ", grip.x, " ", grip.y, " ", grip.z,
         " head ", neck.x, " ", neck.y, " ", neck.z);
    // A Vandal barrel tip is 0.4 to 1.0 m from the grip and at least 0.4 m from the head joint.
    CHECK(glm::distance(world, grip) > .4f);
    CHECK(glm::distance(world, grip) < 1.0f);
    CHECK(glm::distance(world, neck) > .4f);
    // Actor space is +Z forward: the muzzle is in front of the body.
    CHECK(world.z > .3f);
}

TEST_CASE("Third-person reload overlays upper-body pose and tracks start, finish, and cancel")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto packs = av::agents::find_packs(root);
    if (packs.empty() || !std::filesystem::is_regular_file(packs / "rig.pack")) {
        return;
    }
    const av::agents::Rig rig(packs / "rig.pack");
    REQUIRE(rig.has_clip("reload:ak"));
    for (const auto* class_id : {"ak", "carbine", "burst", "dmr", "battlerifle",
                                 "basepistol", "autopistol", "luger", "revolver", "slim",
                                 "compact", "mp5", "vector", "lmg", "hmg", "boltsniper",
                                 "leversniper", "doublesniper", "pumpshotgun", "autoshotgun"}) {
        INFO("reload class ", class_id);
        CHECK(rig.has_clip(std::string("reload:") + class_id));
    }
    CHECK(rig.has_clip("equip:ak"));
    CHECK(rig.has_clip("equip:basepistol"));
    CHECK(rig.has_clip("equipfast:basepistol"));
    CHECK(rig.has_clip("equip:melee"));
    CHECK(rig.has_clip("equipfast:melee"));
    CHECK(rig.has_clip("attack:melee1"));
    CHECK(rig.has_clip("attack:melee2"));
    CHECK(rig.has_clip("attack:melee3"));
    CHECK(rig.has_clip("attack:melee4"));
    CHECK(rig.has_clip("attack:melee_alt"));
    CHECK(rig.has_clip("fire:boltsniper"));
    CHECK(rig.has_clip("firezoomed:boltsniper"));
    CHECK(rig.has_clip("fire:doublesniper"));
    CHECK(rig.has_clip("firezoomed:doublesniper"));
    CHECK(rig.has_clip("fire:leversniper"));
    CHECK(rig.has_clip("firezoomed:leversniper"));
    CHECK(rig.has_clip("fire:pumpshotgun"));
    CHECK(av::agents::weapon_action_class("prelude-chaos-vandal-blue") == "ak");
    CHECK(av::agents::weapon_action_class("classic") == "basepistol");
    CHECK(av::agents::weapon_action_class("phantom") == "carbine");
    CHECK(av::agents::weapon_action_class("sheriff") == "revolver");
    CHECK(av::agents::select_reload_clip(rig, "phantom") == "reload:carbine");
    CHECK(av::agents::select_reload_clip(rig, "classic") == "reload:basepistol");
    CHECK(av::agents::select_reload_clip(rig, "melee").empty());
    CHECK(av::agents::select_equip_clip(rig, "classic", false) == "equip:basepistol");
    CHECK(av::agents::select_equip_clip(rig, "classic", true) == "equipfast:basepistol");
    CHECK(av::agents::select_equip_clip(rig, "phantom", true) == "equipfast:carbine");
    CHECK(av::agents::select_equip_clip(rig, "melee", false) == "equip:melee");
    CHECK(av::agents::select_equip_clip(rig, "melee", true) == "equipfast:melee");
    CHECK(av::agents::select_melee_attack_clip(rig, 0, false) == "attack:melee1");
    CHECK(av::agents::select_melee_attack_clip(rig, 1, false) == "attack:melee2");
    CHECK(av::agents::select_melee_attack_clip(rig, 2, false) == "attack:melee3");
    CHECK(av::agents::select_melee_attack_clip(rig, 3, false) == "attack:melee4");
    CHECK(av::agents::select_melee_attack_clip(rig, 4, false) == "attack:melee1");
    CHECK(av::agents::select_melee_attack_clip(rig, 3, false, "suit-of-aeris-red") == "attack:melee1");
    CHECK(av::agents::select_melee_attack_clip(rig, 0, true) == "attack:melee_alt");
    CHECK(av::agents::select_fire_clip(rig, "operator", false) == "fire:boltsniper");
    CHECK(av::agents::select_fire_clip(rig, "operator", true) == "firezoomed:boltsniper");
    CHECK(av::agents::select_fire_clip(rig, "outlaw", false) == "fire:doublesniper");
    CHECK(av::agents::select_fire_clip(rig, "outlaw", true) == "firezoomed:doublesniper");
    CHECK(av::agents::select_fire_clip(rig, "marshal", false) == "fire:leversniper");
    CHECK(av::agents::select_fire_clip(rig, "marshal", true) == "firezoomed:leversniper");
    CHECK(av::agents::select_fire_clip(rig, "bucky", false) == "fire:pumpshotgun");
    CHECK(av::agents::select_fire_clip(rig, "melee", false).empty());
    CHECK(av::agents::action_overlay_weight(0.0, 2.0) == 0.f);
    CHECK(av::agents::action_overlay_weight(.08, 2.0) == 1.f);
    CHECK(av::agents::action_overlay_weight(1.0, 2.0) == 1.f);
    CHECK(av::agents::action_overlay_weight(2.09, 2.0) == doctest::Approx(.5f));
    CHECK(av::agents::action_overlay_weight(2.2, 2.0) == 0.f);

    const auto stand = rig.pose("stand:vandal", 0.0, 0.f);
    const auto reloading = rig.overlay_upper(stand, "reload:ak", 1.0);
    std::array<glm::mat4, av::agents::max_bones> stand_m{}, reload_m{};
    rig.matrices(stand, stand_m);
    rig.matrices(reloading, reload_m);
    // Upper-body weapon bone moves during reload while the feet stay anchored on the gait pose.
    const auto weapon_delta = glm::length(
        glm::vec3(reload_m[rig.weapon_bone()][3]) - glm::vec3(stand_m[rig.weapon_bone()][3]));
    CHECK(weapon_delta > .05f);
    CHECK(reload_m[0][3].y == doctest::Approx(stand_m[0][3].y));
    const auto half = rig.overlay_upper(stand, "reload:ak", 1.0, .5f);
    std::array<glm::mat4, av::agents::max_bones> half_m{};
    rig.matrices(half, half_m);
    const auto half_delta = glm::length(
        glm::vec3(half_m[rig.weapon_bone()][3]) - glm::vec3(stand_m[rig.weapon_bone()][3]));
    REQUIRE(weapon_delta > .01f);
    CHECK(glm::length(glm::vec3(half_m[0][3]) - glm::vec3(stand_m[0][3])) < .01f);
    CHECK(glm::length(glm::vec3(half_m[rig.weapon_bone()][3]) - glm::vec3(stand_m[rig.weapon_bone()][3])) >
        .01f);
    CHECK(half_delta < weapon_delta * .9f);

    // Melee left-click and right-click overlays move the weapon bone relative to the stock knife hold.
    const auto melee_stand = rig.pose("stand:melee_tactical", 0.0, 0.f);
    const auto melee_light = rig.overlay_upper(melee_stand, "attack:melee1", 0.25);
    const auto melee_heavy = rig.overlay_upper(melee_stand, "attack:melee_alt", 0.35);
    std::array<glm::mat4, av::agents::max_bones> ms_m{}, ml_m{}, mh_m{};
    rig.matrices(melee_stand, ms_m);
    rig.matrices(melee_light, ml_m);
    rig.matrices(melee_heavy, mh_m);
    CHECK(glm::length(glm::vec3(ml_m[rig.weapon_bone()][3]) - glm::vec3(ms_m[rig.weapon_bone()][3])) > .05f);
    CHECK(glm::length(glm::vec3(mh_m[rig.weapon_bone()][3]) - glm::vec3(ms_m[rig.weapon_bone()][3])) > .05f);
    CHECK(ml_m[0][3].y == doctest::Approx(ms_m[0][3].y));
    CHECK(mh_m[0][3].y == doctest::Approx(ms_m[0][3].y));

    const auto& weapons = rules();
    const auto loadout_rules = av::net::PlayerLoadoutRules::load(
        root / "data/rulesets/player-loadout.json");
    av::net::CombatLoadout loadout(weapons, loadout_rules);
    loadout.reset("vandal");
    av::sim::PlayerState player;
    av::sim::ShotRandom rng(1);

    // Melee light and heavy swings replicate age, heavy flag and combo in WeaponSnapshot.
    {
        av::net::CombatLoadout melee_loadout(weapons, loadout_rules);
        melee_loadout.reset("melee");
        CHECK(melee_loadout.snapshot().fireAge == 65535);
        av::sim::PlayerInput light_in;
        light_in.shotCount = 1;
        (void)melee_loadout.advance(light_in, player, {0, 1.6, 0}, rng, false);
        const auto light_snap = melee_loadout.snapshot();
        CHECK(light_snap.fireAge == av::net::fireAgeBias);
        CHECK((light_snap.burst & 0x80u) == 0u);
        CHECK((light_snap.burst & 0x7fu) == 0u);

        for (int i = 0; i < 130; ++i) {
            (void)melee_loadout.advance({}, player, {0, 1.6, 0}, rng, false);
        }
        av::sim::PlayerInput heavy_in;
        heavy_in.buttons = av::net::alternateButton;
        (void)melee_loadout.advance(heavy_in, player, {0, 1.6, 0}, rng, false);
        const auto heavy_snap = melee_loadout.snapshot();
        CHECK(heavy_snap.fireAge == av::net::fireAgeBias);
        CHECK((heavy_snap.burst & 0x80u) != 0u);

        av::net::CombatLoadout restored(weapons, loadout_rules);
        restored.reset("melee");
        restored.restore(heavy_snap);
        const auto restored_snap = restored.snapshot();
        CHECK(restored_snap.fireAge == av::net::fireAgeBias);
        CHECK((restored_snap.burst & 0x80u) != 0u);

        // Restoring an authoritative idle snapshot (fireAge 65535) clears a rejected swing.
        av::net::WeaponSnapshot idle_snap = heavy_snap;
        idle_snap.fireAge = 65535;
        idle_snap.burst = 0;
        restored.restore(idle_snap);
        CHECK(restored.snapshot().fireAge == 65535);
        CHECK((restored.snapshot().burst & 0x80u) == 0u);
    }
    av::sim::PlayerInput fire_input;
    fire_input.shotCount = 1;
    (void)loadout.advance(fire_input, player, {0, 1.6, 0}, rng, false);
    CHECK(loadout.snapshot().reload == 0);

    av::sim::PlayerInput reload_input;
    reload_input.buttons = av::net::reloadButton;
    (void)loadout.advance(reload_input, player, {0, 1.6, 0}, rng, false);
    const auto started_ticks = loadout.snapshot().reload;
    CHECK(started_ticks > 0);

    // Advance one tick: remaining ticks decrease.
    (void)loadout.advance({}, player, {0, 1.6, 0}, rng, false);
    CHECK(loadout.snapshot().reload == started_ticks - 1);

    // Cancel reload by switching to melee.
    CHECK(loadout.select(2));
    CHECK(loadout.snapshot().reload == 0);

    // Restart reload after equip finishes and advance to completion.
    CHECK(loadout.select(0));
    for (int i = 0; i < 160; ++i) {
        (void)loadout.advance({}, player, {0, 1.6, 0}, rng, false);
    }
    (void)loadout.advance(reload_input, player, {0, 1.6, 0}, rng, false);
    const auto total = loadout.snapshot().reload;
    REQUIRE(total > 0);
    for (int i = 0; i < total; ++i) {
        (void)loadout.advance({}, player, {0, 1.6, 0}, rng, false);
    }
    CHECK(loadout.snapshot().reload == 0);

    // Exercise AgentRenderer end-to-end across idle -> reloading -> idle transition.
    Microsoft::WRL::ComPtr<ID3D11Device> gpu;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                    D3D11_SDK_VERSION, &gpu, nullptr, &ctx))) {
        const D3D11_TEXTURE2D_DESC rt_desc{64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
            D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        const D3D11_TEXTURE2D_DESC ds_desc{64, 64, 1, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, {1, 0},
            D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> rt_tex, ds_tex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
        REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&rt_desc, nullptr, &rt_tex)));
        REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&ds_desc, nullptr, &ds_tex)));
        REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(rt_tex.Get(), nullptr, &rtv)));
        REQUIRE(SUCCEEDED(gpu->CreateDepthStencilView(ds_tex.Get(), nullptr, &dsv)));

        av::agents::Renderer renderer(gpu.Get(), root);
        av::MapCamera cam;
        cam.eye = {0.f, 1.4f, 4.f};
        av::MapEnvironment env;
        av::agents::Instance actor{1, 1, {0.f, 0.f, 0.f}, 0.f, 1.f, 0.f, "kayo", "stand", "vandal"};
        actor.stock_weapon = "vandal";

        const auto draw_at = [&](double t, bool rel, float rel_sec) {
            actor.reloading = rel;
            actor.reload_seconds = rel_sec;
            renderer.draw(ctx.Get(), rtv.Get(), dsv.Get(), 64, 64, cam, env, false, t,
                          std::span{&actor, 1});
            return renderer.muzzle(1);
        };
        const auto m_idle = draw_at(1.0, false, -1.f);
        (void)draw_at(1.05, true, 0.05f);
        const auto m_reload = draw_at(1.25, true, 1.0f);
        (void)draw_at(1.30, false, -1.f);
        const auto m_done = draw_at(1.50, false, -1.f);
        REQUIRE(m_idle.has_value());
        REQUIRE(m_reload.has_value());
        REQUIRE(m_done.has_value());
        CHECK(glm::distance(*m_idle, *m_reload) > .01f);
        CHECK(glm::distance(*m_idle, *m_done) < .05f);

        // A weapon switch plays the new class's equip clip instead of only crossfading the hold.
        av::agents::Instance switched{2, 1, {0.f, 0.f, 0.f}, 0.f, 1.f, 0.f, "kayo", "stand", "phantom"};
        switched.stock_weapon = "phantom";
        const auto draw_switched = [&](double t) {
            renderer.draw(ctx.Get(), rtv.Get(), dsv.Get(), 64, 64, cam, env, false, t,
                          std::span{&switched, 1});
            return renderer.muzzle(2);
        };
        const auto p_idle = draw_switched(2.0);
        switched.equipping = true;
        switched.equip_seconds = 0.25f;
        const auto p_equip = draw_switched(2.25);
        switched.equip_seconds = 1.30f;
        const auto p_settled = draw_switched(3.30);
        REQUIRE(p_idle.has_value());
        REQUIRE(p_equip.has_value());
        REQUIRE(p_settled.has_value());
        CHECK(glm::distance(*p_idle, *p_equip) > .01f);
        CHECK(glm::distance(*p_idle, *p_settled) < .02f);

        // Reloading a non-AK class uses its own reload clip and returns to idle after the clip.
        av::agents::Instance phantom{3, 1, {0.f, 0.f, 0.f}, 0.f, 1.f, 0.f, "kayo", "stand", "phantom"};
        phantom.stock_weapon = "phantom";
        const auto draw_phantom = [&](double t, bool rel, float rel_sec) {
            phantom.reloading = rel;
            phantom.reload_seconds = rel_sec;
            renderer.draw(ctx.Get(), rtv.Get(), dsv.Get(), 64, 64, cam, env, false, t,
                          std::span{&phantom, 1});
            return renderer.muzzle(3);
        };
        const auto ph_idle = draw_phantom(4.0, false, -1.f);
        (void)draw_phantom(4.1, true, .1f);
        const auto ph_reload = draw_phantom(4.5, true, .5f);
        const auto ph_settled = draw_phantom(5.45, true, 3.45f);
        REQUIRE(ph_idle.has_value());
        REQUIRE(ph_reload.has_value());
        REQUIRE(ph_settled.has_value());
        CHECK(glm::distance(*ph_idle, *ph_reload) > .01f);
        CHECK(glm::distance(*ph_idle, *ph_settled) < .02f);
    }
}
