#include "av/net/duel_bot.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "../netbot/simulated_link.hpp"

#include <algorithm>
#include <cmath>
#include <doctest/doctest.h>
#include <numbers>

namespace {

using namespace av;
using namespace av::net;

Tag create_test_room(Rooms& rooms, std::string_view secret)
{
    constexpr UdpEndpoint lobby{11, 7001};
    const auto nonce = random_tag();
    std::string packet;
    const SendPacket receive = [&](UdpEndpoint, std::string_view bytes) { packet = bytes; };
    rooms.admin(lobby, hello(Kind::adminHello, nonce), 0, receive);
    Reader reader(packet);
    REQUIRE(read_kind(reader) == Kind::adminChallenge);
    const auto proof = read_challenge(reader);
    REQUIRE(proof);
    rooms.admin(lobby, create_room_request(*proof, secret, "test", "duels"), 0, receive);
    reader = Reader(packet);
    REQUIRE(read_kind(reader) == Kind::roomCreated);
    Tag replyNonce{}, room{};
    REQUIRE(reader.get(replyNonce));
    REQUIRE(reader.get(room));
    REQUIRE(room != Tag{});
    return room;
}

std::vector<DuelResult> simulate()
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::array<sim::Triangle, 2> floor{{
        {{{-30, 0, -30}, {-30, 0, 30}, {30, 0, -30}}},
        {{{-30, 0, 30}, {30, 0, 30}, {30, 0, -30}}}
    }};
    const auto map = std::make_shared<const MovementMap>(
        MovementMap{sim::CollisionWorld(floor), {}});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    constexpr std::size_t roundCount = 30;
    const auto movement = network_movement_rules();
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    for (int i = 0; i < 3; ++i) {
        const sim::Vec3 a(i, 0, 5 + i), b(i, 0, -5 - i);
        setups->push_back({std::to_string(i),
            {{{a, a, 0, 0, a}, {b, b, std::numbers::pi, std::numbers::pi, b}}},
            tickRate / 3, tickRate * 4, 1});
    }
    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 105, "vandal", roundCount);
    });
    const auto room = create_test_room(rooms, secret);

    const auto noPrediction = [](PlayerState p, const sim::PlayerInput&) { return p; };
    std::array clients{Client(issue_token(secret, room, 1030), noPrediction),
                       Client(issue_token(secret, room, 1030), noPrediction)};
    const auto profiles = data / "duels/bot-ranks.json";
    std::array bots{DuelBot(BotProfile::load(profiles, "iron"), 991),
                    DuelBot(BotProfile::load(profiles, "radiant"), 488)};
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9000}, {10, 9001}}};
    netbot::SimulatedLink link(40'000);
    std::array<std::vector<DuelResult>, 2> history;
    std::array<std::uint64_t, 2> lastEvent{};
    std::array<unsigned, 2> shots{}, impacts{}, kills{};
    std::size_t radiantSlot = 0;
    for (Tick now = 0; now < tickRate * 240 && history[1].size() < roundCount; ++now) {
        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view packet) {
            REQUIRE((to == endpoints[0] || to == endpoints[1]));
            link.send(now, to == endpoints[1] ? 1 : 0, false, packet);
        };
        const auto receive = [&](const netbot::Delivery& delivery) {
            if (delivery.toServer) {
                rooms.receive(endpoints[delivery.player], delivery.packet, now, 1000, serverSend);
            } else {
                clients[delivery.player].receive(delivery.packet, now);
            }
        };
        link.deliver(now, receive);
        for (std::size_t i = 0; i < clients.size(); ++i) {
            auto& client = clients[i];
            REQUIRE(client.status() != Client::Status::timedOut);
            if (const auto& duel = client.latest().duel; duel && duel->result.round != 0) {
                const auto& result = duel->result;
                if (history[i].size() < result.round) history[i].push_back(result);
                if (i == 1) radiantSlot = duel->slot + 1;
            }
            for (const auto& event : client.take_events(now)) {
                CHECK(event.id > lastEvent[i]);
                lastEvent[i] = event.id;
                CHECK(event.generation > 0);
                if (const auto* shot = std::get_if<ShotEvent>(&event.payload)) {
                    ++shots[i];
                    CHECK(shot->slot == 1);
                    CHECK(shot->shot > 0);
                } else if (const auto* hit = std::get_if<HitEvent>(&event.payload)) {
                    ++impacts[i];
                    CHECK(hit->absorbed <= hit->damage);
                    CHECK(hit->shot > 0);
                } else if (const auto* kill = std::get_if<KillEvent>(&event.payload)) {
                    ++kills[i];
                    CHECK(kill->weapon == "vandal");
                    CHECK(kill->killer != kill->victim);
                }
            }
            const auto packet = client.step(now, bots[i].input(client, now, &map->projectiles));
            if (!packet.empty()) link.send(now, i, true, packet);
        }
        rooms.step(now, serverSend);
    }
    for (std::size_t i = 0; i < clients.size(); ++i) {
        CHECK(shots[i] > 0);
        CHECK(impacts[i] > 0);
        CHECK(kills[i] > 0);
    }
    REQUIRE(link.dropped > 0);
    REQUIRE(rooms.hit_count() >= roundCount);
    REQUIRE(history[0].size() == roundCount);
    REQUIRE(history[1].size() == roundCount);
    CHECK(history[0] == history[1]);
    int radiantWins = 0;
    int ironWins = 0;
    for (std::size_t i = 0; i < roundCount; ++i) {
        const auto& r = history[1][i];
        CHECK(r.round == i + 1);
        CHECK(r.setup < setups->size());
        CHECK(r.duration > 0);
        CHECK(r.duration <= tickRate * 4);
        if (r.winner != 0) {
            CHECK(r.damage[r.winner - 1] > 0);
            CHECK(r.reaction[r.winner - 1] <= r.duration);
            if (r.winner == radiantSlot) ++radiantWins;
            else ++ironWins;
        }
    }
    INFO("Radiant wins: ", radiantWins, ", Iron wins: ", ironWins);
    CHECK(radiantWins >= 20);
    CHECK(radiantWins >= ironWins + 10);
    MESSAGE("40 ms one-way, 2% loss: Radiant ", radiantWins, ", Iron ", ironWins,
            ", draws ", roundCount - radiantWins - ironWins);
    return history[1];
}

} // namespace

TEST_CASE("Duel bots finish 30 deterministic network rounds at 40 ms and 2 percent loss")
{
    const auto first = simulate();
    const auto second = simulate();
    CHECK(first == second);
}

TEST_CASE("Network movement rules match upstream for client and server")
{
    const auto data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const auto network = network_movement_rules();
    const auto valorant = sim::MovementRules::load_ruleset(data / "rulesets", "valorant");
    const auto upstream = sim::MovementRules::load_ruleset(data / "rulesets", "upstream");
    CHECK(network.min_friction_while_moving());
    CHECK(valorant.min_friction_while_moving());
    CHECK(upstream.min_friction_while_moving());
    CHECK(network.document().at("base") == upstream.document().at("base"));

    const std::array<sim::Triangle, 2> floor{{
        {{{-30, 0, -30}, {-30, 0, 30}, {30, 0, -30}}},
        {{{-30, 0, 30}, {30, 0, 30}, {30, 0, -30}}}
    }};
    const sim::CollisionWorld world(floor);
    const auto ramp_speed = [&](const sim::MovementRules& rules) {
        sim::PlayerState player;
        sim::MovementInput input;
        input.forward = 1;
        const sim::MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
        for (int tick = 0; tick < 16; ++tick) {
            rules.step(player, input, world, modifiers);
        }
        return std::hypot(player.velocity.x, player.velocity.z);
    };
    CHECK(ramp_speed(network) == doctest::Approx(ramp_speed(valorant)));
    CHECK(ramp_speed(network) == doctest::Approx(ramp_speed(upstream)));
}

TEST_CASE("Duel bot rank profile lengthens low-rank sprays and shortens crouch holds")
{
    const auto profiles =
        std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json";
    const std::array ranks{"iron", "bronze", "silver", "gold", "platinum", "diamond",
                           "ascendant", "immortal", "radiant"};
    int spray = 100;
    double strafe = 0;
    double crouch = 1;
    double benchmark = 0, deadzone = 0;
    double crouchHold = 10;
    double strafeTime = 0;
    for (const auto rank : ranks) {
        CAPTURE(rank);
        const auto profile = BotProfile::load(profiles, rank);
        CHECK(profile.spray <= spray);
        CHECK(profile.strafe >= strafe);
        CHECK(profile.crouch <= crouch);
        CHECK(profile.headshotBenchmark > benchmark);
        CHECK(profile.deadzoneChance >= deadzone);
        benchmark = profile.headshotBenchmark;
        deadzone = profile.deadzoneChance;
        CHECK(profile.firing_group(15, 0, 0) == 1);
        CHECK(profile.firing_group(15, 0.999, 0.999) >= 5);
        CHECK(profile.crouchHold.mean <= crouchHold);
        CHECK(profile.strafeTime.mean >= strafeTime);
        spray = profile.spray;
        strafe = profile.strafe;
        crouch = profile.crouch;
        crouchHold = profile.crouchHold.mean;
        strafeTime = profile.strafeTime.mean;
    }
    CHECK(spray == 6);
    CHECK(strafe == 0.9);
    CHECK(crouch == 0.22);
    CHECK(deadzone == 0.45);
}

TEST_CASE("Duel bot walks a wide peek around a wall and fires")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::vector<sim::Triangle> collisionTriangles{
        {{{-20, 0, -20}, {-20, 0, 20}, {20, 0, -20}}},
        {{{-20, 0, 20}, {20, 0, 20}, {20, 0, -20}}},
        {{{0, 0, -20}, {0, 4, -20}, {0, 0, 0}}},
        {{{0, 4, -20}, {0, 4, 0}, {0, 0, 0}}},
        // The wall faces both lanes so neither spawn can see through its back face.
        {{{0, 0, -20}, {0, 0, 0}, {0, 4, -20}}},
        {{{0, 4, -20}, {0, 0, 0}, {0, 4, 0}}},
    };
    std::vector<sim::ProjectileTriangle> projectileTriangles;
    projectileTriangles.reserve(collisionTriangles.size());
    for (const auto& tri : collisionTriangles) {
        projectileTriangles.push_back({tri, sim::ShotSurface::concrete});
    }
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(collisionTriangles), {}, sim::ProjectileWorld(projectileTriangles)});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const sim::Vec3 attackerPos{-3.0, 0.0, -1.5};
    const sim::Vec3 botPos{3.0, 0.0, -2.5};
    const double attackerYaw =
        std::atan2(-(botPos.x - attackerPos.x), -(botPos.z - attackerPos.z));
    const double botYaw =
        std::atan2(-(attackerPos.x - botPos.x), -(attackerPos.z - botPos.z));
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    const sim::Vec3 half{0.45, 0.0, 0.45};
    setups->push_back({"wall-peek",
        {{{attackerPos - half, attackerPos + half, attackerYaw, attackerYaw, attackerPos},
          {botPos - half, botPos + half, botYaw, botYaw, botPos}}},
        tickRate / 4, tickRate * 10, 1, true});
    find_duel_peeks(*setups, *map, movement);
    const auto eye = [&](sim::Vec3 feet) {
        sim::PlayerState p;
        p.position = feet;
        return movement.interpolate(p, p, 1).eye;
    };
    REQUIRE(setups->front().sides[1].peek.z > 1.5);
    REQUIRE(duel_visible(map->projectiles, eye(setups->front().sides[0].peek),
                         eye(botPos)));
    REQUIRE(duel_visible(map->projectiles, eye(setups->front().sides[1].peek),
                         eye(attackerPos)));

    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 105, "vandal", 1);
    });
    const auto room = create_test_room(rooms, secret);
    const auto noPrediction = [](PlayerState p, const sim::PlayerInput&) { return p; };
    std::array clients{Client(issue_token(secret, room, 1030), noPrediction),
                       Client(issue_token(secret, room, 1030), noPrediction)};
    auto bot = DuelBot(BotProfile::load(data / "duels/bot-ranks.json", "radiant"), 488);
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9000}, {10, 9001}}};
    netbot::SimulatedLink link(40'000);
    const auto attackerYawUnits = static_cast<std::uint16_t>(
        std::lround(std::fmod(attackerYaw + 2 * std::numbers::pi, 2 * std::numbers::pi)
                    * 65536.0 / (2 * std::numbers::pi)));
    unsigned shots = 0;
    bool fightSeen = false;
    double maxZ = botPos.z;
    for (Tick now = 0; now <= tickRate * 8; ++now) {
        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view packet) {
            REQUIRE((to == endpoints[0] || to == endpoints[1]));
            link.send(now, to == endpoints[1] ? 1 : 0, false, packet);
        };
        const auto receive = [&](const netbot::Delivery& delivery) {
            if (delivery.toServer) {
                rooms.receive(endpoints[delivery.player], delivery.packet, now, 1000, serverSend);
            } else {
                clients[delivery.player].receive(delivery.packet, now);
            }
        };
        link.deliver(now, receive);
        const auto& duel = clients[1].latest().duel;
        if (duel && duel->phase == DuelPhase::fight) fightSeen = true;
        sim::PlayerInput attackerInput;
        attackerInput.yaw = attackerYawUnits;
        const auto attackerPacket = clients[0].step(now, attackerInput);
        const auto botPacket = clients[1].step(now, bot.input(clients[1], now, &map->projectiles));
        if (!attackerPacket.empty()) link.send(now, 0, true, attackerPacket);
        if (!botPacket.empty()) link.send(now, 1, true, botPacket);
        link.deliver(now, receive);
        rooms.step(now, serverSend);
        link.deliver(now, receive);
        for (const auto& event : clients[1].take_events(now)) {
            if (std::get_if<ShotEvent>(&event.payload)) ++shots;
        }
        maxZ = std::max(maxZ, clients[1].predicted().movement.position.z);
        if (duel && duel->phase == DuelPhase::complete) break;
    }
    CHECK(fightSeen);
    CHECK(maxZ > 1.5);
    CHECK(shots > 0);
}

TEST_CASE("Duel bot searches locally when no peek has line of sight without blind firing")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::vector<sim::Triangle> collisionTriangles{
        {{{-40, 0, -40}, {-40, 0, 40}, {40, 0, -40}}},
        {{{-40, 0, 40}, {40, 0, 40}, {40, 0, -40}}},
        // The wall is longer than the 15 m peek search on both sides.
        {{{0, 0, -30}, {0, 4, -30}, {0, 0, 30}}},
        {{{0, 4, -30}, {0, 4, 30}, {0, 0, 30}}},
        {{{0, 0, -30}, {0, 0, 30}, {0, 4, -30}}},
        {{{0, 4, -30}, {0, 0, 30}, {0, 4, 30}}},
    };
    std::vector<sim::ProjectileTriangle> projectileTriangles;
    projectileTriangles.reserve(collisionTriangles.size());
    for (const auto& tri : collisionTriangles) {
        projectileTriangles.push_back({tri, sim::ShotSurface::concrete});
    }
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(collisionTriangles), {}, sim::ProjectileWorld(projectileTriangles)});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const sim::Vec3 attackerPos{-3.0, 0.0, 0.0};
    const sim::Vec3 botPos{3.0, 0.0, 0.0};
    const sim::Vec3 half{0.45, 0.0, 0.45};
    const double attackerYaw =
        std::atan2(-(botPos.x - attackerPos.x), -(botPos.z - attackerPos.z));
    const double botYaw =
        std::atan2(-(attackerPos.x - botPos.x), -(attackerPos.z - botPos.z));
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    setups->push_back({"no-peek",
        {{{attackerPos - half, attackerPos + half, attackerYaw, attackerYaw, attackerPos},
          {botPos - half, botPos + half, botYaw, botYaw, botPos}}},
        tickRate / 4, tickRate * 8, 1, true});
    find_duel_peeks(*setups, *map, movement);
    CHECK(setups->front().sides[0].peek == sim::Vec3{});
    CHECK(setups->front().sides[1].peek == sim::Vec3{});

    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 105, "vandal", 1);
    });
    const auto room = create_test_room(rooms, secret);
    const auto noPrediction = [](PlayerState p, const sim::PlayerInput&) { return p; };
    std::array clients{Client(issue_token(secret, room, 1030), noPrediction),
                       Client(issue_token(secret, room, 1030), noPrediction)};
    auto bot = DuelBot(BotProfile::load(data / "duels/bot-ranks.json", "radiant"), 488);
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9000}, {10, 9001}}};
    netbot::SimulatedLink link(40'000);
    const auto attackerYawUnits = static_cast<std::uint16_t>(
        std::lround(std::fmod(attackerYaw + 2 * std::numbers::pi, 2 * std::numbers::pi)
                    * 65536.0 / (2 * std::numbers::pi)));
    unsigned shots = 0;
    double maxDistance = 0;
    for (Tick now = 0; now <= tickRate * 6; ++now) {
        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view packet) {
            REQUIRE((to == endpoints[0] || to == endpoints[1]));
            link.send(now, to == endpoints[1] ? 1 : 0, false, packet);
        };
        const auto receive = [&](const netbot::Delivery& delivery) {
            if (delivery.toServer) {
                rooms.receive(endpoints[delivery.player], delivery.packet, now, 1000, serverSend);
            } else {
                clients[delivery.player].receive(delivery.packet, now);
            }
        };
        link.deliver(now, receive);
        const auto& duel = clients[1].latest().duel;
        sim::PlayerInput attackerInput;
        attackerInput.yaw = attackerYawUnits;
        const auto attackerPacket = clients[0].step(now, attackerInput);
        const auto botPacket = clients[1].step(now, bot.input(clients[1], now, &map->projectiles));
        if (!attackerPacket.empty()) link.send(now, 0, true, attackerPacket);
        if (!botPacket.empty()) link.send(now, 1, true, botPacket);
        link.deliver(now, receive);
        rooms.step(now, serverSend);
        link.deliver(now, receive);
        for (const auto& event : clients[1].take_events(now)) {
            if (std::get_if<ShotEvent>(&event.payload)) ++shots;
        }
        if (duel && duel->round != 0) {
            const auto& position = clients[1].predicted().movement.position;
            maxDistance = std::max(maxDistance,
                std::hypot(position.x - botPos.x, position.z - botPos.z));
        }
        if (duel && duel->phase == DuelPhase::complete) break;
    }
    CHECK(maxDistance > 0.9);
    CHECK(maxDistance < 3.5);
    CHECK(shots == 0);
}

TEST_CASE("Duel wide and jiggle peek stay smooth without jumps and match shared LOS minimap")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::vector<sim::Triangle> collisionTriangles{
        {{{-20, 0, -20}, {-20, 0, 20}, {20, 0, -20}}},
        {{{-20, 0, 20}, {20, 0, 20}, {20, 0, -20}}},
        {{{0, 0, -20}, {0, 4, -20}, {0, 0, 0}}},
        {{{0, 4, -20}, {0, 4, 0}, {0, 0, 0}}},
    };
    std::vector<sim::ProjectileTriangle> projectileTriangles;
    projectileTriangles.reserve(collisionTriangles.size());
    for (const auto& tri : collisionTriangles) {
        projectileTriangles.push_back({tri, sim::ShotSurface::concrete});
    }
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(collisionTriangles), {}, sim::ProjectileWorld(projectileTriangles)});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const double holdYawRad = std::atan2(-6.0, -3.5);
    const auto holdYawUnits = static_cast<std::uint16_t>(
        std::lround(std::fmod(holdYawRad + 2 * std::numbers::pi, 2 * std::numbers::pi)
                    * 65536.0 / (2 * std::numbers::pi)));
    const sim::Vec3 holderPos{-3.0, 0.0, -1.5};
    const sim::Vec3 peekerPos{3.0, 0.0, -2.5};
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    setups->push_back({"peek",
        {{{holderPos, holderPos, holdYawRad, holdYawRad, holderPos},
          {peekerPos, peekerPos, 0.0, 0.0, peekerPos}}},
        tickRate / 4, tickRate * 10, 1});

    for (const int latencyMs : {0, 40, 80, 150}) {
        CAPTURE(latencyMs);
        const auto secret = random_secret();
        Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
            return make_duel_simulation(map, movement, rules, setups, 105, "vandal", 1);
        });
        const auto room = create_test_room(rooms, secret);
        auto make_client = [&] {
            return Client(issue_token(secret, room, 1030),
                [&](PlayerState p, const sim::PlayerInput& in) {
                    return predict_movement(p, in, movement, map->collision);
                });
        };
        std::array clients{make_client(), make_client()};
        constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9000}, {10, 9001}}};
        netbot::SimulatedLink link(latencyMs * 1000);

        constexpr Tick wideOut = 120, wideHold = 20, wideBack = 120, settle = 80;
        constexpr Tick jiggleOut = 105, jiggleBack = 105;
        constexpr Tick jiggleStart = wideOut + wideHold + wideBack + settle;
        constexpr Tick totalPeekTicks = jiggleStart + 2 * (jiggleOut + jiggleBack + settle);

        auto peeker_input = [&](Tick elapsed) {
            sim::PlayerInput in;
            in.yaw = 0;
            if (elapsed < wideOut) in.moveAxes[0] = -127;
            else if (elapsed < wideOut + wideHold) {}
            else if (elapsed < wideOut + wideHold + wideBack) in.moveAxes[0] = 127;
            else if (elapsed < jiggleStart) {}
            else {
                const Tick j = elapsed - jiggleStart;
                const Tick cycle = jiggleOut + jiggleBack + settle;
                const Tick phase = j % cycle;
                if (phase < jiggleOut) in.moveAxes[0] = -127;
                else if (phase < jiggleOut + jiggleBack) in.moveAxes[0] = 127;
            }
            return in;
        };

        SightTracker tracker;
        std::optional<Tick> fightStart;
        std::optional<sim::Vec3> prevPos;
        int wideSightFrames = 0, jiggleSightFrames = 0, occludedFrames = 0;
        std::optional<Tick> lastDirectSightTick;

        for (Tick now = 0; now <= tickRate * 8; ++now) {
            const SendPacket serverSend = [&](UdpEndpoint to, std::string_view bytes) {
                link.send(now, to.port - endpoints.front().port, false, bytes);
            };
            const auto receive = [&](const netbot::Delivery& delivery) {
                if (delivery.toServer) {
                    rooms.receive(endpoints[delivery.player], delivery.packet, now, 1000, serverSend);
                } else {
                    clients[delivery.player].receive(delivery.packet, now);
                }
            };
            link.deliver(now, receive);

            const auto& duel0 = clients[0].latest().duel;
            const auto& duel1 = clients[1].latest().duel;
            const bool fighting = duel0 && duel0->phase == DuelPhase::fight
                && duel1 && duel1->phase == DuelPhase::fight;
            if (fighting && !fightStart) fightStart = now;
            if (fightStart && now - *fightStart >= totalPeekTicks) break;

            const std::size_t holderIdx = (duel0 && duel0->slot == 0) ? 0 : 1;
            const std::size_t peekerIdx = 1 - holderIdx;

            std::array<sim::PlayerInput, 2> inputs{};
            inputs[holderIdx].yaw = holdYawUnits;
            if (fightStart) inputs[peekerIdx] = peeker_input(now - *fightStart);

            for (std::size_t i = 0; i < 2; ++i) {
                const auto pkt = clients[i].step(now, inputs[i]);
                if (!pkt.empty()) link.send(now, i, true, pkt);
            }
            link.deliver(now, receive);
            rooms.step(now, serverSend);
            link.deliver(now, receive);

            if (!fightStart) continue;
            const auto view = clients[holderIdx].remote_view();
            REQUIRE(view);
            const sim::Vec3 cur{view->player.x, view->player.y, view->player.z};
            if (prevPos) {
                CHECK(glm::length(cur - *prevPos) <= 0.05);
            }
            prevPos = cur;

            sim::PlayerState viewer = clients[holderIdx].predicted().movement;
            viewer.view = {holdYawRad, 0.0};
            sim::PlayerState target;
            target.position = cur;
            target.crouchAmount = view->crouch;
            const Tick snapTick = clients[holderIdx].latest().tick;
            const bool directSight = duel_can_see(&map->projectiles, movement, viewer, target);
            if (directSight) lastDirectSightTick = snapTick;
            const bool expectedMarker = lastDirectSightTick
                && snapTick >= *lastDirectSightTick
                && snapTick - *lastDirectSightTick <= defaultSightConfig.lingerTicks;
            CHECK(tracker.update(snapTick, directSight) == expectedMarker);
            if (directSight) {
                if (now - *fightStart < jiggleStart) ++wideSightFrames;
                else ++jiggleSightFrames;
            } else {
                ++occludedFrames;
            }
        }
        CHECK(wideSightFrames > 0);
        CHECK(jiggleSightFrames > 0);
        CHECK(occludedFrames > 0);
    }
}

TEST_CASE("Duel hit slow replicates in snapshot and matches client prediction")
{
    using namespace av;
    using namespace av::net;
    const auto data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::array floor{
        sim::Triangle{{{-20, 0, -20}, {20, 0, 20}, {20, 0, -20}}},
        sim::Triangle{{{-20, 0, -20}, {-20, 0, 20}, {20, 0, 20}}}};
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(floor), {}, sim::ProjectileWorld()});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    setups->push_back({"tag",
        {{{{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, 0.0, 0.0, {0.0, 0.0, 0.0}},
          {{0.0, 0.0, -8.0}, {0.0, 0.0, -8.0}, 0.0, 0.0, {0.0, 0.0, -8.0}}}},
        2, tickRate * 10, 1});

    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 107, "classic", 1);
    });
    const auto room = create_test_room(rooms, secret);
    auto make_client = [&] {
        return Client(issue_token(secret, room, 1030),
            [&](PlayerState p, const sim::PlayerInput& in) {
                return predict_movement(p, in, movement, map->collision, "classic");
            });
    };
    std::array clients{make_client(), make_client()};
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9100}, {10, 9101}}};
    Tick tGlobal = 0;
    const SendPacket serverSend = [&](UdpEndpoint to, std::string_view bytes) {
        for (std::size_t i = 0; i < 2; ++i) {
            if (to == endpoints[i]) clients[i].receive(bytes, tGlobal);
        }
    };
    for (Tick t = 0; t < 400; ++t) {
        tGlobal = t;
        for (std::size_t i = 0; i < 2; ++i) {
            sim::PlayerInput in;
            const auto duel = clients[i].latest().duel;
            if (duel && duel->phase == DuelPhase::fight) {
                if (i == 0) {
                    // Animated hit shapes follow the strafing silhouette, so aim where the target
                    // is now instead of relying on a straight -Z shot at its spawn.
                    const auto& me = clients[0].latest().players[0].movement.position;
                    const auto& other = clients[0].latest().players[1].movement.position;
                    const double yaw = std::atan2(me.x - other.x, me.z - other.z);
                    in.yaw = static_cast<std::uint16_t>(std::lround(
                        yaw * 65536 / (2 * std::numbers::pi)));
                    if (clients[0].latest().players[1].weapon.health == 10000) {
                        in.shotCount = 1;
                    }
                } else if (i == 1) {
                    in.moveAxes[1] = 127;
                }
            }
            const auto msg = clients[i].step(t, in, {});
            if (!msg.empty()) rooms.receive(endpoints[i], msg, t, t * 1000, serverSend);
        }
        (void)rooms.step(t, serverSend);
        if (clients[1].latest().players[1].movement.hitTagType == 0) {
            const auto& pred = clients[1].predicted().movement;
            const auto& auth = clients[1].latest().players[1].movement;
            CHECK(pred.hitTagType == 0);
            CHECK(pred.hitTagElapsed >= auth.hitTagElapsed);
            CHECK(pred.hitTagElapsed <= auth.hitTagElapsed + 0.1);
            CHECK(std::hypot(pred.velocity.x, pred.velocity.z) < movement.weapon_run_speed("classic") * 0.5);
            break;
        }
    }
    CHECK(clients[1].latest().players[1].movement.hitTagType == 0);
}

namespace {

struct CollisionRun {
    double minGap = 1e9;
    double maxPredictedStep = 0;
    double maxCorrection = 0;
    double finalGap = 0;
    double travelled = 0;
    bool fought = false;
};

// Two duelists on a flat floor 4 m apart, each holding the given inputs for the whole fight.
CollisionRun run_collision(const std::array<sim::PlayerInput, 2>& held, int latencyMs,
                           Tick fightTicks = tickRate * 6)
{
    const auto data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::array floor{
        sim::Triangle{{{-30, 0, -30}, {30, 0, 30}, {30, 0, -30}}},
        sim::Triangle{{{-30, 0, -30}, {-30, 0, 30}, {30, 0, 30}}}};
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(floor), {}, sim::ProjectileWorld()});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const sim::Vec3 a{0.0, 0.0, 2.0}, b{0.0, 0.0, -2.0};
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    setups->push_back({"collide", {{{a, a, 0.0, 0.0, a}, {b, b, 0.0, 0.0, b}}}, 2,
                       tickRate * 30, 1});
    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 109, "vandal", 1);
    });
    const auto room = create_test_room(rooms, secret);
    std::array<std::optional<Client>, 2> clients;
    for (std::size_t seat = 0; seat < 2; ++seat) {
        clients[seat].emplace(issue_token(secret, room, 1030),
            [&, seat](PlayerState p, const sim::PlayerInput& in) {
                std::array<sim::MovementBlocker, 1> blockers;
                std::size_t count = 0;
                for (const auto& other : clients[seat]->latest().players) {
                    if (other.id == 0 || other.id == p.id) continue;
                    blockers[count++] = player_blocker(movement, other);
                    break;
                }
                return predict_movement(p, in, movement, map->collision, "vandal", 1,
                    std::span<const sim::MovementBlocker>(blockers.data(), count));
            });
    }
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9200}, {10, 9201}}};
    netbot::SimulatedLink link(latencyMs * 1000);
    CollisionRun run;
    std::optional<Tick> fightStart;
    std::array<std::optional<sim::Vec3>, 2> previous;
    std::optional<sim::Vec3> start;
    for (Tick now = 0; now < tickRate * 20; ++now) {
        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view bytes) {
            link.send(now, to.port - endpoints.front().port, false, bytes);
        };
        const auto receive = [&](const netbot::Delivery& delivery) {
            if (delivery.toServer) {
                rooms.receive(endpoints[delivery.player], delivery.packet, now, 1000, serverSend);
            } else {
                clients[delivery.player]->receive(delivery.packet, now);
            }
        };
        link.deliver(now, receive);
        const bool fighting = std::ranges::all_of(clients, [](const auto& client) {
            const auto& duel = client->latest().duel;
            return duel && duel->phase == DuelPhase::fight;
        });
        if (fighting && !fightStart) fightStart = now;
        if (fightStart && now - *fightStart >= fightTicks) break;
        for (std::size_t i = 0; i < 2; ++i) {
            sim::PlayerInput input;
            if (fightStart) {
                input = held[i];
            } else if (const auto& snap = clients[i]->latest(); snap.duel) {
                input.yaw = 0;
            }
            const auto packet = clients[i]->step(now, input);
            if (!packet.empty()) link.send(now, i, true, packet);
        }
        link.deliver(now, receive);
        rooms.step(now, serverSend);
        link.deliver(now, receive);
        if (!fightStart) continue;
        run.fought = true;
        const auto& latest = clients[0]->latest();
        if (latest.players[0].id && latest.players[1].id) {
            const auto& p0 = latest.players[0].movement.position;
            const auto& p1 = latest.players[1].movement.position;
            const double gap = std::hypot(p0.x - p1.x, p0.z - p1.z);
            run.minGap = std::min(run.minGap, gap);
            run.finalGap = gap;
        }
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& predicted = clients[i]->predicted().movement.position;
            if (previous[i]) {
                run.maxPredictedStep = std::max(run.maxPredictedStep,
                    std::hypot(predicted.x - previous[i]->x, predicted.z - previous[i]->z));
            }
            previous[i] = predicted;
            const auto self = std::ranges::find(clients[i]->latest().players, clients[i]->id(),
                                                &PlayerState::id);
            if (self != clients[i]->latest().players.end()) {
                const auto& auth = self->movement.position;
                run.maxCorrection = std::max(run.maxCorrection,
                    std::hypot(predicted.x - auth.x, predicted.z - auth.z));
            }
        }
        if (!start) start = clients[0]->predicted().movement.position;
        run.travelled = glm::length(clients[0]->predicted().movement.position - *start);
    }
    return run;
}

} // namespace

TEST_CASE("Duelists block each other like capsules without push through or jitter")
{
    constexpr double contact = 0.84;
    for (const int latencyMs : {0, 60}) {
        CAPTURE(latencyMs);
        for (const int sign : {1, -1}) {
            CAPTURE(sign);
            // Both walk straight at each other: the forward axis faces the other seat for
            // one sign and away from it for the other.
            std::array<sim::PlayerInput, 2> head_on{};
            head_on[0].moveAxes[0] = static_cast<std::int8_t>(127 * sign);
            head_on[1].moveAxes[0] = static_cast<std::int8_t>(127 * sign);
            const auto head = run_collision(head_on, latencyMs);
            REQUIRE(head.fought);
            CHECK(head.minGap >= contact - 0.06);
            CHECK(head.maxPredictedStep <= 0.08);
            if (head.minGap < 3.0) {
                // They met: the gap settles at the capsule contact distance and stays there.
                CHECK(head.finalGap == doctest::Approx(contact).epsilon(0.08));
            }

            // One walks into a standing player.
            std::array<sim::PlayerInput, 2> into_standing{};
            into_standing[0].moveAxes[0] = static_cast<std::int8_t>(127 * sign);
            const auto walk_in = run_collision(into_standing, latencyMs);
            CHECK(walk_in.minGap >= contact - 0.06);
            CHECK(walk_in.maxPredictedStep <= 0.08);

            // Diagonal approach slides around the other capsule instead of sticking.
            std::array<sim::PlayerInput, 2> diagonal{};
            diagonal[0].moveAxes[0] = static_cast<std::int8_t>(127 * sign);
            diagonal[0].moveAxes[1] = 127;
            const auto slide = run_collision(diagonal, latencyMs);
            CHECK(slide.minGap >= contact - 0.06);
            CHECK(slide.maxPredictedStep <= 0.08);
        }
    }
}

TEST_CASE("Duelists blocked at contact do not drift or rubber band")
{
    std::array<sim::PlayerInput, 2> held{};
    // One sign walks toward the other seat and the other away: the walk away has the same
    // latency lead with no contact, so contact must add almost nothing to the correction.
    std::array<CollisionRun, 2> runs;
    for (std::size_t i = 0; i < 2; ++i) {
        held[0].moveAxes[0] = static_cast<std::int8_t>(i ? -127 : 127);
        runs[i] = run_collision(held, 40, tickRate * 8);
        REQUIRE(runs[i].fought);
    }
    const auto& toward = runs[0].minGap < runs[1].minGap ? runs[0] : runs[1];
    const auto& away = runs[0].minGap < runs[1].minGap ? runs[1] : runs[0];
    CHECK(toward.minGap >= 0.78);
    CHECK(toward.minGap <= 0.9);
    CHECK(away.minGap > 3.0);
    CHECK(toward.maxCorrection <= away.maxCorrection + 0.15);
}

TEST_CASE("Ranked bot firing groups favor taps at range and varied bursts")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json";
    const auto iron = BotProfile::load(path, "iron");
    const auto radiant = BotProfile::load(path, "radiant");
    auto measure = [](const BotProfile& p, double distance) {
        std::array<int, 3> counts{};
        for (int i = 0; i < 1000; ++i) {
            const int n = p.firing_group(distance, (i + 0.5) / 1000, 0.5);
            ++counts[n == 1 ? 0 : n <= 4 ? 1 : 2];
        }
        return counts;
    };
    const auto close = measure(radiant, 5), far = measure(radiant, 30);
    CHECK(far[0] > close[0]);
    CHECK(far[2] < close[2]);
    CHECK(close[0] > 0);
    CHECK(close[1] > 0);
    CHECK(close[2] > 0);
    CHECK(radiant.crouch < iron.crouch);
    CHECK(radiant.movingShotChance < iron.movingShotChance);
}

TEST_CASE("Duel bot visual track responds to swings and reversals with finite lag")
{
    BotVisualTrack track;
    constexpr Tick start = 1000;
    // A continuous wide swing, then a reversal. Samples are visible observations.
    for (Tick i = 0; i <= 24; ++i) {
        const double x = i <= 12 ? double(i) * .04 : double(24 - i) * .04;
        track.observe({start + i, {x, 0, -5}, {x, 1.6, -5},
                       {i <= 12 ? 5.0 : -5.0, 0, 0}});
        if (i == 12) {
            const auto slow = track.perceived(start + i, 10, 0);
            const auto fast = track.perceived(start + i, 4, 0);
            CHECK(slow.feet.x < fast.feet.x);
            CHECK(fast.feet.x < x);
        }
        if (i == 15) {
            const auto stale = track.perceived(start + i, 8, 0.1);
            CHECK(stale.velocity.x > 0);
            CHECK(stale.feet.x > .28);
            CHECK(stale.feet.x < .50);
        }
        if (i == 24) CHECK(track.perceived(start + i, 4, 0).velocity.x < 0);
    }
    track.clear();
    CHECK(track.empty());
    track.observe({start + 40, {-2, 0, -5}, {-2, 1.2, -5}, {}});
    CHECK(track.perceived(start + 40, 10, .04).eye.y == doctest::Approx(1.2));
    CHECK(track.perceived(start + 40, 10, .04).feet.x == doctest::Approx(-2));
}

TEST_CASE("Duel bot tracking turns are bounded and use shortest wrapped yaw")
{
    constexpr auto pi = std::numbers::pi;
    const auto corrected = bot_track_toward({0, 0}, {1, 1}, .1);
    CHECK(std::hypot(corrected.yaw, corrected.pitch) == doctest::Approx(.1));
    const auto wrapped = bot_track_toward({pi - .01, 0}, {-pi + .01, 0}, .005);
    CHECK(wrapped.yaw > pi - .01);
    CHECK(wrapped.yaw < pi);
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json";
    const auto iron = BotProfile::load(path, "iron");
    const auto radiant = BotProfile::load(path, "radiant");
    CHECK(iron.visualLagSeconds > radiant.visualLagSeconds);
    CHECK(iron.trackingTurnDegreesPerSecond < radiant.trackingTurnDegreesPerSecond);
    CHECK(radiant.visualLagSeconds > 0);
}

TEST_CASE("NRG inspired duel profiles load as distinct selectable bot ids")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json";
    const auto ethan = BotProfile::load(path, "nrg-ethan");
    const auto mada = BotProfile::load(path, "nrg-mada");
    const auto skuba = BotProfile::load(path, "nrg-skuba");
    const auto eeiu = BotProfile::load(path, "nrg-eeiu");
    const auto zekken = BotProfile::load(path, "nrg-zekken");
    CHECK(doctest::Approx(.24) == ethan.headshotBenchmark);
    CHECK(doctest::Approx(.26) == mada.headshotBenchmark);
    CHECK(doctest::Approx(.29) == skuba.headshotBenchmark);
    CHECK(doctest::Approx(.27) == eeiu.headshotBenchmark);
    CHECK(doctest::Approx(.25) == zekken.headshotBenchmark);
    CHECK(mada.defenderHold < skuba.defenderHold);
    CHECK(zekken.strafe > ethan.strafe);
    CHECK(skuba.tapShare > mada.tapShare);
    CHECK_FALSE(duel_bot_rank("nrg-unknown"));
}

TEST_CASE("Duel bot shot verification allows finite corrections without perfect tracking")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json";
    const auto skuba = BotProfile::load(path, "nrg-skuba");
    const auto zekken = BotProfile::load(path, "nrg-zekken");
    CHECK(skuba.verificationSeconds > zekken.verificationSeconds);
    CHECK(skuba.verified_shot(.3, 0, 8));
    CHECK_FALSE(skuba.verified_shot(.5, 0, 30));
    CHECK(skuba.verified_shot(10, skuba.verificationSeconds, 30));
    CHECK(zekken.verified_shot(.5, 0, 30));
    CHECK_FALSE(zekken.verified_shot(10, 0, 30));
}
