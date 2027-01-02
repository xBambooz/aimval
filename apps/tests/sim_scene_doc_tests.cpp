#include <doctest/doctest.h>

#include "av/core/json.hpp"
#include "av/sim/scene_doc.hpp"
#include "av/sim/studio.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Fixtures are synthetic and carry no Riot content. The upstream corpus test
// reads the read-only clone when it is present.

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

const fs::path scratch = fs::path(AV_TEST_SCRATCH) / "sim_scene_doc";

const char* kFixture = R"json({
 "item": {
  "name": "Fixture drill",
  "description": "Synthetic fixture, no map geometry.",
  "type": "aim",
  "mapId": null,
  "shareCode": "0123456789abcdef",
  "sceneKey": "set-0123456789abcdef",
  "sort": 0,
  "featured": false,
  "status": 1,
  "playCount": 0,
  "parSeconds": null,
  "docBytes": 4096,
  "createTime": "2026-12-02 00:00:00",
  "updateTime": "2026-12-02 00:00:00"
 },
 "scene": {
  "authorNickname": "Fixture",
  "authorUid": "fixture-uid",
  "blockCount": 1,
  "description": "Synthetic fixture, no map geometry.",
  "doc": {
   "schemaVersion": 2,
   "meta": { "id": "scene-fixture", "name": "Fixture drill", "seed": 7, "createdAt": 0 },
   "environment": {
    "skyColor": "#111820", "fogNear": 14, "fogFar": 33,
    "ambientIntensity": 1.55, "keyLightIntensity": 2.2,
    "fogEnabled": false, "map": null
   },
   "blocks": [
    { "id": "ground", "shape": "plane",
      "position": { "x": 0, "y": 0, "z": 0 }, "rotationY": 0,
      "size": { "x": 40, "y": 0.4, "z": 40 },
      "color": "#18222b", "collidable": true }
   ],
   "playerSpawn": { "position": { "x": 1, "y": 0, "z": 2 }, "yaw": 1.5 },
   "spawners": [
    { "id": "spawner-1", "kind": "fixed", "actorTemplateId": "actor-1",
      "position": { "x": 3, "y": 0, "z": 4 }, "size": { "x": 0, "y": 0, "z": 0 },
      "maxAlive": 1, "spawnDelay": [0.2, 0.5],
      "faceTarget": true, "groundSnap": true, "name": "Spawn 1" }
   ],
   "actors": [
    { "id": "actor-1", "name": "Target",
      "body": { "shape": "humanoid", "headSize": 1, "bodyWidth": 0.44,
                "bodyHeight": 0, "weapon": "vandal", "look": "jett" },
      "color": "#ff4655",
      "behaviors": [
       { "kind": "respawn", "delay": [0.4, 0.9], "mode": "never" },
       { "kind": "shooter", "difficulty": "hard", "reaction": [0.2, 0.4],
         "cadence": "weapon", "aimErrorDeg": 2.5, "maxRangeM": 40,
         "engage": "stop", "resumeDelay": [1, 2] },
       { "kind": "cross",
         "waypoints": [ { "x": 0, "y": 1, "z": 0 }, { "x": 5, "y": 1, "z": 0 } ],
         "speed": 4, "interval": [1, 2], "killImmediate": false, "respawn": true,
         "counterStrafe": true, "pauses": [ { "at": 1, "wait": 0.5 } ],
         "legSpeeds": [ { "at": 1, "speed": 4.5 } ],
         "flashStops": [ { "at": 1, "target": { "x": 1, "y": 2, "z": 3 },
                           "wait": 0.7, "agent": "kayo" } ] },
       { "kind": "strafe", "speed": [3, 4], "travel": [1, 2], "dwell": [0.2, 0.3],
         "tap": [0.35, 0.5, 1.2], "counterStrafe": true },
       { "kind": "path",
         "waypoints": [ { "x": 0, "y": 1, "z": 0 }, { "x": 2, "y": 1, "z": 2 } ],
         "speed": 3, "loop": true, "pauses": [ { "at": 1, "wait": 0.2 } ] },
       { "kind": "replay", "hz": 30, "playback": "loop", "hold": "move",
         "fireWhen": "mine", "randomStart": false, "speed": 1,
         "frames": [0, 0, 0, 0, 0, 0], "smokes": [1, 2, 3, 4] },
       { "kind": "jump", "height": 0.6, "interval": [2, 4], "playerGravity": true }
      ] }
   ],
   "rules": {
    "duration": 60, "scoring": "clicking", "weapon": "vandal",
    "playerMovable": true, "fireMode": "hold", "playerDeath": "endRound",
    "spawnerPick": { "pool": ["spawner-1"], "count": 1 }
   }
  }
 }
})json";

json fixture()
{
    return json::parse(kFixture);
}

void write_fixture(const fs::path& path, std::string_view text)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    REQUIRE(file.good());
}

void check_error(const json& file, const std::string& drill, const std::string& field,
    const std::string& contains)
{
    try {
        const auto parsed = av::sim::parse_drill(file, drill);
        (void)parsed;
    } catch (const av::sim::SceneDocError& error) {
        CHECK(error.drill() == drill);
        CHECK(error.field() == field);
        CHECK_MESSAGE(std::string(error.what()).find(contains) != std::string::npos, error.what());
        return;
    }
    FAIL("expected a SceneDocError for " << field);
}

fs::path upstream_scenarios()
{
    if (const char* env = std::getenv("AIMVAL_UPSTREAM")) {
        return fs::path(env) / "scenarios";
    }
    return fs::path(AV_UPSTREAM_DIR) / "scenarios";
}

} // namespace

TEST_CASE("Scene doc keeps identity, ranges and every behavior kind")
{
    const auto drill = av::sim::parse_drill(fixture(), "fixture-drill.json");
    CHECK(drill.item.name == "Fixture drill");
    CHECK(drill.item.type == av::sim::DrillType::aim);
    CHECK_FALSE(drill.item.mapId.has_value());
    CHECK(drill.scene.authorNickname == "Fixture");
    CHECK(drill.doc.schemaVersion == 2);
    CHECK(drill.doc.meta.seed == 7);
    CHECK(drill.doc.empty_arena());
    CHECK_FALSE(drill.doc.environment.fog_enabled());
    CHECK(drill.doc.environment.legacy_lighting());

    REQUIRE(drill.doc.blocks.size() == 1);
    CHECK(drill.doc.blocks[0].shape == av::sim::BlockShape::plane);
    CHECK(drill.doc.blocks[0].collidable);
    CHECK(drill.doc.blocks[0].stops_bullets());

    REQUIRE(drill.doc.spawners.size() == 1);
    CHECK(drill.doc.spawners[0].kind == av::sim::SpawnerKind::fixed);
    CHECK(drill.doc.spawners[0].spawnDelay.min == doctest::Approx(0.2));
    CHECK(drill.doc.spawners[0].spawnDelay.max == doctest::Approx(0.5));

    REQUIRE(drill.doc.actors.size() == 1);
    const auto& actor = drill.doc.actors[0];
    CHECK(actor.body.shape == av::sim::BodyShape::humanoid);
    CHECK(actor.body.hitbox_scale() == doctest::Approx(1.0));
    CHECK(actor.body.animation_motion() == "stand");
    REQUIRE(actor.behaviors.size() == 7);
    CHECK(actor.behaviors[0].kind == av::sim::BehaviorKind::respawn);
    const auto* respawn = actor.behaviors[0].as<av::sim::RespawnBehavior>();
    REQUIRE(respawn != nullptr);
    CHECK_FALSE(respawn->respawns());
    CHECK(respawn->delay.min == doctest::Approx(0.4));
    CHECK(respawn->delay.max == doctest::Approx(0.9));

    const auto* shooter = actor.behaviors[1].as<av::sim::ShooterBehavior>();
    REQUIRE(shooter != nullptr);
    CHECK(shooter->difficulty == "hard");
    CHECK(shooter->reaction.max == doctest::Approx(0.4));
    REQUIRE(shooter->resumeDelay.has_value());
    CHECK(shooter->resumeDelay->max == doctest::Approx(2.0));

    const auto* cross = actor.behaviors[2].as<av::sim::CrossBehavior>();
    REQUIRE(cross != nullptr);
    REQUIRE(cross->waypoints.size() == 2);
    CHECK(cross->waypoints[1].x == doctest::Approx(5.0));
    REQUIRE(cross->pauses.size() == 1);
    CHECK(cross->pauses[0].at == doctest::Approx(1.0));
    REQUIRE(cross->flashStops.size() == 1);
    CHECK(cross->flashStops[0].agent == "kayo");

    const auto* strafe = actor.behaviors[3].as<av::sim::StrafeBehavior>();
    REQUIRE(strafe != nullptr);
    REQUIRE(strafe->tap.has_value());
    CHECK(strafe->tap->size() == 3);

    const auto* path = actor.behaviors[4].as<av::sim::PathBehavior>();
    REQUIRE(path != nullptr);
    CHECK(path->loop);
    CHECK(path->waypoints.size() == 2);

    const auto* replay = actor.behaviors[5].as<av::sim::ReplayBehavior>();
    REQUIRE(replay != nullptr);
    CHECK(replay->hz == doctest::Approx(30.0));
    CHECK(replay->frames.size() == 6);
    CHECK(replay->smokes.size() == 4);

    const auto* jump = actor.behaviors[6].as<av::sim::JumpBehavior>();
    REQUIRE(jump != nullptr);
    CHECK(jump->interval.max == doctest::Approx(4.0));
    CHECK(jump->playerGravity.value_or(false));

    REQUIRE(drill.doc.rules.spawnerPick.has_value());
    CHECK(drill.doc.rules.spawnerPick->pool.size() == 1);
    CHECK(drill.doc.rules.spawnerPick->count == 1);

    const auto dumped = av::sim::to_json(drill.doc);
    const auto reloaded = av::sim::parse_scene_doc(dumped, "fixture-drill.json");
    CHECK(reloaded.actors[0].behaviors.size() == 7);
    CHECK(reloaded.spawners[0].spawnDelay.max == doctest::Approx(0.5));
    CHECK(reloaded.rules.spawnerPick->pool[0] == "spawner-1");
}

TEST_CASE("copycat replay fields round trip and reject malformed strides")
{
    auto file = fixture();
    auto& replay = file["scene"]["doc"]["actors"][0]["behaviors"][5];
    replay["moves"] = {1, 2, 3, 4};
    replay["agent"] = "raze";
    replay["rz"] = {1, 2, 3, 4, 5, 6, 7, 8};
    const auto drill = av::sim::parse_drill(file, "copycat.json");
    const auto dumped = av::sim::to_json(drill.doc);
    const auto& output = dumped["actors"][0]["behaviors"][5];
    CHECK(output["moves"] == replay["moves"]);
    CHECK(output["agent"] == replay["agent"]);
    CHECK(output["rz"] == replay["rz"]);
    replay["moves"] = {"left", "right"};
    const auto legacy = av::sim::parse_drill(file, "copycat.json");
    CHECK(av::sim::to_json(legacy.doc)["actors"][0]["behaviors"][5]["moves"] == replay["moves"]);
    replay["moves"] = {1, "left", 3, 4};
    check_error(file, "copycat.json", "scene.doc.actors[0].behaviors[5].moves[1]", "number");
    for (double value : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        replay["moves"] = {1, 2, value, 4};
        check_error(file, "copycat.json", "scene.doc.actors[0].behaviors[5].moves", "finite numbers");
        replay["moves"] = {1, 2, 3, 4};
        replay["rz"] = {1, 2, 3, value, 5, 6, 7, 8};
        check_error(file, "copycat.json", "scene.doc.actors[0].behaviors[5].rz", "finite numbers");
        replay["rz"] = {1, 2, 3, 4, 5, 6, 7, 8};
    }
    replay["moves"] = {1, 2, 3};
    check_error(file, "copycat.json", "scene.doc.actors[0].behaviors[5].moves", "four numbers");
    replay["moves"] = {1, 2, 3, 4, 5, 6, 7, 8};
    check_error(file, "copycat.json", "scene.doc.actors[0].behaviors[5].moves", "four numbers");
    replay["moves"] = {1, 2, 3, 4};
    replay["rz"] = {1, 2, 3};
    check_error(file, "copycat.json", "scene.doc.actors[0].behaviors[5].rz", "eight numbers");
}

TEST_CASE("Scene doc round trips the agent and abilities overrides")
{
    auto file = fixture();
    file["scene"]["doc"]["rules"]["agent"] = "chamber";
    file["scene"]["doc"]["rules"]["abilities"] = false;
    const auto drill = av::sim::parse_drill(file, "agent-override.json");
    REQUIRE(drill.doc.rules.agent.has_value());
    CHECK(*drill.doc.rules.agent == "chamber");
    REQUIRE(drill.doc.rules.abilities.has_value());
    CHECK_FALSE(*drill.doc.rules.abilities);

    const auto dumped = av::sim::to_json(drill.doc);
    CHECK(dumped.at("rules").at("agent") == "chamber");
    CHECK(dumped.at("rules").at("abilities") == false);
    const auto reloaded = av::sim::parse_scene_doc(dumped, "agent-override.json");
    REQUIRE(reloaded.rules.agent.has_value());
    CHECK(*reloaded.rules.agent == "chamber");
    REQUIRE(reloaded.rules.abilities.has_value());
    CHECK_FALSE(*reloaded.rules.abilities);
}

TEST_CASE("Iso and Reyna scene agent overrides round trip")
{
    for (const char* agent : {"reyna", "iso", "raze"}) {
        auto file = fixture();
        file["scene"]["doc"]["rules"]["agent"] = agent;
        const auto drill = av::sim::parse_drill(file, "agent-override.json");
        REQUIRE(drill.doc.rules.agent.has_value());
        CHECK(*drill.doc.rules.agent == agent);

        const auto dumped = av::sim::to_json(drill.doc);
        CHECK(dumped.at("rules").at("agent") == agent);
        const auto reloaded = av::sim::parse_scene_doc(dumped, "agent-override.json");
        REQUIRE(reloaded.rules.agent.has_value());
        CHECK(*reloaded.rules.agent == agent);
    }
}

TEST_CASE("Scene doc may be stored as a JSON string")
{
    auto file = fixture();
    const auto doc = file["scene"]["doc"];
    file["scene"]["doc"] = doc.dump();
    const auto drill = av::sim::parse_drill(file, "string-doc.json");
    CHECK(drill.doc.actors.size() == 1);
    CHECK(drill.doc.rules.duration == doctest::Approx(60.0));
}

TEST_CASE("Shipped scenario lookup falls back to content layers")
{
    const auto root = scratch / "shipped-lookup";
    const auto name = "aimval-test-shipped-lookup-unique.json";
    const auto upstream = root / ".upstream/open-aim/scenarios" / name;
    const auto layered = root / "data/overrides/scenarios" / name;
    fs::create_directories(upstream.parent_path());
    fs::create_directories(layered.parent_path());
    fs::remove(upstream);
    auto value = fixture();
    value["item"]["name"] = "Layered";
    std::ofstream(layered) << value.dump();
    CHECK(av::sim::load_shipped_drill(root / "data", name).item.name == "Layered");
    value["item"]["name"] = "Upstream";
    std::ofstream(upstream) << value.dump();
    CHECK(av::sim::load_shipped_drill(root / "data", name).item.name == "Upstream");
    fs::remove(upstream);
    fs::remove(layered);
    CHECK_THROWS_WITH(av::sim::load_shipped_drill(root / "data", name),
                      "Missing scenario: aimval-test-shipped-lookup-unique.json");
}

TEST_CASE("Repeat stock loads isolate launch edits and recheck the source and patch")
{
    const auto root = scratch / "repeat-stock";
    const auto data = root / "data";
    const auto name = "aimval-test-repeat-stock.json";
    const auto file = root / ".upstream/open-aim/scenarios" / name;
    auto value = fixture();
    write_fixture(file, value.dump());
    const auto stamp = fs::last_write_time(file);
    auto first = av::sim::load_shipped_drill(data, name);
    first.doc.actors.clear();
    CHECK(av::sim::load_shipped_drill(data, name).doc.actors.size() == 1);

    value["item"]["name"] = "Changed drill";
    write_fixture(file, value.dump());
    fs::last_write_time(file, stamp);
    CHECK(av::sim::load_shipped_drill(data, name).item.name == "Changed drill");
    const auto other = root / "other";
    write_fixture(other / "drills/stock-updates.json", R"({"aimval-test-repeat-stock":[
        {"op":"replace","path":"/item/name","value":"Patched drill"}]})");
    CHECK(av::sim::load_shipped_drill(other, name).item.name == "Patched drill");
    CHECK(av::sim::load_shipped_drill(data, name).item.name == "Changed drill");
    write_fixture(file, "{");
    CHECK_THROWS_AS(av::sim::load_shipped_drill(data, name), json::parse_error);
}

TEST_CASE("Shipped stock updates are guarded and exclude custom paths")
{
    const auto root = scratch / "stock-updates";
    const auto data = root / "data";
    const auto upstream = root / ".upstream/open-aim/scenarios";
    const auto custom = data / "overrides/scenarios";
    const auto name = "aimval-test-stock-update-unique.json";
    auto value = fixture();
    write_fixture(upstream / name, value.dump());
    write_fixture(custom / name, value.dump());
    const json patches = {{"aimval-test-stock-update-unique", json::array({
        {{"op", "test"}, {"path", "/item/name"}, {"value", "Fixture drill"}},
        {{"op", "replace"}, {"path", "/item/name"}, {"value", "Updated"}},
        {{"op", "test"}, {"path", "/item/status"}, {"value", 1}},
        {{"op", "replace"}, {"path", "/item/status"}, {"value", 2}},
        {{"op", "add"}, {"path", "/item/newField"}, {"value", true}}
    })}};
    write_fixture(data / "drills/stock-updates.json", patches.dump());
    {
        const auto installed_data = root / "installed/versions/slot/data";
        const auto installed_upstream = root / "installed/content/upstream";
        const auto source = installed_upstream / "scenarios" / name;
        write_fixture(installed_data / "drills/stock-updates.json", patches.dump());
        write_fixture(source, value.dump());
        struct RestoreUpstream {
            std::string previous;
            bool existed;
            RestoreUpstream() : existed(std::getenv("AIMVAL_UPSTREAM") != nullptr) {
                if (existed) previous = std::getenv("AIMVAL_UPSTREAM");
            }
            ~RestoreUpstream() {
#ifdef _WIN32
                _putenv_s("AIMVAL_UPSTREAM", existed ? previous.c_str() : "");
#else
                if (existed) setenv("AIMVAL_UPSTREAM", previous.c_str(), 1);
                else unsetenv("AIMVAL_UPSTREAM");
#endif
            }
        } restore;
#ifdef _WIN32
        REQUIRE(_putenv_s("AIMVAL_UPSTREAM", installed_upstream.string().c_str()) == 0);
#else
        REQUIRE(setenv("AIMVAL_UPSTREAM", installed_upstream.string().c_str(), 1) == 0);
#endif
        CHECK(av::sim::load_shipped_drill(installed_data, name).item.name == "Updated");
        CHECK(av::read_json(source) == value);
    }
    CHECK(av::sim::load_shipped_drill(data, name).item.name == "Updated");
    CHECK(av::sim::load_drill(custom / name).item.name == "Fixture drill");
    value["item"]["status"] = 0;
    write_fixture(upstream / name, value.dump());
    CHECK_THROWS(av::sim::load_shipped_drill(data, name));
    CHECK(av::read_json(upstream / name)["item"]["name"] == "Fixture drill");
    value["item"]["status"] = 1;
    value["item"]["newField"] = false;
    write_fixture(upstream / name, value.dump());
    CHECK_THROWS(av::sim::load_shipped_drill(data, name));
    fs::remove(upstream / name);
    CHECK(av::sim::load_shipped_drill(data, name).item.name == "Fixture drill");
    CHECK_THROWS(av::sim::load_shipped_drill(data, "../other.json"));
}

TEST_CASE("All shipped stock updates load against upstream")
{
    if (!fs::is_directory(upstream_scenarios())) {
        std::cout << "skipped: upstream clone not found" << std::endl;
        return;
    }
    const auto data = fs::path(AV_TEST_SOURCE_ROOT) / "data";
    const auto patches = av::read_json(data / "drills/stock-updates.json");
    REQUIRE(patches.size() == 43);
    size_t completed = 0;
    for (auto it = patches.begin(); it != patches.end(); ++it) {
        CAPTURE(it.key());
        const auto filename = it.key() + ".json";
        const auto loaded = av::sim::load_shipped_drill(data, filename);
        const auto expected = av::sim::parse_drill(av::read_json(upstream_scenarios() / filename).patch(it.value()), filename);
        CHECK(av::sim::to_json(loaded.doc) == av::sim::to_json(expected.doc));
        if (it.key() == "abyss-mid-to-b-pre-aim-easy") {
            REQUIRE(loaded.doc.spawners.size() > 9);
            CHECK(loaded.doc.spawners[9].position.x == doctest::Approx(-2.44));
        }
        if (it.key() == "split-b-retake-via-heaven-easy") {
            REQUIRE(loaded.doc.actors.size() == 2);
            for (const auto& actor : loaded.doc.actors) {
                REQUIRE(actor.behaviors.size() == 2);
                const auto* shooter = actor.behaviors[1].as<av::sim::ShooterBehavior>();
                REQUIRE(shooter != nullptr);
                CHECK(shooter->difficulty == "hard");
                CHECK(shooter->reaction.min == doctest::Approx(.42));
                CHECK(shooter->reaction.max == doctest::Approx(.52));
                CHECK(shooter->aimErrorDeg == doctest::Approx(3.5));
            }
        }
        ++completed;
    }
    std::cout << "completed stock updates: " << completed << std::endl;
}

TEST_CASE("Workshop downloads use the same file contract as Creator imports")
{
    // The Workshop HTTP test checks its response against this same file.
    const auto path = fs::path(AV_TEST_SOURCE_ROOT) / "apps/tests/fixtures/workshop-drill.json";
    const auto file = av::sim::load_drill(path);
    CHECK(file.item.type == av::sim::DrillType::basic);
    CHECK(file.item.status == 1);
    CHECK(file.item.sceneKey == "set-" + file.item.shareCode);
    CHECK(file.scene.description == file.item.description);
    CHECK(file.doc.spawners.size() == 1);
    CHECK(file.doc.actors.size() == 1);
    CHECK(file.warnings.empty());

    auto drill = av::sim::import_drill(file);
    REQUIRE(drill.at("items").size() == 1);
    const auto& circle = drill.at("items").at(0);
    CHECK(av::sim::is_dot(circle));
    CHECK(circle.at("form") == "dot");
    CHECK(circle.at("dotColor") == "#ff5566");
    CHECK(circle.at("back") == false);
    const auto saved = av::sim::export_creator_draft(drill);
    const auto reopened = av::sim::import_creator_draft(saved);
    const auto play = av::sim::parse_drill(av::sim::export_scenario(reopened), "circle.json");
    REQUIRE(play.doc.actors.size() == 1);
    const auto& actor = play.doc.actors.front();
    CHECK(actor.body.shape == av::sim::BodyShape::sphere);
    CHECK(actor.dotBody.value_or(false));
    CHECK(actor.color == file.doc.actors.front().color);
    CHECK(actor.body.radius == file.doc.actors.front().body.radius);
    REQUIRE(play.doc.spawners.size() == 1);
    const auto& center = play.doc.spawners.front().position;
    CHECK(center.x == doctest::Approx(1.0));
    CHECK(center.y == doctest::Approx(0.0));
    CHECK(center.z == doctest::Approx(5.0));
    const auto round_trip = av::sim::import_drill(play);
    CHECK(av::sim::is_dot(round_trip.at("items").at(0)));
    CHECK(round_trip.at("items").at(0).at("back") == false);

    // An explicit size change must supersede the imported non-preset radius.
    drill["items"][0]["dotSize"] = "small";
    const auto resized = av::sim::compile(drill);
    REQUIRE(resized.doc.actors.size() == 1);
    CHECK(resized.doc.actors.front().body.radius.value_or(0.0) == doctest::Approx(0.12));

    auto zone = file;
    zone.doc.actors.front().name = "Targets 1";
    const auto targets = av::sim::import_drill(zone);
    CHECK(targets.at("items").at(0).at("kind") == "targets");
    zone.doc.actors.front().dotBody = true; // explicit form wins over a renamed Dot
    const auto marked = av::sim::import_drill(zone);
    CHECK(av::sim::is_dot(marked.at("items").at(0)));
}

TEST_CASE("A drill file loads from disk")
{
    const auto path = scratch / "fixture-drill.json";
    write_fixture(path, kFixture);
    const auto drill = av::sim::load_drill(path);
    CHECK(drill.source == "fixture-drill.json");
    CHECK(drill.doc.spawners.size() == 1);
}

TEST_CASE("Unknown schema version names the drill and field")
{
    auto file = fixture();
    file["scene"]["doc"]["schemaVersion"] = 3;
    check_error(file, "future.json", "scene.doc.schemaVersion", "unsupported scene version 3");
}

TEST_CASE("Unknown behavior kind names the drill and field")
{
    auto file = fixture();
    file["scene"]["doc"]["actors"][0]["behaviors"][2]["kind"] = "dance";
    check_error(file, "creator.json", "scene.doc.actors[0].behaviors[2].kind",
        "unknown behavior kind \"dance\"");
}

TEST_CASE("Spawner templates, spawner pick pools and map ids are validated")
{
    auto missingTemplate = fixture();
    missingTemplate["scene"]["doc"]["spawners"][0]["actorTemplateId"] = "actor-9";
    check_error(missingTemplate, "template.json", "scene.doc.spawners[0].actorTemplateId",
        "does not exist");

    auto stalePool = fixture();
    stalePool["scene"]["doc"]["rules"]["spawnerPick"]["pool"][0] = "spawner-9";
    const auto withStalePool = av::sim::parse_drill(stalePool, "pool.json");
    REQUIRE(withStalePool.warnings.size() == 1);
    CHECK(withStalePool.warnings[0].field == "scene.doc.rules.spawnerPick.pool[0]");
    CHECK(withStalePool.warnings[0].message.find("does not exist") != std::string::npos);

    auto badItemMap = fixture();
    badItemMap["item"]["mapId"] = "nowhere";
    check_error(badItemMap, "map.json", "item.mapId", "unknown map");

    auto badDocMap = fixture();
    badDocMap["scene"]["doc"]["environment"]["map"] = "nowhere";
    check_error(badDocMap, "map-doc.json", "scene.doc.environment.map", "unknown map");

    auto knownMap = fixture();
    knownMap["item"]["mapId"] = "ascent";
    knownMap["scene"]["doc"]["environment"]["map"] = "ascent";
    const auto ascent = av::sim::parse_drill(knownMap, "ascent.json");
    REQUIRE(ascent.doc.environment.map.has_value());
    CHECK(*ascent.doc.environment.map == "ascent");

    auto duplicateSpawners = fixture();
    duplicateSpawners["scene"]["doc"]["spawners"].push_back(
        duplicateSpawners["scene"]["doc"]["spawners"][0]);
    check_error(duplicateSpawners, "dupe.json", "scene.doc.spawners", "duplicate spawner id");
}

TEST_CASE("Malformed ranges, missing fields and bad doc storage are rejected")
{
    auto shortRange = fixture();
    shortRange["scene"]["doc"]["spawners"][0]["spawnDelay"] = {0.2, 0.5, 1.0};
    check_error(shortRange, "range.json", "scene.doc.spawners[0].spawnDelay",
        "expected a [min, max] pair");

    auto missingDelay = fixture();
    missingDelay["scene"]["doc"]["actors"][0]["behaviors"][0].erase("delay");
    check_error(
        missingDelay, "delay.json", "scene.doc.actors[0].behaviors[0].delay", "is required");

    auto badFrames = fixture();
    badFrames["scene"]["doc"]["actors"][0]["behaviors"][5]["frames"] = {0, 0, 0};
    check_error(badFrames, "frames.json", "scene.doc.actors[0].behaviors[5].frames",
        "six numbers");

    auto badType = fixture();
    badType["item"]["type"] = "race";
    check_error(badType, "type.json", "item.type", "unknown drill type");

    auto badShape = fixture();
    badShape["scene"]["doc"]["blocks"][0]["shape"] = "blob";
    check_error(badShape, "shape.json", "scene.doc.blocks[0].shape", "unknown block shape");

    auto arrayDoc = fixture();
    arrayDoc["scene"]["doc"] = json::array();
    check_error(arrayDoc, "doc.json", "scene.doc", "expected an object or a JSON string");

    auto badJsonDoc = fixture();
    badJsonDoc["scene"]["doc"] = "{ not json";
    check_error(badJsonDoc, "text.json", "scene.doc", "not valid JSON");

    auto zeroDuration = fixture();
    zeroDuration["scene"]["doc"]["rules"]["duration"] = 0;
    check_error(zeroDuration, "duration.json", "scene.doc.rules.duration", "between 0 and");
}

TEST_CASE("Spawner kind defaults to area and block rotation is required")
{
    auto area = fixture();
    area["scene"]["doc"]["spawners"][0].erase("kind");
    const auto parsed = av::sim::parse_drill(area, "kind.json");
    CHECK(parsed.doc.spawners[0].kind == av::sim::SpawnerKind::area);

    auto noRotation = fixture();
    noRotation["scene"]["doc"]["blocks"][0].erase("rotationY");
    check_error(noRotation, "rotation.json", "scene.doc.blocks[0].rotationY", "is required");
}

TEST_CASE("Summary carries type, map and behavior kinds")
{
    const auto drill = av::sim::parse_drill(fixture(), "fixture-drill.json");
    const auto summary = av::sim::summary_json(drill);
    CHECK(summary["type"] == "aim");
    CHECK(summary["mapId"].is_null());
    CHECK(summary["actors"] == 1);
    CHECK(summary["spawners"] == 1);
    const auto kinds = summary["behaviorKinds"].get<std::vector<std::string>>();
    CHECK(kinds.size() == 7);
    CHECK(std::is_sorted(kinds.begin(), kinds.end()));
}

TEST_CASE("The scene registry includes the waiting-only map outside the selectable list")
{
    auto ids = av::sim::upstream_map_ids();
    std::vector<std::string> sorted;
    for (const auto id : ids) {
        sorted.emplace_back(id);
    }
    std::sort(sorted.begin(), sorted.end());
    const std::vector<std::string> expected{
        "ascent", "bonsai", "duality", "jam", "juliett", "pitt", "plummet", "port", "rook",
        "triad", "infinity", "aimrush1", "aimrush2", "fastreflex", "canyon"};
    auto expectedSorted = expected;
    std::sort(expectedSorted.begin(), expectedSorted.end());
    CHECK(sorted == expectedSorted);
    CHECK(av::sim::is_upstream_map(av::sim::waiting_range_map_id));
    CHECK(av::sim::is_upstream_map("infinity"));
    CHECK_FALSE(av::sim::is_upstream_map("boxyard"));
    CHECK_FALSE(av::sim::is_upstream_map(""));
    const auto catalog = av::read_json(std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/maps.json");
    const auto& maps_json = catalog.at("maps");
    CHECK_FALSE(maps_json.contains("boxyard"));
    CHECK_FALSE(maps_json.contains(av::sim::waiting_range_map_id));
    CHECK(maps_json.size() == ids.size());
    CHECK(catalog.at("waitingMaps").contains(av::sim::waiting_range_map_id));
}

TEST_CASE("All 119 upstream drills load")
{
    const auto directory = upstream_scenarios();
    if (!fs::is_directory(directory)) {
        std::cout << "skipped: upstream clone not found at " << directory.string() << std::endl;
        return;
    }
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.is_regular_file() && entry.path().extension() == ".json") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    REQUIRE(files.size() == 119);

    std::map<std::string, int> types;
    int spawners = 0;
    int actors = 0;
    for (const auto& file : files) {
        CAPTURE(file.filename().string());
        const auto drill = av::sim::load_drill(file);
        CHECK(drill.doc.schemaVersion == 2);
        types[std::string(av::sim::to_string(drill.item.type))] += 1;
        spawners += static_cast<int>(drill.doc.spawners.size());
        actors += static_cast<int>(drill.doc.actors.size());
        for (const auto& actor : drill.doc.actors) {
            for (const auto& behavior : actor.behaviors) {
                CHECK(behavior.kind == static_cast<av::sim::BehaviorKind>(behavior.data.index()));
            }
        }
        if (drill.item.mapId) {
            CHECK(av::sim::is_upstream_map(*drill.item.mapId));
        }
        if (drill.doc.environment.map) {
            CHECK(av::sim::is_upstream_map(*drill.doc.environment.map));
        }
    }
    CHECK(types["aim"] == 93);
    CHECK(types["basic"] == 4);
    CHECK(types["hold"] == 19);
    CHECK(types["flash"] == 2);
    CHECK(types["moment"] == 1);
    CHECK(spawners > 0);
    CHECK(actors > 0);
}
