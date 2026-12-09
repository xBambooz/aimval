#include "av/net/client.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/rooms.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <set>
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

    explicit ArenaNet(std::size_t capacity = 8, std::uint16_t scenes = 0, std::uint32_t seed = 7,
                      Tick freeze = 1, Tick limit = 2)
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
            });
        ArenaConfig config;
        config.map = "ascent";
        config.capacity = capacity;
        config.seed = seed;
        rooms->enable_arena(config);
    }

    SendPacket send = [this](UdpEndpoint to, std::string_view bytes) {
        for (std::size_t i = 0; i < clients.size(); ++i) {
            if (active[i] && endpoints[i] == to) clients[i]->receive(bytes, now);
        }
    };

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
            (void)rooms->step(now, send);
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
    ArenaNet net(8, 1);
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
        net.run(settle + 2 * arenaPairDelay);
        opponents = net.opponents();
        for (std::size_t i = 0; i < 3; ++i) {
            if (opponents[i] == net.clients.size()) waiters.insert(i);
        }
    }
    CHECK(waiters.size() == 3);
}

TEST_CASE("Arena retries pairing after a busy map and a rejoin gets a fresh pod")
{
    ArenaNet net;
    net.add();
    net.add();
    net.run(arenaPairDelay + 10);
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
