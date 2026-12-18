#include "av/net/rooms.hpp"
#include "av/net/client.hpp"
#include "av/core/rng.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/moves.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <numbers>
#include <optional>
#include <tuple>
#include <vector>

namespace {

using namespace av::net;

struct Exchange {
    std::string secret = random_secret();
    Rooms rooms;
    UdpEndpoint lobby{42, 7010};
    std::vector<std::string> replies;
    SendPacket send = [&](UdpEndpoint, std::string_view bytes) {
        replies.emplace_back(bytes);
    };

    explicit Exchange(std::size_t limit = 1, SimulationFactory factory = make_placeholder_simulation,
                      SoloBotFactory solo = {}, DuelFlagSink flags = {})
        : rooms(limit, secret, std::move(factory), RewindMode::enabled, std::move(solo), {},
                {}, std::move(flags)) {}

    Challenge challenge(UdpEndpoint from, Tick tick, Kind kind = Kind::hello,
                        GameProtocol protocol = GameProtocol::current)
    {
        const auto nonce = random_tag();
        replies.clear();
        if (kind == Kind::adminHello) {
            rooms.admin(from, hello(kind, nonce), tick, send);
        } else {
            rooms.receive(from, hello(kind, nonce, protocol), tick, 1000, send);
        }
        REQUIRE(replies.size() == 1);
        Reader body(replies[0]);
        const auto actual = read_kind(body, protocol);
        REQUIRE(actual == (kind == Kind::hello ? Kind::challenge : Kind::adminChallenge));
        const auto result = read_challenge(body);
        REQUIRE(result.has_value());
        REQUIRE(result->nonce == nonce);
        return *result;
    }

    std::string create_request(Tick tick, std::string_view mode = "duel", std::string_view bot = {},
                               const std::array<Tag, roomCapacity>& seats = {})
    {
        const auto proof = challenge(lobby, tick, Kind::adminHello);
        return create_room_request(proof, secret, "ascent", mode, bot, seats);
    }

    Tag create(std::string_view packet, Tick tick)
    {
        replies.clear();
        rooms.admin(lobby, packet, tick, send);
        REQUIRE(replies.size() == 1);
        Reader body(replies[0]);
        REQUIRE(read_kind(body) == Kind::roomCreated);
        Tag nonce, id, signature;
        REQUIRE(body.get(nonce));
        REQUIRE(body.get(id));
        REQUIRE(body.get(signature));
        REQUIRE(body.rest.empty());
        REQUIRE(same_tag(signature, mac(secret, std::string_view(replies[0]).substr(0, 36))));
        return id;
    }

    static std::string connect(const Challenge& proof, const RoomToken& token,
                               const SlotSkins& skins = {}, GameProtocol protocol = GameProtocol::current)
    {
        auto writer = message(Kind::connect, protocol);
        writer.put(proof.nonce);
        writer.put(proof.cookie);
        write_token(writer, token);
        write_slot_skins(writer, skins);
        return writer.data;
    }

    Header welcome(const Tag& key, GameProtocol protocol = GameProtocol::current)
    {
        REQUIRE(replies.size() == 1);
        Header header;
        Reader body({});
        REQUIRE(open(Kind::welcome, replies[0], key, header, body, protocol));
        return header;
    }

    auto status(const Tag& room, Tick tick, Kind kind = Kind::sessionStatus)
    {
        const auto proof = challenge(lobby, tick, Kind::adminHello);
        auto request = message(kind);
        request.put(proof.nonce);
        request.put(proof.cookie);
        request.put(room);
        request.put(mac(secret, request.data));
        replies.clear();
        rooms.admin(lobby, request.data, tick, send);
        REQUIRE(replies.size() == 1);
        REQUIRE(replies[0].size() <= maxDatagram);
        Reader body(replies[0]);
        REQUIRE(read_kind(body) == Kind::sessionReport);
        Tag nonce, signature;
        std::uint8_t active = 0;
        std::uint32_t generation = 0;
        std::array<std::array<std::uint32_t, 3>, roomCapacity> counters{};
        REQUIRE(body.get(nonce));
        REQUIRE(nonce == proof.nonce);
        REQUIRE(body.get(active));
        REQUIRE(body.get(generation));
        for (auto& seat : counters) {
            for (auto& count : seat) REQUIRE(body.get(count));
        }
        std::uint32_t scenes, reservation;
        REQUIRE(body.get(scenes));
        REQUIRE(body.get(reservation));
        REQUIRE(body.get(signature));
        REQUIRE(body.rest.empty());
        REQUIRE(same_tag(signature, mac(secret, std::string_view(replies[0]).substr(0, replies[0].size() - 16))));
        return std::tuple(active != 0, generation, counters);
    }

    void redeem(UdpEndpoint endpoint, const RoomToken& token, Tick tick)
    {
        const auto proof = challenge(endpoint, tick);
        replies.clear();
        rooms.receive(endpoint, connect(proof, token), tick, 1000, send);
    }

    Challenge join(Client& client, UdpEndpoint endpoint, Tick tick)
    {
        replies.clear();
        rooms.receive(endpoint, client.step(tick, {}), tick, 1000, send);
        REQUIRE(replies.size() == 1);
        Reader challengeBody(replies[0]);
        REQUIRE(read_kind(challengeBody) == Kind::challenge);
        const auto proof = read_challenge(challengeBody);
        REQUIRE(proof);
        client.receive(replies[0], tick);
        replies.clear();
        rooms.receive(endpoint, client.step(tick, {}), tick, 1000, send);
        REQUIRE(replies.size() == 1);
        client.receive(replies[0], tick);
        REQUIRE(client.status() == Client::Status::connected);
        return *proof;
    }
};

struct DuelFixture {
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    av::sim::MovementRules movement = network_movement_rules();
    std::shared_ptr<DuelRules> rules = std::make_shared<DuelRules>(data / "rulesets");
    std::shared_ptr<std::vector<DuelSetup>> setups = std::make_shared<std::vector<DuelSetup>>();
    std::vector<std::tuple<Tag, std::string, DuelFlag>> flags;
    Exchange exchange{1, [&](auto, auto) {
        return make_duel_simulation(std::make_shared<MovementMap>(), movement, rules, setups, 105);
    }, [&](auto rank) {
        return std::make_unique<DuelBot>(BotProfile::load(data / "duels/bot-ranks.json", rank), 42);
    }, [&](const Tag& room, std::string_view map, const DuelFlag& flag) {
        flags.emplace_back(room, std::string(map), flag);
        return true;
    }};

    DuelFixture()
    {
        const av::sim::Vec3 a(0, 0, 2), b(0, 0, -2);
        setups->push_back({"test", {{{a, a, 0, 0, a}, {b, b, 0, 0, b}}}, 1, 2, 1});
    }
};

TEST_CASE("Duel inputs shed temporary network delay when the next round starts")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const auto room = net.create(net.create_request(0, "duels"), 0);
    const std::array endpoints{UdpEndpoint{10, 9000}, UdpEndpoint{10, 9001}};
    std::array clients{Client(issue_token(net.secret, room, 1030), predict_placeholder_move),
                       Client(issue_token(net.secret, room, 1030), predict_placeholder_move)};
    for (std::size_t i = 0; i < 2; ++i) net.join(clients[i], endpoints[i], 1);

    std::deque<std::string> delayed;
    for (Tick tick = 2; tick <= 500; ++tick) {
        net.rooms.receive(endpoints[1], clients[1].step(tick, {}), tick, 1000, net.send);
        delayed.push_back(clients[0].step(tick, {}));
        while (delayed.size() > (tick < 45 ? 32u : 3u)) {
            net.rooms.receive(endpoints[0], delayed.front(), tick, 1000, net.send);
            delayed.pop_front();
        }
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            clients[to == endpoints[1]].receive(packet, tick);
        });
        if (tick == 44) CHECK(clients[0].next_move_tick() >= tick + 32);
        if (clients[0].latest().duel && clients[0].latest().duel->round == 2) break;
    }
    REQUIRE(clients[0].latest().duel);
    REQUIRE(clients[0].latest().duel->round == 2);
    CHECK(clients[0].next_move_tick() == clients[0].latest().tick + 3 + 1 + moveRedundancy);
    CHECK(clients[1].next_move_tick() == clients[1].latest().tick + 1 + moveRedundancy);
}

TEST_CASE("Duel spray starts on time after a delay spike in the same fight")
{
    DuelFixture fixture;
    fixture.setups->front().limit = 600;
    auto& net = fixture.exchange;
    const auto room = net.create(net.create_request(0, "duels"), 0);
    const std::array endpoints{UdpEndpoint{10, 9000}, UdpEndpoint{10, 9001}};
    std::array clients{Client(issue_token(net.secret, room, 1030), predict_placeholder_move),
                       Client(issue_token(net.secret, room, 1030), predict_placeholder_move)};
    for (std::size_t i = 0; i < 2; ++i) net.join(clients[i], endpoints[i], 1);
    std::deque<std::string> delayed;
    std::vector<Tick> shots;
    for (Tick tick = 2; tick <= 410; ++tick) {
        net.rooms.receive(endpoints[1], clients[1].step(tick, {}), tick, 1000, net.send);
        av::sim::PlayerInput input;
        input.yaw = 16384; // Fire across the empty map, away from the other player.
        input.shotCount = tick >= 300 && tick < 380;
        const auto packet = clients[0].step(tick, input);
        delayed.push_back(packet);
        while (delayed.size() > (tick >= 50 && tick < 105 ? 32u : 3u)) {
            if (!delayed.front().empty())
                net.rooms.receive(endpoints[0], delayed.front(), tick, 1000, net.send);
            delayed.pop_front();
        }
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            auto& client = clients[to == endpoints[1]];
            client.receive(packet, tick);
            if (client.latest().duel && client.latest().duel->phase == DuelPhase::loading)
                client.map_ready(client.latest().duel->loadId);
        });
        if (tick == 104) CHECK(clients[0].next_move_tick() >= tick + 32);
        for (const auto& event : clients[1].take_events(tick))
            if (std::holds_alternative<ShotEvent>(event.payload)) shots.push_back(tick);
    }
    REQUIRE(clients[0].latest().duel);
    REQUIRE(clients[0].latest().duel->round == 1);
    REQUIRE(shots.size() >= 6);
    CHECK(shots.front() <= 310);
    CHECK(shots.back() < 390);
    for (std::size_t i = 1; i < shots.size(); ++i) {
        CHECK(shots[i] - shots[i - 1] <= 14);
    }
}

TEST_CASE("Duel movement recovers after a frame stall consumes the network lead")
{
    DuelFixture fixture;
    fixture.setups->front().limit = 500;
    const std::array floor{
        av::sim::Triangle{{{-30, 0, -30}, {30, 0, 30}, {30, 0, -30}}},
        av::sim::Triangle{{{-30, 0, -30}, {-30, 0, 30}, {30, 0, 30}}}};
    auto map = std::make_shared<MovementMap>();
    map->collision = av::sim::CollisionWorld(floor);
    Exchange net(1, [&](auto, auto) {
        return make_duel_simulation(map, fixture.movement, fixture.rules, fixture.setups, 105);
    });
    std::vector<nlohmann::json> events;
    net.rooms.set_movement_log([&](std::string row) { events.push_back(nlohmann::json::parse(row)); });
    const auto room = net.create(net.create_request(0, "duels"), 0);
    const std::array endpoints{UdpEndpoint{10, 9000}, UdpEndpoint{10, 9001}};
    std::array clients{Client(issue_token(net.secret, room, 1030), predict_placeholder_move),
                       Client(issue_token(net.secret, room, 1030), predict_placeholder_move)};
    for (std::size_t i = 0; i < 2; ++i) net.join(clients[i], endpoints[i], 1);
    std::deque<std::string> upstream;
    for (Tick tick = 2; tick <= 180; ++tick) {
        net.rooms.receive(endpoints[1], clients[1].step(tick, {}), tick, 1000, net.send);
        if (tick < 20 || tick >= 60) {
            av::sim::PlayerInput input;
            if (tick >= 60) input.moveAxes[0] = 127;
            upstream.push_back(clients[0].step(tick < 20 ? tick : tick - 40, input));
        }
        if (!upstream.empty() && (tick < 20 || tick >= 63)) {
            net.rooms.receive(endpoints[0], upstream.front(), tick, 1000, net.send);
            upstream.pop_front();
        }
        if (tick == 18)
            net.rooms.receive(endpoints[0], clients[0].movement_report(), tick, 1000, net.send);
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            auto& client = clients[to == endpoints[1]];
            if (to == endpoints[0] && tick >= 20 && tick < 60) return;
            client.receive(packet, to == endpoints[0] && tick >= 60 ? tick - 40 : tick);
            if (client.latest().duel && client.latest().duel->phase == DuelPhase::loading)
                client.map_ready(client.latest().duel->loadId);
        });
    }
    REQUIRE(clients[1].latest().duel);
    REQUIRE(clients[1].latest().duel->phase == DuelPhase::fight);
    const auto& pos = clients[1].latest().players[0].movement.position;
    CHECK(std::hypot(pos.x, pos.z - 2) > 0.2);
    REQUIRE(clients[0].status() == Client::Status::connected);
    REQUIRE(events.size() >= 4);
    CHECK(events[2]["event"] == "packet_gap");
    CHECK(events[2]["seat"] == 0);
    CHECK(events[2].contains("positionCorrections"));
    CHECK(events.back()["event"] == "recovered");
    CHECK(events.back()["applied"][0] == 127);
    CHECK(events.back()["late"] > 0);
}

TEST_CASE("Duel clients acknowledge staged maps over UDP and skipped scenes leave seat counters alone")
{
    DuelFixture fixture;
    auto lists = std::make_shared<DuelSceneLists>();
    REQUIRE(lists->publish(std::make_shared<DuelSceneList>(DuelSceneList{1, *fixture.setups})));
    const auto map = DuelMap{std::make_shared<MovementMap>(), lists};
    Exchange net(1, [&](std::string_view name, std::string_view) {
        return make_duel_simulation(map, fixture.movement, fixture.rules, 105, "vandal", name,
            [&](std::string_view) { return std::optional(map); });
    });
    const auto room = net.create(net.create_request(0, "duels"), 0);
    REQUIRE(room != Tag{});
    const auto predict = [](PlayerState state, const av::sim::PlayerInput&) { return state; };
    const std::array endpoints{UdpEndpoint{10, 9000}, UdpEndpoint{10, 9001}};
    std::array clients{Client(issue_token(net.secret, room, 1030), predict),
                       Client(issue_token(net.secret, room, 1030), predict)};
    for (std::size_t i = 0; i < clients.size(); ++i) net.join(clients[i], endpoints[i], 1);
    const auto deliver = [&](Tick tick) {
        for (std::size_t i = 0; i < clients.size(); ++i)
            net.rooms.receive(endpoints[i], clients[i].step(tick, {}), tick, 1000, net.send);
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            clients[to == endpoints[1]].receive(packet, tick);
        });
    };
    const auto state = [&]() -> const DuelState& { return *clients[0].latest().duel; };
    deliver(2);
    REQUIRE(clients[0].latest().duel);
    REQUIRE(state().phase == DuelPhase::loading);
    for (auto& client : clients) client.map_ready(state().loadId);
    deliver(3);
    REQUIRE(state().phase == DuelPhase::freeze);

    const auto proof = net.challenge(net.lobby, 4, Kind::adminHello);
    auto request = message(Kind::loadRoomMap);
    request.put(proof.nonce);
    request.put(proof.cookie);
    request.put(room);
    request.put(std::uint8_t{5});
    request.data.append("abyss");
    request.put(mac(net.secret, request.data));
    const auto requestMap = [&](Tick tick) {
        net.replies.clear();
        net.rooms.admin(net.lobby, request.data, tick, net.send);
        REQUIRE(net.replies.size() == 1);
        Reader response(net.replies.front());
        CHECK(read_kind(response) == Kind::roomStatus);
        Tag nonce, accepted;
        REQUIRE(response.get(nonce));
        REQUIRE(response.get(accepted));
        CHECK(nonce == proof.nonce);
        CHECK(accepted == room);
    };
    requestMap(4);
    for (auto& client : clients) client.duel_control(DuelControl::skip);
    deliver(4);
    REQUIRE(state().phase == DuelPhase::result);
    CHECK(state().result.reason == DuelEnd::skipped);
    CHECK(state().result.round == 1);
    const auto [active, initialGeneration, results] = net.status(room, 4);
    CHECK(active);
    CHECK(initialGeneration == 1);
    CHECK(results == decltype(results){});

    auto now = state().deadline;
    deliver(now++);
    REQUIRE(state().phase == DuelPhase::loading);
    CHECK(state().loadingMap == "abyss");
    requestMap(now);
    clients[0].map_ready(state().loadId);
    deliver(now++);
    CHECK(state().phase == DuelPhase::loading);
    CHECK(std::get<1>(net.status(room, now)) == 1);
    SUBCASE("a failed load returns both clients to the previous map")
    {
        const auto deadline = state().deadline;
        clients[1].map_ready(state().loadId, false);
        deliver(now);
        REQUIRE(now < deadline);
        CHECK(state().round == 2);
        CHECK(state().result.round == 1);
        CHECK(state().result.reason == DuelEnd::skipped);
        CHECK(state().loadingMap.empty());
        for (const auto& client : clients) {
            REQUIRE(client.latest().duel);
            CHECK(client.latest().duel->phase == DuelPhase::freeze);
            CHECK(client.latest().duel->map == "ascent");
            CHECK(client.latest().duel->mapGeneration == 1);
        }
        std::vector<DuelPhase> phases;
        for (const auto& event : clients[0].take_events(now)) {
            if (const auto* phase = std::get_if<PhaseEvent>(&event.payload)) phases.push_back(phase->phase);
        }
        CHECK(phases == std::vector<DuelPhase>{DuelPhase::loading, DuelPhase::freeze,
            DuelPhase::result, DuelPhase::loading, DuelPhase::freeze});
        return;
    }
    SUBCASE("both clients ready commit the new map")
    {
        clients[1].map_ready(state().loadId);
        deliver(now);
        CHECK(state().phase == DuelPhase::freeze);
        CHECK(state().map == "abyss");
        CHECK(state().mapGeneration == 2);
        CHECK(std::get<1>(net.status(room, now)) == 2);
        CHECK(state().round == 2);
        CHECK(state().result.round == 0);
        std::vector<DuelPhase> phases;
        for (const auto& event : clients[0].take_events(now)) {
            if (const auto* phase = std::get_if<PhaseEvent>(&event.payload)) phases.push_back(phase->phase);
        }
        CHECK(phases == std::vector<DuelPhase>{DuelPhase::loading, DuelPhase::freeze,
            DuelPhase::result, DuelPhase::loading, DuelPhase::freeze});
    }
}

TEST_CASE("Duel room flag reasons reach the server sink once per seat")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const auto room = net.create(net.create_request(0, "duels"), 0);
    REQUIRE(room != Tag{});
    const auto predict = [](PlayerState state, const av::sim::PlayerInput&) { return state; };
    const std::array endpoints{UdpEndpoint{20, 9100}, UdpEndpoint{20, 9101}};
    std::array clients{Client(issue_token(net.secret, room, 1030), predict),
                       Client(issue_token(net.secret, room, 1030), predict)};
    for (std::size_t i = 0; i < clients.size(); ++i) net.join(clients[i], endpoints[i], 1);
    const auto deliver = [&](Tick tick) {
        for (std::size_t i = 0; i < clients.size(); ++i)
            net.rooms.receive(endpoints[i], clients[i].step(tick, {}), tick, 1000, net.send);
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            clients[to == endpoints[1]].receive(packet, tick);
        });
    };
    deliver(2);
    REQUIRE(clients[0].latest().duel);
    REQUIRE(clients[0].latest().duel->phase == DuelPhase::freeze);
    clients[0].duel_control(DuelControl::flagSeen);
    clients[1].duel_control(DuelControl::flagAngle);
    deliver(3);
    REQUIRE(fixture.flags.size() == 2);
    CHECK(std::get<0>(fixture.flags[0]) == room);
    CHECK(std::get<1>(fixture.flags[0]) == "ascent");
    CHECK(std::get<2>(fixture.flags[0]).seat == 0);
    CHECK(std::get<2>(fixture.flags[0]).reason == DuelFlagReason::seenAtSpawn);
    CHECK(std::get<2>(fixture.flags[0]).scene == "test");
    CHECK(std::get<2>(fixture.flags[1]).seat == 1);
    CHECK(std::get<2>(fixture.flags[1]).reason == DuelFlagReason::unfairAngle);
    clients[0].duel_control(DuelControl::flagStuck);
    deliver(4);
    CHECK(fixture.flags.size() == 2);
}

TEST_CASE("A host client map request crosses the input wire and both seats load it")
{
    DuelFixture fixture;
    auto lists = std::make_shared<DuelSceneLists>();
    REQUIRE(lists->publish(std::make_shared<DuelSceneList>(DuelSceneList{1, *fixture.setups})));
    const auto map = DuelMap{std::make_shared<MovementMap>(), lists};
    Exchange net(1, [&](std::string_view name, std::string_view) {
        return make_duel_simulation(map, fixture.movement, fixture.rules, 105, "vandal", name,
            [&](std::string_view) { return std::optional(map); });
    });
    const auto room = net.create(net.create_request(0, "duels"), 0);
    REQUIRE(room != Tag{});
    const auto predict = [](PlayerState state, const av::sim::PlayerInput&) { return state; };
    const std::array endpoints{UdpEndpoint{10, 9000}, UdpEndpoint{10, 9001}};
    std::array clients{Client(issue_token(net.secret, room, 1030), predict),
                       Client(issue_token(net.secret, room, 1030), predict)};
    for (std::size_t i = 0; i < clients.size(); ++i) net.join(clients[i], endpoints[i], 1);
    Tick now = 2;
    const auto deliver = [&](Tick tick) {
        for (std::size_t i = 0; i < clients.size(); ++i)
            net.rooms.receive(endpoints[i], clients[i].step(tick, {}), tick, 1000, net.send);
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            clients[to == endpoints[1]].receive(packet, tick);
        });
    };
    const auto state = [&]() -> const DuelState& { return *clients[0].latest().duel; };
    deliver(now);
    REQUIRE(state().phase == DuelPhase::loading);
    for (auto& client : clients) client.map_ready(state().loadId);
    deliver(++now);
    REQUIRE(state().phase == DuelPhase::freeze);
    CHECK(state().map == "ascent");
    CHECK(state().mapGeneration == 1);

    for (auto& client : clients) client.duel_control(DuelControl::skip);
    deliver(++now);
    REQUIRE(state().phase == DuelPhase::result);
    clients[0].request_map("abyss");
    while (state().phase != DuelPhase::loading && now < 400) deliver(++now);
    REQUIRE(state().phase == DuelPhase::loading);
    CHECK(state().loadingMap == "abyss");
    CHECK(state().mapGeneration == 1);

    for (auto& client : clients) client.map_ready(state().loadId);
    deliver(++now);
    REQUIRE(state().phase == DuelPhase::freeze);
    CHECK(state().map == "abyss");
    CHECK(state().mapGeneration == 2);
    CHECK(state().round == 2);
    for (const auto& client : clients) {
        REQUIRE(client.latest().duel);
        CHECK(client.latest().duel->map == "abyss");
        CHECK(client.latest().duel->mapGeneration == 2);
    }
}

TEST_CASE("Duel session reserves both tickets across simultaneous drops")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const std::array seats{random_tag(), random_tag()};
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    REQUIRE(room != Tag{});
    const auto [initialActive, mapGeneration, initial] = net.status(room, 0);
    CHECK(initialActive);
    CHECK(mapGeneration == 1);
    CHECK(initial[0][2] == 0);

    const UdpEndpoint oldHost{10, 9000}, oldGuest{11, 9001}, host{12, 9002}, guest{13, 9003};
    const auto hostToken = issue_token(net.secret, room, 1030, seats[0]);
    const auto guestToken = issue_token(net.secret, room, 1030, seats[1]);
    net.redeem(host, issue_token(net.secret, room, 1030), 2);
    CHECK(net.replies.empty());
    const auto predict = [](PlayerState state, const av::sim::PlayerInput&) { return state; };
    Client a(hostToken, predict), b(guestToken, predict);
    net.join(b, oldGuest, 2);
    net.join(a, oldHost, 2);
    const auto deliver = [&](Tick tick) {
        net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
            if (to == oldHost || to == host) a.receive(packet, tick);
            if (to == oldGuest || to == guest) b.receive(packet, tick);
        });
    };
    deliver(2);
    REQUIRE(a.latest().duel);
    REQUIRE(b.latest().duel);
    CHECK(a.latest().duel->slot == 0);
    CHECK(b.latest().duel->slot == 1);
    CHECK(a.latest().duel->phase == DuelPhase::freeze);
    deliver(3);
    deliver(5);
    REQUIRE(a.latest().duel->result.round == 1);
    REQUIRE(a.latest().duel->result.winner == 0);
    CHECK(std::get<2>(net.status(room, 5))[0][2] == 1);
    deliver(5 + fixture.rules->resultTicks);
    REQUIRE(a.latest().duel->phase == DuelPhase::freeze);
    REQUIRE(a.latest().duel->round == 2);

    const Tick drop = 2 + peerTimeout;
    deliver(drop);
    CHECK(net.rooms.peer_count() == 0);
    CHECK(std::get<0>(net.status(room, drop)));

    SUBCASE("Rejoin from a new endpoint and keep the seat and score")
    {
        const auto oldId = a.id();
        net.redeem(host, hostToken, drop + 1);
        CHECK(net.replies.empty());
        a = Client(issue_token(net.secret, room, 1030, seats[0]), predict);
        b = Client(issue_token(net.secret, room, 1030, seats[1]), predict);
        net.join(a, host, drop + 1);
        deliver(drop + 1);
        REQUIRE(a.latest().duel);
        CHECK(a.latest().duel->phase == DuelPhase::waiting);
        net.join(b, guest, drop + 2);
        deliver(drop + 2);
        CHECK(a.id() != oldId);
        CHECK(a.latest().duel->slot == 0);
        CHECK(b.latest().duel->slot == 1);
        CHECK(a.latest().duel->phase == DuelPhase::freeze);
        CHECK(a.latest().duel->round == 3);
        net.rooms.receive(host, a.leave(), drop + 3, 1000, net.send);
        deliver(drop + 3);
        CHECK(b.latest().duel->phase == DuelPhase::complete);
        const auto [active, generation, counters] = net.status(room, drop + 3);
        CHECK_FALSE(active);
        CHECK(generation == mapGeneration);
        CHECK(counters[0] == counters[1]);
        CHECK(counters[0][2] == 1);
    }

    SUBCASE("End after the first drop's 60-second deadline")
    {
        const Tick deadline = drop + emptyRoomTimeout;
        deliver(deadline - 1);
        CHECK(std::get<0>(net.status(room, deadline - 1)));
        net.redeem(host, issue_token(net.secret, room, 1030, seats[0]), deadline);
        CHECK(net.replies.empty());
        deliver(deadline);
        const auto [active, generation, counters] = net.status(room, deadline);
        CHECK_FALSE(active);
        CHECK(generation == mapGeneration);
        CHECK(counters[1][2] == 1);
        CHECK(net.rooms.room_count() == 0);
    }

    SUBCASE("End through the lobby while both seats are disconnected")
    {
        const auto [active, generation, counters] = net.status(room, drop + 1, Kind::endSession);
        CHECK_FALSE(active);
        CHECK(generation == mapGeneration);
        CHECK(counters[0][2] == 1);
        deliver(drop + 1);
        CHECK(net.rooms.room_count() == 0);
    }
}

TEST_CASE("Duel session attributes wins and losses to the reserved seat")
{
    struct SettledDuel final : RoomSimulation {
        DuelState state;
        PlayerStates step(Tick, const std::array<PlayerMove, roomCapacity>& moves) override
        {
            if (moves[0].id && moves[1].id) state.result.round = state.round = 1;
            return {};
        }
        Hitboxes hitboxes(const PlayerStates&) const override { return {}; }
        std::uint64_t fire(const PlayerMove&, av::sim::ShotInput, const Hitboxes&) override
        {
            return 0;
        }
        const DuelState* duel_state() const override { return &state; }
    };
    for (const std::uint8_t winner : {1, 2}) {
        CAPTURE(winner);
        Exchange net(1, [winner](auto, auto) {
            auto sim = std::make_unique<SettledDuel>();
            sim->state.result.winner = winner;
            return sim;
        });
        const std::array seats{random_tag(), random_tag()};
        const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
        net.redeem({11, 9001}, issue_token(net.secret, room, 1030, seats[1]), 1);
        net.redeem({10, 9000}, issue_token(net.secret, room, 1030, seats[0]), 1);
        REQUIRE(net.rooms.peer_count() == 2);
        net.rooms.step(1, net.send);
        net.rooms.step(2, net.send);
        const auto counters = std::get<2>(net.status(room, 2));
        CHECK(counters[winner - 1] == std::array<std::uint32_t, 3>{1, 0, 0});
        CHECK(counters[2 - winner] == std::array<std::uint32_t, 3>{0, 1, 0});
    }
}

TEST_CASE("Duel tickets cannot redeem the other seat or replace a connected peer")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const std::array seats{random_tag(), random_tag()};
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    const UdpEndpoint host{10, 9000}, other{11, 9001};
    const auto hostToken = issue_token(net.secret, room, 1030, seats[0]);
    net.redeem(host, hostToken, 1);
    REQUIRE(net.replies.size() == 1);
    net.redeem(other, hostToken, 2);
    CHECK(net.replies.empty());
    net.redeem(other, issue_token(net.secret, room, 1030, seats[0]), 2);
    CHECK(net.replies.empty());
    REQUIRE(net.rooms.peer_count() == 1);
    Client guest(issue_token(net.secret, room, 1030, seats[1]), predict_placeholder_move);
    net.join(guest, other, 2);
    net.rooms.step(2, [&](UdpEndpoint endpoint, std::string_view packet) {
        if (endpoint == other) guest.receive(packet, 2);
    });
    REQUIRE(guest.latest().duel);
    CHECK(guest.latest().duel->slot == 1);
}

TEST_CASE("Launched Duel closes if only one seat connects and stays connected")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    std::array seats{random_tag(), random_tag()};
    SUBCASE("Launched party") {}
    SUBCASE("Legacy Duel code") { seats = {}; }
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    const UdpEndpoint host{10, 9000};
    Client client(issue_token(net.secret, room, 1030, seats[0]), predict_placeholder_move);
    net.join(client, host, 1);
    const Tick deadline = 1 + duelLoadTimeout;
    for (Tick tick = 1; tick <= deadline; tick += peerTimeout - 1) {
        net.rooms.receive(host, client.step(tick, {}), tick, 1000, net.send);
        net.rooms.step(tick, [&](UdpEndpoint, std::string_view packet) {
            client.receive(packet, tick);
        });
    }
    CHECK(std::get<0>(net.status(room, deadline - 1)));
    net.rooms.step(deadline, [&](UdpEndpoint, std::string_view packet) {
        client.receive(packet, deadline);
    });
    REQUIRE(client.latest().duel);
    CHECK(client.latest().duel->phase == DuelPhase::complete);
    CHECK_FALSE(std::get<0>(net.status(room, deadline)));
    CHECK(net.rooms.peer_count() == 1);
}

TEST_CASE("Solo bot disconnects with the human and returns when their seat reconnects")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const std::array seats{random_tag(), Tag{}};
    const auto room = net.create(net.create_request(0, "duels", "iron", seats), 0);
    const UdpEndpoint first{10, 9000}, second{11, 9001};
    Client human(issue_token(net.secret, room, 1030, seats[0]), predict_placeholder_move);
    net.join(human, first, 1);
    auto deliver = [&](Tick tick) {
        net.rooms.step(tick, [&](UdpEndpoint, std::string_view packet) { human.receive(packet, tick); });
    };
    for (Tick tick = 1; tick <= 5; ++tick) deliver(tick);
    REQUIRE(net.rooms.peer_count() == 2);
    REQUIRE(human.latest().duel);
    CHECK(human.latest().duel->round >= 1);
    const auto oldId = human.id();
    const Tick drop = 1 + peerTimeout;
    deliver(drop);
    CHECK(net.rooms.peer_count() == 0);
    CHECK(std::get<0>(net.status(room, drop)));
    SUBCASE("Reconnect starts another scene")
    {
        const auto round = human.latest().duel->round;
        human = Client(issue_token(net.secret, room, 1030, seats[0]), predict_placeholder_move);
        net.join(human, second, drop + 1);
        for (Tick tick = drop + 1; tick <= drop + 5; ++tick) deliver(tick);
        REQUIRE(net.rooms.peer_count() == 2);
        CHECK(human.id() != oldId);
        REQUIRE(human.latest().duel);
        CHECK(human.latest().duel->slot == 0);
        CHECK(human.latest().duel->round == round + 1);
    }
    SUBCASE("Bot room ends when its reconnect deadline elapses")
    {
        deliver(drop + emptyRoomTimeout);
        CHECK_FALSE(std::get<0>(net.status(room, drop + emptyRoomTimeout)));
        CHECK(net.rooms.room_count() == 0);
    }
}

TEST_CASE("A Client retries a reserved-seat reconnect until the old peer times out")
{
    Exchange net;
    const std::array seats{random_tag(), random_tag()};
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    const UdpEndpoint first{10, 9000}, second{11, 9001};
    const auto predict = [](PlayerState state, av::sim::PlayerInput const&) { return state; };
    Client client(issue_token(net.secret, room, 1030, seats[0]), predict);
    net.join(client, first, 1);
    REQUIRE(client.status() == Client::Status::connected);
    const auto oldId = client.id();

    // The crashed peer keeps the seat until peerTimeout has passed on the server.
    const Tick drop = 1 + peerTimeout;
    const SendPacket discard = [](UdpEndpoint, std::string_view) {};
    for (Tick tick = 2; tick < drop; ++tick) net.rooms.step(tick, discard);
    REQUIRE(net.rooms.peer_count() == 1);

    Tick clock = drop - 1;
    const SendPacket toClient = [&](UdpEndpoint to, std::string_view packet) {
        if (to == second) client.receive(packet, clock);
    };
    const auto pump = [&](Tick tick) {
        clock = tick;
        if (const auto packet = client.step(tick, {}); !packet.empty()) {
            net.rooms.receive(second, packet, tick, 1000, toClient);
        }
        net.rooms.step(tick, toClient);
    };

    client.reconnect(issue_token(net.secret, room, 1030, seats[0]));
    pump(drop - 1);
    CHECK(client.status() == Client::Status::joining);
    pump(drop);
    CHECK(client.status() == Client::Status::joining);
    CHECK(net.rooms.peer_count() == 0);
    for (Tick tick = drop + 1; tick <= drop + 20; ++tick) pump(tick);
    REQUIRE(client.status() == Client::Status::connected);
    CHECK(client.id() != oldId);
    CHECK(net.rooms.peer_count() == 1);
}

TEST_CASE("A Client reconnect restarts RTT and loss measurement from welcome")
{
    using namespace std::chrono_literals;
    const auto token = issue_token(random_secret(), random_tag(), 30);
    const auto endpoint = UdpEndpoint{40, 9000};
    Client::Clock::time_point now{};
    Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; },
                  [&] { return now; });
    Tick tick = 0;
    const auto handshake = [&](const RoomToken& credential, std::uint64_t session) {
        const auto helloPacket = client.step(tick, {});
        Reader hello(helloPacket);
        REQUIRE(read_kind(hello) == Kind::hello);
        Challenge proof;
        REQUIRE(hello.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        client.receive(challenge.data, tick);
        REQUIRE_FALSE(client.step(tick, {}).empty());
        const auto key = session_key(proof, credential);
        Writer welcome;
        write_welcome(welcome, 1, 0);
        client.receive(seal(Kind::welcome, {session, 1, 0}, welcome.data, key), tick);
        REQUIRE(client.status() == Client::Status::connected);
        return key;
    };
    const auto snapshot = [&](const Tag& key, Tick at, std::uint64_t sequence,
                              std::uint64_t ack, Client::Clock::duration elapsed) {
        now = Client::Clock::time_point{} + elapsed;
        const auto payload = encode_snapshot(Snapshot{at, {}}, 0, SnapshotHistory{});
        client.receive(seal(Kind::snapshot, {client.id(), sequence, ack}, payload, key), tick);
    };

    const auto firstKey = handshake(token, 1);
    tick += 1;
    now = Client::Clock::time_point{};
    REQUIRE_FALSE(client.step(tick, {}).empty());
    snapshot(firstKey, 1, 2, 1, 40ms);
    tick += 1;
    REQUIRE_FALSE(client.step(tick, {}).empty());
    snapshot(firstKey, 2, 4, 2, 80ms);
    tick += 1;
    now = Client::Clock::time_point{} + 500ms;
    (void)client.step(tick, {});
    REQUIRE(client.network_stats().rttMs.has_value());
    REQUIRE(client.network_stats().packetLossPercent.has_value());
    CHECK(*client.network_stats().rttMs == doctest::Approx(40));
    CHECK(*client.network_stats().packetLossPercent == doctest::Approx(100.0 / 3));

    const auto nextToken = issue_token(random_secret(), random_tag(), 30);
    client.reconnect(nextToken);
    CHECK_FALSE(client.network_stats().rttMs.has_value());
    CHECK_FALSE(client.network_stats().packetLossPercent.has_value());
    CHECK(client.snapshot_count() == 0);

    tick += 1;
    const auto secondKey = handshake(nextToken, 2);
    tick += 1;
    now = Client::Clock::time_point{} + 500ms;
    REQUIRE_FALSE(client.step(tick, {}).empty());
    snapshot(secondKey, 1, 2, 1, 540ms);
    tick += 1;
    now = Client::Clock::time_point{} + 1000ms;
    (void)client.step(tick, {});
    REQUIRE(client.network_stats().rttMs.has_value());
    CHECK(*client.network_stats().rttMs == doctest::Approx(40));
    REQUIRE(client.network_stats().packetLossPercent.has_value());
    CHECK(*client.network_stats().packetLossPercent == doctest::Approx(0));
    CHECK(client.snapshot_count() == 1);
}

TEST_CASE("Solo bot tears down and releases room capacity when the human leaves")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const auto room = net.create(net.create_request(0, "duels", "iron"), 0);
    Client human(issue_token(net.secret, room, 1030),
                 [](PlayerState state, const av::sim::PlayerInput&) { return state; });
    const UdpEndpoint endpoint{10, 9000};
    net.join(human, endpoint, 1);
    for (Tick i = 1; i <= 4; ++i) net.rooms.step(i, net.send);
    REQUIRE(net.rooms.peer_count() == 2);
    net.rooms.receive(endpoint, human.leave(), 5, 1000, net.send);
    net.rooms.step(5, net.send);
    CHECK(net.rooms.peer_count() == 0);
    CHECK(net.rooms.room_count() == 0);
    const auto [active, generation, counters] = net.status(room, 5);
    CHECK_FALSE(active);
    CHECK(generation == 1);
}

TEST_CASE("Duel event delivery resends on loss and handles distinct and repeated packets")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const std::array seats{random_tag(), random_tag()};
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    const UdpEndpoint host{10, 9000}, guest{11, 9001};
    const auto token = issue_token(net.secret, room, 1030, seats[0]);
    Client client(token, predict_placeholder_move);
    const auto key = session_key(net.join(client, host, 1), token);
    net.redeem(guest, issue_token(net.secret, room, 1030, seats[1]), 1);
    const auto snapshot = [&](Tick tick) {
        std::string packet;
        net.rooms.step(tick, [&](UdpEndpoint endpoint, std::string_view bytes) {
            if (endpoint == host) packet = bytes;
        });
        REQUIRE_FALSE(packet.empty());
        return packet;
    };
    const auto lost = snapshot(1);
    const auto resent = snapshot(2);
    SUBCASE("A newer transmission contains the lost events exactly once")
    {
        client.receive(resent, 2);
        client.receive(lost, 2);
        client.receive(resent, 2);
        const auto events = client.take_events(2);
        REQUIRE(events.size() == 4);
        CHECK(events[0].payload == EventPayload{PhaseEvent{DuelPhase::freeze}});
        CHECK(std::holds_alternative<FoleyEvent>(events[1].payload));
        CHECK(std::holds_alternative<FoleyEvent>(events[2].payload));
        CHECK(events[3].payload == EventPayload{PhaseEvent{DuelPhase::fight}});
        for (std::size_t i = 0; i < events.size(); ++i) {
            CHECK(events[i].id == i + 1);
            CHECK(events[i].generation == client.latest().generation);
        }
        CHECK(events[0].tick == 1);
        CHECK(events[3].tick == 2);
        CHECK(client.latest().players[0].weapon.magazine > 0);

        const auto input = client.step(2, {});
        Header header;
        Reader body({});
        REQUIRE(open(Kind::input, input, key, header, body));
        const auto batch = decode_moves(body);
        REQUIRE(batch);
        CHECK(batch->eventAck == 4);
        header.ack = 0;
        net.rooms.receive(host, seal(Kind::input, header, encode_moves(*batch), key),
                          2, 1000, net.send);
        const auto next = snapshot(3);
        REQUIRE(open(Kind::snapshot, next, key, header, body));
        EventBatch acknowledged;
        REQUIRE(decode_snapshot(body, SnapshotHistory{}, &acknowledged));
        CHECK(acknowledged.through == 4);
        CHECK(acknowledged.events.empty());
        client.receive(next, 3);
        CHECK(client.take_events(3).empty());
    }
    SUBCASE("A late Foley resend expires while phase events survive")
    {
        const Tick late = 2 + effectLifetime;
        client.receive(resent, late);
        const auto events = client.take_events(late);
        REQUIRE(events.size() == 2);
        CHECK(events[0].id == 1);
        CHECK(events[1].id == 4);
        CHECK(std::holds_alternative<PhaseEvent>(events[0].payload));
        CHECK(std::holds_alternative<PhaseEvent>(events[1].payload));
    }
}

TEST_CASE("An outgrown event history sends full snapshot state and only retained events")
{
    struct BusyDuel final : RoomSimulation {
        DuelState state;
        PlayerStates step(Tick tick, const std::array<PlayerMove, roomCapacity>& moves) override
        {
            state.deadline = tick;
            state.votes = static_cast<std::uint8_t>(tick % 2 + 1);
            return {{{moves[0].id, static_cast<double>(tick), 0}, {}}};
        }
        Hitboxes hitboxes(const PlayerStates&) const override { return {}; }
        std::uint64_t fire(const PlayerMove&, av::sim::ShotInput, const Hitboxes&) override
        {
            return 0;
        }
        void personalize(Snapshot& view, std::size_t) const override { view.duel = state; }
        const DuelState* duel_state() const override { return &state; }
    };
    Exchange net(1, [](auto, auto) { return std::make_unique<BusyDuel>(); });
    const auto room = net.create(net.create_request(0), 0);
    const UdpEndpoint host{10, 9000};
    const auto token = issue_token(net.secret, room, 1030);
    Client client(token, predict_placeholder_move);
    const auto key = session_key(net.join(client, host, 1), token);
    const auto deliver = [&](Tick tick) {
        net.rooms.step(tick, [&](UdpEndpoint, std::string_view packet) {
            Header header;
            Reader body({});
            REQUIRE(open(Kind::snapshot, packet, key, header, body));
            REQUIRE(decode_snapshot(body, SnapshotHistory{}));
            client.receive(packet, tick);
        });
    };
    deliver(1);
    REQUIRE(client.take_events(1).size() == 1);
    net.rooms.receive(host, client.step(1, {}), 1, 1000, net.send);
    for (Tick tick = 2; tick <= eventHistory + 4; ++tick) net.rooms.step(tick, net.send);

    const Tick resumed = eventHistory + 5;
    deliver(resumed);
    REQUIRE(client.latest().duel);
    CHECK(client.latest().duel->deadline == resumed);
    CHECK(client.latest().duel->votes == resumed % 2 + 1);
    CHECK(client.latest().players[0].movement.position.x == resumed);
    const auto events = client.take_events(resumed);
    REQUIRE(events.size() == maxEventsPerSnapshot);
    CHECK(events.front().id == resumed - eventHistory + 1);
    CHECK(events.back().id == events.front().id + events.size() - 1);
}

TEST_CASE("Reconnect replay from an earlier Duel scene never reaches take_events")
{
    struct ReplayDuel final : RoomSimulation {
        DuelState state;
        PlayerStates players;
        std::vector<EventPayload> pending;
        PlayerStates step(Tick tick, const std::array<PlayerMove, roomCapacity>& moves) override
        {
            pending.clear();
            state.round = tick >= 3 ? 2 : 1;
            state.phase = DuelPhase::fight;
            state.deadline = tick + 1000;
            state.mapGeneration = 1;
            for (std::size_t i = 0; i < players.size(); ++i) {
                players[i] = moves[i].id ? PlayerState{moves[i].id, static_cast<double>(tick), 0}
                                         : PlayerState{};
            }
            pending.emplace_back(HitEvent{static_cast<std::uint32_t>(tick), 1, 0,
                static_cast<std::uint8_t>(av::sim::HitZone::body), 100, 0, {0, 0, 0}, {0, 0, 0}});
            return players;
        }
        Hitboxes hitboxes(const PlayerStates&) const override { return {}; }
        std::uint64_t fire(const PlayerMove&, av::sim::ShotInput, const Hitboxes&) override
        {
            return 0;
        }
        std::span<const EventPayload> events() const override { return pending; }
        void personalize(Snapshot& view, std::size_t) const override { view.duel = state; }
        const DuelState* duel_state() const override { return &state; }
    };
    Exchange net(1, [](auto, auto) { return std::make_unique<ReplayDuel>(); });
    const auto room = net.create(net.create_request(0), 0);
    const UdpEndpoint host{10, 9000};
    const auto token = issue_token(net.secret, room, 1030);
    Client client(token, predict_placeholder_move);
    const auto key = session_key(net.join(client, host, 1), token);
    std::string resumed;
    for (Tick tick = 1; tick <= 5; ++tick) {
        net.rooms.step(tick, [&](UdpEndpoint endpoint, std::string_view bytes) {
            if (endpoint == host) resumed = bytes;
        });
    }
    REQUIRE_FALSE(resumed.empty());
    Header header;
    Reader body({});
    REQUIRE(open(Kind::snapshot, resumed, key, header, body));
    EventBatch decoded;
    REQUIRE(decode_snapshot(body, SnapshotHistory{}, &decoded));
    REQUIRE(decoded.events.size() == 6);
    CHECK(decoded.events.front().generation == 1);
    CHECK(decoded.events.back().generation == 2);
    client.receive(resumed, 5);
    REQUIRE(client.latest().duel);
    CHECK(client.latest().generation == 2);
    const auto events = client.take_events(5);
    REQUIRE(events.size() == 4);
    int hits = 0;
    for (const auto& event : events) {
        if (!std::holds_alternative<HitEvent>(event.payload)) continue;
        ++hits;
        CHECK(event.generation == 2);
        CHECK(event.tick >= 3);
    }
    CHECK(hits == 2);
}

TEST_CASE("Network stats use recent ack RTTs and count snapshot gaps after reordering")
{
    using namespace std::chrono_literals;
    Exchange fixture;
    const auto room = fixture.create(fixture.create_request(0), 0);
    const auto token = issue_token(fixture.secret, room, 1030);
    const UdpEndpoint endpoint{40, 9000};
    Client::Clock::time_point now{};
    Client client(token, [](auto state, const auto&) { return state; }, [&] { return now; });
    const auto helloPacket = client.step(0, {});
    fixture.replies.clear();
    fixture.rooms.receive(endpoint, helloPacket, 0, 1000, fixture.send);
    REQUIRE(fixture.replies.size() == 1);
    Reader challengeBody(fixture.replies.front());
    REQUIRE(read_kind(challengeBody) == Kind::challenge);
    const auto proof = read_challenge(challengeBody);
    REQUIRE(proof.has_value());
    client.receive(fixture.replies.front(), 0);
    const auto connectPacket = client.step(0, {});
    fixture.replies.clear();
    fixture.rooms.receive(endpoint, connectPacket, 0, 1000, fixture.send);
    REQUIRE(fixture.replies.size() == 1);
    client.receive(fixture.replies.front(), 0);
    REQUIRE(client.status() == Client::Status::connected);
    const auto key = session_key(*proof, token);

    Tick tick = 0;
    const auto send = [&](auto elapsed) {
        now = Client::Clock::time_point{} + elapsed;
        REQUIRE_FALSE(client.step(++tick, {}).empty());
    };
    const auto snapshot = [&](auto elapsed, std::uint64_t sequence, std::uint64_t ack) {
        now = Client::Clock::time_point{} + elapsed;
        const auto payload = encode_snapshot(Snapshot{sequence, {}}, 0, SnapshotHistory{});
        client.receive(seal(Kind::snapshot, {client.id(), sequence, ack}, payload, key), tick);
    };

    send(0ms);
    snapshot(20ms, 2, 1);
    send(30ms);
    snapshot(70ms, 4, 2);
    snapshot(75ms, 3, 1);
    send(100ms);
    snapshot(180ms, 6, 3);
    snapshot(190ms, 6, 3);
    snapshot(350ms, 7, 3);
    CHECK_FALSE(client.network_stats().rttMs.has_value());

    send(500ms);
    REQUIRE(client.network_stats().rttMs.has_value());
    CHECK(*client.network_stats().rttMs == doctest::Approx(40));
    REQUIRE(client.network_stats().packetLossPercent.has_value());
    CHECK(*client.network_stats().packetLossPercent == doctest::Approx(100.0 / 6));
    CHECK(client.snapshot_count() == 4);

    send(1500ms);
    CHECK_FALSE(client.network_stats().rttMs.has_value());
    CHECK(client.network_stats().packetLossPercent.has_value());
    snapshot(4900ms, 8, 3);
    send(5500ms);
    REQUIRE(client.network_stats().packetLossPercent.has_value());
    CHECK(*client.network_stats().packetLossPercent == 0);
    send(10000ms);
    CHECK_FALSE(client.network_stats().packetLossPercent.has_value());

    for (int i = 0; i < 256; ++i) {
        send(10000ms + i * 1ms);
    }
    snapshot(10400ms, 9, 4);
    send(10500ms);
    CHECK_FALSE(client.network_stats().rttMs.has_value());
}

TEST_CASE("lobby create is authenticated, idempotent and limited")
{
    Exchange fixture;
    const auto request = fixture.create_request(0);
    const auto room = fixture.create(request, 1);
    CHECK(room != Tag{});
    CHECK(fixture.create(request, 2) == room);
    CHECK(fixture.create(fixture.create_request(3), 4) == Tag{});
    CHECK(fixture.rooms.room_count() == 1);
    fixture.rooms.step(emptyRoomTimeout, fixture.send);
    CHECK(fixture.rooms.room_count() == 1);
    fixture.rooms.step(emptyRoomTimeout + 1, fixture.send);
    CHECK(fixture.rooms.room_count() == 0);

    const auto fresh = fixture.create_request(emptyRoomTimeout + 2);
    auto wrong = fresh;
    wrong.back() ^= 1;
    fixture.replies.clear();
    fixture.rooms.admin(fixture.lobby, wrong, emptyRoomTimeout + 2, fixture.send);
    fixture.rooms.admin({42, 7011}, fresh, emptyRoomTimeout + 2, fixture.send);
    fixture.rooms.admin(fixture.lobby, request, emptyRoomTimeout + 2, fixture.send);
    CHECK(fixture.replies.empty());
    CHECK(fixture.rooms.room_count() == 0);
}

TEST_CASE("room accepts two single-use tokens and closes after leave and timeout")
{
    Exchange fixture;
    const auto room = fixture.create(fixture.create_request(0), 0);
    const UdpEndpoint a{40, 9000}, b{40, 9001}, c{40, 9002};
    const auto tokenA = issue_token(fixture.secret, room, 1030);
    const auto tokenB = issue_token(fixture.secret, room, 1030);
    const auto proofA = fixture.challenge(a, 1);
    const auto proofB = fixture.challenge(b, 1);
    const auto proofC = fixture.challenge(c, 1);
    const auto keyA = session_key(proofA, tokenA);
    const auto connectA = fixture.connect(proofA, tokenA);
    auto join = [&](UdpEndpoint from, std::string_view packet, Tick tick = 2) {
        fixture.replies.clear();
        fixture.rooms.receive(from, packet, tick, 1000, fixture.send);
    };
    join(a, connectA);
    const auto sessionA = fixture.welcome(keyA).session;
    join(a, connectA);
    CHECK(fixture.welcome(keyA).session == sessionA);
    join(b, fixture.connect(proofB, tokenB));
    CHECK(fixture.welcome(session_key(proofB, tokenB)).session != sessionA);
    REQUIRE(fixture.rooms.peer_count() == 2);
    join(c, fixture.connect(proofC, issue_token(fixture.secret, room, 1030)));
    CHECK(fixture.replies.empty());
    join(c, seal(Kind::leave, {sessionA, 50, 0}, {}, keyA));
    CHECK(fixture.rooms.peer_count() == 2);
    join(a, seal(Kind::leave, {sessionA, 50, 0}, {}, keyA));
    CHECK(fixture.rooms.peer_count() == 1);
    join(a, connectA, 3);
    CHECK(fixture.replies.empty());
    join(c, fixture.connect(proofC, tokenA), 3);
    CHECK(fixture.replies.empty());
    join(c, fixture.connect(proofC, issue_token(fixture.secret, room, 1000)), 3);
    CHECK(fixture.replies.empty());

    const Tick empty = 2 + peerTimeout;
    fixture.rooms.step(empty - 1, fixture.send);
    CHECK(fixture.rooms.peer_count() == 1);
    fixture.rooms.step(empty, fixture.send);
    CHECK(fixture.rooms.peer_count() == 0);
    fixture.rooms.step(empty + emptyRoomTimeout - 1, fixture.send);
    CHECK(fixture.rooms.room_count() == 1);
    fixture.rooms.step(empty + emptyRoomTimeout, fixture.send);
    CHECK(fixture.rooms.room_count() == 0);
}

TEST_CASE("malformed game and lobby packets cannot amplify or change persistent room state")
{
    Exchange fixture(2);
    const auto adminRequest = fixture.create_request(0);
    const auto room = fixture.create(adminRequest, 0);
    const UdpEndpoint player{40, 9000};
    const auto proof = fixture.challenge(player, 0);
    const auto token = issue_token(fixture.secret, room, 1030);
    const auto connect = fixture.connect(proof, token);
    const auto key = session_key(proof, token);
    fixture.replies.clear();
    fixture.rooms.receive(player, connect, 1, 1000, fixture.send);
    const auto session = fixture.welcome(key).session;
    MoveBatch batch;
    batch.count = 1;
    batch.moves[0].tick = 3;
    batch.moves[0].moveAxes = {7, 0};
    const auto input = seal(Kind::input, {session, 1, 0}, encode_moves(batch), key);
    const auto malformedInput = seal(Kind::input, {session, 999, 0}, "\xff", key);
    const auto badSnapshotAck = seal(Kind::input, {session, 2, 9999}, encode_moves(batch), key);
    const auto leave = seal(Kind::leave, {session, 999, 0}, {}, key);
    fixture.rooms.receive(player, input, 2, 1000, fixture.send);

    auto probe = [&](bool admin, UdpEndpoint from, std::string_view packet, Tick tick) {
        std::size_t replies = 0;
        std::size_t replyBytes = 0;
        const SendPacket capture = [&](UdpEndpoint to, std::string_view reply) {
            CHECK(to == from);
            ++replies;
            replyBytes += reply.size();
        };
        if (admin) {
            fixture.rooms.admin(from, packet, tick, capture);
        } else {
            fixture.rooms.receive(from, packet, tick, 1000, capture);
        }
        CHECK(replies <= 1);
        CHECK(replyBytes <= packet.size());
        return replies;
    };

    constexpr Tick late = peerTimeout - 2;
    CHECK(probe(false, player, input, late) == 0); // Replay cannot reset idle timeout.
    CHECK(probe(false, player, malformedInput, late) == 0);
    CHECK(probe(false, {41, 9000}, badSnapshotAck, late) == 0);
    CHECK(probe(false, {41, 9000}, leave, late) == 0);
    CHECK(probe(false, {41, 9000}, connect, late) == 0);
    CHECK(probe(false, player, connect, late) == 1); // Retry only returns the existing welcome.
    CHECK(probe(true, {42, 7011}, adminRequest, late) == 0);
    CHECK(probe(true, fixture.lobby, adminRequest, late) == 1); // Same room, no allocation.

    const std::array<std::string, 6> seeds{
        hello(Kind::hello, random_tag()), hello(Kind::adminHello, random_tag()),
        adminRequest, connect, input, leave,
    };
    for (const auto& seed : seeds) {
        for (std::size_t length = 0; length < seed.size(); ++length) {
            CHECK(probe(false, player, std::string_view(seed).substr(0, length), late) == 0);
            CHECK(probe(true, fixture.lobby, std::string_view(seed).substr(0, length), late) == 0);
        }
        auto oversized = seed;
        oversized.resize(maxDatagram + 1, '\0');
        CHECK(probe(false, player, oversized, late) == 0);
        CHECK(probe(true, fixture.lobby, oversized, late) == 0);
    }
    av::Rng random(1864);
    for (int i = 0; i < 8'192; ++i) {
        auto packet = seeds[static_cast<std::size_t>(i) % seeds.size()];
        const auto index = random.uniform_int(0, static_cast<int>(packet.size() - 1));
        packet[static_cast<std::size_t>(index)] ^= static_cast<char>(random.uniform_int(1, 255));
        if (i % 4 == 0) {
            packet.resize(random.uniform_int(0, 1400), static_cast<char>(random.next_u32()));
        }
        const UdpEndpoint spoof{random.next_u32(), static_cast<std::uint16_t>(i)};
        probe(false, spoof, packet, late);
        probe(true, spoof, packet, late);
    }
    CHECK(fixture.rooms.room_count() == 1);
    CHECK(fixture.rooms.peer_count() == 1);
    fixture.rooms.step(peerTimeout + 2, fixture.send);
    CHECK(fixture.rooms.peer_count() == 0);
    CHECK(probe(false, player, connect, peerTimeout + 2) == 0);
    CHECK(fixture.rooms.room_count() == 1);
}

TEST_CASE("server selects only a snapshot that this peer actually acked")
{
    Exchange fixture;
    const auto room = fixture.create(fixture.create_request(0), 0);
    const UdpEndpoint player{40, 9000};
    const auto proof = fixture.challenge(player, 0);
    const auto token = issue_token(fixture.secret, room, 1030);
    const auto key = session_key(proof, token);
    fixture.replies.clear();
    fixture.rooms.receive(player, fixture.connect(proof, token), 1, 1000, fixture.send);
    const auto session = fixture.welcome(key).session;
    auto snapshot_header = [&](Tick tick, std::uint64_t expectedBaseline) {
        fixture.replies.clear();
        fixture.rooms.step(tick, fixture.send);
        REQUIRE(fixture.replies.size() == 1);
        Reader body({});
        Header header;
        REQUIRE(open(Kind::snapshot, fixture.replies[0], key, header, body));
        Tick actualTick = 0;
        std::uint64_t baseline = 0;
        REQUIRE(body.get(actualTick));
        REQUIRE(body.get(baseline));
        CHECK(actualTick == tick);
        CHECK(baseline == expectedBaseline);
        return header;
    };
    const auto initial = snapshot_header(1, 0);
    MoveBatch batch;
    batch.count = 1;
    batch.moves[0].tick = 2;
    auto ack = [&](Tick tick, std::uint64_t sequence, std::uint64_t baseline) {
        batch.moves[0].tick = tick;
        const auto packet = seal(Kind::input, {session, sequence, baseline},
                                 encode_moves(batch), key);
        fixture.rooms.receive(player, packet, tick, 1000, fixture.send);
    };
    ack(2, 1, initial.sequence);
    const auto delta = snapshot_header(2, initial.sequence);
    CHECK(delta.ack == 1);
    ack(3, 2, delta.sequence + 200);
    CHECK(snapshot_header(3, initial.sequence).ack == 2);
    ack(4, 3, delta.sequence);
    CHECK(snapshot_header(4, delta.sequence).ack == 3);
    ack(5, 4, initial.sequence);
    CHECK(snapshot_header(5, delta.sequence).ack == 4);
}

TEST_CASE("Only rooms with a bot search peek waypoints")
{
    struct PeekFixture final : RoomSimulation {
        bool* peeks;
        explicit PeekFixture(bool* flag) : peeks(flag) {}
        PlayerStates step(Tick, const std::array<PlayerMove, roomCapacity>&) override { return {}; }
        Hitboxes hitboxes(const PlayerStates&) const override { return {}; }
        std::uint64_t fire(const PlayerMove&, av::sim::ShotInput, const Hitboxes&) override { return 0; }
        void enable_bot_peeks() override { *peeks = true; }
    };
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    for (const std::string_view rank : {"", "gold"}) {
        bool peeks = false;
        Exchange fixture(1, [&](auto, auto) { return std::make_unique<PeekFixture>(&peeks); },
                         [&](std::string_view name) {
            return std::make_unique<DuelBot>(BotProfile::load(data / "duels/bot-ranks.json", name), 42);
        });
        const auto room = fixture.create(fixture.create_request(0, "duels", rank), 0);
        const UdpEndpoint player{41, 9001};
        const auto proof = fixture.challenge(player, 0);
        const auto token = issue_token(fixture.secret, room, 1030);
        fixture.rooms.receive(player, fixture.connect(proof, token), 0, 1000, fixture.send);
        fixture.rooms.step(1, fixture.send);
        CHECK(peeks == !rank.empty());
    }
}

TEST_CASE("AV20 and AV21 peers share a room with protocol-specific handshakes and snapshots")
{
    struct DoorsFixture final : RoomSimulation {
        bool interaction = true;
        PlayerStates step(Tick, const std::array<PlayerMove, roomCapacity>&) override { return {}; }
        Hitboxes hitboxes(const PlayerStates&) const override { return {}; }
        std::uint64_t fire(const PlayerMove&, av::sim::ShotInput, const Hitboxes&) override { return 0; }
        void personalize(Snapshot& view, std::size_t) const override { view.mapDoors = 0x1234; }
        void set_map_door_interaction(bool enabled) override { interaction = enabled; }
    };
    DoorsFixture* simulation = nullptr;
    Exchange fixture(1, [&](auto, auto) {
        auto value = std::make_unique<DoorsFixture>();
        simulation = value.get();
        return value;
    });
    const auto room = fixture.create(fixture.create_request(0), 0);
    const auto join = [&](UdpEndpoint endpoint, GameProtocol protocol) {
        const auto proof = fixture.challenge(endpoint, 0, Kind::hello, protocol);
        const auto token = issue_token(fixture.secret, room, 1030);
        const auto key = session_key(proof, token);
        fixture.replies.clear();
        const auto wrong = protocol == GameProtocol::current ? GameProtocol::previous : GameProtocol::current;
        fixture.rooms.receive(endpoint, fixture.connect(proof, token, {}, wrong), 0, 1000, fixture.send);
        CHECK(fixture.replies.empty());
        fixture.rooms.receive(endpoint, fixture.connect(proof, token, {}, protocol), 0, 1000, fixture.send);
        return std::pair(fixture.welcome(key, protocol).session, key);
    };
    const UdpEndpoint live{40, 9000}, dev{41, 9001};
    const auto [liveSession, liveKey] = join(live, GameProtocol::previous);
    const auto [devSession, devKey] = join(dev, GameProtocol::current);
    REQUIRE(fixture.rooms.peer_count() == 2);
    const auto snapshots = [&](Tick tick, std::uint64_t ack) {
        unsigned sent = 0;
        fixture.rooms.step(tick, [&](UdpEndpoint endpoint, std::string_view packet) {
            ++sent;
            const bool legacy = endpoint == live;
            const auto protocol = legacy ? GameProtocol::previous : GameProtocol::current;
            Reader body({});
            Header header;
            REQUIRE(open(Kind::snapshot, packet, legacy ? liveKey : devKey, header, body, protocol));
            CHECK(header.session == (legacy ? liveSession : devSession));
            CHECK(header.ack == ack);
            if (!ack) {
                const auto snapshot = decode_snapshot(body, SnapshotHistory{});
                REQUIRE(snapshot);
                CHECK(snapshot->tick == tick);
                CHECK(snapshot->mapDoors == (legacy ? 0 : 0x1234));
            }
        });
        CHECK(sent == 2);
    };
    snapshots(1, 0);
    CHECK_FALSE(simulation->interaction);
    MoveBatch moves;
    moves.count = 1;
    moves.moves[0].tick = 2;
    const auto payload = encode_moves(moves);
    fixture.rooms.receive(live, seal(Kind::input, {liveSession, 1, 2}, payload, liveKey, GameProtocol::previous),
                          2, 1000, fixture.send);
    fixture.rooms.receive(dev, seal(Kind::input, {devSession, 1, 2}, payload, devKey), 2, 1000, fixture.send);
    snapshots(2, 1);
    fixture.rooms.receive(live, seal(Kind::leave, {liveSession, 2, 3}, {}, liveKey, GameProtocol::previous),
                          3, 1000, fixture.send);
    fixture.rooms.step(3, fixture.send);
    CHECK(simulation->interaction);
}

TEST_CASE("Duel room stays open past 60s emptyRoomTimeout while a joined client is still loading")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::array<av::sim::Triangle, 2> floor{{
        {{{-30, 0, -30}, {-30, 0, 30}, {30, 0, -30}}},
        {{{-30, 0, 30}, {30, 0, 30}, {30, 0, -30}}}
    }};
    const auto map = std::make_shared<const MovementMap>(
        MovementMap{av::sim::CollisionWorld(floor), {}});
    const auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    auto lists = std::make_shared<DuelSceneLists>();
    const av::sim::Vec3 a(0, 0, 5), b(0, 0, -5);
    REQUIRE(lists->publish(std::make_shared<DuelSceneList>(DuelSceneList{1, {{
        {"s1", {{{a, a, 0, 0, a}, {b, b, 0, 0, b}}}, 10 * tickRate, 400, 1}
    }}})));

    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation({map, lists}, movement, rules, 7, "vandal", "ascent",
            [&](std::string_view) { return DuelMap{map, lists}; });
    });
    const std::array<Tag, 2> seats{random_tag(), random_tag()};
    constexpr UdpEndpoint lobby{11, 7001};
    std::string reply;
    const SendPacket send = [&](UdpEndpoint, std::string_view bytes) { reply = bytes; };
    const auto nonce = random_tag();
    rooms.admin(lobby, hello(Kind::adminHello, nonce), 0, send);
    Reader r(reply);
    REQUIRE(read_kind(r) == Kind::adminChallenge);
    const auto adminProof = read_challenge(r);
    REQUIRE(adminProof);
    rooms.admin(lobby, create_room_request(*adminProof, secret, "ascent", "duels", {}, seats), 0, send);
    r = Reader(reply);
    REQUIRE(read_kind(r) == Kind::roomCreated);
    Tag replyNonce{}, room{};
    REQUIRE(r.get(replyNonce));
    REQUIRE(r.get(room));

    const auto predict = [](PlayerState p, const av::sim::PlayerInput&) { return p; };
    std::array clients{Client(issue_token(secret, room, 1030, seats[0]), predict),
                       Client(issue_token(secret, room, 1030, seats[1]), predict)};
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9100}, {10, 9101}}};
    const auto deliver = [&](Tick tick) {
        for (std::size_t i = 0; i < 2; ++i) {
            const auto pkt = clients[i].step(tick, {});
            if (!pkt.empty()) {
                rooms.receive(endpoints[i], pkt, tick, 1000, [&](UdpEndpoint to, std::string_view p) {
                    const std::size_t idx = to == endpoints[1] ? 1 : 0;
                    clients[idx].receive(p, tick);
                });
            }
        }
        rooms.step(tick, [&](UdpEndpoint to, std::string_view p) {
            const std::size_t idx = to == endpoints[1] ? 1 : 0;
            clients[idx].receive(p, tick);
        });
    };
    deliver(1);
    deliver(2);
    deliver(3);
    REQUIRE(clients[0].latest().duel);
    REQUIRE(clients[0].latest().duel->phase == DuelPhase::loading);
    // Seat 0 stays in loading past emptyRoomTimeout (60 s) while seat 1 is still loading,
    // until duelLoadTimeout (90 s) commits the fallback.
    clients[1].map_ready(clients[0].latest().duel->loadId);
    for (Tick tick = 4; tick <= 3 + emptyRoomTimeout + 10 * tickRate; ++tick) {
        deliver(tick);
    }
    REQUIRE(clients[0].latest().duel);
    CHECK(clients[0].latest().duel->phase == DuelPhase::loading);
    CHECK(rooms.room_count() == 1);
    for (Tick tick = 4 + emptyRoomTimeout + 10 * tickRate; tick <= duelLoadTimeout + 5 * tickRate; ++tick) {
        deliver(tick);
    }
    CHECK(clients[0].latest().duel->phase == DuelPhase::freeze);
    CHECK(rooms.room_count() == 1);
}

TEST_CASE("Duel room creation with no playable scenes returns RoomError::noPlayableScenes")
{
    const auto secret = random_secret();
    Rooms rooms(4, secret, [](std::string_view, std::string_view) -> std::unique_ptr<RoomSimulation> {
        throw NoPlayableScenes{};
    });
    constexpr UdpEndpoint lobby{11, 7001};
    std::string reply;
    const SendPacket send = [&](UdpEndpoint, std::string_view bytes) { reply = bytes; };
    const auto nonce = random_tag();
    rooms.admin(lobby, hello(Kind::adminHello, nonce), 0, send);
    Reader r(reply);
    REQUIRE(read_kind(r) == Kind::adminChallenge);
    const auto proof = read_challenge(r);
    REQUIRE(proof);

    const auto request = create_room_request(*proof, secret, "ascent", "duels");
    rooms.admin(lobby, request, 1, send);
    r = Reader(reply);
    REQUIRE(read_kind(r) == Kind::roomError);
    Tag replyNonce{};
    std::uint8_t errorCode = 0;
    Tag signature{};
    REQUIRE(r.get(replyNonce));
    REQUIRE(r.get(errorCode));
    REQUIRE(r.get(signature));
    REQUIRE(r.rest.empty());
    CHECK(replyNonce == nonce);
    CHECK(errorCode == static_cast<std::uint8_t>(RoomError::noPlayableScenes));
    CHECK(same_tag(signature, mac(secret, std::string_view(reply).substr(0, reply.size() - 16))));
    CHECK(rooms.room_count() == 0);

    // Idempotent retry with the same nonce replays the same RoomError.
    reply.clear();
    rooms.admin(lobby, request, 2, send);
    r = Reader(reply);
    REQUIRE(read_kind(r) == Kind::roomError);
}

TEST_CASE("A player model is dropped for a player the server does not allow")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const std::array seats{random_tag(), random_tag()};
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    const UdpEndpoint hostEndpoint{10, 9000}, guestEndpoint{11, 9001};
    const auto hostToken = issue_token(net.secret, room, 1030, seats[0]);
    const auto guestToken = issue_token(net.secret, room, 1030, seats[1]);
    Client host(hostToken, predict_placeholder_move);
    Client guest(guestToken, predict_placeholder_move);
    host.set_skins({"vandal-default", "sheriff-default", "knife-default", ""});
    // The model is accepted by the codec and the client, but the server only keeps it for an allowed player.
    guest.set_skins({"vandal-default", "ghost-default", "knife-default", "tung"});
    net.join(host, hostEndpoint, 1);
    net.join(guest, guestEndpoint, 1);
    CHECK(is_player_model("tung"));
    CHECK_FALSE(is_player_model("kayo"));
    net.rooms.step(2, [&](UdpEndpoint endpoint, std::string_view bytes) {
        if (endpoint == hostEndpoint) host.receive(bytes, 2);
        else if (endpoint == guestEndpoint) guest.receive(bytes, 2);
    });
    CHECK(host.remote_skins()[0] == "vandal-default");
    CHECK(host.remote_skins()[playerModelSlot].empty());
    // A later change requests the model again; it is still dropped.
    guest.set_skins({"vandal-default", "ghost-default", "knife-default", "tung"});
    guest.step(2, {});
    net.rooms.step(3, [&](UdpEndpoint endpoint, std::string_view bytes) {
        if (endpoint == hostEndpoint) host.receive(bytes, 3);
        else if (endpoint == guestEndpoint) guest.receive(bytes, 3);
    });
    CHECK(host.remote_skins()[playerModelSlot].empty());
}

TEST_CASE("Equipped slot skins exchange via connect/welcome and reliable skin events")
{
    DuelFixture fixture;
    auto& net = fixture.exchange;
    const std::array seats{random_tag(), random_tag()};
    const auto room = net.create(net.create_request(0, "duels", {}, seats), 0);
    const UdpEndpoint hostEndpoint{10, 9000}, guestEndpoint{11, 9001};
    const SlotSkins hostSkins{"prelude-chaos-vandal-standard", "sheriff-default", "knife-default"};
    const SlotSkins guestSkins{"prelude-chaos-vandal-blue", "ghost-default", "melee-prime"};
    const SlotSkins updatedGuest{"reaver-vandal-red", "ghost-default", "melee-prime"};

    const auto hostToken = issue_token(net.secret, room, 1030, seats[0]);
    const auto guestToken = issue_token(net.secret, room, 1030, seats[1]);
    Client host(hostToken, predict_placeholder_move);
    Client guest(guestToken, predict_placeholder_move);
    host.set_skins(hostSkins);
    guest.set_skins(guestSkins);

    // Host joins first; welcome syncs host seat skins while guest is still empty.
    const auto hostProof = net.join(host, hostEndpoint, 1);
    const auto hostKey = session_key(hostProof, hostToken);
    CHECK(host.remote_skins() == SlotSkins{});

    // Steady move packets omit skins once welcome confirmed them.
    {
        const auto steadyPacket = host.step(1, {});
        Header header;
        Reader body({});
        REQUIRE(open(Kind::input, steadyPacket, hostKey, header, body));
        const auto batch = decode_moves(body);
        REQUIRE(batch);
        CHECK_FALSE(batch->skins.has_value());
    }

    // Guest joins second and receives host's skins immediately inside welcome.
    const auto guestProof = net.join(guest, guestEndpoint, 1);
    const auto guestKey = session_key(guestProof, guestToken);
    CHECK(guest.remote_skins() == hostSkins);

    // Server step delivers SkinsEvent for guest to host via snapshot.
    const auto stepAndDeliver = [&](Tick tick) {
        net.rooms.step(tick, [&](UdpEndpoint endpoint, std::string_view bytes) {
            if (endpoint == hostEndpoint) host.receive(bytes, tick);
            else if (endpoint == guestEndpoint) guest.receive(bytes, tick);
        });
    };
    stepAndDeliver(2);
    CHECK(host.remote_skins() == guestSkins);

    // Mid-match skin change is sent until server acks, then omitted again.
    guest.set_skins(updatedGuest);
    {
        const auto changePacket = guest.step(2, {});
        Header header;
        Reader body({});
        REQUIRE(open(Kind::input, changePacket, guestKey, header, body));
        const auto batch = decode_moves(body);
        REQUIRE(batch);
        CHECK(batch->skins == updatedGuest);
        net.rooms.receive(guestEndpoint, changePacket, 3, 1000, net.send);
    }
    stepAndDeliver(3);
    CHECK(host.remote_skins() == updatedGuest);

    // After receiving server snapshot acking the skin packet, guest stops sending skins.
    {
        const auto steadyGuestPacket = guest.step(3, {});
        Header header;
        Reader body({});
        REQUIRE(open(Kind::input, steadyGuestPacket, guestKey, header, body));
        const auto batch = decode_moves(body);
        REQUIRE(batch);
        CHECK_FALSE(batch->skins.has_value());
    }
}

TEST_CASE("Rooms allows a second map with the new limit and returns mapBusy when limit is 1")
{
    auto makeFactory = [](std::size_t mapLimit) {
        auto loadedMaps = std::make_shared<std::map<std::string, std::shared_ptr<int>, std::less<>>>();
        return [loadedMaps, mapLimit](std::string_view map, std::string_view mode)
                   -> std::unique_ptr<RoomSimulation> {
            if (!loadedMaps->contains(map)) {
                if (loadedMaps->size() >= mapLimit) {
                    const auto idle = std::ranges::find_if(*loadedMaps, [](const auto& entry) {
                        return entry.second.use_count() == 1;
                    });
                    if (idle == loadedMaps->end()) throw MapBusy{};
                    loadedMaps->erase(idle);
                }
                loadedMaps->emplace(std::string(map), std::make_shared<int>(1));
            }
            struct HeldSimulation final : RoomSimulation {
                std::shared_ptr<int> held;
                std::unique_ptr<RoomSimulation> inner;
                HeldSimulation(std::shared_ptr<int> h, std::unique_ptr<RoomSimulation> i)
                    : held(std::move(h)), inner(std::move(i)) {}
                PlayerStates step(Tick tick, const std::array<PlayerMove, roomCapacity>& moves) override {
                    return inner->step(tick, moves);
                }
                Hitboxes hitboxes(const PlayerStates& state) const override {
                    return inner->hitboxes(state);
                }
                std::uint64_t fire(const PlayerMove& shooter, av::sim::ShotInput shot,
                                   const Hitboxes& targets) override {
                    return inner->fire(shooter, shot, targets);
                }
                bool set_duel_timing(DuelTiming timing) override { return inner->set_duel_timing(timing); }
            };
            return std::make_unique<HeldSimulation>(
                loadedMaps->at(std::string(map)), make_placeholder_simulation(map, mode));
        };
    };

    {
        Exchange limited(16, makeFactory(1));
        const auto proofA = limited.challenge(limited.lobby, 1, Kind::adminHello);
        const auto reqA = create_room_request(proofA, limited.secret, "ascent", "duel");
        const auto idA = limited.create(reqA, 1);
        CHECK(idA != Tag{});

        const auto proofB = limited.challenge(limited.lobby, 2, Kind::adminHello);
        const auto reqB = create_room_request(proofB, limited.secret, "juliett", "duel");
        limited.replies.clear();
        limited.rooms.admin(limited.lobby, reqB, 2, limited.send);
        REQUIRE(limited.replies.size() == 1);
        Reader body(limited.replies[0]);
        REQUIRE(read_kind(body) == Kind::roomError);
        Tag nonce, signature;
        std::uint8_t errorCode = 0;
        REQUIRE(body.get(nonce));
        REQUIRE(body.get(errorCode));
        REQUIRE(body.get(signature));
        REQUIRE(body.rest.empty());
        CHECK(nonce == proofB.nonce);
        CHECK(errorCode == static_cast<std::uint8_t>(RoomError::mapBusy));
    }

    {
        Exchange multi(16, makeFactory(6));
        const auto proofA = multi.challenge(multi.lobby, 1, Kind::adminHello);
        const auto idA = multi.create(
            create_room_request(proofA, multi.secret, "ascent", "duel"), 1);
        CHECK(idA != Tag{});

        const auto proofB = multi.challenge(multi.lobby, 2, Kind::adminHello);
        const auto idB = multi.create(
            create_room_request(proofB, multi.secret, "juliett", "duel"), 2);
        CHECK(idB != Tag{});
        CHECK(idB != idA);
    }
}

TEST_CASE("Duel rewind isolates fixed ShotView from later target poses and applies shot time once")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const av::sim::MovementRules movement = network_movement_rules();
    const auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const std::array floor{
        av::sim::Triangle{{{-30, 0, -30}, {30, 0, 30}, {30, 0, -30}}},
        av::sim::Triangle{{{-30, 0, -30}, {-30, 0, 30}, {30, 0, 30}}}};
    const auto map = std::make_shared<MovementMap>(
        MovementMap{av::sim::CollisionWorld(floor), {}, av::sim::ProjectileWorld()});

    const auto make_setups = [] {
        auto setups = std::make_shared<std::vector<DuelSetup>>();
        const av::sim::Vec3 a(0, 0, 2), b(0, 0, -2);
        setups->push_back({"test", {{{a, a, 0, 0, a}, {b, b, 0, 0, b}}}, 1, 600, 1});
        return setups;
    };

    const auto aim_at = [&](const av::sim::Vec3& eye, const av::sim::Vec3& target,
                            av::sim::PlayerInput& input) {
        const av::sim::Vec3 delta{target.x - eye.x, target.y - eye.y, target.z - eye.z};
        const double horiz = std::hypot(delta.x, delta.z);
        const double yaw = std::atan2(-delta.x, -delta.z);
        const double pitch = std::atan2(delta.y, horiz);
        input.yaw = static_cast<std::uint16_t>(std::lround(yaw * 65536.0 / (2.0 * std::numbers::pi)));
        input.pitch = static_cast<std::int16_t>(std::lround(pitch * 65536.0 / (2.0 * std::numbers::pi)));
    };

    const auto find_player = [](const Snapshot& snap, std::uint64_t id) -> const PlayerState& {
        const auto it = std::ranges::find(snap.players, id, &PlayerState::id);
        REQUIRE(it != snap.players.end());
        return *it;
    };

    struct RunResult {
        RemoteView fixedView{};
        av::sim::Vec3 shooterEye{};
        Tick viewCapturedTick = 0;
        Tick fireTick = 0;
        std::uint8_t targetSlotAtFire = 0;
        std::uint16_t targetAdsAtFire = 0;
        std::uint8_t targetZoomAtFire = 0;
        bool hit = false;
        bool sawShot = false;
        EventPoint impact{};
        std::uint16_t targetHealth = 10000;
    };

    const auto run_duel = [&](bool targetStrafeBeforeView, bool targetStrafeAfterView,
                              bool targetSwitchMeleeAfterView, bool targetAdsAfterView,
                              std::uint16_t shotInputFraction,
                              const std::function<av::sim::Vec3(const RemoteView&,
                                                                const av::sim::Vec3&, Tick)>&
                                  choose_target) -> RunResult {
        auto setups = make_setups();
        Exchange net(1, [&](auto, auto) {
            return make_duel_simulation(map, movement, rules, setups, 105);
        });
        const auto room = net.create(net.create_request(0, "duels"), 0);
        const std::array endpoints{UdpEndpoint{10, 9000}, UdpEndpoint{10, 9001}};
        auto make_client = [&] {
            return Client(issue_token(net.secret, room, 1030),
                          [&](PlayerState p, const av::sim::PlayerInput& in) {
                              return predict_movement(p, in, movement, map->collision, "vandal");
                          });
        };
        std::array clients{make_client(), make_client()};
        for (std::size_t i = 0; i < 2; ++i) net.join(clients[i], endpoints[i], 1);

        std::optional<RemoteView> fixedView;
        av::sim::Vec3 shooterEye{};
        av::sim::Vec3 aimTarget{};
        Tick viewCapturedTick = 0;
        Tick fireTick = 0;
        RunResult result{};

        for (Tick tick = 2; tick <= 400; ++tick) {
            const auto duel = clients[0].latest().duel;
            const bool fighting = duel && duel->phase == DuelPhase::fight;
            const bool ready = fighting
                && find_player(clients[0].latest(), clients[0].id()).weapon.equip == 0;

            av::sim::PlayerInput shooterInput{};
            av::sim::PlayerInput targetInput{};
            ShotViews shooterViews{};
            const ShotViews* viewsPtr = nullptr;

            if (fighting) {
                if (!fixedView && targetStrafeBeforeView) {
                    targetInput.moveAxes[1] = 127;
                } else if (fixedView) {
                    if (targetStrafeAfterView) targetInput.moveAxes[1] = 127;
                    if (targetSwitchMeleeAfterView) targetInput.buttons |= 3u << 6;
                    if (targetAdsAfterView) targetInput.buttons |= aimButton;
                }
            }

            if (fixedView && tick >= fireTick) {
                aim_at(shooterEye, aimTarget, shooterInput);
                if (tick == fireTick) {
                    shooterInput.shotCount = 1;
                    shooterInput.shots[0].fraction = shotInputFraction;
                    shooterViews[0] = fixedView->time;
                    viewsPtr = &shooterViews;
                }
            }

            net.rooms.receive(endpoints[0], clients[0].step(tick, shooterInput, viewsPtr), tick, 1000,
                              net.send);
            net.rooms.receive(endpoints[1], clients[1].step(tick, targetInput), tick, 1000, net.send);
            net.rooms.step(tick, [&](UdpEndpoint to, std::string_view packet) {
                auto& client = clients[to == endpoints[1]];
                client.receive(packet, tick);
                if (client.latest().duel && client.latest().duel->phase == DuelPhase::loading)
                    client.map_ready(client.latest().duel->loadId);
            });

            for (const auto& event : clients[0].take_events(tick)) {
                if (const auto* shot = std::get_if<ShotEvent>(&event.payload)) {
                    if (fixedView && tick >= fireTick) {
                        result.sawShot = true;
                        result.hit = shot->contact;
                        result.impact = shot->impact;
                    }
                }
            }

            if (!fixedView && ready) {
                if (const auto view = clients[0].remote_view(32768)) {
                    if (view->time.previousSequence != view->time.snapshotSequence
                        && view->time.fraction == 32768
                        && (!targetStrafeBeforeView
                            || std::hypot(view->velocity.x, view->velocity.z) > 1.0)) {
                        const auto& shooterState = find_player(clients[0].latest(), clients[0].id());
                        shooterEye = movement.interpolate(shooterState.movement,
                                                          shooterState.movement, 1).eye;
                        fixedView = *view;
                        viewCapturedTick = tick;
                        fireTick = viewCapturedTick + 6;
                        aimTarget = choose_target(*fixedView, shooterEye, fireTick);
                        result.fixedView = *fixedView;
                        result.shooterEye = shooterEye;
                        result.viewCapturedTick = viewCapturedTick;
                        result.fireTick = fireTick;
                    }
                }
            }

            if (fireTick != 0 && tick == fireTick) {
                const auto& targetWeapon = find_player(clients[1].latest(), clients[1].id()).weapon;
                result.targetSlotAtFire = targetWeapon.slot;
                result.targetAdsAtFire = targetWeapon.ads;
                result.targetZoomAtFire = targetWeapon.zoom;
            }
            if (fireTick != 0 && tick >= fireTick + 10) {
                result.targetHealth = find_player(clients[0].latest(), clients[1].id()).weapon.health;
                break;
            }
        }
        REQUIRE(fixedView.has_value());
        REQUIRE(fireTick != 0);
        REQUIRE(result.sawShot);
        return result;
    };

    const auto body_pose_at_tick = [](const RemoteView& view, Tick tick) {
        const double seconds = static_cast<double>(tick) * av::sim::tick_seconds;
        return av::sim::DrillBodies::player_pose(av::sim::DrillBodies::PlayerMotion{
            {view.player.x, view.player.y, view.player.z},
            view.velocity,
            view.yaw,
            view.crouch,
            view.grounded,
            seconds});
    };

    const auto body_pose_from_view = [&](const RemoteView& view) {
        return body_pose_at_tick(view, view.time.tick);
    };

    const auto head_target = [&](const RemoteView& view, const av::sim::Vec3&, Tick) -> av::sim::Vec3 {
        av::sim::ActorBody body;
        body.weapon = "vandal";
        const auto head = rules->bodies.bone_center(body, body_pose_from_view(view), "Head");
        REQUIRE(head.has_value());
        return *head;
    };

    const auto off_target = [&](const RemoteView& view, const av::sim::Vec3&, Tick) -> av::sim::Vec3 {
        return {view.player.x + 1.5, view.player.y + 1.2, view.player.z};
    };

    const auto find_discriminating_target =
        [&](const av::sim::Vec3& eye, const av::sim::ActorBody& hitBody,
            const av::sim::DrillBodies::Pose& hitPose, const av::sim::ActorBody& missBody,
            const av::sim::DrillBodies::Pose& missPose, const char* failureMsg) -> av::sim::Vec3 {
        av::sim::DrillBodies::Shapes hitStorage;
        av::sim::DrillBodies::Shapes missStorage;
        const auto hitShapes = rules->bodies.place(hitBody, hitPose, hitStorage);
        const auto missShapes = rules->bodies.place(missBody, missPose, missStorage);
        const std::array hitActors{av::sim::ShotTarget{1, hitShapes}};
        const std::array missActors{av::sim::ShotTarget{1, missShapes}};
        const auto& weapon = rules->weapons.weapon("vandal");

        for (const auto& shape : hitShapes) {
            if (shape.zone == av::sim::HitZone::head) continue;
            for (const double dx : {0.0, -0.06, 0.06, -0.12, 0.12, -0.18, 0.18}) {
                for (const double dy : {0.0, -0.06, 0.06, -0.12, 0.12}) {
                    for (const double dz : {0.0, -0.06, 0.06}) {
                        const av::sim::Vec3 pt{
                            shape.center.x + dx, shape.center.y + dy, shape.center.z + dz};
                        av::sim::PlayerInput qIn{};
                        aim_at(eye, pt, qIn);
                        constexpr double rad = 2.0 * std::numbers::pi / 65536.0;
                        const double qYaw = qIn.yaw * rad;
                        const double qPitch = qIn.pitch * rad;
                        const double cosP = std::cos(qPitch);
                        const av::sim::Vec3 dir{
                            -std::sin(qYaw) * cosP, std::sin(qPitch), -std::cos(qYaw) * cosP};
                        const auto hitA = av::sim::hitscan(
                            map->projectiles, rules->weapons, weapon, eye, dir, hitActors);
                        const auto hitB = av::sim::hitscan(
                            map->projectiles, rules->weapons, weapon, eye, dir, missActors);
                        if (hitA.first.has_value() && hitA.first->actor.has_value()
                            && (!hitB.first.has_value() || !hitB.first->actor.has_value())) {
                            return pt;
                        }
                    }
                }
            }
        }
        FAIL(std::string(failureMsg));
        return {};
    };

    const auto vandal_only_target =
        [&](const RemoteView& view, const av::sim::Vec3& eye, Tick) -> av::sim::Vec3 {
        const auto pose = body_pose_from_view(view);
        av::sim::ActorBody vandalBody;
        vandalBody.weapon = "vandal";
        av::sim::ActorBody meleeBody;
        meleeBody.weapon = "melee";
        return find_discriminating_target(
            eye, vandalBody, pose, meleeBody, pose,
            "Expected at least one vandal arm/hand bone center outside melee hitboxes");
    };

    const auto hipfire_only_target =
        [&](const RemoteView& view, const av::sim::Vec3& eye, Tick) -> av::sim::Vec3 {
        const auto pose = body_pose_from_view(view);
        av::sim::ActorBody hipBody;
        hipBody.weapon = "vandal";
        av::sim::ActorBody adsBody;
        adsBody.weapon = "vandal";
        adsBody.weaponPose = std::string("ads");
        return find_discriminating_target(
            eye, hipBody, pose, adsBody, pose,
            "Expected at least one vandal hipfire limb point outside ADS hitboxes");
    };

    const auto moving_tick_target =
        [&](const RemoteView& view, const av::sim::Vec3& eye, Tick fireTick) -> av::sim::Vec3 {
        av::sim::ActorBody vandalBody;
        vandalBody.weapon = "vandal";
        return find_discriminating_target(
            eye, vandalBody, body_pose_from_view(view), vandalBody, body_pose_at_tick(view, fireTick),
            "Expected at least one moving-target limb point distinguishing view.tick from fireTick");
    };

    // Positive control: fixed ShotView on target registers a hit.
    const auto positive = run_duel(false, false, false, false, 0, head_target);
    CHECK(positive.hit);
    CHECK(positive.targetHealth < 10000);

    // Negative control: aim at later strafe destination misses the rewound ShotView pose.
    const auto negative = run_duel(false, true, false, false, 0, off_target);
    CHECK(negative.targetHealth == 10000);

    const auto check_same_view = [](const RemoteView& a, const RemoteView& b) {
        CHECK(a.time.tick == b.time.tick);
        CHECK(a.time.fraction == b.time.fraction);
        CHECK(a.time.snapshotSequence == b.time.snapshotSequence);
        CHECK(a.time.previousSequence == b.time.previousSequence);
        CHECK(a.player.x == doctest::Approx(b.player.x));
        CHECK(a.player.y == doctest::Approx(b.player.y));
        CHECK(a.player.z == doctest::Approx(b.player.z));
        CHECK(a.yaw == doctest::Approx(b.yaw));
        CHECK(a.grounded == b.grounded);
    };

    // Timestamp applied once: ShotInput::fraction must not shift a fixed ShotView sample.
    const auto onceZero = run_duel(true, false, false, false, 0, head_target);
    const auto onceHalf = run_duel(true, false, false, false, 49152, head_target);
    check_same_view(onceZero.fixedView, onceHalf.fixedView);
    CHECK(onceZero.hit == onceHalf.hit);
    CHECK(onceZero.impact == onceHalf.impact);
    CHECK(onceZero.targetHealth == onceHalf.targetHealth);

    // Moving-target animation clock: must sample view.time.tick rather than server now_ (fireTick).
    const auto movingBaseline = run_duel(true, false, false, false, 0, moving_tick_target);
    const auto movingDivergent = run_duel(true, true, false, false, 49152, moving_tick_target);
    check_same_view(movingBaseline.fixedView, movingDivergent.fixedView);
    CHECK(movingBaseline.hit);
    CHECK(movingBaseline.targetHealth < 10000);
    CHECK(movingDivergent.hit == movingBaseline.hit);
    CHECK(movingDivergent.impact == movingBaseline.impact);
    CHECK(movingDivergent.targetHealth == movingBaseline.targetHealth);

    // Matching histories through ShotView with divergent later weapon/pose after span.last:
    // the rewound hit outcome must remain invariant to post-ShotView state.
    const auto baseline = run_duel(false, false, false, false, 0, vandal_only_target);
    const auto divergent = run_duel(false, false, true, false, 0, vandal_only_target);
    INFO("viewTick=", baseline.fixedView.time.tick,
         " captured=", baseline.viewCapturedTick,
         " fire=", baseline.fireTick,
         " baseSlot=", int(baseline.targetSlotAtFire),
         " divSlot=", int(divergent.targetSlotAtFire),
         " baseHit=", baseline.hit,
         " divHit=", divergent.hit,
         " baseHp=", baseline.targetHealth,
         " divHp=", divergent.targetHealth,
         " baseImpact=(", baseline.impact[0], ",", baseline.impact[1], ",", baseline.impact[2], ")",
         " divImpact=(", divergent.impact[0], ",", divergent.impact[1], ",", divergent.impact[2], ")");
    CHECK(baseline.targetSlotAtFire == 1);
    CHECK(divergent.targetSlotAtFire == 3);
    check_same_view(baseline.fixedView, divergent.fixedView);
    CHECK(baseline.hit);
    CHECK(divergent.hit == baseline.hit);
    CHECK(divergent.impact == baseline.impact);
    CHECK(divergent.targetHealth == baseline.targetHealth);

    // Matching histories through ShotView with divergent later ADS/zoom after span.last.
    const auto adsBaseline = run_duel(false, false, false, false, 0, hipfire_only_target);
    const auto adsDivergent = run_duel(false, false, false, true, 0, hipfire_only_target);
    CHECK(adsBaseline.targetZoomAtFire == 0);
    CHECK(adsBaseline.targetAdsAtFire == 0);
    CHECK(adsDivergent.targetZoomAtFire == 1);
    CHECK(adsDivergent.targetAdsAtFire > 0);
    check_same_view(adsBaseline.fixedView, adsDivergent.fixedView);
    CHECK(adsBaseline.hit);
    CHECK(adsDivergent.hit == adsBaseline.hit);
    CHECK(adsDivergent.impact == adsBaseline.impact);
    CHECK(adsDivergent.targetHealth == adsBaseline.targetHealth);
}

} // namespace
