#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <doctest/doctest.h>
#include "../../game/services/workshop.hpp"
#include "../../game/services/workshop_replay.hpp"
#include "../../game/screens/player_screens.hpp"
#include "../client/workshop_session.hpp"
#include "../client/drill_session.hpp"
#include "av/core/json.hpp"
#include "av/sim/buy_menu.hpp"
#include "av/sim/studio.hpp"
#include <windows.h>
#include <fstream>
#include <cstdlib>
#include <thread>
#include <limits>

TEST_CASE("Workshop run tickets are consumed and validated")
{
    nlohmann::json response = {{"runTicket", std::string(64, 'a')}, {"score", 1}};
    CHECK(aimval::consume_workshop_ticket(response) == std::string(64, 'a'));
    CHECK_FALSE(response.contains("runTicket"));
    CHECK_FALSE(aimval::consume_workshop_ticket(response));
    for (const auto& value : {nlohmann::json(std::string(64, 'A')), nlohmann::json("short"), nlohmann::json(42)}) {
        response["runTicket"] = value;
        CHECK_FALSE(aimval::consume_workshop_ticket(response));
        CHECK_FALSE(response.contains("runTicket"));
    }
}

TEST_CASE("Workshop replay codec roundtrip and invalid input")
{
    const std::string input("{\"run\":1}\0bytes", 15);
    const auto encoded = av::workshop::encode_run(input);
    CHECK(av::workshop::decode_run(encoded) == input);
    CHECK(av::workshop::decode_run(av::workshop::encode_run("")) == "");
    CHECK_THROWS(av::workshop::decode_run("bad!"));
    CHECK_THROWS(av::workshop::decode_run(encoded + "AAAA"));
    CHECK_THROWS(av::workshop::decode_run("YQ=="));
}

TEST_CASE("Workshop replay uploads preserve JSON bytes and reject invalid or oversized runs")
{
    using av::client::DrillRecording;
    using av::workshop::expanded_limit;
    for (auto run : {DrillRecording(0), DrillRecording(UINT32_MAX, "raze", "upstream")}) {
        av::sim::DrillInput input;
        REQUIRE(run.append(0, input));
        input.shotView = av::sim::ViewAngles{-0.0, 1e-14};
        input.movement.view = {0.12345678901234567, -89.5};
        input.zoom = std::numeric_limits<int>::min();
        input.fire = input.ability1Held = input.movement.walk = true;
        input.meleeSwingCount = UINT32_MAX;
        REQUIRE(run.append(1, input));
        const auto json = run.to_json();
        REQUIRE(json);
        const auto bytes = json->dump();
        CHECK(run.dump(bytes.size()) == bytes);
        CHECK_FALSE(run.dump(bytes.size() - 1));
        CHECK_FALSE(run.dump(1));
        input.shotView->yaw = std::numeric_limits<double>::infinity();
        REQUIRE(run.append(2, input));
        CHECK_FALSE(run.dump(expanded_limit));
    }
    CHECK_FALSE(DrillRecording(0, "invalid", "upstream").dump(expanded_limit));
}

TEST_CASE("Workshop carried purchases filter the original loadout")
{
    using nlohmann::json;
    const av::sim::BuyOriginal original{"vandal", "light"};
    json store = json::object();
    CHECK(av::sim::carried_buy(store, "drill", original).empty());
    store["other_drill"] = {{"gun", "phantom"}};
    CHECK(av::sim::carried_buy(store, "drill", original).empty());
    store["drill"] = {{"gun", "vandal"}, {"armor", "light"}};
    CHECK(av::sim::carried_buy(store, "drill", original).empty());
    store["drill"] = {{"armor", "heavy"}};
    const json armor = {{"armor", "heavy"}};
    CHECK(av::sim::carried_buy(store, "drill", original) == armor);
    store["drill"] = {{"gun", "phantom"}, {"hold", "primary"}, {"at", 123}};
    const json gun = {{"gun", "phantom"}, {"hold", "primary"}};
    CHECK(av::sim::carried_buy(store, "drill", original) == gun);
}

TEST_CASE("Workshop score payload validates completed results")
{
    av::sim::DrillResult result;
    CHECK_FALSE(av::workshop::score_payload(result));
    result.complete = true;
    result.kills = 3;
    const auto endless = av::workshop::score_payload(result);
    REQUIRE(endless);
    CHECK((*endless)["killed"] == 3);
    CHECK((*endless)["total"] == 3);
    result.targetsTotal = 4;
    result.shots = 4;
    result.hits = 3;
    result.score = 42;
    result.time = 12.5;
    auto payload = av::workshop::score_payload(result);
    REQUIRE(payload);
    CHECK((*payload)["score"] == 42);
    CHECK((*payload)["seconds"] == 12.5);
    CHECK((*payload)["accuracy"] == 0.75);
    CHECK((*payload)["killed"] == 3);
    CHECK((*payload)["total"] == 4);
    result.hits = 5;
    CHECK_FALSE(av::workshop::score_payload(result));
    result.hits = 0;
    result.kills = 5;
    CHECK_FALSE(av::workshop::score_payload(result));
    result.kills = 0;
    result.score = std::numeric_limits<double>::quiet_NaN();
    CHECK_FALSE(av::workshop::score_payload(result));
    result.score = 1e9;
    result.time = 86400;
    result.targetsTotal = 1000000;
    CHECK(av::workshop::score_payload(result));
    result.time = 86401;
    CHECK_FALSE(av::workshop::score_payload(result));
}

TEST_CASE("Workshop held scores respect expiry and improvements")
{
    using namespace std::chrono;
    using nlohmann::json;
    json row = {{"name", "player"}, {"createdUtc", "2026-12-01T00:00:00.000Z"}, {"score", 100}, {"seconds", 10}, {"accuracy", 1}, {"killed", 1}, {"total", 1}};
    json response = {{"best", row}, {"rollingBest", row}, {"serverUtc", "2026-12-14T00:00:00.000Z"}};
    json payload = {{"score", 100}, {"seconds", 10}};
    auto held = [&](auto elapsed) { return av::workshop::score_already_held(response, payload, elapsed); };
    CHECK(held(seconds{0}));
    CHECK(held(hours{24} - milliseconds{1}));
    CHECK_FALSE(held(hours{24}));
    payload["score"] = 101; CHECK_FALSE(held(seconds{0}));
    payload["score"] = 100; payload["seconds"] = 9.999; CHECK_FALSE(held(seconds{0}));
    response["best"]["score"] = 200;
    payload["score"] = 100.5; payload["seconds"] = 10; CHECK_FALSE(held(seconds{0}));
    payload["score"] = 100; payload["seconds"] = 9.994; CHECK_FALSE(held(seconds{0}));
    payload["seconds"] = 9.996; CHECK(held(seconds{0}));
    response["seasonBest"] = {{"score", 100}, {"seconds", 10}};
    response["seasonEndsUtc"] = "2026-12-14T12:00:00.000Z";
    CHECK(held(hours{12} - milliseconds{1}));
    CHECK_FALSE(held(hours{12}));
    response["seasonBest"]["score"] = 99; CHECK_FALSE(held(seconds{0}));
    response["seasonBest"]["score"] = 100;
    response["seasonBest"]["seconds"] = 11; CHECK_FALSE(held(seconds{0}));
    response["seasonBest"] = nullptr; CHECK_FALSE(held(seconds{0}));
    response["seasonBest"] = {{"score", 100}, {"seconds", 10}};
    response["seasonEndsUtc"] = "2026-12-22T00:00:00.000Z"; CHECK_FALSE(held(seconds{0}));
    response["seasonEndsUtc"] = "bad"; CHECK_FALSE(held(seconds{0}));
    response.erase("seasonEndsUtc"); CHECK_FALSE(held(seconds{0}));
    response.erase("seasonBest");
    response["serverUtc"] = "bad"; CHECK_FALSE(held(seconds{0}));
    response["serverUtc"] = "2026-12-14T00:00:00.000Z";
    response["rollingBest"]["createdUtc"] = "bad"; CHECK_FALSE(held(seconds{0}));
    response["rollingBest"] = nullptr; CHECK_FALSE(held(seconds{0}));
}

TEST_CASE("Workshop score eligibility checks identity and published drill")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    av::sim::DrillFile scene;
    scene.item.shareCode = "0123456789abcdef";
    scene.doc = av::sim::parse_scene_doc(av::read_json(root / "data/drills/arena.json"), "arena");
    auto current = av::sim::to_json(scene);
    const nlohmann::json identity = {{"user", {{"id", "account"}}}};
    CHECK(av::workshop::score_eligible("account", scene.item.shareCode, scene, identity, current));
    CHECK_FALSE(av::workshop::score_eligible("other", scene.item.shareCode, scene, identity, current));
    CHECK_FALSE(av::workshop::score_eligible("account", "1123456789abcdef", scene, identity, current));
    auto changed = scene;
    changed.doc.rules.weapon = "different";
    CHECK_FALSE(av::workshop::score_eligible("account", scene.item.shareCode, changed, identity, current));
}

TEST_CASE("Workshop play completion requires a current request")
{
    using aimval::workshop_play_current;
    CHECK(workshop_play_current(false, true, true, true, "token", "token"));
    CHECK(workshop_play_current(false, true, true, true, "", ""));
    CHECK_FALSE(workshop_play_current(true, true, true, true, "token", "token"));
    CHECK_FALSE(workshop_play_current(false, false, true, true, "token", "token"));
    CHECK_FALSE(workshop_play_current(false, true, false, true, "token", "token"));
    CHECK_FALSE(workshop_play_current(false, true, true, false, "token", "token"));
    CHECK_FALSE(workshop_play_current(false, true, true, true, "token", "other"));
}

TEST_CASE("workshop score submission requires the original signed-in identity")
{
    using aimval::workshop_score_identity_current;
    std::optional<av::workshop::WorkshopSession> session;
    CHECK_FALSE(workshop_score_identity_current(session, "id"));
    session = av::workshop::WorkshopSession{"", "", "", "id"};
    CHECK_FALSE(workshop_score_identity_current(session, "id"));
    session->token = "token";
    session->account_id.reset();
    CHECK_FALSE(workshop_score_identity_current(session, "id"));
    session->account_id = "id";
    CHECK_FALSE(workshop_score_identity_current(session, "other"));
    CHECK_FALSE(workshop_score_identity_current(session, ""));
    CHECK(workshop_score_identity_current(session, "id"));
}

TEST_CASE("Workshop origin follows the played scene")
{
    const std::filesystem::path root = AV_TEST_SOURCE_ROOT;
    av::sim::DrillFile scene;
    scene.item.shareCode = "0123456789abcdef";
    scene.doc = av::sim::parse_scene_doc(av::read_json(root / "data/drills/arena.json"), "arena");
    aimval::DrillLaunchConfig config;
    config.workshop = aimval::WorkshopOrigin{scene, "0123456789abcdef", "account"};
    const auto& preparation = config;
    CHECK(preparation.workshop.has_value());
    auto origin = config.take_workshop_origin("workshop-0123456789abcdef.json");
    REQUIRE(origin);
    CHECK_FALSE(origin->ranked);
    CHECK_FALSE(origin->share_replay);
    CHECK_FALSE(config.take_workshop_origin("workshop-0123456789abcdef.json"));
    config.workshop = *origin;
    config.workshop->ranked = true;
    auto ranked_origin = config.take_workshop_origin("workshop-0123456789abcdef.json");
    REQUIRE(ranked_origin);
    CHECK(ranked_origin->ranked);
    CHECK_FALSE(config.take_workshop_origin("workshop-0123456789abcdef.json"));
    config.workshop = *origin;
    CHECK_FALSE(config.take_workshop_origin("other.json"));
    CHECK_FALSE(config.workshop);
    config.restart_workshop();
    CHECK_FALSE(config.workshop);
    config.workshop = *origin;
    for (int round = 0; round < 3; ++round) {
        CHECK(config.take_workshop_origin("workshop-0123456789abcdef.json"));
        config.restart_workshop();
    }
    CHECK_FALSE(config.take_workshop_origin("other.json"));
    config.workshop = *origin;
    config.workshop->replay = std::make_shared<av::client::DrillRecording>(1u);
    CHECK(config.take_workshop_origin("workshop-0123456789abcdef.json"));
    config.restart_workshop();
    CHECK_FALSE(config.workshop);
    aimval::DrillLaunchOptions launch;
    launch.workshop = std::move(origin);
    auto run = [&](av::sim::DrillFile played, aimval::DrillLaunchOptions options) {
        return aimval::DrillSession(root, std::move(played), 0, av::sim::CollisionWorld{},
                                    av::sim::ProjectileWorld{}, av::sim::ProjectileWorld{},
                                    "jett", "valorant", std::move(options));
    };
    auto accepted = run(scene, launch);
    REQUIRE(accepted.workshop_origin());
    CHECK(accepted.workshop_origin()->code == "0123456789abcdef");
    auto changed = launch;
    changed.workshop->published.doc.rules.weapon = "different";
    auto rejected = run(scene, changed);
    CHECK_FALSE(rejected.workshop_origin());
    // Any starting weapon counts. The enemy rank has to stay the one the drill was made for.
    auto armed = launch;
    armed.start_weapon = "guardian";
    auto armed_scene = scene;
    armed_scene.doc.rules.weapon = "guardian";
    CHECK(run(armed_scene, armed).workshop_origin());
    CHECK_FALSE(run(armed_scene, launch).workshop_origin());
    const auto made = av::sim::drill_rank_info(scene.doc, av::sim::to_string(scene.item.type), scene.item.name, {}).made;
    auto ranked_up = launch;
    ranked_up.rank_id = made;
    CHECK(run(scene, ranked_up).workshop_origin());
    ranked_up.rank_id = made == "iron" ? "radiant" : "iron";
    CHECK_FALSE(run(scene, ranked_up).workshop_origin());
    auto shipped = launch;
    shipped.workshop->builtin = true;
    config.workshop = shipped.workshop;
    CHECK(config.take_workshop_origin("arena.json"));
    config.restart_workshop();
    CHECK(config.take_workshop_origin("arena.json"));
    auto offline = run(scene, {});
    CHECK_FALSE(offline.workshop_origin());
    accepted.begin_ranked_recording(true);
    CHECK_FALSE(accepted.recording());
    rejected.begin_ranked_recording(true);
    CHECK_FALSE(rejected.recording());
    offline.begin_ranked_recording(true);
    CHECK_FALSE(offline.recording());
    CHECK(offline.round().neon_slide_accuracy_enabled());
    offline.begin_recording();
    REQUIRE(offline.recording());
    CHECK(offline.recording()->neon_slide_accuracy());
    offline.advance(.05, nullptr);
    const auto local = offline.recording()->to_json();
    REQUIRE(local);
    CHECK(local->at("version") == 8);
    const auto local_restored = av::client::DrillRecording::from_json(*local);
    REQUIRE(local_restored);
    CHECK(local_restored->neon_slide_accuracy());
    REQUIRE_FALSE(local_restored->inputs().empty());
    CHECK_FALSE(local_restored->inputs().front().legacyClickCadence);
    CHECK_FALSE(local_restored->inputs().front().legacyPrimaryRefire);
    for (const int version : {5, 6, 7}) {
        auto old_local = *local;
        old_local["version"] = version;
        const auto old_restored = av::client::DrillRecording::from_json(old_local);
        REQUIRE(old_restored);
        CHECK(old_restored->neon_slide_accuracy() == (version >= 6));
        REQUIRE_FALSE(old_restored->inputs().empty());
        CHECK(old_restored->inputs().front().legacyClickCadence == (version < 7));
        CHECK(old_restored->inputs().front().legacyPrimaryRefire);
    }
    aimval::DrillLaunchOptions ranked_launch;
    ranked_launch.workshop = std::move(ranked_origin);
    auto ineligible = run(scene, ranked_launch);
    ineligible.begin_ranked_recording(false);
    CHECK_FALSE(ineligible.recording());
    // Old, missing or unreachable health defaults to the original ranked simulation and recording.
    auto legacy_ranked = run(scene, ranked_launch);
    CHECK_FALSE(legacy_ranked.round().dash_dodge_enabled());
    CHECK_FALSE(legacy_ranked.round().neon_slide_accuracy_enabled());
    legacy_ranked.begin_ranked_recording(true);
    REQUIRE(legacy_ranked.recording());
    CHECK_FALSE(legacy_ranked.recording()->dash_dodge());
    CHECK(legacy_ranked.recording()->nominal_cadence());
    ranked_launch.ranked_dash_dodge = true;
    auto ranked = run(scene, ranked_launch);
    CHECK(ranked.round().dash_dodge_enabled());
    CHECK_FALSE(ranked.round().neon_slide_accuracy_enabled());
    ranked.begin_ranked_recording(true);
    auto locked_scene = scene;
    locked_scene.doc.rules.extras["lockAgent"] = "raze";
    auto locked_launch = ranked_launch;
    locked_launch.workshop->published = locked_scene;
    aimval::DrillSession locked(root, locked_scene, 0, av::sim::CollisionWorld{},
                                av::sim::ProjectileWorld{}, av::sim::ProjectileWorld{},
                                "neon", "upstream", locked_launch);
    locked.begin_ranked_recording(true);
    REQUIRE(locked.recording());
    CHECK(locked.recording()->agent() == "raze");
    CHECK(locked.recording()->movement_ruleset() == "upstream");
    ranked.set_view_angles(35, 12);
    aimval::PlayerSettings player;
    player.binds = av::read_json(root / "data/input/default-binds.json");
    aimval::Settings settings{};
    av::InputSample movement;
    movement.edges.push_back({player.binds.at("moveForward").at(0).get<unsigned>(), true, 0});
    ranked.apply_input(movement, player, settings);
    for (int i = 0; i < 5; ++i) ranked.advance(1.0 / 128.0, nullptr);
    REQUIRE(ranked.recording());
    CHECK_FALSE(ranked.recording()->inputs().empty());
    const auto json = ranked.recording()->to_json();
    REQUIRE(json);
    CHECK(json->at("version") == 5);
    CHECK(json->at("agent") == "jett");
    CHECK(json->at("movementRuleset") == "valorant");
    const auto restored = av::client::DrillRecording::from_json(*json);
    REQUIRE(restored);
    CHECK(restored->agent() == "jett");
    CHECK(restored->movement_ruleset() == "valorant");
    CHECK(restored->to_json() == json);
    CHECK_FALSE(restored->legacy_ads_movement());
    CHECK(restored->nominal_cadence());
    CHECK(restored->dash_dodge());
    CHECK_FALSE(restored->neon_slide_accuracy());
    auto v4 = *json;
    v4["version"] = 4;
    const auto legacy_dash = av::client::DrillRecording::from_json(v4);
    REQUIRE(legacy_dash);
    CHECK(legacy_dash->nominal_cadence());
    CHECK_FALSE(legacy_dash->dash_dodge());
    CHECK_FALSE(legacy_dash->neon_slide_accuracy());
    CHECK(restored->inputs().front().nominalCadence);
    auto previous_version = *json;
    previous_version["version"] = 2;
    const auto previous_recording = av::client::DrillRecording::from_json(previous_version);
    REQUIRE(previous_recording);
    CHECK(previous_recording->legacy_ads_movement());
    CHECK_FALSE(previous_recording->nominal_cadence());
    CHECK_FALSE(previous_recording->dash_dodge());
    CHECK_FALSE(previous_recording->neon_slide_accuracy());
    CHECK_FALSE(previous_recording->inputs().front().nominalCadence);
    CHECK(previous_recording->to_json() == previous_version);
    CHECK(restored->inputs().front().movement.forward != 0);
    auto viewer_launch = ranked_launch;
    viewer_launch.workshop->account_id.clear();
    viewer_launch.workshop->replay = std::make_shared<av::client::DrillRecording>(*restored);
    auto replay = viewer_launch.workshop->replay;
    aimval::DrillSession viewer(root, scene, 0, av::sim::CollisionWorld{},
                                av::sim::ProjectileWorld{}, av::sim::ProjectileWorld{},
                                *replay->agent(), *replay->movement_ruleset(), viewer_launch);
    CHECK_FALSE(viewer.workshop_origin());
    av::client::DrillRecording wrong(replay->seed() + 1, *replay->agent(), *replay->movement_ruleset());
    REQUIRE(wrong.enable_nominal_cadence());
    REQUIRE(wrong.append(0, replay->inputs().front()));
    CHECK_FALSE(viewer.begin_playback(wrong));
    REQUIRE(viewer.begin_playback(*replay));
    viewer.begin_ranked_recording(true);
    CHECK_FALSE(viewer.recording());
    av::InputSample unrelated;
    unrelated.edges.push_back({player.binds.at("equipSecondary").at(0).get<unsigned>(), true, 0});
    viewer.apply_input(unrelated, player, settings);
    for (int i = 0; i < 10; ++i) viewer.advance(1.0 / 128.0, nullptr);
    CHECK(viewer.playback_finished());
    CHECK(viewer.round().tick() == ranked.round().tick());
    CHECK(viewer.round().player().position.x == doctest::Approx(ranked.round().player().position.x));
    CHECK(viewer.round().player().position.y == doctest::Approx(ranked.round().player().position.y));
    CHECK(viewer.round().player().position.z == doctest::Approx(ranked.round().player().position.z));
    CHECK(viewer.camera(103).yaw == doctest::Approx(ranked.camera(103).yaw));
    CHECK(viewer.camera(103).pitch == doctest::Approx(ranked.camera(103).pitch));
    auto invalid = *json;
    invalid["agent"] = "Jett";
    CHECK_FALSE(av::client::DrillRecording::from_json(invalid));
    invalid = *json;
    invalid["movementRuleset"] = "other";
    CHECK_FALSE(av::client::DrillRecording::from_json(invalid));
    invalid = *json;
    invalid["extra"] = true;
    CHECK_FALSE(av::client::DrillRecording::from_json(invalid));
    av::client::DrillRecording legacy(42);
    const auto legacy_json = legacy.to_json();
    REQUIRE(legacy_json);
    const auto legacy_restored = av::client::DrillRecording::from_json(*legacy_json);
    REQUIRE(legacy_restored);
    CHECK_FALSE(legacy_restored->agent());
    CHECK(legacy_restored->to_json() == legacy_json);
    av::client::DrillRecording upstream(42, "neon", "upstream");
    REQUIRE(upstream.to_json());
    CHECK(av::client::DrillRecording::from_json(*upstream.to_json())->movement_ruleset() == "upstream");
    CHECK_FALSE(ranked.take_shared_recording());
    CHECK(ranked.recording());
    ranked_launch.workshop->share_replay = true;
    auto shared = run(scene, ranked_launch);
    shared.begin_ranked_recording(true);
    CHECK_FALSE(shared.take_shared_recording());
    for (int i = 0; i < 5; ++i) shared.advance(1.0 / 128.0, nullptr);
    REQUIRE(shared.recording());
    const auto count = shared.recording()->inputs().size();
    REQUIRE(count > 0);
    auto transferred = shared.take_shared_recording();
    REQUIRE(transferred);
    CHECK(transferred->inputs().size() == count);
    CHECK_FALSE(shared.recording());
    CHECK_FALSE(shared.take_shared_recording());
}

TEST_CASE("workshop session persists encrypted and isolated from account")
{
    const auto root = std::filesystem::temp_directory_path() /
        ("aimval-workshop-token-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto account = root / "account.token";
    { std::ofstream out(account, std::ios::binary); out << "dummy account"; }
    const auto now = std::chrono::sys_days{std::chrono::year{2026}/12/18};
    const av::workshop::WorkshopSession session{std::string(64, 'a'), "Player", "2026-12-18T12:00:00.000Z"};
    CHECK_FALSE(aimval::save_workshop_session({}, session, now));
    CHECK_FALSE(aimval::load_workshop_session({}, now));
    CHECK_FALSE(aimval::remove_workshop_session({}));
    REQUIRE(aimval::save_workshop_session(root, session, now));
    const auto loaded = aimval::load_workshop_session(root, now);
    REQUIRE(loaded);
    CHECK(loaded->token == session.token);
    CHECK(loaded->name == session.name);
    CHECK(loaded->expiresUtc == session.expiresUtc);
    std::ifstream raw(root / "workshop.token", std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(raw)), {});
    raw.close();
    CHECK(bytes.find(session.token) == std::string::npos);
    CHECK(bytes.find(session.name) == std::string::npos);
    CHECK_FALSE(aimval::load_workshop_session(root, now + std::chrono::hours(12)));
    CHECK_FALSE(aimval::save_workshop_session(root, session, now + std::chrono::hours(12)));
    { std::ofstream out(root / "workshop.token", std::ios::binary | std::ios::trunc); out << "corrupt"; }
    CHECK_FALSE(aimval::load_workshop_session(root, now));
    REQUIRE(aimval::TokenStore::save(root / "workshop.token", "{}"));
    CHECK_FALSE(aimval::load_workshop_session(root, now));
    CHECK(aimval::remove_workshop_session(root));
    CHECK_FALSE(std::filesystem::exists(root / "workshop.token"));
    std::ifstream account_in(account, std::ios::binary);
    const std::string account_bytes((std::istreambuf_iterator<char>(account_in)), {});
    CHECK(account_bytes == "dummy account");
    account_in.close();
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

TEST_CASE("workshop session exchange validates offline inputs")
{
    using namespace av::workshop;
    nlohmann::json reply = {{"token", std::string(64, 'a')}, {"user", {{"name", "Player"}}},
        {"expiresUtc", "2026-12-18T12:00:00.000Z"}};
    const auto now = std::chrono::sys_days{std::chrono::year{2026}/12/18};
    auto session = parse_session(reply, now);
    CHECK(session.token == std::string(64, 'a'));
    CHECK(session.name == "Player");
    CHECK_FALSE(session.account_id);
    reply["user"]["id"] = "account-one";
    const auto first = parse_session(reply, now);
    REQUIRE(first.account_id);
    CHECK(*first.account_id == "account-one");
    reply["user"]["id"] = "account-two";
    const auto second = parse_session(reply, now);
    REQUIRE(second.account_id);
    CHECK(first.name == second.name);
    CHECK(*first.account_id != *second.account_id);
    for (const auto& invalid : {nlohmann::json(""), nlohmann::json(nullptr), nlohmann::json(42), nlohmann::json::object()}) {
        reply["user"]["id"] = invalid;
        CHECK_FALSE(parse_session(reply, now).account_id);
    }
    CHECK(session.expiresUtc == "2026-12-18T12:00:00.000Z");
    CHECK_THROWS(parse_session(reply, now + std::chrono::hours(12)));
    for (const auto* invalid : {"2026-02-29T12:00:00.000Z", "2026-12-18T24:00:00.000Z", "2026-12-18T12:00:00Z"}) {
        reply["expiresUtc"] = invalid;
        CHECK_THROWS(parse_session(reply, now));
    }
    reply["expiresUtc"] = "2026-12-18T12:00:00.000Z";
    reply["token"] = std::string(64, 'A');
    CHECK_THROWS(parse_session(reply));
    reply["token"] = std::string(64, 'a');
    reply["user"]["name"] = "";
    CHECK_THROWS(parse_session(reply));
    reply["user"]["name"] = "Player";
    reply["expiresUtc"] = nullptr;
    CHECK_THROWS(parse_session(reply));
    CHECK_THROWS(logout("invalid"));
}

TEST_CASE("Workshop identity applies only valid current responses")
{
    using namespace av::workshop;
    WorkshopSession session{"token", "Old", "expiry", "old-id"};
    nlohmann::json response = {{"user", {{"id", "new-id"}, {"name", "New"}}}};
    CHECK_FALSE(apply_identity(session, "stale", response));
    CHECK_FALSE(apply_identity(session, "", response));
    for (const auto& invalid : {nlohmann::json(), nlohmann::json::object(), nlohmann::json(""), nlohmann::json(1)}) {
        auto malformed = response;
        malformed["user"]["id"] = invalid;
        CHECK_FALSE(apply_identity(session, "token", malformed));
        malformed = response;
        malformed["user"]["name"] = invalid;
        CHECK_FALSE(apply_identity(session, "token", malformed));
    }
    CHECK_FALSE(apply_identity(session, "token", nlohmann::json::object()));
    CHECK(session.name == "Old");
    CHECK(session.account_id == "old-id");
    REQUIRE(apply_identity(session, "token", response));
    CHECK(session.name == "New");
    CHECK(session.account_id == "new-id");
    response["user"]["buddies"] = nlohmann::json::array({
        {{"id", "radiant"}, {"place", 1}, {"season", 2}},
        {{"id", "immortal"}, {"place", 11}, {"season", 0}},
        {{"id", "unknown"}, {"place", 1}, {"season", 0}},
        {{"id", "riot-fist"}, {"place", 1}, {"season", 0}},
        {{"id", "aimval"}, {"place", 1}, {"season", 0}},
        {{"id", "immortal"}, {"place", "1"}, {"season", 0}}});
    REQUIRE(apply_identity(session, "token", response));
    REQUIRE(session.buddies.size() == 1);
    CHECK(session.buddies[0].id == "radiant");
    CHECK(session.buddies[0].place == 1);
    CHECK(session.buddies[0].season == 2);
    response["user"]["id"] = "another-id";
    response["user"]["buddies"] = nullptr;
    CHECK_FALSE(apply_identity(session, "stale", response));
    CHECK(session.buddies.size() == 1);
    REQUIRE(apply_identity(session, "token", response));
    CHECK(session.account_id == "another-id");
    CHECK(session.buddies.empty());
    response["user"].erase("buddies");
    REQUIRE(apply_identity(session, "token", response));
    CHECK(session.buddies.empty());
    CHECK_THROWS(fetch_identity(""));
}

TEST_CASE("Workshop identity completion refreshes only stale active sessions")
{
    using namespace av::workshop;
    for (bool succeeded : {false, true}) {
        CHECK(identity_completion(true, true, true, succeeded) == IdentityCompletion::refresh);
        CHECK(identity_completion(true, false, true, succeeded) == IdentityCompletion::discard);
        CHECK(identity_completion(true, true, false, succeeded) == IdentityCompletion::discard);
    }
    CHECK(identity_completion(false, true, true, false) == IdentityCompletion::discard);
    CHECK(identity_completion(false, true, true, true) == IdentityCompletion::apply);
}

TEST_CASE("Workshop buddy preferences are account scoped and require awards")
{
    using namespace av::workshop;
    WorkshopSession first{"secret-token", "Player", "expiry", "first", {{"radiant", 1, 1}}};
    WorkshopSession second{"other-token", "Player", "expiry", "second", {{"immortal", 2, 1}}};
    nlohmann::json preferences;
    CHECK_FALSE(equip_buddy(first, preferences, "vandal", "immortal", false));
    CHECK_FALSE(equip_buddy(first, preferences, "invalid", "radiant", true));
    REQUIRE(equip_buddy(first, preferences, "vandal", "radiant", true));
    CHECK(equipped_buddy(first, preferences, "operator") == "radiant");
    CHECK(equipped_buddy(second, preferences, "vandal") == "none");
    REQUIRE(equip_buddy(second, preferences, "vandal", "immortal", false));
    CHECK(equipped_buddy(first, preferences, "vandal") == "radiant");
    first.buddies.clear();
    CHECK(equipped_buddy(first, preferences, "vandal") == "none");
    REQUIRE(equip_buddy(first, preferences, "vandal", "none", false));
    CHECK(equipped_buddy(first, preferences, "vandal") == "none");
    first.account_id = "";
    CHECK(equip_buddy(first, preferences, "vandal", "none", false));
    CHECK(equipped_buddy(first, preferences, "vandal") == "none");
    CHECK(preferences.dump().find("token") == std::string::npos);
}

TEST_CASE("Free and upcoming buddies obey the shared catalog for guests and accounts")
{
    using namespace av::workshop;
    WorkshopSession guest;
    WorkshopSession account{"token", "Player", "expiry", "account", {{"riot-fist", 1, 1}}};
    nlohmann::json preferences;
    for (const auto* session : {&guest, &account}) {
        CHECK(can_equip_buddy(*session, "aimval"));
        CHECK_FALSE(can_equip_buddy(*session, "riot-fist"));
        CHECK_FALSE(equip_buddy(*session, preferences, "vandal", "riot-fist", true));
        REQUIRE(equip_buddy(*session, preferences, "vandal", "aimval", true));
        for (auto weapon : buddy_weapons)
            CHECK(equipped_buddy(*session, preferences, weapon) == "aimval");
    }
    for (auto& selections : preferences) selections["vandal"] = "riot-fist";
    for (const auto* session : {&guest, &account}) {
        CHECK(equipped_buddy(*session, preferences, "vandal") == "none");
        CHECK(equipped_buddy(*session, clean_buddy_selections(preferences), "vandal") == "none");
        CHECK(equipped_buddy(*session, clean_buddy_selections(preferences), "ghost") == "aimval");
    }
}

TEST_CASE("workshop PKCE hashes the verifier")
{
    using namespace av::workshop;
    CHECK(pkce_challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") ==
        "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
}
TEST_CASE("workshop rolling boards validate responses")
{
    using namespace av::workshop;
    CHECK(scores_path("0123456789abcdef") == L"/aimval/workshop/v1/workshop/0123456789abcdef/scores?period=rolling&limit=100&replay=2");
    CHECK(scores_path("0123456789abcdef", 3) == L"/aimval/workshop/v1/workshop/0123456789abcdef/scores?period=rolling&limit=100&replay=3");
    const nlohmann::json health = {{"ok", true}, {"service", "aimval-workshop"}};
    CHECK_FALSE(supports_dash_dodge_replay(health));
    CHECK_FALSE(supports_dash_dodge_replay(nullptr));
    auto current = health;
    current["replayRules"] = "3";
    CHECK_FALSE(supports_dash_dodge_replay(current));
    current["replayRules"] = 2;
    CHECK_FALSE(supports_dash_dodge_replay(current));
    current["replayRules"] = 3;
    CHECK(supports_dash_dodge_replay(current));
    CHECK(scores_path("0123456789AbCdEf") == L"/aimval/workshop/v1/workshop/0123456789abcdef/scores?period=rolling&limit=100&replay=2");
    CHECK_THROWS(scores_path("invalid"));
    auto empty = nlohmann::json::parse(R"({"top":[],"playerCount":0,"best":null})");
    CHECK_NOTHROW(validate_scores(empty));
    CHECK_THROWS(scores("0123456789abcdef", "invalid"));
    auto seasonal = empty;
    seasonal["season"] = {{"index", 1}, {"endsAt", "2026-12-22T00:00:00.000Z"}, {"minPlayers", 30},
        {"playerCount", 1}, {"top", nlohmann::json::array()}, {"best", nullptr}};
    auto seasonRow = nlohmann::json::parse(R"({"name":"Player","rank":1,"score":100,"seconds":12.5,"createdUtc":"2026-12-18T00:00:00.000Z"})");
    seasonal["season"]["top"].push_back(seasonRow);
    seasonal["season"]["best"] = seasonRow;
    CHECK_NOTHROW(validate_scores(seasonal));
    for (const auto& bad : {nlohmann::json(-1), nlohmann::json("bad"), nlohmann::json(nullptr)}) {
        auto invalid = seasonal; invalid["season"]["playerCount"] = bad; CHECK_THROWS(validate_scores(invalid));
    }
    auto invalid = seasonal; invalid["season"]["endsAt"] = "bad"; CHECK_THROWS(validate_scores(invalid));
    invalid = seasonal; invalid["season"]["minPlayers"] = 29; CHECK_THROWS(validate_scores(invalid));
    invalid = seasonal; invalid["season"]["top"][0]["accuracy"] = 1; CHECK_THROWS(validate_scores(invalid));
    invalid = seasonal; invalid["season"]["best"]["score"] = std::numeric_limits<double>::infinity(); CHECK_THROWS(validate_scores(invalid));
    auto overview = nlohmann::json::parse(R"({"boards":{},"mine":{},"days":14})");
    CHECK_NOTHROW(validate_boards(overview));
    CHECK_FALSE(board_player_count(nlohmann::json::object(), "0123456789abcdef").has_value());
    CHECK(board_player_count(overview, "0123456789abcdef") == 0);
    auto row = nlohmann::json::parse(R"({"name":"Player","score":100,"seconds":12.5,"accuracy":0.8,"killed":8,"total":10,"createdUtc":"2026-12-18","rank":1})");
    empty["top"].push_back(row);
    empty["best"] = row;
    empty["playerCount"] = 1;
    CHECK_NOTHROW(validate_scores(empty));
    overview["boards"]["0123456789abcdef"] = {{"players", 1}, {"leader", row}};
    overview["mine"]["0123456789abcdef"] = row;
    CHECK_NOTHROW(validate_boards(overview));
    CHECK(board_player_count(overview, "0123456789abcdef") == 1);
    CHECK(board_player_count(overview, "fedcba9876543210") == 0);
    empty["top"][0]["rank"] = "1";
    CHECK_THROWS(validate_scores(empty));
    overview["boards"]["0123456789abcdef"]["leader"]["score"] = nullptr;
    CHECK_THROWS(validate_boards(overview));
}

TEST_CASE("workshop paths validate and encode input")
{
    using namespace av::workshop;
    CHECK(catalog_path("a &b", "map/one", 2, CatalogSort::popular) ==
        L"/aimval/workshop/v1/workshop?page=2&q=a%20%26b&map=map%2Fone&sort=popular");
    CHECK(catalog_path("a &b", "map/one", 2, CatalogSort::popular, true) ==
        L"/aimval/workshop/v1/workshop?page=2&q=a%20%26b&map=map%2Fone&sort=popular&ranked=1");
    CHECK(catalog_path("a &b", "map/one", 2, CatalogSort::weekly, true) ==
        L"/aimval/workshop/v1/workshop?page=2&q=a%20%26b&map=map%2Fone&sort=weekly&ranked=1");
    CHECK_THROWS(catalog_path("", "", 0, CatalogSort::newest));
    CHECK_THROWS(catalog_path(std::string(129, 'x'), "", 1, CatalogSort::newest));
    CHECK_NOTHROW(catalog_path(std::string(128, 'x'), std::string(32, 'm'), 1, CatalogSort::newest));
    CHECK_THROWS(catalog_path("", std::string(33, 'm'), 1, CatalogSort::newest));
    std::string accented;
    for (int i = 0; i < 128; ++i) accented += "\xC3\xA9";
    CHECK_NOTHROW(catalog_path(accented, "", 1, CatalogSort::newest));
    CHECK_THROWS(catalog_path(accented + "a", "", 1, CatalogSort::newest));
    std::string emoji;
    for (int i = 0; i < 16; ++i) emoji += "\xF0\x9F\x98\x80";
    CHECK_NOTHROW(catalog_path("", emoji, 1, CatalogSort::newest));
    CHECK_THROWS(catalog_path("", emoji + "a", 1, CatalogSort::newest));
    CHECK_THROWS(catalog_path("\xC3", "", 1, CatalogSort::newest));
    CHECK_THROWS(catalog_path("", "\xED\xA0\x80", 1, CatalogSort::newest));
    CHECK(download_path("0123456789abcdef") == L"/aimval/workshop/v1/scenes/0123456789abcdef?format=drill");
    CHECK(download_path("0123456789AbCdEf") == L"/aimval/workshop/v1/scenes/0123456789abcdef?format=drill");
    CHECK_THROWS(download_path("0123456789abcdeg"));
    CHECK_THROWS(download_path("123"));
}

TEST_CASE("workshop catalog accepts mapless drills")
{
    const auto page = nlohmann::json::parse(R"({"items":[{"mapId":"ascent"},{"mapId":null},{"mapId":"bind"}]})");
    std::vector<std::string> maps;
    for (const auto& item : page.at("items")) maps.push_back(av::workshop::catalog_map_id(item));
    CHECK((maps == std::vector<std::string>{"ascent", "", "bind"}));
}

TEST_CASE("workshop publish validates compiled documents offline")
{
    using namespace av::workshop;
    auto source = av::sim::new_drill();
    source["items"].push_back(av::sim::new_bot("still", {0, 0, -2}));
    auto exported = av::sim::export_scenario(source);
    auto doc = exported.at("scene").at("doc");
    CHECK_NOTHROW(publish_payload("Drill", "", doc));
    CHECK_THROWS(publish_payload("   ", "", doc));
    std::string accented;
    for (int i = 0; i < 80; ++i) accented += "\xc3\xa9";
    CHECK_NOTHROW(publish_payload(accented, "", doc));
    CHECK_THROWS(publish_payload(accented + "a", "", doc));
    CHECK_THROWS(publish_payload("\xc2\xa0\xe3\x80\x80", "", doc));
    CHECK(publish_payload("\xc2\xa0" "Drill\xe3\x80\x80", "", doc).at("title") == "Drill");
    auto bad = doc;
    bad["nested"] = nlohmann::json::array({{{"accessToken", "secret"}}});
    CHECK_THROWS(publish_payload("Drill", "", bad));
    bad = doc; bad["nested"] = "C:\\private\\file";
    CHECK_THROWS(publish_payload("Drill", "", bad));
    bad = doc; bad["nested"] = {{"recordDir", "relative"}};
    CHECK_THROWS(publish_payload("Drill", "", bad));
    bad = doc; bad["nested"] = {{"collisionPath", "relative"}};
    CHECK_THROWS(publish_payload("Drill", "", bad));
    bad = doc; bad["nested"] = {{"action", "fire"}};
    CHECK(publish_payload("Drill", "", bad).at("doc") == bad);
    bad = doc; bad["environment"]["map"] = nlohmann::json::array();
    CHECK_THROWS(publish_payload("Drill", "", bad));
    bad = doc; bad["padding"] = std::string(101 * 1024, 'x');
    CHECK_THROWS(publish_payload("Drill", "", bad));
    CHECK(parse_publish_response({{"status", "pending"}, {"shareCode", "0123456789abcdef"}}) == "0123456789abcdef");
    CHECK_THROWS(parse_publish_response({{"status", "approved"}, {"shareCode", "0123456789abcdef"}}));
    CHECK_THROWS(parse_publish_response({{"status", "pending"}, {"shareCode", "invalid"}}));
}

TEST_CASE("workshop saves drills without overwriting files")
{
    const auto folder = std::filesystem::temp_directory_path() / ("aimval-workshop-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    REQUIRE(std::filesystem::create_directory(folder));
    const auto draft = folder / "draft.json";
    { std::ofstream out(draft); out << "draft"; }
    auto source = av::sim::new_drill();
    source["items"].push_back(av::sim::new_bot("still", {0, 0, -2}));
    auto drill = av::sim::export_scenario(source);
    drill["item"]["shareCode"] = "0123456789ABCDEF";
    const auto missing = folder / "missing";
    CHECK_THROWS(av::workshop::save_drill("fedcba9876543210", missing, drill));
    CHECK_FALSE(std::filesystem::exists(missing));
    av::workshop::save_drill("0123456789AbCdEf", folder, drill);
    CHECK(std::filesystem::exists(folder / "workshop-0123456789abcdef.json"));
    CHECK_THROWS(av::workshop::save_drill("0123456789ABCDEF", folder, drill));
    std::ifstream in(draft);
    std::string text;
    in >> text;
    CHECK(text == "draft");
    in.close();
    std::filesystem::remove_all(folder);
}

TEST_CASE("Workshop play copy preserves edited files")
{
    const auto folder = std::filesystem::temp_directory_path() / ("aimval-workshop-play-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    auto source = av::sim::new_drill();
    source["items"].push_back(av::sim::new_bot("still", {0, 0, -2}));
    auto published = av::sim::export_scenario(source);
    published["item"]["shareCode"] = "0123456789ABCDEF";
    published["item"]["updateTime"] = "2026-12-20T00:00:00.000Z";
    CHECK_THROWS(av::workshop::prepare_play_copy("fedcba9876543210", folder, published));
    CHECK_NOTHROW(av::workshop::prepare_play_copy("0123456789abcdef", folder, published));
    CHECK_NOTHROW(av::workshop::prepare_play_copy("0123456789ABCDEF", folder, published));
    published["item"]["updateTime"] = "2026-12-21T00:00:00.000Z";
    CHECK_NOTHROW(av::workshop::prepare_play_copy("0123456789ABCDEF", folder, published));
    const auto path = folder / "workshop-0123456789abcdef.json";
    { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "edited"; }
    CHECK_THROWS(av::workshop::prepare_play_copy("0123456789abcdef", folder, published));
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    CHECK(bytes == "edited");
    in.close();
    auto altered = published;
    altered["item"]["name"] = "Local edit";
    const auto altered_bytes = altered.dump();
    { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << altered_bytes; }
    published["item"]["updateTime"] = "2026-12-22T00:00:00.000Z";
    CHECK_THROWS(av::workshop::prepare_play_copy("0123456789abcdef", folder, published));
    std::ifstream altered_in(path, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(altered_in)), {});
    CHECK(actual == altered_bytes);
    altered_in.close();
    std::filesystem::remove_all(folder);
}

TEST_CASE("workshop likes validate offline")
{
    using namespace av::workshop;
    CHECK(like_path("0123456789AbCdEf") == L"/aimval/workshop/v1/workshop/0123456789abcdef/like");
    CHECK_THROWS(like_path("invalid"));
    CHECK_THROWS(set_liked("0123456789abcdef", "bad\r\n", true));
    CHECK_THROWS(set_liked("invalid", std::string(64, 'a'), true));
    CHECK_THROWS(catalog({}, {}, 1, CatalogSort::newest, false, "invalid"));
    CHECK_NOTHROW(validate_like({{"likes", 0}, {"liked", true}}));
    CHECK_THROWS(validate_like({{"likes", -1}, {"liked", true}}));
    CHECK_THROWS(validate_like({{"likes", 1.5}, {"liked", true}}));
    CHECK_THROWS(validate_like({{"likes", 1}, {"liked", 1}}));
    CHECK_THROWS(validate_like({{"likes", 1}}));
}

TEST_CASE("workshop runs reject invalid inputs offline")
{
    using namespace av::workshop;
    WorkshopSession session{std::string(64, 'a'), "Player", "", {}};
    for (const auto& ticket : {std::string{}, std::string(64, 'A'), std::string(63, 'a'), std::string(64, 'g')})
        CHECK_THROWS(upload_run(session, "0123456789abcdef", ticket, "{}"));
    CHECK_THROWS(upload_run(session, "invalid", std::string(64, 'a'), "{}"));
    session.token.clear();
    CHECK_THROWS(upload_run(session, "0123456789abcdef", std::string(64, 'a'), "{}"));
    CHECK_THROWS(download_run("invalid", 1));
    CHECK_THROWS(download_run("0123456789abcdef", 0));
    CHECK_THROWS(download_run("0123456789abcdef", 11));
}
