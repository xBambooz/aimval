#include <doctest/doctest.h>

#include "../server/map_cache.hpp"
#include "../server/status.hpp"
#include "../server/tick_profile.hpp"
#include "av/core/rng.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/rooms.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace {

using namespace std::chrono_literals;

struct FakeClock {
    using duration = std::chrono::nanoseconds;
    using time_point = std::chrono::time_point<FakeClock>;
};

TEST_CASE("Arena preflight refuses draft mode and unknown content")
{
    av::net::ArenaConfig arena;
    arena.map = "ascent";
    av::server::MapCache drafts({}, false, 1, true, {});
    CHECK_THROWS_WITH(drafts.prepare_arena(arena), "Arena servers cannot use draft scenes");
    arena.map = "missing-map";
    av::server::MapCache published({}, false, 1, false, {});
    CHECK_THROWS_AS(published.prepare_arena(arena), std::runtime_error);
}

TEST_CASE("server ticks retain their absolute deadlines after overruns")
{
    const auto epoch = FakeClock::time_point(123ms);
    av::server::TickScheduler<FakeClock> schedule(epoch);
    for (int i = 0; i < 10'000; ++i) {
        const auto expected = epoch + std::chrono::nanoseconds(1s) * i / 128;
        REQUIRE(schedule.deadline() == expected);
        const auto work = i % 100 == 0 ? 8ms : 1ms;
        schedule.finish(expected, expected + work);
    }
    CHECK(schedule.tick() == 10'000);
    const auto health = schedule.take_health();
    CHECK(health.ticks == 10'000);
    CHECK(health.late == 100);
    CHECK(health.maximum == 8ms);
    CHECK(health.total == 10'700ms);
    CHECK(schedule.take_health().ticks == 0);
}

TEST_CASE("server ticks distinguish late starts from work stalls and recover on absolute deadlines")
{
    const auto epoch = FakeClock::time_point(123ms);
    constexpr auto period = av::server::TickScheduler<FakeClock>::period;
    REQUIRE(period == 7'812'500ns);

    const auto runScenario = [&](std::chrono::nanoseconds firstStartOffset,
                                 std::chrono::nanoseconds firstWork) {
        av::server::TickScheduler<FakeClock> schedule(epoch);
        auto cursor = epoch + firstStartOffset;
        for (int i = 0; i < 5; ++i) {
            const auto deadline = epoch + period * i;
            REQUIRE(schedule.deadline() == deadline);
            const auto started = cursor > deadline ? cursor : deadline;
            const auto work = i == 0 ? firstWork : 500us;
            cursor = started + work;
            schedule.finish(started, cursor);
        }
        CHECK(schedule.tick() == 5);
        CHECK(schedule.deadline() == epoch + period * 5);
        const auto health = schedule.take_health();

        const auto boundaryStart = schedule.deadline();
        schedule.finish(boundaryStart, epoch + period * 6);
        CHECK(schedule.tick() == 6);
        CHECK(schedule.deadline() == epoch + period * 6);
        const auto boundaryHealth = schedule.take_health();
        CHECK(boundaryHealth.ticks == 1);
        CHECK(boundaryHealth.late == 0);
        CHECK(boundaryHealth.total == period);
        CHECK(boundaryHealth.maximum == period);
        return health;
    };

    const auto lateStart = runScenario(25ms, 500us);
    CHECK(lateStart.ticks == 5);
    CHECK(lateStart.late == 3);
    CHECK(lateStart.total == 2500us);
    CHECK(lateStart.maximum == 500us);

    const auto workStall = runScenario(0ms, 25ms);
    CHECK(workStall.ticks == 5);
    CHECK(workStall.late == 3);
    CHECK(workStall.total == 27ms);
    CHECK(workStall.maximum == 25ms);
}

TEST_CASE("server status JSON exposes the version, tick and room counts")
{
    const auto status = av::server::status_json({"AimVal \"test\"", 42}, "0.1.0", "abc123",
                                               896, 7s);
    CHECK(status.size() == 12);
    CHECK(status.at("previousGameUdpVersion").get<std::string>() == av::net::previousGameUdpVersion);
    CHECK(status.at("name") == "AimVal \"test\"");
    CHECK(status.at("version") == "0.1.0");
    CHECK(status.at("commit") == "abc123");
    CHECK(status.at("tick") == 896);
    CHECK(status.at("uptimeSeconds") == 7);
    CHECK(status.at("tickRate") == 128);
    CHECK(status.at("rooms") == 0);
    CHECK(status.at("maxRooms") == 42);
    CHECK(status.at("movementRuleset") == "valorant");
}

TEST_CASE("UDP status request and response travel over loopback")
{
    av::net::UdpSocket server;
    server.bind(0, true);
    av::net::UdpSocket client;
    const auto endpoint = av::net::UdpSocket::resolve("127.0.0.1", server.port());
    REQUIRE(client.send(endpoint, av::server::statusQuery));

    const auto expected = av::server::status_json({}, "0.1.0", "abc123", 12, 0s);
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    std::array<char, 1024> buffer{};
    av::net::UdpEndpoint sender{};
    std::optional<std::string_view> reply;
    while (!reply && std::chrono::steady_clock::now() < deadline) {
        av::server::handle_status_requests(server, [&] { return expected.dump(); });
        reply = client.receive(buffer, sender);
        if (!reply) {
            std::this_thread::sleep_for(1ms);
        }
    }
    REQUIRE(reply.has_value());
    CHECK(sender == endpoint);
    CHECK(nlohmann::json::parse(*reply) == expected);
}

TEST_CASE("Duel scene cache omits If-None-Match and restores deleted cache.json")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(AV_TEST_SCRATCH) / "scene-cache-etag";
    std::error_code ignored;
    fs::remove_all(dir, ignored);
    fs::create_directories(dir);

    const std::array<av::sim::Triangle, 2> floor{{
        {{{-30, 0, -30}, {-30, 0, 30}, {30, 0, -30}}},
        {{{-30, 0, 30}, {30, 0, 30}, {30, 0, -30}}}
    }};
    const av::net::MovementMap movement{av::sim::CollisionWorld(floor), {}};
    const auto rules = av::net::network_movement_rules();
    CHECK(rules.min_friction_while_moving());

    const nlohmann::json sceneDoc = {
        {"map", "ascent"},
        {"revision", 1},
        {"setups", {{
            {"id", "scene-1"},
            {"freezeSeconds", 1.0},
            {"timeLimit", 5.0},
            {"sides", {
                {"attacker", {{"spawn", {{"area", {{0, 0, 5}, {0, 0, 5}}}, {"yaw", {0, 0}}}}}},
                {"defender", {{"spawn", {{"area", {{0, 0, -5}, {0, 0, -5}}}, {"yaw", {0, 0}}}}}}
            }}
        }}}
    };

    std::vector<std::string> sentEtags;
    bool return304 = false;
    const av::server::SceneDownload mockDownload = [&](const std::string&, const fs::path& output,
        std::uintmax_t, const fs::path* headersOut, std::string_view ifNoneMatch) {
        sentEtags.emplace_back(ifNoneMatch);
        REQUIRE(headersOut != nullptr);
        std::ofstream hdr(*headersOut, std::ios::binary | std::ios::trunc);
        if (return304 && !ifNoneMatch.empty()) {
            hdr << "HTTP/1.1 304 Not Modified\r\n\r\n";
            return true;
        }
        hdr << "HTTP/1.1 200 OK\r\nETag: \"rev-1\"\r\n\r\n";
        std::ofstream out(output, std::ios::binary | std::ios::trunc);
        out << sceneDoc.dump();
        return out.good();
    };

    const auto first = av::server::fetch_duel_scenes("https://example.invalid/scenes", dir, "ascent",
                                                     movement, rules, 0, mockDownload);
    REQUIRE(first != nullptr);
    CHECK(first->revision == 1);
    CHECK(sentEtags.back().empty());
    const auto cacheFile = dir / "ascent.cache.json";
    const auto etagFile = dir / "ascent.etag";
    CHECK(fs::exists(cacheFile));
    CHECK(fs::exists(etagFile));

    return304 = true;
    const auto unchanged = av::server::fetch_duel_scenes("https://example.invalid/scenes", dir, "ascent",
                                                         movement, rules, 1, mockDownload);
    CHECK(unchanged == nullptr);
    CHECK(sentEtags.back() == "\"rev-1\"");

    // Deleting cache.json while .etag remains must omit If-None-Match and restore cache.json.
    fs::remove(cacheFile);
    REQUIRE_FALSE(fs::exists(cacheFile));
    REQUIRE(fs::exists(etagFile));
    const auto restored = av::server::fetch_duel_scenes("https://example.invalid/scenes", dir, "ascent",
                                                        movement, rules, 0, mockDownload);
    REQUIRE(restored != nullptr);
    CHECK(restored->revision == 1);
    CHECK(sentEtags.back().empty());
    CHECK(fs::exists(cacheFile));

    fs::remove_all(dir, ignored);
}

TEST_CASE("Room creation with empty rulesets folder returns RoomError::rulesetMissing")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(AV_TEST_SCRATCH) / "empty-rulesets";
    std::error_code ignored;
    fs::remove_all(dir, ignored);
    fs::create_directories(dir);
    av::server::MapCache maps(dir, false, 1, false, {}, dir, dir);
    CHECK_THROWS_AS(maps.preload_rules(), av::net::RulesetMissing);

    const auto secret = av::net::random_secret();
    av::net::Rooms rooms(4, secret, [&](std::string_view, std::string_view)
                                        -> std::unique_ptr<av::net::RoomSimulation> {
        const auto rules = std::make_shared<av::net::DuelRules>(dir);
        return nullptr;
    });

    constexpr av::net::UdpEndpoint lobby{11, 7001};
    std::string reply;
    const av::net::SendPacket send = [&](av::net::UdpEndpoint, std::string_view bytes) {
        reply = bytes;
    };
    const auto nonce = av::net::random_tag();
    rooms.admin(lobby, av::net::hello(av::net::Kind::adminHello, nonce), 0, send);
    av::net::Reader r(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::adminChallenge);
    const auto proof = av::net::read_challenge(r);
    REQUIRE(proof.has_value());

    const auto request = av::net::create_room_request(*proof, secret, "ascent", "pvp");
    rooms.admin(lobby, request, 1, send);
    r = av::net::Reader(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::roomError);
    av::net::Tag replyNonce{};
    std::uint8_t errorCode = 0;
    av::net::Tag signature{};
    REQUIRE(r.get(replyNonce));
    REQUIRE(r.get(errorCode));
    REQUIRE(r.get(signature));
    REQUIRE(r.rest.empty());
    CHECK(replyNonce == nonce);
    CHECK(errorCode == static_cast<std::uint8_t>(av::net::RoomError::rulesetMissing));
    CHECK(av::net::same_tag(
        signature, av::net::mac(secret, std::string_view(reply).substr(0, reply.size() - 16))));
    CHECK(rooms.room_count() == 0);

    fs::remove_all(dir, ignored);
}

TEST_CASE("Solo bot room ends after no-human timeout, releases map, and listRooms reports it")
{
    const auto rulesDir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto duelRules = std::make_shared<av::net::DuelRules>(rulesDir);
    const auto rules = av::net::network_movement_rules();
    auto map = std::make_shared<av::net::MovementMap>();
    map->spawns[0].position = {0, 0, -5};
    map->spawns[1].position = {0, 0, 5};
    auto lists = std::make_shared<av::net::DuelSceneLists>();
    auto list = std::make_shared<av::net::DuelSceneList>();
    av::net::DuelSetup setup;
    setup.id = "s1";
    setup.sides[0] = {{0, 0, -5}, {0, 0, -5}, 0, 0, {0, 0, -5}, {{0, 0, -5}}};
    setup.sides[1] = {{0, 0, 5}, {0, 0, 5}, 0, 0, {0, 0, 5}, {{0, 0, 5}}};
    setup.freeze = 0;
    setup.limit = 10 * av::net::tickRate;
    list->scenes.push_back(setup);
    lists->publish(list);

    const auto secret = av::net::random_secret();
    av::net::Rooms rooms(4, secret,
        [&](std::string_view, std::string_view) -> std::unique_ptr<av::net::RoomSimulation> {
            return av::net::make_duel_simulation({map, lists}, rules, duelRules, 1, "vandal",
                "ascent", {});
        },
        av::net::RewindMode::enabled,
        [&](std::string_view rank) {
            return std::make_unique<av::net::DuelBot>(
                av::net::BotProfile::load(
                    std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json",
                    rank), 1);
        });
    rooms.enable_arena({"ascent"});

    constexpr av::net::UdpEndpoint lobby{11, 7001};
    constexpr av::net::UdpEndpoint human{12, 7002};
    std::string reply;
    const av::net::SendPacket send = [&](av::net::UdpEndpoint, std::string_view bytes) {
        reply = bytes;
    };
    const auto nonce = av::net::random_tag();
    rooms.admin(lobby, av::net::hello(av::net::Kind::adminHello, nonce), 0, send);
    av::net::Reader r(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::adminChallenge);
    const auto proof = av::net::read_challenge(r);
    REQUIRE(proof.has_value());

    rooms.admin(lobby, av::net::create_room_request(*proof, secret, "ascent", "duels", "gold"), 0, send);
    r = av::net::Reader(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::roomCreated);
    av::net::Tag roomNonce{}, roomId{};
    REQUIRE(r.get(roomNonce));
    REQUIRE(r.get(roomId));
    CHECK(rooms.room_count() == 1);
    CHECK(map.use_count() > 1);

    // Connect the human peer.
    const auto token = av::net::issue_token(secret, roomId, 60);
    const auto cNonce = av::net::random_tag();
    rooms.receive(human, av::net::hello(av::net::Kind::hello, cNonce), 1, 10, send);
    r = av::net::Reader(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::challenge);
    const auto cProof = av::net::read_challenge(r);
    REQUIRE(cProof.has_value());
    av::net::Writer connect = av::net::message(av::net::Kind::connect);
    connect.put(cProof->nonce);
    connect.put(cProof->cookie);
    av::net::write_token(connect, token);
    av::net::write_slot_skins(connect, {});
    rooms.receive(human, connect.data, 2, 10, send);
    rooms.step(3, send);

    // Query listRooms while human + bot are active.
    const auto listNonce = av::net::random_tag();
    rooms.admin(lobby, av::net::hello(av::net::Kind::adminHello, listNonce), 3, send);
    r = av::net::Reader(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::adminChallenge);
    const auto lProof = av::net::read_challenge(r);
    REQUIRE(lProof.has_value());
    av::net::Writer listReq = av::net::message(av::net::Kind::listRooms);
    listReq.put(lProof->nonce);
    listReq.put(lProof->cookie);
    listReq.put(av::net::mac(secret, listReq.data));
    rooms.admin(lobby, listReq.data, 3, send);
    r = av::net::Reader(reply);
    REQUIRE(av::net::read_kind(r) == av::net::Kind::roomList);
    av::net::Tag rlNonce{};
    REQUIRE(r.get(rlNonce));
    REQUIRE(r.rest.size() > 16);
    const auto jsonText = r.rest.substr(0, r.rest.size() - 16);
    const auto listed = nlohmann::json::parse(jsonText);
    REQUIRE(listed.is_array());
    REQUIRE(listed.size() == 2);
    CHECK(listed[0].at("map") == "ascent");
    CHECK(listed[0].at("mode") == "arena");
    CHECK(listed[0].at("gameUdpVersion") == std::string(av::net::gameUdpVersion));
    CHECK(listed[0].at("capacity") == 8);
    CHECK(listed[1].at("map") == "ascent");
    CHECK(listed[1].at("mode") == "duels");
    CHECK(listed[1].at("humans") == 1);
    CHECK(listed[1].at("bots") == 1);

    // Stop sending human packets: peerTimeout (5s) removes human, noHumanTimeout (10s) ends solo room.
    for (av::net::Tick t = 4; t <= 4 + av::net::peerTimeout + av::net::noHumanTimeout + 2; ++t) {
        rooms.step(t, send);
    }
    CHECK(rooms.room_count() == 0);
    CHECK(map.use_count() == 1);

    // Verify status_json includes rejectedScenes within maxDatagram.
    const std::array<av::server::RejectedScene, 1> rejected{{{"ascent", "bad-1", "Spawn fails"}}};
    const auto st = av::server::status_json({}, "0.1.0", "abc", 10, 1s, 0, rejected);
    REQUIRE(st.contains("rejectedScenes"));
    CHECK(st.at("rejectedScenes").size() == 1);
    CHECK(st.dump().size() <= av::net::maxDatagram);
}

TEST_CASE("TickPhaseProfile is a no-op when disabled and attributes phases when enabled")
{
    av::server::TickPhaseProfile disabled(false);
    disabled.record(av::server::TickPhase::admin, 5ms);
    disabled.finish_tick(5ms, true);
    CHECK(disabled.ticks() == 0);

    av::server::TickPhaseProfile enabled(true);
    enabled.record(av::server::TickPhase::console, 10us);
    enabled.record(av::server::TickPhase::gameNet, 20us);
    enabled.record(av::server::TickPhase::admin, 300us);
    enabled.record(av::server::TickPhase::mapPoll, 5us);
    enabled.record(av::server::TickPhase::roomStep, 70us);
    enabled.record(av::server::TickPhase::report, 2us);
    enabled.finish_tick(407us, false);

    enabled.record(av::server::TickPhase::roomStep, 130us);
    enabled.finish_tick(130us, true);

    CHECK(enabled.ticks() == 2);
    CHECK(enabled.late() == 1);
    CHECK(enabled.phase(av::server::TickPhase::roomStep).total == 200us);
    CHECK(enabled.phase(av::server::TickPhase::roomStep).maximum == 130us);
    CHECK(enabled.phase(av::server::TickPhase::admin).maximum == 300us);

    std::ostringstream out;
    enabled.report(out);
    const auto text = out.str();
    CHECK(text.find("Tick phase profile: 2 ticks, late 1") != std::string::npos);
    CHECK(text.find("admin 150.00 us (max 300.00 us)") != std::string::npos);
    CHECK(text.find("roomStep 100.00 us (max 130.00 us)") != std::string::npos);
}

TEST_CASE("StatusCache reuses per-tick output and receive_datagrams_budgeted defers excess packets")
{
    av::server::StatusCache cache;
    int builds = 0;
    const auto build = [&] {
        ++builds;
        return std::string("{\"tick\":") + std::to_string(builds) + "}";
    };
    CHECK(cache.get(10, build) == "{\"tick\":1}");
    CHECK(cache.get(10, build) == "{\"tick\":1}");
    CHECK(builds == 1);
    CHECK(cache.get(11, build) == "{\"tick\":2}");
    CHECK(builds == 2);
    cache.invalidate();
    CHECK(cache.get(11, build) == "{\"tick\":3}");
    CHECK(builds == 3);

    av::net::UdpSocket server;
    server.bind(0, true);
    av::net::UdpSocket client;
    const auto endpoint = av::net::UdpSocket::resolve("127.0.0.1", server.port());
    REQUIRE(client.send(endpoint, "one"));
    REQUIRE(client.send(endpoint, "two"));
    REQUIRE(client.send(endpoint, "three"));

    std::vector<std::string> firstTick;
    std::vector<std::string> secondTick;
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (firstTick.empty() && std::chrono::steady_clock::now() < deadline) {
        av::server::receive_datagrams_budgeted(server, 8,
            [&] { return firstTick.empty(); },
            [&](av::net::UdpEndpoint, std::string_view packet) {
                firstTick.emplace_back(packet);
            });
        if (firstTick.empty()) std::this_thread::sleep_for(1ms);
    }
    REQUIRE(firstTick.size() == 1);
    CHECK(firstTick[0] == "one");

    while (secondTick.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        av::server::receive_datagrams(server, 8,
            [&](av::net::UdpEndpoint, std::string_view packet) {
                secondTick.emplace_back(packet);
            });
        if (secondTick.size() < 2) std::this_thread::sleep_for(1ms);
    }
    REQUIRE(secondTick.size() == 2);
    CHECK(secondTick[0] == "two");
    CHECK(secondTick[1] == "three");
}

} // namespace
