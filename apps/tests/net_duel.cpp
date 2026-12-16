#include "av/net/duel_bot.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "../netbot/simulated_link.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <doctest/doctest.h>
#include <map>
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

TEST_CASE("Duel bot swings its peek with the crosshair on the known enemy spawn")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const std::vector<sim::Triangle> collisionTriangles{
        {{{-20, 0, -20}, {-20, 0, 20}, {20, 0, -20}}},
        {{{-20, 0, 20}, {20, 0, 20}, {20, 0, -20}}},
        {{{0, 0, -20}, {0, 4, -20}, {0, 0, 0}}},
        {{{0, 4, -20}, {0, 4, 0}, {0, 0, 0}}},
        {{{0, 0, -20}, {0, 0, 0}, {0, 4, -20}}},
        {{{0, 4, -20}, {0, 0, 0}, {0, 4, 0}}},
    };
    std::vector<sim::ProjectileTriangle> projectileTriangles;
    for (const auto& tri : collisionTriangles)
        projectileTriangles.push_back({tri, sim::ShotSurface::concrete});
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(collisionTriangles), {}, sim::ProjectileWorld(projectileTriangles)});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const sim::Vec3 attackerPos{-3.0, 0.0, -1.5};
    const sim::Vec3 botPos{3.0, 0.0, -2.5};
    // Both spawns face away from each other, so only scene knowledge points the bot at the enemy.
    constexpr double awayYaw = 0;
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    const sim::Vec3 half{0.45, 0.0, 0.45};
    setups->push_back({"blind-spawn",
        {{{attackerPos - half, attackerPos + half, awayYaw, awayYaw, attackerPos},
          {botPos - half, botPos + half, awayYaw, awayYaw, botPos}}},
        tickRate / 4, tickRate * 10, 1, true});
    find_duel_peeks(*setups, *map, movement);
    REQUIRE(setups->front().sides[1].peek.z > 1.5);
    const auto eye = [&](sim::Vec3 feet) {
        sim::PlayerState p;
        p.position = feet;
        return movement.interpolate(p, p, 1).eye;
    };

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
    std::optional<double> firstSightError;
    unsigned shots = 0;
    for (Tick now = 0; now <= tickRate * 8; ++now) {
        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view packet) {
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
        DuelBotHint hint;
        hint.round = duel ? duel->round : 0;
        hint.enemySpawn = attackerPos;
        hint.enemyPeek = setups->front().sides[0].peek;
        const auto attackerPacket = clients[0].step(now, {});
        const auto botInput = bot.input(clients[1], now, &map->projectiles,
                                        &map->collision, &hint);
        const auto botPacket = clients[1].step(now, botInput);
        if (duel && duel->phase == DuelPhase::fight && !firstSightError) {
            const auto from = eye(clients[1].predicted().movement.position);
            const auto to = eye(clients[0].predicted().movement.position);
            if (duel_visible(map->projectiles, from, to)) {
                const double wanted = std::atan2(-(to.x - from.x), -(to.z - from.z));
                const double yaw = botInput.yaw * 2 * std::numbers::pi / 65536.0;
                firstSightError = std::abs(std::remainder(yaw - wanted, 2 * std::numbers::pi))
                    * 180 / std::numbers::pi;
            }
        }
        if (!attackerPacket.empty()) link.send(now, 0, true, attackerPacket);
        if (!botPacket.empty()) link.send(now, 1, true, botPacket);
        link.deliver(now, receive);
        rooms.step(now, serverSend);
        link.deliver(now, receive);
        for (const auto& event : clients[1].take_events(now)) {
            if (std::get_if<ShotEvent>(&event.payload)) ++shots;
        }
        if (duel && duel->phase == DuelPhase::complete) break;
    }
    REQUIRE(firstSightError);
    CHECK(*firstSightError < 12.0);
    CHECK(shots > 0);
}

TEST_CASE("Duel bot remembers a crossing enemy, re-peeks and forgets on the next round")
{
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    // Two walls on x = 0 leave a 0.4 m gap, so a runner is visible only briefly.
    const std::vector<sim::Triangle> collisionTriangles{
        {{{-20, 0, -20}, {-20, 0, 20}, {20, 0, -20}}},
        {{{-20, 0, 20}, {20, 0, 20}, {20, 0, -20}}},
        {{{0, 0, -20}, {0, 4, -20}, {0, 0, 0.3}}},
        {{{0, 4, -20}, {0, 4, 0.3}, {0, 0, 0.3}}},
        {{{0, 0, -20}, {0, 0, 0.3}, {0, 4, -20}}},
        {{{0, 4, -20}, {0, 0, 0.3}, {0, 4, 0.3}}},
        {{{0, 0, 0.7}, {0, 4, 0.7}, {0, 0, 20}}},
        {{{0, 4, 0.7}, {0, 4, 20}, {0, 0, 20}}},
        {{{0, 0, 0.7}, {0, 0, 20}, {0, 4, 0.7}}},
        {{{0, 4, 0.7}, {0, 0, 20}, {0, 4, 20}}},
    };
    std::vector<sim::ProjectileTriangle> projectileTriangles;
    for (const auto& tri : collisionTriangles)
        projectileTriangles.push_back({tri, sim::ShotSurface::concrete});
    const auto map = std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(collisionTriangles), {}, sim::ProjectileWorld(projectileTriangles)});
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const sim::Vec3 attackerPos{-3.0, 0.0, -2.0};
    const sim::Vec3 botPos{3.0, 0.0, 0.5};
    const double attackerYaw = std::numbers::pi / 2; // Faces -x, toward the walls.
    const double botYaw = -std::numbers::pi / 2;
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    const sim::Vec3 half{0.05, 0.0, 0.05};
    setups->push_back({"gap-cross",
        {{{attackerPos - half, attackerPos + half, attackerYaw, attackerYaw, attackerPos},
          {botPos - half, botPos + half, botYaw, botYaw, botPos}}},
        tickRate / 4, tickRate * 4, 1, true});

    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 105, "vandal", 2);
    });
    const auto room = create_test_room(rooms, secret);
    const auto noPrediction = [](PlayerState p, const sim::PlayerInput&) { return p; };
    std::array clients{Client(issue_token(secret, room, 1030), noPrediction),
                       Client(issue_token(secret, room, 1030), noPrediction)};
    auto bot = DuelBot(BotProfile::load(data / "duels/bot-ranks.json", "radiant"), 488);
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9000}, {10, 9001}}};
    netbot::SimulatedLink link(40'000);
    bool remembered = false, forgotten = false;
    int repeeks = 0;
    double maxMove = 0;
    std::uint32_t roundSeen = 0;
    Tick fightStart = 0;
    for (Tick now = 0; now <= tickRate * 14; ++now) {
        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view packet) {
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
        const bool fight = duel && duel->phase == DuelPhase::fight;
        if (fight && duel->round != roundSeen) {
            roundSeen = duel->round;
            fightStart = now;
        }
        // Round 1: run across the gap once (+z), then stand behind the far wall.
        sim::PlayerInput attackerInput;
        attackerInput.yaw = static_cast<std::uint16_t>(std::lround(attackerYaw * 65536.0
            / (2 * std::numbers::pi)));
        if (fight && roundSeen == 1 && clients[0].predicted().movement.position.z < 3.0)
            attackerInput.moveAxes = {0, -127};
        DuelBotHint hint;
        hint.round = duel ? duel->round : 0;
        hint.enemySpawn = attackerPos;
        const auto attackerPacket = clients[0].step(now, attackerInput);
        const auto botPacket = clients[1].step(now, bot.input(clients[1], now, &map->projectiles,
                                                              &map->collision, &hint));
        if (fight && roundSeen == 1) {
            remembered = remembered || bot.remembers_enemy();
            repeeks = std::max(repeeks, bot.repeek_count());
            const auto& position = clients[1].predicted().movement.position;
            maxMove = std::max(maxMove, std::hypot(position.x - botPos.x, position.z - botPos.z));
        }
        if (fight && roundSeen == 2 && now == fightStart) forgotten = !bot.remembers_enemy();
        if (!attackerPacket.empty()) link.send(now, 0, true, attackerPacket);
        if (!botPacket.empty()) link.send(now, 1, true, botPacket);
        link.deliver(now, receive);
        rooms.step(now, serverSend);
        link.deliver(now, receive);
        if (duel && duel->phase == DuelPhase::complete) break;
    }
    CHECK(remembered);
    CHECK(repeeks >= 1);
    CHECK(maxMove > 0.8);
    CHECK(roundSeen == 2);
    CHECK(forgotten);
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
    CHECK(doctest::Approx(.22) == mada.headshotBenchmark);
    CHECK(doctest::Approx(.23) == skuba.headshotBenchmark);
    CHECK(doctest::Approx(.27) == eeiu.headshotBenchmark);
    CHECK(doctest::Approx(.20) == zekken.headshotBenchmark);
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

namespace {

class VariableLink {
public:
    VariableLink(net::Tick baseDelayTicks, net::Tick jitterTicks, int lossPercent,
                 std::uint32_t seed, net::Tick burstPeriod = 0, net::Tick burstLength = 0)
        : baseDelay_(baseDelayTicks),
          jitter_(jitterTicks),
          lossPercent_(lossPercent),
          burstPeriod_(burstPeriod),
          burstLength_(burstLength),
          rng_(seed) {}

    void set_delay_ticks(net::Tick delayTicks) { baseDelay_ = delayTicks; }

    void send(net::Tick now, std::size_t player, bool toServer, std::string_view packet)
    {
        ++sent;
        if (burstPeriod_ > 0 && burstLength_ > 0 && (now % burstPeriod_) < burstLength_) {
            ++dropped;
            return;
        }
        if (lossPercent_ > 0 && rng_.uniform_int(1, 100) <= lossPercent_) {
            ++dropped;
            return;
        }
        net::Tick jitterOffset = 0;
        if (jitter_ > 0) {
            const auto span = static_cast<int>(jitter_);
            const int delta = rng_.uniform_int(-span, span);
            const auto signedDelay = static_cast<int>(baseDelay_) + delta;
            jitterOffset = static_cast<net::Tick>(std::max(0, signedDelay));
        } else {
            jitterOffset = baseDelay_;
        }
        const net::Tick due = now + jitterOffset;
        const std::size_t lane = player * 2 + (toServer ? 1 : 0);
        if (due < maxDue_[lane]) {
            ++reordered;
        } else {
            maxDue_[lane] = due;
        }
        deliveries_.push_back({due, player, toServer, std::string(packet)});
    }

    template <class Receive>
    void deliver(net::Tick now, Receive receive)
    {
        std::stable_sort(deliveries_.begin(), deliveries_.end(),
            [](const netbot::Delivery& a, const netbot::Delivery& b) { return a.due < b.due; });
        std::size_t consumed = 0;
        while (consumed < deliveries_.size() && deliveries_[consumed].due <= now) {
            receive(deliveries_[consumed]);
            ++consumed;
        }
        if (consumed > 0) {
            deliveries_.erase(deliveries_.begin(),
                              deliveries_.begin() + static_cast<std::ptrdiff_t>(consumed));
        }
    }

    int sent = 0;
    int dropped = 0;
    int reordered = 0;

private:
    net::Tick baseDelay_ = 0;
    net::Tick jitter_ = 0;
    int lossPercent_ = 0;
    net::Tick burstPeriod_ = 0;
    net::Tick burstLength_ = 0;
    Rng rng_;
    std::array<net::Tick, 4> maxDue_{};
    std::vector<netbot::Delivery> deliveries_;
};

const PlayerState* find_self(const Client& client)
{
    const auto& players = client.latest().players;
    const auto it = std::ranges::find(players, client.id(), &PlayerState::id);
    return it == players.end() ? nullptr : &*it;
}

std::shared_ptr<const MovementMap> make_flat_arena_map()
{
    const std::vector<sim::Triangle> floor{
        {{{-30, 0, -30}, {30, 0, 30}, {30, 0, -30}}},
        {{{-30, 0, -30}, {-30, 0, 30}, {30, 0, 30}}},
    };
    std::vector<sim::ProjectileTriangle> projectileFloor;
    projectileFloor.reserve(floor.size());
    for (const auto& tri : floor) {
        projectileFloor.push_back({tri, sim::ShotSurface::concrete});
    }
    return std::make_shared<const MovementMap>(MovementMap{
        sim::CollisionWorld(floor), {}, sim::ProjectileWorld(projectileFloor)});
}

struct RecoveryRunResult {
    bool connected = false;
    bool fought = false;
    bool monotonicTicks = true;
    bool predPreJumpObserved = false;
    bool authPreJumpObserved = false;
    bool predGroundedBetweenJumps = false;
    bool authGroundedBetweenJumps = false;
    bool predPostJumpObserved = false;
    bool authPostJumpObserved = false;
    bool predCrouchObserved = false;
    bool authCrouchObserved = false;
    bool predCrouchReleased = false;
    bool authCrouchReleased = false;
    bool predCrouchStayedReleased = false;
    bool authCrouchStayedReleased = false;
    bool postShotObserved = false;
    bool backlogAdvancedTick = false;
    std::uint64_t backlogAcceptedCount = 0;
    unsigned shotEvents = 0;
    double finalError = 1e9;
    double settleCheckError = 1e9;
    double settleLocalPoseError = 1e9;
    double maxActivePredError = 0;
    double maxLocalPoseOffset = 0;
    double maxLocalPoseStep = 0;
    double maxRemoteStep = 0;
    Tick maxActivePendingDepth = 0;
    double maxKnownGapPredError = 0;
    double maxSameTickAuthError = 0;
    std::uint64_t emptyPendingGaps = 0;
    std::uint64_t leadingGaps = 0;
    std::uint64_t interiorGaps = 0;
    std::uint64_t trailingGaps = 0;
    std::uint64_t sameTickMatched = 0;
    std::uint64_t sameTickMismatches = 0;
    std::uint64_t knownGapAuthSnapshots = 0;
    std::uint64_t unobservedAuthSnapshots = 0;
    std::uint64_t knownGapPredSamples = 0;
    sim::Vec3 spawnPos{};
    sim::Vec3 previousLocalPose{};
    std::uint64_t localPoseSamples = 0;
    sim::Vec3 pauseAuthPos{};
    sim::Vec3 pausePredictedPos{};
    sim::Vec3 phase1AuthPos{};
    sim::Vec3 phase2AuthPos{};
    sim::Vec3 phase3AuthPos{};
    sim::Vec3 phase1PredPos{};
    sim::Vec3 phase2PredPos{};
    sim::Vec3 phase3PredPos{};
    sim::Vec3 finalPredictedPos{};
    sim::Vec3 finalAuthPos{};
    std::uint64_t corrections = 0;
    std::uint64_t rebaseCalls = 0;
    Tick pauseLatestTick = 0;
    Tick pauseNextMoveTick = 0;
    Tick resumeLatestTick = 0;
    Tick resumeNextMoveTick = 0;
    Tick latestTick = 0;
    Tick nextMoveTick = 0;
    int sent = 0;
    int dropped = 0;
    int reordered = 0;
};

struct RecoveryScenario {
    Tick baseDelayTicks = 2;
    Tick jitterTicks = 0;
    int lossPercent = 0;
    std::uint32_t seed = 101;
    Tick burstPeriod = 0;
    Tick burstLength = 0;
    Tick spikeStart = 0;
    Tick spikeEnd = 0;
    Tick spikeDelayTicks = 2;
    Tick pauseStart = 0;
    Tick pauseLength = 0;
    CorrectionMode correctionMode = CorrectionMode::snap;
    bool useWeaponRebase = false;
    Tick totalFightTicks = 440;
};

struct ObservedGaps {
    bool emptyPending = false;
    bool leading = false;
    bool interior = false;
    bool trailing = false;
    bool any() const { return emptyPending || leading || interior || trailing; }
};

ObservedGaps classify_pending_gaps(Tick snapTick, Tick nextMove,
                                   const std::map<Tick, sim::PlayerInput>& sentInputs)
{
    ObservedGaps gaps;
    if (nextMove <= snapTick + 1) {
        return gaps;
    }
    bool anyPresent = false;
    bool firstPresent = false;
    bool lastPresent = false;
    bool sawPresentThenMissing = false;
    for (Tick t = snapTick + 1; t < nextMove; ++t) {
        const bool present = sentInputs.contains(t);
        if (t == snapTick + 1) firstPresent = present;
        if (t + 1 == nextMove) lastPresent = present;
        if (present) {
            if (sawPresentThenMissing) gaps.interior = true;
            anyPresent = true;
        } else if (anyPresent) {
            sawPresentThenMissing = true;
        }
    }
    if (!anyPresent) {
        gaps.emptyPending = true;
    } else {
        gaps.leading = !firstPresent;
        gaps.trailing = !lastPresent;
    }
    return gaps;
}

RecoveryRunResult run_recovery_scenario(const RecoveryScenario& cfg)
{
    const auto data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    const auto map = make_flat_arena_map();
    auto rules = std::make_shared<DuelRules>(data / "rulesets");
    const auto movement = network_movement_rules();
    const sim::Vec3 a{0.0, 0.0, 5.0}, b{0.0, 0.0, -5.0};
    auto setups = std::make_shared<std::vector<DuelSetup>>();
    setups->push_back({"recovery", {{{a, a, 0.0, 0.0, a}, {b, b, 0.0, 0.0, b}}}, 2,
                       tickRate * 12, 1});
    const auto secret = random_secret();
    Rooms rooms(1, secret, [&](std::string_view, std::string_view) {
        return make_duel_simulation(map, movement, rules, setups, 113, "vandal", 1);
    });
    const auto room = create_test_room(rooms, secret);
    std::array<std::optional<Client>, 2> clients;
    Tick simNow = 0;
    const auto predict_for_seat = [&](std::size_t seat, PlayerState p, const sim::PlayerInput& in) {
        std::array<sim::MovementBlocker, 1> blockers;
        std::size_t count = 0;
        for (const auto& other : clients[seat]->latest().players) {
            if (other.id == 0 || other.id == p.id) continue;
            blockers[count++] = player_blocker(movement, other);
            break;
        }
        return predict_movement(p, in, movement, map->collision, "vandal", 1,
            std::span<const sim::MovementBlocker>(blockers.data(), count));
    };
    for (std::size_t seat = 0; seat < 2; ++seat) {
        clients[seat].emplace(issue_token(secret, room, 1030),
            [&, seat](PlayerState p, const sim::PlayerInput& in) {
                return predict_for_seat(seat, std::move(p), in);
            },
            [&]() {
                return Client::Clock::time_point{}
                    + std::chrono::microseconds(simNow * 1000000LL / tickRate);
            });
        clients[seat]->set_remote_smoothing(true);
        clients[seat]->set_adaptive_remote_buffer(true);
    }
    clients[0]->set_correction_mode(cfg.correctionMode);
    constexpr std::array<UdpEndpoint, 2> endpoints{{{10, 9300}, {10, 9301}}};
    VariableLink link(cfg.baseDelayTicks, cfg.jitterTicks, cfg.lossPercent, cfg.seed,
                      cfg.burstPeriod, cfg.burstLength);

    RecoveryRunResult out;
    if (cfg.useWeaponRebase) {
        clients[0]->set_weapon_reconcile([&](const Snapshot&, const PlayerState&) {
            ++out.rebaseCalls;
        });
    }
    std::optional<Tick> fightStart;
    std::optional<sim::Vec3> prevRemote;
    std::array<Tick, 2> prevSnapTick{};
    std::array<Tick, 2> localTicks{};
    std::vector<std::string> pausedInbound;
    std::map<Tick, sim::PlayerInput> sentInputs;
    std::map<Tick, PlayerState> initialPreds;
    std::vector<std::pair<Tick, Tick>> skippedTickRanges;
    constexpr Tick firstJumpTick = 10;
    constexpr Tick secondJumpTick = 115;
    constexpr Tick phase1End = 120;
    constexpr Tick crouchStart = 135;
    constexpr Tick crouchEnd = 185;
    constexpr Tick shotTick = 240;
    constexpr Tick phase2End = 260;
    constexpr Tick settleStart = 350;
    constexpr Tick settleCheckTick = 400;
    const Tick totalFightTicks = cfg.totalFightTicks;

    const auto record_skipped_range = [&](Tick from, Tick to) {
        if (to > from) {
            skippedTickRanges.emplace_back(from, to);
        }
    };
    const auto is_known_skipped_tick = [&](Tick tick) {
        return std::ranges::any_of(skippedTickRanges, [tick](const auto& range) {
            return tick >= range.first && tick < range.second;
        });
    };
    const auto predict_to_next_move = [&](const PlayerState& authSelf, Tick snapTick, Tick nextMove) {
        PlayerState expected = authSelf;
        for (Tick t = snapTick + 1; t < nextMove; ++t) {
            sim::PlayerInput in;
            if (const auto it = sentInputs.find(t); it != sentInputs.end()) {
                in = it->second;
            }
            in.tick = t;
            expected = predict_for_seat(0, std::move(expected), in);
        }
        return expected;
    };

    std::uint64_t preFightCorrections = 0;
    std::optional<Tick> firstJumpServerTick;
    std::optional<Tick> secondJumpServerTick;
    std::optional<Tick> phase1EndServerTick;
    std::optional<Tick> crouchStartServerTick;
    std::optional<Tick> crouchEndServerTick;
    std::optional<Tick> phase2EndServerTick;
    std::optional<Tick> settleStartServerTick;
    std::optional<Tick> firstFightPredTick;
    bool phase1AuthCaptured = false;
    bool phase2AuthCaptured = false;
    bool phase3AuthCaptured = false;

    for (Tick now = 0; now < tickRate * 10; ++now) {
        simNow = now;
        if (fightStart) {
            const Tick elapsed = now - *fightStart;
            if (cfg.spikeEnd > cfg.spikeStart && elapsed >= cfg.spikeStart && elapsed < cfg.spikeEnd) {
                link.set_delay_ticks(cfg.spikeDelayTicks);
            } else {
                link.set_delay_ticks(cfg.baseDelayTicks);
            }
        }

        const bool client0Paused = fightStart && cfg.pauseLength > 0
            && (now - *fightStart) >= cfg.pauseStart
            && (now - *fightStart) < cfg.pauseStart + cfg.pauseLength;

        const SendPacket serverSend = [&](UdpEndpoint to, std::string_view bytes) {
            link.send(now, to.port - endpoints.front().port, false, bytes);
        };
        const auto receive_client0 = [&](std::string_view pkt) {
            const auto beforeSnaps = clients[0]->snapshot_count();
            const Tick preRecvNext = clients[0]->next_move_tick();
            clients[0]->receive(pkt, localTicks[0]);
            const Tick postRecvNext = clients[0]->next_move_tick();
            record_skipped_range(preRecvNext, postRecvNext);
            if (clients[0]->snapshot_count() <= beforeSnaps || !fightStart || !firstFightPredTick) {
                return;
            }
            if ((now - *fightStart) >= settleStart) {
                return;
            }
            const auto& latest = clients[0]->latest();
            if (!latest.duel || latest.duel->phase != DuelPhase::fight || latest.tick < *firstFightPredTick) {
                return;
            }
            const Tick nextMove = clients[0]->next_move_tick();
            const auto gaps = classify_pending_gaps(latest.tick, nextMove, sentInputs);
            if (gaps.emptyPending) ++out.emptyPendingGaps;
            if (gaps.leading) ++out.leadingGaps;
            if (gaps.interior) ++out.interiorGaps;
            if (gaps.trailing) ++out.trailingGaps;
            if (const auto* self = find_self(*clients[0])) {
                if (const auto it = initialPreds.find(latest.tick); it != initialPreds.end()) {
                    ++out.sameTickMatched;
                    const double posErr = glm::length(it->second.movement.position - self->movement.position);
                    out.maxSameTickAuthError = std::max(out.maxSameTickAuthError, posErr);
                    if (!it->second.same_movement(*self)) {
                        ++out.sameTickMismatches;
                    }
                } else if (is_known_skipped_tick(latest.tick)) {
                    ++out.knownGapAuthSnapshots;
                } else {
                    ++out.unobservedAuthSnapshots;
                }
                if (gaps.any()) {
                    const PlayerState expected = predict_to_next_move(*self, latest.tick, nextMove);
                    const double err = glm::length(
                        clients[0]->predicted().movement.position - expected.movement.position);
                    out.maxKnownGapPredError = std::max(out.maxKnownGapPredError, err);
                    ++out.knownGapPredSamples;
                }
            }
        };
        const auto receive = [&](const netbot::Delivery& delivery) {
            if (delivery.toServer) {
                rooms.receive(endpoints[delivery.player], delivery.packet, now, 1000, serverSend);
            } else if (delivery.player == 0 && client0Paused) {
                pausedInbound.emplace_back(delivery.packet);
            } else if (delivery.player == 0) {
                receive_client0(delivery.packet);
            } else {
                clients[delivery.player]->receive(delivery.packet, localTicks[delivery.player]);
            }
        };
        // Deliver the ordered pause backlog before fresh snapshots so sequence numbers advance monotonically.
        if (!client0Paused && !pausedInbound.empty()) {
            const auto beforeCount = clients[0]->snapshot_count();
            const Tick beforeTick = clients[0]->latest().tick;
            for (const auto& pkt : pausedInbound) {
                receive_client0(pkt);
            }
            pausedInbound.clear();
            out.backlogAcceptedCount += clients[0]->snapshot_count() - beforeCount;
            if (clients[0]->latest().tick > beforeTick) {
                out.backlogAdvancedTick = true;
            }
        }
        link.deliver(now, receive);

        for (std::size_t i = 0; i < 2; ++i) {
            const Tick snapTick = clients[i]->latest().tick;
            if (snapTick < prevSnapTick[i]) out.monotonicTicks = false;
            prevSnapTick[i] = snapTick;
        }

        const bool fighting = std::ranges::all_of(clients, [](const auto& client) {
            const auto& duel = client->latest().duel;
            return duel && duel->phase == DuelPhase::fight;
        });
        if (fighting && !fightStart) {
            fightStart = now;
            preFightCorrections = clients[0]->correction_count();
            if (const auto* self = find_self(*clients[0])) {
                out.spawnPos = self->movement.position;
            }
        }
        if (fightStart) out.fought = true;
        if (fightStart && now - *fightStart >= totalFightTicks) break;

        if (fightStart) {
            const Tick elapsed = now - *fightStart;
            if (cfg.pauseLength > 0 && elapsed == cfg.pauseStart) {
                out.pauseLatestTick = clients[0]->latest().tick;
                out.pauseNextMoveTick = clients[0]->next_move_tick();
                out.pausePredictedPos = clients[0]->predicted().movement.position;
                if (const auto* self = find_self(*clients[0])) {
                    out.pauseAuthPos = self->movement.position;
                }
            }
            if (elapsed == phase1End) {
                out.phase1PredPos = clients[0]->predicted().movement.position;
            } else if (elapsed == phase2End) {
                out.phase2PredPos = clients[0]->predicted().movement.position;
            } else if (elapsed == settleStart) {
                out.phase3PredPos = clients[0]->predicted().movement.position;
            }
        }

        for (std::size_t i = 0; i < 2; ++i) {
            if (i == 0 && client0Paused) continue;
            sim::PlayerInput input;
            if (fightStart) {
                const Tick elapsed = now - *fightStart;
                if (i == 0) {
                    input.yaw = 0;
                    if (elapsed < phase1End) {
                        input.moveAxes[1] = 127;
                    } else if (elapsed < phase2End) {
                        input.moveAxes[1] = -127;
                    } else if (elapsed < settleStart) {
                        input.moveAxes[1] = 127;
                    }
                    if (elapsed == firstJumpTick || elapsed == secondJumpTick) {
                        input.buttons |= static_cast<std::uint32_t>(sim::MoveButton::jump);
                    }
                    if (elapsed >= crouchStart && elapsed < crouchEnd) {
                        input.buttons |= static_cast<std::uint32_t>(sim::MoveButton::crouch);
                    }
                    if (elapsed == shotTick) {
                        input.shotCount = 1;
                    }
                } else {
                    input.yaw = 32768; // Face away so shots do not end the round early.
                }
            }
            const Tick preStepNext = clients[i]->next_move_tick();
            const auto pkt = clients[i]->step(localTicks[i], input);
            if (i == 0 && clients[0]->next_move_tick() == preStepNext + 1) {
                sentInputs[preStepNext] = input;
                initialPreds[preStepNext] = clients[0]->predicted();
                if (fightStart) {
                    if (!firstFightPredTick) firstFightPredTick = preStepNext;
                    const Tick elapsed = now - *fightStart;
                    if (elapsed == firstJumpTick && !firstJumpServerTick) firstJumpServerTick = preStepNext;
                    if (elapsed == secondJumpTick && !secondJumpServerTick) secondJumpServerTick = preStepNext;
                    if (elapsed == phase1End - 1 && !phase1EndServerTick) phase1EndServerTick = preStepNext;
                    if (elapsed == crouchStart && !crouchStartServerTick) crouchStartServerTick = preStepNext;
                    if (elapsed == crouchEnd && !crouchEndServerTick) crouchEndServerTick = preStepNext;
                    if (elapsed == phase2End - 1 && !phase2EndServerTick) phase2EndServerTick = preStepNext;
                    if (elapsed == settleStart - 1 && !settleStartServerTick) settleStartServerTick = preStepNext;
                }
            }
            if (!pkt.empty()) link.send(now, i, true, pkt);
        }
        link.deliver(now, receive);
        rooms.step(now, serverSend);
        link.deliver(now, receive);

        for (const auto& ev : clients[1]->take_events(localTicks[1])) {
            if (std::holds_alternative<ShotEvent>(ev.payload)) {
                ++out.shotEvents;
                if (fightStart && (now - *fightStart) >= shotTick) {
                    out.postShotObserved = true;
                }
            }
        }
        if (fightStart) {
            const Tick elapsed = now - *fightStart;
            if (cfg.pauseLength > 0 && elapsed == cfg.pauseStart + cfg.pauseLength) {
                out.resumeLatestTick = clients[0]->latest().tick;
                out.resumeNextMoveTick = clients[0]->next_move_tick();
            }
            const auto& predMove = clients[0]->predicted().movement;
            const Tick predTick = clients[0]->next_move_tick() > 0 ? clients[0]->next_move_tick() - 1 : 0;
            if (firstJumpServerTick) {
                const Tick preJumpWindowEnd = *firstJumpServerTick + 65;
                if (predTick >= *firstJumpServerTick && predTick < preJumpWindowEnd
                    && (predMove.position.y > 0.05 || !predMove.grounded)) {
                    out.predPreJumpObserved = true;
                }
                if (predTick >= preJumpWindowEnd
                    && (!secondJumpServerTick || predTick < *secondJumpServerTick)
                    && predMove.grounded && predMove.position.y <= 0.01) {
                    out.predGroundedBetweenJumps = true;
                }
                if (secondJumpServerTick && predTick >= *secondJumpServerTick
                    && (!phase2EndServerTick || predTick <= *phase2EndServerTick)
                    && out.predGroundedBetweenJumps
                    && (predMove.position.y > 0.05 || !predMove.grounded)) {
                    out.predPostJumpObserved = true;
                }
            }
            if (crouchStartServerTick) {
                const Tick crouchWindowEnd = crouchEndServerTick
                    ? *crouchEndServerTick
                    : *crouchStartServerTick + (crouchEnd - crouchStart);
                if (predTick >= *crouchStartServerTick && predTick < crouchWindowEnd
                    && predMove.crouchAmount > 0.5) {
                    out.predCrouchObserved = true;
                }
                if (crouchEndServerTick && predTick >= *crouchEndServerTick
                    && (!settleStartServerTick || predTick <= *settleStartServerTick)
                    && out.predCrouchObserved && predMove.crouchAmount < 0.1) {
                    out.predCrouchReleased = true;
                }
                if (settleStartServerTick && predTick > *settleStartServerTick
                    && out.predCrouchReleased && predMove.crouchAmount < 0.05) {
                    out.predCrouchStayedReleased = true;
                }
            }

            const auto pose = clients[0]->local_pose();
            const sim::Vec3 poseVec{pose.x, pose.y, pose.z};
            out.maxLocalPoseOffset = std::max(
                out.maxLocalPoseOffset, glm::length(poseVec - predMove.position));
            if (out.localPoseSamples > 0) {
                out.maxLocalPoseStep = std::max(
                    out.maxLocalPoseStep, glm::length(poseVec - out.previousLocalPose));
            }
            out.previousLocalPose = poseVec;
            ++out.localPoseSamples;

            if (const auto* self = find_self(*clients[0])) {
                const Tick snapTick = clients[0]->latest().tick;
                if (phase1EndServerTick && !phase1AuthCaptured && snapTick >= *phase1EndServerTick) {
                    out.phase1AuthPos = self->movement.position;
                    phase1AuthCaptured = true;
                }
                if (phase2EndServerTick && !phase2AuthCaptured && snapTick >= *phase2EndServerTick) {
                    out.phase2AuthPos = self->movement.position;
                    phase2AuthCaptured = true;
                }
                if (settleStartServerTick && !phase3AuthCaptured && snapTick >= *settleStartServerTick) {
                    out.phase3AuthPos = self->movement.position;
                    phase3AuthCaptured = true;
                }
                if (firstJumpServerTick) {
                    const Tick preJumpWindowEnd = *firstJumpServerTick + 65;
                    if (snapTick >= *firstJumpServerTick && snapTick < preJumpWindowEnd
                        && (self->movement.position.y > 0.05 || !self->movement.grounded)) {
                        out.authPreJumpObserved = true;
                    }
                    if (snapTick >= preJumpWindowEnd
                        && (!secondJumpServerTick || snapTick < *secondJumpServerTick)
                        && self->movement.grounded && self->movement.position.y <= 0.01) {
                        out.authGroundedBetweenJumps = true;
                    }
                    if (secondJumpServerTick && snapTick >= *secondJumpServerTick
                        && (!phase2EndServerTick || snapTick <= *phase2EndServerTick)
                        && out.authGroundedBetweenJumps
                        && (self->movement.position.y > 0.05 || !self->movement.grounded)) {
                        out.authPostJumpObserved = true;
                    }
                }
                if (crouchStartServerTick) {
                    const Tick crouchWindowEnd = crouchEndServerTick
                        ? *crouchEndServerTick
                        : *crouchStartServerTick + (crouchEnd - crouchStart);
                    if (snapTick >= *crouchStartServerTick && snapTick < crouchWindowEnd
                        && self->movement.crouchAmount > 0.5) {
                        out.authCrouchObserved = true;
                    }
                    if (crouchEndServerTick && snapTick >= *crouchEndServerTick
                        && (!settleStartServerTick || snapTick <= *settleStartServerTick)
                        && out.authCrouchObserved && self->movement.crouchAmount < 0.1) {
                        out.authCrouchReleased = true;
                    }
                    if (settleStartServerTick && snapTick > *settleStartServerTick
                        && out.authCrouchReleased && self->movement.crouchAmount < 0.05) {
                        out.authCrouchStayedReleased = true;
                    }
                }
                if (elapsed < settleStart && !client0Paused) {
                    const Tick snapTick = clients[0]->latest().tick;
                    const Tick nextMove = clients[0]->next_move_tick();
                    if (nextMove > snapTick + 1) {
                        out.maxActivePendingDepth = std::max(
                            out.maxActivePendingDepth, nextMove - snapTick - 1);
                        const PlayerState expected = predict_to_next_move(*self, snapTick, nextMove);
                        const double err = glm::length(predMove.position - expected.movement.position);
                        out.maxActivePredError = std::max(out.maxActivePredError, err);
                        if (firstFightPredTick && snapTick >= *firstFightPredTick
                            && classify_pending_gaps(snapTick, nextMove, sentInputs).any()) {
                            out.maxKnownGapPredError = std::max(out.maxKnownGapPredError, err);
                            ++out.knownGapPredSamples;
                        }
                    }
                }
                if (elapsed == settleCheckTick) {
                    out.settleCheckError = glm::length(predMove.position - self->movement.position);
                    out.settleLocalPoseError = glm::length(poseVec - self->movement.position);
                }
            }
            if (const auto view = clients[1]->remote_view()) {
                const sim::Vec3 cur{view->player.x, view->player.y, view->player.z};
                if (prevRemote) {
                    out.maxRemoteStep = std::max(out.maxRemoteStep, glm::length(cur - *prevRemote));
                }
                prevRemote = cur;
            }
        }
        ++localTicks[0];
        ++localTicks[1];
    }

    out.connected = clients[0]->status() == Client::Status::connected
        && clients[1]->status() == Client::Status::connected;
    out.corrections = clients[0]->correction_count() - preFightCorrections;
    out.latestTick = clients[0]->latest().tick;
    out.nextMoveTick = clients[0]->next_move_tick();
    out.sent = link.sent;
    out.dropped = link.dropped;
    out.reordered = link.reordered;
    out.finalPredictedPos = clients[0]->predicted().movement.position;
    if (const auto* self = find_self(*clients[0])) {
        out.finalAuthPos = self->movement.position;
        out.finalError = glm::length(out.finalPredictedPos - out.finalAuthPos);
    }
    return out;
}

void check_strafe_and_reversal(const RecoveryRunResult& r)
{
    const double authDx1 = r.phase1AuthPos.x - r.spawnPos.x;
    const double authDx2 = r.phase2AuthPos.x - r.phase1AuthPos.x;
    const double authDx3 = r.phase3AuthPos.x - r.phase2AuthPos.x;
    CHECK(std::abs(authDx1) > 1.0);
    CHECK(std::abs(authDx2) > 1.0);
    CHECK(std::abs(authDx3) > 1.0);
    CHECK(authDx2 * authDx1 < 0.0);
    CHECK(authDx3 * authDx2 < 0.0);

    const double predDx1 = r.phase1PredPos.x - r.spawnPos.x;
    const double predDx2 = r.phase2PredPos.x - r.phase1PredPos.x;
    const double predDx3 = r.phase3PredPos.x - r.phase2PredPos.x;
    CHECK(std::abs(predDx1) > 1.0);
    CHECK(std::abs(predDx2) > 1.0);
    CHECK(std::abs(predDx3) > 1.0);
    CHECK(predDx2 * predDx1 < 0.0);
    CHECK(predDx3 * predDx2 < 0.0);
}

void check_recovery_run(const RecoveryRunResult& r, bool expectZeroCorrections)
{
    REQUIRE(r.fought);
    REQUIRE(r.connected);
    CHECK(r.monotonicTicks);
    CHECK(r.sent > 0);
    CHECK(r.nextMoveTick > r.latestTick);
    CHECK(r.maxActivePendingDepth >= 2);
    CHECK(r.maxActivePredError <= 1e-4);
    CHECK(r.maxKnownGapPredError <= 1e-4);
    CHECK(r.unobservedAuthSnapshots == 0);
    CHECK(r.sameTickMatched > 0);
    CHECK(r.predPreJumpObserved);
    CHECK(r.authPreJumpObserved);
    CHECK(r.predGroundedBetweenJumps);
    CHECK(r.authGroundedBetweenJumps);
    CHECK(r.predPostJumpObserved);
    CHECK(r.authPostJumpObserved);
    CHECK(r.predCrouchObserved);
    CHECK(r.authCrouchObserved);
    CHECK(r.predCrouchReleased);
    CHECK(r.authCrouchReleased);
    CHECK(r.predCrouchStayedReleased);
    CHECK(r.authCrouchStayedReleased);
    CHECK(r.postShotObserved);
    CHECK(r.shotEvents >= 1);
    CHECK(r.maxRemoteStep > 0.0);
    CHECK(r.maxRemoteStep < (expectZeroCorrections ? 0.15 : 0.35));
    check_strafe_and_reversal(r);
    CHECK(r.settleCheckError <= 1e-4);
    CHECK(r.settleLocalPoseError <= 1e-4);
    CHECK(r.finalError <= 1e-4);
    if (expectZeroCorrections) {
        CHECK(r.corrections == 0);
        CHECK(r.emptyPendingGaps == 0);
        CHECK(r.leadingGaps == 0);
        CHECK(r.interiorGaps == 0);
        CHECK(r.trailingGaps == 0);
        CHECK(r.knownGapAuthSnapshots == 0);
        CHECK(r.knownGapPredSamples == 0);
        CHECK(r.sameTickMismatches == 0);
        CHECK(r.maxSameTickAuthError <= 1e-4);
    } else {
        CHECK(r.corrections > 0);
        CHECK(r.corrections <= 128);
    }
}

} // namespace

TEST_CASE("Duel movement prediction and reconciliation converge when delay changes mid-strafe")
{
    const auto control = run_recovery_scenario({.baseDelayTicks = 2});
    check_recovery_run(control, true);

    for (const bool useWeaponRebase : {false, true}) {
        CAPTURE(useWeaponRebase);
        const auto shifted = run_recovery_scenario({
            .baseDelayTicks = 2,
            .spikeStart = 60,
            .spikeEnd = 190,
            .spikeDelayTicks = 12,
            .correctionMode = CorrectionMode::blend,
            .useWeaponRebase = useWeaponRebase,
        });
        check_recovery_run(shifted, false);
        CHECK(shifted.knownGapPredSamples > 0);
        CHECK((shifted.interiorGaps > 0 || shifted.trailingGaps > 0));
        CHECK(shifted.maxLocalPoseOffset > 0.0);
        CHECK((useWeaponRebase ? shifted.rebaseCalls > 0 : shifted.rebaseCalls == 0));
    }
}

TEST_CASE("Duel rendered motion stays smooth through input lag spikes and snapshot loss bursts")
{
    const auto run = run_recovery_scenario({
        .baseDelayTicks = 3,
        .jitterTicks = 2,
        .lossPercent = 3,
        .seed = 0x13572468u,
        .burstPeriod = 200,
        .burstLength = 12,
        .spikeStart = 40,
        .spikeEnd = 150,
        .spikeDelayTicks = 18,
        .correctionMode = CorrectionMode::blend,
        .totalFightTicks = 360,
    });
    CHECK(run.fought);
    CHECK(run.connected);
    CHECK(run.monotonicTicks);
    CHECK(run.corrections > 0);
    CHECK(run.maxActivePredError <= 1e-4);
    CHECK(run.maxKnownGapPredError <= 1e-4);
    CHECK(run.maxLocalPoseOffset > 0.0);
    CHECK(run.localPoseSamples > 0);
    CHECK(run.maxLocalPoseStep < 0.30);
    CHECK(run.maxRemoteStep > 0.0);
    CHECK(run.maxRemoteStep < 0.35);
    CHECK(run.corrections <= 128);
}

TEST_CASE("Duel movement prediction and reconciliation converge deterministically under seeded jitter and loss")
{
    const auto control = run_recovery_scenario({.baseDelayTicks = 5});
    check_recovery_run(control, true);

    for (const bool useWeaponRebase : {false, true}) {
        CAPTURE(useWeaponRebase);
        const RecoveryScenario noisyCfg{
            .baseDelayTicks = 5,
            .jitterTicks = 2,
            .lossPercent = 5,
            .seed = 0x5EED07B2u,
            .burstPeriod = 120,
            .burstLength = 14,
            .useWeaponRebase = useWeaponRebase,
        };
        const auto first = run_recovery_scenario(noisyCfg);
        const auto second = run_recovery_scenario(noisyCfg);

        check_recovery_run(first, false);
        CHECK(first.dropped > 0);
        CHECK(first.reordered > 0);
        CHECK(first.sent > first.dropped);
        CHECK((useWeaponRebase ? first.rebaseCalls > 0 : first.rebaseCalls == 0));

        CHECK(first.finalPredictedPos == second.finalPredictedPos);
        CHECK(first.finalAuthPos == second.finalAuthPos);
        CHECK(first.corrections == second.corrections);
        CHECK(first.latestTick == second.latestTick);
    }
}

TEST_CASE("Duel movement prediction recovers input edges and tick progression after simulated pause and resume")
{
    const auto control = run_recovery_scenario({.baseDelayTicks = 4});
    check_recovery_run(control, true);

    for (const bool useWeaponRebase : {false, true}) {
        CAPTURE(useWeaponRebase);
        const auto paused = run_recovery_scenario({
            .baseDelayTicks = 4,
            .pauseStart = 50,
            .pauseLength = 48,
            .correctionMode = CorrectionMode::blend,
            .useWeaponRebase = useWeaponRebase,
        });

        check_recovery_run(paused, false);
        CHECK(paused.maxLocalPoseOffset > 0.0);
        CHECK(paused.backlogAcceptedCount > 1);
        CHECK(paused.backlogAdvancedTick);
        CHECK(glm::length(paused.pauseAuthPos - paused.spawnPos) > 0.5);
        CHECK(paused.resumeLatestTick > paused.pauseLatestTick);
        CHECK(paused.resumeNextMoveTick > paused.pauseNextMoveTick);
        CHECK(paused.latestTick > paused.resumeLatestTick);
        CHECK((useWeaponRebase ? paused.rebaseCalls > 0 : paused.rebaseCalls == 0));
        CHECK(paused.emptyPendingGaps > 0);
        CHECK(paused.knownGapAuthSnapshots > 0);
        CHECK(paused.knownGapPredSamples > 0);
    }
}

TEST_CASE("Duel reconciliation fills empty, interior, and trailing lead gaps across callback paths")
{
    for (const bool useWeaponRebase : {false, true}) {
        CAPTURE(useWeaponRebase);
        const auto spike = run_recovery_scenario({
            .baseDelayTicks = 2,
            .spikeStart = 20,
            .spikeEnd = 36,
            .spikeDelayTicks = 10,
            .correctionMode = CorrectionMode::blend,
            .useWeaponRebase = useWeaponRebase,
            .totalFightTicks = 120,
        });
        CHECK(spike.connected);
        CHECK(spike.fought);
        CHECK(spike.monotonicTicks);
        CHECK(spike.maxActivePredError <= 1e-4);
        CHECK(spike.maxKnownGapPredError <= 1e-4);
        CHECK(spike.knownGapPredSamples > 0);
        CHECK(spike.interiorGaps > 0);
        CHECK(spike.trailingGaps > 0);
        CHECK(spike.sameTickMatched > 0);
        CHECK(spike.unobservedAuthSnapshots == 0);
        CHECK(spike.corrections > 0);
        CHECK((useWeaponRebase ? spike.rebaseCalls > 0 : spike.rebaseCalls == 0));

        const auto emptyPending = run_recovery_scenario({
            .baseDelayTicks = 2,
            .pauseStart = 20,
            .pauseLength = 24,
            .correctionMode = CorrectionMode::blend,
            .useWeaponRebase = useWeaponRebase,
            .totalFightTicks = 120,
        });
        CHECK(emptyPending.connected);
        CHECK(emptyPending.fought);
        CHECK(emptyPending.monotonicTicks);
        CHECK(emptyPending.maxActivePredError <= 1e-4);
        CHECK(emptyPending.maxKnownGapPredError <= 1e-4);
        CHECK(emptyPending.knownGapPredSamples > 0);
        CHECK(emptyPending.emptyPendingGaps > 0);
        CHECK(emptyPending.knownGapAuthSnapshots > 0);
        CHECK(emptyPending.sameTickMatched > 0);
        CHECK(emptyPending.unobservedAuthSnapshots == 0);
        CHECK(emptyPending.backlogAcceptedCount > 1);
        CHECK(emptyPending.backlogAdvancedTick);
        CHECK((useWeaponRebase ? emptyPending.rebaseCalls > 0 : emptyPending.rebaseCalls == 0));
    }
}

TEST_CASE("Bot capsule recovery rejects a blocked preferred direction")
{
    const auto rules = network_movement_rules();
    const std::vector<sim::Triangle> geometry{
        {{{-10, 0, -10}, {-10, 0, 10}, {10, 0, -10}}},
        {{{-10, 0, 10}, {10, 0, 10}, {10, 0, -10}}},
        {{{0, 0, -10}, {0, 4, -10}, {0, 0, 10}}},
        {{{0, 4, -10}, {0, 4, 10}, {0, 0, 10}}},
        {{{0, 0, -10}, {0, 0, 10}, {0, 4, -10}}},
        {{{0, 4, -10}, {0, 0, 10}, {0, 4, 10}}},
    };
    const sim::CollisionWorld collision(geometry);
    const sim::Vec3 feet{rules.capsule().radius + 0.05, 0, 0};
    const auto goal = bot_recovery_step(collision, rules.capsule(), feet, {-1, 0, 0}, {});
    REQUIRE(goal.has_value());
    CHECK(goal->x >= rules.capsule().radius - 0.05);
    CHECK(std::hypot(goal->x - feet.x, goal->z - feet.z) > 0.55);
}

TEST_CASE("Unseen angle clearing changes yaw without a target")
{
    CHECK(bot_clear_yaw(nullptr, {}, 0, 0.8) == doctest::Approx(0.8));
    CHECK(bot_clear_yaw(nullptr, {}, 0, -0.8) == doctest::Approx(-0.8));
}

TEST_CASE("Human duel calibration preserves anchors and scales the standard rank ladder")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/duels/bot-ranks.json";
    const std::array ranks{"iron", "bronze", "silver", "gold", "platinum", "diamond",
                           "ascendant", "immortal", "radiant"};
    double lastMedian = 10, lastHit = 0, lastHead = 0;
    for (const auto rank : ranks) {
        CAPTURE(rank);
        const auto p = BotProfile::load(path, rank);
        REQUIRE(p.sightToShotSeconds.has_value());
        CHECK(p.contact_shot_target(.5) < lastMedian);
        CHECK(p.duelFirstHitTarget > lastHit);
        CHECK(p.duelLandedHeadTarget > lastHead);
        lastMedian = p.contact_shot_target(.5);
        lastHit = p.duelFirstHitTarget;
        lastHead = p.duelLandedHeadTarget;
        double previous = 0;
        for (int i = 0; i <= 100; ++i) {
            const double draw = i / 100.0;
            const auto sampled = p.contact_shot_target(draw);
            CHECK(sampled >= previous);
            CHECK(p.opening_reaction(draw) >= p.visualLagSeconds);
            previous = sampled;
        }
    }
    const auto asc = BotProfile::load(path, "ascendant");
    const auto imm = BotProfile::load(path, "immortal");
    CHECK(asc.contact_shot_target(.1) == doctest::Approx(.1953125));
    CHECK(asc.contact_shot_target(.5) == doctest::Approx(.296875));
    CHECK(asc.contact_shot_target(.9) == doctest::Approx(.51015625));
    CHECK(imm.contact_shot_target(.1) == doctest::Approx(.1328125));
    CHECK(imm.contact_shot_target(.5) == doctest::Approx(.2890625));
    CHECK(imm.contact_shot_target(.9) == doctest::Approx(.46796875));
    CHECK(asc.duelFirstHitTarget == doctest::Approx(405.0 / 1721));
    CHECK(imm.duelFirstHitTarget == doctest::Approx(499.0 / 1809));
    CHECK(asc.duelLandedHeadTarget == doctest::Approx(749.0 / 1648));
    CHECK(imm.duelLandedHeadTarget == doctest::Approx(1020.0 / 2200));
    CHECK(imm.opening_reaction(.1) < asc.opening_reaction(.1));
    const auto pro = BotProfile::load(path, "nrg-zekken");
    CHECK_FALSE(pro.sightToShotSeconds.has_value());
    CHECK(pro.opening_reaction(.5) == doctest::Approx(pro.reaction.mean));
}
