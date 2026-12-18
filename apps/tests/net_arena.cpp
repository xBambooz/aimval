#include "av/net/client.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/rooms.hpp"
#include "../../engine/net/src/arena_kits.hpp"
#include "../client/observer_crosshair.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace av::net;

// A game server with an always-on arena and a set of in-memory clients wired to it.
struct ArenaNet {
    const std::filesystem::path data = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data";
    av::sim::MovementRules movement = network_movement_rules();
    std::shared_ptr<DuelRules> rules = std::make_shared<DuelRules>(data / "rulesets");
    std::shared_ptr<std::vector<DuelSetup>> setups = std::make_shared<std::vector<DuelSetup>>();
    std::shared_ptr<MovementMap> map = std::make_shared<MovementMap>();
    std::string secret = random_secret();
    int busy = 0; // Pod creations to refuse with MapBusy.
    std::uint16_t sceneLimit;
    std::unique_ptr<Rooms> rooms;
    std::vector<std::unique_ptr<Client>> clients;
    std::vector<UdpEndpoint> endpoints;
    std::vector<bool> active;
    std::vector<std::vector<RoomEvent>> events;
    Tick now = 0;
    std::set<Tag> completed;

    explicit ArenaNet(std::size_t capacity = 8, std::uint16_t scenes = 0, std::uint32_t seed = 7,
                      Tick freeze = 1, Tick limit = 20 * tickRate, bool forceDefault = false,
                      std::vector<std::string> agents = {})
        : sceneLimit(scenes)
    {
        const av::sim::Vec3 a(0, 0, 2), b(0, 0, -2);
        setups->push_back({"test", {{{a, a, 0, 0, a}, {b, b, 0, 0, b}}}, freeze, limit, 1});
        rooms = std::make_unique<Rooms>(
            1, secret, [this](std::string_view, std::string_view mode)
                -> std::unique_ptr<RoomSimulation> {
                if (busy > 0) {
                    --busy;
                    throw MapBusy{};
                }
                if (mode == "pvp") return make_pvp_simulation(map, movement, rules);
                return make_duel_simulation(map, movement, rules, setups, 105, "vandal",
                                            sceneLimit);
            }, RewindMode::enabled, [this](std::string_view rank) {
                return std::make_unique<DuelBot>(BotProfile::load(data / "duels/bot-ranks.json", rank), 42);
            });
        ArenaConfig config;
        config.map = "ascent";
        config.capacity = capacity;
        config.seed = seed;
        config.forceDefaultModel = forceDefault;
        config.abilities = !agents.empty();
        config.allowedAgents = std::move(agents);
        config.completed = [this](const Tag& id, const auto& sessions, const DuelResult&) {
            CHECK(sessions[0] != sessions[1]);
            CHECK(completed.insert(id).second);
        };
        rooms->enable_arena(config);
    }

    SendPacket send = [this](UdpEndpoint to, std::string_view bytes) {
        for (std::size_t i = 0; i < clients.size(); ++i) {
            if (active[i] && endpoints[i] == to) clients[i]->receive(bytes, now);
        }
    };

    SendBatch batch;

    std::size_t add()
    {
        const auto predict = [](PlayerState state, const av::sim::PlayerInput&) { return state; };
        clients.push_back(std::make_unique<Client>(
            issue_token(secret, arenaRoomId, 1000 + maxTokenLifetime / 2), predict));
        endpoints.push_back({30, static_cast<std::uint16_t>(9000 + endpoints.size())});
        active.push_back(true);
        events.emplace_back();
        return clients.size() - 1;
    }

    // Replaces a client's connection with a fresh one from the same endpoint, as a rejoin.
    std::size_t rejoin_as_new(std::size_t old)
    {
        leave(old);
        const auto index = add();
        endpoints[index] = {31, static_cast<std::uint16_t>(9100 + index)};
        return index;
    }

    void leave(std::size_t i)
    {
        rooms->receive(endpoints[i], clients[i]->leave(), now, 1000, send);
        active[i] = false;
    }

    void silence(std::size_t i) { active[i] = false; }

    void choose(std::size_t i, ArenaChoice choice, std::uint64_t target = 0)
    {
        const auto packet = clients[i]->arena_choice(choice, target);
        REQUIRE_FALSE(packet.empty());
        rooms->receive(endpoints[i], packet, now, 1000, send);
    }

    // Runs ticks. A hook can set each client's input.
    template <class Input>
    void run(Tick ticks, Input&& input)
    {
        for (Tick done = 0; done < ticks; ++done, ++now) {
            for (std::size_t i = 0; i < clients.size(); ++i) {
                if (!active[i]) continue;
                const auto message = clients[i]->step(now, input(i), {});
                if (!message.empty()) rooms->receive(endpoints[i], message, now, 1000, send);
            }
            (void)rooms->step(now, send, batch);
            for (std::size_t i = 0; i < clients.size(); ++i) {
                if (!active[i]) continue;
                for (auto& event : clients[i]->take_events(now)) events[i].push_back(std::move(event));
            }
        }
    }
    void run(Tick ticks)
    {
        run(ticks, [](std::size_t) { return av::sim::PlayerInput{}; });
    }

    [[nodiscard]] std::size_t index_of(std::uint64_t session) const
    {
        for (std::size_t i = 0; i < clients.size(); ++i) {
            if (clients[i]->id() == session) return i;
        }
        return clients.size();
    }

    // Opponent index per client, or npos for an unpaired client.
    [[nodiscard]] std::vector<std::size_t> opponents() const
    {
        std::vector<std::size_t> result(clients.size(), clients.size());
        for (const auto& pod : rooms->arena_pods()) {
            if (!pod.duel) continue;
            const auto a = index_of(pod.sessions[0]), b = index_of(pod.sessions[1]);
            if (a < clients.size() && b < clients.size()) result[a] = b, result[b] = a;
        }
        return result;
    }

    [[nodiscard]] std::size_t duel_pods() const
    {
        const auto pods = rooms->arena_pods();
        return static_cast<std::size_t>(
            std::ranges::count_if(pods, [](const ArenaPod& pod) { return pod.duel; }));
    }
};

constexpr Tick settle = arenaPairDelay + 60;

} // namespace

TEST_CASE("Arena pairs 2 players into one duel and shows both a duel snapshot")
{
    ArenaNet net;
    net.add();
    net.add();
    net.run(settle);
    REQUIRE(net.rooms->arena_players() == 2);
    CHECK(net.duel_pods() == 1);
    const auto opponents = net.opponents();
    CHECK(opponents[0] == 1);
    CHECK(opponents[1] == 0);
    for (auto& client : net.clients) {
        const auto& snapshot = client->latest();
        CHECK_FALSE(snapshot.arenaWaiting);
        REQUIRE(snapshot.duel.has_value());
        CHECK(snapshot.players[0].id != 0);
        CHECK(snapshot.players[1].id != 0);
    }
    CHECK(net.clients[0]->seat() != net.clients[1]->seat());
}

TEST_CASE("Arena keeps a lone player in a free-play pod that reports waiting")
{
    ArenaNet net;
    net.add();
    net.run(settle);
    CHECK(net.duel_pods() == 0);
    const auto& snapshot = net.clients[0]->latest();
    CHECK(snapshot.arenaWaiting);
    CHECK_FALSE(snapshot.duel.has_value());
    CHECK(snapshot.players[net.clients[0]->seat()].id == net.clients[0]->id());
    CHECK(snapshot.players[1 - net.clients[0]->seat()].id == 0);
}

TEST_CASE("Arena waits out the pairing delay before pairing")
{
    ArenaNet net;
    net.add();
    net.add();
    net.run(arenaPairDelay / 2);
    CHECK(net.duel_pods() == 0);
    net.run(arenaPairDelay + 30);
    CHECK(net.duel_pods() == 1);
}

TEST_CASE("Arena with 8 players runs 4 independent duels and pairs everyone once")
{
    ArenaNet net;
    for (int i = 0; i < 8; ++i) net.add();
    net.run(settle);
    CHECK(net.rooms->arena_players() == 8);
    CHECK(net.duel_pods() == 4);
    const auto opponents = net.opponents();
    std::set<std::size_t> seen;
    for (std::size_t i = 0; i < opponents.size(); ++i) {
        REQUIRE(opponents[i] < net.clients.size());
        CHECK(opponents[opponents[i]] == i);
        CHECK(opponents[i] != i);
        seen.insert(i);
    }
    CHECK(seen.size() == 8);
}

TEST_CASE("Arena runs at configured capacity and reuses a departing player's place")
{
    CHECK(ArenaConfig{}.capacity == 8);
    for (const auto capacity : {2u, 3u, 8u, 50u, 64u}) {
        CAPTURE(capacity);
        ArenaNet net(capacity, 0, 7, 1, 20 * tickRate);
        for (unsigned i = 0; i < capacity; ++i) net.add();
        net.run(settle);
        REQUIRE(net.duel_pods() == capacity / 2);
        const auto extra = net.add();
        net.run(settle);
        REQUIRE(net.rooms->arena_players() == capacity);
        REQUIRE(net.clients[0]->roster().size() == capacity);
        CHECK(net.clients[extra]->status() != Client::Status::connected);
        net.silence(extra);
        const auto next = net.rejoin_as_new(0);
        net.run(settle);
        CHECK(net.clients[next]->status() == Client::Status::connected);
        CHECK(net.rooms->arena_players() == capacity);
        CHECK(net.duel_pods() == capacity / 2);
    }
}

TEST_CASE("Arena rotates simultaneous draws without a simulation scene limit")
{
    ArenaNet net(8, 0, 7, 1, 2);
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 2);
    const auto first = net.opponents();
    for (Tick t = 0; t < 10 * tickRate && net.duel_pods(); ++t) net.run(1);
    REQUIRE(net.duel_pods() == 0);
    CHECK(net.completed.size() == 2);
    net.run(arenaPairDelay);
    REQUIRE(net.duel_pods() == 2);
    const auto next = net.opponents();
    for (unsigned i = 0; i < 4; ++i) CHECK(next[i] != first[i]);
    REQUIRE(net.clients[0]->roster().size() == 4);
    for (const auto& row : net.clients[0]->roster()) {
        CHECK(row.draws == 1);
        CHECK(row.kills == 0);
        CHECK(row.wins == 0);
    }
}

TEST_CASE("Arena observer crosshair limits data to renderer settings")
{
    using namespace aimval;
    const nlohmann::json profile{{"name", "private"}, {"centerDot", true}, {"color", "#ff9900"},
        {"innerLength", 5}, {"ads", {{"innerLines", false}}}};
    const auto wire = encode_observer_crosshair(profile);
    CHECK(wire.find("private") == std::string::npos);
    auto expected = profile;
    expected.erase("name");
    CHECK(decode_observer_crosshair(wire) == expected);
    CHECK(decode_observer_crosshair("[]").is_null());
    CHECK(decode_observer_crosshair(std::string(769, 'x')).is_null());
    auto invalid = nlohmann::json::parse(wire);
    invalid[0] = "true";
    CHECK(decode_observer_crosshair(invalid.dump()).is_null());
}

TEST_CASE("Arena sends every client one snapshot per tick with and without batching")
{
    for (const bool batched : {false, true}) {
        CAPTURE(batched);
        ArenaNet net(8, 0, 7, 1, 30 * tickRate);
        std::mutex mutex;
        std::size_t batchedPackets = 0;
        if (batched) {
            net.batch = [&](std::span<const Datagram> packets) {
                std::lock_guard lock(mutex);
                batchedPackets += packets.size();
                for (const auto& packet : packets) net.send(packet.to, packet.bytes);
            };
        }
        for (int i = 0; i < 7; ++i) net.add();
        net.run(settle);
        const auto opponents = net.opponents();
        const auto target = opponents[0] < net.clients.size() ? 0u : 1u;
        const auto viewer = static_cast<std::size_t>(
            std::ranges::find(opponents, net.clients.size()) - opponents.begin());
        REQUIRE(viewer < net.clients.size());
        net.choose(viewer, ArenaChoice::watch, net.clients[target]->id());
        net.run(30);
        REQUIRE(net.clients[viewer]->watching() == net.clients[target]->id());

        batchedPackets = 0;
        for (Tick tick = 0; tick < 32; ++tick) {
            std::vector<std::uint64_t> before;
            for (const auto& client : net.clients) before.push_back(client->snapshot_count());
            net.run(1);
            for (std::size_t i = 0; i < net.clients.size(); ++i)
                CHECK(net.clients[i]->snapshot_count() == before[i] + 1);
            // The viewer gets this tick's view of the player it watches.
            const auto& seen = net.clients[viewer]->latest();
            const auto& source = net.clients[target]->latest();
            CHECK(seen.tick == source.tick);
            for (std::size_t i = 0; i < roomCapacity; ++i) {
                CHECK(seen.players[i].movement.position.x == source.players[i].movement.position.x);
                CHECK(seen.players[i].movement.position.z == source.players[i].movement.position.z);
            }
        }
        // A snapshot and a kit packet per client per tick, plus crosshairs.
        if (batched) CHECK(batchedPackets >= 32 * 2 * net.clients.size());
    }
}

TEST_CASE("Arena spreads roster packets over ticks and reaches each player twice a second")
{
    ArenaNet net;
    for (int i = 0; i < 8; ++i) net.add();
    net.run(settle);
    const auto deliver = net.send;
    std::vector<int> pages(net.clients.size());
    std::set<Tick> ticks;
    net.send = [&](UdpEndpoint to, std::string_view bytes) {
        Reader reader(bytes);
        if (read_kind(reader) == Kind::arenaRoster) {
            ++pages[static_cast<std::size_t>(std::ranges::find(net.endpoints, to) - net.endpoints.begin())];
            ticks.insert(net.now);
        }
        deliver(to, bytes);
    };
    net.run(tickRate);
    for (const int count : pages) CHECK(count == pages[0]);
    CHECK(pages[0] >= 2);
    CHECK(pages[0] % 2 == 0);
    CHECK(ticks.size() > 2);
}

TEST_CASE("Arena active observer leaves the pairing pool until returning to queue")
{
    ArenaNet net(8, 0, 7, 1, 30 * tickRate);
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    const auto opponent = net.opponents()[0];
    REQUIRE(opponent < 4);
    const auto target = opponent == 1 ? 2u : 1u;
    const auto id = net.clients[target]->id();
    const auto profile = net.clients[target]->arena_crosshair("[true]");
    REQUIRE_FALSE(profile.empty());
    net.rooms->receive(net.endpoints[target], profile, net.now, 1000, net.send);
    net.choose(0, ArenaChoice::watch, net.clients[opponent]->id());
    net.run(5);
    CHECK(net.opponents()[0] == opponent);
    net.choose(0, ArenaChoice::watch, id);
    net.run(settle);
    REQUIRE(net.clients[0]->watching() == id);
    CHECK(net.clients[0]->observed_crosshair() == "[true]");
    CHECK(net.clients[opponent]->latest().arenaWaiting);
    CHECK(net.completed.empty());
    net.choose(0, ArenaChoice::roam);
    net.run(settle);
    CHECK(net.clients[0]->watching() == 0);
    CHECK(net.clients[0]->observed_crosshair().empty());
    CHECK(net.opponents()[0] == opponent);
}

TEST_CASE("Arena waiting modes keep the human queue and never control the observed pod")
{
    ArenaNet net(8, 0, 7, 1, 30 * tickRate);
    net.add();
    net.add();
    net.run(settle);
    const auto viewer = net.add();
    net.run(settle);
    CHECK(net.clients[viewer]->arena_name("<bad>").empty());
    const auto name = net.clients[viewer]->arena_name("Guest 7");
    REQUIRE_FALSE(name.empty());
    net.rooms->receive(net.endpoints[viewer], name, net.now, 1000, net.send);
    net.choose(viewer, ArenaChoice::practice);
    net.run(tickRate / 2);
    REQUIRE(net.clients[0]->roster().size() == 3);
    CHECK(net.clients[0]->roster().back().name == "Guest 7");
    REQUIRE(net.clients[viewer]->latest().duel);
    CHECK(net.clients[viewer]->latest().arenaWaiting);
    CHECK(net.rooms->arena_players() == 3);
    for (const auto target : {0u, 1u}) {
        net.choose(viewer, ArenaChoice::watch, net.clients[target]->id());
        net.run(12, [&](std::size_t i) {
            av::sim::PlayerInput input;
            if (i == viewer) input.shotCount = 1;
            return input;
        });
        REQUIRE(net.clients[viewer]->watching() == net.clients[target]->id());
        CHECK(net.clients[viewer]->seat() == net.clients[target]->seat());
        CHECK(net.clients[viewer]->predicted().movement.view.yaw ==
              net.clients[target]->latest().players[net.clients[target]->seat()].movement.view.yaw);
        CHECK(net.rooms->peer_count() == 3);
        CHECK(net.rooms->hit_count() == 0);
        CHECK(net.opponents()[0] == 1);
    }
    net.leave(1);
    net.run(4);
    CHECK(net.clients[viewer]->watching() == 0);
    net.choose(viewer, ArenaChoice::practice);
    net.run(settle);
    CHECK(net.opponents()[viewer] == 0);
    CHECK(net.rooms->peer_count() == 2);
    CHECK(net.completed.empty());
    CHECK_FALSE(net.clients[viewer]->latest().arenaWaiting);
}

TEST_CASE("Arena model policy applies at join and to later skin updates")
{
    for (bool forced : {false, true}) {
        ArenaNet net(8, 0, 7, 1, 20 * tickRate, forced);
        net.add();
        net.add();
        SlotSkins skins{};
        skins[playerModelSlot] = "tung";
        net.clients[0]->set_skins(skins);
        net.run(settle);
        CHECK(net.clients[1]->remote_skins()[playerModelSlot] == (forced ? "" : "tung"));
        net.clients[0]->set_skins({});
        net.run(10);
        CHECK(net.clients[1]->remote_skins()[playerModelSlot].empty());
        net.clients[0]->set_skins(skins);
        net.run(10);
        CHECK(net.clients[1]->remote_skins()[playerModelSlot] == (forced ? "" : "tung"));
    }
}

TEST_CASE("Arena abilities require a supported nonempty allowlist and default off")
{
    ArenaConfig config;
    CHECK(config.agent_mask() == 0);
    config.abilities = true;
    CHECK_THROWS_AS((void)config.agent_mask(), std::invalid_argument);
    config.allowedAgents = {"unknown"};
    CHECK_THROWS_AS((void)config.agent_mask(), std::invalid_argument);
    config.allowedAgents = {"iso", "iso"};
    CHECK_THROWS_AS((void)config.agent_mask(), std::invalid_argument);
    ArenaNet net;
    net.add();
    net.add();
    net.run(settle);
    net.run(20, [](std::size_t) {
        av::sim::PlayerInput input;
        input.buttons = kitButtons;
        return input;
    });
    for (const auto& client : net.clients) {
        CHECK(client->kits().mask == 0);
        CHECK(client->select_agent(av::sim::AgentId::jett).empty());
        for (const auto& kit : client->kits().seats) CHECK_FALSE(kit.enabled);
    }
}

TEST_CASE("Arena abilities replicate selected kit to opponent and viewer and reset on pod change")
{
    using av::sim::AgentId;
    ArenaNet net(8, 0, 7, 1, 20 * tickRate, false, {"iso", "jett"});
    net.add();
    net.run(20);
    auto& player = *net.clients[0];
    REQUIRE(player.kits().mask == 34);
    CHECK(player.select_agent(AgentId::neon).empty());
    const auto request = player.select_agent(AgentId::jett);
    REQUIRE_FALSE(request.empty());
    net.rooms->receive(net.endpoints[0], request, net.now, 1000, net.send);
    net.add();
    net.run(settle);
    const auto viewer = net.add();
    net.run(20);
    net.choose(viewer, ArenaChoice::watch, player.id());
    net.run(10);
    REQUIRE(net.clients[viewer]->watching() == player.id());
    const auto seat = player.seat();
    net.run(16, [](std::size_t i) {
        av::sim::PlayerInput input;
        if (i != 1) input.buttons = 2u << 16;
        return input;
    });
    for (const auto& client : net.clients) {
        const auto& kits = client->kits();
        REQUIRE(kits.seats[seat].agent == AgentId::jett);
        CHECK(kits.seats[seat].updraftActive);
        CHECK(kits.buttons[seat] == 2);
        CHECK(kits.seats[1 - seat].agent == AgentId::iso);
        CHECK(kits.buttons[1 - seat] == 0);
    }
    const auto stale = player.select_agent(AgentId::iso);
    REQUIRE_FALSE(stale.empty());
    net.leave(1);
    net.run(10);
    net.rooms->receive(net.endpoints[0], stale, net.now, 1000, net.send);
    net.run(8);
    CHECK(player.kits().selected == AgentId::jett);
    CHECK_FALSE(player.kits().seats[player.seat()].updraftActive);
    CHECK(player.kits().buttons[player.seat()] == 0);
    player.reconnect(issue_token(net.secret, arenaRoomId, 1000 + maxTokenLifetime / 2));
    CHECK(player.kits().mask == 0);
    CHECK(player.kits().selected == AgentId::none);
}

TEST_CASE("Arena abilities use drill actions and lock selection through the fight")
{
    using av::sim::AgentId;
    for (auto id : {AgentId::neon, AgentId::iso, AgentId::chamber, AgentId::raze, AgentId::reyna}) {
        CAPTURE(static_cast<int>(id));
        ArenaNet net(8, 0, 7, 1, 20 * tickRate, false, {std::string(av::sim::agent_name(id)), "jett"});
        net.add();
        net.add();
        net.run(settle);
        auto& player = *net.clients[0];
        const auto request = player.select_agent(AgentId::jett);
        REQUIRE_FALSE(request.empty());
        net.rooms->receive(net.endpoints[0], request, net.now, 1000, net.send);
        net.run(20, [id](std::size_t i) {
            av::sim::PlayerInput input;
            if (!i) input.buttons = (id == AgentId::neon || id == AgentId::iso ? 4u : 2u) << 16;
            return input;
        });
        CHECK(player.kits().selected == AgentId::jett);
        const auto& view = net.clients[1]->kits().seats[player.seat()];
        REQUIRE(view.agent == id);
        if (id == AgentId::neon) CHECK(view.highGear);
        if (id == AgentId::iso) CHECK(view.isoShield);
        if (id == AgentId::chamber) {
            CHECK(view.chamberWeapon == "headhunter");
            CHECK(player.latest().duel->weapon == "headhunter");
        }
        if (id == AgentId::raze) CHECK(view.razeSatchelActive);
        if (id == AgentId::reyna) CHECK_FALSE(view.reynaHandsBusy);
    }
}

TEST_CASE("Arena refuses a 9th player")
{
    ArenaNet net;
    for (int i = 0; i < 9; ++i) net.add();
    net.run(settle);
    CHECK(net.rooms->arena_players() == 8);
    CHECK(net.clients[8]->status() != Client::Status::connected);
}

TEST_CASE("Arena honours a smaller capacity")
{
    ArenaNet net(3);
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    CHECK(net.rooms->arena_players() == 3);
}

TEST_CASE("Arena visibility: a client only sees its own and its opponent's id")
{
    ArenaNet net;
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 2);
    const auto opponents = net.opponents();
    net.run(120);
    for (std::size_t i = 0; i < net.clients.size(); ++i) {
        const auto& snapshot = net.clients[i]->latest();
        for (const auto& player : snapshot.players) {
            const bool own = player.id == net.clients[i]->id();
            const bool theirs = player.id == net.clients[opponents[i]]->id();
            CHECK((own || theirs));
        }
    }
}

TEST_CASE("Arena events from one pod never reach another pod")
{
    ArenaNet net(8, 0, 7, 20, 100000); // A long fight so the shots land inside it.
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 2);
    const auto opponents = net.opponents();
    // Pick one pod's shooter and make sure the other pod cannot hear it.
    const std::size_t shooter = 0;
    const std::size_t target = opponents[shooter];
    std::vector<std::size_t> others;
    for (std::size_t i = 0; i < net.clients.size(); ++i) {
        if (i != shooter && i != target) others.push_back(i);
    }
    for (auto& list : net.events) list.clear();
    // Wait through the freeze, then fire every tick.
    net.run(8 * tickRate, [&](std::size_t i) {
        av::sim::PlayerInput in;
        const auto duel = net.clients[i]->latest().duel;
        if (i == shooter && duel && duel->phase == DuelPhase::fight) in.shotCount = 1;
        return in;
    });
    const auto count = [&](std::size_t client) {
        return std::ranges::count_if(net.events[client], [](const RoomEvent& event) {
            return std::holds_alternative<ShotEvent>(event.payload)
                || std::holds_alternative<HitEvent>(event.payload)
                || std::holds_alternative<KillEvent>(event.payload)
                || std::holds_alternative<FoleyEvent>(event.payload);
        });
    };
    CHECK(count(shooter) > 0);
    CHECK(count(target) > 0);
    for (const auto other : others) {
        CHECK(count(other) == 0);
        const auto& snapshot = net.clients[other]->latest();
        for (const auto& player : snapshot.players) {
            CHECK(player.id != net.clients[shooter]->id());
            CHECK(player.id != net.clients[target]->id());
        }
    }
}

TEST_CASE("Arena survivor re-queues when the opponent leaves mid duel and pairs with a joiner")
{
    ArenaNet net;
    net.add();
    net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 1);
    net.leave(1);
    net.run(10);
    CHECK(net.duel_pods() == 0);
    CHECK(net.rooms->arena_players() == 1);
    CHECK(net.clients[0]->latest().arenaWaiting);
    const auto joiner = net.add();
    net.run(settle + arenaPairDelay);
    CHECK(net.duel_pods() == 1);
    CHECK(net.opponents()[0] == joiner);
    CHECK_FALSE(net.clients[0]->latest().arenaWaiting);
}

TEST_CASE("Arena pairs the orphan of a left duel with the next joiner")
{
    ArenaNet net;
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 2);
    const auto before = net.opponents();
    // Player 0 leaves; its old opponent and the other pod's players keep playing.
    const auto old = before[0];
    net.leave(0);
    net.run(10);
    CHECK(net.duel_pods() == 1);
    // The orphan waits alone until a newcomer arrives, then must pair with the newcomer.
    const auto joiner = net.add();
    net.run(settle + arenaPairDelay);
    CHECK(net.duel_pods() == 2);
    CHECK(net.opponents()[old] == joiner);
}

TEST_CASE("Arena rotates 3 players so the waiter gets the next duel")
{
    ArenaNet net(8, 0, 7, 1, 2);
    for (int i = 0; i < 3; ++i) net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 1);
    auto opponents = net.opponents();
    std::size_t waiter = 3;
    for (std::size_t i = 0; i < 3; ++i) {
        if (opponents[i] == net.clients.size()) waiter = i;
    }
    REQUIRE(waiter < 3);
    // Let the one scene finish. The pair re-queues and the waiter must play next.
    std::set<std::size_t> waiters{waiter};
    for (int round = 0; round < 6; ++round) {
        for (Tick t = 0; t < 40 * tickRate && net.duel_pods() == 1; ++t) {
            net.run(1);
            auto now = net.opponents();
            bool changed = false;
            for (std::size_t i = 0; i < 3; ++i) {
                if (now[i] == net.clients.size() && opponents[i] != net.clients.size()) changed = true;
            }
            if (changed) break;
        }
        net.run(settle);
        opponents = net.opponents();
        REQUIRE(opponents[waiter] != net.clients.size());
        for (std::size_t i = 0; i < 3; ++i) {
            if (opponents[i] == net.clients.size()) {
                waiters.insert(i);
                waiter = i;
            }
        }
    }
    CHECK(waiters.size() == 3);
}

TEST_CASE("Arena retries pairing after a busy map and a rejoin gets a fresh pod")
{
    ArenaNet net;
    net.add();
    net.add();
    net.run(arenaPairDelay - 10);
    net.busy = 2;
    net.run(3 * tickRate);
    net.run(settle);
    CHECK(net.duel_pods() == 1);

    const auto rejoined = net.rejoin_as_new(1);
    net.run(10);
    CHECK(net.duel_pods() == 0);
    net.run(settle + arenaPairDelay);
    CHECK(net.duel_pods() == 1);
    CHECK(net.opponents()[0] == rejoined);
}

TEST_CASE("Arena drops a silent peer and re-queues its opponent")
{
    ArenaNet net;
    net.add();
    net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 1);
    net.silence(1);
    net.run(peerTimeout + 2 * tickRate);
    CHECK(net.rooms->arena_players() == 1);
    CHECK(net.duel_pods() == 0);
    CHECK(net.clients[0]->latest().arenaWaiting);
}

TEST_CASE("Arena does not count toward the private room limit")
{
    ArenaNet net;
    net.add();
    net.run(10);
    CHECK(net.rooms->room_count() == 1);
    const auto pods = net.rooms->arena_pods();
    CHECK(pods.size() == 1);
    CHECK_FALSE(pods[0].duel);
}

TEST_CASE("Arena kit rejects early or stale packets and recovers after lost transition update")
{
    using av::sim::AgentId;
    ArenaNet net(8, 0, 7, 1, 20 * tickRate, false, {"iso", "jett"});
    net.rules->abilities.jett.unlimited = false;
    net.add();
    net.add();
    net.run(20);

    auto& player = *net.clients[0];
    const auto request = player.select_agent(AgentId::jett);
    REQUIRE_FALSE(request.empty());
    net.rooms->receive(net.endpoints[0], request, net.now, 1000, net.send);
    net.run(settle);
    REQUIRE(net.duel_pods() == 1);

    const auto seat = player.seat();
    REQUIRE(player.kits().seats[seat].agent == AgentId::jett);
    REQUIRE_FALSE(player.kits().seats[seat].updraftActive);
    const int initialCharges = player.kits().seats[seat].updraftCharges;
    REQUIRE(initialCharges > 0);

    struct OutboundPacket {
        UdpEndpoint to{};
        std::string bytes;
    };
    std::vector<OutboundPacket> captured;
    const SendPacket captureSend = [&](UdpEndpoint to, std::string_view bytes) {
        captured.push_back({to, std::string(bytes)});
    };

    const auto stepCapture = [&](std::uint32_t buttons0) {
        captured.clear();
        for (std::size_t i = 0; i < net.clients.size(); ++i) {
            if (!net.active[i]) continue;
            av::sim::PlayerInput input;
            if (i == 0) input.buttons = buttons0;
            const auto msg = net.clients[i]->step(net.now, input, {});
            if (!msg.empty()) net.rooms->receive(net.endpoints[i], msg, net.now, 1000, net.send);
        }
        (void)net.rooms->step(net.now, captureSend);
    };

    // Deliver arenaKit before its matching snapshot for 24 ticks: early kit updates must be rejected.
    for (Tick t = 0; t < 24; ++t, ++net.now) {
        stepCapture(2u << 16);
        std::vector<std::string> playerKits;
        std::vector<std::string> playerSnapshots;
        for (const auto& pkt : captured) {
            if (pkt.to != net.endpoints[0]) {
                net.send(pkt.to, pkt.bytes);
                continue;
            }
            Reader reader(pkt.bytes);
            const auto kind = read_kind(reader);
            if (kind == Kind::arenaKit) {
                playerKits.push_back(pkt.bytes);
            } else {
                playerSnapshots.push_back(pkt.bytes);
            }
        }
        REQUIRE(playerKits.size() == 1);
        for (const auto& kitPkt : playerKits) net.send(net.endpoints[0], kitPkt);
        CHECK_FALSE(player.kits().seats[seat].updraftActive);
        for (const auto& snapPkt : playerSnapshots) net.send(net.endpoints[0], snapPkt);
        for (std::size_t i = 0; i < net.clients.size(); ++i) {
            if (net.active[i]) (void)net.clients[i]->take_events(net.now);
        }
    }

    // One normal in-order tick applies the pending updraft state.
    std::string staleKitPacket;
    stepCapture(2u << 16);
    for (const auto& pkt : captured) {
        if (pkt.to == net.endpoints[0]) {
            Reader reader(pkt.bytes);
            if (read_kind(reader) == Kind::arenaKit) staleKitPacket = pkt.bytes;
        }
        net.send(pkt.to, pkt.bytes);
    }
    for (std::size_t i = 0; i < net.clients.size(); ++i) {
        if (net.active[i]) (void)net.clients[i]->take_events(net.now);
    }
    ++net.now;
    REQUIRE_FALSE(staleKitPacket.empty());
    REQUIRE(player.kits().seats[seat].updraftActive);
    REQUIRE(player.kits().seats[seat].updraftCharges == initialCharges - 1);

    // Dissolve the pod (generation transition) and drop player 0's arenaKit on that tick.
    net.leave(1);
    stepCapture(0);
    for (const auto& pkt : captured) {
        if (pkt.to == net.endpoints[0]) {
            Reader reader(pkt.bytes);
            if (read_kind(reader) == Kind::arenaKit) continue;
        }
        net.send(pkt.to, pkt.bytes);
    }
    for (std::size_t i = 0; i < net.clients.size(); ++i) {
        if (net.active[i]) (void)net.clients[i]->take_events(net.now);
    }
    ++net.now;
    CHECK(player.kits().mask != 0);
    CHECK(player.kits().selected == AgentId::jett);
    CHECK_FALSE(player.kits().seats[seat].enabled);
    CHECK(player.kits().seats[seat].agent == AgentId::none);
    CHECK(player.kits().buttons[seat] == 0);

    // Stale arenaKit from before the transition must be rejected while cleared.
    player.receive(staleKitPacket, net.now);
    CHECK_FALSE(player.kits().seats[seat].enabled);
    CHECK(player.kits().seats[seat].agent == AgentId::none);

    // Next in-order tick recovers the solo pod kit state at the new solo seat (seat 0).
    net.run(1);
    const auto soloSeat = player.seat();
    CHECK(player.kits().seats[soloSeat].enabled);
    CHECK(player.kits().seats[soloSeat].agent == AgentId::jett);
    CHECK_FALSE(player.kits().seats[soloSeat].updraftActive);
    CHECK(player.kits().seats[soloSeat].updraftCharges == initialCharges);

    // Stale arenaKit must still be rejected after recovery.
    player.receive(staleKitPacket, net.now);
    CHECK_FALSE(player.kits().seats[soloSeat].updraftActive);
    CHECK(player.kits().seats[soloSeat].updraftCharges == initialCharges);
}

namespace {

constexpr std::string_view kitTraceMagic = "AVKTRACE";
constexpr std::string_view kitTraceEndMagic = "AVKTEND1";
constexpr std::uint32_t kitTraceVersion = 1;
constexpr std::size_t maxKitTraceBytes = 256u * 1024u * 1024u;
constexpr std::uint32_t maxKitPayloadBytes = 4096u;

struct KitTraceWorkload {
    std::string scenario;
    bool abilitiesEnabled = false;
    std::vector<std::string> allowedAgents;
    std::size_t peers = 0;
    Tick warmupTicks = 0;
    Tick measureTicks = 0;
};

struct KitTraceFooter {
    std::uint64_t recordCount = 0;
    std::uint64_t clientInputPacketsTotal = 0;
    std::uint64_t abilityPulseTicks = 0;
    std::uint64_t kitTransitions = 0;
};

struct KitTraceData {
    KitTraceWorkload workload;
    std::vector<std::string> payloads;
    KitTraceFooter footer;
};

void write_len_prefixed_string(Writer& writer, std::string_view text)
{
    writer.put(static_cast<std::uint32_t>(text.size()));
    writer.data.append(text);
}

bool read_len_prefixed_string(Reader& reader, std::string& out, std::size_t maxLen)
{
    std::uint32_t len = 0;
    if (!reader.get(len) || len > maxLen || reader.rest.size() < len) return false;
    out.assign(reader.rest.substr(0, len));
    reader.rest.remove_prefix(len);
    return true;
}

ArenaKits normalize_client_kits_for_trace(const ArenaKits& source)
{
    ArenaKits copy = source;
    // Client::kits() timers come from decode_kits (ms / 1000.0). encode_kits truncates
    // (*value * 1000) to uint32_t, so nudge by 1 us on the copy to avoid IEEE-754
    // double truncation aliasing (e.g. 29/1000.0 * 1000 -> 28.999999999999996).
    for (auto& seat : copy.seats) {
        for (auto* timer : kit_timers(seat)) {
            *timer += 1e-6;
        }
    }
    return copy;
}

bool serialize_client_kits_payload(const ArenaKits& source, std::string& outBytes, std::string& error)
{
    ArenaKits copy = normalize_client_kits_for_trace(source);
    if (copy.mask == 0) {
        for (std::size_t s = 0; s < roomCapacity; ++s) {
            if (copy.seats[s].enabled || copy.seats[s].agent != av::sim::AgentId::none || copy.buttons[s] != 0) {
                error = "Non-zero seat state or buttons with mask == 0 at seat " + std::to_string(s);
                return false;
            }
        }
    }
    outBytes = encode_kits(copy);
    if (outBytes.empty() || outBytes.size() > maxKitPayloadBytes) {
        error = "Serialized arenaKit payload size out of bounds";
        return false;
    }
    ArenaKits roundTrip;
    Reader verifyReader(outBytes);
    if (!decode_kits(verifyReader, roundTrip)) {
        error = "Serialized arenaKit payload failed decode_kits round-trip";
        return false;
    }
    return true;
}

bool compare_client_kits_payload(const ArenaKits& candidate, std::string_view baselineBytes, std::string& reason)
{
    ArenaKits baseDecoded;
    Reader baseReader(baselineBytes);
    if (!decode_kits(baseReader, baseDecoded)) {
        reason = "Baseline trace payload failed decode_kits";
        return false;
    }

    std::string candBytes;
    if (!serialize_client_kits_payload(candidate, candBytes, reason)) {
        return false;
    }
    if (candBytes != baselineBytes) {
        const std::size_t common = std::min(candBytes.size(), baselineBytes.size());
        std::size_t offset = 0;
        while (offset < common && candBytes[offset] == baselineBytes[offset]) ++offset;
        reason = "Canonical serialized arenaKit bytes differ at byte " + std::to_string(offset)
            + " (candidate " + std::to_string(candBytes.size()) + " bytes vs baseline "
            + std::to_string(baselineBytes.size()) + " bytes)";
        return false;
    }
    return true;
}

std::string encode_kit_trace_bytes(const KitTraceWorkload& workload,
                                   const std::vector<std::string>& payloads,
                                   const KitTraceFooter& footer)
{
    Writer out;
    out.data.append(kitTraceMagic);
    out.put(kitTraceVersion);
    write_len_prefixed_string(out, workload.scenario);
    out.put<std::uint8_t>(workload.abilitiesEnabled ? 1 : 0);
    out.put(static_cast<std::uint32_t>(workload.allowedAgents.size()));
    for (const auto& agent : workload.allowedAgents) {
        write_len_prefixed_string(out, agent);
    }
    out.put(static_cast<std::uint64_t>(workload.peers));
    out.put(static_cast<std::uint64_t>(workload.warmupTicks));
    out.put(static_cast<std::uint64_t>(workload.measureTicks));
    out.put(static_cast<std::uint64_t>(roomCapacity));
    out.put(static_cast<std::uint64_t>(tickRate));

    for (Tick tick = 0; tick < workload.measureTicks; ++tick) {
        for (std::size_t peer = 0; peer < workload.peers; ++peer) {
            const std::size_t idx = static_cast<std::size_t>(tick) * workload.peers + peer;
            const auto& payload = payloads.at(idx);
            out.put(static_cast<std::uint64_t>(tick));
            out.put(static_cast<std::uint64_t>(peer));
            out.put(static_cast<std::uint32_t>(payload.size()));
            out.data.append(payload);
        }
    }

    out.data.append(kitTraceEndMagic);
    out.put(footer.recordCount);
    out.put(footer.clientInputPacketsTotal);
    out.put(footer.abilityPulseTicks);
    out.put(footer.kitTransitions);
    return out.data;
}

bool write_kit_trace_file(const std::filesystem::path& path,
                          const KitTraceWorkload& workload,
                          const std::vector<std::string>& payloads,
                          const KitTraceFooter& footer,
                          std::string& error)
{
    if (payloads.size() != workload.peers * static_cast<std::size_t>(workload.measureTicks)) {
        error = "Kit trace payload count does not match peers * measureTicks";
        return false;
    }
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = "Failed to create kit trace parent directory: " + ec.message();
            return false;
        }
    }
    const std::string encoded = encode_kit_trace_bytes(workload, payloads, footer);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        error = "Failed to open kit trace output file: " + path.string();
        return false;
    }
    file.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
    file.flush();
    if (!file.good()) {
        error = "Failed while writing kit trace output file: " + path.string();
        return false;
    }
    return true;
}

bool parse_kit_trace_bytes(std::string_view raw,
                           const KitTraceWorkload& expected,
                           KitTraceData& out,
                           std::string& error)
{
    Reader reader(raw);
    if (reader.rest.size() < kitTraceMagic.size()
        || reader.rest.substr(0, kitTraceMagic.size()) != kitTraceMagic) {
        error = "Invalid or missing kit trace header magic";
        return false;
    }
    reader.rest.remove_prefix(kitTraceMagic.size());

    std::uint32_t version = 0;
    if (!reader.get(version) || version != kitTraceVersion) {
        error = "Unsupported kit trace version";
        return false;
    }

    KitTraceWorkload actual;
    std::uint8_t abilitiesByte = 0;
    std::uint32_t agentCount = 0;
    std::uint64_t filePeers = 0;
    std::uint64_t fileWarmup = 0;
    std::uint64_t fileMeasure = 0;
    std::uint64_t fileRoomCapacity = 0;
    std::uint64_t fileTickRate = 0;
    if (!read_len_prefixed_string(reader, actual.scenario, 128)
        || !reader.get(abilitiesByte) || abilitiesByte > 1
        || !reader.get(agentCount) || agentCount > 32) {
        error = "Truncated or malformed kit trace header";
        return false;
    }
    actual.abilitiesEnabled = abilitiesByte != 0;
    actual.allowedAgents.resize(agentCount);
    for (std::uint32_t i = 0; i < agentCount; ++i) {
        if (!read_len_prefixed_string(reader, actual.allowedAgents[i], 64)) {
            error = "Truncated agent name in kit trace header";
            return false;
        }
    }
    if (!reader.get(filePeers) || !reader.get(fileWarmup) || !reader.get(fileMeasure)
        || !reader.get(fileRoomCapacity) || !reader.get(fileTickRate)) {
        error = "Truncated workload metadata in kit trace header";
        return false;
    }
    actual.peers = static_cast<std::size_t>(filePeers);
    actual.warmupTicks = static_cast<Tick>(fileWarmup);
    actual.measureTicks = static_cast<Tick>(fileMeasure);

    if (actual.scenario != expected.scenario
        || actual.abilitiesEnabled != expected.abilitiesEnabled
        || actual.allowedAgents != expected.allowedAgents
        || filePeers != expected.peers
        || fileWarmup != expected.warmupTicks
        || fileMeasure != expected.measureTicks
        || fileRoomCapacity != roomCapacity
        || fileTickRate != tickRate) {
        error = "Kit trace workload mismatch (scenario=" + actual.scenario
            + ", peers=" + std::to_string(filePeers)
            + ", warmup=" + std::to_string(fileWarmup)
            + ", measureTicks=" + std::to_string(fileMeasure) + ")";
        return false;
    }

    const std::size_t totalRecords = expected.peers * static_cast<std::size_t>(expected.measureTicks);
    out.workload = std::move(actual);
    out.payloads.clear();
    out.payloads.resize(totalRecords);

    for (Tick tick = 0; tick < expected.measureTicks; ++tick) {
        for (std::size_t peer = 0; peer < expected.peers; ++peer) {
            std::uint64_t recTick = 0;
            std::uint64_t recPeer = 0;
            std::uint32_t payloadSize = 0;
            if (!reader.get(recTick) || !reader.get(recPeer) || !reader.get(payloadSize)) {
                error = "Truncated kit trace record at tick=" + std::to_string(tick)
                    + " peer=" + std::to_string(peer);
                return false;
            }
            if (recTick != tick || recPeer != peer) {
                error = "Out-of-order or mismatched kit trace index (expected tick="
                    + std::to_string(tick) + " peer=" + std::to_string(peer)
                    + ", got tick=" + std::to_string(recTick)
                    + " peer=" + std::to_string(recPeer) + ")";
                return false;
            }
            if (payloadSize == 0 || payloadSize > maxKitPayloadBytes || reader.rest.size() < payloadSize) {
                error = "Invalid or truncated kit trace payload at tick=" + std::to_string(tick)
                    + " peer=" + std::to_string(peer);
                return false;
            }
            const std::size_t idx = static_cast<std::size_t>(tick) * expected.peers + peer;
            out.payloads[idx].assign(reader.rest.substr(0, payloadSize));
            reader.rest.remove_prefix(payloadSize);
        }
    }

    if (reader.rest.size() < kitTraceEndMagic.size()
        || reader.rest.substr(0, kitTraceEndMagic.size()) != kitTraceEndMagic) {
        error = "Missing kit trace footer magic (truncated or unclosed trace)";
        return false;
    }
    reader.rest.remove_prefix(kitTraceEndMagic.size());

    if (!reader.get(out.footer.recordCount)
        || !reader.get(out.footer.clientInputPacketsTotal)
        || !reader.get(out.footer.abilityPulseTicks)
        || !reader.get(out.footer.kitTransitions)) {
        error = "Truncated kit trace footer";
        return false;
    }
    if (out.footer.recordCount != totalRecords) {
        error = "Kit trace footer recordCount mismatch";
        return false;
    }
    if (!reader.rest.empty()) {
        error = "Unexpected trailing bytes after kit trace footer ("
            + std::to_string(reader.rest.size()) + " bytes)";
        return false;
    }
    return true;
}

bool load_kit_trace_file(const std::filesystem::path& path,
                         const KitTraceWorkload& expected,
                         KitTraceData& out,
                         std::string& error)
{
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        error = "Missing kit trace file: " + path.string();
        return false;
    }
    const auto fileSize = std::filesystem::file_size(path, ec);
    if (ec || fileSize == 0 || fileSize > maxKitTraceBytes) {
        error = "Invalid kit trace file size: " + path.string();
        return false;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        error = "Failed to open kit trace file: " + path.string();
        return false;
    }
    std::string buffer(static_cast<std::size_t>(fileSize), '\0');
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    if (!file || static_cast<std::size_t>(file.gcount()) != buffer.size()) {
        error = "Failed reading kit trace file: " + path.string();
        return false;
    }
    return parse_kit_trace_bytes(buffer, expected, out, error);
}

void run_arena_benchmark(std::string_view scenario, std::vector<std::string> agents)
{
    const auto readEnvInt = [](const char* name, std::size_t fallback,
                               std::size_t minimum, std::size_t maximum) {
        const char* raw = std::getenv(name);
        if (!raw || !*raw) return fallback;
        std::size_t parsed = 0;
        const std::string_view text(raw);
        const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
        CAPTURE(name);
        CAPTURE(text);
        REQUIRE(result.ec == std::errc{});
        REQUIRE(result.ptr == text.data() + text.size());
        REQUIRE(parsed >= minimum);
        REQUIRE(parsed <= maximum);
        return parsed;
    };

    enum class ArenaKitMode { baseline, suppressUnchanged };
    const auto readKitMode = []() -> ArenaKitMode {
        const char* raw = std::getenv("AIMVAL_ARENA_BENCH_KIT_MODE");
        if (!raw || !*raw) return ArenaKitMode::baseline;
        const std::string_view text(raw);
        if (text == "baseline") return ArenaKitMode::baseline;
        if (text == "suppress_unchanged") return ArenaKitMode::suppressUnchanged;
        CAPTURE(text);
        FAIL("Unknown AIMVAL_ARENA_BENCH_KIT_MODE (expected baseline or suppress_unchanged)");
        return ArenaKitMode::baseline;
    };

    const ArenaKitMode kitMode = readKitMode();
    const char* kitModeName = kitMode == ArenaKitMode::baseline ? "baseline" : "suppress_unchanged";
    const bool abilitiesEnabled = !agents.empty();
    const std::size_t peers = readEnvInt("AIMVAL_ARENA_BENCH_PEERS", maxArenaCapacity, 2, maxArenaCapacity);
    if (abilitiesEnabled) REQUIRE_MESSAGE(peers % 2 == 0, "Ability benchmark requires an even AIMVAL_ARENA_BENCH_PEERS count");
    REQUIRE(peers + 18 < arenaPairDelay);
    const Tick warmupTicks = readEnvInt("AIMVAL_ARENA_BENCH_WARMUP", 256, 1, 20 * tickRate);
    const Tick minMeasureTicks = abilitiesEnabled ? 32 : 1;
    const Tick measureTicks = readEnvInt("AIMVAL_ARENA_BENCH_TICKS", 1024, minMeasureTicks, 60 * tickRate);
    REQUIRE(measureTicks >= minMeasureTicks);
    const Tick roomLimit = std::max<Tick>(60 * tickRate, peers + 20 + warmupTicks + measureTicks + settle + 128);

    const char* traceOutEnv = std::getenv("AIMVAL_ARENA_BENCH_KIT_TRACE_OUT");
    const char* traceInEnv = std::getenv("AIMVAL_ARENA_BENCH_KIT_TRACE_IN");
    const std::string traceOutPath = (traceOutEnv && *traceOutEnv) ? traceOutEnv : "";
    const std::string traceInPath = (traceInEnv && *traceInEnv) ? traceInEnv : "";
    if (kitMode == ArenaKitMode::suppressUnchanged) {
        REQUIRE_MESSAGE(traceOutPath.empty(),
                        "AIMVAL_ARENA_BENCH_KIT_TRACE_OUT is only valid in baseline mode");
        REQUIRE_MESSAGE(!traceInPath.empty(),
                        "AIMVAL_ARENA_BENCH_KIT_TRACE_IN is required in suppress_unchanged mode");
    }
    if (!traceOutPath.empty() && !traceInPath.empty()) {
        std::error_code ecOut, ecIn;
        const auto canonOut = std::filesystem::weakly_canonical(traceOutPath, ecOut);
        const auto canonIn = std::filesystem::weakly_canonical(traceInPath, ecIn);
        REQUIRE_MESSAGE(!(!ecOut && !ecIn && canonOut == canonIn),
                        "AIMVAL_ARENA_BENCH_KIT_TRACE_OUT and AIMVAL_ARENA_BENCH_KIT_TRACE_IN must differ");
    }

    const KitTraceWorkload expectedWorkload{
        std::string(scenario), abilitiesEnabled, agents, peers, warmupTicks, measureTicks};
    KitTraceData expectedTrace;
    if (!traceInPath.empty()) {
        std::string loadError;
        const bool loaded = load_kit_trace_file(traceInPath, expectedWorkload, expectedTrace, loadError);
        CAPTURE(traceInPath);
        CAPTURE(loadError);
        REQUIRE_MESSAGE(loaded, loadError);
    }
    std::vector<std::string> recordedPayloads;
    if (!traceOutPath.empty()) {
        recordedPayloads.reserve(peers * static_cast<std::size_t>(measureTicks));
    }
    std::size_t traceComparedPeerTicks = 0;

    ArenaNet net(peers, 0, 7, 1, roomLimit, false, agents);
    // Stagger joins by 1 tick each so seat.since strictly increases before arenaPairDelay,
    // making arena_pair's stable_sort deterministic regardless of random_tag() pod map order.
    for (std::size_t i = 0; i < peers; ++i) {
        net.add();
        net.run(1);
    }
    net.run(20);
    REQUIRE(net.rooms->arena_players() == peers);
    REQUIRE(net.duel_pods() == 0);

    // Use stable join index i (0..peers-1) directly; Client::id() is server-assigned session_.
    if (abilitiesEnabled) {
        for (std::size_t i = 1; i < peers; i += 2) {
            REQUIRE(net.clients[i]->status() == Client::Status::connected);
            const auto request = net.clients[i]->select_agent(av::sim::AgentId::jett);
            REQUIRE_FALSE(request.empty());
            net.rooms->receive(net.endpoints[i], request, net.now, 1000, net.send);
        }
    }
    net.run(settle);
    REQUIRE(net.rooms->arena_players() == peers);
    REQUIRE(net.duel_pods() == peers / 2);

    const auto initialOpponents = net.opponents();
    for (std::size_t i = 0; i < peers; ++i) {
        const std::size_t opp = initialOpponents[i];
        CAPTURE(i);
        CAPTURE(opp);
        REQUIRE(opp < peers);
        REQUIRE(opp != i);
        REQUIRE(initialOpponents[opp] == i);
        REQUIRE(net.clients[i]->seat() != net.clients[opp]->seat());
    }

    const auto activeInput = [&](Tick tick, std::size_t peer, std::uint32_t abilityButtons) {
        av::sim::PlayerInput input;
        input.moveAxes = {0, ((tick / 32 + peer) & 1u) ? std::int8_t{127} : std::int8_t{-127}};
        input.yaw = static_cast<std::uint16_t>(16384u + ((tick + peer * 7u) & 63u) * 64u);
        input.shotCount = ((tick + peer) % 32 == 0) ? 1 : 0;
        input.buttons = abilityButtons;
        return input;
    };

    net.run(warmupTicks, [&](std::size_t i) { return activeInput(net.now, i, 0); });
    REQUIRE(net.rooms->arena_players() == peers);
    REQUIRE(net.duel_pods() == peers / 2);

    std::size_t totalPackets = 0;
    std::size_t totalBytes = 0;
    std::size_t arenaKitPackets = 0;
    std::size_t arenaKitBytes = 0;
    std::size_t arenaKitFirstPackets = 0;
    std::size_t arenaKitFirstBytes = 0;
    std::size_t arenaKitDuplicatePackets = 0;
    std::size_t arenaKitDuplicateBytes = 0;
    std::size_t arenaKitNonTransitionDuplicatePackets = 0;
    std::size_t arenaKitNonTransitionDuplicateBytes = 0;
    std::size_t arenaKitTransitionResendPackets = 0;
    std::size_t arenaKitTransitionResendBytes = 0;
    std::size_t arenaKitChangedPackets = 0;
    std::size_t arenaKitChangedBytes = 0;
    std::size_t kitTransitions = 0;
    std::size_t abilityPulseTicks = 0;
    std::size_t snapshotPackets = 0;
    std::size_t snapshotBytes = 0;
    std::size_t rosterPackets = 0;
    std::size_t rosterBytes = 0;
    std::size_t otherPackets = 0;
    std::size_t otherBytes = 0;

    std::vector<std::string> lastKitBody(peers);
    std::vector<bool> hasLastKitBody(peers, false);
    std::vector<std::size_t> peerKitPackets(peers, 0);
    std::vector<std::size_t> peerKitPacketsThisTick(peers, 0);
    std::vector<std::string> kitBodyThisTick(peers);
    std::vector<std::size_t> kitBytesThisTick(peers, 0);

    struct PeerSnapshotState {
        std::uint32_t generation = 0;
        bool hasDuel = false;
        std::uint32_t round = 0;
        std::uint64_t watching = 0;
    };
    std::vector<PeerSnapshotState> prevSnap(peers);
    for (std::size_t i = 0; i < peers; ++i) {
        const auto& snap = net.clients[i]->latest();
        prevSnap[i] = {snap.generation, snap.duel.has_value(),
                       snap.duel ? snap.duel->round : 0, net.clients[i]->watching()};
    }

    struct AbilityTransitionTracker {
        bool sawUpdraftOrChargeChange = false;
        bool sawIsoStateOrChargeChange = false;
        bool baseUpdraftActive = false;
        int baseUpdraftCharges = 0;
        bool baseIsoFocused = false;
        bool baseIsoShield = false;
        int baseIsoCharges = 0;
    };
    std::vector<AbilityTransitionTracker> abilityTrackers(peers);
    if (abilitiesEnabled) {
        for (std::size_t i = 0; i < peers; ++i) {
            const auto seat = net.clients[i]->seat();
            const auto& view = net.clients[i]->kits().seats[seat];
            abilityTrackers[i].baseUpdraftActive = view.updraftActive;
            abilityTrackers[i].baseUpdraftCharges = view.updraftCharges;
            abilityTrackers[i].baseIsoFocused = view.isoFocused;
            abilityTrackers[i].baseIsoShield = view.isoShield;
            abilityTrackers[i].baseIsoCharges = view.isoCharges;
        }
    }

    struct CapturedPacket {
        UdpEndpoint to{};
        std::size_t offset = 0;
        std::size_t size = 0;
    };
    std::vector<CapturedPacket> queuedPackets;
    std::string queuedBytes;
    queuedPackets.reserve(peers * 4);
    queuedBytes.reserve(peers * 1024);

    // Capture owned packet bytes into reusable storage during the timed Rooms::step call.
    // This leaves only a contiguous memcpy + metadata push inside the timer, while packet
    // classification, payload body comparison, endpoint lookup, per-peer reconciliation,
    // ability state transition tracking, and Client::receive run after the timer stops.
    const auto originalSend = net.send;
    const SendPacket captureSend = [&](UdpEndpoint to, std::string_view bytes) {
        const std::size_t offset = queuedBytes.size();
        queuedBytes.append(bytes);
        queuedPackets.push_back({to, offset, bytes.size()});
    };

    std::vector<double> stepUs;
    stepUs.reserve(measureTicks);
    std::vector<std::size_t> clientInputPackets(peers, 0);
    std::size_t missesOverBudget = 0;
    constexpr std::int64_t budgetNs = 7'812'500; // 1000 ms / 128 Hz
    constexpr std::size_t emptyKitBodySize = 3;

    for (Tick done = 0; done < measureTicks; ++done, ++net.now) {
        bool pulsedThisTick = false;
        for (std::size_t i = 0; i < peers; ++i) {
            REQUIRE(net.active[i]);
            REQUIRE(net.clients[i]->status() == Client::Status::connected);
            std::uint32_t abilityButtons = 0;
            if (abilitiesEnabled && (done % 64) == 1) {
                abilityButtons = ((i % 2 == 1) ? 2u : 4u) << 16;
                pulsedThisTick = true;
            }
            const auto message = net.clients[i]->step(
                net.now, activeInput(net.now, i, abilityButtons), {});
            if (!message.empty()) {
                ++clientInputPackets[i];
                net.rooms->receive(net.endpoints[i], message, net.now, 1000, originalSend);
            }
        }
        if (pulsedThisTick) ++abilityPulseTicks;

        queuedPackets.clear();
        queuedBytes.clear();

        const auto started = std::chrono::steady_clock::now();
        (void)net.rooms->step(net.now, captureSend);
        const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count();

        if (elapsedNs > budgetNs) ++missesOverBudget;
        stepUs.push_back(static_cast<double>(elapsedNs) / 1000.0);

        std::fill(peerKitPacketsThisTick.begin(), peerKitPacketsThisTick.end(), 0);
        for (const auto& packet : queuedPackets) {
            const std::string_view bytes(queuedBytes.data() + packet.offset, packet.size);
            ++totalPackets;
            totalBytes += bytes.size();
            Reader reader(bytes);
            const auto kind = read_kind(reader);
            std::size_t kitRecipient = peers;
            if (kind == Kind::arenaKit) {
                ++arenaKitPackets;
                arenaKitBytes += bytes.size();

                Header header{};
                REQUIRE(bytes.size() >= sealedOverhead);
                REQUIRE(reader.get(header.session));
                REQUIRE(reader.get(header.sequence));
                REQUIRE(reader.get(header.ack));
                REQUIRE(reader.rest.size() >= sizeof(Tag));
                const std::string_view body = reader.rest.substr(
                    0, reader.rest.size() - sizeof(Tag));
                REQUIRE(body.size() == bytes.size() - sealedOverhead);
                if (abilitiesEnabled) {
                    REQUIRE(body.size() > emptyKitBodySize);
                } else {
                    REQUIRE(body.size() == emptyKitBodySize);
                }

                for (std::size_t i = 0; i < peers; ++i) {
                    if (net.endpoints[i] == packet.to) {
                        kitRecipient = i;
                        break;
                    }
                }
                REQUIRE(kitRecipient < peers);
                REQUIRE(peerKitPacketsThisTick[kitRecipient] == 0);
                ++peerKitPackets[kitRecipient];
                ++peerKitPacketsThisTick[kitRecipient];
                kitBodyThisTick[kitRecipient].assign(body);
                kitBytesThisTick[kitRecipient] = bytes.size();
            } else if (kind == Kind::snapshot || kind == Kind::arenaView) {
                ++snapshotPackets;
                snapshotBytes += bytes.size();
            } else if (kind == Kind::arenaRoster) {
                ++rosterPackets;
                rosterBytes += bytes.size();
            } else {
                ++otherPackets;
                otherBytes += bytes.size();
            }
            originalSend(packet.to, bytes);
        }
        const auto currentOpponents = net.opponents();
        for (std::size_t i = 0; i < peers; ++i) {
            CAPTURE(done);
            CAPTURE(i);
            if (kitMode == ArenaKitMode::baseline) {
                REQUIRE(peerKitPacketsThisTick[i] == 1);
            } else {
                REQUIRE(peerKitPacketsThisTick[i] <= 1);
            }

            const auto& snap = net.clients[i]->latest();
            const std::uint64_t nowWatching = net.clients[i]->watching();
            const bool transitionThisTick =
                nowWatching != prevSnap[i].watching
                || snap.generation != prevSnap[i].generation
                || (snap.duel.has_value()
                    && (!prevSnap[i].hasDuel || snap.duel->round != prevSnap[i].round));
            prevSnap[i] = {snap.generation, snap.duel.has_value(),
                           snap.duel ? snap.duel->round : 0, nowWatching};
            if (transitionThisTick) ++kitTransitions;

            if (peerKitPacketsThisTick[i] == 1) {
                const std::string_view body = kitBodyThisTick[i];
                const std::size_t pktBytes = kitBytesThisTick[i];
                if (!hasLastKitBody[i]) {
                    ++arenaKitFirstPackets;
                    arenaKitFirstBytes += pktBytes;
                    hasLastKitBody[i] = true;
                    lastKitBody[i] = kitBodyThisTick[i];
                } else if (body == lastKitBody[i]) {
                    ++arenaKitDuplicatePackets;
                    arenaKitDuplicateBytes += pktBytes;
                    if (transitionThisTick) {
                        ++arenaKitTransitionResendPackets;
                        arenaKitTransitionResendBytes += pktBytes;
                    } else {
                        ++arenaKitNonTransitionDuplicatePackets;
                        arenaKitNonTransitionDuplicateBytes += pktBytes;
                        if (kitMode == ArenaKitMode::suppressUnchanged) {
                            REQUIRE(arenaKitNonTransitionDuplicatePackets == 0);
                        }
                    }
                } else {
                    ++arenaKitChangedPackets;
                    arenaKitChangedBytes += pktBytes;
                    lastKitBody[i] = kitBodyThisTick[i];
                }
            }

            const auto& kits = net.clients[i]->kits();
            const auto seat = net.clients[i]->seat();
            REQUIRE(seat < roomCapacity);
            if (abilitiesEnabled) {
                const auto expectedAgent = (i % 2 == 1) ? av::sim::AgentId::jett : av::sim::AgentId::iso;
                REQUIRE(kits.mask != 0);
                REQUIRE(kits.selected == expectedAgent);
                REQUIRE(kits.seats[seat].enabled);
                REQUIRE(kits.seats[seat].agent == expectedAgent);
                if (snap.duel.has_value()) {
                    const std::size_t oppSeat = 1 - seat;
                    const std::uint64_t oppSession = snap.players[oppSeat].id;
                    REQUIRE(oppSession != 0);
                    const std::size_t opp = net.index_of(oppSession);
                    REQUIRE(opp < peers);
                    REQUIRE(opp != i);
                    REQUIRE(currentOpponents[i] == opp);
                    const auto expectedOpponent = (opp % 2 == 1) ? av::sim::AgentId::jett : av::sim::AgentId::iso;
                    REQUIRE(kits.seats[oppSeat].enabled);
                    REQUIRE(kits.seats[oppSeat].agent == expectedOpponent);
                }
                const auto& view = kits.seats[seat];
                auto& tracker = abilityTrackers[i];
                if (view.updraftActive != tracker.baseUpdraftActive
                    || view.updraftCharges != tracker.baseUpdraftCharges) {
                    tracker.sawUpdraftOrChargeChange = true;
                }
                if (view.isoFocused != tracker.baseIsoFocused
                    || view.isoShield != tracker.baseIsoShield
                    || view.isoCharges != tracker.baseIsoCharges) {
                    tracker.sawIsoStateOrChargeChange = true;
                }
            } else {
                REQUIRE(kits.mask == 0);
                REQUIRE(kits.selected == av::sim::AgentId::none);
                REQUIRE_FALSE(kits.seats[seat].enabled);
                REQUIRE(kits.seats[seat].agent == av::sim::AgentId::none);
                REQUIRE(kits.buttons[seat] == 0);
            }

            if (!traceOutPath.empty()) {
                std::string payload;
                std::string serError;
                const bool serialized = serialize_client_kits_payload(kits, payload, serError);
                CAPTURE(serError);
                REQUIRE_MESSAGE(serialized, serError);
                recordedPayloads.push_back(std::move(payload));
            }
            if (!traceInPath.empty()) {
                const std::size_t traceIdx = static_cast<std::size_t>(done) * peers + i;
                REQUIRE(traceIdx < expectedTrace.payloads.size());
                std::string mismatchReason;
                const bool matched = compare_client_kits_payload(
                    kits, expectedTrace.payloads[traceIdx], mismatchReason);
                CAPTURE(mismatchReason);
                REQUIRE_MESSAGE(matched, mismatchReason);
                ++traceComparedPeerTicks;
            }
        }

        for (std::size_t i = 0; i < net.clients.size(); ++i) {
            if (!net.active[i]) continue;
            for (auto& event : net.clients[i]->take_events(net.now)) {
                net.events[i].push_back(std::move(event));
            }
        }

        REQUIRE(net.rooms->arena_players() == peers);
        REQUIRE(net.duel_pods() == peers / 2);
    }

    REQUIRE(stepUs.size() == measureTicks);
    REQUIRE(totalPackets > 0);
    REQUIRE(totalBytes > 0);
    REQUIRE(totalPackets == arenaKitPackets + snapshotPackets + rosterPackets + otherPackets);
    REQUIRE(totalBytes == arenaKitBytes + snapshotBytes + rosterBytes + otherBytes);
    REQUIRE(arenaKitPackets == arenaKitFirstPackets + arenaKitDuplicatePackets + arenaKitChangedPackets);
    REQUIRE(arenaKitBytes == arenaKitFirstBytes + arenaKitDuplicateBytes + arenaKitChangedBytes);
    REQUIRE(arenaKitDuplicatePackets == arenaKitNonTransitionDuplicatePackets + arenaKitTransitionResendPackets);
    REQUIRE(arenaKitDuplicateBytes == arenaKitNonTransitionDuplicateBytes + arenaKitTransitionResendBytes);
    if (kitMode == ArenaKitMode::baseline) {
        REQUIRE(arenaKitFirstPackets == peers);
        REQUIRE(arenaKitPackets == peers * measureTicks);
        for (std::size_t i = 0; i < peers; ++i) {
            CAPTURE(i);
            REQUIRE(peerKitPackets[i] == measureTicks);
        }
    } else {
        REQUIRE(arenaKitFirstPackets <= peers);
        REQUIRE(arenaKitPackets <= peers * measureTicks);
        REQUIRE(arenaKitNonTransitionDuplicatePackets == 0);
        for (std::size_t i = 0; i < peers; ++i) {
            CAPTURE(i);
            REQUIRE(peerKitPackets[i] <= measureTicks);
        }
    }
    if (abilitiesEnabled) {
        REQUIRE(arenaKitChangedPackets > 0);
        for (std::size_t i = 0; i < peers; ++i) {
            CAPTURE(i);
            if (i % 2 == 1) {
                REQUIRE(abilityTrackers[i].sawUpdraftOrChargeChange);
            } else {
                REQUIRE(abilityTrackers[i].sawIsoStateOrChargeChange);
            }
        }
    } else {
        REQUIRE(arenaKitChangedPackets == 0);
        if (kitMode == ArenaKitMode::baseline) {
            REQUIRE(arenaKitDuplicatePackets == arenaKitPackets - arenaKitFirstPackets);
        }
    }

    std::size_t duelPeers = 0;
    for (std::size_t i = 0; i < peers; ++i) {
        REQUIRE(net.clients[i]->status() == Client::Status::connected);
        REQUIRE(clientInputPackets[i] > 0);
        if (net.clients[i]->latest().duel.has_value()) ++duelPeers;
        if (abilitiesEnabled) {
            const auto& kits = net.clients[i]->kits();
            const auto seat = net.clients[i]->seat();
            REQUIRE(kits.mask != 0);
            REQUIRE(kits.seats[seat].enabled);
            REQUIRE(kits.seats[seat].agent != av::sim::AgentId::none);
        } else {
            REQUIRE(net.clients[i]->kits().mask == 0);
        }
    }
    REQUIRE(duelPeers == 2 * (peers / 2));

    std::sort(stepUs.begin(), stepUs.end());
    const auto percentile = [&](double p) {
        if (stepUs.empty()) return 0.0;
        const auto idx = static_cast<std::size_t>(
            std::clamp(p * static_cast<double>(stepUs.size() - 1), 0.0,
                       static_cast<double>(stepUs.size() - 1)));
        return stepUs[idx];
    };
    const double meanUs = std::accumulate(stepUs.begin(), stepUs.end(), 0.0)
        / static_cast<double>(stepUs.size());
    const double tickCount = static_cast<double>(measureTicks);
    const double peerCount = static_cast<double>(peers);
    const double denomPeerTicks = tickCount * peerCount;
    const std::size_t arenaKitConsecutivePayloadRuns = arenaKitFirstPackets + arenaKitChangedPackets;
    const std::size_t clientInputPacketsTotal = std::accumulate(
        clientInputPackets.begin(), clientInputPackets.end(), std::size_t{0});

    if (!traceInPath.empty()) {
        REQUIRE(traceComparedPeerTicks == peers * static_cast<std::size_t>(measureTicks));
        REQUIRE(expectedTrace.footer.recordCount == traceComparedPeerTicks);
        REQUIRE(expectedTrace.footer.clientInputPacketsTotal == clientInputPacketsTotal);
        REQUIRE(expectedTrace.footer.abilityPulseTicks == abilityPulseTicks);
        REQUIRE(expectedTrace.footer.kitTransitions == kitTransitions);
    }
    if (!traceOutPath.empty()) {
        const KitTraceFooter footer{
            static_cast<std::uint64_t>(recordedPayloads.size()),
            static_cast<std::uint64_t>(clientInputPacketsTotal),
            static_cast<std::uint64_t>(abilityPulseTicks),
            static_cast<std::uint64_t>(kitTransitions),
        };
        std::string writeError;
        const bool written = write_kit_trace_file(
            traceOutPath, expectedWorkload, recordedPayloads, footer, writeError);
        CAPTURE(traceOutPath);
        CAPTURE(writeError);
        REQUIRE_MESSAGE(written, writeError);
    }
    const std::size_t expectedBaselineKitPackets = peers * measureTicks;
    const std::size_t arenaKitSuppressedPeerTicks =
        expectedBaselineKitPackets >= arenaKitPackets
        ? expectedBaselineKitPackets - arenaKitPackets
        : 0;
    const double arenaKitDupPacketSharePct = arenaKitPackets > 0
        ? 100.0 * static_cast<double>(arenaKitDuplicatePackets) / static_cast<double>(arenaKitPackets)
        : 0.0;
    const double arenaKitDupByteSharePct = arenaKitBytes > 0
        ? 100.0 * static_cast<double>(arenaKitDuplicateBytes) / static_cast<double>(arenaKitBytes)
        : 0.0;

    const nlohmann::json report{
        {"scenario", scenario},
        {"kitMode", kitModeName},
        {"abilitiesEnabled", abilitiesEnabled},
        {"allowedAgents", agents},
        {"scope", "synthetic_room_step_only"},
        {"note", "Measures in-memory Rooms::step and packet sealing plus reusable buffer capture copy only; excludes packet classification, payload body comparison, endpoint lookup, per-peer reconciliation, ability state transition tracking, Client::receive, UDP socket I/O, TickScheduler sleep/spin, console, admin, mapPoll, and OS network stack."},
        {"residualOverhead", "Timed region includes copying sealed outbound packet bytes into a pre-reserved reusable std::string and metadata std::vector<CapturedPacket>."},
        {"trafficScope", "Server-to-client outbound packets emitted by Rooms::step during measuredTicks only; excludes client-to-server inputs, rooms->receive replies, and warmupTicks."},
#ifdef NDEBUG
        {"configuration", "Release"},
#else
        {"configuration", "Debug"},
#endif
        {"peers", peers},
        {"participatingPeers", peers},
        {"activePods", net.duel_pods()},
        {"warmupTicks", warmupTicks},
        {"measuredTicks", measureTicks},
        {"workload", {
            {"peers", peers},
            {"participatingPeers", peers},
            {"activePods", net.duel_pods()},
            {"warmupTicks", warmupTicks},
            {"measuredTicks", measureTicks},
            {"clientInputPacketsTotal", clientInputPacketsTotal},
            {"abilityPulseTicks", abilityPulseTicks},
            {"kitTransitions", kitTransitions},
        }},
        {"kitTrace", {
            {"recorded", !traceOutPath.empty()},
            {"verified", !traceInPath.empty()},
            {"comparedPeerTicks", traceComparedPeerTicks},
        }},
        {"tickBudgetMs", 7.8125},
        {"stepWallUs", {
            {"mean", meanUs},
            {"p50", percentile(0.50)},
            {"p95", percentile(0.95)},
            {"p99", percentile(0.99)},
            {"max", stepUs.back()},
        }},
        {"missesOver7_8125ms", missesOverBudget},
        {"missRatePct", 100.0 * static_cast<double>(missesOverBudget) / tickCount},
        {"traffic", {
            {"totalPackets", totalPackets},
            {"totalBytes", totalBytes},
            {"arenaKitPackets", arenaKitPackets},
            {"arenaKitBytes", arenaKitBytes},
            {"arenaKitFirstPackets", arenaKitFirstPackets},
            {"arenaKitFirstBytes", arenaKitFirstBytes},
            {"arenaKitDuplicatePackets", arenaKitDuplicatePackets},
            {"arenaKitDuplicateBytes", arenaKitDuplicateBytes},
            {"arenaKitNonTransitionDuplicatePackets", arenaKitNonTransitionDuplicatePackets},
            {"arenaKitNonTransitionDuplicateBytes", arenaKitNonTransitionDuplicateBytes},
            {"arenaKitTransitionResendPackets", arenaKitTransitionResendPackets},
            {"arenaKitTransitionResendBytes", arenaKitTransitionResendBytes},
            {"arenaKitChangedPackets", arenaKitChangedPackets},
            {"arenaKitChangedBytes", arenaKitChangedBytes},
            {"arenaKitConsecutivePayloadRuns", arenaKitConsecutivePayloadRuns},
            {"arenaKitSuppressedPeerTicks", arenaKitSuppressedPeerTicks},
            {"arenaKitSuppressionRatePct", 100.0 * static_cast<double>(arenaKitSuppressedPeerTicks) / denomPeerTicks},
            {"snapshotPackets", snapshotPackets},
            {"snapshotBytes", snapshotBytes},
            {"arenaRosterPackets", rosterPackets},
            {"arenaRosterBytes", rosterBytes},
            {"otherPackets", otherPackets},
            {"otherBytes", otherBytes},
            {"arenaKitPacketSharePct", 100.0 * static_cast<double>(arenaKitPackets) / static_cast<double>(totalPackets)},
            {"arenaKitByteSharePct", 100.0 * static_cast<double>(arenaKitBytes) / static_cast<double>(totalBytes)},
            {"arenaKitDuplicatePacketSharePct", arenaKitDupPacketSharePct},
            {"arenaKitDuplicateByteSharePct", arenaKitDupByteSharePct},
            {"arenaKitDuplicateOfTotalPacketSharePct", 100.0 * static_cast<double>(arenaKitDuplicatePackets) / static_cast<double>(totalPackets)},
            {"arenaKitDuplicateOfTotalByteSharePct", 100.0 * static_cast<double>(arenaKitDuplicateBytes) / static_cast<double>(totalBytes)},
            {"arenaKitPacketsPerPeerPerTick", static_cast<double>(arenaKitPackets) / denomPeerTicks},
            {"arenaKitBytesPerPeerPerTick", static_cast<double>(arenaKitBytes) / denomPeerTicks},
            {"totalBytesPerPeerPerTick", static_cast<double>(totalBytes) / denomPeerTicks},
            {"arenaKitBytesPerSecAt128Hz", static_cast<double>(arenaKitBytes) * static_cast<double>(tickRate) / tickCount},
            {"totalBytesPerSecAt128Hz", static_cast<double>(totalBytes) * static_cast<double>(tickRate) / tickCount},
        }},
    };

    std::cout << report.dump(2) << std::endl;
    if (const char* outPath = std::getenv("AIMVAL_ARENA_BENCH_OUT"); outPath && *outPath) {
        const std::filesystem::path target(outPath);
        if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path());
        std::ofstream file(target, std::ios::binary);
        file << report.dump(2) << '\n';
        file.flush();
        REQUIRE(file.good());
    }
}

} // namespace

TEST_CASE("Arena populated room benchmark" * doctest::skip())
{
    run_arena_benchmark("static_empty", {});
}

TEST_CASE("Arena populated room ability benchmark" * doctest::skip())
{
    run_arena_benchmark("active_abilities", {"iso", "jett"});
}

TEST_CASE("Arena kit trace comparison detects stale changed update and invalid traces")
{
    const std::size_t peers = 2;
    const Tick warmupTicks = 16;
    const Tick measureTicks = 16;
    const std::vector<std::string> agents{"iso", "jett"};

    ArenaNet net(peers, 0, 7, 1, 20 * tickRate, false, agents);
    for (std::size_t i = 0; i < peers; ++i) net.add();
    net.run(20);
    for (std::size_t i = 1; i < peers; i += 2) {
        const auto request = net.clients[i]->select_agent(av::sim::AgentId::jett);
        REQUIRE_FALSE(request.empty());
        net.rooms->receive(net.endpoints[i], request, net.now, 1000, net.send);
    }
    net.run(settle);
    REQUIRE(net.duel_pods() == 1);

    const auto inputFor = [&](Tick tick, std::size_t peer, std::uint32_t abilityButtons) {
        av::sim::PlayerInput input;
        input.moveAxes = {0, ((tick / 32 + peer) & 1u) ? std::int8_t{127} : std::int8_t{-127}};
        input.yaw = static_cast<std::uint16_t>(16384u + ((tick + peer * 7u) & 63u) * 64u);
        input.buttons = abilityButtons;
        return input;
    };
    net.run(warmupTicks, [&](std::size_t i) { return inputFor(net.now, i, 0); });

    const KitTraceWorkload workload{"active_abilities", true, agents, peers, warmupTicks, measureTicks};
    std::vector<std::string> payloads;
    payloads.reserve(peers * static_cast<std::size_t>(measureTicks));
    std::vector<ArenaKits> prevKits(peers);
    std::size_t abilityChangeTick = measureTicks;
    std::size_t abilityChangePeer = peers;

    for (Tick done = 0; done < measureTicks; ++done, ++net.now) {
        for (std::size_t i = 0; i < peers; ++i) {
            const std::uint32_t abilityButtons = (done == 1) ? (((i % 2 == 1) ? 2u : 4u) << 16) : 0u;
            const auto msg = net.clients[i]->step(net.now, inputFor(net.now, i, abilityButtons), {});
            if (!msg.empty()) net.rooms->receive(net.endpoints[i], msg, net.now, 1000, net.send);
        }
        (void)net.rooms->step(net.now, net.send);
        for (std::size_t i = 0; i < peers; ++i) {
            (void)net.clients[i]->take_events(net.now);
            std::string payload;
            std::string err;
            REQUIRE_MESSAGE(serialize_client_kits_payload(net.clients[i]->kits(), payload, err), err);
            if (done > 0 && abilityChangeTick == measureTicks) {
                std::string changeReason;
                if (!compare_client_kits_payload(prevKits[i], payload, changeReason)) {
                    abilityChangeTick = static_cast<std::size_t>(done);
                    abilityChangePeer = i;
                }
            }
            prevKits[i] = net.clients[i]->kits();
            payloads.push_back(std::move(payload));
        }
    }

    REQUIRE(abilityChangeTick < measureTicks);
    REQUIRE(abilityChangePeer < peers);

    // Positive control: trace round-trip and exact comparison against live kits.
    const KitTraceFooter footer{payloads.size(), peers * measureTicks, 1, 0};
    const std::string traceBytes = encode_kit_trace_bytes(workload, payloads, footer);
    KitTraceData parsed;
    std::string parseError;
    REQUIRE_MESSAGE(parse_kit_trace_bytes(traceBytes, workload, parsed, parseError), parseError);
    REQUIRE(parsed.payloads.size() == payloads.size());

    // Negative control 1: stale kits from the tick before a changed ability update must fail.
    {
        const std::size_t prevIdx = (abilityChangeTick - 1) * peers + abilityChangePeer;
        const std::size_t changedIdx = abilityChangeTick * peers + abilityChangePeer;
        ArenaKits staleKits;
        Reader prevReader(parsed.payloads[prevIdx]);
        REQUIRE(decode_kits(prevReader, staleKits));
        std::string mismatchReason;
        CHECK_FALSE(compare_client_kits_payload(staleKits, parsed.payloads[changedIdx], mismatchReason));
        CHECK_FALSE(mismatchReason.empty());
    }

    // Negative control 2: timer quantization preserves 29ms vs 28ms without aliasing.
    {
        ArenaKits baseKits = net.clients[0]->kits();
        const auto seat = net.clients[0]->seat();
        baseKits.seats[seat].isoFocusSeconds = 29.0 / 1000.0;
        std::string basePayload;
        std::string err;
        REQUIRE_MESSAGE(serialize_client_kits_payload(baseKits, basePayload, err), err);

        ArenaKits sameTimer = baseKits;
        sameTimer.seats[seat].isoFocusSeconds = 29.0 / 1000.0;
        std::string okReason;
        CHECK_MESSAGE(compare_client_kits_payload(sameTimer, basePayload, okReason), okReason);

        ArenaKits offByOneMs = baseKits;
        offByOneMs.seats[seat].isoFocusSeconds = 28.0 / 1000.0;
        std::string diffReason;
        CHECK_FALSE(compare_client_kits_payload(offByOneMs, basePayload, diffReason));
        CHECK(diffReason.find("bytes differ") != std::string::npos);
    }

    // Negative control 3: missing, truncated, trailing-byte, and workload-mismatched traces fail.
    {
        KitTraceData bad;
        std::string err;
        CHECK_FALSE(load_kit_trace_file(
            std::filesystem::temp_directory_path() / "aimval_missing_kit_trace.bin",
            workload, bad, err));
        CHECK_FALSE(parse_kit_trace_bytes(
            std::string_view(traceBytes).substr(0, traceBytes.size() / 2), workload, bad, err));
        std::string withTrailing = traceBytes + "X";
        CHECK_FALSE(parse_kit_trace_bytes(withTrailing, workload, bad, err));

        KitTraceWorkload wrongPeers = workload;
        wrongPeers.peers = 4;
        CHECK_FALSE(parse_kit_trace_bytes(traceBytes, wrongPeers, bad, err));

        KitTraceWorkload wrongTicks = workload;
        wrongTicks.measureTicks = measureTicks + 1;
        CHECK_FALSE(parse_kit_trace_bytes(traceBytes, wrongTicks, bad, err));

        KitTraceWorkload wrongScenario = workload;
        wrongScenario.scenario = "static_empty";
        CHECK_FALSE(parse_kit_trace_bytes(traceBytes, wrongScenario, bad, err));
    }
}

namespace {

enum class KitDeliveryMode {
    inOrder,
    kitBeforeSnapshot,
    dropKit,
};

struct CapturedArenaPacket {
    UdpEndpoint to{};
    std::string bytes;
};

struct ArenaPacketCapture {
    ArenaNet& net;
    std::vector<CapturedArenaPacket> captured;

    void step()
    {
        captured.clear();
        for (std::size_t i = 0; i < net.clients.size(); ++i) {
            if (!net.active[i]) continue;
            const auto msg = net.clients[i]->step(net.now, av::sim::PlayerInput{}, {});
            if (!msg.empty()) net.rooms->receive(net.endpoints[i], msg, net.now, 1000, net.send);
        }
        const SendPacket captureSend = [this](UdpEndpoint to, std::string_view bytes) {
            captured.push_back({to, std::string(bytes)});
        };
        (void)net.rooms->step(net.now, captureSend);
    }

    bool deliver(std::size_t targetIdx, KitDeliveryMode mode, std::string* capturedKitOut = nullptr)
    {
        std::vector<std::string> targetKits;
        std::vector<std::string> targetOthers;
        bool hasSnapshot = false;
        for (const auto& pkt : captured) {
            if (pkt.to != net.endpoints[targetIdx]) {
                net.send(pkt.to, pkt.bytes);
                continue;
            }
            Reader reader(pkt.bytes);
            const auto kind = read_kind(reader);
            if (kind == Kind::arenaKit) {
                targetKits.push_back(pkt.bytes);
            } else {
                if (kind == Kind::snapshot || kind == Kind::arenaView) {
                    hasSnapshot = true;
                }
                targetOthers.push_back(pkt.bytes);
            }
        }
        if (capturedKitOut && !targetKits.empty()) *capturedKitOut = targetKits.front();
        if (mode == KitDeliveryMode::kitBeforeSnapshot) {
            for (const auto& kit : targetKits) net.send(net.endpoints[targetIdx], kit);
            for (const auto& other : targetOthers) net.send(net.endpoints[targetIdx], other);
        } else {
            for (const auto& other : targetOthers) net.send(net.endpoints[targetIdx], other);
            if (mode == KitDeliveryMode::inOrder) {
                for (const auto& kit : targetKits) net.send(net.endpoints[targetIdx], kit);
            }
        }
        for (std::size_t i = 0; i < net.clients.size(); ++i) {
            if (net.active[i]) (void)net.clients[i]->take_events(net.now);
        }
        ++net.now;
        if (mode == KitDeliveryMode::kitBeforeSnapshot) {
            return !targetKits.empty() && hasSnapshot;
        }
        return !targetKits.empty();
    }
};

std::string_view extract_kit_body(std::string_view packet)
{
    Reader reader(packet);
    REQUIRE(packet.size() >= sealedOverhead);
    REQUIRE(read_kind(reader) == Kind::arenaKit);
    Header header{};
    REQUIRE(reader.get(header.session));
    REQUIRE(reader.get(header.sequence));
    REQUIRE(reader.get(header.ack));
    REQUIRE(reader.rest.size() >= sizeof(Tag));
    const std::string_view body = reader.rest.substr(0, reader.rest.size() - sizeof(Tag));
    REQUIRE(body.size() == packet.size() - sealedOverhead);
    return body;
}

void check_kits_cleared(const ArenaKits& kits)
{
    for (std::size_t s = 0; s < roomCapacity; ++s) {
        CHECK_FALSE(kits.seats[s].enabled);
        CHECK(kits.seats[s].agent == av::sim::AgentId::none);
        CHECK(kits.buttons[s] == 0);
    }
}

} // namespace

TEST_CASE("Arena kit recovers for late joiner after reordered and lost initial updates")
{
    using av::sim::AgentId;
    ArenaNet net(8, 0, 7, 1, 20 * tickRate, false, {"iso", "jett"});
    net.add();
    net.add();
    net.run(20);
    const auto request = net.clients[0]->select_agent(AgentId::jett);
    REQUIRE_FALSE(request.empty());
    net.rooms->receive(net.endpoints[0], request, net.now, 1000, net.send);
    net.run(settle);
    REQUIRE(net.duel_pods() == 1);

    const auto lateIdx = net.add();
    auto& late = *net.clients[lateIdx];
    ArenaPacketCapture capture{net};
    std::string staleLateKit;
    for (Tick t = 0; t < 20 && late.status() != Client::Status::connected; ++t) {
        capture.step();
        // Intercept the first kit packet even if it is emitted on the welcome tick.
        std::string tickKit;
        const bool reordered = capture.deliver(lateIdx, KitDeliveryMode::kitBeforeSnapshot, &tickKit);
        if (reordered && staleLateKit.empty()) {
            staleLateKit = std::move(tickKit);
        }
    }
    REQUIRE(late.status() == Client::Status::connected);
    if (staleLateKit.empty()) {
        capture.step();
        REQUIRE(capture.deliver(lateIdx, KitDeliveryMode::kitBeforeSnapshot, &staleLateKit));
    }
    REQUIRE_FALSE(staleLateKit.empty());
    // Before any kit packet is accepted, mask/selected/seats are all zero; no prior kit state exists.
    CHECK(late.kits().mask == 0);
    CHECK(late.kits().selected == AgentId::none);
    REQUIRE(late.seat() < roomCapacity);
    check_kits_cleared(late.kits());

    capture.step();
    REQUIRE(capture.deliver(lateIdx, KitDeliveryMode::dropKit));
    CHECK(late.kits().mask == 0);
    REQUIRE(late.seat() < roomCapacity);
    check_kits_cleared(late.kits());

    late.receive(staleLateKit, net.now);
    CHECK(late.kits().mask == 0);
    check_kits_cleared(late.kits());

    capture.step();
    REQUIRE(capture.deliver(lateIdx, KitDeliveryMode::inOrder));
    const auto soloSeat = late.seat();
    REQUIRE(soloSeat < roomCapacity);
    CHECK(late.kits().mask == 34);
    CHECK(late.kits().selected == AgentId::iso);
    CHECK(late.kits().seats[soloSeat].enabled);
    CHECK(late.kits().seats[soloSeat].agent == AgentId::iso);

    late.receive(staleLateKit, net.now);
    CHECK(late.kits().mask == 34);
    CHECK(late.kits().seats[soloSeat].agent == AgentId::iso);
}

TEST_CASE("Arena kit clears on watch switch and recovers after lost or reordered updates")
{
    using av::sim::AgentId;
    ArenaNet net(8, 0, 7, 1, 20 * tickRate, false, {"iso", "jett"});
    for (int i = 0; i < 4; ++i) net.add();
    net.run(settle);
    REQUIRE(net.duel_pods() == 2);

    const auto opp = net.opponents();
    const std::size_t targetA = 0;
    std::size_t targetB = 4;
    for (std::size_t i = 1; i < 4; ++i) {
        if (i != opp[targetA]) {
            targetB = i;
            break;
        }
    }
    REQUIRE(targetB < 4);

    const auto viewer = net.add();
    net.run(20);
    auto& viewerClient = *net.clients[viewer];
    net.choose(viewer, ArenaChoice::watch, net.clients[targetA]->id());
    net.run(10);
    REQUIRE(viewerClient.watching() == net.clients[targetA]->id());
    const auto seatA = net.clients[targetA]->seat();
    REQUIRE(seatA < roomCapacity);
    REQUIRE(viewerClient.kits().seats[seatA].enabled);
    REQUIRE(viewerClient.kits().seats[seatA].agent == AgentId::iso);

    ArenaPacketCapture capture{net};
    std::string staleTargetAKit;
    capture.step();
    REQUIRE(capture.deliver(viewer, KitDeliveryMode::inOrder, &staleTargetAKit));
    REQUIRE_FALSE(staleTargetAKit.empty());

    // Prove identical kit payloads before and on watch switch (excluding header and tag).
    net.choose(viewer, ArenaChoice::watch, net.clients[targetB]->id());
    std::string transitionTargetBKit;
    capture.step();
    REQUIRE(capture.deliver(viewer, KitDeliveryMode::dropKit, &transitionTargetBKit));
    REQUIRE_FALSE(transitionTargetBKit.empty());
    CHECK(extract_kit_body(transitionTargetBKit) == extract_kit_body(staleTargetAKit));
    REQUIRE(viewerClient.watching() == net.clients[targetB]->id());
    check_kits_cleared(viewerClient.kits());

    const auto seatB = net.clients[targetB]->seat();
    REQUIRE(seatB < roomCapacity);
    viewerClient.receive(staleTargetAKit, net.now);
    CHECK_FALSE(viewerClient.kits().seats[seatB].enabled);

    capture.step();
    REQUIRE(capture.deliver(viewer, KitDeliveryMode::kitBeforeSnapshot));
    CHECK_FALSE(viewerClient.kits().seats[seatB].enabled);

    std::string recoveredTargetBKit;
    capture.step();
    REQUIRE(capture.deliver(viewer, KitDeliveryMode::inOrder, &recoveredTargetBKit));
    REQUIRE_FALSE(recoveredTargetBKit.empty());
    CHECK(extract_kit_body(recoveredTargetBKit) == extract_kit_body(staleTargetAKit));
    CHECK(viewerClient.watching() == net.clients[targetB]->id());
    CHECK(viewerClient.kits().seats[seatB].enabled);
    CHECK(viewerClient.kits().seats[seatB].agent == AgentId::iso);
    CHECK(viewerClient.kits().seats[1 - seatB].enabled);
    CHECK(viewerClient.kits().seats[1 - seatB].agent == AgentId::iso);

    // Switching from a 2-player duel pod back to solo queue drops from 2 enabled seats to 1,
    // so identical kit payload across that transition is impossible.
    net.choose(viewer, ArenaChoice::roam);
    capture.step();
    REQUIRE(capture.deliver(viewer, KitDeliveryMode::dropKit));
    CHECK(viewerClient.watching() == 0);
    check_kits_cleared(viewerClient.kits());

    capture.step();
    REQUIRE(capture.deliver(viewer, KitDeliveryMode::inOrder));
    const auto soloSeat = viewerClient.seat();
    REQUIRE(soloSeat < roomCapacity);
    CHECK(viewerClient.kits().seats[soloSeat].enabled);
    CHECK(viewerClient.kits().seats[soloSeat].agent == AgentId::iso);
}
