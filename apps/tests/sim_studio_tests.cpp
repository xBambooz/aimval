#include "av/core/json.hpp"
#include "av/sim/drill_round.hpp"
#include "av/sim/studio.hpp"
#include "av/sim/drill_shuffle.hpp"
#include "drill_runtime.hpp"
#include "../client/creator_take.hpp"
#include "../../engine/sim/src/studio_internal.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using av::sim::ScenePoint;
using av::sim::StudioDrill;

std::filesystem::path fixture_root()
{
    return std::filesystem::path(AV_TEST_SOURCE_ROOT) / "apps/tests/fixtures/studio";
}

StudioDrill load_fixture(std::string_view name)
{
    return av::read_json(fixture_root() / "drills" / (std::string(name) + ".json"));
}

av::sim::ScenePoint point(double x, double y, double z)
{
    return {x, y, z};
}

} // namespace

TEST_CASE("baiter Creator crosshair trigger round trips")
{
    for (const auto* mode : {"hold", "spawn"}) {
    auto drill = av::sim::new_drill();
    auto target = av::sim::new_bot("still", point(0, 0, -4));
    auto baiter = av::sim::new_bot("still", point(2, 0, -4));
    baiter["crosshairTrigger"] = {{"target", target["id"]}, {"mode", mode},
        {"zone", "head"}, {"coneDeg", 4.5}, {"requireSight", false},
        {"dwell", 0.4}, {"delay", 0.3}, {"resetOnLeave", false},
        {"repeatable", false}, {"holdShooter", true}};
    drill["items"].push_back(target);
    drill["items"].push_back(baiter);
    const auto scene = av::sim::parse_drill(av::sim::export_scenario(drill), "baiter");
    const auto restored = av::sim::import_drill(scene);
    const auto& trigger = restored["items"][1]["crosshairTrigger"];
    CHECK(trigger["target"] == restored["items"][0]["id"]);
    for (const auto* key : {"mode", "zone", "coneDeg", "requireSight", "dwell", "delay",
             "resetOnLeave", "repeatable", "holdShooter"}) {
        CHECK(trigger[key] == baiter["crosshairTrigger"][key]);
    }
    }
}

TEST_CASE("Creator new drill matches upstream defaults")
{
    // app/studio/drill.js newDrill @f74986c
    const auto drill = av::sim::new_drill();
    CHECK(drill.at("v") == 1);
    CHECK(drill.at("place") == "range");
    CHECK(drill.at("rangeSize") == "medium");
    CHECK(drill.at("start").at("z") == 8);
    CHECK(drill.at("round").at("time") == 60);
    CHECK(drill.at("items").is_array());
    CHECK(drill.at("items").empty());
}

TEST_CASE("Creator item constructors and names")
{
    StudioDrill drill = av::sim::new_drill();
    drill["items"].push_back(av::sim::new_bot("still", point(0, 0, -2)));
    drill["items"].push_back(av::sim::new_bot("strafe", point(2, 0, -2)));
    drill["items"].push_back(av::sim::new_dot(point(1, 0, -3)));
    drill["items"].push_back(av::sim::new_wall(point(4, 0, 4)));
    drill["items"].push_back(av::sim::new_block("box", point(2, 0, 2)));
    const auto& holder = drill["items"][0];
    const auto& strafer = drill["items"][1];
    const auto& dot = drill["items"][2];
    const auto& wall = drill["items"][3];
    const auto& block = drill["items"][4];
    CHECK(av::sim::is_dot(dot));
    CHECK_FALSE(av::sim::is_dot(holder));
    CHECK(av::sim::item_name(drill, holder) == "Holder 1");
    CHECK(av::sim::item_name(drill, strafer) == "Strafer 1");
    CHECK(av::sim::item_name(drill, dot) == "Dot 1");
    CHECK(av::sim::item_name(drill, wall) == "Wall 1");
    CHECK(av::sim::item_name(drill, block) == "Box 1");
    // A second holder is number 2, the dot does not consume a holder number.
    drill["items"].push_back(av::sim::new_bot("still", point(-2, 0, -2)));
    CHECK(av::sim::item_name(drill, drill["items"][5]) == "Holder 2");
    // A detached copy is not in the drill, so upstream names it "Holder 0".
    auto copy = drill["items"][0];
    CHECK(av::sim::item_name(drill, copy) == "Holder 0");
    // A peek bot gets a two point cover, peek route, like newBot.
    const auto peeker = av::sim::new_bot("peek", point(0, 0, -3));
    CHECK(peeker.at("route").size() == 2);
    CHECK(peeker.at("route").at(0).at("x") == -2);
    CHECK(peeker.at("route").at(1).at("x") == 0);
}

TEST_CASE("Creator normalize fills options and cleans surfaces")
{
    StudioDrill drill = av::sim::new_drill();
    drill["items"].push_back(nlohmann::json{{"id", "bot-old"}, {"kind", "bot"}, {"move", "still"},
        {"x", 0}, {"y", 0}, {"z", 0}});
    drill["items"].push_back(nlohmann::json{{"id", "s"}, {"kind", "smoke"}, {"agent", "brimstone"}});
    drill["items"].push_back(nlohmann::json{{"id", "w"}, {"kind", "wall"}, {"surface", "stone"}});
    av::sim::normalize(drill);
    const auto& bot = drill["items"][0];
    CHECK(bot.contains("spots"));
    CHECK(bot.contains("flash"));
    CHECK(drill["items"][1].at("agent") == "omen");
    CHECK(drill["items"][2].at("surface") == "tile");
    CHECK(drill.at("arenaTheme") == "charcoal");
}

TEST_CASE("Creator compile matches upstream for range fixtures")
{
    // The expected docs were produced by compiling the same drill JSON with
    // app/studio/drill.js at f74986c and pinning meta.seed to 1.
    for (const auto* name : {"range-holder", "range-strafe", "range-peek", "range-cross",
             "range-patrol", "range-copycat", "range-trigger-trade", "range-waves",
             "range-onebyone", "range-dot", "range-clear", "range-zone", "range-spots",
             "range-trade-start", "range-spots-trade", "range-spots-trade-start",
             "range-waves-trade", "range-waves-trade-start", "zone-spot", "zone-turn-spot",
             "zone-spot-far", "zone-dot-wall", "range-peek-flash",
             "range-peek-flash-zone-spot"}) {
        CAPTURE(name);
        const auto drill = load_fixture(name);
        const auto compiled = av::sim::compile(drill);
        auto actual = av::sim::to_json(compiled.doc);
        auto expected = av::read_json(fixture_root() / "expected" / (std::string(name) + ".json"));
        actual["meta"]["seed"] = 1;
        expected["meta"]["seed"] = 1;
        CHECK(actual == expected);
        if (actual != expected) {
            MESSAGE("actual:   " << actual.dump());
            MESSAGE("expected: " << expected.dump());
        }
    }
}

TEST_CASE("Creator restores legacy Holders with spawn points for both turn orders")
{
    CHECK(av::sim::new_bot("holder", point(0, 0, 0)).at("move") == "still");
    auto draft = load_fixture("range-onebyone");
    draft["items"][0]["move"] = "holder"; // the original Add Holder button
    draft["round"]["gap"] = 0;
    for (const auto* order : {"random", "inOrder"}) {
        CAPTURE(order);
        draft["round"]["order"] = order;
        const auto drill = av::sim::import_creator_draft(draft);
        CHECK(av::sim::item_name(drill, drill["items"][0]) == "Holder 1");
        const auto compiled = av::sim::compile(drill);
        const auto queues = av::sim::drill_detail::make_dispatchers(compiled.doc, {42});
        REQUIRE(queues.size() == 1);
        const auto& queue = queues.front();
        REQUIRE(queue.routes.size() == 2);
        CHECK(queue.routes.front().point);
        CHECK(queue.interval.min == 0);
        CHECK(queue.interval.max == 0);
        const bool random = std::string_view(order) == "random";
        CHECK(queue.repeat == random);
        CHECK(queue.order == (random ? "shuffle" : "sequence"));
        const auto exported = av::sim::export_scenario(drill);
        const auto imported = av::sim::import_drill(av::sim::parse_drill(exported, "turns"));
        CHECK(imported["round"]["order"] == order);
        CHECK(imported["round"]["gap"] == 0);
    }
}

TEST_CASE("Creator turn controls match the scheduler and cannot produce a negative pause")
{
    auto drill = load_fixture("range-onebyone");
    auto& bot = drill["items"][0];
    CHECK(av::sim::takes_turn(drill, bot));
    bot["tradeOf"] = drill["items"][1]["id"];
    CHECK_FALSE(av::sim::takes_turn(drill, bot));
    bot["tradeOf"] = nullptr;
    bot["trigger"] = av::sim::new_trigger(bot, point(0, 0, 8));
    CHECK_FALSE(av::sim::takes_turn(drill, bot));
    bot["trigger"] = nullptr;
    drill["round"]["goal"] = "track";
    CHECK_FALSE(av::sim::takes_turn(drill, bot));
    drill["round"]["goal"] = "score";
    drill["round"]["gap"] = -3;
    const auto doc = av::sim::to_json(av::sim::compile(drill).doc);
    CHECK(doc.at("dispatchers").at(0).at("interval") == nlohmann::json::array({0, 0}));
}

TEST_CASE("Creator wave setup keeps existing bots and applies membership only to the chosen group")
{
    auto drill = load_fixture("range-onebyone");
    drill["items"].push_back(av::sim::new_block("box", point(3, 0, 1)));
    const auto bot = drill["items"][0]["id"].get<std::string>();
    av::sim::enable_waves(drill);
    auto& settings = drill["round"]["waves"];
    REQUIRE(settings["waves"].size() == 1);
    CHECK(settings.at("ammo") == true);
    auto& groups = settings["waves"][0]["groups"];
    REQUIRE(groups[0]["bots"].size() == 2);
    const auto initial = groups[0];
    groups.push_back(initial);
    av::sim::toggle_wave_bot(drill, 0, 1, bot);
    CHECK(groups[0] == initial);
    CHECK(groups[1]["bots"].size() == 1);
    av::sim::enable_waves(drill); // selecting Waves again must not reset the plan
    CHECK(groups[1]["bots"].size() == 1);
    av::sim::toggle_wave_bot(drill, 0, 1, bot);
    CHECK(groups[1]["bots"].size() == 2);
    settings["first"] = 0;
    settings["pause"] = 0;
    settings["groupPause"] = 0;
    settings["repeat"] = true;
    const auto compiled = av::sim::to_json(av::sim::compile(drill).doc);
    const auto& waves = compiled.at("waves");
    CHECK(waves.at("count") == 0);
    CHECK_FALSE(waves.contains("endRound"));
    CHECK(waves.at("first") == 0);
    REQUIRE(waves.at("plans").size() == 2);
    CHECK(waves.at("plans").at(0).at("gap") == 0);
    CHECK(waves.at("plans").at(1).at("gap") == 0);
}

TEST_CASE("Creator editing a legacy wave plan preserves its original groups and delays")
{
    using nlohmann::json;
    auto draft = load_fixture("range-waves");
    auto& w = draft["round"]["waves"];
    json plans = json::array();
    for (const auto& wave : w["waves"]) {
        plans.push_back({{"id", wave["id"]}, {"name", wave["name"]},
            {"bots", wave["groups"][0]["bots"]}});
    }
    w["plans"] = plans;
    w.erase("waves");
    auto drill = av::sim::import_creator_draft(draft);
    const auto& waves = drill["round"]["waves"]["waves"];
    REQUIRE(waves.size() == 2);
    const auto bot = drill["items"][0]["id"].get<std::string>();
    av::sim::toggle_wave_bot(drill, 1, 0, bot);
    CHECK(waves[0]["groups"][0]["bots"] == plans[0]["bots"]);
    const auto& group = waves[1]["groups"][0];
    REQUIRE(group["bots"].size() == 2);
    CHECK(group["bots"][0]["at"] == 1.5);
    CHECK(group["bots"][1]["bot"] == bot);
    const auto round_trip = av::sim::import_creator_draft(av::sim::export_creator_draft(drill));
    CHECK(round_trip["round"]["waves"]["waves"] == waves);
}

TEST_CASE("Creator HUD counts playable waves and groups in numeric playback order")
{
    auto drill = load_fixture("range-waves");
    auto& waves = drill["round"]["waves"]["waves"];
    const auto first = waves.at(0);
    while (waves.size() < 11) waves.push_back(first);
    // A removed bot leaves its group empty. Only live groups count, per play.
    auto& third = waves[2];
    third["plays"] = 2;
    third["groups"].push_back(first["groups"][0]);
    third["groups"].push_back(waves[1]["groups"][0]);
    third["groups"][0]["bots"][0]["bot"] = "deleted";
    const auto doc = av::sim::to_json(av::sim::compile(drill).doc);
    const auto& wave = doc.at("waves");
    const auto& plans = wave.at("plans");
    CHECK(wave.at("total") == 11);
    REQUIRE(plans.size() == 14);
    CHECK(plans.at(1).at("w") == 2);
    for (int i = 0; i < 4; ++i) {
        const auto& plan = plans.at(i + 2);
        CHECK(plan.at("w") == 3);
        CHECK(plan.at("g") == 1 + i % 2);
        CHECK(plan.at("gs") == 2);
        CHECK(plan.at("pl") == 1 + i / 2);
    }
    CHECK(plans.back().at("w") == 11);
}

TEST_CASE("Creator exports Unicode notes without splitting UTF-8 or surrogate pairs")
{
    auto drill = load_fixture("range-onebyone");
    // An imported code keeps the note verbatim; the cut applies to a drill made in Creator.
    drill.erase("code");
    drill.erase("shareCode");
    const auto prefix = std::string(159, 'a');
    const std::string accent = "\xc3\xa9";
    const std::string emoji = "\xf0\x9f\x8c\x8e";
    for (const auto& suffix : {accent, emoji}) {
        drill["note"] = prefix + suffix + "more";
        const auto file = av::sim::export_scenario(drill);
        const auto parsed = nlohmann::json::parse(file.dump());
        const auto expected = prefix + (suffix == accent ? accent : "") + " ";
        const auto description = parsed.at("item").at("description").get<std::string>();
        CHECK(description.starts_with(expected));
        CHECK(parsed.at("scene").at("description") == description);
    }
}

TEST_CASE("Creator compile categories match upstream")
{
    CHECK(av::sim::compile(load_fixture("range-holder")).type == "basic");
    CHECK(av::sim::compile(load_fixture("range-holder")).doc.environment.map.has_value() == false);
    CHECK(av::sim::compile(load_fixture("range-clear")).type == "moment");
    auto map_drill = load_fixture("range-holder");
    map_drill["place"] = "ascent";
    map_drill["items"][7]["shoots"] = "off";
    const auto compiled = av::sim::compile(map_drill);
    CHECK(compiled.type == "aim");
    CHECK(compiled.doc.environment.map.value_or("") == "ascent");
    map_drill["items"][7]["shoots"] = "gold";
    CHECK(av::sim::compile(map_drill).type == "hold");
}

TEST_CASE("Creator export produces a loadable lobby drill")
{
    auto drill = load_fixture("range-strafe");
    drill["shareCode"] = "0123456789abcdef";
    drill["createTime"] = "2026-12-03 10:00:00";
    const auto exported = av::sim::export_scenario(drill);
    REQUIRE(exported.contains("item"));
    REQUIRE(exported.contains("scene"));
    CHECK(exported["item"]["type"] == "basic");
    CHECK(exported["scene"]["authorNickname"] == "AimVal");
    CHECK(exported["scene"]["schemaVersion"] == 2);
    CHECK(exported["item"]["shareCode"].get<std::string>().size() == 16);
    CHECK(exported["item"]["sceneKey"] == "set-" + exported["item"]["shareCode"].get<std::string>());
    // The same input gives the same share code and doc, so a re-export replaces
    // its file instead of creating a second drill.
    const auto again = av::sim::export_scenario(drill);
    CHECK(again["item"]["shareCode"] == exported["item"]["shareCode"]);
    // The output must parse through the same path the client uses.
    const auto parsed = av::sim::parse_drill(exported, "creator-test.json");
    CHECK(parsed.doc.schemaVersion == 2);
    CHECK(parsed.item.name == drill.at("name").get<std::string>());
    CHECK(parsed.scene.blockCount == parsed.doc.blocks.size());
    CHECK(av::sim::export_file_name(drill).starts_with("creator-range-"));
}

TEST_CASE("Creator import decompiles a lobby drill")
{
    auto drill = load_fixture("range-holder");
    drill["shareCode"] = "fedcba9876543210";
    drill["createTime"] = "2026-12-03 10:00:00";
    const auto exported = av::sim::export_scenario(drill);
    const auto parsed = av::sim::parse_drill(exported, "creator-import.json");
    const auto imported = av::sim::import_drill(parsed);
    CHECK(imported.at("place") == "range");
    CHECK(imported.at("name") == drill.at("name").get<std::string>());
    const auto items = imported.at("items");
    std::size_t bots = 0;
    std::size_t walls = 0;
    std::size_t blocks = 0;
    std::size_t smokes = 0;
    std::size_t targets = 0;
    for (const auto& item : items) {
        const auto kind = item.at("kind").get<std::string>();
        if (kind == "bot") {
            ++bots;
        } else if (kind == "wall") {
            ++walls;
        } else if (kind == "block") {
            ++blocks;
        } else if (kind == "smoke") {
            ++smokes;
        } else if (kind == "targets") {
            ++targets;
        }
    }
    CHECK(bots >= 1);
    CHECK(walls == 2);
    CHECK(blocks == 3);
    CHECK(smokes == 1);
    CHECK(targets == 1);
    // And the imported model compiles again without throwing.
    const auto recompiled = av::sim::compile(imported);
    CHECK(recompiled.doc.actors.size() == 2);
    CHECK(recompiled.doc.spawners.size() >= 2);
}

TEST_CASE("Scene shuffle is deterministic and stays inside its group")
{
    // Two groups of two actors each; one crouchable, one keepWeapon.
    const auto run = [](std::uint32_t seedValue) {
        av::sim::SceneDoc doc;
        for (const auto& id : {"a1", "a2", "b1", "b2"}) {
            av::sim::SceneActor actor;
            actor.id = id;
            actor.body.motion = "walk";
            doc.actors.push_back(std::move(actor));
        }
        nlohmann::json shuffle;
        shuffle["groups"] = nlohmann::json::array({
            {{"actors", {"a1", "a2"}}, {"crouchable", true}},
            {{"actors", {"b1", "b2"}}, {"keepWeapon", true}},
        });
        shuffle["crouch"] = 1;
        doc.extras["aimShuffle"] = std::move(shuffle);
        av::sim::drill_detail::Random rng{seedValue};
        av::sim::drill_detail::apply_scene_shuffle(doc, rng, nullptr);
        return doc;
    };

    auto first = run(7);
    auto second = run(7);
    for (std::size_t i = 0; i < first.actors.size(); ++i) {
        CHECK(first.actors[i].body.look == second.actors[i].body.look);
        CHECK(first.actors[i].body.weapon == second.actors[i].body.weapon);
        CHECK(first.actors[i].body.motion == second.actors[i].body.motion);
    }

    // Every bot got a choice: look is set on every actor.
    for (const auto& actor : first.actors) {
        REQUIRE(actor.body.look.has_value());
    }
    // Find actors by id using indices.
    int a1Idx = -1, b1Idx = -1;
    for (std::size_t i = 0; i < first.actors.size(); ++i) {
        if (first.actors[i].id == "a1") a1Idx = static_cast<int>(i);
        if (first.actors[i].id == "b1") b1Idx = static_cast<int>(i);
    }
    REQUIRE(a1Idx >= 0);
    REQUIRE(b1Idx >= 0);
    CHECK(first.actors[a1Idx].body.weapon.has_value());
    const auto& a1Weapon = *first.actors[a1Idx].body.weapon;
    bool isRifle = (a1Weapon == "vandal") || (a1Weapon == "phantom");
    CHECK(isRifle);
    // keepWeapon group keeps no weapon, crouchable group got exactly one crouching group (2 actors).
    CHECK_FALSE(first.actors[b1Idx].body.weapon.has_value());
    int crouchers = 0;
    for (const auto& actor : first.actors) {
        if (actor.body.motion && *actor.body.motion == "crouch") {
            ++crouchers;
        }
    }
    // With crouch=1 and a group of 2 actors, both in that group crouch.
    CHECK(crouchers == 2);

    // A scene without aimShuffle is untouched.
    av::sim::SceneDoc plain;
    av::sim::SceneActor actor;
    actor.id = "solo";
    plain.actors.push_back(std::move(actor));
    auto before = plain;
    av::sim::drill_detail::Random plainRng{7};
    av::sim::drill_detail::apply_scene_shuffle(plain, plainRng, nullptr);
    CHECK(plain.actors.size() == 1);
    CHECK_FALSE(plain.actors[0].body.look.has_value());
    CHECK_FALSE(plain.actors[0].body.weapon.has_value());
}

TEST_CASE("Creator build shapes produce collision")
{
    // app/studio/drill.js gameBlock @f74986c shapes that the shipped corpus did
    // not use: window, door, room, stairs, ramp and pillar.
    auto drill = av::sim::new_drill();
    drill["items"].push_back(av::sim::new_block("window", ScenePoint{-4, 0, 0}));
    drill["items"].push_back(av::sim::new_block("door", ScenePoint{-2, 0, 0}));
    drill["items"].push_back(av::sim::new_block("room", ScenePoint{2, 0, 0}));
    drill["items"].push_back(av::sim::new_block("stairs", ScenePoint{6, 0, 0}));
    drill["items"].push_back(av::sim::new_block("ramp", ScenePoint{8, 0, 0}));
    drill["items"].push_back(av::sim::new_block("pillar", ScenePoint{10, 0, 0}));
    const auto compiled = av::sim::compile(drill);
    REQUIRE(compiled.doc.blocks.size() == 7);
    const auto triangles = av::sim::drill_blocks(compiled.doc, false);
    CHECK(triangles.size() > 12 * 6);
    // A window wall is one box with a hole: more parts than a plain box.
    const auto plain = av::sim::drill_blocks([&] {
        auto box = av::sim::new_drill();
        box["items"].push_back(av::sim::new_block("box", ScenePoint{0, 0, 0}));
        return av::sim::compile(box).doc;
    }(), false);
    CHECK(triangles.size() > plain.size());
}

TEST_CASE("Creator take records bounded ordered player ticks")
{
    av::client::CreatorTake recording;
    av::sim::PlayerState player{};
    av::sim::AbilityState ability{};
    av::sim::MovementInput movement{};
    ability.enabled = true;
    ability.agent = av::sim::AgentId::neon;
    ability.slideAt = 0;
    ability.slideDirZ = -1;
    CHECK_FALSE(recording.append(2, player, false, ability, movement));
    REQUIRE(recording.append(0, player, false, ability, movement));
    CHECK_FALSE(recording.append(0, player, false, ability, movement));
    for (std::uint64_t tick = 1; tick <= 128; ++tick) {
        player.position.z = static_cast<double>(tick) / 128;
        REQUIRE(recording.append(tick, player, tick == 64, ability, movement));
    }
    CHECK_FALSE(recording.append(127, player, false, ability, movement));
    CHECK_FALSE(recording.append(30 * 128 + 1, player, false, ability, movement));
    auto take = recording.finish();
    CHECK(take["last"] == 128);
    CHECK(take["ticks"][64][4] == 1);
    auto bot = av::sim::new_bot("copycat", ScenePoint{0, 0, 0});
    auto track = av::sim::track_from_take(take, bot, ScenePoint{0, 0, 10});
    CHECK(track.at("secs").get<double>() > 0);
    CHECK_FALSE(track.at("p").empty());
    REQUIRE(track.contains("m"));
    CHECK(track["agent"] == "neon");
    CHECK(track["m"][0] == 2);
    CHECK(track["m"][1] == 0);
    CHECK(take["ticks"][0][9] == 0);
    CHECK(recording.append(1, player, false, ability, movement));
}

TEST_CASE("Creator take records ability events and resets")
{
    av::client::CreatorTake recording;
    av::sim::PlayerState player{};
    av::sim::AbilityState ability{};
    av::sim::MovementInput movement{};
    ability.enabled = true;
    ability.agent = av::sim::AgentId::jett;
    REQUIRE(recording.append(0, player, false, ability, movement));
    ability.bladestormActive = true;
    ability.cloudburst.phase = 1;
    ability.cloudburst.since = 1;
    REQUIRE(recording.append(1, player, false, ability, movement));
    ability.blades = 4;
    ability.cloudburst.zones[0].bornTick = 2;
    ability.cloudburst.zones[0].position = {1, 2, 3};
    player.position.z = 1;
    REQUIRE(recording.append(2, player, false, ability, movement));
    REQUIRE(recording.append(3, player, false, ability, movement));
    for (std::uint64_t tick = 4; tick <= 16; ++tick)
        REQUIRE(recording.append(tick, player, false, ability, movement));
    auto take = recording.finish();
    CHECK(take["ticks"][0].size() == 11);
    CHECK(take["ticks"][1][11] == 8);
    CHECK(take["ticks"][1][18] == 12);
    CHECK(take["ticks"][2][11] == 9);
    CHECK(take["ticks"][3].size() == 11);
    CHECK(take["smokes"]["2"] == nlohmann::json::array({1, 2, 3}));
    auto bot = av::sim::new_bot("copycat", ScenePoint{0, 0, 0});
    const auto track = av::sim::track_from_take(take, bot, ScenePoint{0, 0, 10});
    REQUIRE(track.contains("rz"));
    CHECK(track["rz"].size() == 3);
    CHECK(track["rz"][0][1] == 8);
    CHECK(track["rz"][1][1] == 12);
    CHECK(track["rz"][2][1] == 9);
    REQUIRE(track.contains("smokes"));
    REQUIRE(track["smokes"].size() == 1);
    CHECK(track["smokes"][0][0].get<double>() == doctest::Approx(0.02));
    REQUIRE(recording.append(0, player, false, ability, movement));
    take = recording.finish();
    CHECK(take["ticks"][0][11] == 8);
    CHECK(take["smokes"].empty());
    ability = {};
    ability.enabled = true;
    ability.agent = av::sim::AgentId::raze;
    ability.raze.throwAt = 0;
    ability.raze.satchel.emplace();
    ability.raze.satchel->born = 0;
    REQUIRE(recording.append(0, player, false, ability, movement));
    ability.raze.satchel->stuck = true;
    player.position.z += 1;
    REQUIRE(recording.append(1, player, false, ability, movement));
    REQUIRE(recording.append(2, player, false, ability, movement));
    for (std::uint64_t tick = 3; tick <= 16; ++tick)
        REQUIRE(recording.append(tick, player, false, ability, movement));
    take = recording.finish();
    CHECK(take["ticks"][0][11] == 1);
    CHECK(take["ticks"][1][11] == 2);
    CHECK(take["ticks"][2].size() == 11);
    const auto raze_track = av::sim::track_from_take(take, bot, ScenePoint{0, 0, 10});
    REQUIRE(raze_track.contains("rz"));
    CHECK(raze_track["rz"].size() == 2);
    CHECK(raze_track["rz"][0][1] == 1);
    CHECK(raze_track["rz"][1][1] == 2);
}

TEST_CASE("Creator take records refilled Jett throws once")
{
    av::client::CreatorTake recording;
    av::sim::PlayerState player{};
    av::sim::AbilityState ability{};
    av::sim::MovementInput movement{};
    ability.enabled = true;
    ability.agent = av::sim::AgentId::jett;
    ability.bladestormActive = true;
    ability.blades = 5;
    REQUIRE(recording.append(0, player, false, ability, movement));
    REQUIRE(recording.append(1, player, true, ability, movement, true, 5));
    ability.bladeBurst = true;
    REQUIRE(recording.append(2, player, false, ability, movement, true, 5));
    REQUIRE(recording.append(3, player, false, ability, movement));
    auto take = recording.finish();
    CHECK(take["ticks"][1][11] == 9);
    CHECK(take["ticks"][1][15] == 1);
    CHECK(take["ticks"][1][16] == 0);
    CHECK(take["ticks"][2][11] == 9);
    CHECK(take["ticks"][2][15] == 5);
    CHECK(take["ticks"][2][16] == 1);
    CHECK(take["ticks"][3].size() == 11);
    REQUIRE(recording.append(0, player, false, ability, movement));
    take = recording.finish();
    CHECK(take["ticks"][0].size() == 18);
    CHECK(take["ticks"][0][11] == 8);
}

TEST_CASE("Creator copycat recording keeps the recorded run")
{
    // A take from the game: ticks of [x, y, z, crouch, firing, in the air],
    // 0.1 s apart, moving 1 m in z on the second tick.
    nlohmann::json take{{"dt", 0.1}, {"last", 4},
        {"ticks", nlohmann::json::array({nlohmann::json::array({0, 0, 0, 0, 0, 0}),
                      nlohmann::json::array({0, 0, 0, 0, 0, 0}),
                      nlohmann::json::array({0, 0, 1, 0, 1, 0}),
                      nlohmann::json::array({0.5, 0, 2, 0, 1, 0}),
                      nlohmann::json::array({1, 0, 3, 0, 0, 0})})},
        {"smokes", nlohmann::json{{"2", nlohmann::json::array({1, 0, 2})}}}};
    auto bot = av::sim::new_bot("copycat", ScenePoint{0, 0, 0});
    const auto track = av::sim::track_from_take(take, bot, ScenePoint{0, 0, 10});
    REQUIRE(track.is_object());
    CHECK(track.at("hz") == 30);
    CHECK(track.at("secs").get<double>() > 0);
    CHECK(track.at("p").size() % 6 == 0);
    CHECK_FALSE(track.contains("m"));
    CHECK_FALSE(track.contains("rz"));
    auto modern = take;
    for (auto& tick : modern["ticks"]) {
        for (double value : {2.0, 0.0, 0.0, 0.0, 2.0}) tick.push_back(value);
    }
    const auto movement = av::sim::track_from_take(modern, bot, ScenePoint{0, 0, 10});
    REQUIRE(movement.contains("m"));
    CHECK(movement["m"].size() * 6 == movement["p"].size() * 4);
    CHECK(movement["agent"] == "neon");
    CHECK(movement["m"][0] == 2);
    auto events_take = modern;
    for (int kind = 1; kind <= 12; ++kind)
        for (double value : {static_cast<double>(kind), 1.0, 2.0, 3.0, 4.0, 5.0, 6.0})
            events_take["ticks"][2].push_back(value);
    for (const auto& value : nlohmann::json::array({13, 1, 2, 3, 4, 5, 6, 1, nullptr, 2, 3, 4, 5, 6, 1}))
        events_take["ticks"][2].push_back(value);
    const auto with_events = av::sim::track_from_take(events_take, bot, ScenePoint{0, 0, 10});
    REQUIRE(with_events.contains("rz"));
    REQUIRE(with_events["rz"].size() == 12);
    CHECK(with_events["rz"][0] == nlohmann::json::array({0.2, 1, -1, 2, 3, -4, 5, 6}));
    CHECK(with_events["rz"][8] == nlohmann::json::array({0.2, 9, -1, 2, 3, 4, 5, 6}));
    CHECK(with_events["rz"][3] == nlohmann::json::array({0.2, 4, 1, 2, 3, 4, 5, 6}));
    modern["ticks"][2][8] = nullptr;
    CHECK_FALSE(av::sim::track_from_take(modern, bot, ScenePoint{0, 0, 10}).contains("m"));
    modern["ticks"][2][8] = 0;
    modern["ticks"][2][6] = 1e100;
    auto invalid = av::sim::track_from_take(modern, bot, ScenePoint{0, 0, 10});
    CHECK_FALSE(invalid.contains("m"));
    CHECK(invalid["p"] == movement["p"]);
    modern["ticks"][2][6] = 2;
    modern["ticks"][2][7] = -1e308;
    invalid = av::sim::track_from_take(modern, bot, ScenePoint{0, 0, 10});
    CHECK_FALSE(invalid.contains("m"));
    CHECK(invalid["p"] == movement["p"]);
    bot["track"] = track;
    const auto frames = av::sim::copycat_frames(bot, ScenePoint{0, 0, 10});
    REQUIRE(frames.size() >= 6);
    CHECK((frames[4] == 0.0 || frames[4] == 1.0));
    auto drill = av::sim::new_drill();
    drill["items"].push_back(bot);
    const auto compiled = av::sim::compile(drill);
    CHECK(compiled.doc.actors.size() == 1);
    const auto* replay = [&]() -> const av::sim::ReplayBehavior* {
        for (const auto& behavior : compiled.doc.actors[0].behaviors) {
            if (const auto* data = behavior.as<av::sim::ReplayBehavior>()) {
                return data;
            }
        }
        return nullptr;
    }();
    REQUIRE(replay != nullptr);
    CHECK(replay->frames.size() >= 6);
}

TEST_CASE("Creator copycat trim preserves aligned movement")
{
    using nlohmann::json;
    json track{{"hz", 2}, {"secs", 2}, {"cut", json::array({0.5, 1.5})},
        {"p", json::array()}, {"m", json::array()}, {"agent", "neon"}};
    for (int i = 0; i < 5; ++i) {
        for (int j = 0; j < 6; ++j) track["p"].push_back(i * 10 + j);
        for (int j = 0; j < 4; ++j) track["m"].push_back(i * 10 + j);
    }
    track["rz"] = json::array({json::array({0.49, 1, 0, 0, 0, 0, 0, 0}),
        json::array({0.5, 1, 0, 0, 0, 0, 0, 0}), json::array({1.5, 2, 0, 0, 0, 0, 0, 0}),
        json::array({1.51, 3, 0, 0, 0, 0, 0, 0})});
    const auto cut = av::sim::studio_detail::cut_track(track);
    CHECK(cut["p"] == json::array({10, 11, 12, 13, 14, 15, 20, 21, 22, 23, 24, 25, 30, 31, 32, 33, 34, 35}));
    CHECK(cut["m"] == json::array({10, 11, 12, 13, 20, 21, 22, 23, 30, 31, 32, 33}));
    CHECK(cut["agent"] == "neon");
    REQUIRE(cut["rz"].size() == 2);
    CHECK(cut["rz"][0][0] == 0);
    CHECK(cut["rz"][1][0] == 1);
    track["p"] = json::array({0, 0, 0, 0, 0, 0});
    track["m"] = json::array({0, 0, 0, 0});
    CHECK(av::sim::studio_detail::cut_track(track) == track);
    track["p"] = json::array();
    track["m"] = json::array();
    CHECK(av::sim::studio_detail::cut_track(track) == track);
    track = cut;
    track["cut"] = json::array({0.5, 1.0});
    track["hz"] = 0;
    CHECK(av::sim::studio_detail::cut_track(track) == track);
}

TEST_CASE("Creator copycat compile transforms trimmed metadata")
{
    using nlohmann::json;
    auto drill = av::sim::new_drill();
    drill["start"] = {{"x", 10}, {"y", 0}, {"z", 20}};
    auto bot = av::sim::new_bot("copycat", ScenePoint{10, 2, 10});
    bot["mirror"] = true;
    bot["track"] = {{"hz", 2}, {"secs", 1}, {"cut", json::array({0.5, 1})},
        {"p", json::array({0,0,0,0,0,0, 0,0,0,0,0,0, 0,0,0,0,0,0})},
        {"m", json::array({0,0,0,0, 1,2,1.5707963267948966,0, 3,4,0,0})},
        {"agent", "neon"},
        {"rz", json::array({json::array({0,1,1,2,3,4,5,6}),
            json::array({0.5,1,1,2,3,4,5,6}), json::array({1,9,1,2,3,4,5,6}),
            json::array({1,4,1,2,3,4,5,6}), json::array({1,1,nullptr,2,3,4,5,6})})}};
    drill["items"].push_back(bot);
    const auto replay = [&]() {
        std::string type;
        const auto doc = av::sim::studio_detail::compile_doc_json(drill, 1, type);
        for (const auto& behavior : doc["actors"][0]["behaviors"])
            if (behavior.value("kind", "") == "replay") return behavior;
        return json{};
    };
    auto result = replay();
    REQUIRE(result.contains("moves"));
    CHECK(result["agent"] == "neon");
    CHECK(result["moves"] == json::array({1,2,-1.57,-3.14, 3,4,-3.14,-3.14}));
    CHECK(result["rz"] == json::array({0,1,11,4,13,4,5,6, 0.5,9,1,2,3,4,5,6,
        0.5,4,1,2,3,4,5,6}));
    drill["items"][0]["track"].erase("m");
    drill["items"][0]["track"].erase("rz");
    result = replay();
    CHECK_FALSE(result.contains("moves"));
    CHECK_FALSE(result.contains("agent"));
    CHECK_FALSE(result.contains("rz"));
    drill["items"][0]["track"]["m"] = json::array({1, 2});
    result = replay();
    CHECK_FALSE(result.contains("moves"));
}

TEST_CASE("Creator trades compile as spawnDelay with a top-level start")
{
    // No spots: the trade is a spawner. studio-trade-start-v1 writes
    // afterKillFirst true, which the parser accepts and the writer keeps.
    const auto start = av::sim::to_json(av::sim::compile(load_fixture("range-trade-start")).doc);
    REQUIRE(start["spawners"].size() == 2);
    const auto& spawner = start["spawners"][1];
    CHECK(spawner.contains("spawnDelay"));
    CHECK(spawner["afterKillFirst"] == true);
    CHECK_FALSE(spawner.contains("delay"));
    CHECK_FALSE(spawner.contains("first"));

    // Random spots: randomSpotDispatcher maps the trade delay to spawnDelay and
    // spreads the first-appearance fields at the top level.
    const auto spots =
        av::sim::to_json(av::sim::compile(load_fixture("range-spots-trade-start")).doc);
    REQUIRE(spots.contains("dispatchers"));
    const auto& dispatcher = spots["dispatchers"][0];
    CHECK(dispatcher.contains("afterKill"));
    CHECK(dispatcher.contains("spawnDelay"));
    CHECK(dispatcher["afterKillFirst"] == nlohmann::json::array({0.2, 0.6}));
    CHECK_FALSE(dispatcher.contains("delay"));
    CHECK_FALSE(dispatcher.contains("first"));

    // A wave trade maps the delay to spawnDelay and the plan marks the start.
    const auto waves =
        av::sim::to_json(av::sim::compile(load_fixture("range-waves-trade-start")).doc);
    REQUIRE(waves.contains("dispatchers"));
    bool wave_trade = false;
    for (const auto& entry : waves["dispatchers"]) {
        if (!entry.contains("afterKill")) {
            continue;
        }
        wave_trade = true;
        CHECK(entry.contains("spawnDelay"));
        CHECK_FALSE(entry.contains("delay"));
        CHECK_FALSE(entry.contains("first"));
        CHECK(entry["wave"] == true);
    }
    CHECK(wave_trade);
    REQUIRE(waves["waves"]["plans"][0]["bots"].size() == 2);
    CHECK(waves["waves"]["plans"][0]["bots"][1]["first"] == true);
    CHECK(waves["waves"]["plans"][0]["bots"][1]["n"] == 2);
}

TEST_CASE("Creator import keeps per-bot dispatchers")
{
    // Three holders with two random spots each. Before the fix the import made
    // one bot per actor and the compile merged them into one shared queue.
    auto drill = av::sim::new_drill();
    for (int i = 0; i < 3; ++i) {
        auto bot = av::sim::new_bot("still", point(-6.0 + i * 6.0, 0, -4));
        bot["spots"] = nlohmann::json::array(
            {nlohmann::json{{"x", -5.0 + i * 6.0}, {"y", 0}, {"z", -3}},
                nlohmann::json{{"x", -7.0 + i * 6.0}, {"y", 0}, {"z", -5}}});
        drill["items"].push_back(bot);
    }
    const auto parsed = av::sim::parse_drill(av::sim::export_scenario(drill), "creator-spots");
    const auto imported = av::sim::import_drill(parsed);
    const auto doc = av::sim::to_json(av::sim::compile(imported).doc);
    const bool has_spawners = doc.contains("spawners") && !doc["spawners"].empty();
    CHECK_FALSE(has_spawners);
    REQUIRE(doc.contains("dispatchers"));
    CHECK(doc["dispatchers"].size() == 3);
    for (const auto& dispatcher : doc["dispatchers"]) {
        CHECK(dispatcher["routes"].size() == 3);
        CHECK(dispatcher["order"] == "random");
    }
}

TEST_CASE("Creator import keeps independent spawners")
{
    // Twelve holders with no spots: the scene has one spawner per bot and the
    // import must not turn them into one turn queue.
    auto drill = av::sim::new_drill();
    for (int i = 0; i < 12; ++i) {
        drill["items"].push_back(av::sim::new_bot("still", point(-11.0 + i * 2.0, 0, -4)));
    }
    const auto exported = av::sim::export_scenario(drill);
    const auto parsed = av::sim::parse_drill(exported, "creator-pre-aim");
    const auto imported = av::sim::import_drill(parsed);
    CHECK(imported["round"]["order"] == "together");
    const auto doc = av::sim::to_json(av::sim::compile(imported).doc);
    CHECK(doc["spawners"].size() == 12);
    CHECK_FALSE(doc.contains("dispatchers"));

    // Pre-aim with fewer than four eligible spots leaves spawnerPick alone
    // instead of writing null (the flashers stay out of the pool).
    auto flashy = av::sim::new_drill();
    for (int i = 0; i < 10; ++i) {
        auto bot = av::sim::new_bot("still", point(-9.0 + i * 2.0, 0, -4));
        bot["flash"]["on"] = i < 8;
        flashy["items"].push_back(bot);
    }
    const auto flash_doc = av::sim::export_scenario(flashy)["scene"]["doc"];
    CHECK_FALSE(flash_doc["rules"].contains("spawnerPick"));
}

TEST_CASE("Creator export and import preserve waves, trades and first spawns")
{
    // Upstream names wave actors "Holder 0" because the dispatcher gets a
    // detached item copy; the exporter must match them through dispatcher-<n>.
    for (const auto* name : {"range-waves", "range-waves-trade", "range-waves-trade-start"}) {
        CAPTURE(name);
        const auto drill = load_fixture(name);
        const auto exported = av::sim::export_scenario(drill);
        CHECK(exported["item"]["name"] == drill["name"]);
        const auto parsed = av::sim::parse_drill(exported, "creator-waves");
        CHECK(parsed.doc.extras.contains("waves"));
        CHECK(parsed.doc.extras.contains("dispatchers"));
        const auto restored = av::sim::import_drill(parsed);
        CHECK(restored.at("round").at("order") == "waves");
        if (std::string_view(name) == "range-waves-trade-start") {
            CHECK(restored.at("items").at(1).at("tradeStart") == true);
        }
        const auto again = av::sim::to_json(av::sim::compile(restored).doc);
        CHECK(again.at("waves") == parsed.doc.extras.at("waves"));
    }
}

TEST_CASE("Creator keeps Dot positions and sizes through repeated turn and wave imports")
{
    for (const auto* order : {"inOrder", "waves"}) {
        CAPTURE(order);
        auto drill = load_fixture("range-dot");
        drill["items"][0]["dotHeight"] = 2.75;
        drill["items"][1]["dotSize"] = "large";
        drill["round"]["order"] = order;
        if (std::string_view(order) == "waves") av::sim::enable_waves(drill);
        const auto expected = av::sim::to_json(av::sim::compile(drill).doc).at("dispatchers");
        for (int pass = 0; pass < 2; ++pass) {
            const auto parsed = av::sim::parse_drill(av::sim::export_scenario(drill), "dots");
            drill = av::sim::import_drill(parsed);
            REQUIRE(drill["items"].size() == 2);
            CHECK(av::sim::is_dot(drill["items"][0]));
            CHECK(drill["items"][1]["dotSize"] == "large");
            const auto actual = av::sim::to_json(av::sim::compile(drill).doc).at("dispatchers");
            REQUIRE(actual.size() == expected.size());
            for (std::size_t i = 0; i < actual.size(); ++i) {
                const auto& routes = actual.at(i).at("routes");
                const auto& original = expected.at(i).at("routes");
                REQUIRE(routes.size() == original.size());
                for (std::size_t j = 0; j < routes.size(); ++j) {
                    CHECK(routes.at(j).at("at") == original.at(j).at("at"));
                }
            }
        }
    }
}

TEST_CASE("Creator import reconstructs repeated groups and rejects broken wave references")
{
    auto drill = load_fixture("range-waves");
    auto& settings = drill["round"]["waves"];
    auto& waves = settings["waves"];
    waves[0]["plays"] = 2;
    waves[0]["groups"].push_back(waves[1]["groups"][0]);
    settings["groupPause"] = 0;
    settings["repeat"] = true;
    auto parsed = av::sim::parse_drill(av::sim::export_scenario(drill), "wave-repeat");
    const auto restored = av::sim::import_drill(parsed);
    const auto again = av::sim::to_json(av::sim::compile(restored).doc);
    CHECK(again.at("waves") == parsed.doc.extras.at("waves"));

    auto& plan = parsed.doc.extras["waves"];
    plan["count"] = 1;
    CHECK_THROWS_AS((void)av::sim::import_drill(parsed), std::runtime_error);
    plan["count"] = 0;
    plan["plans"][0]["bots"][0]["d"] = "deleted";
    CHECK_THROWS_AS((void)av::sim::import_drill(parsed), std::runtime_error);
}

TEST_CASE("Creator import keeps peek spots, runner spots and random peeks stable")
{
    const auto as_scene = [](const av::sim::StudioDrill& drill) {
        return av::sim::parse_drill(av::sim::export_scenario(drill), "creator-roundtrip.json");
    };

    // A peeker with a strafe and a hold at the same spot, plus a second spot.
    // The import must take the peek spot (route[1]), not the end of the A-D
    // strafe, or it walks half the peek width further out on every pass.
    auto peeker = av::sim::new_drill();
    auto peek = av::sim::new_bot("peek", point(0, 0, -3));
    peek["peekStrafe"] = "random";
    peek["spots"] = nlohmann::json::array({nlohmann::json{{"x", 4}, {"y", 0}, {"z", -3},
        {"route", nlohmann::json::array({nlohmann::json{{"x", 2}, {"y", 0}, {"z", -3}},
                      nlohmann::json{{"x", 4}, {"y", 0}, {"z", -3}}})}}});
    peeker["items"].push_back(peek);
    av::sim::StudioDrill peek_now = peeker;
    for (int pass = 0; pass < 4; ++pass) {
        CAPTURE(pass);
        const auto parsed = as_scene(peek_now);
        const auto& dispatcher = parsed.doc.extras["dispatchers"][0];
        REQUIRE(dispatcher["routes"].size() == 4);
        peek_now = av::sim::import_drill(parsed);
        const auto& bot = peek_now["items"][0];
        CHECK(bot["peekStrafe"] == "random");
        REQUIRE(bot["spots"].size() == 1);
        CHECK(bot["route"][1]["x"] == 0.0);
        CHECK(bot["route"][1]["z"] == -3.0);
        CHECK(bot["spots"][0]["route"][1]["x"] == 4.0);
        CHECK(bot["spots"][0]["route"][1]["z"] == -3.0);
    }

    // A runner with an extra spot keeps one route per spot instead of losing
    // the extra spot (bot_spots needs a route on every extra spot).
    auto runner = av::sim::new_drill();
    auto cross = av::sim::new_bot("cross", point(0, 0, -3));
    cross["spots"] = nlohmann::json::array({nlohmann::json{{"x", 0}, {"y", 0}, {"z", -6},
        {"route", nlohmann::json::array({nlohmann::json{{"x", -4}, {"y", 0}, {"z", -6}},
                      nlohmann::json{{"x", 4}, {"y", 0}, {"z", -6}}})}}});
    runner["items"].push_back(cross);
    av::sim::StudioDrill runner_now = runner;
    for (int pass = 0; pass < 4; ++pass) {
        CAPTURE(pass);
        const auto parsed = as_scene(runner_now);
        const auto& dispatcher = parsed.doc.extras["dispatchers"][0];
        CHECK(dispatcher["routes"].size() == 2);
        runner_now = av::sim::import_drill(parsed);
        CHECK(runner_now["items"][0]["spots"].size() == 1);
        CHECK(runner_now["items"][0]["x"] == -4.0);
    }
}

TEST_CASE("Creator preserves weighted flash peeks")
{
    for (const auto* order : {"together", "inOrder", "waves"}) {
        for (int percent = 5; percent <= 100; percent += 5) {
            CAPTURE(order);
            CAPTURE(percent);
            auto drill = av::sim::new_drill();
            auto bot = av::sim::new_bot("peek", point(0, 0, -3));
            bot["peekStrafe"] = "random";
            bot["flash"] = {{"on", true}, {"chance", percent}, {"agent", "breach"},
                {"target", {{"x", 2}, {"z", -4}}}};
            drill["items"].push_back(bot);
            if (std::string_view(order) == "waves") {
                av::sim::enable_waves(drill);
            } else {
                drill["round"]["order"] = order;
            }
            const int divisor = std::gcd(100, percent);
            for (int pass = 0; pass < 2; ++pass) {
                CAPTURE(pass);
                const auto exported = av::sim::export_scenario(drill);
                const auto& doc = exported["scene"]["doc"];
                const auto& routes = doc["dispatchers"][0]["routes"];
                REQUIRE(routes.size() == 2 * 100 / divisor);
                std::set<std::string> templates;
                std::set<std::string> flashers;
                for (const auto& actor : doc["actors"]) {
                    for (const auto& behavior : actor["behaviors"]) {
                        if (behavior.contains("flashStops")) flashers.insert(actor["id"]);
                    }
                }
                int flashes = 0;
                for (const auto& route : routes) {
                    const auto id = route["templateId"].get<std::string>();
                    templates.insert(id);
                    if (flashers.contains(id)) ++flashes;
                }
                CHECK(flashes == 2 * percent / divisor);
                const bool quarter_step = percent % 25 == 0;
                CHECK(flashers.size() == (quarter_step ? 2 * percent / divisor : 2));
                CHECK(templates.size() == (quarter_step ? routes.size() : 4));
                CHECK(doc["actors"].size() == templates.size());

                drill = av::sim::import_drill(av::sim::parse_drill(exported, "flash"));
                REQUIRE(drill["items"].size() == 1);
                const auto& imported = drill["items"][0];
                CHECK(imported["peekStrafe"] == "random");
                CHECK(imported["flash"]["on"] == true);
                CHECK(imported["flash"].value("chance", 100) == percent);
                CHECK(imported["flash"]["agent"] == "breach");
            }
        }
    }
}

TEST_CASE("Creator preserves flash weights for multiple bots in a shared queue")
{
    for (const auto* goal : {"score", "clear"}) {
        CAPTURE(goal);
        auto drill = av::sim::new_drill();
        drill["round"]["order"] = "inOrder";
        drill["round"]["goal"] = goal;
        auto runner = av::sim::new_bot("cross", point(0, 0, -3));
        runner["flash"]["on"] = true;
        runner["flash"]["chance"] = 5;
        drill["items"].push_back(runner);
        auto rusher = av::sim::new_bot("patrol", point(4, 0, -3));
        rusher["flash"]["on"] = true;
        rusher["flash"]["chance"] = 95;
        drill["items"].push_back(rusher);
        drill["items"].push_back(av::sim::new_bot("still", point(-4, 0, -3)));

        const auto exported = av::sim::export_scenario(drill);
        const auto& doc = exported["scene"]["doc"];
        CHECK(doc["actors"].size() == 5);
        CHECK(doc["dispatchers"][0]["routes"].size() == (std::string_view(goal) == "clear" ? 3 : 41));
        const auto imported = av::sim::import_drill(av::sim::parse_drill(exported, "flash-queue"));
        REQUIRE(imported["items"].size() == 3);
        CHECK(imported["round"]["order"] == "inOrder");
        CHECK(imported["items"][0]["flash"]["chance"] == 5);
        CHECK(imported["items"][1]["flash"]["chance"] == 95);
        CHECK(imported["items"][2]["move"] == "still");
    }
}

TEST_CASE("Creator import round trips every shipped creator scenario")
{
    // The same loop as tools/studio/roundtrip.mjs, reduced to the structure of
    // the three scenarios that used to lose dispatchers or double routes.
    const auto compare_structure = [](const av::sim::DrillFile& original,
                                       const av::sim::StudioDrill& drill) {
        const auto doc = av::sim::to_json(av::sim::compile(drill).doc);
        const auto count = [](const nlohmann::json& value) {
            return value.is_array() ? value.size() : (value.is_null() ? 0 : 1);
        };
        return count(doc["spawners"]) == original.doc.spawners.size()
            && count(doc["dispatchers"]) == original.doc.extras.value("dispatchers",
                   nlohmann::json::array())
                   .size()
            && count(doc["actors"]) == original.doc.actors.size();
    };
    for (const auto* name : {"creator-fracture-drill-300-hp-tracking",
             "creator-fracture-drill-hold-a-site", "creator-haven-a-long-hold", "creator-icebox-hold-site",
             "creator-sunset-drill-top-mid-holding"}) {
        CAPTURE(std::string_view{name});
        const auto scenario = std::filesystem::path(AV_UPSTREAM_DIR) / "scenarios"
            / (std::string(name) + ".json");
        if (!std::filesystem::exists(scenario)) {
            MESSAGE("skipping: upstream scenario missing");
            continue;
        }
        const auto original = av::sim::load_drill(scenario);
        auto exported = av::sim::export_scenario(av::sim::import_drill(original));
        for (int pass = 0; pass < 4; ++pass) {
            CAPTURE(pass);
            const auto parsed = av::sim::parse_drill(exported, "creator-roundtrip.json");
            const auto imported = av::sim::import_drill(parsed);
            CHECK(compare_structure(original, imported));
            exported = av::sim::export_scenario(imported);
        }
    }
}

TEST_CASE("Creator {item, drill} draft shape round trips")
{
    const auto drill = load_fixture("range-spots");
    CHECK(av::sim::is_creator_draft(drill));
    const auto draft = av::sim::export_creator_draft(drill);
    REQUIRE(draft.contains("item"));
    REQUIRE(draft.contains("drill"));
    CHECK(draft["drill"]["name"] == drill["name"]);
    CHECK(av::sim::is_creator_draft(draft));
    const auto imported = av::sim::import_creator_draft(draft);
    CHECK(imported["items"].size() == drill["items"].size());
    CHECK(imported["round"]["order"] == drill["round"]["order"]);
    const auto item_only = nlohmann::json{{"item", draft["item"]}, {"drill", drill}};
    CHECK(av::sim::import_creator_draft(item_only)["items"].size() == drill["items"].size());
}

TEST_CASE("Creator collision ports upstream block parts")
{
    const auto doc_for = [](av::sim::BlockShape shape) {
        auto drill = av::sim::new_drill();
        drill["items"].push_back(av::sim::new_block("box", point(0, 0, 0)));
        auto compiled = av::sim::compile(drill);
        compiled.doc.blocks.erase(
            std::remove_if(compiled.doc.blocks.begin(), compiled.doc.blocks.end(),
                [](const av::sim::SceneBlock& block) { return block.id != "block-1"; }),
            compiled.doc.blocks.end());
        for (auto& block : compiled.doc.blocks) {
            block.shape = shape;
        }
        return compiled.doc;
    };
    const auto item_block = [](const av::sim::SceneDoc& doc) -> const av::sim::SceneBlock& {
        for (const auto& block : doc.blocks) {
            if (block.id == "block-1") {
                return block;
            }
        }
        throw std::runtime_error("block-1 missing");
    };
    const auto triangles = [](const av::sim::SceneDoc& doc) {
        return av::sim::drill_blocks(doc, false).size();
    };
    CHECK(triangles(doc_for(av::sim::BlockShape::box)) == 12);
    // A missing opening hole is half the block, so four parts remain.
    CHECK(triangles(doc_for(av::sim::BlockShape::opening)) == 48);
    // A room without open faces has all six walls, floor and ceiling included.
    CHECK(triangles(doc_for(av::sim::BlockShape::hollow)) == 72);
    auto open_room = doc_for(av::sim::BlockShape::hollow);
    open_room.blocks[0].openFaces = {"ny", "py"};
    CHECK(triangles(open_room) == 48);
    // A pillar is a 16-sided prism with radius min(x, z) / 2.
    auto pillar = doc_for(av::sim::BlockShape::cylinder);
    CHECK(triangles(pillar) == 16 * 4);
    for (const auto& triangle : av::sim::drill_blocks(pillar, false)) {
        for (const auto& corner : triangle) {
            CHECK(std::hypot(corner.x - item_block(pillar).position.x,
                      corner.z - item_block(pillar).position.z)
                <= 1.0 + 1e-9);
        }
    }
    // An arch is not a solid box: four side parts plus the stepped crown (the
    // two segments that meet at the crown collapse to zero height).
    CHECK(triangles(doc_for(av::sim::BlockShape::arch)) == 14 * 12);
}

TEST_CASE("Creator block defaults match upstream mt")
{
    // A scene block may omit steps: mt defaults stairs to 8, not round(height /
    // 0.25). A 3 m tall stair then has 8 steps, 96 triangles.
    const auto stair_doc = [](std::optional<std::int64_t> steps) {
        auto doc = [&] {
            auto drill = av::sim::new_drill();
            drill["items"].push_back(av::sim::new_block("box", point(0, 0, 0)));
            return av::sim::compile(drill).doc;
        }();
        doc.blocks.erase(std::remove_if(doc.blocks.begin(), doc.blocks.end(),
                             [](const av::sim::SceneBlock& block) {
                                 return block.id != "block-1";
                             }),
            doc.blocks.end());
        auto& block = doc.blocks.front();
        block.shape = av::sim::BlockShape::stairs;
        block.size = {4, 3, 1};
        block.steps = steps;
        return doc;
    };
    const auto implicit_stairs = av::sim::drill_blocks(stair_doc(std::nullopt), false);
    const auto eight_stairs = av::sim::drill_blocks(stair_doc(8), false);
    CHECK(implicit_stairs.size() == 8 * 12);
    REQUIRE(implicit_stairs.size() == eight_stairs.size());
    for (std::size_t i = 0; i < implicit_stairs.size(); ++i) {
        CHECK(implicit_stairs[i] == eight_stairs[i]);
    }

    // A missing arch rise is half of min(hole.width, size.x), not half the
    // clipped hole. Here the hole is 1.2 wide and offset to the edge, so the
    // clipped width is 1.1: the default rise is 0.6, not 0.55.
    const auto arch_doc = [](std::optional<double> rise) {
        auto doc = [&] {
            auto drill = av::sim::new_drill();
            drill["items"].push_back(av::sim::new_block("box", point(0, 0, 0)));
            return av::sim::compile(drill).doc;
        }();
        doc.blocks.erase(std::remove_if(doc.blocks.begin(), doc.blocks.end(),
                             [](const av::sim::SceneBlock& block) {
                                 return block.id != "block-1";
                             }),
            doc.blocks.end());
        auto& block = doc.blocks.front();
        block.shape = av::sim::BlockShape::arch;
        block.size = {4, 6, 1};
        block.hole = av::sim::BlockHole{1.2, 3.0, 1.5, 0.0};
        block.steps = 4;
        block.archRise = rise;
        return doc;
    };
    const auto implicit_arch = av::sim::drill_blocks(arch_doc(std::nullopt), false);
    const auto default_rise = av::sim::drill_blocks(arch_doc(0.6), false);
    const auto clipped_rise = av::sim::drill_blocks(arch_doc(0.55), false);
    REQUIRE(implicit_arch.size() == default_rise.size());
    for (std::size_t i = 0; i < implicit_arch.size(); ++i) {
        CHECK(implicit_arch[i] == default_rise[i]);
    }
    bool differs = implicit_arch.size() != clipped_rise.size();
    for (std::size_t i = 0; !differs && i < implicit_arch.size(); ++i) {
        differs = implicit_arch[i] != clipped_rise[i];
    }
    CHECK(differs);
}

TEST_CASE("Creator zone samples keep points apart and follow the map floor")
{
    // Port: app/studio/drill.js zoneSamples @f74986c. One still bot with a turned
    // zone gets 12 hidden points, all at least 0.6 m apart.
    auto drill = av::sim::new_drill();
    auto bot = av::sim::new_bot("still", point(0, 0, -4));
    bot["facing"] = 0;
    bot["zone"] = nlohmann::json{{"on", true}, {"w", 6}, {"d", 2}, {"turn", 30}};
    drill["items"].push_back(bot);
    const auto plain = av::sim::to_json(av::sim::compile(drill).doc);
    REQUIRE(plain.contains("dispatchers"));
    const auto& routes = plain["dispatchers"][0]["routes"];
    REQUIRE(routes.size() == 12);
    for (std::size_t i = 0; i < routes.size(); ++i) {
        CHECK(routes[i]["at"]["y"] == 0.0);
        for (std::size_t j = i + 1; j < routes.size(); ++j) {
            CHECK(std::hypot(routes[i]["at"]["x"].get<double>()
                        - routes[j]["at"]["x"].get<double>(),
                      routes[i]["at"]["z"].get<double>()
                          - routes[j]["at"]["z"].get<double>())
                >= 0.6);
        }
    }

    // With a map floor: every point takes the floor height, and a point the
    // floor rejects is dropped instead of keeping the spot height.
    const av::sim::StudioFloor floor_at = [](double x, double, double) {
        if (x > 0) {
            return std::optional<double>{};
        }
        return std::optional<double>{1.5};
    };
    const auto on_floor = av::sim::to_json(av::sim::compile(drill, 1, floor_at).doc);
    REQUIRE(on_floor.contains("dispatchers"));
    const auto& floor_routes = on_floor["dispatchers"][0]["routes"];
    REQUIRE(floor_routes.size() == 12);
    for (const auto& route : floor_routes) {
        CHECK(route["at"]["x"].get<double>() <= 0.0);
        CHECK(route["at"]["y"] == 1.5);
    }
}

TEST_CASE("Duel strafe settings and legs")
{
    // Port: app/studio/strafe.js strafeSettings @v1.5.0 duel branch.
    auto drill = av::sim::new_drill();
    auto bot = av::sim::new_bot("strafe", point(0, 0, -4));
    bot["unpredictable"] = "duel";
    bot["width"] = 3.0;
    drill["items"].push_back(bot);

    const auto compiled = av::sim::compile(drill);
    REQUIRE(compiled.doc.actors.size() == 1);
    REQUIRE(compiled.doc.actors[0].behaviors.size() >= 1);

    // Find the strafe behavior and verify duel fields are present.
    const av::sim::StrafeBehavior* strafe = nullptr;
    for (const auto& behavior : compiled.doc.actors[0].behaviors) {
        if (const auto* data = behavior.as<av::sim::StrafeBehavior>()) {
            strafe = data;
            break;
        }
    }
    REQUIRE(strafe != nullptr);

    // Duel settings: speed [speed, speed], dwell [.08, .3], travel [round2(width*.5), round2(width)]
    CHECK(strafe->speed.min == strafe->speed.max);
    REQUIRE(strafe->dwell.has_value());
    CHECK(strafe->dwell->min == 0.08);
    CHECK(strafe->dwell->max == 0.3);
    CHECK(strafe->travel.min == 1.5); // round2(3.0 * 0.5)
    CHECK(strafe->travel.max == 3.0);

    // Burst and hold must be present for duel.
    REQUIRE(strafe->burst.has_value());
    REQUIRE(strafe->hold.has_value());
    const auto& burst = *strafe->burst;
    const auto& hold = *strafe->hold;

    // Burst: [.45, 2, 5, round2(min(.35,width*.3)), round2(min(.8,width*.5)), .02, .1]
    REQUIRE(burst.size() == 7);
    CHECK(burst[0] == 0.45); // chance to start burst
    CHECK(burst[1] == 2);    // min taps
    CHECK(burst[2] == 5);    // max taps
    CHECK(burst[3] == 0.35); // round2(min(0.35, width*0.3)) = round2(min(0.35, 0.9))
    CHECK(burst[4] == 0.8);  // round2(min(0.8, width*0.5)) = round2(min(0.8, 1.5))
    CHECK(burst[5] == 0.02); // tap pause min
    CHECK(burst[6] == 0.1);  // tap pause max

    // Hold: [.2, .45, 1.1]
    REQUIRE(hold.size() == 3);
    CHECK(hold[0] == 0.2); // chance to hold
    CHECK(hold[1] == 0.45); // min hold duration
    CHECK(hold[2] == 1.1);  // max hold duration

    // Verify the duel fields serialize correctly through JSON.
    const auto doc_json = av::sim::to_json(compiled.doc);
    REQUIRE(doc_json.contains("actors"));
    const auto& actor = doc_json["actors"][0];
    REQUIRE(actor.contains("behaviors"));
    bool found_strafe = false;
    for (const auto& behavior : actor["behaviors"]) {
        if (behavior["kind"] == "strafe") {
            found_strafe = true;
            CHECK(behavior.contains("burst"));
            CHECK(behavior.contains("hold"));
            REQUIRE(behavior["burst"].is_array());
            REQUIRE(behavior["hold"].is_array());
            CHECK(behavior["burst"].size() == 7);
            CHECK(behavior["hold"].size() == 3);
        }
    }
    CHECK(found_strafe);
}


TEST_CASE("Scene shuffle matches upstream for a fixed drill code")
{
    // Expected values come from openVaim v1.5.0 app/drill-shuffle.js shuffleScene(scene, rnd, "TESTCODE").
    av::sim::SceneDoc doc;
    const char* ids[] = {"g1", "g2", "g3", "g4", "g5"};
    nlohmann::json groups = nlohmann::json::array();
    for (const auto* id : ids) {
        av::sim::SceneActor actor;
        actor.id = id;
        doc.actors.push_back(std::move(actor));
        groups.push_back({{"actors", {id}}});
    }
    doc.extras["aimShuffle"] = {{"groups", groups}, {"agentCount", 3}};
    av::sim::drill_detail::Random rng{1};
    const std::string code = "TESTCODE";
    av::sim::drill_detail::apply_scene_shuffle(doc, rng, &code);
    const char* looks[] = {"killjoy", "jett", "skye", "killjoy", "jett"};
    const char* weapons[] = {"vandal", "phantom", "phantom", "phantom", "phantom"};
    for (std::size_t i = 0; i < 5; ++i) {
        CAPTURE(i);
        REQUIRE(doc.actors[i].body.look.has_value());
        CHECK(*doc.actors[i].body.look == looks[i]);
        REQUIRE(doc.actors[i].body.weapon.has_value());
        CHECK(*doc.actors[i].body.weapon == weapons[i]);
    }
}

TEST_CASE("Creator S11a compiles and round trips Mirror, leaveAfter, HP, Dot and shield refill")
{
    StudioDrill drill = av::sim::new_drill("range");
    drill["start"] = {{"x", 0}, {"y", 0}, {"z", 8}, {"facing", 0}};
    drill["round"]["heal"] = false;
    drill["round"]["shield"] = true;
    drill["round"]["shieldAmt"] = 25;

    auto mirror = av::sim::new_bot("mirror", point(2, 0, -6));
    CHECK(av::sim::item_name(drill, mirror) == "Mirror 0");
    CHECK(mirror.at("mirrorSide") == "same");
    CHECK(mirror.at("mirrorDepth") == "toward");
    CHECK(mirror.at("mirrorDelay") == 0);
    CHECK(mirror.at("mirrorReach") == 1);
    mirror["mirrorSide"] = "flip";
    mirror["mirrorDepth"] = "away";
    mirror["mirrorDelay"] = 0.25;
    mirror["mirrorReach"] = 1.5;
    mirror["hp"] = 1000;
    mirror["leaveAfter"] = 2;

    auto dot = av::sim::new_dot(point(-2, 0, -6));
    CHECK(dot.at("dotHp") == 150);
    dot["dotColor"] = "#00FFAA";
    dot["leaveAfter"] = 45; // clamped to 30 at compile

    auto box = av::sim::new_block("box", point(1, 0, -6));
    box["w"] = 1.0;
    box["d"] = 2.0;
    box["h"] = 2.0;

    drill["items"].push_back(mirror);
    drill["items"].push_back(dot);
    drill["items"].push_back(box);

    av::sim::normalize(drill);
    CHECK(av::sim::item_name(drill, drill["items"][0]) == "Mirror 1");

    const auto compiled = av::sim::compile(drill);
    CHECK_FALSE(compiled.doc.rules.healOnKill.value_or(false));
    CHECK(compiled.doc.rules.shieldOnKill == true);
    CHECK(compiled.doc.rules.shieldAmount == doctest::Approx(25.0));

    REQUIRE(compiled.doc.actors.size() == 2);
    const auto& mirrorActor = compiled.doc.actors[0];
    CHECK(mirrorActor.health == doctest::Approx(1000.0));
    CHECK(mirrorActor.leaveAfter == doctest::Approx(2.0));

    const av::sim::ReplayBehavior* replay = nullptr;
    for (const auto& behavior : mirrorActor.behaviors) {
        if (const auto* r = behavior.as<av::sim::ReplayBehavior>()) {
            replay = r;
        }
    }
    REQUIRE(replay != nullptr);
    CHECK(replay->live.value_or(0) == 1);
    CHECK(replay->tx == doctest::Approx(-0.141));
    CHECK(replay->tz == doctest::Approx(0.99));
    CHECK(replay->side == -1);
    CHECK(replay->depth == 1);
    CHECK(replay->lag == doctest::Approx(0.25));
    CHECK(replay->reach == doctest::Approx(1.5));
    CHECK(replay->maxSpeed == doctest::Approx(14.0));
    CHECK(replay->solids.size() == 6);
    CHECK(replay->bounds.size() == 4);
    REQUIRE(replay->gridKey.has_value());
    CHECK(replay->gridKey->starts_with("range:"));

    const auto& dotActor = compiled.doc.actors[1];
    CHECK(dotActor.dotBody.value_or(false));
    CHECK(dotActor.color == "#00ffaa");
    CHECK(dotActor.health == doctest::Approx(150.0));
    CHECK(dotActor.leaveAfter == doctest::Approx(30.0));

    // SceneDoc JSON round trip preserves every new S11a field.
    const auto docJson = av::sim::to_json(compiled.doc);
    const auto reparsed = av::sim::parse_scene_doc(docJson, "s11a-roundtrip");
    CHECK(reparsed.rules.shieldOnKill == true);
    CHECK(reparsed.rules.shieldAmount == doctest::Approx(25.0));
    REQUIRE(reparsed.actors.size() == 2);
    CHECK(reparsed.actors[0].leaveAfter == doctest::Approx(2.0));
    CHECK(reparsed.actors[1].dotBody == true);
    const av::sim::ReplayBehavior* parsedReplay = nullptr;
    for (const auto& behavior : reparsed.actors[0].behaviors) {
        if (const auto* r = behavior.as<av::sim::ReplayBehavior>()) {
            parsedReplay = r;
        }
    }
    REQUIRE(parsedReplay != nullptr);
    CHECK(parsedReplay->live == 1);
    CHECK(parsedReplay->side == -1);
    CHECK(parsedReplay->depth == 1);
    CHECK(parsedReplay->lag == doctest::Approx(0.25));
    CHECK(parsedReplay->reach == doctest::Approx(1.5));
    CHECK(parsedReplay->maxSpeed == doctest::Approx(14.0));
    CHECK(parsedReplay->solids == replay->solids);
    CHECK(parsedReplay->bounds == replay->bounds);
    CHECK(parsedReplay->gridKey == replay->gridKey);

    // Creator import round trip recovers Mirror and shield settings.
    const auto reimported = av::sim::import_drill(
        av::sim::parse_drill(av::sim::export_scenario(drill), "s11a-roundtrip.json"));
    CHECK(reimported.at("round").at("shield") == true);
    CHECK(reimported.at("round").at("shieldAmt") == doctest::Approx(25.0));
    std::vector<nlohmann::json> bots;
    for (const auto& item : reimported.at("items")) {
        if (item.value("kind", "") == "bot") {
            bots.push_back(item);
        }
    }
    REQUIRE(bots.size() == 2);
    const auto& importedMirror = bots.at(0);
    CHECK(importedMirror.at("move") == "mirror");
    CHECK(importedMirror.at("mirrorSide") == "flip");
    CHECK(importedMirror.at("mirrorDepth") == "away");
    CHECK(importedMirror.at("mirrorDelay") == doctest::Approx(0.25));
    CHECK(importedMirror.at("mirrorReach") == doctest::Approx(1.5));
    CHECK(importedMirror.at("hp") == 1000);
    CHECK(importedMirror.at("leaveAfter") == doctest::Approx(2.0));
    CHECK(bots.at(1).at("dotHp") == 150);
    CHECK(bots.at(1).at("dotColor") == "#00ffaa");

    // Existing dot without dotHp compiles to 1 HP; legacy heal without shield enables shieldOnKill.
    StudioDrill legacy = av::sim::new_drill("range");
    legacy["round"]["heal"] = true;
    auto oldDot = av::sim::new_dot(point(0, 0, -4));
    oldDot.erase("dotHp");
    legacy["items"].push_back(oldDot);
    const auto legacyCompiled = av::sim::compile(legacy);
    CHECK(legacyCompiled.doc.rules.shieldOnKill == true);
    CHECK(legacyCompiled.doc.actors[0].health == doctest::Approx(1.0));
    CHECK(legacyCompiled.doc.actors[0].dotBody.value_or(false));

    // Explicit shield = false with heal = true keeps shieldOnKill = false.
    legacy["round"]["shield"] = false;
    const auto noShieldCompiled = av::sim::compile(legacy);
    CHECK(noShieldCompiled.doc.rules.healOnKill == true);
    CHECK(noShieldCompiled.doc.rules.shieldOnKill == false);
}

TEST_CASE("Transparent drill blocks keep pawn collision without rendering")
{
    av::sim::SceneBlock border;
    border.size = {4, 4, .3};
    border.collidable = true;
    border.bulletCollidable = false;
    border.transparent = true;
    av::sim::SceneDoc scene;
    scene.blocks = {border};
    CHECK(av::sim::drill_blocks(scene, false).size() == 12);
    CHECK(av::sim::drill_blocks(scene, true).empty());
    CHECK(av::sim::drill_render_blocks(scene).empty());

    scene.blocks.front().transparent.reset();
    CHECK(av::sim::drill_render_blocks(scene).size() == 12);

    scene.blocks.front().collidable = false;
    CHECK(av::sim::drill_render_blocks(scene).empty());
}

TEST_CASE("Boxyard drill loads with 19 solid crates and 5 starts")
{
    const auto scenario =
        std::filesystem::path(AV_UPSTREAM_DIR) / "scenarios" / "aim-rush-boxyard.json";
    if (!std::filesystem::exists(scenario)) {
        MESSAGE("skipping: upstream scenario missing");
        return;
    }
    const auto drill = av::sim::load_drill(scenario);
    CHECK_FALSE(drill.item.mapId.has_value());
    CHECK_FALSE(drill.doc.environment.map.has_value());
    CHECK(drill.doc.environment.studioArenaSize == doctest::Approx(40.0));
    CHECK(drill.doc.playerSpawns.size() == 4);
    REQUIRE(drill.doc.blocks.size() == 24);

    int crates = 0;
    for (const auto& block : drill.doc.blocks) {
        CHECK(block.collidable);
        CHECK(block.stops_bullets());
        if (block.id.starts_with("block-")) {
            ++crates;
            CHECK(block.surfaceStyle == "crates");
        }
    }
    CHECK(crates == 19);
    CHECK(drill.doc.blocks.front().surfaceStyle == "crates-floor");
    CHECK(drill.doc.blocks.at(1).surfaceStyle == "crates-wall");

    const auto movement_tris = av::sim::drill_blocks(drill.doc, false);
    const auto bullet_tris = av::sim::drill_blocks(drill.doc, true);
    CHECK(movement_tris.size() == 24 * 12);
    CHECK(bullet_tris.size() == 24 * 12);
}

TEST_CASE("Boxyard Creator drill compiles and round trips arena fields")
{
    auto boxyard = av::sim::boxyard_drill();
    CHECK(boxyard.at("place") == "range");
    CHECK(boxyard.at("arena").at("x0") == -18);
    CHECK(boxyard.at("arena").at("x1") == 18);
    CHECK(boxyard.at("arena").at("z0") == -20);
    CHECK(boxyard.at("arena").at("z1") == 20);
    CHECK(boxyard.at("arenaWallHeight") == 4);
    CHECK(boxyard.at("arenaTheme") == "light");
    CHECK(boxyard.at("floorSurface") == "crates");
    CHECK(boxyard.at("wallSurface") == "crates");
    CHECK(boxyard.at("floorTileScale") == doctest::Approx(2.4));
    CHECK(boxyard.at("items").size() == 19);
    CHECK(boxyard.at("start").at("spots").size() == 4);

    const auto compiled_empty = av::sim::compile(boxyard);
    REQUIRE(compiled_empty.doc.blocks.size() == 24);
    CHECK(compiled_empty.doc.blocks.at(0).surfaceStyle == "crates-floor");
    CHECK(compiled_empty.doc.blocks.at(1).surfaceStyle == "crates-wall");
    CHECK(compiled_empty.doc.blocks.at(5).surfaceStyle == "crates");
    CHECK(compiled_empty.doc.blocks.at(5).color == "#b96508");

    boxyard["items"].push_back(av::sim::new_bot("still", {0.0, 0.0, 0.0}));
    const auto exported = av::sim::export_scenario(boxyard);
    const auto parsed = av::sim::parse_drill(exported, "creator-boxyard.json");
    REQUIRE(parsed.doc.blocks.size() == 24);
    CHECK(parsed.doc.environment.studioArenaSize == doctest::Approx(40.0));
    CHECK(parsed.doc.playerSpawns.size() == 4);
    CHECK(parsed.doc.blocks.at(0).surfaceStyle == "crates-floor");
    CHECK(parsed.doc.blocks.at(1).surfaceStyle == "crates-wall");
    CHECK(parsed.doc.blocks.at(5).surfaceStyle == "crates");
    CHECK(parsed.doc.blocks.at(5).color == "#b96508");

    const auto imported = av::sim::import_drill(parsed);
    CHECK(imported.at("arena").at("x0") == -18);
    CHECK(imported.at("arena").at("x1") == 18);
    CHECK(imported.at("arena").at("z0") == -20);
    CHECK(imported.at("arena").at("z1") == 20);
    CHECK(imported.at("arenaWallHeight") == 4);
    CHECK(imported.at("arenaTheme") == "light");
    CHECK(imported.at("floorSurface") == "crates");
    CHECK(imported.at("wallSurface") == "crates");
    CHECK(imported.at("floorTileScale") == doctest::Approx(2.4));
    CHECK(imported.at("items").size() == 20);

    const auto recompiled = av::sim::compile(imported);
    CHECK(av::sim::to_json(recompiled.doc).at("blocks") ==
          av::sim::to_json(parsed.doc).at("blocks"));
}

TEST_CASE("Creator Hunter v1 and v2 round trip, toHunter2 and walk grid")
{
    auto freshHunter = av::sim::new_bot("hunter", point(5, 0, -10));
    CHECK(freshHunter.at("shoots") == "gold");
    CHECK(freshHunter.at("hunterV") == 2);
    CHECK(av::sim::is_hunter2(freshHunter));

    StudioDrill drill = av::sim::new_drill("range");
    drill["start"] = {{"x", 0.0}, {"y", 0.0}, {"z", 8.0}, {"facing", 0.0}};

    // Hunter v1 (wide peek once with jigglePeek, crouch pose, custom stopAt and line)
    auto v1Peek = av::sim::new_bot("hunter", point(6, 0, -12));
    v1Peek["hunterV"] = 1;
    v1Peek["hunterFight"] = "peek";
    v1Peek["hunterJiggle2"] = "jiggle";
    v1Peek["hunterPose"] = "crouch";
    v1Peek["hunterLine"] = {{"a", {{"x", -4.0}, {"z", 2.0}}}, {"b", {{"x", 4.0}, {"z", 2.0}}}};
    v1Peek["hunterStop"] = {{"x", 2.5}, {"z", -3.5}};
    CHECK_FALSE(av::sim::is_hunter2(v1Peek));

    // Hunter v1 (swing + A-D, custom holdRange and jiggle)
    auto v1Ad = av::sim::new_bot("hunter", point(-6, 0, -12));
    v1Ad["hunterV"] = 1;
    v1Ad["hunterFight"] = true;
    v1Ad["hunterHold"] = 14;
    v1Ad["hunterJiggle"] = 1.25;
    v1Ad["hunterPose"] = "jump";

    // Hunter v1 (run in)
    auto v1Rush = av::sim::new_bot("hunter", point(0, 0, -16));
    v1Rush["hunterV"] = 1;
    v1Rush["hunterFight"] = "rush";

    // Hunter v2 with custom dots, vias, moves, after, fights, chaos
    auto v2 = av::sim::new_bot("hunter", point(4, 0, -14));
    v2["hunterDots"] = {{{"x", 1.5}, {"z", -2.0}}, {{"x", -1.5}, {"z", -3.0}}};
    v2["hunterVias"] = {{{"x", 3.0}, {"z", -8.0}}};
    v2["hunterMoves"] = {"wide", "jump"};
    v2["hunterAfter"] = {"repeek", "push"};
    v2["hunterFights"] = {"ad", "crouch"};
    v2["hunterChaos"] = 35;

    drill["items"].push_back(v1Peek);
    drill["items"].push_back(v1Ad);
    drill["items"].push_back(v1Rush);
    drill["items"].push_back(v2);

    const auto exported = av::sim::export_scenario(drill);
    const auto reparsed = av::sim::parse_drill(exported, "s11b-hunter-roundtrip.json");
    const auto docJson = av::sim::to_json(reparsed.doc);
    const auto reparsed2 = av::sim::parse_scene_doc(docJson, "s11b-hunter-reparse");
    REQUIRE(reparsed2.actors.size() == 4);

    auto getReplay = [](const av::sim::SceneActor& actor) {
        const av::sim::ReplayBehavior* out = nullptr;
        for (const auto& b : actor.behaviors) {
            if (const auto* r = b.as<av::sim::ReplayBehavior>()) {
                out = r;
            }
        }
        return out;
    };

    const auto* rPeek = getReplay(reparsed2.actors[0]);
    REQUIRE(rPeek != nullptr);
    CHECK(rPeek->live == 2);
    CHECK_FALSE(rPeek->hv.has_value());
    CHECK(rPeek->fight == 2);
    CHECK(rPeek->jigglePeek == "jiggle");
    CHECK(rPeek->pose == "crouch");
    REQUIRE(rPeek->stopAt.has_value());
    CHECK(rPeek->stopAt->x == doctest::Approx(2.5));
    CHECK(rPeek->stopAt->z == doctest::Approx(-3.5));
    REQUIRE(rPeek->peekA.has_value());
    REQUIRE(rPeek->peekB.has_value());

    const auto* rRush = getReplay(reparsed2.actors[2]);
    REQUIRE(rRush != nullptr);
    CHECK(rRush->fight == 3);
    CHECK(rRush->leakRange == doctest::Approx(1.3));
    CHECK(rRush->closeRange == doctest::Approx(0.9));

    const auto* rV2 = getReplay(reparsed2.actors[3]);
    REQUIRE(rV2 != nullptr);
    CHECK(rV2->live == 2);
    CHECK(rV2->hv == 2);
    CHECK(rV2->dots.size() == 2);
    CHECK(rV2->vias.size() == 1);
    CHECK(rV2->moves == std::vector<std::string>{"wide", "jump"});
    CHECK(rV2->after == std::vector<std::string>{"repeek", "push"});
    CHECK(rV2->fights == std::vector<std::string>{"ad", "crouch"});
    CHECK(rV2->chaos == doctest::Approx(0.35));

    // Creator import recovers both v1 and v2 Hunters faithfully.
    const auto imported = av::sim::import_drill(reparsed);
    REQUIRE(imported.at("items").size() == 4);
    const auto& impPeek = imported["items"][0];
    CHECK(impPeek.at("move") == "hunter");
    CHECK(impPeek.at("hunterV") == 1);
    CHECK(impPeek.at("hunterFight") == "peek");
    CHECK(impPeek.at("hunterJiggle2") == "jiggle");
    CHECK(impPeek.at("hunterPose") == "crouch");
    CHECK(impPeek.at("hunterStop").at("x") == doctest::Approx(2.5));
    CHECK(impPeek.at("hunterLine").is_object());

    const auto& impAd = imported["items"][1];
    CHECK(impAd.at("hunterV") == 1);
    CHECK(impAd.at("hunterFight") == true);
    CHECK(impAd.at("hunterHold") == doctest::Approx(14.0));
    CHECK(impAd.at("hunterJiggle") == doctest::Approx(1.25));
    CHECK(impAd.at("hunterPose") == "jump");

    const auto& impRush = imported["items"][2];
    CHECK(impRush.at("hunterFight") == "rush");

    const auto& impV2 = imported["items"][3];
    CHECK(impV2.at("move") == "hunter");
    CHECK(impV2.at("hunterV") == 2);
    CHECK(impV2.at("hunterDots").size() == 2);
    CHECK(impV2.at("hunterVias").size() == 1);
    CHECK(impV2.at("hunterMoves") == nlohmann::json::array({"wide", "jump"}));
    CHECK(impV2.at("hunterAfter") == nlohmann::json::array({"repeek", "push"}));
    CHECK(impV2.at("hunterFights") == nlohmann::json::array({"ad", "crouch"}));
    CHECK(impV2.at("hunterChaos") == 35);

    // to_hunter2 preserves v1 stop spot and fight style.
    StudioDrill switched = v1Peek;
    av::sim::to_hunter2(switched);
    CHECK(av::sim::is_hunter2(switched));
    CHECK(switched.at("hunterDots").size() == 1);
    CHECK(switched.at("hunterDots")[0].at("x") == doctest::Approx(2.5));
    CHECK(switched.at("hunterMoves") == nlohmann::json::array({"jiggle"}));
    CHECK(switched.at("hunterAfter") == nlohmann::json::array({"hold"}));
    CHECK(switched.at("hunterFights") == nlohmann::json::array({"crouch"}));

    // Walk grid compile + packWalk + unpackWalk + walkFloor on a two-level sloped map.
    StudioDrill mapDrill = av::sim::new_drill("canyon");
    mapDrill["start"] = {{"x", 0.0}, {"y", 0.0}, {"z", 4.0}, {"facing", 0.0}};
    auto mapHunter = av::sim::new_bot("hunter", point(0, 0, -4));
    mapDrill["items"].push_back(mapHunter);
    av::sim::StudioLevels levels;
    levels.at = [](double x, double z) -> std::vector<double> {
        // Sloped ramp from z = 4 (y = 0) down to z = -4 (y = -0.8), blocked outside |x| > 5 or |z| > 8.
        if (std::abs(x) > 5.0 || std::abs(z) > 8.0) {
            return {};
        }
        // Gap simulating a waist/chest wall segment around (0, 0).
        if (std::abs(x) < 1.0 && std::abs(z) < 0.6) {
            return {};
        }
        return {std::round((z - 4.0) * 0.1 * 100.0) / 100.0};
    };
    const auto grid = av::sim::hunter_map_grid(mapDrill, mapHunter, levels);
    REQUIRE(grid.has_value());
    CHECK(grid->cells > 20);
    const auto packed = av::sim::pack_walk(*grid);
    const auto unpacked = av::sim::unpack_walk(packed);
    CHECK(unpacked.w == grid->w);
    CHECK(unpacked.h == grid->h);
    const auto floorStart = av::sim::walk_floor(unpacked, 0.0, 3.0);
    REQUIRE(floorStart.has_value());
    CHECK(*floorStart == doctest::Approx(-0.1).epsilon(0.05));
    CHECK_FALSE(av::sim::walk_floor(unpacked, 0.0, 0.0).has_value());

    const auto compiledWalk = av::sim::compile(mapDrill, 1, {}, levels);
    const auto* rMap = getReplay(compiledWalk.doc.actors[0]);
    REQUIRE(rMap != nullptr);
    REQUIRE(rMap->walk.has_value());
    REQUIRE(rMap->gridKey.has_value());
    CHECK(rMap->gridKey->find(":w") != std::string::npos);

    // Creator Play uses the exported scenario, not the direct compile result.
    const auto exportedMap = av::sim::export_scenario(mapDrill, 1, {}, levels);
    const auto parsedMap = av::sim::parse_scene_doc(exportedMap["scene"]["doc"], "hunter-map-export");
    const auto* exportedReplay = getReplay(parsedMap.actors[0]);
    REQUIRE(exportedReplay != nullptr);
    REQUIRE(exportedReplay->walk.has_value());
    REQUIRE(exportedReplay->gridKey.has_value());
    CHECK(exportedReplay->gridKey->find(":w") != std::string::npos);
}

TEST_CASE("sim_studio: bots with no look are drawn as a stable random agent")
{
    std::set<std::string_view> seen;
    for (std::uint32_t actor = 1; actor <= 200; ++actor) {
        const auto agent = av::sim::random_drill_agent(7, actor);
        CHECK(agent == av::sim::random_drill_agent(7, actor));
        CHECK(agent != "bot");
        seen.insert(agent);
    }
    CHECK(seen.size() > 20);
}

TEST_CASE("sim_studio: every random drill agent has a body pack")
{
    const auto packs = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "content/agents";
    if (!std::filesystem::exists(packs / "default.pack")) {
        MESSAGE("agent packs are not installed");
        return;
    }
    std::set<std::string_view> seen;
    for (std::uint32_t actor = 0; actor < 5000; ++actor)
        seen.insert(av::sim::random_drill_agent(7, actor));
    CHECK(seen.size() == 29); // every name in kAgents
    for (const auto agent : seen) {
        CAPTURE(agent);
        // The renderer draws "phoenix" with default.pack.
        const auto pack = agent == "phoenix" ? std::string("default") : std::string(agent);
        CHECK(std::filesystem::exists(packs / (pack + ".pack")));
    }
}
