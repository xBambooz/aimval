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
#include <condition_variable>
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
    CHECK_FALSE(av::workshop::score_payload(result));
    result.targetsTotal = 4;
    result.kills = 3;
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
    auto offline = run(scene, {});
    CHECK_FALSE(offline.workshop_origin());
    accepted.begin_ranked_recording(true);
    CHECK_FALSE(accepted.recording());
    rejected.begin_ranked_recording(true);
    CHECK_FALSE(rejected.recording());
    offline.begin_ranked_recording(true);
    CHECK_FALSE(offline.recording());
    aimval::DrillLaunchOptions ranked_launch;
    ranked_launch.workshop = std::move(ranked_origin);
    auto ineligible = run(scene, ranked_launch);
    ineligible.begin_ranked_recording(false);
    CHECK_FALSE(ineligible.recording());
    auto ranked = run(scene, ranked_launch);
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
    CHECK(json->at("version") == 2);
    CHECK(json->at("agent") == "jett");
    CHECK(json->at("movementRuleset") == "valorant");
    const auto restored = av::client::DrillRecording::from_json(*json);
    REQUIRE(restored);
    CHECK(restored->agent() == "jett");
    CHECK(restored->movement_ruleset() == "valorant");
    CHECK(restored->to_json() == json);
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

TEST_CASE("workshop loopback authorization callback")
{
    if (std::getenv("AIMVAL_TEST_WORKSHOP_LOOPBACK") == nullptr ||
        std::string_view(std::getenv("AIMVAL_TEST_WORKSHOP_LOOPBACK")) != "1") return;
    using namespace av::workshop;
    using namespace std::chrono_literals;
    std::stop_source stop;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::jthread watchdog([&](std::stop_token token) {
        std::unique_lock lock(mutex);
        wake.wait_for(lock, token, 3s, [] { return false; });
        if (!token.stop_requested()) stop.request_stop();
    });
    bool ready = false;
    bool sent = false;
    const std::string verifier(43, 'v');
    auto result = receive_auth_callback({"state", verifier}, stop.get_token(), [&] {
        ready = true;
        SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (client == INVALID_SOCKET) return;
        u_long nonblocking = 1;
        if (ioctlsocket(client, FIONBIO, &nonblocking)) { closesocket(client); return; }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(7420);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        constexpr char request[] = "GET /api/local/workshop/oauth/callback?state=state&code=abcd HTTP/1.1\r\nHost: 127.0.0.1:7420\r\n\r\n";
        const int connected = connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(client, &writable);
        timeval timeout{1, 0};
        if (connected == 0 || (WSAGetLastError() == WSAEWOULDBLOCK && select(0, nullptr, &writable, nullptr, &timeout) > 0))
            sent = send(client, request, sizeof(request) - 1, 0) == sizeof(request) - 1;
        closesocket(client);
    });
    watchdog.request_stop();
    CHECK(ready);
    CHECK(sent);
    CHECK(result.status == CallbackStatus::success);
    CHECK(result.code == "abcd");
    CHECK(result.verifier == verifier);

    std::stop_source cancelled;
    bool cancel_ready = false;
    auto cancelled_result = receive_auth_callback({"state", verifier}, cancelled.get_token(), [&] {
        cancel_ready = true;
        cancelled.request_stop();
    });
    CHECK(cancel_ready);
    CHECK(cancelled_result.status == CallbackStatus::cancelled);
}

TEST_CASE("cancelled workshop callback does not open authorization")
{
    std::stop_source stop;
    stop.request_stop();
    bool opened = false;
    auto result = av::workshop::receive_auth_callback({}, stop.get_token(), [&] { opened = true; });
    CHECK(result.status == av::workshop::CallbackStatus::cancelled);
    CHECK_FALSE(opened);
}

TEST_CASE("cancelled workshop sign in does not open authorization")
{
    std::stop_source stop;
    stop.request_stop();
    bool opened = false;
    CHECK_FALSE(av::workshop::sign_in(stop.get_token(), [&](const std::string&) { opened = true; }));
    CHECK_FALSE(opened);
}

TEST_CASE("workshop session exchange validates offline inputs")
{
    using namespace av::workshop;
    CHECK_THROWS(exchange({CallbackStatus::invalid, "", ""}));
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
    CHECK_FALSE(equip_buddy(first, preferences, "vandal", "none", false));
    CHECK(equipped_buddy(first, preferences, "vandal") == "none");
    CHECK(preferences.dump().find("token") == std::string::npos);
}

TEST_CASE("workshop authorization URL validates offline")
{
    using namespace av::workshop;
    PendingAuth pending{"state", std::string(43, 'v')};
    std::string url = "https://discord.com/oauth2/authorize?client_id=123&redirect_uri=http%3A%2F%2F127.0.0.1%3A7420%2Fapi%2Flocal%2Fworkshop%2Foauth%2Fcallback&response_type=code&scope=identify&state=state&code_challenge=" + pkce_challenge(pending.verifier) + "&code_challenge_method=S256";
    CHECK(validate_authorization_url({{"url", url}}, pending) == url);
    for (const auto& invalid : {url + "&scope=identify", url + "&extra=x", url + "#fragment", url + "%zz", std::string("https://discord.com.evil/") + url})
        CHECK_THROWS(validate_authorization_url({{"url", invalid}}, pending));
    pending.state = "different";
    CHECK_THROWS(validate_authorization_url({{"url", url}}, pending));
}

TEST_CASE("workshop offline authorization callback")
{
    using namespace av::workshop;
    const auto now = std::chrono::steady_clock::now();
    const std::string verifier(43, 'v');
    std::optional<PendingAuth> pending = PendingAuth{"state", verifier, now};
    const std::string path = "/api/local/workshop/oauth/callback?";
    auto call = [&](std::string_view host, std::string_view target, auto time) {
        return handle_auth_callback(pending, host, target, time);
    };
    const auto host = "127.0.0.1:7420";
    CHECK(call("localhost:7420", path + "state=state&code=abc", now).status == CallbackStatus::unrelated);
    CHECK(call(host, "/wrong?state=state&code=abc", now).status == CallbackStatus::unrelated);
    CHECK(call(host, path + "state=wrong&code=abc", now).status == CallbackStatus::unrelated);
    CHECK(call(host, path + "state=state&state=state", now).status == CallbackStatus::invalid);
    CHECK(call(host, path + "state=state&code=abcd&code=efgh", now).status == CallbackStatus::invalid);
    CHECK(call(host, path + "state=state&code=%zz", now).status == CallbackStatus::invalid);
    REQUIRE(pending.has_value());
    auto result = call(host, path + "state=st%61te&code=+a%2Bbc%20", now);
    CHECK(result.status == CallbackStatus::success);
    CHECK(result.code == "a+bc");
    CHECK(result.verifier == verifier);
    CHECK(call(host, path + "state=state&code=abc", now).status == CallbackStatus::unrelated);
    pending = PendingAuth{"state", verifier, now};
    CHECK(call(host, path + "state=state&error=access_denied", now).status == CallbackStatus::cancelled);
    CHECK_FALSE(pending.has_value());
    pending = PendingAuth{"state", verifier, now};
    CHECK(call(host, path + "state=state&code=abc", now + std::chrono::minutes(5) + std::chrono::seconds(1)).status == CallbackStatus::expired);
    CHECK_FALSE(pending.has_value());
    for (auto length : {3, 4, 512, 513}) {
        pending = PendingAuth{"state", verifier, now};
        CHECK(call(host, path + "state=state&code=" + std::string(length, 'a'), now).status ==
            (length >= 4 && length <= 512 ? CallbackStatus::success : CallbackStatus::invalid));
        CHECK_FALSE(pending.has_value());
    }
    pending = PendingAuth{"state", verifier, now};
    CHECK(call(host, path + "state=state&code=abcd", now + std::chrono::minutes(5)).status == CallbackStatus::success);
    pending = PendingAuth{"state", verifier, now};
    CHECK(call(host, path + "state=state&code=%FFabc", now).status == CallbackStatus::invalid);
    for (const auto* code : {"%C2%A0abc", "%C2%A0%EF%BB%BF", "%C3abcd", "ab%00cd"}) {
        pending = PendingAuth{"state", verifier, now};
        CHECK(call(host, path + "state=state&code=" + code, now).status == CallbackStatus::invalid);
    }
    pending = PendingAuth{"state", verifier, now};
    result = call(host, path + "state=state&code=%C2%A0%EF%BB%BFabcd%EF%BB%BF%C2%A0", now);
    CHECK(result.status == CallbackStatus::success);
    CHECK(result.code == "abcd");
    pending = PendingAuth{"state", verifier, now};
    result = call(host, path + "state=state&code=ab%C2%A0cd", now);
    CHECK(result.status == CallbackStatus::success);
    CHECK(result.code == "ab\xC2\xA0" "cd");
    for (auto length : {42, 43, 128, 129}) {
        pending = PendingAuth{"state", std::string(length, 'v'), now};
        CHECK(call(host, path + "state=state&code=abcd", now).status ==
            (length >= 43 && length <= 128 ? CallbackStatus::success : CallbackStatus::invalid));
    }
}

TEST_CASE("workshop offline HTTP callback request")
{
    using namespace av::workshop;
    const std::string start = "GET /api/local/workshop/oauth/callback?state=state&code=abcd HTTP/1.1\r\n";
    const std::string host = "Host: 127.0.0.1:7420\r\n";
    std::optional<PendingAuth> pending = PendingAuth{"state", std::string(43, 'v')};
    for (const auto& request : {start + host + host + "\r\n", start + "\r\n", start + host + " Folded: x\r\n\r\n",
             start + host + "Transfer-Encoding: chunked\r\n\r\n", start + host + "Content-Length: 1\r\n\r\n",
             start + host + "Content-Length: 0\r\nContent-Length: 0\r\n\r\n", start + host + "\r\nbody",
             start + host + "Bad Header: x\r\n\r\n", start + host + "\n\n", std::string(8193, 'x')}) {
        CHECK(handle_auth_request(pending, request).status == CallbackStatus::invalid);
        CHECK(pending.has_value());
    }
    const auto result = handle_auth_request(pending, start + "hOsT: 127.0.0.1:7420\r\nContent-Length: 0\r\n\r\n");
    CHECK(result.status == CallbackStatus::success);
    CHECK(result.code == "abcd");
    CHECK_FALSE(pending.has_value());
}

TEST_CASE("workshop PKCE generates independent URL-safe tokens")
{
    using namespace av::workshop;
    CHECK(pkce_challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") ==
        "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    const auto first = make_pending_auth();
    const auto second = make_pending_auth();
    for (const auto* token : {&first.state, &first.verifier, &second.state, &second.verifier}) {
        CHECK(token->size() == 43);
        CHECK(token->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos);
    }
    CHECK(first.state != first.verifier);
    CHECK(first.state != second.state);
    CHECK(first.verifier != second.verifier);
}
TEST_CASE("workshop rolling boards validate responses")
{
    using namespace av::workshop;
    CHECK(scores_path("0123456789abcdef") == L"/aimval/workshop/v1/workshop/0123456789abcdef/scores?period=rolling&limit=100");
    CHECK(scores_path("0123456789AbCdEf") == L"/aimval/workshop/v1/workshop/0123456789abcdef/scores?period=rolling&limit=100");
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
    CHECK_THROWS(av::workshop::prepare_play_copy("fedcba9876543210", folder, published));
    CHECK_NOTHROW(av::workshop::prepare_play_copy("0123456789abcdef", folder, published));
    CHECK_NOTHROW(av::workshop::prepare_play_copy("0123456789ABCDEF", folder, published));
    const auto path = folder / "workshop-0123456789abcdef.json";
    { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "edited"; }
    CHECK_THROWS(av::workshop::prepare_play_copy("0123456789abcdef", folder, published));
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    CHECK(bytes == "edited");
    in.close();
    auto altered = published;
    altered["item"]["shareCode"] = "fedcba9876543210";
    const auto altered_bytes = altered.dump();
    { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << altered_bytes; }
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
