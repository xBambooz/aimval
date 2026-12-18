#include "../client/drill_audio.hpp"
#include "av/audio/ability_cues.hpp"
#include "sim_drill_fixture.hpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <set>

namespace {

using namespace av::sim;
using av::audio::Mixer;
namespace fs = std::filesystem;

bool have_upstream()
{
    if (fs::is_directory(test::upstream() / "app/site/aim-audio")) {
        return true;
    }
    std::cout << "Skipping audio asset checks: upstream audio clone unavailable\n";
    return false;
}

struct AssetsOverride {
    std::wstring previous;
    bool existed{};

    explicit AssetsOverride(const fs::path& path)
    {
        if (const auto* value = _wgetenv(L"AIMVAL_ASSETS")) {
            previous = value;
            existed = true;
        }
        _wputenv_s(L"AIMVAL_ASSETS", path.c_str());
    }
    ~AssetsOverride()
    {
        _wputenv_s(L"AIMVAL_ASSETS", existed ? previous.c_str() : L"");
    }
};

}

TEST_CASE("Ability audio catalog contains the upstream clips")
{
    const auto references = av::audio::ability_references();
    const std::set<std::string> unique(references.begin(), references.end());
    CHECK(references.size() == 74);
    CHECK(unique.size() == references.size());
    const av::audio::Bank bank(test::root);
    const auto all = bank.references();
    for (const auto& reference : references) {
        CAPTURE(reference);
        CHECK(std::ranges::find(all, reference) != all.end());
        if (have_upstream()) {
            const auto path = bank.resolve(reference);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }
}

TEST_CASE("Skin action folders match upstream")
{
    using av::audio::Bank;
    CHECK(Bank::rifle_folder("vandal", "") == "default-vandal");
    CHECK(Bank::rifle_folder("vandal", "champions-vandal-mvp") == "champions-vandal");
    CHECK(Bank::rifle_folder("vandal", "rgx-vandal-blue") == "rgx-vandal-yellow");
    CHECK(Bank::rifle_folder("vandal", "gaia-vandal-blue") == "gaia-vandal-orange");
    CHECK(Bank::rifle_folder("vandal", "primordium-vandal-red") == "primordium-vandal");
    CHECK(Bank::rifle_folder("vandal", "kuronami-vandal-black") == "kuronami-vandal-white");
    CHECK(Bank::rifle_folder("phantom", "recon-phantom-red") == "recon-phantom");
    CHECK(Bank::rifle_folder("phantom", "blastx-phantom") == "blastx-phantom");
    CHECK(Bank::rifle_folder("operator", "rogue-operator") == "rogue-operator");
    CHECK(Bank::rifle_folder("sheriff", "") == "");
    CHECK(Bank::melee_pack("orange-butterfly") == "blackmarket-butterfly");
    CHECK(Bank::melee_pack("half-life-crowbar") == "prime-axe");
    Bank bank(test::root);
    if (have_upstream()) {
        for (const auto* folder : {"default-vandal", "champions-vandal", "rgx-vandal-yellow",
                                   "gaia-vandal-orange", "primordium-vandal", "kuronami-vandal-white",
                                   "default-phantom", "blastx-phantom", "recon-phantom",
                                   "helix-phantom-purple", "default-operator", "rogue-operator"}) {
            CHECK(bank.resolve(std::string("media/") + folder + "/equip.wav"));
        }
        Mixer mixer(false);
        for (const auto& [weapon, skin] : std::array{
                 std::pair{"vandal", ""}, std::pair{"vandal", "champions-vandal"},
                 std::pair{"vandal", "rgx-vandal-yellow"}, std::pair{"vandal", "gaia-vandal-orange"},
                 std::pair{"vandal", "primordium-vandal"}, std::pair{"vandal", "kuronami-vandal-white"},
                 std::pair{"phantom", ""}, std::pair{"phantom", "blastx-phantom"},
                 std::pair{"phantom", "recon-phantom"}, std::pair{"phantom", "helix-phantom-purple"},
                 std::pair{"operator", ""}, std::pair{"operator", "rogue-operator"}}) {
            CAPTURE(weapon);
            CAPTURE(skin);
            CHECK(bank.play(mixer, av::audio::Cue::equip, weapon, skin, 1, {}, {}, true));
            CHECK(bank.play(mixer, av::audio::Cue::reload, weapon, skin, 1, {}, {}, true));
        }
        for (const auto* weapon : {"sheriff", "guardian", "ghost"}) {
            CHECK_FALSE(bank.play(mixer, av::audio::Cue::equip, weapon, "", 1, {}, {}, true, true));
            CHECK_FALSE(bank.play(mixer, av::audio::Cue::reload, weapon, "", 1, {}, {}, true, true));
        }
        for (const auto& [weapon, skin] : std::array{
                 std::pair{"vandal", "champions-vandal"},
                 std::pair{"vandal", "primordium-vandal"},
                 std::pair{"sheriff", "arcane-sheriff"}}) {
            CAPTURE(weapon);
            CAPTURE(skin);
            CHECK(bank.play(mixer, av::audio::Cue::inspect, weapon, skin, 1, {}, {}, true));
        }
        for (const auto* skin : {"blackmarket-butterfly", "orange-butterfly", "half-life-crowbar"}) {
            CAPTURE(skin);
            CHECK(bank.play(mixer, av::audio::Cue::equip, "melee", skin, 1, {}, {}, true));
            CHECK(bank.play_melee(mixer, skin, false, false, false, 0,
                                  av::melee::NaruForm::katana, true));
        }
    }
}

TEST_CASE("Ability audio follows Jett and Neon simulation events once")
{
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    AbilityView view;
    state.enabled = true;
    state.agent = AgentId::jett;
    std::vector<AbilityEvent> events;
    auto tick = [&](std::uint64_t t, bool shot = false, bool alternate = false, unsigned pellets = 1) {
        audio.ability_step(state, view, events, t, shot, alternate, pellets);
        audio.ability_step(state, view, events, t, shot, alternate, pellets);
        events.clear();
    };
    const auto count = [&](std::string_view path) {
        const auto it = audio.ability_requested.find(std::string("aim-audio/") + std::string(path) + ".wav");
        return it == audio.ability_requested.end() ? 0u : it->second;
    };
    events.push_back({AbilityEventType::accepted, AbilitySlot::e});
    tick(1);
    events.push_back({AbilityEventType::accepted, AbilitySlot::q});
    tick(2);
    state.bladestormActive = true;
    events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "equip"});
    tick(3);
    state.tailwindPhase = 3;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "dash"});
    tick(4);
    state.tailwindPhase = 0;
    tick(5);
    tick(6, true);
    tick(7, true, true, 3);
    events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "equip"});
    tick(8);
    CHECK(count("jett/prime") == 1);
    CHECK(count("jett/updraft") == 1);
    CHECK(count("jett/equip") == 1);
    CHECK(count("jett/equip-weapon") == 1);
    CHECK(count("jett/dash") == 1);
    CHECK(count("jett/equip-dash") == 1);
    CHECK(count("jett/throw") == 2);
    CHECK(count("jett/burst-3") == 1);
    CHECK(count("jett/burst-last") == 1);
    state.agent = AgentId::neon;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "high-gear"});
    tick(9);
    tick(10);
    CHECK(count("neon/equip") == 1);
    CHECK(count("neon/bar-1") == 0);
    view.sprinting = true;
    tick(11);
    tick(12);
    CHECK(count("neon/bar-1") == 1);
    CHECK(count("neon/bar-2") == 1);
    view.sprinting = false;
    view.sliding = true;
    tick(13);
    tick(14);
    CHECK(count("neon/slide-1") == 1);
    CHECK(count("neon/slide-whoosh-1") == 1);
    CHECK(count("neon/slide-concrete-1") == 1);
    CHECK(count("neon/slide-skid-1") == 1);
    view.sliding = false;
    tick(15);
    if (have_upstream()) CHECK(audio.ability_played == audio.ability_requested);
}

TEST_CASE("Cloudburst audio follows cast, flight, zone and equip")
{
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    state.enabled = true;
    state.agent = AgentId::jett;
    state.bladestormActive = true;
    AbilityView view;
    std::vector<AbilityEvent> events{{AbilityEventType::accepted, AbilitySlot::c}};
    state.cloudburst.phase = 1;
    state.cloudburst.blockUntil = 4;
    audio.ability_step(state, view, events, 1, false, false, 0);
    events.clear();
    state.cloudburst.phase = 2;
    state.cloudburst.since = 2;
    audio.ability_step(state, view, events, 2, false, false, 0);
    audio.ability_step(state, view, events, 2, false, false, 0);
    state.cloudburst.phase = 0;
    state.cloudburst.zones[0].bornTick = 3;
    audio.ability_step(state, view, events, 3, false, false, 0);
    audio.ability_step(state, view, events, 4, false, false, 0);
    for (const auto* name : {"smoke-throw", "smoke-flight", "smoke-form", "smoke-loop", "equip-smoke"}) {
        CHECK(audio.ability_requested[std::string("aim-audio/jett/") + name + ".wav"] == 1);
    }
    CHECK(audio.remote_ability_requested.empty());
}

TEST_CASE("Scene smoke plays the form hit and the holding tone")
{
    aimval::DrillAudio audio(test::root, false);
    audio.scene_smoke({1, 0, -2}, 0.25);
    CHECK(audio.ability_requested["aim-audio/jett/smoke-form.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/smoke-loop.wav"] == 1);
}

TEST_CASE("Neon foley follows movement transitions and step clock")
{
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    state.enabled = state.highGear = true;
    state.agent = AgentId::neon;
    AbilityView view;
    PlayerState player;
    player.grounded = true;
    player.velocity.x = 5.4;
    const auto count = [&](std::string_view group) {
        unsigned total = 0;
        const auto prefix = std::string("aim-audio/neon/") + std::string(group) + "-";
        for (const auto& [path, n] : audio.ability_requested)
            if (path.starts_with(prefix)) total += n;
        return total;
    };
    for (unsigned tick = 1; tick <= 37; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("run") == 0);
    audio.neon_foley(state, view, player, 38);
    audio.neon_foley(state, view, player, 38);
    CHECK(count("run") == 1);
    // Below 0.6 * 5.4 (3.24 m/s) or crouched decays the step clock without firing.
    player.velocity.x = 3.2;
    for (unsigned tick = 39; tick <= 80; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("run") == 1);
    player.velocity.x = 5.4;
    player.crouchAmount = 1.0;
    for (unsigned tick = 81; tick <= 125; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("run") == 1);
    player.crouchAmount = 0.0;
    view.sprinting = true;
    for (unsigned tick = 126; tick <= 163; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("sprint") == 1);
    player.grounded = false;
    audio.neon_foley(state, view, player, 164);
    CHECK(count("jump") == 1);
    CHECK(count("air") == 1);
    player.grounded = true;
    audio.neon_foley(state, view, player, 165);
    CHECK(count("land") == 1);
    view.sliding = true;
    for (unsigned tick = 166; tick <= 240; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("sprint") == 1);
    state.highGear = false;
    audio.neon_foley(state, view, player, 241);
    CHECK(count("jump") == 1);
    if (have_upstream()) CHECK(audio.ability_played == audio.ability_requested);
}

TEST_CASE("Remote ability audio plays spatialized Jett and Neon cues and foley independently")
{
    aimval::DrillAudio audio(test::root, false);
    MovementPose listener;
    listener.eye = {0, 1.6, 0};
    listener.view = {0, 0};
    audio.listen(listener);

    AbilityState local_state;
    local_state.enabled = local_state.highGear = true;
    local_state.agent = AgentId::neon;
    AbilityView local_view;
    local_view.sprinting = true;
    PlayerState local_player;
    local_player.grounded = true;
    local_player.velocity.x = 5.4;

    AbilityState remote_state;
    remote_state.enabled = true;
    remote_state.agent = AgentId::jett;
    AbilityView remote_view;
    PlayerState remote_player;
    remote_player.position = {4, 0, -6};
    remote_player.grounded = true;
    remote_player.velocity.x = 5.4;

    const auto count_remote = [&](std::string_view prefix) {
        unsigned total = 0;
        for (const auto& [path, n] : audio.remote_ability_requested)
            if (path.starts_with(std::string("aim-audio/") + std::string(prefix))) total += n;
        return total;
    };
    const auto played_remote = [&](std::string_view prefix) {
        unsigned total = 0;
        for (const auto& [path, n] : audio.remote_ability_played)
            if (path.starts_with(std::string("aim-audio/") + std::string(prefix))) total += n;
        return total;
    };

    std::vector<AbilityEvent> events;
    events.push_back({AbilityEventType::accepted, AbilitySlot::e});
    audio.remote_ability_step(2, remote_state, remote_view, events, 1, remote_player, false, false, 1);
    audio.remote_ability_step(2, remote_state, remote_view, events, 1, remote_player, false, false, 1);
    events.clear();
    remote_state.tailwindPhase = 3;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "dash"});
    audio.remote_ability_step(2, remote_state, remote_view, events, 2, remote_player, false, false, 1);
    events.clear();
    remote_state.bladestormActive = true;
    events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "equip"});
    audio.remote_ability_step(2, remote_state, remote_view, events, 3, remote_player, false, false, 1);
    events.clear();
    audio.remote_ability_step(2, remote_state, remote_view, events, 4, remote_player, true, true, 4);
    CHECK(count_remote("jett/prime") == 1);
    CHECK(count_remote("jett/dash") == 1);
    CHECK(count_remote("jett/equip") == 1);
    CHECK(count_remote("jett/throw") == 1);
    CHECK(count_remote("jett/burst-4") == 1);
    CHECK(count_remote("jett/burst-last") == 1);

    // Switch remote actor to Neon High Gear while local Neon runs its own independent clock.
    remote_state = {};
    remote_state.enabled = remote_state.highGear = true;
    remote_state.agent = AgentId::neon;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "high-gear"});
    audio.remote_ability_step(2, remote_state, remote_view, events, 5, remote_player, false, false, 1);
    events.clear();
    audio.ability_step(local_state, local_view, events, 5, false, false, 1);
    audio.neon_foley(local_state, local_view, local_player, 5);

    remote_view.sprinting = true;
    for (unsigned tick = 6; tick <= 43; ++tick) {
        audio.remote_ability_step(2, remote_state, remote_view, events, tick, remote_player,
                                  false, false, 1);
    }
    remote_player.grounded = false;
    audio.remote_ability_step(2, remote_state, remote_view, events, 44, remote_player, false, false, 1);
    remote_player.grounded = true;
    audio.remote_ability_step(2, remote_state, remote_view, events, 45, remote_player, false, false, 1);
    remote_view.sprinting = false;
    remote_view.sliding = true;
    audio.remote_ability_step(2, remote_state, remote_view, events, 46, remote_player, false, false, 1);
    CHECK(count_remote("neon/equip") == 1);
    CHECK(count_remote("neon/bar-1") == 1);
    CHECK(count_remote("neon/bar-2") == 1);
    CHECK(count_remote("neon/sprint-") == 1);
    CHECK(count_remote("neon/jump-") == 1);
    CHECK(count_remote("neon/air-") == 1);
    CHECK(count_remote("neon/land-") == 1);
    CHECK(count_remote("neon/slide-") >= 4);
    if (have_upstream()) {
        CHECK(played_remote("neon/sprint-") == 1);
        CHECK(played_remote("neon/jump-") == 1);
        CHECK(played_remote("neon/land-") == 1);
    }

    // Beyond the 52.5 m movement range, remote cues are requested but muted before mixer playback.
    const auto played_before = played_remote("neon/jump-");
    remote_view.sliding = false;
    remote_player.position = {0, 0, -60};
    remote_player.grounded = false;
    audio.remote_ability_step(2, remote_state, remote_view, events, 47, remote_player, false, false, 1);
    CHECK(count_remote("neon/jump-") == 2);
    CHECK(played_remote("neon/jump-") == played_before);
}

TEST_CASE("Ability audio follows live drill ticks")
{
    DrillFile file;
    file.doc.rules.duration = 4;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {80, 1, 80};
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.agent = AgentId::neon});
    aimval::DrillAudio audio(test::root, false);
    for (unsigned t = 1; t <= 110; ++t) {
        DrillInput input;
        input.ability3 = t == 1;
        input.movement.forward = t >= 2;
        input.alternate = t == 100;
        round.step(input);
        audio.step(round, input.alternate);
        const auto get = [&](const char* name) {
            const auto it = audio.ability_requested.find(std::string("aim-audio/neon/") + name + ".wav");
            return it == audio.ability_requested.end() ? 0u : it->second;
        };
        CHECK(get("equip") == 1);
        CHECK(get("bar-1") == (t >= 78 ? 1 : 0));
        CHECK(get("bar-2") == (t >= 78 ? 1 : 0));
        CHECK(get("slide-1") == (t >= 100 ? 1 : 0));
        CHECK(get("slide-whoosh-1") == (t >= 100 ? 1 : 0));
        CHECK(get("slide-concrete-1") == (t >= 100 ? 1 : 0));
        CHECK(get("slide-skid-1") == (t >= 100 ? 1 : 0));
    }
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::step)] == 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::land)] == 0);
    unsigned neon_steps = 0;
    for (const auto& [path, n] : audio.ability_requested) {
        if (path.starts_with("aim-audio/neon/run-") || path.starts_with("aim-audio/neon/sprint-"))
            neon_steps += n;
    }
    CHECK(neon_steps > 0);
    if (have_upstream()) CHECK(audio.ability_played == audio.ability_requested);
}

TEST_CASE("Jett audio follows live drill events and shots")
{
    DrillFile file;
    file.doc.rules.duration = 4;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {80, 1, 80};
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.agent = AgentId::jett});
    aimval::DrillAudio audio(test::root, false);
    for (unsigned t = 1; t <= 340; ++t) {
        DrillInput input;
        input.ultimate = t == 1;
        input.ability3 = t == 1 || t == 130;
        input.ability2 = t == 320;
        input.fire = t >= 170 && t < 200;
        input.alternate = t == 250;
        const auto before = audio.ability_requested;
        const auto old_shots = round.result().shots;
        round.step(input);
        audio.step(round, input.alternate);
        const auto changed = [&](const char* name) {
            const auto path = std::string("aim-audio/jett/") + name + ".wav";
            const auto get = [&](const auto& counts) {
                const auto it = counts.find(path);
                return it == counts.end() ? 0u : it->second;
            };
            return get(audio.ability_requested) - get(before);
        };
        const auto event = [&](AbilityEventType type, AbilitySlot slot, std::string_view reason = {}) {
            return std::ranges::any_of(round.ability_events(), [&](const auto& item) {
                return item.type == type && item.slot == slot && item.reason == reason;
            });
        };
        CHECK(changed("prime") == event(AbilityEventType::accepted, AbilitySlot::e));
        CHECK(changed("dash") == event(AbilityEventType::start, AbilitySlot::e, "dash"));
        CHECK(changed("updraft") == event(AbilityEventType::accepted, AbilitySlot::q));
        CHECK(changed("equip") == event(AbilityEventType::swap, AbilitySlot::x, "equip"));
        CHECK(changed("throw") == (round.result().shots > old_shots));
        CHECK(changed("burst-last") == (round.result().shots > old_shots && input.alternate));
    }
    CHECK(audio.ability_requested["aim-audio/jett/prime.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/dash.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/updraft.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/equip.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/equip-dash.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/burst-last.wav"] == 1);
}

TEST_CASE("Audio bank references decode fully without a playback device")
{
    if (!have_upstream()) {
        return;
    }
    const av::audio::Bank bank(test::root);
    unsigned decoded = 0;
    for (const auto& reference : bank.references()) {
        CAPTURE(reference);
        const auto path = bank.resolve(reference);
        REQUIRE(path);
        CHECK(av::audio::decodes(*path));
        ++decoded;
    }
    CHECK(decoded >= 100);
    std::cout << "Decoded " << decoded << " referenced samples offline\n";
}

TEST_CASE("Audio scripted drill renders an offline WAV")
{
    if (!have_upstream()) {
        return;
    }
    const test::DrillResources resources;
    DrillFile file;
    file.doc.rules.duration = 7;
    file.doc.rules.weapon = "sheriff";
    file.doc.rules.fireMode = "single";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {40, 1, 40};
    floor.collidable = true;
    file.doc.blocks.push_back(floor);
    SceneActor actor;
    actor.id = "shooter";
    actor.health = 250;
    actor.body.weapon = "vandal";
    ShooterBehavior shooter;
    shooter.difficulty = "easy";
    shooter.reaction = {.1, .1};
    shooter.aimErrorDeg = 45;
    shooter.maxRangeM = 60;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});
    file.doc.actors.push_back(actor);
    SceneSpawner spawn;
    spawn.id = "spawn";
    spawn.actorTemplateId = actor.id;
    spawn.kind = SpawnerKind::fixed;
    spawn.maxAlive = 1;
    spawn.position = {0, 0, -8};
    spawn.faceTarget = true;
    file.doc.spawners.push_back(spawn);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 7});
    aimval::DrillAudio audio(test::root, false, "arcane-sheriff");
    REQUIRE_FALSE(audio.mixer.playback_device_open());
    audio.mixer.volume(.65f);
    std::vector<float> mix;
    constexpr auto samples_per_tick = Mixer::channels * Mixer::sample_rate / 128;
    while (!round.result().complete && round.tick() < 128 * 8) {
        DrillInput input;
        const auto tick = round.tick();
        input.fire = tick == 160 || tick == 545 || tick == 625 || tick == 705;
        input.reload = tick == 256;
        input.movement.strafe = tick > 730 ? 1 : 0;
        // 1.5.0 posed hitboxes put every level shot on the head; aim the second shot at
        // the chest so the round still plays a body hit.
        if (tick >= 540 && tick <= 550) {
            input.movement.view.pitch = -.05;
        }
        round.step(input);
        audio.step(round, false);
        const auto start = mix.size();
        mix.resize(start + samples_per_tick);
        REQUIRE(audio.mixer.render(std::span(mix).subspan(start)));
    }
    REQUIRE(round.result().complete);
    const auto out = test::root / "build/validation/m4-audio";
    fs::create_directories(out);
    REQUIRE(av::audio::write_wave(out / "round.wav", mix));
    REQUIRE(av::audio::decodes(out / "round.wav"));
    nlohmann::json report{{"playback_device_open", audio.mixer.playback_device_open()},
                          {"device_peak", 0}, {"sim_hits", round.result().hits},
                          {"sim_headshots", round.result().headshots}};
    float peak = 0;
    for (float sample : mix) {
        peak = std::max(peak, std::abs(sample));
    }
    report["offline_peak"] = peak;
    constexpr std::array names{"fire", "alternate", "enemy", "equip", "reload", "body",
                               "head", "kill", "step", "land", "grid"};
    for (unsigned i = 0; i < names.size(); ++i) {
        report["events"][names[i]] = audio.played[i];
    }
    std::ofstream log(out / "round.json");
    log << report.dump(2) << '\n';
    REQUIRE(log.good());
    CHECK(audio.played[0] > 0);
    CHECK(audio.played[2] > 0);
    CHECK(audio.played[3] > 0);
    CHECK(audio.played[4] > 0);
    CHECK(audio.played[5] > 0);
    CHECK(audio.played[6] > 0);
    CHECK(audio.played[7] > 0);
    CHECK(audio.played[8] > 0);
    CHECK(peak > 0);
    std::cout << report.dump() << '\n';
}

TEST_CASE("Audio preloaded PCM survives stopped voices and a removed source file")
{
    const auto path = test::root / "build/validation/preload.wav";
    fs::create_directories(path.parent_path());
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    Mixer mixer;
    REQUIRE(mixer.preload(path));
    REQUIRE(mixer.preload(path));
    fs::remove(path);
    for (int i = 0; i < 3; ++i) {
        REQUIRE(mixer.play(path));
        std::array<float, 1024> samples{};
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float value) { return std::abs(value) > .01f; }));
        mixer.stop();
    }
}

TEST_CASE("Audio mixer pans positions and applies master volume offline")
{
    if (!have_upstream()) {
        return;
    }
    const av::audio::Bank bank(test::root);
    const auto sound = bank.resolve("aim-audio/default-weapons/vandal.ogg");
    REQUIRE(sound);
    const auto energy = [&](float position, float volume) {
        Mixer mixer;
        REQUIRE_FALSE(mixer.playback_device_open());
        mixer.volume(volume);
        mixer.listener({}, {0, 0, -1});
        REQUIRE(mixer.play(*sound, 1, 1, glm::vec3(position, 0, 0)));
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels);
        REQUIRE(mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) {
            channels[i % 2] += std::abs(samples[i]);
        }
        return channels;
    };
    const auto left = energy(-6, 1);
    const auto right = energy(6, 1);
    CHECK(left[0] > left[1]);
    CHECK(right[1] > right[0]);
    const auto muted = energy(6, 0);
    CHECK(muted[0] == 0);
    CHECK(muted[1] == 0);
}

TEST_CASE("Local player bus is six dB below effects and follows volume settings")
{
    const auto path = test::root / "build/validation/local-bus.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    const auto peak = [&](av::audio::VoiceGroup group, float effects, float master) {
        Mixer mixer;
        mixer.volume(master);
        mixer.channel_gains(effects, 1);
        REQUIRE(mixer.play(path, 1, 1, {}, group));
        std::array<float, 2048> samples{};
        REQUIRE(mixer.render(samples));
        float result = 0;
        for (const auto sample : samples) result = std::max(result, std::abs(sample));
        return result;
    };
    const auto world = peak(av::audio::VoiceGroup::general, 1, 1);
    const auto local = peak(av::audio::VoiceGroup::local_player, 1, 1);
    REQUIRE(world > 0);
    std::cout << "Local bus peaks: world=" << world << " local=" << local
              << " ratio=" << local / world << '\n';
    CHECK(local / world == doctest::Approx(.501187f).epsilon(.01));
    CHECK(peak(av::audio::VoiceGroup::action, 1, 1) / world ==
          doctest::Approx(.501187f).epsilon(.01));
    CHECK(peak(av::audio::VoiceGroup::local_player, .5f, .5f) / local ==
          doctest::Approx(.25f).epsilon(.01));
}

TEST_CASE("Audio session applies both sliders before ambience and during playback")
{
    const auto path = test::root / "build/validation/session-volume.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    aimval::DrillAudio audio(test::root, false);
    audio.set_volume(.5f, .5f);
    REQUIRE(audio.mixer.play(path, 1, 1, {}, av::audio::VoiceGroup::ambience));
    const auto peak = [&] {
        std::array<float, 2048> samples{};
        REQUIRE(audio.mixer.render(samples));
        return *std::ranges::max_element(samples);
    };
    CHECK(peak() == doctest::Approx(.0625f));
    audio.set_volume(1, .5f);
    CHECK(peak() == doctest::Approx(.125f));
    audio.set_volume(1, .25f);
    CHECK(peak() == doctest::Approx(.0625f));
    audio.mixer.stop();
    fs::remove(path);
}

TEST_CASE("Positioned footstep mixer pans and fades to silence at the configured range")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    const auto energy = [&](glm::vec3 position) {
        aimval::DrillAudio audio(test::root, false);
        audio.listen({});
        const auto bed = audio.bank().resolve("aim-audio/default-weapons/vandal.ogg");
        REQUIRE(bed);
        REQUIRE(audio.mixer.play(*bed, 0, 1, {}, av::audio::VoiceGroup::ambience, 0, true));
        audio.positioned(Cue::step, "", Vec3(position.x, position.y, position.z));
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels);
        REQUIRE(audio.mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) channels[i % 2] += std::abs(samples[i]);
        return channels;
    };
    const auto config = av::read_json(test::root / "data/audio/duel-cues.json");
    const auto range = config.at("spatial").at("range_m").at("step").get<float>();
    const auto left = energy({-range / 4, 0, 0});
    const auto right = energy({range / 4, 0, 0});
    const auto farther = energy({range / 2, 0, 0});
    CHECK(left[0] > left[1]);
    CHECK(right[1] > right[0]);
    CHECK(farther[1] == doctest::Approx(right[1] * 2 / 3));
    CHECK(energy({range, 0, 0}) == std::array<double, 2>{});

    const av::audio::Bank bank(test::root);
    CHECK(bank.spatial_mix(Cue::step, {}, {0, 3, -6}, false).pitch > 1);
    CHECK(bank.spatial_mix(Cue::step, {}, {0, -3, -6}, false).pitch < 1);
    CHECK(bank.spatial_mix(Cue::equip, {}, {0, 0, -1}, false).gain == 0);
    // Upstream jp(d) = .7 / (1 + d / 14) for drills and Duels, with no silenced range cut.
    CHECK(bank.spatial_mix(Cue::enemy, {}, {0, 0, -20}, false, "vandal").gain ==
          doctest::Approx(1.f / (1.f + 20.f / 14.f)));
    CHECK(bank.spatial_mix(Cue::enemy, {}, {0, 0, -60}, false, "phantom").gain ==
          doctest::Approx(1.f / (1.f + 60.f / 14.f)));
    const auto distant = bank.spatial_mix(Cue::enemy, {}, {0, 0, -112}, false, "phantom");
    CHECK(distant.gain == doctest::Approx(1.f / 9.f));
    CHECK(distant.pitch == 1.f);
    CHECK(bank.spatial_mix(Cue::enemy, {}, {}, false, "vandal").gain == doctest::Approx(1));
}

TEST_CASE("Map ambience matches extracted clips and stays outside gameplay voices")
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("aimval-map-ambience-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto wave = root / "assets-local/media/ambience/test-map/0001_Test_Bed_Loop (SFX).wav";
    fs::create_directories(wave.parent_path());
    fs::create_directories(root / "data");
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .2f);
    REQUIRE(av::audio::write_wave(wave, tone));
    {
        std::ofstream manifest(root / "data/map-ambience.json");
        manifest << R"({"maps":{"test-map":{"clips":[{"path":"media/ambience/test-map/0001_Test_Bed_Loop (SFX).wav"}],"emitters":[{"event":"Play_Test_Bed_Loop","mode":"2d","loop":true,"kind":"unknown"},{"event":"Play_Test_Bed_Loop","mode":"2d","loop":true,"kind":"unknown"},{"event":"Play_Test_Bed_Loop","mode":"3d","loop":true,"kind":"positional_loop","position":{"x":0,"y":0,"z":0}}]}}})";
    }

    {
        AssetsOverride override(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        CHECK(bank.play_ambience(mixer, "missing-map") == 0);
        CHECK(bank.play_ambience(mixer, "test-map") == 2);
        for (int i = 0; i < 80; ++i) {
            REQUIRE(mixer.play(wave));
        }
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 5);
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
        mixer.stop(av::audio::VoiceGroup::ambience);
        samples.assign(Mixer::sample_rate * Mixer::channels / 5, 0);
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::none_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
    }
    fs::remove_all(root);
}

TEST_CASE("Map ambience volume applies live to the ambience voices")
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("aimval-map-ambience-volume-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto wave = root / "assets-local/media/ambience/test-map/bed.wav";
    fs::create_directories(wave.parent_path());
    fs::create_directories(root / "data");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 4, .2f);
    REQUIRE(av::audio::write_wave(wave, tone));
    std::ofstream(root / "data/map-ambience.json")
        << R"({"maps":{"test-map":{"clips":[{"path":"media/ambience/test-map/bed.wav"}],"emitters":[{"event":"Play_Test_Bed_Loop","mode":"2d","loop":true,"kind":"unknown"}]}}})";

    AssetsOverride override_assets(root / "assets-local");
    aimval::DrillAudio audio(root, false);
    REQUIRE(audio.start_ambience("test-map") == 1);
    const auto peak = [&] {
        std::array<float, 4096> samples{};
        REQUIRE(audio.mixer.render(samples));
        return *std::ranges::max_element(samples);
    };
    const auto full = peak();
    REQUIRE(full > .01f);
    audio.set_ambience_volume(.5f);
    CHECK(peak() == doctest::Approx(full * .5f).epsilon(.05));
    audio.set_ambience_volume(0);
    CHECK(peak() == doctest::Approx(0).epsilon(.001));
    fs::remove_all(root);
}

TEST_CASE("Map ambience manifest starts extracted clips for every map")
{
    auto root = test::root;
    auto manifest_path = root / "data/map-ambience.json";
    if (!fs::is_regular_file(manifest_path)) {
        root /= "build/dev/apps/client";
        manifest_path = root / "data/map-ambience.json";
    }
    if (!fs::is_regular_file(manifest_path)) {
        MESSAGE("Skipping map ambience check: manifest unavailable");
        return;
    }

    const auto manifest = av::read_json(manifest_path);
    av::audio::Bank bank(root);
    bool have_assets = false;
    for (const auto& [map, entry] : manifest.at("maps").items()) {
        for (const auto& clip : entry.at("clips")) {
            if (bank.resolve(clip.at("path").get<std::string>())) {
                have_assets = true;
                break;
            }
        }
        if (have_assets) break;
    }
    if (!have_assets) {
        MESSAGE("Skipping map ambience check: local WAVs unavailable");
        return;
    }

    Mixer mixer;
    for (auto item = manifest.at("maps").begin(); item != manifest.at("maps").end(); ++item) {
        CAPTURE(item.key());
        std::set<std::string> global_events;
        std::set<std::string> spatial_emitters;
        for (const auto& emitter : item.value().at("emitters")) {
            const auto event = emitter.at("event").get<std::string>();
            if (emitter.value("mode", std::string{}) == "3d") {
                spatial_emitters.insert(event + emitter.at("position").dump());
            } else {
                global_events.insert(event);
            }
        }
        CHECK(bank.play_ambience(mixer, item.key()) ==
              spatial_emitters.size() + global_events.size());
    }
}

TEST_CASE("Announcer manifest maps Duel events and local clips play with a separate volume")
{
    namespace fs = std::filesystem;
    const auto manifest = av::read_json(test::root / "data/audio/announcer.json");
    const auto& events = manifest.at("events");
    for (const auto* name : {"session_start", "first_scene", "lead_taken", "lead_lost", "tied",
                             "ten_left", "last_scene", "victory", "defeat", "pause", "resume"}) {
        CAPTURE(name);
        REQUIRE(events.contains(name));
    }
    const std::array mapped_events{"first_scene", "ten_left", "five_left", "last_scene",
                                   "streak", "victory"};
    for (const auto* name : mapped_events) {
        CAPTURE(name);
        CHECK_FALSE(events.at(name).at("line").get<std::string>().empty());
    }
    for (const auto* name : {"session_start", "lead_taken",
                             "lead_lost", "tied", "defeat", "pause", "resume"}) {
        CAPTURE(name);
        CHECK(events.at(name).at("line").get<std::string>().empty());
    }

    const auto root = fs::temp_directory_path() / ("aimval-announcer-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    fs::create_directories(root / "assets-local/media/announcer");
    std::ofstream(root / "data/audio/announcer.json") << manifest.dump(2) << '\n';
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 4, .25f);
    for (const auto* name : {"first_scene", "victory"}) {
        CAPTURE(name);
        REQUIRE(av::audio::write_wave(root / "assets-local/media/announcer" /
                                          (std::string(name) + ".wav"), tone));
    }

    // Keep the temp assets layer even when the test runner sets AIMVAL_ASSETS.
    AssetsOverride override_assets(root / "assets-local");
    aimval::DrillAudio audio(root, false);
    CHECK(audio.bank().announcer_lines().size() == 13);
    REQUIRE(audio.bank().announcer_line("first_scene"));
    CHECK(audio.bank().announcer_line("first_scene")->mapped());
    REQUIRE(audio.bank().announcer_line("lead_taken"));
    CHECK_FALSE(audio.bank().announcer_line("lead_taken")->mapped());
    CHECK_FALSE(audio.announcer("lead_taken"));

    const auto peak = [&] {
        std::array<float, 4096> samples{};
        REQUIRE(audio.mixer.render(samples));
        return *std::ranges::max_element(samples);
    };
    audio.set_announcer_volume(1);
    audio.set_volume(1, 0);
    REQUIRE(audio.announcer("first_scene"));
    const auto full = peak();
    CHECK(full > .1f);
    audio.set_announcer_volume(.5f);
    const auto half = peak();
    CHECK(half == doctest::Approx(full * .5f).epsilon(.05));
    audio.set_announcer_volume(0);
    const auto muted = peak();
    CHECK(muted == doctest::Approx(0).epsilon(.001));
    fs::remove_all(root);
}

TEST_CASE("Announcer local clips decode when the player has staged them")
{
    const av::audio::Bank bank(test::root);
    unsigned decoded = 0, missing = 0;
    for (const auto& line : bank.announcer_lines()) {
        if (!line.mapped()) continue;
        const auto path = bank.resolve(line.clip);
        if (!path) {
            ++missing;
            continue;
        }
        CAPTURE(line.event);
        CHECK(av::audio::decodes(*path));
        ++decoded;
    }
    if (!decoded) {
        MESSAGE("Skipping announcer local clip check: run tools/audio/extract-announcer.ps1");
    }
    CHECK(decoded + missing == 6);
}

TEST_CASE("Measured Wwise attenuation curves and directional gunfire follow the reference")
{
    namespace fs = std::filesystem;
    const auto reference = av::read_json(test::root / "data/audio/spatial-reference.json");
    const auto& measured = reference.at("curves").at("tac_f_5250");
    CHECK(measured.at("range_m").get<float>() == doctest::Approx(52.5f));
    REQUIRE(measured.at("points").size() == 4);
    CHECK(measured.at("points")[1][0].get<float>() == doctest::Approx(2.f));
    CHECK(measured.at("points")[2][1].get<float>() == doctest::Approx(.126f));
    CHECK(reference.at("cues").at("step") == "tac_f_5250");
    CHECK(reference.at("cues").at("land") == "tac_e_4250");
    CHECK(reference.at("cues").at("jump") == "tac_d_3250");
    CHECK(reference.at("cues").at("reload") == "tac_c_2250");
    CHECK(reference.at("cues").at("equip") == "tac_a_750");

    const auto root = fs::temp_directory_path() / ("aimval-spatial-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    auto cues = av::read_json(test::root / "data/audio/duel-cues.json");
    cues["spatial"]["reference_falloff"] = true;
    cues["spatial"]["occlusion_enabled"] = true;
    cues["spatial"]["directional_gunfire"] = true;
    cues["spatial"]["enemy_fire_linear_falloff"] = true;
    std::ofstream(root / "data/audio/duel-cues.json") << cues.dump(2) << '\n';
    REQUIRE(fs::copy_file(test::root / "data/audio/spatial-reference.json",
                          root / "data/audio/spatial-reference.json"));

    using av::audio::Cue;
    using av::audio::GunfireAspect;
    av::audio::Bank reference_bank(root);
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, 0, -2}, false).gain ==
          doctest::Approx(1));
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, 0, -50}, false).gain ==
          doctest::Approx(.126f));
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, 0, -52.5f}, false).gain == 0);
    const auto at_ten = reference_bank.spatial_mix(Cue::step, {}, {0, 0, -10}, false).gain;
    CHECK(at_ten == doctest::Approx(1 - (10.f - 2.f) / (50.f - 2.f) * (1 - .126f)));
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, 0, -10}, true).gain ==
          doctest::Approx(at_ten * .55f));
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, 3, -10}, false).pitch > 1);
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, -3, -10}, false).pitch < 1);
    CHECK(reference_bank.spatial_mix(Cue::enemy, {}, {0, 0, -10}, false, "vandal").gain ==
          doctest::Approx(1 - 10.f / 90));

    const glm::vec3 source{0, 0, -10};
    CHECK(reference_bank.gunfire_aspect({}, source, {0, 0, 1}) == GunfireAspect::toward);
    CHECK(reference_bank.gunfire_aspect({}, source, {1, 0, 0}) == GunfireAspect::beside);
    CHECK(reference_bank.gunfire_aspect({}, source, {0, 0, -1}) == GunfireAspect::away);
    const auto toward = reference_bank.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                                                  glm::vec3{0, 0, 1}).gain;
    const auto beside = reference_bank.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                                                  glm::vec3{1, 0, 0}).gain;
    const auto away = reference_bank.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                                                glm::vec3{0, 0, -1}).gain;
    CHECK(toward > beside);
    CHECK(beside > away);
    CHECK(toward == doctest::Approx(1 - 10.f / 90));
    CHECK(beside == doctest::Approx(toward * .8f));
    CHECK(away == doctest::Approx(toward * .62f));
    const auto suppressed_toward = reference_bank.spatial_mix(Cue::enemy, {}, source, false,
                                                              "phantom", glm::vec3{0, 0, 1}).gain;
    const auto suppressed_beside = reference_bank.spatial_mix(Cue::enemy, {}, source, false,
                                                              "phantom", glm::vec3{1, 0, 0}).gain;
    CHECK(reference_bank.spatial_mix(Cue::enemy, {}, {0, 0, -60}, false, "phantom").gain == 0);
    CHECK(suppressed_beside == doctest::Approx(suppressed_toward * .8f * .8f));

    av::audio::Bank legacy(test::root);
    CHECK(legacy.spatial_mix(Cue::step, {}, {0, 0, -10}, false).gain ==
          doctest::Approx(1 - 10.f / 52.5f));
    CHECK(legacy.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                             glm::vec3{0, 0, 1}).gain == doctest::Approx(1.f / (1.f + 10.f / 14.f)));
    fs::remove_all(root);
}

TEST_CASE("Audio bank plays Warden and Bandit fire variants offline")
{
    if (!have_upstream()) {
        return;
    }
    av::audio::Bank bank(test::root);
    for (const auto* weapon : {"warden", "bandit"}) {
        CAPTURE(weapon);
        Mixer mixer;
        REQUIRE_FALSE(mixer.playback_device_open());
        mixer.volume(1);
        for (int shot = 0; shot < 5; ++shot) {
            REQUIRE(bank.play(mixer, av::audio::Cue::fire, weapon, "", 0));
        }
        std::array<float, 4096> samples{};
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .01f; }));
    }
}

TEST_CASE("Enemy fire plays crisp weapon clips with spatial direction and distance")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    av::audio::Bank bank(test::root);
    Mixer mixer;
    const glm::vec3 source{0, 0, -10};
    const av::audio::SpatialMix mix{.5f, 1};
    // Remote Vandal plays the crisp base clip, falling back to default-weapons/vandal.ogg only if missing.
    REQUIRE(bank.play(mixer, Cue::enemy, "vandal", {}, 1, source, mix));
    CHECK(bank.last_clip().path == "media/vandal.rgT5EY0P.ogg");
    CHECK(bank.last_clip().spatial);
    CHECK(bank.last_clip().gain == doctest::Approx(.5f * .5f));
    CHECK(bank.last_clip().pitch >= .97f);
    CHECK(bank.last_clip().pitch <= 1.03f);
    // Other bot weapons play their base clip (cb and Ge in Dc2Dm9E6.js).
    REQUIRE(bank.play(mixer, Cue::enemy, "phantom", {}, 1, source, mix));
    CHECK(bank.last_clip().path == "media/phantom.DuBbxa-f.ogg");
    REQUIRE(bank.play(mixer, Cue::enemy, "sheriff", {}, 1, source, mix));
    CHECK(bank.last_clip().path == "media/sheriff.d3cDEaxR.ogg");
    // The local stock Vandal keeps the base clip.
    REQUIRE(bank.play(mixer, Cue::fire, "vandal", "default"));
    CHECK(bank.last_clip().path == "media/vandal.rgT5EY0P.ogg");
}

TEST_CASE("Remote voices keep the far ear audible and enemy fire retains direction")
{
    const auto path = test::root / "build/validation/enemy-pan.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    const auto render = [](Mixer& mixer) {
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) channels[i % 2] += std::abs(samples[i]);
        return channels;
    };
    const auto energy = [&](glm::vec3 position,
                            av::audio::VoiceGroup group = av::audio::VoiceGroup::general) {
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        REQUIRE(mixer.play(path, 1, 1, position, group));
        return render(mixer);
    };
    // A source at 90 degrees plays at full level in the near ear and at the HRTF far-ear
    // level in the other. Ambience shares the same HRTF panner.
    const auto side = energy({6, 0, 0});
    CHECK(side[0] / side[1] == doctest::Approx(.6).epsilon(.02));
    const auto ambient = energy({6, 0, 0}, av::audio::VoiceGroup::ambience);
    CHECK(ambient[0] / ambient[1] == doctest::Approx(.6).epsilon(.02));
    const auto front = energy({0, 0, -6});
    const auto behind = energy({0, 0, 6});
    CHECK(front[0] == doctest::Approx(front[1]).epsilon(.02));
    CHECK(behind[0] == doctest::Approx(front[0]).epsilon(.02));
    CHECK(behind[1] == doctest::Approx(front[1]).epsilon(.02));
    fs::remove(path);

    if (!have_upstream()) return;
    av::audio::Bank bank(test::root);
    Mixer mixer;
    mixer.listener({}, {0, 0, -1});
    REQUIRE(bank.play(mixer, av::audio::Cue::enemy, "vandal", {}, 1, glm::vec3(6, 0, 0)));
    CHECK(bank.last_clip().spatial);
    const auto shot = render(mixer);
    REQUIRE(shot[1] > 0);
    CHECK(shot[1] > shot[0]);
}

TEST_CASE("Naru Kami melee audio selects melee-naru-kami pack and kunai variants by event form")
{
    using av::audio::Bank;
    using av::melee::NaruForm;

    for (const char* skin : {"naru-kami", "naru-kami-purple", "naru-kami-white", "naru-kami-black"}) {
        CHECK(Bank::melee_pack(skin) == "melee-naru-kami");
    }
    CHECK(Bank::melee_pack("default") == "melee-tactical");
    CHECK(Bank::melee_pack("kuronami") == "melee-kuronami");
    CHECK(Bank::melee_pack("vct-2026-sigil-green") == "melee-vct-2026");

    // Katana form vs Kunai form vs Transform picks per app/fan-audio.js:56-60.
    CHECK(Bank::melee_action_name("melee-naru-kami", false, true, false, 0, NaruForm::katana, 4) ==
          "inspect");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, true, false, 0, NaruForm::kunai, 4) ==
          "kunaiInspect");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, true, 0, NaruForm::katana, 4) ==
          "heavy");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, true, 0, NaruForm::kunai, 4) ==
          "kunaiHeavy");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 3, NaruForm::katana, 4) ==
          "attack4");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 0, NaruForm::kunai, 4) ==
          "kunaiAttack1");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 2, NaruForm::kunai, 4) ==
          "kunaiAttack3");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 3, NaruForm::kunai, 4) ==
          "kunaiAttack1");
    CHECK(Bank::melee_action_name("melee-naru-kami", true, true, false, 0, NaruForm::kunai, 4) ==
          "toKunai");
    CHECK(Bank::melee_action_name("melee-naru-kami", true, true, false, 0, NaruForm::katana, 4) ==
          "toKatana");

    const Bank bank(test::root);
    const auto have_naru_audio = bank.resolve("media/melee-naru-kami/equip.wav").has_value();

    aimval::DrillAudio audio(test::root, false);
    audio.preload("melee", "naru-kami-white");
    audio.mixer.volume(1);

    WeaponDefinition melee_def;
    melee_def.id = "melee";
    melee_def.canFire = false;
    melee_def.runSpeed = 6.75;
    PlayerState player;
    player.grounded = true;
    MovementPose pose;
    pose.eye = {0, 1.6, 0};
    WeaponState state;

    // Equip plays media/melee-naru-kami/equip.wav.
    state.tick = 1;
    audio.step(player, pose, melee_def, state, 0, false, 1);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    if (have_naru_audio) {
        CHECK(audio.played[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    }

    auto step_melee = [&](std::int64_t tick, bool transform, bool inspect, bool heavy,
                          unsigned combo, NaruForm form, NaruForm from = NaruForm::katana) {
        state.tick = tick;
        state.melee.tick = tick;
        state.melee.transform = transform;
        state.melee.inspect = inspect;
        state.melee.heavy = heavy;
        state.melee.combo = combo;
        state.melee.form = form;
        state.melee.from = from;
        audio.step(player, pose, melee_def, state, 0, false, 1);
        // Stepping the same tick again must not retrigger.
        audio.step(player, pose, melee_def, state, 0, false, 1);
    };

    step_melee(10, false, true, false, 0, NaruForm::katana);
    step_melee(20, false, false, false, 0, NaruForm::katana);
    step_melee(30, false, false, false, 3, NaruForm::katana);
    step_melee(40, false, false, true, 0, NaruForm::katana);
    step_melee(50, true, true, false, 0, NaruForm::kunai, NaruForm::katana);
    step_melee(60, false, true, false, 0, NaruForm::kunai);
    step_melee(70, false, false, false, 0, NaruForm::kunai);
    step_melee(80, false, false, false, 2, NaruForm::kunai);
    step_melee(90, false, false, true, 0, NaruForm::kunai);
    step_melee(100, true, true, false, 0, NaruForm::katana, NaruForm::kunai);

    // Stale event (>= 0.15 s old) is suppressed.
    state.tick = 200;
    state.melee.tick = 170;
    state.melee.transform = false;
    state.melee.inspect = true;
    state.melee.form = NaruForm::kunai;
    audio.step(player, pose, melee_def, state, 0, false, 1);

    const std::array expected_clips{
        "media/melee-naru-kami/inspect.wav",
        "media/melee-naru-kami/attack1.wav",
        "media/melee-naru-kami/attack4.wav",
        "media/melee-naru-kami/heavy.wav",
        "media/melee-naru-kami/toKunai.wav",
        "media/melee-naru-kami/kunaiInspect.wav",
        "media/melee-naru-kami/kunaiAttack1.wav",
        "media/melee-naru-kami/kunaiAttack3.wav",
        "media/melee-naru-kami/kunaiHeavy.wav",
        "media/melee-naru-kami/toKatana.wav",
    };
    for (const char* clip : expected_clips) {
        CAPTURE(clip);
        CHECK(audio.melee_requested[clip] == 1);
    }
    CHECK(audio.melee_requested.size() == expected_clips.size());

    if (have_naru_audio) {
        CHECK(audio.melee_played == audio.melee_requested);
        for (const char* clip : expected_clips) {
            const auto path = bank.resolve(clip);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
        std::vector<float> samples(av::audio::Mixer::sample_rate * av::audio::Mixer::channels / 2);
        REQUIRE(audio.mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .005f; }));
    }
}

TEST_CASE("Remaining melee sound sets resolve every action and wrap the attack combo")
{
    using av::audio::Bank;
    using av::melee::NaruForm;

    struct Set {
        const char* pack;
        const char* skin;
        unsigned attacks;
        bool inspect;
    };
    const Set sets[]{
        {"melee-tactical", "default", 4, false},
        {"melee-prime-axe", "prime-axe", 4, false},
        {"melee-soulstrife", "soulstrife", 4, true},
        {"melee-kuronami", "kuronami", 4, true},
        {"melee-prime-kunai", "prime-kunai-v1", 4, true},
        {"melee-xenohunter", "xenohunter-knife", 4, true},
        {"melee-champions-2024", "champions-2024-blade", 4, true},
        {"melee-champions-2024", "champions-2024-jade-sword", 4, true},
        {"melee-champions-2021", "champions-2021-karambit-mvp", 4, true},
        {"melee-vct-2025", "vct-2025-karambit-blue", 4, true},
        {"melee-vct-2026", "vct-2026-sigil-green", 5, true},
        {"melee-ruined-king-blade", "ruined-king-blade-purple", 3, true},
        {"melee-onimaru-kunitsuna", "onimaru-kunitsuna-standard", 11, true},
    };

    const Bank bank(test::root);

    for (const auto& set : sets) {
        CAPTURE(set.pack);

        // Pure mapping and combo wrapping never touch the disk.
        CHECK(Bank::melee_pack(set.skin) == set.pack);
        for (unsigned combo = 0; combo <= set.attacks + 1; ++combo) {
            CAPTURE(combo);
            const auto expected = "attack" + std::to_string(combo % set.attacks + 1);
            CHECK(Bank::melee_action_name(set.pack, false, false, false, combo,
                                          NaruForm::katana, set.attacks) == expected);
        }

        // File-backed checks need the melee media layer (.upstream or the imported content).
        if (!bank.resolve("media/" + std::string(set.pack) + "/equip.wav")) {
            continue;
        }

        // Attack count follows the actions.json file, not a hard-coded list.
        CHECK(bank.melee_attack_count(set.pack) == set.attacks);

        const auto clips = bank.melee_clip_names(set.pack);
        REQUIRE_FALSE(clips.empty());
        CHECK(std::ranges::find(clips, std::string("equip")) != clips.end());
        CHECK(std::ranges::find(clips, std::string("heavy")) != clips.end());
        if (set.inspect) {
            CHECK(std::ranges::find(clips, std::string("inspect")) != clips.end());
        }
        for (unsigned i = 1; i <= set.attacks; ++i) {
            CAPTURE(i);
            CHECK(std::ranges::find(clips, "attack" + std::to_string(i)) != clips.end());
        }
        for (const auto& name : clips) {
            CAPTURE(name);
            const auto path = bank.resolve("media/" + std::string(set.pack) + "/" + name + ".wav");
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }
}

// Drives DrillAudio through equip, two light swings, heavy and inspect for one melee skin.
static void check_melee_playback(const char* skin, const char* pack)
{
    using av::audio::Bank;
    CAPTURE(skin);
    CHECK(Bank::melee_pack(skin) == pack);
    const std::string media = std::string("media/") + pack + "/";

    const Bank bank(test::root);
    const bool have_audio = bank.resolve(media + "equip.wav").has_value();

    aimval::DrillAudio audio(test::root, false);
    audio.preload("melee", skin);
    audio.mixer.volume(1);

    WeaponDefinition melee_def;
    melee_def.id = "melee";
    melee_def.canFire = false;
    melee_def.runSpeed = 6.75;
    PlayerState player;
    player.grounded = true;
    MovementPose pose;
    pose.eye = {0, 1.6, 0};
    WeaponState state;

    state.tick = 1;
    audio.step(player, pose, melee_def, state, 0, false, 1);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    if (have_audio) {
        CHECK(audio.played[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    }

    auto step_melee = [&](std::int64_t tick, bool inspect, bool heavy, unsigned combo) {
        state.tick = tick;
        state.melee.tick = tick;
        state.melee.transform = false;
        state.melee.inspect = inspect;
        state.melee.heavy = heavy;
        state.melee.combo = combo;
        audio.step(player, pose, melee_def, state, 0, false, 1);
        audio.step(player, pose, melee_def, state, 0, false, 1);
    };

    step_melee(10, false, false, 0);
    step_melee(20, false, false, 1);
    step_melee(30, false, true, 0);
    step_melee(40, true, false, 0);

    const std::array expected_clips{media + "attack1.wav", media + "attack2.wav", media + "heavy.wav",
                                    media + "inspect.wav"};
    for (const auto& clip : expected_clips) {
        CAPTURE(clip);
        CHECK(audio.melee_requested[clip] == 1);
    }
    CHECK(audio.melee_requested.size() == expected_clips.size());

    if (have_audio) {
        CHECK(audio.melee_played == audio.melee_requested);
        for (const auto& clip : expected_clips) {
            const auto path = bank.resolve(clip);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
        std::vector<float> samples(av::audio::Mixer::sample_rate * av::audio::Mixer::channels / 2);
        REQUIRE(audio.mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .005f; }));
    }
}

TEST_CASE("Champions 2024 Jade Sword melee audio plays equip, light swings, heavy and inspect")
{
    check_melee_playback("champions-2024-jade-sword", "melee-champions-2024");
}

TEST_CASE("Ruined King melee audio plays equip, light swings, heavy and inspect")
{
    check_melee_playback("ruined-king-blade-standard", "melee-ruined-king-blade");
}

TEST_CASE("Onimaru Kunitsuna melee audio plays equip, light swings, heavy and inspect")
{
    check_melee_playback("onimaru-kunitsuna-standard", "melee-onimaru-kunitsuna");
}

TEST_CASE("Lobby sounds map join, leave, chat and match found and play on the effects channel")
{
    namespace fs = std::filesystem;
    auto manifest = av::read_json(test::root / "data/audio/lobby-sfx.json");
    for (const auto* name : {"join", "leave", "chat", "match_found"}) {
        CAPTURE(name);
        REQUIRE(manifest.at("events").contains(name));
        CHECK_FALSE(manifest.at("events").at(name).at("event").get<std::string>().empty());
    }

    const auto root = fs::temp_directory_path() / ("aimval-lobby-sfx-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    fs::create_directories(root / "assets-local/media/lobby");
    // The bank also searches parent packs, where the real chat clip may be installed.
    manifest["events"]["fixture_missing"] = manifest.at("events").at("chat");
    std::ofstream(root / "data/audio/lobby-sfx.json") << manifest.dump(2) << '\n';
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 4, .25f);
    REQUIRE(av::audio::write_wave(root / "assets-local/media/lobby/join.wav", tone));
    REQUIRE(av::audio::write_wave(root / "assets-local/media/lobby/match_found.wav", tone));

    AssetsOverride override_assets(root / "assets-local");
    aimval::DrillAudio audio(root, false);
    CHECK(audio.bank().ui_line("chat"));
    CHECK_FALSE(audio.bank().ui_line("nope"));
    REQUIRE(audio.bank().ui_line("fixture_missing"));
    CHECK_FALSE(audio.ui_sound("fixture_missing"));
    CHECK_FALSE(audio.ui_sound("nope"));
    audio.set_announcer_volume(0);
    audio.set_volume(1, 1);
    REQUIRE(audio.ui_sound("join"));
    std::array<float, 4096> samples{};
    REQUIRE(audio.mixer.render(samples));
    const float join_peak = *std::ranges::max_element(samples);
    REQUIRE(join_peak > .1f);
    audio.mixer.stop();
    REQUIRE(audio.ui_sound("match_found"));
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) == doctest::Approx(join_peak * .5f).epsilon(.001));
    audio.mixer.stop();
    audio.set_volume(1, 0);
    REQUIRE(audio.ui_sound("join"));
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) == doctest::Approx(0).epsilon(.001));
    fs::remove_all(root);
}

TEST_CASE("Footsteps and landings choose the clip set of the surface under the pawn")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-step-surfaces-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .2f);
    // Concrete and Water have both sets, Grass only a run set, Mud lists a clip that is missing.
    const std::vector<std::pair<std::string, std::string>> staged{
        {"concrete", "run_1"}, {"concrete", "run_2"}, {"concrete", "land_1"},
        {"water", "run_1"}, {"water", "run_2"}, {"water", "run_3"}, {"water", "land_1"},
        {"grass", "run_1"}};
    nlohmann::json surfaces = nlohmann::json::object();
    for (const auto& [surface, clip] : staged) {
        const auto relative = "media/footsteps/" + surface + "/" + clip + ".wav";
        fs::create_directories((root / "assets-local" / relative).parent_path());
        REQUIRE(av::audio::write_wave(root / "assets-local" / relative, tone));
        auto name = surface;
        name[0] = static_cast<char>(std::toupper(name[0]));
        auto& entry = surfaces[name];
        if (entry.is_null()) entry = {{"run", nlohmann::json::array()}, {"land", nlohmann::json::array()}};
        entry[clip.starts_with("run") ? "run" : "land"].push_back({{"path", relative}});
    }
    surfaces["Mud"] = {{"run", {{{"path", "media/footsteps/mud/run_1.wav"}}}},
                       {"land", nlohmann::json::array()}};
    surfaces["NotASurface"] = {{"run", {{{"path", "media/footsteps/concrete/run_1.wav"}}}},
                               {"land", nlohmann::json::array()}};
    std::ofstream(root / "data/audio/footstep-surfaces.json")
        << nlohmann::json{{"version", 1}, {"surfaces", surfaces}}.dump() << '\n';

    {
        AssetsOverride override_assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        const auto water = av::step_surface_from_name("Water");
        const auto grass = av::step_surface_from_name("Grass");
        const auto mud = av::step_surface_from_name("Mud");
        const auto concrete = av::step_surface_from_name("Concrete");

        CHECK(bank.step_clips(Cue::step, water).size() == 3);
        CHECK(bank.step_clips(Cue::land, water).size() == 1);
        // Unknown surface, a surface with no land clips and one whose clips are missing all fall
        // back to the default surface, so a step never selects nothing.
        CHECK(bank.step_clips(Cue::step, av::unknown_step_surface).size() == 2);
        CHECK(bank.step_clips(Cue::land, grass).size() == 1);
        CHECK(bank.step_clips(Cue::land, grass)[0] == "media/footsteps/concrete/land_1.wav");
        CHECK(bank.step_clips(Cue::step, mud).size() == 2);
        CHECK(bank.step_clips(Cue::step, 250).size() == 2);
        CHECK(bank.step_clips(Cue::step, concrete)[0] == "media/footsteps/concrete/run_1.wav");

        const auto played_from = [&](Cue cue, av::StepSurface surface, std::string_view folder) {
            for (int i = 0; i < 40; ++i) {
                if (!bank.play(mixer, cue, "vandal", {}, 1, {}, {}, false, false, surface)) return false;
                if (bank.last_clip().path.find(folder) == std::string::npos) return false;
            }
            return true;
        };
        CHECK(played_from(Cue::step, water, "/water/run_"));
        CHECK(played_from(Cue::land, water, "/water/land_"));
        CHECK(played_from(Cue::step, av::unknown_step_surface, "/concrete/run_"));
        CHECK(played_from(Cue::land, mud, "/concrete/land_"));
        // Remote footsteps use the same selection.
        CHECK(bank.play(mixer, Cue::step, "vandal", {}, 1, glm::vec3{1, 0, 2}, {}, false, false, water));
        CHECK(bank.last_clip().path.find("/water/run_") != std::string::npos);
    }
    fs::remove_all(root);
}

TEST_CASE("Footsteps keep the generic upstream set without a surface manifest")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-step-generic-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data");
    {
        av::audio::Bank bank(root);
        CHECK(bank.step_clips(Cue::step, av::step_surface_from_name("Water")).empty());
        CHECK(bank.step_clips(Cue::land, av::unknown_step_surface).empty());
    }
    fs::remove_all(root);
}

TEST_CASE("The shipped footstep surface manifest names only known surfaces and the default has clips")
{
    const auto manifest_path = test::root / "data/audio/footstep-surfaces.json";
    REQUIRE(fs::is_regular_file(manifest_path));
    const auto manifest = av::read_json(manifest_path);
    CHECK(manifest.at("defaultSurface") == std::string(av::default_step_surface_name));
    for (const auto& [name, entry] : manifest.at("surfaces").items()) {
        CHECK_MESSAGE(av::step_surface_from_name(name) != av::unknown_step_surface, name);
        CHECK_FALSE(entry.at("run").empty());
        CHECK_FALSE(entry.at("land").empty());
    }
    CHECK(manifest.at("surfaces").contains(std::string(av::default_step_surface_name)));
    for (const auto id : {"Water", "Grass", "Metal", "Wood", "Gravel", "Dirt"}) {
        CHECK(manifest.at("surfaces").contains(id));
    }
}

TEST_CASE("Bullet impacts play one clip of every layer of the surface and fall back to the default")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-impact-surfaces-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .2f);
    // Concrete has two layers, Water one, Glass lists clips that are not staged.
    const std::map<std::string, std::vector<std::vector<std::string>>> layout{
        {"Concrete", {{"c1", "c2"}, {"c3"}}}, {"Water", {{"w1", "w2", "w3"}}}};
    nlohmann::json surfaces = nlohmann::json::object();
    for (const auto& [name, layers] : layout) {
        auto folder = name;
        std::ranges::transform(folder, folder.begin(), [](unsigned char c) { return std::tolower(c); });
        nlohmann::json out = nlohmann::json::array();
        for (const auto& layer : layers) {
            nlohmann::json clips = nlohmann::json::array();
            for (const auto& clip : layer) {
                const auto relative = "media/impacts/" + folder + "/" + clip + ".wav";
                fs::create_directories((root / "assets-local" / relative).parent_path());
                REQUIRE(av::audio::write_wave(root / "assets-local" / relative, tone));
                clips.push_back({{"path", relative}});
            }
            out.push_back(std::move(clips));
        }
        surfaces[name] = {{"layers", std::move(out)}};
    }
    surfaces["Glass"] = {{"layers", {{{{"path", "media/impacts/glass/missing.wav"}}}}}};
    surfaces["NotASurface"] = {{"layers", {{{{"path", "media/impacts/concrete/c1.wav"}}}}}};
    const auto impactGain = av::read_json(test::root / "data/audio/impact-surfaces.json").at("gain").get<float>();
    std::ofstream(root / "data/audio/impact-surfaces.json")
        << nlohmann::json{{"version", 1}, {"gain", impactGain}, {"surfaces", surfaces}}.dump() << '\n';

    {
        AssetsOverride override_assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        const auto water = av::step_surface_from_name("Water");
        const auto glass = av::step_surface_from_name("Glass");

        REQUIRE(bank.impact_layers(water).size() == 1);
        CHECK(bank.impact_layers(water)[0].size() == 3);
        // Unknown, out of range and unstaged surfaces all play the default surface.
        CHECK(bank.impact_layers(av::unknown_step_surface).size() == 2);
        CHECK(bank.impact_layers(250).size() == 2);
        CHECK(bank.impact_layers(glass).size() == 2);
        CHECK(bank.impact_layers(glass)[0][0] == "media/impacts/concrete/c1.wav");

        for (int i = 0; i < 40; ++i) {
            REQUIRE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {1, 1}, false, false, water));
            REQUIRE(bank.last_impact_clips().size() == 1);
            CHECK(bank.last_impact_clips()[0].find("/water/w") != std::string::npos);
        }
        for (int i = 0; i < 40; ++i) {
            REQUIRE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {1, 1}, false, false,
                              av::unknown_step_surface));
            const auto& clips = bank.last_impact_clips();
            REQUIRE(clips.size() == 2);
            CHECK((clips[0].ends_with("c1.wav") || clips[0].ends_with("c2.wav")));
            CHECK(clips[1].ends_with("c3.wav"));
        }
        // The manifest gain scales every layer, and a muted mix plays nothing.
        CHECK(bank.last_clip().gain == doctest::Approx(impactGain));
        REQUIRE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {.5f, 1}, false, false, water));
        CHECK(bank.last_clip().gain == doctest::Approx(.5f * impactGain));
        CHECK_FALSE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {0, 1}, false, false, water));
    }
    fs::remove_all(root);
}

TEST_CASE("The shipped impact manifest names known surfaces, layers every clip path and reaches the bank")
{
    const auto manifest_path = test::root / "data/audio/impact-surfaces.json";
    REQUIRE(fs::is_regular_file(manifest_path));
    const auto manifest = av::read_json(manifest_path);
    CHECK(manifest.at("defaultSurface") == std::string(av::default_step_surface_name));
    CHECK(manifest.at("gain").get<float>() == doctest::Approx(std::pow(10.f, -6.f / 20.f)));
    for (const auto& [name, entry] : manifest.at("surfaces").items()) {
        CHECK_MESSAGE(av::step_surface_from_name(name) != av::unknown_step_surface, name);
        CHECK_FALSE(entry.at("layers").empty());
        for (const auto& layer : entry.at("layers")) {
            CHECK_FALSE(layer.empty());
            for (const auto& clip : layer) {
                const auto path = clip.at("path").get<std::string>();
                CHECK_MESSAGE(path.starts_with("media/impacts/"), path);
            }
        }
    }
    CHECK(manifest.at("surfaces").at(std::string(av::default_step_surface_name)).at("layers").size() == 2);
    for (const auto id : {"Water", "Glass", "Metal", "Wood", "Gravel", "Dirt", "Tree", "Impenetrable"}) {
        CHECK_MESSAGE(manifest.at("surfaces").contains(id), id);
    }

    // The cue exists and carries a range, so an impact beside the listener is heard and a far one is not.
    CHECK(av::audio::cue_names.back() == "impact");
    av::audio::Bank bank(test::root);
    const auto near_mix = bank.spatial_mix(av::audio::Cue::impact, {0, 0, 0}, {5, 0, 0}, false);
    const auto edge_mix = bank.spatial_mix(av::audio::Cue::impact, {0, 0, 0}, {49, 0, 0}, false);
    const auto far_mix = bank.spatial_mix(av::audio::Cue::impact, {0, 0, 0}, {50, 0, 0}, false);
    CHECK(near_mix.gain > 0.5f);
    CHECK(edge_mix.gain > 0);
    CHECK(edge_mix.gain < near_mix.gain);
    CHECK(far_mix.gain == 0);
}

TEST_CASE("Primordium Vandal first person fire and inspect play across variants")
{
    using av::audio::Bank;
    using av::audio::Cue;

    const Bank probe(test::root);
    const auto fire_path = probe.resolve("media/primordium-vandal/fire.wav");
    const auto timelines_path = probe.resolve("aim-audio/primordium-vandal/timelines.json");
    if (!fire_path || !timelines_path) {
        MESSAGE("Primordium local audio check requires content/audio or upstream media");
        return;
    }

    const auto references = probe.references();
    CHECK(std::ranges::find(references, "media/primordium-vandal/fire.wav") != references.end());
    REQUIRE(av::audio::decodes(*fire_path));
    const auto timelines = av::read_json(*timelines_path);
    REQUIRE(timelines.contains("inspect"));
    REQUIRE(timelines.at("inspect").is_array());
    REQUIRE_FALSE(timelines.at("inspect").empty());
    for (const auto& row : timelines.at("inspect")) {
        for (const auto& file : row.at("files")) {
            const auto path = "aim-audio/primordium-vandal/" + file.get<std::string>();
            CHECK(std::ranges::find(references, path) != references.end());
            const auto clip = probe.resolve(path);
            REQUIRE(clip);
            CHECK(av::audio::decodes(*clip));
        }
    }

    const auto render_peak = [](Mixer& mixer, std::size_t ms) {
        float result = 0;
        std::vector<float> chunk(Mixer::sample_rate * Mixer::channels / 100);
        for (std::size_t t = 0; t < ms; t += 10) {
            REQUIRE(mixer.render(chunk));
            for (const float sample : chunk) result = (std::max)(result, std::abs(sample));
        }
        return result;
    };

    WeaponDefinition vandal_def;
    vandal_def.id = "vandal";
    for (const auto* variant : {"primordium-vandal", "primordium-vandal-cobalt"}) {
        CAPTURE(variant);
        Bank bank(test::root);
        Mixer mixer(false);
        REQUIRE(bank.play(mixer, Cue::fire, "vandal", variant));
        CHECK(bank.last_clip().path == "media/primordium-vandal/fire.wav");
        CHECK(render_peak(mixer, 100) > 0.f);
        mixer.stop();

        REQUIRE(bank.play(mixer, Cue::inspect, "vandal", variant));
        CHECK(bank.last_clip().path.starts_with("aim-audio/primordium-vandal/"));
        CHECK(render_peak(mixer, 2000) > 0.f);

        aimval::DrillAudio drill_audio(test::root, false);
        drill_audio.preload("vandal", variant);
        drill_audio.gun_inspect("vandal");
        CHECK(drill_audio.played[static_cast<unsigned>(Cue::inspect)] == 1);
        CHECK(render_peak(drill_audio.mixer, 2000) > 0.f);

        av::sim::PlayerState player{};
        player.grounded = true;
        av::sim::MovementPose pose{};
        av::sim::WeaponState gun{};
        drill_audio.step(player, pose, vandal_def, gun, 1, false, 0, false, false, true);
        CHECK(drill_audio.played[static_cast<unsigned>(Cue::fire)] == 1);
        CHECK(drill_audio.bank().last_clip().path == "media/primordium-vandal/fire.wav");
        CHECK(render_peak(drill_audio.mixer, 100) > 0.f);
    }
}

TEST_CASE("Audio bus limiter passes quiet mixes and keeps loud mixes under full scale")
{
    const auto path = test::root / "build/validation/limiter-tone.wav";
    fs::create_directories(path.parent_path());
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2);
    for (std::size_t frame = 0; frame < tone.size() / Mixer::channels; ++frame) {
        const float value = .6f * std::sin(6.2831853f * 440.f * float(frame) / Mixer::sample_rate);
        tone[frame * 2] = tone[frame * 2 + 1] = value;
    }
    REQUIRE(av::audio::write_wave(path, tone));
    const auto peak = [&](int voices, float gain) {
        Mixer mixer;
        for (int i = 0; i < voices; ++i) REQUIRE(mixer.play(path, gain));
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(mixer.render(samples));
        float result = 0;
        for (const float sample : samples) result = (std::max)(result, std::abs(sample));
        return result;
    };
    // One voice at .6 sits under the knee and passes unchanged.
    CHECK(peak(1, 1.f) == doctest::Approx(.6f).epsilon(.001));
    // Four voices sum to 2.4. The bus bends toward full scale and never reaches it.
    const float loud = peak(4, 1.f);
    CHECK(loud > .9f);
    CHECK(loud < 1.f);
    fs::remove(path);
}

TEST_CASE("Always-on HRTF spatializes world sounds with ITD, ILD, front/back and elevation while preserving 1P and UI")
{
    const auto path = test::root / "build/validation/hrtf-test.wav";
    fs::create_directories(path.parent_path());
    // Broadband impulse + 6 kHz tone so both ITD and high-frequency pinna cues are measurable.
    std::vector<float> signal(Mixer::sample_rate * Mixer::channels / 2, 0.f);
    for (std::size_t frame = 0; frame < signal.size() / Mixer::channels; ++frame) {
        const float env = frame == 128 ? 0.5f : 0.f;
        const float hf = 0.2f * std::sin(6.2831853f * 6000.f * float(frame) / Mixer::sample_rate);
        const float lf = 0.2f * std::sin(6.2831853f * 400.f * float(frame) / Mixer::sample_rate);
        signal[frame * 2] = signal[frame * 2 + 1] = env + hf + lf;
    }
    REQUIRE(av::audio::write_wave(path, signal));

    const auto render_pos = [&](glm::vec3 pos,
                                std::optional<av::audio::VoiceGroup> group = {}) {
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        if (group) {
            REQUIRE(mixer.play(path, 1, 1, std::nullopt, *group));
        } else {
            REQUIRE(mixer.play(path, 1, 1, pos, av::audio::VoiceGroup::general));
        }
        std::vector<float> out(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(mixer.render(out));
        return out;
    };
    const auto stats = [](const std::vector<float>& out) {
        double e_l = 0, e_r = 0, hf = 0;
        std::size_t peak_l = 0, peak_r = 0;
        float max_l = 0, max_r = 0;
        for (std::size_t i = 0; i < out.size() / 2; ++i) {
            const float l = out[i * 2];
            const float r = out[i * 2 + 1];
            e_l += std::abs(l);
            e_r += std::abs(r);
            if (std::abs(l) > max_l) { max_l = std::abs(l); peak_l = i; }
            if (std::abs(r) > max_r) { max_r = std::abs(r); peak_r = i; }
            if (i > 0) {
                hf += std::abs(l - out[(i - 1) * 2]) + std::abs(r - out[(i - 1) * 2 + 1]);
            }
        }
        struct S { double e_l, e_r, hf; std::size_t peak_l, peak_r; };
        return S{e_l, e_r, hf, peak_l, peak_r};
    };

    const auto unpositioned = stats(render_pos({}, av::audio::VoiceGroup::general));

    // Right source has right ear louder and arriving earlier (ITD + ILD).
    const auto right = stats(render_pos({6, 0, 0}));
    CHECK(right.e_r > right.e_l);
    CHECK(right.peak_r < right.peak_l);
    const auto attack = render_pos({6, 0, 0});
    const auto onset = [&](std::size_t ear) {
        while (ear < attack.size() && std::abs(attack[ear]) < .001f) ear += 2;
        return ear / 2;
    };
    REQUIRE(onset(0) < attack.size() / 2);
    CHECK(onset(0) >= onset(1) + 30);

    // Left source has left ear louder and arriving earlier.
    const auto left = stats(render_pos({-6, 0, 0}));
    CHECK(left.e_l > left.e_r);
    CHECK(left.peak_l < left.peak_r);

    // Front is brighter (more HF) than behind; above is brighter than below.
    const auto front = stats(render_pos({0, 0, -6}));
    const auto back = stats(render_pos({0, 0, 6}));
    CHECK(front.hf > back.hf);
    const auto above = stats(render_pos({0, 6, -1}));
    const auto below = stats(render_pos({0, -6, -1}));
    CHECK(above.hf > below.hf);

    // Always-on HRTF keeps front sources at full level and rear sources open (not muffled).
    CHECK(front.e_l + front.e_r >= (unpositioned.e_l + unpositioned.e_r) * .95);
    CHECK(front.hf >= unpositioned.hf * .95);
    CHECK(back.hf > unpositioned.hf * .72);

    // 1P and UI voices bypass the HRTF and stay centered in both ears.
    const auto local = stats(render_pos({}, av::audio::VoiceGroup::local_player));
    CHECK(local.e_l == doctest::Approx(local.e_r));
    const auto ui = stats(render_pos({}, av::audio::VoiceGroup::feedback));
    CHECK(ui.e_l == doctest::Approx(ui.e_r));
    CHECK(local.hf / local.e_l == doctest::Approx(ui.hf / ui.e_l).epsilon(.001));
    fs::remove(path);
}

TEST_CASE("Enemy gunfire at ten meters matches local fire power and keeps its highs")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    const auto render = [&](bool enemy, std::vector<float>& out) {
        out.assign(Mixer::sample_rate * Mixer::channels / 2, 0.f);
        av::audio::Bank bank(test::root);
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        if (enemy) {
            const glm::vec3 source{10, 0, 0};
            const auto mix = bank.spatial_mix(Cue::enemy, {}, source, false, "vandal");
            REQUIRE(bank.play(mixer, Cue::enemy, "vandal", {}, 1, source, mix));
        } else {
            REQUIRE(bank.play(mixer, Cue::fire, "vandal", "default"));
        }
        REQUIRE(mixer.render(out));
    };
    const auto energy = [](const std::vector<float>& out, bool high) {
        double sum = 0;
        float previous = 0;
        for (float sample : out) {
            const float value = high ? sample - previous : sample;
            previous = sample;
            sum += double(value) * double(value);
        }
        return sum;
    };
    std::vector<float> local;
    std::vector<float> enemy;
    render(false, local);
    render(true, enemy);
    const auto local_energy = energy(local, false);
    const auto enemy_energy = energy(enemy, false);
    const auto local_high = energy(local, true);
    const auto enemy_high = energy(enemy, true);
    REQUIRE(local_energy > 0);
    REQUIRE(local_high > 0);
    // At 10 m enemy fire carries about the same total power as 1P fire and most of its highs.
    CHECK(enemy_energy > local_energy * .8);
    CHECK(enemy_energy < local_energy * 1.3);
    CHECK(enemy_high > local_high * .65);
}

TEST_CASE("Reload debounces reconciliation jitter")
{
    aimval::DrillAudio audio(test::root, false);
    av::sim::PlayerState player{};
    player.grounded = true;
    av::sim::MovementPose pose{};
    av::sim::WeaponDefinition def{};
    def.id = "vandal";
    def.runSpeed = 5.4;
    def.reloadSeconds = 2.5;
    av::sim::WeaponState gun{};
    gun.tick = 100;
    gun.reloadEndTick = 419;
    audio.step(player, pose, def, gun, 0);
    const auto initial = audio.requested[static_cast<unsigned>(av::audio::Cue::reload)];
    CHECK(initial == 1);
    // Reconciliation shifts reloadEndTick by 1 tick: must not re-trigger reload.
    gun.tick = 101;
    gun.reloadEndTick = 420;
    audio.step(player, pose, def, gun, 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::reload)] == 1);
    // An action voice must survive a single missed tick, then stop on a real cancel.
    const auto path = test::root / "build/validation/reload-probe.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(8192, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    audio.mixer.stop();
    // Keep the offline graph rendering silence after the action voice stops.
    REQUIRE(audio.mixer.play(path, 0, 1, {}, av::audio::VoiceGroup::ambience, 0, true));
    REQUIRE(audio.mixer.play(path, 1, 1, {}, av::audio::VoiceGroup::action));
    gun.tick = 102;
    gun.reloadEndTick = 0;
    audio.step(player, pose, def, gun, 0);
    gun.tick = 103;
    gun.reloadEndTick = 420;
    audio.step(player, pose, def, gun, 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::reload)] == 1);
    std::array<float, 1024> samples{};
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) > .1f);
    gun.reloadEndTick = 0;
    for (gun.tick = 104; gun.tick <= 105; ++gun.tick) audio.step(player, pose, def, gun, 0);
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) == 0.f);
    gun.reloadEndTick = 425;
    audio.step(player, pose, def, gun, 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::reload)] == 2);
}
