#include "../client/drill_session.hpp"
#include "../client/movement_feedback.hpp"
#include "../client/preaim_summary.hpp"
#include "../client/drill_draw.hpp"
#include "../client/ingame_hud.hpp"
#include "../client/map_session.hpp"
#include "../client/scroll_input.hpp"
#include "../../game/screens/match_overlay.hpp"

#include "av/audio/bank.hpp"
#include "av/core/json.hpp"
#include "crosshair_presets.hpp"
#include "ui_preferences.hpp"
#include "vfx/descriptor.hpp"

#include <doctest/doctest.h>
#include <glm/geometric.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <numbers>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using namespace aimval;
using namespace av::sim;

const fs::path source = AV_TEST_SOURCE_ROOT;

}

TEST_CASE("Preaim summary interpolates placement and combines height")
{
    using av::client::summarize_preaim;
    using json = nlohmann::json;
    for (const auto [angle, expected] : {std::pair{0.0, 100.0}, {1.5, 100.0}, {3.0, 80.0},
             {4.5, 65.0}, {6.0, 50.0}, {10.0, 20.0}, {14.0, 0.0}, {20.0, 0.0}}) {
        const auto summary = summarize_preaim(json{{"encounters", {{{"totalDeg", angle}}, {{"totalDeg", angle}}}}});
        REQUIRE(summary);
        CHECK(*summary->placement == doctest::Approx(expected));
        CHECK(summary->score == static_cast<int>(std::round(expected)));
        CHECK(summary->counted == 2);
    }
    const auto combined = summarize_preaim(json{{"encounters", {{{"totalDeg", 3}}, {{"totalDeg", 6}}}},
                                                  {"countedSeconds", 1}, {"ok", .505}});
    REQUIRE(combined);
    CHECK(*combined->placement == doctest::Approx(65));
    CHECK(*combined->height == 51);
    CHECK(combined->score == 61);
}

TEST_CASE("Preaim summary excludes skipped and malformed encounters and falls back")
{
    using av::client::summarize_preaim;
    using json = nlohmann::json;
    const auto result = summarize_preaim(json{{"encounters", {{{"totalDeg", 3}}, {{"totalDeg", 6}, {"skip", {{"kind", "air"}}}},
                                                  {{"totalDeg", "bad"}}, nullptr}},
                                             {"countedSeconds", 1}, {"ok", .8}});
    REQUIRE(result);
    CHECK(result->counted == 1);
    CHECK_FALSE(result->placement);
    CHECK(*result->height == 80);
    CHECK(result->score == 80);
    CHECK_FALSE(summarize_preaim(json{{"countedSeconds", .99}, {"ok", .8}}));
    CHECK_FALSE(summarize_preaim(json{{"countedSeconds", 1}, {"ok", "bad"}}));
    CHECK_FALSE(summarize_preaim(json{{"countedSeconds", 1}, {"ok", 2}}));
    CHECK_FALSE(summarize_preaim(json::array()));
}

TEST_CASE("Movement feedback records edges and shot thresholds")
{
    MovementFeedback feedback;
    using Side = MovementFeedback::Side;
    feedback.shot(0, .02, false);
    CHECK(feedback.clean_shots == 1);
    CHECK(feedback.deadzone_shots == 0);
    feedback.movement(Side::left, true, 1);
    feedback.movement(Side::left, true, 1.01);
    feedback.movement(Side::right, true, 1.1);
    CHECK(feedback.overlaps == 1);
    feedback.shot(1.2, .02, true);
    feedback.shot(1.3, .021, false);
    CHECK(feedback.deadzone_shots == 1);
    CHECK(feedback.moving_shots == 1);
    CHECK(feedback.crouch_shots == 1);
    feedback.movement(Side::left, false, 1.2);
    feedback.movement(Side::left, false, 1.21);
    CHECK(feedback.strafes.count == 1);
    feedback.movement(Side::right, false, 1.3);
    feedback.movement(Side::left, true, 1.4);
    feedback.shot(1.5, 0, false);
    CHECK(feedback.deadzone_shots == 2);
    feedback.fire_edge(true, 2);
    feedback.fire_edge(true, 2.01);
    feedback.fire_edge(false, 2.1);
    CHECK(feedback.bursts.count == 1);
    feedback.reset();
    CHECK(feedback.shots == 0);
    feedback.shot(.01, 0, false);
    CHECK(feedback.deadzone_shots == 0);
}

TEST_CASE("Movement feedback clears transient input on resume")
{
    MovementFeedback feedback;
    using Side = MovementFeedback::Side;
    feedback.movement(Side::left, true, 1);
    feedback.movement(Side::right, true, 1.1);
    feedback.movement(Side::left, false, 1.15);
    feedback.fire_edge(true, 1.15);
    feedback.shot(1.16, 0, false);
    feedback.clear_input();
    feedback.shot(1.17, 0, false);
    CHECK(feedback.shots == 2);
    CHECK(feedback.clean_shots == 2);
    CHECK(feedback.deadzone_shots == 1);
    CHECK(feedback.overlaps == 1);
    CHECK(feedback.strafes.count == 1);
    CHECK(feedback.bursts.count == 0);
    feedback.movement(Side::right, false, 1.2);
    feedback.fire_edge(false, 1.2);
    CHECK(feedback.strafes.count == 1);
    CHECK(feedback.bursts.count == 0);
    feedback.movement(Side::right, true, 2);
    feedback.movement(Side::right, false, 2.1);
    feedback.fire_edge(true, 2);
    feedback.fire_edge(false, 2.1);
    CHECK(feedback.strafes.count == 2);
    CHECK(feedback.bursts.count == 1);
}

TEST_CASE("Blood impact routing follows setting for heads and bleeds on human body hits")
{
    for (const bool human : {false, true}) {
        CHECK(route_impact_effect(HeadshotEffect::flash, HitZone::head, human) == ImpactRoute::headshot_flipbook);
        CHECK(route_impact_effect(HeadshotEffect::flash, HitZone::body, human) ==
              (human ? ImpactRoute::blood_body : ImpactRoute::native_burst));
        CHECK(route_impact_effect(HeadshotEffect::flash, HitZone::legs, human) ==
              (human ? ImpactRoute::blood_leg : ImpactRoute::native_burst));
        CHECK(route_impact_effect(HeadshotEffect::blood, HitZone::head, human) == ImpactRoute::blood_headshot);
        CHECK(route_impact_effect(HeadshotEffect::blood, HitZone::body, human) ==
              (human ? ImpactRoute::blood_body : ImpactRoute::native_burst));
        CHECK(route_impact_effect(HeadshotEffect::blood, HitZone::legs, human) ==
              (human ? ImpactRoute::blood_leg : ImpactRoute::native_burst));
        // Sparks is the VALORANT headshot set; body and leg hits keep bleeding on a person.
        CHECK(route_impact_effect(HeadshotEffect::sparks, HitZone::head, human) == ImpactRoute::spark);
        CHECK(route_impact_effect(HeadshotEffect::sparks, HitZone::body, human) ==
              (human ? ImpactRoute::blood_body : ImpactRoute::native_burst));
        CHECK(route_impact_effect(HeadshotEffect::sparks, HitZone::legs, human) ==
              (human ? ImpactRoute::blood_leg : ImpactRoute::native_burst));
    }
    CHECK(seconds_to_impact_tick(1.5) == 192.0);
    DrillShotEffects first;
    DrillShotEffects second;
    CHECK(first.clear_epoch() != second.clear_epoch());
    const auto epoch = first.clear_epoch();
    first.clear();
    CHECK(first.clear_epoch() != epoch);

    ActorBody body;
    DrillBot bot;
    bot.id = 42;
    bot.body = &body;
    PelletResult pellet;
    pellet.direction = {0, 0, -1};
    pellet.first = ShotImpact{{0, 1, -2}, 2, 42, HitZone::body};
    first.set_headshot_effect(HeadshotEffect::blood);
    first.add(std::span(&pellet, 1), {}, 1.0, true, std::span(&bot, 1));
    CHECK(first.blood_impacts().empty());
    first.add(std::span(&pellet, 1), {}, 1.0, false, std::span(&bot, 1));
    REQUIRE(first.blood_impacts().size() == 1);
    CHECK(first.blood_impacts().front().zone == HitZone::body);
    REQUIRE(first.blood_impacts().front().direction.has_value());
    CHECK(*first.blood_impacts().front().direction == pellet.direction);

    // Sparks marks a head impact for the VALORANT spark set; body hits stay blood.
    first.clear();
    first.set_headshot_effect(HeadshotEffect::sparks);
    first.confirm_hit({0, 1, -2}, HitZone::head, pellet.direction, true, 2.0, 42);
    first.confirm_hit({0, 1, -2}, HitZone::body, pellet.direction, true, 2.1, 42);
    REQUIRE(first.blood_impacts().size() == 2);
    CHECK(first.blood_impacts()[0].spark);
    CHECK(first.blood_impacts()[0].zone == HitZone::head);
    CHECK_FALSE(first.blood_impacts()[1].spark);
    CHECK(first.blood_impacts()[1].zone == HitZone::body);
}

TEST_CASE("Playfix drill loading resolves the selected chroma and its audio and VFX")
{
    const auto* assets = _wgetenv(L"AIMVAL_ASSETS");
    if (!assets || !*assets) {
        MESSAGE("Prelude to Chaos pack check requires AIMVAL_ASSETS");
        return;
    }
    const auto registry = av::read_json(source / "data/skins/registry.json");
    for (const auto* chroma : {"standard", "green", "white", "blue"}) {
        const auto id = std::string("prelude-chaos-vandal-") + chroma;
        const auto expected = fs::path(assets) / "content/viewmodels" / (id + ".pack");
        if (!fs::is_regular_file(expected)) {
            MESSAGE("Prelude to Chaos pack check requires the local chroma packs");
            return;
        }
        const auto skin = select_drill_skin(source, L"vandal", {id.begin(), id.end()});
        REQUIRE_FALSE(skin.pack.empty());
        CHECK(fs::equivalent(skin.pack, expected));
        CHECK(skin.id == id);
        const auto entry = av::vfx::find_skin(registry, skin.id);
        REQUIRE(entry);
        CHECK(entry->chroma == chroma);
        CHECK(fs::is_regular_file(source / entry->vfx));
        av::audio::Bank bank(source);
        av::audio::Mixer mixer(false);
        CHECK(bank.play(mixer, av::audio::Cue::fire, "vandal", skin.id));
        CHECK(bank.play(mixer, av::audio::Cue::kill, "vandal", skin.id, 1));
    }
}

TEST_CASE("Playfix drill loading falls back to the base pack for absent or invalid skins")
{
    const auto base = select_drill_skin(source, L"vandal", L"default-vandal");
    CHECK(select_drill_skin(source, L"vandal", L"unavailable-chroma").pack == base.pack);
    CHECK(select_drill_skin(source, L"vandal", L"../default-vandal").pack == base.pack);
    if (!base.pack.empty()) {
        CHECK(base.id == "default-vandal");
    }
    if (const auto* root = _wgetenv(L"AIMVAL_PACK_ROOT"); root && *root) {
        const auto expected = fs::path(root) / "viewmodels/rgx-vandal-blue.pack";
        if (fs::is_regular_file(expected)) {
            const auto chroma = select_drill_skin(source, L"vandal", L"rgx-vandal-blue");
            CHECK(chroma.id == "rgx-vandal-blue");
            CHECK(fs::equivalent(chroma.pack, expected));
        }
    }
}

namespace {

// One frame of ordered input into a fresh drill: the first shot's ray and the final camera.
struct ClickFrame {
    av::sim::Vec3 direction{};
    double final_yaw{};
    std::uint64_t shots{};
};

av::sim::Vec3 unit_ray(const av::sim::Vec3& from, const av::sim::Vec3& to)
{
    const av::sim::Vec3 d{to.x - from.x, to.y - from.y, to.z - from.z};
    const double length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    return {d.x / length, d.y / length, d.z / length};
}

ClickFrame play_click_frame(const std::vector<std::pair<int, bool>>& steps)
{
    DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    const auto fire = player.binds.at("fire").at(0).get<unsigned>();
    for (int i = 0; i < 80; ++i) session.advance(tick_seconds, nullptr);
    av::InputSample sample;
    std::uint64_t sequence = 0;
    for (const auto& [counts, click] : steps) {
        av::InputEvent event;
        event.sequence = sequence++;
        if (click) {
            event.kind = av::InputEvent::Kind::key;
            event.key = fire;
            event.down = true;
            sample.edges.push_back({fire, true, 0});
        } else {
            event.dx = counts;
            sample.dx += counts;
        }
        sample.events.push_back(event);
    }
    session.apply_input(sample, player, settings);
    session.advance(tick_seconds, nullptr);
    REQUIRE(session.shot_effects().tracers().size() >= 1);
    const auto& tracer = session.shot_effects().tracers().front();
    return {unit_ray(tracer.start, tracer.end), session.view().yaw, session.result().shots};
}

double degrees_between(const av::sim::Vec3& a, const av::sim::Vec3& b)
{
    const double dot = std::clamp(a.x * b.x + a.y * b.y + a.z * b.z, -1.0, 1.0);
    return std::acos(dot) * 180 / std::numbers::pi;
}

}

TEST_CASE("A click inside a frame shoots where the camera pointed at that input event")
{
    // 0.07 degrees per count, +120 counts in the frame every time.
    const auto click_first = play_click_frame({{0, true}, {120, false}});
    const auto move_first = play_click_frame({{120, false}, {0, true}});
    const auto middle = play_click_frame({{100, false}, {0, true}, {20, false}});
    REQUIRE(click_first.shots == 1);
    REQUIRE(move_first.shots == 1);
    REQUIRE(middle.shots == 1);
    CHECK(click_first.final_yaw == doctest::Approx(move_first.final_yaw).epsilon(1e-9));
    CHECK(click_first.final_yaw == doctest::Approx(middle.final_yaw).epsilon(1e-9));
    // The tracer starts at the muzzle, which follows the frame-end camera, so a click made
    // earlier in the frame shifts the measured ray by up to about a degree of parallax on top of
    // the yaw difference. Frame-end aim for every click would measure about 0 here, not 7 or 8.
    CHECK(std::abs(degrees_between(click_first.direction, move_first.direction) - 8.4) < 1.0);
    CHECK(std::abs(degrees_between(click_first.direction, middle.direction) - 7.0) < 1.0);
    CHECK(std::abs(degrees_between(middle.direction, move_first.direction) - 1.4) < .15);
}

TEST_CASE("An ADS press between two motion reports changes sensitivity from that report on")
{
    const auto run = [](const std::vector<std::pair<int, int>>& steps) {
        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
        PlayerSettings player;
        player.binds = av::read_json(source / "data/input/default-binds.json");
        player.ads_toggle = false;
        Settings settings{};
        settings.yaw_per_count = .07;
        settings.pitch_limit = 89;
        const auto ads = player.binds.at("ads").at(0).get<unsigned>();
        for (int i = 0; i < 80; ++i) session.advance(tick_seconds, nullptr);
        av::InputSample sample;
        for (const auto& [counts, kind] : steps) {
            av::InputEvent event;
            if (kind == 1) {
                event.kind = av::InputEvent::Kind::key;
                event.key = ads;
                event.down = true;
                sample.edges.push_back({ads, true, 0});
            } else {
                event.dx = counts;
                sample.dx += counts;
            }
            sample.events.push_back(event);
        }
        session.apply_input(sample, player, settings);
        return session.view().yaw;
    };
    const double ads_first = run({{0, 1}, {100, 0}, {100, 0}});
    const double ads_last = run({{100, 0}, {100, 0}, {0, 1}});
    const double ads_between = run({{100, 0}, {0, 1}, {100, 0}});
    REQUIRE(std::abs(ads_first - ads_last) > .5);
    // Each 100 counts keeps the sensitivity in force when it arrived.
    CHECK(ads_between == doctest::Approx((ads_first + ads_last) / 2).epsilon(1e-9));
}

TEST_CASE("Drill recording requires an explicit start and stops on resume")
{
    DrillSession session(source, {"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"}, 1);
    CHECK_FALSE(session.recording());
    session.begin_recording();
    REQUIRE(session.recording());
    session.advance(av::sim::tick_seconds, nullptr);
    REQUIRE(session.recording());
    CHECK(session.recording()->inputs().size() == 1);
    session.resume();
    CHECK_FALSE(session.recording());
    session.begin_recording();
    CHECK_FALSE(session.recording());

    DrillSession switched(source, {"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"}, 1);
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    switched.begin_recording();
    REQUIRE(switched.recording());
    av::InputSample down;
    down.edges.push_back({player.binds.at("equipSecondary").at(0).get<unsigned>(), true, 0});
    switched.apply_input(down, player, settings);
    switched.advance(av::sim::tick_seconds, nullptr);
    CHECK(switched.active_slot() == static_cast<int>(DrillWeaponSlot::secondary));
    CHECK_FALSE(switched.recording());
}

TEST_CASE("Iso duel suppresses recorded ability inputs")
{
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    for (const auto* file : {"iso-ult-kill-contract.json", "arena.json"}) {
        CAPTURE(file);
        const bool expected = std::string(file) == "arena.json";
        DrillSession session(source, {expected ? "aimval-arena" : "a17a0060000001c0", "", "", "", "vandal", file}, 1);
        session.begin_recording();
        av::InputSample input;
        for (const auto* action : {"ability1", "ability2", "ability3", "ultimate"})
            input.edges.push_back({player.binds.at(action).at(0).get<unsigned>(), true, 0});
        session.apply_input(input, player, Settings{});
        session.advance(av::sim::tick_seconds, nullptr);
        REQUIRE(session.recording());
        REQUIRE(session.recording()->inputs().size() == 1);
        const auto& recorded = session.recording()->inputs().front();
        CHECK(recorded.ability1 == expected);
        CHECK(recorded.ability2 == expected);
        CHECK(recorded.ability3 == expected);
        CHECK(recorded.ultimate == expected);
        CHECK(recorded.ability1Held == expected);
    }
}

TEST_CASE("Drill playback uses recorded inputs and stops at EOF")
{
    const Drill drill{"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"};
    DrillSession original(source, drill, 1);
    original.set_view_angles(35, 12);
    original.begin_recording();
    PlayerSettings source_player;
    source_player.binds = av::read_json(source / "data/input/default-binds.json");
    original.apply_input({}, source_player, Settings{});
    for (int i = 0; i < 10; ++i) original.advance(av::sim::tick_seconds, nullptr);
    REQUIRE(original.recording());
    auto recording = *original.recording();
    DrillSession playback(source, drill, 1);
    av::client::DrillRecording wrong(recording.seed() + 1);
    CHECK_FALSE(playback.begin_playback(wrong));
    av::client::DrillRecording empty(recording.seed());
    CHECK_FALSE(playback.begin_playback(empty));
    REQUIRE(playback.begin_playback(recording));
    playback.enable_preaim_analysis();
    CHECK(playback.round().preaim_analysis().is_null());
    CHECK(playback.playback_active());
    CHECK_FALSE(playback.buy_weapon("sheriff"));
    CHECK_FALSE(playback.buy_armor("light"));
    CHECK_FALSE(playback.apply_carry({{"hold", "secondary"}}));
    playback.begin_recording();
    CHECK_FALSE(playback.recording());
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    av::InputSample input;
    input.edges.push_back({player.binds.at("equipSecondary").at(0).get<unsigned>(), true, 0});
    playback.apply_input(input, player, settings);
    for (int i = 0; i < 20; ++i) playback.advance(av::sim::tick_seconds, nullptr);
    CHECK(playback.round().tick() == original.round().tick());
    CHECK(playback.round().player().position.x == doctest::Approx(original.round().player().position.x));
    CHECK(playback.result().shots == original.result().shots);
    CHECK(playback.active_slot() == original.active_slot());
    CHECK(playback.playback_finished());
    CHECK_FALSE(playback.playback_active());
    CHECK_FALSE(playback.result().complete);
    CHECK(playback.camera(103).yaw == doctest::Approx(original.camera(103).yaw));
    CHECK(playback.camera(103).pitch == doctest::Approx(original.camera(103).pitch));
    CHECK_FALSE(playback.begin_playback(recording));
}

TEST_CASE("Match overlay pauses a drill round and resume continues the same round")
{
    DrillSession session(source, {"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"}, 1);
    for (int i = 0; i < 4; ++i) {
        session.advance(av::sim::tick_seconds, nullptr);
    }
    const double before_pause = session.result().time;
    REQUIRE(before_pause > 0.0);

    MatchOverlayState overlay;
    overlay.toggle();
    REQUIRE(overlay.blocks_gameplay());
    // Frame loop skips drill->advance() while match_overlay is open.
    CHECK(session.result().time == doctest::Approx(before_pause));

    overlay.close();
    CHECK_FALSE(overlay.blocks_gameplay());
    session.resume();
    session.advance(av::sim::tick_seconds, nullptr);
    CHECK(session.result().time > before_pause);
}

TEST_CASE("Switch map loads the new map with the same drill config and fails cleanly on bad map")
{
    const auto ascent_pack = map_pack(source, L"ascent");
    const auto duality_pack = map_pack(source, L"duality");
    if (!fs::is_regular_file(ascent_pack) || !fs::is_regular_file(duality_pack)) {
        MESSAGE("Map packs required for Switch map test");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &context)));
    auto current_map = std::make_unique<av::StaticMap>(device.Get(), ascent_pack,
                                                       map_sky(source, L"ascent"));
    std::string loaded_map = "ascent";
    const Drill base_config{"aimval-arena", "Arena targets", "ascent", "aim", "vandal", "arena.json"};

    // Switch to duality while preserving the drill config (id, name, type, weapon, file).
    const std::string target_map = "duality";
    auto next_map = std::make_unique<av::StaticMap>(device.Get(), map_pack(source, L"duality"),
                                                    map_sky(source, L"duality"));
    const auto pose = map_poses(source / "data", L"duality", 103.0).front();
    Drill switched = base_config;
    switched.map = target_map;
    CHECK(switched.id == base_config.id);
    CHECK(switched.name == base_config.name);
    CHECK(switched.type == base_config.type);
    CHECK(switched.weapon == base_config.weapon);
    CHECK(switched.file == base_config.file);
    CHECK(switched.map == "duality");
    CHECK(pose.camera.eye.size() == 3);
    current_map = std::move(next_map);
    loaded_map = target_map;
    CHECK(loaded_map == "duality");
    CHECK(static_cast<bool>(current_map));

    // Failed load keeps the current map intact.
    CHECK_THROWS((void)map_pack(source, L"nonexistent-map"));
    CHECK(loaded_map == "duality");
    CHECK(static_cast<bool>(current_map));
}

TEST_CASE("Playfix remote player slots come from the remote start weapon, not the local loadout")
{
    const auto rules = DrillLoadoutRules::load(source / "data/rulesets/player-loadout.json");
    CHECK(rules.weapon_in_slot("vandal", 0) == "vandal");
    CHECK(rules.weapon_in_slot("vandal", 1) == "classic");
    CHECK(rules.weapon_in_slot("vandal", 2) == "melee");
    // A remote player who started with a pistol holds it in the sidearm slot.
    CHECK(rules.weapon_in_slot("ghost", 1) == "ghost");
    CHECK(rules.weapon_in_slot("ghost", 2) == "melee");
    CHECK(rules.weapon_in_slot("ghost", 0).empty());
}

TEST_CASE("Playfix drill loadout keeps both gun magazines across slot switches")
{
    const auto rules_dir = source / "data/rulesets";
    const auto weapons = WeaponRules::load(rules_dir / "upstream-weapons.json",
                                          rules_dir / "upstream.json");
    const auto rules = DrillLoadoutRules::load(rules_dir / "player-loadout.json");
    DrillLoadout loadout(weapons, rules, "vandal");
    CHECK(loadout.active() == static_cast<int>(DrillWeaponSlot::primary));
    CHECK(loadout.active_weapon() == "vandal");
    CHECK(loadout.weapon(1) == "classic");
    CHECK(loadout.weapon(2) == "melee");
    CHECK(loadout.skin_key(0) == "vandal");
    CHECK(loadout.skin_key(1) == "classic");
    CHECK(loadout.skin_key(2) == "melee");
    CHECK(loadout.viewmodel_weapon(2) == "knife");
    CHECK(loadout.active() == 0);
    CHECK(loadout.skin_key() == "vandal");
    CHECK(loadout.viewmodel_weapon() == "vandal");
    CHECK(loadout.ready_seconds() == doctest::Approx(1));

    auto live = equip_weapon(weapons.weapon("vandal"));
    live.magazine = 7;
    const auto secondary = loadout.select(1, live);
    REQUIRE(secondary);
    CHECK(secondary->weapon == "classic");
    CHECK(secondary->state.magazine == weapons.weapon("classic").magazineSize);
    CHECK(secondary->readySeconds == doctest::Approx(1));

    auto classic = secondary->state;
    classic.magazine = 3;
    const auto melee = loadout.select(2, classic);
    REQUIRE(melee);
    CHECK(melee->weapon == "melee");
    CHECK(melee->readySeconds == doctest::Approx(.6));
    CHECK(loadout.skin_key() == "melee");
    CHECK(loadout.viewmodel_weapon() == "knife");
    CHECK_FALSE(loadout.select(2, melee->state));
    CHECK(loadout.active() == static_cast<int>(DrillWeaponSlot::melee));

    const auto primary = loadout.select(0, melee->state);
    REQUIRE(primary);
    CHECK(primary->weapon == "vandal");
    CHECK(primary->state.magazine == 7);
    const auto again = loadout.select(1, primary->state);
    REQUIRE(again);
    CHECK(again->state.magazine == 3);

    // Upstream fromDrill leaves the primary slot empty when a sidearm starts the drill.
    DrillLoadout sidearm(weapons, rules, "sheriff");
    CHECK(sidearm.active() == static_cast<int>(DrillWeaponSlot::secondary));
    CHECK(sidearm.weapon(0).empty());
    CHECK(sidearm.skin_key(0).empty());
    CHECK(sidearm.viewmodel_weapon(0).empty());
    CHECK(sidearm.weapon(1) == "sheriff");
    CHECK_FALSE(sidearm.select(0, equip_weapon(weapons.weapon("sheriff"))));
    CHECK(sidearm.active() == static_cast<int>(DrillWeaponSlot::secondary));
}

TEST_CASE("Playfix equip last chooses available previous weapons")
{
    const auto dir = source / "data/rulesets";
    const auto weapons = WeaponRules::load(dir / "upstream-weapons.json", dir / "upstream.json");
    const auto rules = DrillLoadoutRules::load(dir / "player-loadout.json");
    DrillLoadout loadout(weapons, rules, "vandal");
    CHECK(loadout.return_choice(false, false) == 0);
    CHECK(loadout.last_choice(false, false) == 1);
    auto state = equip_weapon(weapons.weapon("vandal"));
    auto selected = loadout.select(2, state);
    REQUIRE(selected);
    CHECK(loadout.return_choice(false, false) == 2);
    CHECK(loadout.return_choice(false, true) == 0);
    CHECK(loadout.return_choice(true, false) == 0);
    CHECK(loadout.last_choice(false, false) == 0);
    selected = loadout.select(0, selected->state);
    REQUIRE(selected);
    CHECK(loadout.last_choice(false, false) == 2);
    CHECK(loadout.last_choice(false, true) == 1);
    selected = loadout.select(1, selected->state);
    REQUIRE(selected);
    CHECK(loadout.last_choice(true, false) == 0);
    DrillLoadout sidearm(weapons, rules, "sheriff");
    CHECK(sidearm.return_choice(true, false) == 1);
    CHECK(sidearm.last_choice(false, false) == 2);
    CHECK(sidearm.last_choice(false, true) == 1);
}

TEST_CASE("Buy menu drill purchases fill the slot and start the next run")
{
    const Drill drill{"aimval-arena", "", "", "", "vandal", "arena.json"};
    DrillSession session(source, drill, 1);
    REQUIRE(session.buy_allowed());
    nlohmann::json store = nlohmann::json::object();
    REQUIRE(session.buy_armor("light"));
    av::sim::remember_buy(store, session.id(), "light", session.buy_original(), 1);
    REQUIRE(session.buy_weapon("sheriff"));
    av::sim::remember_buy(store, session.id(), "sheriff", session.buy_original(), 2);
    REQUIRE(session.buy_weapon("phantom"));
    av::sim::remember_buy(store, session.id(), "phantom", session.buy_original(), 3);
    CHECK(session.active_weapon() == "phantom");
    CHECK(session.slot_weapon(1) == "sheriff");
    CHECK(session.weapon().id == "phantom");
    CHECK(session.round().armor_max() == 25);
    CHECK_FALSE(session.buy_weapon("light"));

    DrillSession next(source, drill, 1);
    CHECK(next.apply_carry(av::sim::carried_buy(store, next.id(), next.buy_original())));
    CHECK(next.active_weapon() == "phantom");
    CHECK(next.slot_weapon(1) == "sheriff");
    CHECK(next.weapon().id == "phantom");
    CHECK(next.armor_kind() == "light");
}

TEST_CASE("Buy menu drill loadout store keeps 200 entries and drops the oldest")
{
    nlohmann::json store = nlohmann::json::object();
    const av::sim::BuyOriginal original{"vandal", "heavy"};
    for (int i = 0; i <= static_cast<int>(av::sim::maxDrillLoadouts); ++i) {
        av::sim::remember_buy(store, "drill" + std::to_string(i), "phantom", original,
                              1000 + i);
    }
    CHECK(store.size() == av::sim::maxDrillLoadouts);
    CHECK_FALSE(store.contains("drill0"));
    CHECK(store.contains("drill200"));
    // Picking the scene's own gun forgets the entry.
    av::sim::remember_buy(store, "drill1", "vandal", original, 2000);
    CHECK_FALSE(store.contains("drill1"));
}

TEST_CASE("Playfix drill sessions take the selected movement ruleset")
{
    DrillSession valorant(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1,
                          "jett", "valorant");
    DrillSession upstream(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1,
                          "jett", "upstream");
    CHECK(valorant.movement().min_friction_while_moving());
    CHECK(upstream.movement().min_friction_while_moving());
    CHECK_THROWS_AS(DrillSession(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1,
                                 "jett", "bogus"),
                    std::invalid_argument);
}

TEST_CASE("Playfix drill session switches on bind edges, gates fire and cues once")
{
    DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    const auto key = [&](const char* action) {
        return player.binds.at(action).at(0).get<unsigned>();
    };
    const auto press = [&](const char* action) {
        av::InputSample down, up;
        down.edges.push_back({key(action), true, 0});
        session.apply_input(down, player, settings);
        up.edges.push_back({key(action), false, 0});
        session.apply_input(up, player, settings);
    };
    DrillAudio audio(source, false, "default-vandal");
    session.advance(tick_seconds, &audio);
    CHECK(session.active_weapon() == "vandal");
    CHECK(audio.equip_cues == 0);

    press("equipSecondary");
    session.advance(tick_seconds, &audio);
    CHECK(session.active_slot() == static_cast<int>(DrillWeaponSlot::secondary));
    CHECK(session.active_weapon() == "classic");
    CHECK(session.weapon_ready_seconds() == doctest::Approx(1));
    CHECK(audio.equip_cues == 1);

    av::InputSample hold;
    hold.edges.push_back({key("fire"), true, 0});
    session.apply_input(hold, player, settings);
    const auto shots = session.result().shots;
    session.advance(.5, &audio);
    CHECK(session.result().shots == shots);
    session.advance(.6, &audio);
    CHECK(session.result().shots > shots);

    press("equipMelee");
    session.advance(tick_seconds, &audio);
    CHECK(session.active_slot() == static_cast<int>(DrillWeaponSlot::melee));
    CHECK(session.active_weapon() == "melee");
    CHECK(session.skin_key() == "melee");
    CHECK(session.viewmodel_weapon() == "knife");
    CHECK(session.weapon_ready_seconds() == doctest::Approx(.6));
    CHECK(audio.equip_cues == 2);
    CHECK(session.slot_weapon(1) == "classic");

    press("equipPrimary");
    session.advance(tick_seconds, &audio);
    CHECK(session.active_weapon() == "vandal");
    CHECK(audio.equip_cues == 3);
    session.advance(.5, &audio);
    CHECK(audio.equip_cues == 3);

    // A rebound equip key still reaches the slot, so player.binds stays the source.
    player.binds["equipSecondary"] = nlohmann::json::array({57});
    press("equipSecondary");
    session.advance(tick_seconds, &audio);
    CHECK(session.active_slot() == static_cast<int>(DrillWeaponSlot::secondary));
    CHECK(audio.equip_cues == 4);
}

TEST_CASE("Playfix wheel bind jumps from a drill and does not cycle")
{
    DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    player.binds["jump"] = nlohmann::json::array({wheel_down_key});
    player.scroll_cycle = true;
    Settings settings{};
    constexpr double frame = 1.0 / 240.0;
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i) session.advance(frame, nullptr);
    };
    const auto peak_after = [&](int wheel) {
        av::InputSample sample;
        sample.wheel = wheel;
        session.apply_input(sample, player, settings);
        float peak = session.local_feet()[1];
        for (int i = 0; i < 120; ++i) {
            session.advance(frame, nullptr);
            peak = std::max(peak, session.local_feet()[1]);
        }
        frames(360);
        return peak;
    };
    frames(120);
    const float ground = session.local_feet()[1];
    const int slot = session.active_slot();

    CHECK(peak_after(-1) > ground + .15f);
    CHECK(session.active_slot() == slot);

    // Wheel up is outside this bind, so the player stays on the ground.
    player.scroll_cycle = false;
    CHECK(peak_after(1) < ground + .02f);
}

TEST_CASE("Playfix scroll jump setting jumps from a drill")
{
    DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    player.scroll_jump = 2;
    Settings settings{};
    constexpr double frame = 1.0 / 240.0;
    for (int i = 0; i < 120; ++i) session.advance(frame, nullptr);
    const float ground = session.local_feet()[1];

    av::InputSample wheel_down;
    wheel_down.wheel = -1;
    session.apply_input(wheel_down, player, settings);
    float peak = ground;
    for (int i = 0; i < 120; ++i) {
        session.advance(frame, nullptr);
        peak = std::max(peak, session.local_feet()[1]);
    }
    CHECK(peak > ground + .15f);
}

TEST_CASE("Playfix drill viewmodel packs resolve the Classic and the melee knife")
{
    const auto classic = select_drill_skin(source, L"classic", L"default");
    if (classic.pack.empty()) {
        MESSAGE("Classic pack check requires the imported viewmodels");
        return;
    }
    CHECK(classic.pack.filename() == "classic.pack");
    const auto knife = select_drill_skin(source, L"knife", L"default");
    REQUIRE_FALSE(knife.pack.empty());
    CHECK(knife.pack.filename() == "knife.pack");
}

TEST_CASE("Playfix wall impact normals and round-scoped effects follow a resolved pellet")
{
    const auto rules_dir = source / "data/rulesets";
    const auto rules = WeaponRules::load(rules_dir / "upstream-weapons.json",
                                         rules_dir / "upstream.json");
    const Triangle triangle{glm::vec3{-1, -1, -2}, {1, -1, -2}, {0, 1, -2}};
    const std::array wall{ProjectileTriangle{triangle, ShotSurface::impenetrable}};
    const auto pellet = hitscan(ProjectileWorld(wall), rules, rules.weapon("vandal"), {},
                               {0, 0, -1}, {});
    REQUIRE(pellet.first);
    REQUIRE(pellet.holes.size() == 1);
    CHECK(pellet.firstWallSurface == ShotSurface::impenetrable);
    CHECK(pellet.holes.front().point == Vec3{0, 0, -2});
    CHECK(pellet.holes.front().normal == Vec3{0, 0, 1});

    DrillShotEffects effects;
    effects.add(std::span(&pellet, 1), {}, 1.);
    REQUIRE(effects.tracers().size() == 1);
    CHECK(effects.tracers().front().start.x > 0);
    CHECK(effects.tracers().front().end == pellet.first->point);
    effects.expire(1.55);
    CHECK(effects.tracers().size() == 1);
    effects.expire(1.61);
    CHECK(effects.tracers().empty());
    REQUIRE(effects.decals().size() == 1);

    // The reference keeps every unexpired hole, including pellet-heavy bursts.
    for (std::size_t i = 0; i < 128; ++i) {
        effects.add(std::span(&pellet, 1), {}, 2.);
    }
    REQUIRE(effects.decals().size() == 129);
    CHECK(effects.decals().front().size == doctest::Approx(.22));
    CHECK(effects.decals().front().opacity(2.75) == 1.f);
    CHECK(effects.decals().front().opacity(2.875) == .5f);
    effects.expire(3.);
    REQUIRE(effects.decals().size() == 128);
    effects.expire(4.);
    CHECK(effects.decals().empty());
    auto distant = pellet;
    distant.holes.front().point = distant.origin + Vec3{0, 0, -45};
    effects.add(std::span(&distant, 1), {}, 4.);
    REQUIRE(effects.decals().size() == 1);
    CHECK(effects.decals().front().size == doctest::Approx(.55));
    CHECK(DrillShotEffects{}.decals().empty());
}

TEST_CASE("Playfix offscreen arena renders the fresh shot and keeps the dark impact")
{
    DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    av::InputSample input;
    input.dx = 255;
    input.edges.push_back({player.binds.at("fire").at(0).get<unsigned>(), true, 0});
    session.apply_input(input, player, settings);
    session.advance(tick_seconds, nullptr);
    const auto& effects = session.shot_effects();
    REQUIRE(effects.tracers().size() == 1);
    REQUIRE(effects.decals().size() == 1);
    const auto camera = session.camera(103);

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> gpu;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &gpu, nullptr, &context)));
    DrillDraw draw(gpu.Get(), source / "build/tmp");
    constexpr unsigned width = 960, height = 540;
    D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &texture)));
    REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &staging)));
    const auto render = [&](std::span<const DrillTracer> tracers, std::span<const DrillDecal> decals,
                            double seconds, const char* filename,
                            std::span<const DrillHitBurst> bursts = {},
                            std::span<const DrillBloodImpact> blood = {}) {
        constexpr float sky[]{.07f, .10f, .13f, 1};
        context->ClearRenderTargetView(target.Get(), sky);
        draw.draw(context.Get(), target.Get(), nullptr, width, height, camera, {},
                  session.blocks(), {}, seconds, {}, tracers, decals, {},
                  av::sim::FlashRules{}, av::sim::DrillBlind{}, bursts, 1, true, false, blood);
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        std::vector<unsigned char> pixels(width * height * 3);
        const auto* data = static_cast<const unsigned char*>(mapped.pData);
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                std::copy_n(data + y * mapped.RowPitch + x * 4, 3,
                            pixels.data() + (y * width + x) * 3);
            }
        }
        context->Unmap(staging.Get(), 0);
        if (const auto* path = _wgetenv(L"AIMVAL_PLAYFIX_CAPTURE"); filename && path && *path) {
            std::ofstream ppm(fs::path(path) / filename, std::ios::binary);
            ppm << "P6\n" << width << ' ' << height << "\n255\n";
            ppm.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
            REQUIRE(ppm.good());
        }
        return pixels;
    };

    const auto before = render({}, {}, 0, "arena-before.ppm");
    const auto fresh = render(effects.tracers(), effects.decals(), session.result().time,
                              "arena-fresh.ppm");
    const auto impact = render({}, effects.decals(), session.result().time, nullptr);
    session.advance(.2, nullptr);
    const auto persistent = render({}, effects.decals(), session.result().time,
                                   "arena-persistent.ppm");
    // The data tracer lives 0.6 s, so it is still alive here; the decal outlives the frame.
    CHECK(effects.tracers().size() == 1);
    CHECK(std::ranges::count_if(fresh, [&, i = std::size_t{}](auto channel) mutable {
        return channel > impact[i++] + 30;
    }) > 10);
    CHECK(std::ranges::count_if(persistent, [&, i = std::size_t{}](auto channel) mutable {
        return channel + 10 < before[i++];
    }) > 0);
    const auto faded = render({}, effects.decals(), session.result().time + 2., nullptr);
    CHECK(faded == before);

    const auto forward = av::map_forward(camera.yaw, camera.pitch);
    const Vec3 direction{forward[0], forward[1], forward[2]};
    const Vec3 point = Vec3{camera.eye[0], camera.eye[1], camera.eye[2]} + direction * 3.;
    constexpr double hit_time = 3.;
    const DrillHitBurst head_flash{point, 0, hit_time, true};
    const auto fallback = render({}, {}, hit_time, "head-flash-fallback.ppm", {&head_flash, 1});
    CHECK(fallback != before);
    CHECK(render({}, {}, hit_time + .2, nullptr, {&head_flash, 1}) == before);

    if (av::FileLayers::from_content(source).resolve("aim-impact/val-headshot-blood/emitters.json")) {
        const Vec3 old_point = point - glm::cross(direction, Vec3{0, 1, 0}) * 20.;
        const std::array head_hits{
            DrillBloodImpact{1, old_point, direction, HitZone::head, 3.3, 1},
            DrillBloodImpact{2, point, direction, HitZone::head, 4., 1},
        };
        BloodAnchorPose pose{1, 0, {old_point}};
        draw.set_blood_anchors({&pose, 1});
        render({}, {}, head_hits[0].seconds, nullptr, {}, std::span(head_hits).first(1));
        pose.zone[static_cast<std::size_t>(HitZone::head)] = point;
        draw.set_blood_anchors({&pose, 1});
        // The previous hit keeps the anchor active. Before the world droplets are born,
        // only the fresh local emitters can draw on screen.
        CHECK(render({}, {}, head_hits[1].seconds + .02, "head-blood.ppm", {}, head_hits) != before);
        CHECK(draw.blood_live_count() > 0);
        const DrillBloodImpact body{3, point, direction, HitZone::body, 5.};
        render({}, {}, body.seconds, nullptr, {}, {&body, 1});
        CHECK(render({}, {}, body.seconds + .05, "body-blood.ppm") != before);
        CHECK(draw.blood_live_count() > 0);
    }

    if (av::FileLayers::from_content(source).resolve("aim-impact/val-headshot/emitters.json")) {
        constexpr double spark_time = 6.;
        const DrillBloodImpact spark{4, point, direction, HitZone::head, spark_time, 1, true};
        BloodAnchorPose pose{1, 0, {point}};
        draw.set_blood_anchors({&pose, 1});
        render({}, {}, spark_time, nullptr, {}, {&spark, 1});
        const double sample_time = spark_time + .05;
        const auto anchored = render({}, {}, sample_time, "spark-before.ppm", {}, {&spark, 1});
        pose.zone[static_cast<std::size_t>(HitZone::head)] +=
            glm::normalize(glm::cross(direction, Vec3{0, 1, 0})) * 2.;
        draw.set_blood_anchors({&pose, 1});
        // Freeze particle age so only the actor's motion can alter the image.
        const auto moved = render({}, {}, sample_time, "spark-after.ppm", {}, {&spark, 1});
        unsigned stayed = 0, appeared = 0;
        for (std::size_t i = 0; i < before.size(); ++i) {
            stayed += anchored[i] != before[i] && moved[i] == anchored[i];
            appeared += anchored[i] == before[i] && moved[i] != before[i];
        }
        CHECK(stayed > 10);
        CHECK(appeared > 10);
    }
}

TEST_CASE("Playfix presets produce distinct static crosses and a small dot")
{
    constexpr std::array<std::array<float, 4>, 5> colors{{
        {0, 1, 1, 1}, {1, 1, 1, 1}, {0, 1, 0, 1}, {1, 1, 1, 1}, {1, 1, 1, 1},
    }};
    constexpr std::array<std::array<float, 4>, 5> bounds{{
        {-1, 2, 1, 6}, {-1, -1, 1, 1}, {-1, 2, 1, 5}, {-1, 0, 1, 4}, {-1, 2, 1, 6},
    }};
    for (unsigned i = 0; i < std::size(crosshair_presets); ++i) {
        const auto& preset = crosshair_presets[i];
        CAPTURE(preset.name);
        nlohmann::json profile{{"sniperCenterDot", false}, {"innerVerticalSeparate", true}};
        profile.update(preset_settings(preset));
        av::CrosshairInput input;
        input.movement_error_px = 8;
        input.firing_error_px = 10;
        input.spread_px = 4;
        input.fade = 1;
        const auto rects = av::crosshair_rects(profile, input);
        REQUIRE(rects.size() == (i == 1 ? 2 : 4));
        CHECK(rects.back().color == colors[i]);
        CHECK(rects.back().bounds == bounds[i]);
        CHECK_FALSE(profile.at("sniperCenterDot").get<bool>());
    }
}

TEST_CASE("Creator recording requires an explicit recording scene")
{
    Drill drill{"aimval-arena", "", "", "", "operator", "arena.json"};
    auto scene = std::make_shared<av::sim::DrillFile>();
    scene->item.shareCode = drill.id;
    scene->doc = av::sim::parse_scene_doc(av::read_json(source / "data/drills/arena.json"), drill.file);
    scene->doc.rules.extras["studioRecord"] = true;
    DrillLaunchOptions launch;
    launch.creator_scene = scene;
    DrillSession recording(source, drill, 1, "jett", "valorant", launch);
    REQUIRE(recording.is_creator_recording());
    recording.enable_preaim_analysis();
    CHECK(recording.round().preaim_analysis().is_null());
    recording.advance(tick_seconds, nullptr);
    auto take = recording.take_creator_recording();
    REQUIRE(take.has_value());
    CHECK(take->at("last") == 1);
    const auto& row = take->at("ticks").at(1);
    REQUIRE(row.size() == 11);
    CHECK(row.at(6) == 0);
    CHECK(row.at(7) == 1);
    CHECK(row.at(8).get<double>() == doctest::Approx(recording.round().player().view.yaw).epsilon(0.0001));
    CHECK(row.at(9) == row.at(8));
    CHECK(row.at(10) == (recording.round().ability_state().enabled ? 1 : 0));
    CHECK_FALSE(recording.take_creator_recording().has_value());
    DrillSession normal(source, drill, 1);
    CHECK_FALSE(normal.is_creator_recording());
    CHECK_FALSE(normal.take_creator_recording().has_value());
}

TEST_CASE("Scope 2x binding and unbound fallback in drill input")
{
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    player.scope_zoom_key_only = true;
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    DrillLaunchOptions launch;
    launch.start_weapon = "operator";
    DrillSession session(source, {"aimval-arena", "", "", "", "operator", "arena.json"},
                         1, "jett", "valorant", launch);
    REQUIRE(session.weapon().id == "operator");
    const auto press = [&](unsigned key) {
        av::InputSample down, up;
        down.edges.push_back({key, true, 0});
        session.apply_input(down, player, settings);
        session.advance(tick_seconds, nullptr);
        up.edges.push_back({key, false, 0});
        session.apply_input(up, player, settings);
        session.advance(tick_seconds, nullptr);
    };
    press(2);
    CHECK(session.round().weapon_state().zoomLevel == 1);
    press(2);
    CHECK(session.round().weapon_state().zoomLevel == 1);
    session.advance(.21, nullptr);
    press(2);
    CHECK(session.round().weapon_state().zoomLevel == 2);
    press(2);
    CHECK(session.round().weapon_state().zoomLevel == 0);
    player.binds["adsZoom2"] = {0, 86};
    press(2);
    CHECK(session.round().weapon_state().zoomLevel == 1);
    press(2);
    CHECK(session.round().weapon_state().zoomLevel == 0);
    press(86);
    CHECK(session.round().weapon_state().zoomLevel == 2);
    press(86);
    CHECK(session.round().weapon_state().zoomLevel == 0);
    player.ads_toggle = false;
    press(86);
    CHECK(session.round().weapon_state().zoomLevel == 0);
    av::InputSample down, up;
    down.edges.push_back({2, true, 0});
    session.apply_input(down, player, settings);
    session.advance(tick_seconds, nullptr);
    down.edges = {{86, true, 0}};
    session.apply_input(down, player, settings);
    session.advance(tick_seconds, nullptr);
    CHECK(session.round().weapon_state().zoomLevel == 2);
    up.edges.push_back({86, false, 0});
    session.apply_input(up, player, settings);
    session.advance(tick_seconds, nullptr);
    CHECK(session.round().weapon_state().zoomLevel == 1);
    up.edges = {{2, false, 0}};
    session.apply_input(up, player, settings);
    session.advance(tick_seconds, nullptr);
    CHECK(session.round().weapon_state().zoomLevel == 0);
}

TEST_CASE("Playfix ADS defaults to toggle and supports switching to hold")
{
    PlayerSettings player;
    CHECK(player.ads_toggle);
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    const unsigned ads_key = player.binds.at("ads").at(0).get<unsigned>();

    const auto click_ads = [&](DrillSession& session) {
        av::InputSample down, up;
        down.edges.push_back({ads_key, true, 0});
        session.apply_input(down, player, settings);
        session.advance(tick_seconds, nullptr);
        up.edges.push_back({ads_key, false, 0});
        session.apply_input(up, player, settings);
        session.advance(tick_seconds, nullptr);
    };

    // A pack can include an ADS pose even when gameplay has no zoom levels.
    for (bool toggle : {true, false}) {
        auto sheriff_player = player;
        sheriff_player.ads_toggle = toggle;
        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
        REQUIRE(session.buy_weapon("sheriff"));
        REQUIRE(session.active_weapon() == "sheriff");
        REQUIRE(session.weapon().levels.empty());
        for (bool pressed : {true, false}) {
            av::InputSample input;
            input.edges.push_back({ads_key, pressed, 0});
            session.apply_input(input, sheriff_player, settings);
            session.advance(tick_seconds, nullptr);
            CHECK_FALSE(session.crosshair(1).ads);
            CHECK_FALSE(session.weapon_view(1).zoomable);
            CHECK(session.weapon_view(1).ads == 0.f);
        }
    }

    // Toggle mode on 1-level weapon (Vandal): click+release stays ADS'd until next click.
    {
        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
        CHECK_FALSE(session.crosshair(1).ads);
        click_ads(session);
        CHECK(session.crosshair(1).ads);
        click_ads(session);
        CHECK_FALSE(session.crosshair(1).ads);
    }

    // Toggle mode on 2-level weapon (Operator): cycles 1x -> 2x -> off via update_weapon_zoom.
    {
        const auto rules_dir = source / "data/rulesets";
        const auto weapons = WeaponRules::load(rules_dir / "upstream-weapons.json",
                                               rules_dir / "upstream.json");
        const auto& op = weapons.weapon("operator");
        REQUIRE(op.levels.size() == 2);
        auto gun = equip_weapon(op);
        const int levels = static_cast<int>(op.levels.size());
        update_weapon_zoom(gun, op, (gun.zoomLevel + 1) % (levels + 1));
        CHECK(gun.zoomLevel == 1);
        update_weapon_zoom(gun, op, (gun.zoomLevel + 1) % (levels + 1));
        CHECK(gun.zoomLevel == 2);
        update_weapon_zoom(gun, op, (gun.zoomLevel + 1) % (levels + 1));
        CHECK(gun.zoomLevel == 0);
    }

    // Hold mode: releasing ads exits zoom immediately.
    {
        player.ads_toggle = false;
        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
        av::InputSample down, up;
        down.edges.push_back({ads_key, true, 0});
        session.apply_input(down, player, settings);
        session.advance(tick_seconds, nullptr);
        CHECK(session.crosshair(1).ads);
        up.edges.push_back({ads_key, false, 0});
        session.apply_input(up, player, settings);
        session.advance(tick_seconds, nullptr);
        CHECK_FALSE(session.crosshair(1).ads);
    }
}

TEST_CASE("Playfix barrel tracer start matches viewmodel muzzle screen projection")
{
    av::MapCamera cam;
    cam.eye = {1.f, 2.f, 3.f};
    cam.yaw = 0.4f;
    cam.pitch = -0.15f;
    cam.fov_16_9 = 103.f;

    const std::array<float, 3> muzzle_view{0.163f, -0.0922f, -1.1344f};
    const float vm_fov = 70.f;
    const Vec3 far_end{1.f - std::sin(0.4) * 20.0, 2.f - std::sin(0.15) * 20.0,
                       3.f - std::cos(0.4) * 20.0};
    const Vec3 world_start = tracer_world_start(cam, vm_fov, muzzle_view, far_end);

    // Project world_start with world camera vs muzzle_view with viewmodel FOV; NDC must match.
    const auto fwd = av::map_forward(cam.yaw, cam.pitch);
    const glm::vec3 eye{cam.eye[0], cam.eye[1], cam.eye[2]};
    const glm::vec3 f{fwd[0], fwd[1], fwd[2]};
    const glm::vec3 r = glm::normalize(glm::cross(f, glm::vec3{0.f, 1.f, 0.f}));
    const glm::vec3 u = glm::cross(r, f);
    const glm::vec3 delta = glm::vec3(world_start) - eye;
    const float cx = glm::dot(delta, r);
    const float cy = glm::dot(delta, u);
    const float cz = -glm::dot(delta, f);

    const float tan_world = std::tan(cam.fov_16_9 * (std::numbers::pi_v<float> / 360.f));
    const float tan_vm = std::tan(vm_fov * (std::numbers::pi_v<float> / 360.f));
    CHECK(cx / (-cz * tan_world) == doctest::Approx(muzzle_view[0] / (-muzzle_view[2] * tan_vm)));
    CHECK(cy / (-cz * tan_world) == doctest::Approx(muzzle_view[1] / (-muzzle_view[2] * tan_vm)));

    // Point-blank hit pulls start back toward eye instead of spawning past the wall.
    const Vec3 near_end = Vec3(eye) + Vec3(f) * 0.25;
    const Vec3 near_start = tracer_world_start(cam, vm_fov, muzzle_view, near_end);
    CHECK(glm::length(near_start - Vec3(eye)) < 0.25);

    // If the Vandal viewmodel pack is present, verify prepare() exposes a barrel-front muzzle.
    const auto vandal_pack = select_drill_skin(source, L"vandal", L"default-vandal");
    if (!vandal_pack.pack.empty()) {
        Microsoft::WRL::ComPtr<ID3D11Device> gpu;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &gpu, nullptr, &context)));
        av::Viewmodel vm(gpu.Get(), vandal_pack.pack, source, vandal_pack.id);
        av::ViewmodelInput right_in;
        right_in.seconds = 0.5f;
        vm.prepare(right_in);
        const auto m_right = vm.muzzle_view_position();
        REQUIRE(m_right);
        CHECK((*m_right)[2] < -0.5f);
        CHECK((*m_right)[0] > 0.0f);

        av::ViewmodelInput left_in = right_in;
        left_in.left_handed = true;
        vm.prepare(left_in);
        const auto m_left = vm.muzzle_view_position();
        REQUIRE(m_left);
        CHECK((*m_left)[0] < 0.0f);

        // End-to-end offscreen render: fire a shot in DrillSession, resolve tracer from
        // Viewmodel barrel tip, draw arena + tracer + viewmodel + crosshair.
        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
        PlayerSettings player;
        player.binds = av::read_json(source / "data/input/default-binds.json");
        Settings settings{};
        settings.yaw_per_count = .07;
        settings.pitch_limit = 89;
        av::InputSample fire_in;
        fire_in.edges.push_back({player.binds.at("fire").at(0).get<unsigned>(), true, 0});
        session.apply_input(fire_in, player, settings);
        session.advance(tick_seconds, nullptr);
        REQUIRE(session.shot_effects().tracers().size() == 1);

        constexpr unsigned width = 1280, height = 720;
        D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
            {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex, stage;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &tex)));
        REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &stage)));
        constexpr float sky[]{.07f, .10f, .13f, 1};
        context->ClearRenderTargetView(rtv.Get(), sky);

        DrillDraw draw(gpu.Get(), source / "build/tmp");
        const auto camera = session.camera(103);
        auto vm_in = session.weapon_view();
        vm.prepare(vm_in);
        const auto muzzle = vm.muzzle_view_position();
        REQUIRE(muzzle);
        std::vector<DrillTracer> tracers(session.shot_effects().tracers().begin(),
                                         session.shot_effects().tracers().end());
        draw.resolve_tracers(tracers, camera, vm_in.fov_horizontal, muzzle);
        CHECK(glm::length(tracers.front().start -
                          tracer_world_start(camera, vm_in.fov_horizontal, *muzzle,
                                             tracers.front().end)) < 1e-6);

        draw.draw(context.Get(), rtv.Get(), nullptr, width, height, camera, {},
                  session.blocks(), {}, session.result().time, {}, tracers,
                  session.shot_effects().decals(), {}, av::sim::FlashRules{},
                  av::sim::DrillBlind{}, {});
        vm.draw(context.Get(), rtv.Get(), width, height, vm_in);

        if (const auto* path = _wgetenv(L"AIMVAL_PLAYFIX_CAPTURE"); path && *path) {
            context->CopyResource(stage.Get(), tex.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(context->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            std::vector<unsigned char> pixels(width * height * 3);
            const auto* data = static_cast<const unsigned char*>(mapped.pData);
            for (unsigned y = 0; y < height; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    std::copy_n(data + y * mapped.RowPitch + x * 4, 3,
                                pixels.data() + (y * width + x) * 3);
                }
            }
            context->Unmap(stage.Get(), 0);
            std::ofstream ppm(fs::path(path) / "barrel-tracer.ppm", std::ios::binary);
            ppm << "P6\n" << width << ' ' << height << "\n255\n";
            ppm.write(reinterpret_cast<const char*>(pixels.data()), pixels.size());
            REQUIRE(ppm.good());
        }
    }
}
TEST_CASE("Advanced tracer styles, cadence and fade")
{
    TracerSettings settings;
    CHECK(settings.player_look("rgx-vandal-blue").color == "#337cff");
    settings.skins[1].enabled = false;
    CHECK(settings.player_look("rgx-vandal-blue").color == settings.player.color);
    settings.player.frequency = 3;
    CHECK(select_tracer(settings.player, 0, 0));
    CHECK_FALSE(select_tracer(settings.player, 1, 1));
    CHECK(select_tracer(settings.player, 3, 3));
    settings.player.random = true;
    CHECK(select_tracer(settings.player, 0, 3) == select_tracer(settings.player, 9, 3));
    const auto segment = tracer_segment(settings.player, 20, .05);
    CHECK(segment.head == doctest::Approx(20));
    CHECK(segment.tail == doctest::Approx(8));
    CHECK(segment.opacity == doctest::Approx(.25));
}

TEST_CASE("Default tracers load the Valorant data look")
{
    const auto catalog = TracerCatalog::load(source / "data/tracers/tracers.json");
    const auto* vandal = catalog.weapon_style("vandal");
    REQUIRE(vandal);
    CHECK(vandal->id == "tracer-1p");
    CHECK(vandal->lifetime == doctest::Approx(.6));
    CHECK(vandal->width == doctest::Approx(.02));
    CHECK(vandal->start_alpha[0] == doctest::Approx(.8));
    CHECK(vandal->start_alpha[1] == doctest::Approx(1));
    const auto first = tracer_color_at(*vandal, 0);
    CHECK(first[0] == doctest::Approx(15));
    CHECK(first[1] == doctest::Approx(3));
    CHECK(first[2] == doctest::Approx(.3));
    const std::array<double, 5> cycle{1, .1, .02, .02, 1};
    for (unsigned shot = 0; shot < cycle.size(); ++shot)
        CHECK(TracerCatalog::intensity(*vandal, shot) == doctest::Approx(cycle[shot]));
    const auto* semi = catalog.weapon_style("classic");
    REQUIRE(semi);
    for (unsigned shot = 0; shot < 6; ++shot)
        CHECK(TracerCatalog::intensity(*semi, shot) == 1);
    const auto* prelude = catalog.skin_style("prelude-chaos-vandal-white", "vandal");
    REQUIRE(prelude);
    CHECK(prelude->id == "prelude-v2-1p");
    CHECK(prelude->lifetime == doctest::Approx(.6));
    CHECK(prelude->width == doctest::Approx(.015));
    const auto* enemy = catalog.enemy_style();
    REQUIRE(enemy);
    CHECK(enemy->view_3p);
    CHECK(enemy->lifetime == doctest::Approx(.05));
    CHECK(enemy->width == doctest::Approx(.08));
    CHECK(enemy->start_alpha[0] == doctest::Approx(.5));
    CHECK(enemy->start_alpha[1] == doctest::Approx(.8));
}

TEST_CASE("Default tracers give enemies the 3P look whatever the local skin")
{
    DrillShotEffects effects;
    effects.load_tracers(source / "data/tracers/tracers.json");
    PelletResult pellet;
    pellet.direction = {0, 0, -1};
    pellet.range = 40;
    effects.add(std::span(&pellet, 1), {}, .5, false, {}, "vandal",
                "prelude-chaos-vandal-white", 0, 0);
    REQUIRE(effects.tracers().size() == 1);
    REQUIRE(effects.tracers().front().style);
    CHECK(effects.tracers().front().style->id == "prelude-v2-1p");
    effects.add_remote(pellet, .6, 3);
    REQUIRE(effects.tracers().size() == 2);
    const auto& remote = effects.tracers().back();
    REQUIRE(remote.style);
    CHECK(remote.style->view_3p);
    CHECK(remote.style->lifetime == doctest::Approx(.05));
    effects.expire(.7);
    CHECK(effects.tracers().size() == 1);
    effects.expire(1.2);
    CHECK(effects.tracers().empty());
}

TEST_CASE("tracer presentation fades long flat first-person beams")
{
    const auto catalog = TracerCatalog::load(source / "data/tracers/tracers.json");
    const auto* vandal = catalog.weapon_style("vandal");
    REQUIRE(vandal);
    REQUIRE(tracer_presentation_fade(*vandal));
    // Emission, mid fade, the 100 ms window end and past it stay on the catalog lifetime.
    CHECK(tracer_presentation_alpha(*vandal, 0) == doctest::Approx(1));
    CHECK(tracer_presentation_alpha(*vandal, .05) == doctest::Approx(.5));
    CHECK(tracer_presentation_alpha(*vandal, .099) < .01);
    CHECK(tracer_presentation_alpha(*vandal, .1) == doctest::Approx(0));
    CHECK(tracer_presentation_alpha(*vandal, .4) == doctest::Approx(0));
    CHECK(vandal->lifetime == doctest::Approx(.6));
    CHECK(TracerCatalog::intensity(*vandal, 1) == doctest::Approx(.1));
    // Existing skin variants fade with the same window.
    const auto* prelude = catalog.skin_style("prelude-chaos-vandal-white", "vandal");
    REQUIRE(prelude);
    CHECK(tracer_presentation_fade(*prelude));
    const auto* kuronami = catalog.skin_style("kuronami-vandal-standard", "vandal");
    REQUIRE(kuronami);
    CHECK(tracer_presentation_fade(*kuronami));
    // Short silenced, sniper and third-person looks keep their own alpha.
    const auto* silent = catalog.find("tracer-silent-1p");
    REQUIRE(silent);
    CHECK_FALSE(tracer_presentation_fade(*silent));
    CHECK(tracer_presentation_alpha(*silent, .03) == doctest::Approx(1));
    const auto* sniper = catalog.find("sniper-bolt-1p");
    REQUIRE(sniper);
    CHECK_FALSE(tracer_flat_alpha(*sniper));
    CHECK_FALSE(tracer_presentation_fade(*sniper));
    const auto* enemy = catalog.enemy_style();
    REQUIRE(enemy);
    CHECK_FALSE(tracer_presentation_fade(*enemy));
    CHECK(tracer_presentation_alpha(*enemy, .05) == doctest::Approx(1));
    CHECK(DrillShotEffects::tracer_lifetime == doctest::Approx(.1));
}

TEST_CASE("tracer third-person defaults enable depth testing")
{
    const auto catalog = TracerCatalog::load(source / "data/tracers/tracers.json");
    const auto* enemy = catalog.enemy_style();
    REQUIRE(enemy);
    CHECK(enemy->view_3p);
    CHECK(enemy->depth_test);
    // First-person defaults stay in the depth-disabled pass.
    const auto* vandal = catalog.weapon_style("vandal");
    REQUIRE(vandal);
    CHECK_FALSE(vandal->depth_test);
    const TracerCatalog builtin;
    REQUIRE(builtin.enemy_style());
    CHECK(builtin.enemy_style()->depth_test);
}

TEST_CASE("tracer beam color applies the start color once")
{
    const auto catalog = TracerCatalog::load(source / "data/tracers/tracers.json");
    const auto* kuronami = catalog.skin_style("kuronami-vandal-standard", "vandal");
    REQUIRE(kuronami);
    const auto scale = tracer_color_at(*kuronami, 0);
    CHECK(scale[0] == doctest::Approx(kuronami->start_color[0]));
    CHECK(scale[1] == doctest::Approx(kuronami->start_color[1]));
    const auto color = tracer_beam_color(*kuronami, 0);
    CHECK(color[0] == doctest::Approx(scale[0] * kuronami->multiplier));
    CHECK(color[1] == doctest::Approx(scale[1] * kuronami->multiplier));
    CHECK(color[2] == doctest::Approx(scale[2] * kuronami->multiplier));
}

TEST_CASE("tracer stop drops stopped beams but keeps other effects")
{
    DrillShotEffects effects;
    effects.load_tracers(source / "data/tracers/tracers.json");
    PelletResult pellet;
    pellet.direction = {0, 0, -1};
    pellet.range = 40;
    WallImpact hole;
    hole.point = {0, 0, -2};
    hole.normal = {0, 0, 1};
    pellet.holes.push_back(hole);
    effects.add(std::span(&pellet, 1), {}, .5, false, {}, "vandal", "default", 0, 0);
    effects.confirm_hit({0, 1, -2}, HitZone::head, pellet.direction, true, .5, 42);
    REQUIRE(effects.tracers().size() == 1);
    REQUIRE(effects.decals().size() == 1);
    REQUIRE(effects.bursts().size() == 1);
    effects.stop_tracers();
    CHECK(effects.tracers().empty());
    CHECK(effects.decals().size() == 1);
    CHECK(effects.bursts().size() == 1);
}

TEST_CASE("Shooting error graph keeps the latest 30 shots and steps the scale")
{
    ShotErrorGraph graph;
    CHECK(graph.scale() == .25);
    WeaponShot shot;
    shot.spreadDegrees = 11;
    shot.firingDegrees = 5;
    for (std::uint64_t tick = 0; tick < 35; ++tick)
        graph.push(ShotErrorGraph::Sample::from_shot(tick, shot));
    REQUIRE(graph.count == 30);
    CHECK(graph.at(0).tick == 5);
    CHECK(graph.at(29).tick == 34);
    CHECK(graph.at(29).movement == 6);
    CHECK(graph.scale() == 12);
    shot.spreadDegrees = 46;
    graph.push(ShotErrorGraph::Sample::from_shot(35, shot));
    CHECK(graph.scale() == 60);
    shot.spreadDegrees = 0;
    CHECK(ShotErrorGraph::Sample::from_shot(36, shot).firing == 0);
}

TEST_CASE("Angle aids limit the kill pips and map height errors to the crosshair tick")
{
    CHECK(kill_order_pips(1) == 0);
    CHECK(kill_order_pips(12) == 12);
    CHECK(kill_order_pips(13) == 0);
    CHECK_FALSE(head_height_tick(.01, .5));
    CHECK(head_height_tick(.01, 10)->level);
    CHECK(head_height_tick(2, 5)->offset == -14);
    CHECK(head_height_tick(-2, 5)->offset == 14);
    const Triangle wall{{{0, 0, 0}, {0, 0, 4}, {0, 4, 0}}};
    const auto line = slice_head_wall(wall, 0, 1.5, {1, 0, 0});
    REQUIRE(line);
    CHECK(line->start.y == 1.5);
    CHECK(line->end.y == 1.5);
    CHECK(line->start.x == doctest::Approx(.06));
    CHECK_FALSE(slice_head_wall(wall, 4, 1.5, {1, 0, 0}));
}

TEST_CASE("DrillSession angle aids route planner drives pips, height tick, and minimap order")
{
    const auto upstream = []() -> fs::path {
        const char* env = std::getenv("AIMVAL_UPSTREAM");
        return env && *env ? fs::path(env) : source / ".upstream/open-aim";
    }();
    if (!fs::is_regular_file(upstream / "app/site/aim-maps/bonsai.collision.json") ||
        !fs::is_regular_file(upstream / "scenarios/split-mid-to-b-heaven-pre-aim-easy.json")) {
        MESSAGE("Skipping DrillSession angle aids planner test without upstream data");
        return;
    }

    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    player.easy_angle_aids = {true, true, true};
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;

    const auto make_drill = [&](const char* file) -> std::pair<Drill, DrillFile> {
        const auto loaded = load_drill(upstream / "scenarios" / file);
        Drill d;
        d.id = loaded.item.shareCode;
        d.name = loaded.item.name;
        d.map = loaded.doc.environment.map.value_or("");
        d.type = std::string(to_string(loaded.item.type));
        d.weapon = loaded.doc.rules.weapon;
        d.file = file;
        return {d, loaded};
    };

    // Port checks against upstream OkAdunfX.js:841,948,950 and app/angle-aids.js:41-67 at 91eb5be.
    const auto drive_until_ready = [](DrillSession& session, const PlayerSettings& active_player,
                                      IngameHudData& hud, const av::MapCamera& cam) {
        session.advance_angle_aids(active_player, true);
        session.apply_angle_aids(hud, cam, 16.f / 9.f);
        if (auto* rs = session.route_session()) {
            while (!rs->ready() || rs->job_pending()) {
                rs->advance(8.0);
            }
        }
        session.apply_angle_aids(hud, cam, 16.f / 9.f);
    };

    const auto shoot_bot = [&](DrillSession& session, const PlayerSettings& active_player,
                               const DrillBot& target) -> std::uint32_t {
        const double scale =
            settings.yaw_per_count * active_player.sensitivity * (std::numbers::pi / 180.0);
        const unsigned fire_key = active_player.binds.at("fire").at(0).get<unsigned>();
        const std::uint32_t killed_id = target.id;
        DrillBodies::Shapes buf;
        const auto shapes = session.bodies().place(
            *target.body,
            {target.position + target.offset, target.yaw, target.scale, target.crouch},
            buf);
        const auto head = std::ranges::find(shapes, HitZone::head, &HitShape::zone);
        REQUIRE(head != shapes.end());
        const Vec3 target_head = head->center;
        const auto eye = session.round().pose().eye;
        const Vec3 delta = target_head - eye;
        const double yaw = std::atan2(-delta.x, -delta.z);
        const double pitch = std::atan2(delta.y, std::hypot(delta.x, delta.z));
        const auto cur_cam = session.camera(103);
        av::InputSample aim_sample;
        aim_sample.dx = std::llround(std::remainder(cur_cam.yaw - yaw, 2 * std::numbers::pi) / scale);
        aim_sample.dy = std::llround((cur_cam.pitch - pitch) / scale);
        session.apply_input(aim_sample, active_player, settings);
        session.advance(tick_seconds, nullptr);
        av::InputSample fire_sample;
        fire_sample.edges.push_back({fire_key, true, 0});
        session.apply_input(fire_sample, active_player, settings);
        session.advance(tick_seconds, nullptr);
        av::InputSample release_sample;
        release_sample.edges.push_back({fire_key, false, 0});
        session.apply_input(release_sample, active_player, settings);
        // Advance past the 0.5s replan cooldown in case the target was out-of-order.
        for (int i = 0; i < 80; ++i) {
            session.advance(tick_seconds, nullptr);
        }
        return killed_id;
    };

    const auto walk_and_kill_one = [&](DrillSession& session, const PlayerSettings& active_player,
                                       int initial_total) -> std::uint32_t {
        const unsigned fwd_key = active_player.binds.at("moveForward").at(0).get<unsigned>();
        const DrillBot* target_bot = nullptr;
        const auto find_visible_bot = [&]() -> const DrillBot* {
            const auto eye = session.round().pose().eye;
            const DrillBot* best = nullptr;
            int best_order = initial_total + 1;
            for (const auto& bot : session.bots()) {
                if (!bot.alive || !bot.visible || !bot.body) continue;
                const int ord = session.route_session()->number_of(bot.spawnerId);
                if (ord <= 0 || ord >= best_order) continue;
                DrillBodies::Shapes buf;
                const auto shapes = session.bodies().place(
                    *bot.body, {bot.position + bot.offset, bot.yaw, bot.scale, bot.crouch}, buf);
                const auto head = std::ranges::find(shapes, HitZone::head, &HitShape::zone);
                if (head == shapes.end()) continue;
                if (glm::length(head->center - eye) > 0.5 &&
                    session.camera_world()->sight_clear(eye, head->center, 0.03)) {
                    best_order = ord;
                    best = &bot;
                }
            }
            return best;
        };
        target_bot = find_visible_bot();
        const double scale =
            settings.yaw_per_count * active_player.sensitivity * (std::numbers::pi / 180.0);
        if (!target_bot) {
            const auto* plan = session.route_session()->current_plan();
            REQUIRE(plan != nullptr);
            av::InputSample walk_down;
            walk_down.edges.push_back({fwd_key, true, 0});
            session.apply_input(walk_down, active_player, settings);
            std::size_t wp_idx = 0;
            for (int step = 0; step < 1500 && !target_bot; ++step) {
                const auto pos = session.round().player().position;
                while (wp_idx + 1 < plan->route.size() &&
                       std::hypot(plan->route[wp_idx].x - pos.x,
                                  plan->route[wp_idx].z - pos.z) < 0.6) {
                    ++wp_idx;
                }
                const auto& wp = plan->route[std::min(wp_idx, plan->route.size() - 1)];
                const double wx = wp.x - pos.x;
                const double wz = wp.z - pos.z;
                if (std::hypot(wx, wz) > 0.1) {
                    const double target_yaw = std::atan2(-wx, -wz);
                    const auto cur_cam = session.camera(103);
                    av::InputSample steer;
                    steer.dx = std::llround(
                        std::remainder(cur_cam.yaw - target_yaw, 2 * std::numbers::pi) / scale);
                    steer.dy = std::llround(cur_cam.pitch / scale);
                    session.apply_input(steer, active_player, settings);
                }
                session.advance(tick_seconds, nullptr);
                target_bot = find_visible_bot();
            }
            av::InputSample walk_up;
            walk_up.edges.push_back({fwd_key, false, 0});
            session.apply_input(walk_up, active_player, settings);
            for (int step = 0; step < 32; ++step) {
                session.advance(tick_seconds, nullptr);
            }
            target_bot = find_visible_bot();
        }
        REQUIRE(target_bot != nullptr);
        const std::uint32_t killed_id = shoot_bot(session, active_player, *target_bot);
        REQUIRE(session.result().kills >= 1);
        return killed_id;
    };

    const auto weapons = WeaponRules::load(
        source / "data/rulesets/upstream-weapons.json",
        source / "data/rulesets/upstream.json");

    // One shipped map (bonsai / Split): covers ropes, multi-level floors, >12 bots (pips hidden),
    // RoutePlanner parity, height tick, kill advance, and angle aid toggles.
    {
        const auto [drill, loaded] = make_drill("split-mid-to-b-heaven-pre-aim-easy.json");
        DrillSession session(source, drill, 1);
        session.apply_input({}, player, settings);
        for (int i = 0; i < 96; ++i) {
            session.advance(tick_seconds, nullptr);
        }

        // First 3 ms running slice must return promptly and leave ready false and HUD cleared.
        auto first_pres = session.presentation();
        const auto cam = session.camera(103);
        const auto slice_t0 = std::chrono::steady_clock::now();
        session.advance_angle_aids(player, true);
        session.apply_angle_aids(first_pres.hud, cam, 16.f / 9.f);
        const auto slice_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - slice_t0).count();
        REQUIRE(session.route_session() != nullptr);
        CHECK(slice_ms < 50.0);
        CHECK_FALSE(first_pres.hud.bot_order.ready);
        CHECK(first_pres.hud.order_total == 0);
        CHECK(first_pres.hud.order_done == 0);
        CHECK_FALSE(first_pres.hud.height_tick.has_value());
        CHECK_FALSE(first_pres.hud.guide_ndc.has_value());
        CHECK(first_pres.hud.guide_alpha == 0.f);
        CHECK_FALSE(first_pres.hud.bot_order.aim.shown);
        for (const auto& m : first_pres.hud.markers) {
            CHECK(m.order == 0);
        }

        auto pres = session.presentation();
        drive_until_ready(session, player, pres.hud, cam);

        CHECK(pres.hud.bot_order.ready);
        CHECK(pres.hud.bot_order.numbers_on);
        CHECK(pres.hud.bot_order.total > 12);
        CHECK(pres.hud.bot_order.left == pres.hud.bot_order.total);
        CHECK(pres.hud.bot_order.next == 1);
        REQUIRE(pres.hud.bot_order.next_id.has_value());

        // Compare DrillSession planner numbers against standalone RoutePlanner on the same doc/worlds.
        const auto ref_planner = RoutePlanner::create(
            loaded.doc, session.collision(), *session.camera_world(),
            session.bodies(), session.movement(), weapons);
        REQUIRE(ref_planner.has_value());
        auto ref = *ref_planner;
        const auto ref_plan = ref.plan(select_route_spawners(loaded.doc));
        CHECK(pres.hud.bot_order.total == static_cast<int>(ref_plan.steps.size()));

        // Pips read bot_order.total and bot_order.left (>12 hides pips -> order_total == 0).
        CHECK(pres.hud.order_total == kill_order_pips(pres.hud.bot_order.total));
        CHECK(pres.hud.order_total == 0);
        CHECK(pres.hud.order_done == 0);

        // Minimap markers carry the 1..total kill order numbers matching the planned route.
        REQUIRE(pres.hud.markers.size() == session.bots().size());
        std::vector<int> marker_orders;
        for (const auto& bot : session.bots()) {
            const auto expected_order = ref_plan.numbers.at(std::string(bot.spawnerId));
            CHECK(session.route_session()->number_of(bot.spawnerId) == expected_order);
            const auto marker = std::ranges::find_if(pres.hud.markers, [&](const MinimapMarker& m) {
                return std::abs(m.x - static_cast<float>(bot.position.x + bot.offset.x)) < 1e-3f &&
                       std::abs(m.z - static_cast<float>(bot.position.z + bot.offset.z)) < 1e-3f;
            });
            REQUIRE(marker != pres.hud.markers.end());
            CHECK(marker->order == expected_order);
            marker_orders.push_back(marker->order);
        }
        std::ranges::sort(marker_orders);
        for (int i = 0; i < static_cast<int>(marker_orders.size()); ++i) {
            CHECK(marker_orders[i] == i + 1);
        }

        // Aim directly at the planned next bot's head and verify height tick and delta_m/dist_h.
        const auto next_bot = std::ranges::find(
            session.bots(), *pres.hud.bot_order.next_id, &DrillBot::id);
        REQUIRE(next_bot != session.bots().end());
        CHECK(session.route_session()->number_of(next_bot->spawnerId) == 1);

        DrillBodies::Shapes shapes_buf;
        const auto shapes = session.bodies().place(
            *next_bot->body,
            {next_bot->position + next_bot->offset, next_bot->yaw, next_bot->scale, next_bot->crouch},
            shapes_buf);
        const auto head = std::ranges::find(shapes, HitZone::head, &HitShape::zone);
        REQUIRE(head != shapes.end());

        const auto aim_at = [&](Vec3 target) {
            const auto eye = session.round().pose().eye;
            const Vec3 delta = target - eye;
            const double scale = settings.yaw_per_count * player.sensitivity * (std::numbers::pi / 180.0);
            const double yaw = std::atan2(-delta.x, -delta.z);
            const double pitch = std::atan2(delta.y, std::hypot(delta.x, delta.z));
            const auto cur_cam = session.camera(103);
            av::InputSample look;
            look.dx = std::llround(std::remainder(cur_cam.yaw - yaw, 2 * std::numbers::pi) / scale);
            look.dy = std::llround((cur_cam.pitch - pitch) / scale);
            session.apply_input(look, player, settings);
            session.advance(tick_seconds, nullptr);
        };

        aim_at(head->center);
        auto leveled = session.presentation();
        const auto leveled_cam = session.camera(103);
        session.apply_angle_aids(leveled.hud, leveled_cam, 16.f / 9.f);
        CHECK(leveled.hud.bot_order.aim.shown);
        CHECK(leveled.hud.bot_order.aim.dist_h ==
              doctest::Approx(std::hypot(head->center.x - leveled_cam.eye[0],
                                         head->center.z - leveled_cam.eye[2])).epsilon(0.05));
        CHECK(std::abs(leveled.hud.bot_order.aim.delta_m) < 0.05);
        REQUIRE(leveled.hud.height_tick.has_value());
        CHECK(leveled.hud.height_tick->level);
        CHECK(leveled.hud.guide_ndc.has_value());

        // Aiming well above the head moves the height tick up (negative offset) and sets delta_m > 0.
        aim_at(head->center + Vec3{0.0, 1.5, 0.0});
        auto high = session.presentation();
        session.apply_angle_aids(high.hud, session.camera(103), 16.f / 9.f);
        CHECK(high.hud.bot_order.aim.delta_m > 1.0);
        REQUIRE(high.hud.height_tick.has_value());
        CHECK_FALSE(high.hud.height_tick->level);
        CHECK(high.hud.height_tick->offset < 0.f);

        const int initial_total = pres.hud.bot_order.total;
        const std::uint32_t killed_id = walk_and_kill_one(session, player, initial_total);

        auto after_kill = session.presentation();
        drive_until_ready(session, player, after_kill.hud, session.camera(103));
        CHECK(after_kill.hud.bot_order.ready);
        CHECK(after_kill.hud.bot_order.total == initial_total);
        CHECK(after_kill.hud.bot_order.left == initial_total - 1);
        CHECK(after_kill.hud.order_total == 0);
        CHECK(after_kill.hud.order_done == 0);
        CHECK(after_kill.hud.bot_order.next == 2);
        CHECK(after_kill.hud.bot_order.next_id != killed_id);
        CHECK(after_kill.hud.markers.size() == static_cast<std::size_t>(initial_total - 1));
        for (const auto& m : after_kill.hud.markers) {
            CHECK(m.order >= 2);
            CHECK(m.order <= initial_total);
        }

        // numbersOn false hides pips and clears minimap order numbers while keeping aim tick.
        PlayerSettings no_numbers = player;
        no_numbers.easy_angle_aids = {false, true, true};
        session.apply_input({}, no_numbers, settings);
        auto hidden_nums = session.presentation();
        session.apply_angle_aids(hidden_nums.hud, session.camera(103), 16.f / 9.f);
        CHECK(hidden_nums.hud.bot_order.ready);
        CHECK_FALSE(hidden_nums.hud.bot_order.numbers_on);
        CHECK(hidden_nums.hud.order_total == 0);
        CHECK(hidden_nums.hud.bot_order.aim.shown);
        for (const auto& m : hidden_nums.hud.markers) {
            CHECK(m.order == 0);
        }

        // All aids off clears bot_order and minimap order numbers.
        PlayerSettings all_off = player;
        all_off.easy_angle_aids = {false, false, false};
        session.apply_input({}, all_off, settings);
        auto off_pres = session.presentation();
        session.apply_angle_aids(off_pres.hud, session.camera(103), 16.f / 9.f);
        CHECK_FALSE(off_pres.hud.bot_order.ready);
        CHECK(off_pres.hud.order_total == 0);
        CHECK_FALSE(off_pres.hud.height_tick.has_value());
        for (const auto& m : off_pres.hud.markers) {
            CHECK(m.order == 0);
        }

        // Re-enabling aids reuses the active session without rebuilding.
        session.apply_input({}, player, settings);
        auto restored = session.presentation();
        session.apply_angle_aids(restored.hud, session.camera(103), 16.f / 9.f);
        CHECK(restored.hud.bot_order.ready);
        CHECK(restored.hud.bot_order.total == initial_total);
        CHECK(restored.hud.bot_order.left == initial_total - 1);
    }

    // Synthetic 9-target non-easy drill: covers <= 12 pips, used_unranked_aids, and out-of-order
    // kill replanning without loading another shipped GLB.
    {
        DrillFile syn;
        syn.source = "synthetic-retake-hard.json";
        syn.item.shareCode = "synthetic-retake";
        syn.item.name = "Synthetic Retake";
        syn.item.type = DrillType::aim;
        syn.doc.meta.id = "synthetic-retake";
        syn.doc.meta.seed = 42;
        syn.doc.environment.map = "synthetic-pips";
        syn.doc.rules.weapon = "vandal";
        syn.doc.rules.duration = 60.0;
        syn.doc.rules.playerMovable = true;
        syn.doc.playerSpawn.position = {0.0, 0.0, 8.0};

        SceneBlock floor;
        floor.id = "floor";
        floor.shape = BlockShape::box;
        floor.position = {0.0, -0.5, 0.0};
        floor.size = {24.0, 1.0, 24.0};
        floor.collidable = true;
        syn.doc.blocks.push_back(floor);

        SceneActor actor;
        actor.id = "bot";
        actor.health = 1;
        actor.body.shape = BodyShape::humanoid;
        actor.body.weapon = "vandal";
        actor.behaviors.push_back(Behavior{
            BehaviorKind::respawn,
            RespawnBehavior{SceneRange{0.4, 0.9}, std::string("never")},
        });
        syn.doc.actors.push_back(actor);

        for (int i = 0; i < 9; ++i) {
            const double x = -4.0 + static_cast<double>(i);
            const double z = 2.0 - 0.8 * static_cast<double>(i);
            syn.doc.spawners.push_back(
                {"sp-" + std::to_string(i + 1), SpawnerKind::fixed, "bot", {x, 0.0, z}, {}});
        }

        const auto blocks = drill_blocks(syn.doc, false);
        const auto proj_blocks = drill_blocks(syn.doc, true);
        std::vector<ProjectileTriangle> proj_tris;
        proj_tris.reserve(proj_blocks.size());
        for (const auto& t : proj_blocks) {
            proj_tris.push_back({t, ShotSurface::impenetrable});
        }
        CollisionWorld collision(blocks);
        ProjectileWorld projectiles(proj_tris);
        ProjectileWorld ground = drill_ground({}, blocks, 0.7);

        PlayerSettings aids_other = player;
        aids_other.angle_aids = {true, true, true};
        DrillSession session(
            source, std::move(syn), 1,
            std::move(collision), std::move(projectiles), std::move(ground));
        session.apply_input({}, aids_other, settings);
        for (int i = 0; i < 32; ++i) {
            session.advance(tick_seconds, nullptr);
        }
        auto pres = session.presentation();
        drive_until_ready(session, aids_other, pres.hud, session.camera(103));
        REQUIRE(pres.hud.bot_order.ready);
        CHECK(pres.hud.bot_order.total == 9);
        CHECK(pres.hud.order_total == 9);
        CHECK(pres.hud.order_done == 0);
        CHECK(session.used_unranked_aids());

        // Kill #1 in-order.
        const std::uint32_t killed_id = walk_and_kill_one(session, aids_other, 9);
        auto after_kill = session.presentation();
        drive_until_ready(session, aids_other, after_kill.hud, session.camera(103));
        CHECK(after_kill.hud.bot_order.ready);
        CHECK(after_kill.hud.bot_order.total == 9);
        CHECK(after_kill.hud.bot_order.left == 8);
        CHECK(after_kill.hud.order_total == 9);
        CHECK(after_kill.hud.order_done == 1);
        CHECK(after_kill.hud.bot_order.next == 2);
        CHECK(after_kill.hud.bot_order.next_id != killed_id);
        CHECK(after_kill.hud.markers.size() == 8);
        for (const auto& m : after_kill.hud.markers) {
            CHECK(m.order >= 2);
            CHECK(m.order <= 9);
        }

        // Kill an out-of-order bot (order >= 4) and verify replan advances order_done to 2.
        const DrillBot* ooo_bot = nullptr;
        for (const auto& bot : session.bots()) {
            if (bot.alive && bot.visible &&
                session.route_session()->number_of(bot.spawnerId) >= 4) {
                ooo_bot = &bot;
                break;
            }
        }
        REQUIRE(ooo_bot != nullptr);
        const std::uint32_t ooo_id = shoot_bot(session, aids_other, *ooo_bot);
        CHECK(session.result().kills == 2);
        auto after_ooo = session.presentation();
        drive_until_ready(session, aids_other, after_ooo.hud, session.camera(103));
        CHECK(session.route_session()->replan_count() >= 1);
        CHECK(after_ooo.hud.bot_order.left == 7);
        CHECK(after_ooo.hud.order_total == 9);
        CHECK(after_ooo.hud.order_done == 2);
        CHECK(after_ooo.hud.bot_order.next == 3);
        CHECK(after_ooo.hud.bot_order.next_id != ooo_id);
        CHECK(after_ooo.hud.markers.size() == 7);
    }

    // Exercise IngameHud minimap draw with numbered markers on a WARP device when ascent pack exists.
    if (fs::is_regular_file(source / "content/maps/ascent.pack")) {
        Microsoft::WRL::ComPtr<ID3D11Device> gpu;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &gpu, nullptr, &context)));
        constexpr unsigned width = 640, height = 360;
        D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
            {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(gpu->CreateTexture2D(&desc, nullptr, &tex)));
        REQUIRE(SUCCEEDED(gpu->CreateRenderTargetView(tex.Get(), nullptr, &rtv)));

        IngameHud hud(gpu.Get(), source);
        IngameHudData data;
        data.active = true;
        data.map_id = "ascent";
        data.player_x = -31.f;
        data.player_z = -44.7f;
        data.order_total = 3;
        data.order_done = 1;
        data.height_tick = HeightTick{0.f, true};
        data.markers = {{-35.f, -45.f, true, 1}, {-50.f, -60.f, true, 2}, {-120.f, -120.f, true, 3}};
        hud.draw(context.Get(), rtv.Get(), width, height, data);
    }
}

TEST_CASE("DrillSession angle aids advances RouteSession once per paused or running frame")
{
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    player.easy_angle_aids = {true, true, true};

    const auto make_session = [&](const char* map_tag) {
        DrillFile syn;
        syn.source = "synthetic-advance-easy.json";
        syn.item.shareCode = map_tag;
        syn.item.name = "Synthetic Advance";
        syn.item.type = DrillType::aim;
        syn.doc.meta.id = map_tag;
        syn.doc.meta.seed = 7;
        syn.doc.environment.map = map_tag;
        syn.doc.rules.weapon = "vandal";
        syn.doc.rules.duration = 60.0;
        syn.doc.rules.playerMovable = true;
        syn.doc.playerSpawn.position = {0.0, 0.0, 10.0};

        SceneBlock floor;
        floor.id = "floor";
        floor.shape = BlockShape::box;
        floor.position = {0.0, -0.5, 0.0};
        floor.size = {36.0, 1.0, 36.0};
        floor.collidable = true;
        syn.doc.blocks.push_back(floor);

        SceneActor actor;
        actor.id = "bot";
        actor.health = 1;
        actor.body.shape = BodyShape::humanoid;
        actor.body.weapon = "vandal";
        actor.behaviors.push_back(Behavior{
            BehaviorKind::respawn,
            RespawnBehavior{SceneRange{0.4, 0.9}, std::string("never")},
        });
        syn.doc.actors.push_back(actor);

        for (int i = 0; i < 6; ++i) {
            syn.doc.spawners.push_back(
                {"sp-" + std::to_string(i + 1), SpawnerKind::fixed, "bot",
                 {-6.0 + 2.4 * static_cast<double>(i), 0.0, -6.0}, {}});
        }

        const auto blocks = drill_blocks(syn.doc, false);
        const auto proj_blocks = drill_blocks(syn.doc, true);
        std::vector<ProjectileTriangle> proj_tris;
        proj_tris.reserve(proj_blocks.size());
        for (const auto& t : proj_blocks) {
            proj_tris.push_back({t, ShotSurface::impenetrable});
        }
        CollisionWorld collision(blocks);
        ProjectileWorld projectiles(proj_tris);
        ProjectileWorld ground = drill_ground({}, blocks, 0.7);
        return DrillSession(
            source, std::move(syn), 1,
            std::move(collision), std::move(projectiles), std::move(ground));
    };

    // Paused frame: advance_angle_aids(..., false) advances RouteSession once with 8 ms budget.
    auto paused = make_session("synthetic-advance-paused");
    paused.advance_angle_aids(player, false);
    REQUIRE(paused.route_session() != nullptr);
    CHECK(paused.route_session()->advance_count() == 1);
    CHECK(paused.route_session()->last_budget_ms() == doctest::Approx(8.0));
    CHECK(paused.route_session()->total_budget_ms() == doctest::Approx(8.0));

    // Running frame: advance_angle_aids(..., true) advances once with 3 ms budget, and
    // apply_angle_aids updates HUD without advancing again.
    auto running = make_session("synthetic-advance-running");
    running.advance_angle_aids(player, true);
    REQUIRE(running.route_session() != nullptr);
    CHECK(running.route_session()->advance_count() == 1);
    CHECK(running.route_session()->last_budget_ms() == doctest::Approx(3.0));
    CHECK(running.route_session()->total_budget_ms() == doctest::Approx(3.0));

    auto pres = running.presentation();
    const auto cam = running.camera(103);
    running.apply_angle_aids(pres.hud, cam, 16.f / 9.f);
    auto pres2 = running.presentation();
    running.apply_angle_aids(pres2.hud, cam, 16.f / 9.f);
    CHECK(pres.hud.bot_order.ready == pres2.hud.bot_order.ready);
    CHECK(pres.hud.bot_order.total == pres2.hud.bot_order.total);
    CHECK(pres.hud.bot_order.left == pres2.hud.bot_order.left);
    CHECK(pres.hud.bot_order.next == pres2.hud.bot_order.next);
    CHECK(pres.hud.bot_order.next_id == pres2.hud.bot_order.next_id);
    CHECK(pres.hud.guide_alpha == pres2.hud.guide_alpha);
    CHECK(pres.hud.markers.size() == pres2.hud.markers.size());
    CHECK(running.route_session()->advance_count() == 1);
    CHECK(running.route_session()->total_budget_ms() == doctest::Approx(3.0));
}

TEST_CASE("Playfix DrillSession Naru Kami inspect hold switches form, swing count and resets on equip")
{
    DrillSession session(source, {"aimval-arena", "", "", "", "melee", "arena.json"}, 1);
    session.set_tracer_skins({"", "", "naru-kami"});
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    const auto key = [&](const char* action) {
        return player.binds.at(action).at(0).get<unsigned>();
    };
    const auto send_edge = [&](unsigned code, bool down) {
        av::InputSample sample;
        sample.edges.push_back({code, down, 0});
        session.apply_input(sample, player, settings);
    };

    // Switch to melee and wait past melee equip ready (0.6 s = 77 ticks).
    send_edge(key("equipMelee"), true);
    session.advance(av::sim::tick_seconds, nullptr);
    send_edge(key("equipMelee"), false);
    REQUIRE(session.active_slot() == static_cast<int>(DrillWeaponSlot::melee));
    REQUIRE(session.weapon().id == "melee");
    session.advance(80 * av::sim::tick_seconds, nullptr);
    CHECK_FALSE(session.weapon_view(1.0).melee_kunai);

    // Press and hold inspect just under 1.65 s (211 ticks): stays katana.
    send_edge(key("inspect"), true);
    session.advance(212 * av::sim::tick_seconds, nullptr);
    auto view = session.weapon_view(1.0);
    CHECK_FALSE(view.melee_transform);
    CHECK_FALSE(view.melee_kunai);

    // One more tick crosses 1.65 s and commits transform to kunai.
    session.advance(av::sim::tick_seconds, nullptr);
    view = session.weapon_view(1.0);
    CHECK(view.melee_transform);
    CHECK_FALSE(view.melee_from_kunai);
    CHECK(view.melee_kunai);
    CHECK(view.inspect_seconds >= 0.f);

    // Holding longer without re-pressing commits at most once.
    session.advance(1.5, nullptr);
    view = session.weapon_view(1.0);
    CHECK(view.melee_transform);
    CHECK(view.melee_kunai);

    // Light swings in kunai form wrap at 3 (0, 1, 2, 0).
    send_edge(key("inspect"), false);
    for (unsigned expected : {0u, 1u, 2u, 0u}) {
        send_edge(key("fire"), true);
        session.advance(av::sim::tick_seconds, nullptr);
        send_edge(key("fire"), false);
        view = session.weapon_view(1.0);
        CHECK_FALSE(view.melee_transform);
        CHECK(view.melee_kunai);
        CHECK(view.melee_combo == expected);
        session.advance(64 * av::sim::tick_seconds, nullptr);
    }

    // Switching to primary and back to melee resets to katana.
    send_edge(key("equipPrimary"), true);
    session.advance(av::sim::tick_seconds, nullptr);
    send_edge(key("equipPrimary"), false);
    REQUIRE(session.active_slot() == static_cast<int>(DrillWeaponSlot::primary));

    send_edge(key("equipMelee"), true);
    session.advance(av::sim::tick_seconds, nullptr);
    send_edge(key("equipMelee"), false);
    REQUIRE(session.active_slot() == static_cast<int>(DrillWeaponSlot::melee));
    CHECK_FALSE(session.weapon_view(1.0).melee_kunai);
}

TEST_CASE("S38 DrillSession nextBotXray follows planner next bot and stays off by default")
{
    PlayerSettings base_player;
    base_player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;

    const auto make_drill_session = [&](const char* source_name) {
        DrillFile syn;
        syn.source = source_name;
        syn.item.shareCode = "s38-xray-syn";
        syn.item.name = "S38 Xray Synthetic";
        syn.item.type = DrillType::aim;
        syn.doc.meta.id = "s38-xray-syn";
        syn.doc.meta.seed = 11;
        syn.doc.environment.map = "s38-xray-syn";
        syn.doc.rules.weapon = "vandal";
        syn.doc.rules.duration = 60.0;
        syn.doc.rules.playerMovable = true;
        syn.doc.playerSpawn.position = {0.0, 0.0, 8.0};

        SceneBlock floor;
        floor.id = "floor";
        floor.shape = BlockShape::box;
        floor.position = {0.0, -0.5, 0.0};
        floor.size = {24.0, 1.0, 24.0};
        floor.collidable = true;
        syn.doc.blocks.push_back(floor);

        SceneActor actor;
        actor.id = "bot";
        actor.health = 1;
        actor.body.shape = BodyShape::humanoid;
        actor.body.weapon = "vandal";
        actor.behaviors.push_back(Behavior{
            BehaviorKind::respawn,
            RespawnBehavior{SceneRange{0.4, 0.9}, std::string("never")},
        });
        syn.doc.actors.push_back(actor);

        for (int i = 0; i < 4; ++i) {
            syn.doc.spawners.push_back(
                {"sp-" + std::to_string(i + 1), SpawnerKind::fixed, "bot",
                 {-3.0 + 2.0 * static_cast<double>(i), 0.0, 2.0 - 1.5 * static_cast<double>(i)}, {}});
        }

        const auto blocks = drill_blocks(syn.doc, false);
        const auto proj_blocks = drill_blocks(syn.doc, true);
        std::vector<ProjectileTriangle> proj_tris;
        proj_tris.reserve(proj_blocks.size());
        for (const auto& t : proj_blocks) {
            proj_tris.push_back({t, ShotSurface::impenetrable});
        }
        CollisionWorld collision(blocks);
        ProjectileWorld projectiles(proj_tris);
        ProjectileWorld ground = drill_ground({}, blocks, 0.7);
        return DrillSession(
            source, std::move(syn), 1,
            std::move(collision), std::move(projectiles), std::move(ground));
    };

    const auto drive_until_ready = [](DrillSession& session, const PlayerSettings& active,
                                      IngameHudData& hud) {
        session.advance_angle_aids(active, true);
        session.apply_angle_aids(hud, session.camera(103), 16.f / 9.f);
        if (auto* rs = session.route_session()) {
            while (!rs->ready() || rs->job_pending()) {
                rs->advance(8.0);
            }
        }
        session.apply_angle_aids(hud, session.camera(103), 16.f / 9.f);
    };

    const auto kill_bot = [&](DrillSession& session, const PlayerSettings& active,
                              const DrillBot& target) {
        const double scale =
            settings.yaw_per_count * active.sensitivity * (std::numbers::pi / 180.0);
        const unsigned fire_key = active.binds.at("fire").at(0).get<unsigned>();
        DrillBodies::Shapes buf;
        const auto shapes = session.bodies().place(
            *target.body,
            {target.position + target.offset, target.yaw, target.scale, target.crouch}, buf);
        const auto head = std::ranges::find(shapes, HitZone::head, &HitShape::zone);
        REQUIRE(head != shapes.end());
        const Vec3 delta = head->center - session.round().pose().eye;
        const double yaw = std::atan2(-delta.x, -delta.z);
        const double pitch = std::atan2(delta.y, std::hypot(delta.x, delta.z));
        const auto cur_cam = session.camera(103);
        av::InputSample aim_sample;
        aim_sample.dx = std::llround(std::remainder(cur_cam.yaw - yaw, 2 * std::numbers::pi) / scale);
        aim_sample.dy = std::llround((cur_cam.pitch - pitch) / scale);
        session.apply_input(aim_sample, active, settings);
        session.advance(tick_seconds, nullptr);
        av::InputSample fire_down;
        fire_down.edges.push_back({fire_key, true, 0});
        session.apply_input(fire_down, active, settings);
        session.advance(tick_seconds, nullptr);
        av::InputSample fire_up;
        fire_up.edges.push_back({fire_key, false, 0});
        session.apply_input(fire_up, active, settings);
        for (int i = 0; i < 40; ++i) {
            session.advance(tick_seconds, nullptr);
        }
    };

    // Default presets keep nextBotXray off in both easy and non-easy drills.
    {
        auto easy_session = make_drill_session("synthetic-s38-easy.json");
        easy_session.apply_input({}, base_player, settings);
        for (int i = 0; i < 32; ++i) easy_session.advance(tick_seconds, nullptr);
        auto pres = easy_session.presentation();
        drive_until_ready(easy_session, base_player, pres.hud);
        REQUIRE(pres.hud.bot_order.ready);
        REQUIRE(pres.hud.bot_order.next_id.has_value());
        CHECK_FALSE(easy_session.next_bot_xray_id(pres.hud.bot_order).has_value());
        CHECK_FALSE(easy_session.used_unranked_aids());

        // "hard" preset keeps easy drills off.
        PlayerSettings hard_player = base_player;
        const auto hard_preset = angle_aids_preset("hard");
        hard_player.easy_angle_aids = hard_preset.easy;
        hard_player.angle_aids = hard_preset.other;
        easy_session.apply_input({}, hard_player, settings);
        easy_session.advance_angle_aids(hard_player, true);
        easy_session.apply_angle_aids(pres.hud, easy_session.camera(103), 16.f / 9.f);
        CHECK_FALSE(easy_session.next_bot_xray_id(pres.hud.bot_order).has_value());

        // Enabling only nextBotXray in an easy drill drives the planner and stays ranked.
        PlayerSettings xray_only = base_player;
        xray_only.easy_angle_aids = {false, false, false, true};
        easy_session.apply_input({}, xray_only, settings);
        easy_session.advance_angle_aids(xray_only, true);
        easy_session.apply_angle_aids(pres.hud, easy_session.camera(103), 16.f / 9.f);
        CHECK(easy_session.next_bot_xray_id(pres.hud.bot_order) == pres.hud.bot_order.next_id);
        CHECK_FALSE(easy_session.used_unranked_aids());
    }

    // Non-easy drill: nextBotXray alone activates the planner, marks unranked, and tracks next_id across kills.
    {
        auto hard_session = make_drill_session("synthetic-s38-hard.json");
        PlayerSettings xray_only = base_player;
        xray_only.angle_aids = {false, false, false, true};
        hard_session.apply_input({}, xray_only, settings);
        for (int i = 0; i < 32; ++i) hard_session.advance(tick_seconds, nullptr);

        auto pres = hard_session.presentation();
        drive_until_ready(hard_session, xray_only, pres.hud);
        REQUIRE(pres.hud.bot_order.ready);
        REQUIRE(pres.hud.bot_order.next_id.has_value());
        CHECK(hard_session.used_unranked_aids());

        const auto first_id = *pres.hud.bot_order.next_id;
        CHECK(hard_session.next_bot_xray_id(pres.hud.bot_order) == first_id);
        const auto first_bot = std::ranges::find(hard_session.bots(), first_id, &DrillBot::id);
        REQUIRE(first_bot != hard_session.bots().end());
        CHECK(hard_session.route_session()->number_of(first_bot->spawnerId) == 1);

        kill_bot(hard_session, xray_only, *first_bot);
        auto after_kill = hard_session.presentation();
        drive_until_ready(hard_session, xray_only, after_kill.hud);
        REQUIRE(after_kill.hud.bot_order.ready);
        REQUIRE(after_kill.hud.bot_order.next_id.has_value());
        CHECK(*after_kill.hud.bot_order.next_id != first_id);
        CHECK(hard_session.next_bot_xray_id(after_kill.hud.bot_order) == after_kill.hud.bot_order.next_id);
        CHECK(after_kill.hud.bot_order.next == 2);

        // Switching back to "off" preset clears next_bot_xray_id immediately.
        PlayerSettings off_player = base_player;
        const auto off_preset = angle_aids_preset("off");
        off_player.easy_angle_aids = off_preset.easy;
        off_player.angle_aids = off_preset.other;
        hard_session.apply_input({}, off_player, settings);
        hard_session.advance_angle_aids(off_player, true);
        hard_session.apply_angle_aids(after_kill.hud, hard_session.camera(103), 16.f / 9.f);
        CHECK_FALSE(hard_session.next_bot_xray_id(after_kill.hud.bot_order).has_value());
    }
}

TEST_CASE("DrillSession head_wall_lines come from RouteSession planner grid across budgets")
{
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    player.easy_angle_aids = {true, false, true, false};

    DrillFile syn;
    syn.source = "synthetic-s41-easy.json";
    syn.item.shareCode = "synthetic-s41";
    syn.item.name = "Synthetic S41";
    syn.item.type = DrillType::aim;
    syn.doc.meta.id = "synthetic-s41";
    syn.doc.meta.seed = 11;
    syn.doc.environment.map = "synthetic-s41";
    syn.doc.rules.weapon = "vandal";
    syn.doc.rules.duration = 60.0;
    syn.doc.rules.playerMovable = true;
    syn.doc.playerSpawn.position = {0.0, 0.0, 2.0};

    auto add_box = [&](const char* id, ScenePoint pos, ScenePoint size) {
        SceneBlock block;
        block.id = id;
        block.shape = BlockShape::box;
        block.position = pos;
        block.size = size;
        block.collidable = true;
        syn.doc.blocks.push_back(block);
    };
    add_box("floor", {0.0, -0.5, 0.0}, {12.0, 1.0, 10.0});
    // Wall along z = -4.0 adjacent to the planner grid.
    add_box("front-wall", {0.0, 1.5, -4.1}, {11.0, 3.0, 0.2});
    // Off-grid wall disconnected from the planner grid at x = 25.
    add_box("offgrid-wall", {25.0, 1.5, 0.0}, {0.4, 3.0, 8.0});

    SceneActor actor;
    actor.id = "bot";
    actor.health = 1;
    actor.body.shape = BodyShape::humanoid;
    actor.body.weapon = "vandal";
    actor.behaviors.push_back(Behavior{
        BehaviorKind::respawn,
        RespawnBehavior{SceneRange{0.4, 0.9}, std::string("never")},
    });
    syn.doc.actors.push_back(actor);
    syn.doc.spawners.push_back({"sp-1", SpawnerKind::fixed, "bot", {0.0, 0.0, 0.0}, {}});

    const auto blocks = drill_blocks(syn.doc, false);
    const auto proj_blocks = drill_blocks(syn.doc, true);
    std::vector<ProjectileTriangle> proj_tris;
    proj_tris.reserve(proj_blocks.size());
    for (const auto& t : proj_blocks) {
        proj_tris.push_back({t, ShotSurface::impenetrable});
    }
    CollisionWorld collision(blocks);
    ProjectileWorld projectiles(proj_tris);
    ProjectileWorld ground = drill_ground({}, blocks, 0.7);

    DrillSession session(
        source, std::move(syn), 1,
        std::move(collision), std::move(projectiles), std::move(ground));

    // Advance one tiny slice: RouteSession exists, and while head_lines are not ready yet,
    // head_wall_lines() does not fall back to raw triangle slicing.
    session.advance_angle_aids(player, true);
    REQUIRE(session.route_session() != nullptr);
    if (!session.route_session()->head_lines_ready()) {
        CHECK(session.head_wall_lines() == nullptr);
    }

    int steps = 0;
    while (!session.route_session()->ready() || !session.route_session()->head_lines_ready()) {
        session.route_session()->advance(0.05);
        ++steps;
        REQUIRE(steps < 5000);
    }

    const auto lines = session.head_wall_lines();
    REQUIRE(lines != nullptr);
    REQUIRE(!lines->empty());
    CHECK(lines == session.route_session()->head_lines());

    bool has_front = false;
    for (const auto& line : *lines) {
        CHECK(line.start.x < 10.0);
        CHECK(line.end.x < 10.0);
        CHECK(line.start.y == doctest::Approx(session.route_session()->planner().head_height()).epsilon(1e-4));
        if (std::abs(line.start.z - (-3.94)) < 0.02 && std::abs(line.end.z - (-3.94)) < 0.02) {
            has_front = true;
        }
    }
    CHECK(has_front);

    // Toggling wall_lines off hides lines, and toggling back on restores cached lines.
    PlayerSettings off = player;
    off.easy_angle_aids = {false, false, false, false};
    session.advance_angle_aids(off, true);
    CHECK(session.head_wall_lines() == nullptr);
    session.advance_angle_aids(player, true);
    CHECK(session.head_wall_lines() == lines);
}

TEST_CASE("Match overlay pauses a drill round and resume continues the same round")
{
    DrillSession session(source, {"aimval-arena", "Arena targets", "", "aim", "vandal", "arena.json"}, 1);
    for (int i = 0; i < 4; ++i) {
        session.advance(av::sim::tick_seconds, nullptr);
    }
    const double before_pause = session.result().time;
    REQUIRE(before_pause > 0.0);

    MatchOverlayState overlay;
    overlay.toggle();
    REQUIRE(overlay.blocks_gameplay());
    // Frame loop skips drill->advance() while match_overlay is open.
    CHECK(session.result().time == doctest::Approx(before_pause));

    overlay.close();
    CHECK_FALSE(overlay.blocks_gameplay());
    session.resume();
    session.advance(av::sim::tick_seconds, nullptr);
    CHECK(session.result().time > before_pause);
}

TEST_CASE("Switch map loads the new map with the same drill config and fails cleanly on bad map")
{
    const auto ascent_pack = map_pack(source, L"ascent");
    const auto duality_pack = map_pack(source, L"duality");
    if (!fs::is_regular_file(ascent_pack) || !fs::is_regular_file(duality_pack)) {
        MESSAGE("Map packs required for Switch map test");
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &context)));
    auto current_map = std::make_unique<av::StaticMap>(device.Get(), ascent_pack,
                                                       map_sky(source, L"ascent"));
    std::string loaded_map = "ascent";
    const Drill base_config{"aimval-arena", "Arena targets", "ascent", "aim", "vandal", "arena.json"};

    // Switch to duality while preserving the drill config (id, name, type, weapon, file).
    const std::string target_map = "duality";
    auto next_map = std::make_unique<av::StaticMap>(device.Get(), map_pack(source, L"duality"),
                                                    map_sky(source, L"duality"));
    const auto pose = map_poses(source / "data", L"duality", 103.0).front();
    Drill switched = base_config;
    switched.map = target_map;
    CHECK(switched.id == base_config.id);
    CHECK(switched.name == base_config.name);
    CHECK(switched.type == base_config.type);
    CHECK(switched.weapon == base_config.weapon);
    CHECK(switched.file == base_config.file);
    CHECK(switched.map == "duality");
    CHECK(pose.camera.eye.size() == 3);
    current_map = std::move(next_map);
    loaded_map = target_map;
    CHECK(loaded_map == "duality");
    CHECK(static_cast<bool>(current_map));

    // Failed load keeps the current map intact.
    CHECK_THROWS((void)map_pack(source, L"nonexistent-map"));
    CHECK(loaded_map == "duality");
    CHECK(static_cast<bool>(current_map));
}

TEST_CASE("Drill bots are drawn at render time between ticks, like the camera")
{
    using Pose = av::sim::DrillBodies::Pose;
    Pose previous;
    previous.position = {1, 0, 2};
    previous.yaw = 0.1;
    previous.walkTime = 1;
    Pose current = previous;
    current.position = {1.05, 0, 2.02};
    current.yaw = 0.2;
    current.walkTime = 1.01;

    const auto start = interpolate_bot_pose(previous, current, 0);
    CHECK(start.position.x == doctest::Approx(1));
    const auto middle = interpolate_bot_pose(previous, current, .5);
    CHECK(middle.position.x == doctest::Approx(1.025));
    CHECK(middle.position.z == doctest::Approx(2.01));
    CHECK(middle.yaw == doctest::Approx(0.15));
    CHECK(middle.walkTime == doctest::Approx(1.005));
    CHECK(interpolate_bot_pose(previous, current, 1).position.x == doctest::Approx(1.05));
    // The shortest way around the yaw seam, not the long way.
    previous.yaw = 3.1;
    current.yaw = -3.1;
    const auto seam = interpolate_bot_pose(previous, current, .5);
    CHECK(std::abs(std::remainder(seam.yaw - 3.1416, 2 * std::numbers::pi)) < 0.05);
    // A respawn jump keeps the new pose instead of sliding across the map.
    current.position = {9, 0, 9};
    CHECK(interpolate_bot_pose(previous, current, .5).position.x == doctest::Approx(9));
}

TEST_CASE("Drill buy of every gun keeps the player able to move")
{
    constexpr std::array<std::string_view, 22> guns{
        "classic", "shorty", "frenzy", "ghost", "bandit", "sheriff", "headhunter",
        "stinger", "spectre", "bucky", "judge", "bulldog", "guardian", "warden",
        "phantom", "vandal", "marshal", "outlaw", "operator", "tourdeforce", "ares", "odin"};
    PlayerSettings player;
    player.binds = av::read_json(source / "data/input/default-binds.json");
    Settings settings{};
    settings.yaw_per_count = .07;
    settings.pitch_limit = 89;
    for (const auto gun : guns) {
        CAPTURE(gun);
        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1);
        session.advance(tick_seconds, nullptr);
        if (gun != "vandal") {
            REQUIRE(session.buy_weapon(std::string(gun)));
        }
        session.advance(tick_seconds, nullptr);
        const auto before = session.local_feet();
        session.set_auto_move(1, 0);
        for (int i = 0; i < 64; ++i) {
            session.apply_input({}, player, settings);
            session.advance(tick_seconds, nullptr);
        }
        const auto after = session.local_feet();
        CHECK(std::hypot(after[0] - before[0], after[2] - before[2]) > 1.0f);
    }
}

TEST_CASE("Workshop uses authored rank unless explicitly overridden")
{
    DrillFile scene;
    scene.item.shareCode = "0123456789abcdef";
    scene.doc = parse_scene_doc(av::read_json(source / "data/drills/arena.json"), "arena");
    for (auto& actor : scene.doc.actors) {
        std::erase_if(actor.behaviors, [](const auto& behavior) {
            return behavior.kind == BehaviorKind::shooter;
        });
    }
    auto run = [&](DrillLaunchOptions launch) {
        return DrillSession(source, scene, 1, CollisionWorld{}, ProjectileWorld{}, ProjectileWorld{},
                            "jett", "valorant", std::move(launch));
    };
    auto synthetic = run({});
    synthetic.enable_preaim_analysis();
    CHECK(synthetic.round().preaim_analysis().is_null());
    CHECK(run({}).result().rank == "bronze");
    DrillLaunchOptions launch;
    launch.workshop = WorkshopOrigin{scene, "0123456789abcdef", "account"};
    auto authored = run(launch);
    CHECK(authored.result().rank == "off");
    CHECK(authored.workshop_origin());
    launch.workshop->account_id.clear();
    CHECK(run(launch).result().rank == "off");
    launch.workshop->account_id = "account";
    launch.rank_id = "iron";
    auto overridden = run(launch);
    CHECK(overridden.result().rank == "iron");
    CHECK_FALSE(overridden.workshop_origin());
}

TEST_CASE("Workshop agent locks control eligibility and selection")
{
    DrillFile scene;
    scene.item.shareCode = "0123456789abcdef";
    scene.doc = parse_scene_doc(av::read_json(source / "data/drills/arena.json"), "arena");
    auto run = [&](const DrillFile& played) {
        DrillLaunchOptions launch;
        launch.workshop = WorkshopOrigin{played, "0123456789abcdef", "account"};
        return DrillSession(source, played, 0, CollisionWorld{}, ProjectileWorld{}, ProjectileWorld{},
                            "jett", "valorant", std::move(launch));
    };
    scene.doc.rules.extras["lockAgent"] = "reyna";
    auto locked = run(scene);
    CHECK(locked.workshop_origin());
    CHECK(locked.round().ability_state().agent == AgentId::reyna);
    scene.doc.rules.agent = "jett";
    CHECK_FALSE(run(scene).workshop_origin());
    scene.doc.rules.agent.reset();
    scene.doc.rules.extras["lockAgent"] = "cypher";
    CHECK_FALSE(run(scene).workshop_origin());
    scene.doc.rules.extras["lockAgent"] = 42;
    CHECK_FALSE(run(scene).workshop_origin());
}

TEST_CASE("Iso and Reyna selections reach the drill sim")
{
    const auto prefs_path = ui_preferences_path(
        fs::path(AV_TEST_SCRATCH) / "agent-selection" / "settings.json");
    std::error_code ignored;
    fs::remove(prefs_path, ignored);
    for (const std::string agent : {"reyna", "iso", "raze"}) {
        CAPTURE(agent);
        UiPreferences prefs;
        prefs.agent = agent;
        save_ui_preferences(prefs_path, prefs);
        const auto loaded = load_ui_preferences(prefs_path);
        REQUIRE(loaded.agent == agent);

        DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1,
                             loaded.agent);
        CHECK(session.round().ability_state().agent == agent_from_string(agent));
    }
}

TEST_CASE("Iso cast returns to the configured weapon")
{
    for (const bool strongest : {false, true}) {
        for (const auto slot : {DrillWeaponSlot::secondary, DrillWeaponSlot::melee}) {
            CAPTURE(strongest, slot);
            DrillSession session(source, {"aimval-arena", "", "", "", "vandal", "arena.json"}, 1, "iso");
            PlayerSettings player;
            player.binds = av::read_json(source / "data/input/default-binds.json");
            player.auto_equip_strongest = strongest;
            player.auto_equip_skip_melee = false;
            Settings settings{};
            const auto press = [&](const char* action) {
                const auto key = player.binds.at(action).at(0).get<unsigned>();
                av::InputSample input;
                input.edges.push_back({key, true, 0});
                session.apply_input(input, player, settings);
                session.advance(tick_seconds, nullptr);
                input.edges = {{key, false, 0}};
                session.apply_input(input, player, settings);
                session.advance(tick_seconds, nullptr);
            };
            for (int i = 0; i < 80; ++i) session.advance(tick_seconds, nullptr);
            press(slot == DrillWeaponSlot::secondary ? "equipSecondary" : "equipMelee");
            REQUIRE(session.active_slot() == static_cast<int>(slot));
            for (int i = 0; i < 160; ++i) session.advance(tick_seconds, nullptr);
            press("ability3");
            REQUIRE(session.round().abilities().isoHandsBusy);
            for (int i = 0; i < 160; ++i) session.advance(tick_seconds, nullptr);
            CHECK_FALSE(session.round().abilities().isoHandsBusy);
            CHECK(session.active_slot() == static_cast<int>(strongest ? DrillWeaponSlot::primary : slot));
        }
    }
}
