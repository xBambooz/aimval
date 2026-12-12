#include "av/net/client.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/duels.hpp"
#include "av/net/map_assets.hpp"
#include "av/net/rooms.hpp"
#include "../client/observer_crosshair.hpp"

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
