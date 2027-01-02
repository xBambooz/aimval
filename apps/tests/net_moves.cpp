#include "av/net/client.hpp"
#include "av/net/combat_loadout.hpp"
#include "av/net/moves.hpp"
#include "av/net/snapshots.hpp"
#include "av/sim/movement.hpp"
#include "net_client_fixture.hpp"
#include "../client/map_load_identity.hpp"

#include <doctest/doctest.h>

using namespace av::net;
using av::sim::MoveButton;

TEST_CASE("Full input packet with shot views and event ack fits the UDP budget")
{
    MoveBatch batch;
    batch.count = moveRedundancy;
    batch.eventAck = 0x100000000ULL;
    batch.control = DuelControl::changeMap;
    batch.map = std::string(maxDuelMapId, 'm');
    batch.skins = SlotSkins{std::string(maxSkinIdentity, 'a'), std::string(maxSkinIdentity, 'b'),
                             std::string(maxSkinIdentity, 'c'),
                             std::string(maxSkinIdentity, 'd')};
    for (std::size_t i = 0; i < batch.count; ++i) {
        auto& move = batch.moves[i];
        move.tick = 100 - i;
        move.shotCount = static_cast<std::uint8_t>(move.shots.size());
        for (auto& shot : move.shots) shot.aim = av::sim::ShotAim{49152, -100};
        for (auto& view : batch.views[i]) view = ShotView{81, 2, 3, 4};
    }
    const Header header{1, 2, 3};
    const Tag key{};
    const auto packet = seal(Kind::input, header, encode_moves(batch), key);
    CHECK(packet.size() <= maxDatagram - 32);
    Header opened;
    Reader payload("");
    REQUIRE(open(Kind::input, packet, key, opened, payload));
    const auto decoded = decode_moves(payload);
    REQUIRE(decoded);
    CHECK(decoded->eventAck == batch.eventAck);
    CHECK(decoded->control == batch.control);
    CHECK(decoded->map == batch.map);
    CHECK(decoded->count == batch.count);
    CHECK(decoded->views == batch.views);
    CHECK(decoded->skins == batch.skins);

    MoveBatch steady;
    steady.count = 1;
    steady.moves[0].tick = 101;
    const auto steadyWire = encode_moves(steady);
    Reader steadyReader(steadyWire);
    const auto steadyDecoded = decode_moves(steadyReader);
    REQUIRE(steadyDecoded);
    CHECK_FALSE(steadyDecoded->skins.has_value());
}

TEST_CASE("Shot aim survives move redundancy without changing movement angles")
{
    MoveBatch batch;
    batch.count = 2;
    batch.moves[0].tick = 101;
    auto& clicked = batch.moves[1];
    clicked.tick = 100;
    clicked.yaw = 16384;
    clicked.moveAxes = {0, 127};
    clicked.shotCount = 1;
    clicked.shots[0] = {123, av::sim::ShotAim{49152, -100}};
    batch.views[1][0] = ShotView{94, 11, 9, 8};

    const auto encoded = encode_moves(batch);
    Reader wire(encoded);
    const auto decoded = decode_moves(wire);
    REQUIRE(decoded);
    CHECK(wire.rest.empty());
    CHECK(decoded->views == batch.views);
    MoveQueue queue;
    queue.insert(100, *decoded);
    ShotViews views;
    const auto move = queue.take(100, &views);
    CHECK(move.yaw == clicked.yaw);
    CHECK(move.moveAxes == clicked.moveAxes);
    CHECK(move.shots[0].fraction == 123);
    CHECK(move.shots[0].aim == clicked.shots[0].aim);
    CHECK(views == batch.views[1]);
    CHECK(queue.take(101).shotCount == 0);

    Reader truncated(std::string_view(encoded).substr(0, encoded.size() - 1));
    CHECK_FALSE(decode_moves(truncated));
}

TEST_CASE("Client replays click aim with independent movement angles when supported")
{
    for (const bool supported : {false, true}) {
        CAPTURE(supported);
        const auto token = issue_token("test-secret", random_tag(), 600);
        av::sim::PlayerInput predicted;
        unsigned clickPredictions = 0;
        Client client(token, [&](PlayerState state, const av::sim::PlayerInput& move) {
            if (move.shotCount) {
                predicted = move;
                ++clickPredictions;
            }
            return state;
        });
        const auto hello = client.step(0, {});
        Reader helloReader(hello);
        REQUIRE(read_kind(helloReader) == Kind::hello);
        Challenge proof{};
        REQUIRE(helloReader.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        client.receive(challenge.data, 0);
        (void)client.step(1, {});
        const auto key = session_key(proof, token);
        Writer welcome;
        write_welcome(welcome, 10, 0);
        client.receive(seal(Kind::welcome, {77, 1, supported ? shotAimCapability : 0},
                            welcome.data, key), 1);

        const auto snapshot = [&](Tick tick, std::uint64_t sequence) {
            Snapshot state{tick};
            state.players[0].id = 77;
            client.receive(seal(Kind::snapshot, {77, sequence, 0},
                encode_snapshot(state, 0, {}), key), tick - 9);
        };
        snapshot(11, 2);
        av::sim::PlayerInput click;
        click.moveAxes = {0, 127};
        click.yaw = 16384;
        click.shotCount = 1;
        click.shots[0].aim = av::sim::ShotAim{49152, -100};
        const auto sent = client.step(3, click);
        REQUIRE(clickPredictions == 1);
        REQUIRE(predicted.tick > 12);
        Reader wire("");
        Header header;
        REQUIRE(open(Kind::input, sent, key, header, wire));
        const auto decoded = decode_moves(wire);
        REQUIRE(decoded);

        snapshot(12, 3);
        CHECK(clickPredictions == 2);
        CHECK(predicted.moveAxes == click.moveAxes);
        CHECK(predicted.yaw == (supported ? 16384 : 49152));
        CHECK(predicted.pitch == (supported ? 0 : -100));
        CHECK(predicted.shots[0].aim == (supported ? click.shots[0].aim : std::nullopt));
        CHECK(decoded->moves[0].yaw == predicted.yaw);
        CHECK(decoded->moves[0].shots[0].aim == predicted.shots[0].aim);
    }
}

TEST_CASE("Duel combat loadout replicates Soulstrife's fourth light swing")
{
    namespace sim = av::sim;
    const auto dir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto weapons = sim::WeaponRules::load(dir / "upstream-weapons.json",
                                               dir / "upstream.json");
    const auto rules = PlayerLoadoutRules::load(dir / "player-loadout.json");
    for (const std::string_view skin : {"soulstrife-scythe-standard", "knife"}) {
        CombatLoadout loadout(weapons, rules);
        loadout.reset("melee");
        sim::PlayerState player;
        sim::ShotRandom rng(7);
        sim::PlayerInput input;
        input.shotCount = 1;
        for (unsigned swing = 0; swing < 5; ++swing) {
            (void)loadout.advance(input, player, {}, rng, false, nullptr, skin);
            const unsigned count = skin == "knife" ? 3 : 4;
            CHECK((loadout.snapshot().burst & 0x7fu) == swing % count);
            for (int tick = 1; tick < sim::tick_rate / 2; ++tick) {
                (void)loadout.advance({}, player, {}, rng, false);
            }
        }
    }
}

TEST_CASE("Combat loadout uses click aim with the same spread as a matching camera")
{
    namespace sim = av::sim;
    const auto dir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto weapons = sim::WeaponRules::load(dir / "upstream-weapons.json",
                                               dir / "upstream.json");
    const auto rules = PlayerLoadoutRules::load(dir / "player-loadout.json");
    const auto movement = sim::MovementRules::load_ruleset(dir, "upstream");
    CombatLoadout rifle(weapons, rules);
    rifle.reset("vandal");
    sim::PlayerState player;
    player.grounded = true;
    sim::ShotRandom rng(7);
    for (int i = 0; i < 256; ++i)
        (void)rifle.advance({}, player, {}, rng, false);

    auto control = rifle;
    auto controlRng = rng;
    sim::PlayerInput input;
    input.shotCount = 1;
    input.yaw = 16384;
    input.moveAxes = {0, 127};
    input.shots[0].aim = sim::ShotAim{49152, -1024};
    player.view = movement.movement_input(input).view;
    const auto shot = rifle.advance(input, player, {}, rng, false, &movement);
    REQUIRE(shot);

    input.yaw = 49152;
    input.pitch = -1024;
    input.shots[0].aim.reset();
    auto matching = player;
    matching.view = movement.movement_input(input).view;
    const auto expected = control.advance(input, matching, {}, controlRng, false);
    REQUIRE(expected);
    CHECK(shot->spreadDegrees == expected->spreadDegrees);
    CHECK(shot->pellets.front().direction.x == expected->pellets.front().direction.x);
    CHECK(shot->pellets.front().direction.y == expected->pellets.front().direction.y);
    CHECK(shot->pellets.front().direction.z == expected->pellets.front().direction.z);
    CHECK(player.view.yaw != matching.view.yaw);
}

TEST_CASE("Host map change control carries the map id inside the UDP budget")
{
    MoveBatch batch;
    batch.count = moveRedundancy;
    batch.control = DuelControl::changeMap;
    batch.map = std::string(maxDuelMapId, 'a');
    for (std::size_t i = 0; i < batch.count; ++i) {
        auto& move = batch.moves[i];
        move.tick = 100 - i;
        move.shotCount = static_cast<std::uint8_t>(move.shots.size());
        for (auto& view : batch.views[i]) view = ShotView{81, 2, 3, 4};
    }
    const auto packet = seal(Kind::input, {1, 2, 3}, encode_moves(batch), Tag{});
    CHECK(packet.size() <= maxDatagram - 32);
    Header opened;
    Reader payload("");
    REQUIRE(open(Kind::input, packet, Tag{}, opened, payload));
    const auto decoded = decode_moves(payload);
    REQUIRE(decoded);
    CHECK(decoded->control == DuelControl::changeMap);
    CHECK(decoded->map == batch.map);

    batch.map.clear();
    CHECK_THROWS(static_cast<void>(encode_moves(batch)));
    batch.map = std::string(maxDuelMapId + 1, 'a');
    CHECK_THROWS(static_cast<void>(encode_moves(batch)));

    batch.map = "abyss";
    const auto encoded = encode_moves(batch);
    Reader shortWire(encoded);
    const auto shortDecoded = decode_moves(shortWire);
    REQUIRE(shortDecoded);
    CHECK(shortDecoded->map == "abyss");

    auto hostile = encoded;
    hostile.resize(hostile.size() - 1);
    Reader hostileWire(hostile);
    CHECK_FALSE(decode_moves(hostileWire));

    auto badControl = encoded;
    badControl[sizeof(std::uint64_t)] =
        static_cast<char>(static_cast<std::uint8_t>(DuelControl::buyArmor) + 1);
    Reader badWire(badControl);
    CHECK_FALSE(decode_moves(badWire));

    MoveBatch buy;
    buy.count = 1;
    buy.moves[0].tick = 50;
    buy.control = DuelControl::buyWeapon;
    buy.weapon = "phantom";
    const auto buyEncoded = encode_moves(buy);
    Reader buyWire(buyEncoded);
    const auto buyDecoded = decode_moves(buyWire);
    REQUIRE(buyDecoded);
    CHECK(buyDecoded->control == DuelControl::buyWeapon);
    CHECK(buyDecoded->weapon == "phantom");

    buy.control = DuelControl::buyArmor;
    buy.weapon = "regen";
    const auto armorEncoded = encode_moves(buy);
    Reader armorWire(armorEncoded);
    const auto armorDecoded = decode_moves(armorWire);
    REQUIRE(armorDecoded);
    CHECK(armorDecoded->control == DuelControl::buyArmor);
    CHECK(armorDecoded->weapon == "regen");
}

TEST_CASE("redundant inputs fill gaps and only continue held inputs on missing moves")
{
    MoveQueue queue;
    MoveBatch critical;
    critical.count = 4;
    critical.moves[0].tick = 20;
    critical.moves[0].moveAxes = {0, -8};
    critical.moves[1].tick = 19;
    critical.moves[1].buttons = 1;
    critical.moves[1].moveAxes = {-17, 4};
    critical.moves[1].yaw = 60000;
    critical.moves[1].pitch = -7500;
    critical.moves[1].shotCount = 1;
    critical.moves[1].shots[0].fraction = 12500;
    const auto encoded = encode_moves(critical);
    Reader wire(encoded);
    const auto data = decode_moves(wire);
    REQUIRE(data.has_value());
    CHECK(data->moves[3].tick == 17);
    CHECK(data->moves[1].shots[0].fraction == 12500);

    queue.insert(19, *data);
    const auto criticalMove = queue.take(19);
    CHECK(criticalMove.buttons == 1);
    CHECK(criticalMove.yaw == 60000);
    CHECK(criticalMove.pitch == -7500);
    CHECK(criticalMove.shotCount == 1);
    const auto next = queue.take(20);
    CHECK(next.moveAxes[1] == -8);
    const auto held = queue.take(21);
    CHECK(held.moveAxes == next.moveAxes);
    CHECK(held.tick == 21);
    CHECK(held.shotCount == 0);

    MoveBatch isolated;
    isolated.count = 1;
    isolated.moves[0] = critical.moves[1];
    isolated.moves[0].tick = 22;
    const auto crouch = static_cast<std::uint32_t>(MoveButton::crouch);
    isolated.moves[0].buttons |= crouch;
    queue.insert(22, isolated);
    const auto jump = queue.take(22);
    CHECK(jump.buttons == isolated.moves[0].buttons);
    CHECK(jump.shotCount == 1);
    const auto missing = queue.take(23);
    CHECK(missing.buttons == crouch);
    CHECK(missing.moveAxes == isolated.moves[0].moveAxes);
    CHECK(missing.shotCount == 0);
    queue.insert(23, isolated); // Old ticks cannot replay a shot.
    isolated.moves[0].tick = 23 + maxMoveLead;
    queue.insert(23, isolated);
    CHECK(queue.take(23 + maxMoveLead).shotCount == 0);
}

TEST_CASE("Missing movement commands stop extending a run after the redundancy window")
{
    namespace sim = av::sim;
    const auto dir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto rules = sim::MovementRules::load_ruleset(dir, "upstream");
    const std::array floor{
        sim::Triangle{{{-30, 0, -30}, {30, 0, 30}, {30, 0, -30}}},
        sim::Triangle{{{-30, 0, -30}, {-30, 0, 30}, {30, 0, 30}}}};
    const sim::CollisionWorld world(floor);
    const sim::MovementModifiers modifiers{rules.weapon_run_speed("vandal")};
    const auto step = [&](sim::PlayerState& player, const sim::PlayerInput& input) {
        rules.step(player, input, world, modifiers);
    };

    MoveQueue queue;
    MoveBatch packet;
    packet.count = 1;
    auto& run = packet.moves[0];
    run.moveAxes = {0, 127};
    sim::PlayerState offline;
    sim::PlayerState online;
    for (Tick tick = 1; tick <= tickRate; ++tick) {
        run.tick = tick;
        queue.insert(tick, packet);
        step(online, queue.take(tick));
        step(offline, run);
    }
    REQUIRE(online.grounded);
    REQUIRE(online.velocity.x == doctest::Approx(modifiers.weaponRunSpeed));
    CHECK(online.position == offline.position);
    CHECK(online.velocity == offline.velocity);

    const auto start = online.position.x;
    auto freshQueue = queue;
    auto onTime = online;
    sim::PlayerInput released;
    Tick offlineStop = 0, onTimeStop = 0, missingStop = 0;
    for (Tick offset = 1; offset <= tickRate / 2; ++offset) {
        const auto tick = tickRate + offset;
        released.tick = tick;
        packet.moves[0] = released;
        freshQueue.insert(tick, packet);
        if (offset == 8) {
            // The first release arrives late and cannot be applied retroactively.
            packet.moves[0].tick = tickRate + 1;
            queue.insert(tick, packet);
        }
        step(offline, released);
        step(onTime, freshQueue.take(tick));
        step(online, queue.take(tick));
        if (!offlineStop && offline.velocity.x == 0) offlineStop = offset;
        if (!onTimeStop && onTime.velocity.x == 0) onTimeStop = offset;
        if (!missingStop && online.velocity.x == 0) missingStop = offset;
    }
    const auto offlineDistance = offline.position.x - start;
    const auto missingDistance = online.position.x - start;
    CAPTURE(offlineStop);
    CAPTURE(missingStop);
    CAPTURE(offlineDistance);
    CAPTURE(missingDistance);
    REQUIRE(offlineStop > 0);
    CHECK(onTimeStop == offlineStop);
    CHECK(onTime.position == offline.position);
    CHECK(missingStop == offlineStop + moveRedundancy - 1);
    CHECK(missingDistance == doctest::Approx(offlineDistance
        + (moveRedundancy - 1) * modifiers.weaponRunSpeed * sim::tick_seconds));
}

TEST_CASE("snapshot deltas reconstruct against the exact baseline and recover on eviction")
{
    const Snapshot prior{810, {{{12, -23, 72}, {13, 8, -100}}}};
    const Snapshot next{811, {{{12, -25, 72}, {13, 8, -100}}}};
    SnapshotHistory history;
    history.save(220, prior);
    const auto delta = encode_snapshot(next, 220, history);
    const auto full = encode_snapshot(next, 0, history);
    CHECK(delta.size() < full.size());
    Reader reader(delta);
    CHECK(decode_snapshot(reader, history) == next);
    reader = Reader(delta);
    CHECK_FALSE(decode_snapshot(reader, SnapshotHistory{}));

    history.save(220 + snapshotHistory, next);
    CHECK(history.find(220) == nullptr);
    CHECK(encode_snapshot(next, 220, history) == full);
    reader = Reader(full);
    CHECK(decode_snapshot(reader, SnapshotHistory{}) == next);
}

TEST_CASE("decode_moves rejects truncated, out-of-range and trailing-byte payloads")
{
    MoveBatch base;
    base.count = 1;
    base.moves[0].tick = 10;
    base.moves[0].shotCount = 1;
    base.views[0][0] = ShotView{9, 100, 5, 4};
    const auto validWithView = encode_moves(base);
    {
        Reader intact(validWithView);
        const auto decoded = decode_moves(intact);
        REQUIRE(decoded.has_value());
        CHECK(decoded->count == 1);
        CHECK(decoded->views[0][0].has_value());
        CHECK(intact.rest.empty());
    }
    REQUIRE(validWithView.size() >= 19);

    for (std::size_t len = 0; len < 19; ++len) {
        Reader r(std::string_view(validWithView).substr(0, len));
        CHECK_FALSE(decode_moves(r));
    }

    // Truncated ShotView (after shot_fractions + view_tick, missing 18 bytes).
    {
        auto truncatedView = validWithView;
        truncatedView.resize(truncatedView.size() - 1);
        Reader r(truncatedView);
        CHECK_FALSE(decode_moves(r));
    }

    // count == 0, count > moveRedundancy, and newest < count - 1.
    const auto steadyWire = encode_moves(MoveBatch{.count = 1});
    {
        Reader intact(steadyWire);
        REQUIRE(decode_moves(intact).has_value());
    }
    REQUIRE(steadyWire.size() > 18);

    for (const auto badCount : {std::uint8_t{0}, static_cast<std::uint8_t>(moveRedundancy + 1)}) {
        auto wire = steadyWire;
        wire[9] = static_cast<char>(badCount);
        Reader r(wire);
        CHECK_FALSE(decode_moves(r));
    }
    {
        MoveBatch underflow;
        underflow.count = 2;
        underflow.moves[0].tick = 1;
        underflow.moves[1].tick = 0;
        auto wire = encode_moves(underflow);
        {
            Reader intact(wire);
            REQUIRE(decode_moves(intact).has_value());
        }
        constexpr std::size_t newestTickOffset = 10;
        REQUIRE(wire.size() >= newestTickOffset + sizeof(std::uint64_t));
        // Set newest tick to 0 while count is 2.
        std::fill_n(wire.begin() + newestTickOffset, sizeof(std::uint64_t), '\0');
        Reader r(wire);
        CHECK_FALSE(decode_moves(r));
    }

    // Invalid has_skins (> 1) and truncated SlotSkins.
    {
        auto wire = steadyWire;
        wire[18] = 2;
        Reader r(wire);
        CHECK_FALSE(decode_moves(r));
    }
    {
        MoveBatch withSkins;
        withSkins.count = 1;
        withSkins.moves[0].tick = 5;
        withSkins.skins = SlotSkins{"vandal", "phantom", "sheriff", "jett"};
        auto wire = encode_moves(withSkins);
        {
            Reader intact(wire);
            REQUIRE(decode_moves(intact).has_value());
        }
        REQUIRE(wire.size() > 19 + 4);
        wire.resize(19 + 4);
        Reader r(wire);
        CHECK_FALSE(decode_moves(r));
    }

    // Disallowed move_axes (-128) and shot_count > 4.
    {
        MoveBatch steady;
        steady.count = 1;
        steady.moves[0].tick = 5;
        const auto wire = encode_moves(steady);
        {
            Reader intact(wire);
            REQUIRE(decode_moves(intact).has_value());
        }
        // Header is 19 bytes (no skins); move_axes are at offsets 23 and 24, shot_count at 29.
        REQUIRE(wire.size() > 29);
        for (const std::size_t axisOffset : {std::size_t{23}, std::size_t{24}}) {
            auto bad = wire;
            bad[axisOffset] = static_cast<char>(-128);
            Reader r(bad);
            CHECK_FALSE(decode_moves(r));
        }
        auto badShots = wire;
        badShots[29] = 5;
        Reader r(badShots);
        CHECK_FALSE(decode_moves(r));
    }

    // Trailing byte on DuelControl::none, empty/oversized map, and empty/oversized weapon.
    {
        auto wire = steadyWire;
        wire.push_back('\x01');
        Reader r(wire);
        CHECK_FALSE(decode_moves(r));
    }
    {
        MoveBatch mapChange;
        mapChange.count = 1;
        mapChange.moves[0].tick = 5;
        mapChange.control = DuelControl::changeMap;
        mapChange.map = "abyss";
        auto wire = encode_moves(mapChange);
        {
            Reader intact(wire);
            const auto decoded = decode_moves(intact);
            REQUIRE(decoded.has_value());
            CHECK(decoded->map == mapChange.map);
        }
        auto trailing = wire;
        trailing.push_back('\0');
        Reader rTrail(trailing);
        CHECK_FALSE(decode_moves(rTrail));

        // Length byte set to 0 or > maxDuelMapId.
        REQUIRE(wire.size() >= mapChange.map.size() + 1);
        const std::size_t mapLenOffset = wire.size() - mapChange.map.size() - 1;
        REQUIRE(static_cast<std::uint8_t>(wire[mapLenOffset]) == mapChange.map.size());
        auto zeroLen = wire;
        zeroLen[mapLenOffset] = 0;
        zeroLen.resize(mapLenOffset + 1);
        Reader rZero(zeroLen);
        CHECK_FALSE(decode_moves(rZero));

        auto overLen = wire;
        overLen.resize(mapLenOffset + 1);
        overLen[mapLenOffset] = static_cast<char>(maxDuelMapId + 1);
        overLen.append(maxDuelMapId + 1, 'a');
        Reader rOver(overLen);
        CHECK_FALSE(decode_moves(rOver));
    }
    {
        MoveBatch buy;
        buy.count = 1;
        buy.moves[0].tick = 5;
        buy.control = DuelControl::buyWeapon;
        buy.weapon = "vandal";
        auto wire = encode_moves(buy);
        {
            Reader intact(wire);
            const auto decoded = decode_moves(intact);
            REQUIRE(decoded.has_value());
            CHECK(decoded->weapon == buy.weapon);
        }
        REQUIRE(wire.size() >= buy.weapon.size() + 1);
        const std::size_t weaponLenOffset = wire.size() - buy.weapon.size() - 1;
        REQUIRE(static_cast<std::uint8_t>(wire[weaponLenOffset]) == buy.weapon.size());
        auto zeroLen = wire;
        zeroLen[weaponLenOffset] = 0;
        zeroLen.resize(weaponLenOffset + 1);
        Reader rZero(zeroLen);
        CHECK_FALSE(decode_moves(rZero));

        auto overLen = wire;
        overLen.resize(weaponLenOffset + 1);
        overLen[weaponLenOffset] = static_cast<char>(maxDuelWeaponId + 1);
        overLen.append(maxDuelWeaponId + 1, 'w');
        Reader rOver(overLen);
        CHECK_FALSE(decode_moves(rOver));
    }
}

TEST_CASE("Arrival jitter distinguishes contiguous bursts from skipped snapshots")
{
    using namespace std::chrono_literals;
    NetworkDiagnostics stats;
    SnapshotArrivalDiagnostics arrival;
    const SnapshotArrivalDiagnostics::Clock::time_point start{};
    arrival.observe(stats, 10, 100, start, 128);
    CHECK_FALSE(stats.arrivalJitterMs);
    arrival.observe(stats, 11, 101, start + 7812500ns, 128);
    REQUIRE(stats.arrivalJitterMs);
    CHECK(*stats.arrivalJitterMs == 0.0);
    arrival.observe(stats, 13, 103, start + 23437500ns, 128);
    CHECK(stats.deliveryGapSamples == 1);
    CHECK(stats.contiguousArrivalSamples == 1);
    CHECK(*stats.arrivalJitterMs == 0.0);
    // A delayed contiguous snapshot followed by a burst in the same receive poll.
    arrival.observe(stats, 14, 104, start + 39062500ns, 128);
    arrival.observe(stats, 15, 105, start + 39062500ns, 128);
    CHECK(stats.contiguousArrivalSamples == 3);
    CHECK(*stats.lastArrivalIntervalMs == 0.0);
    CHECK(*stats.arrivalJitterMs > 0.0);
    const auto previousJitter = stats.arrivalJitterMs;
    arrival.reset();
    arrival.observe(stats, 1, 1, start + 1s, 128);
    CHECK(stats.arrivalJitterMs == previousJitter);
    CHECK(stats.contiguousArrivalSamples == 3);
}

TEST_CASE("Client diagnostics count only simulated exact-tick prediction and authenticated snapshots")
{
    const auto room = random_tag();
    Tag key{};
    auto [client, ignored] = av::net::test::connect_client("test-secret", room, 77, key,
        [](PlayerState state, const av::sim::PlayerInput&) {
            state.movement.position.x += 1.0;
            return state;
        });
    const auto snapshot = [&](Tick tick, std::uint64_t sequence, double x) {
        Snapshot state{tick};
        state.players[0] = {77, x, 0.0};
        return seal(Kind::snapshot, {77, sequence, 0}, encode_snapshot(state, 0, {}), key);
    };
    const auto first = snapshot(1, 2, 0.0);
    client.receive(first, 1);
    CHECK(client.network_diagnostics().comparedMovementTicks == 0);
    auto tick = client.next_move_tick();
    const auto input = client.step(2, {});
    REQUIRE_FALSE(input.empty());
    const auto second = snapshot(tick, 3, client.predicted().movement.position.x);
    client.receive(second, 2);
    CHECK(client.network_diagnostics().comparedMovementTicks == 1);
    CHECK(client.network_diagnostics().mismatchedMovementTicks == 0);

    tick = client.next_move_tick();
    const auto next = client.step(3, {});
    const auto mismatch = snapshot(tick, 4, client.predicted().movement.position.x + 1.0);
    client.receive(mismatch, 3);
    client.receive(mismatch, 3);
    auto unauthenticated = mismatch;
    unauthenticated.back() ^= 1;
    client.receive(unauthenticated, 3);
    const auto rejected = seal(Kind::snapshot, {77, 5, 0}, "", key);
    client.receive(rejected, 3);
    const auto& stats = client.network_diagnostics();
    CHECK(stats.comparedMovementTicks == 2);
    CHECK(stats.mismatchedMovementTicks == 1);
    CHECK(stats.lastMovementMismatchTick == tick);
    CHECK(stats.mismatchReplayCorrections == 1);
    CHECK(stats.inputPacketsProduced == 2);
    CHECK(stats.inputBytesProduced == input.size() + next.size());
    CHECK(stats.authenticatedSnapshotPackets == 5);
    CHECK(stats.authenticatedSnapshotBytes == first.size() + second.size() + 2 * mismatch.size() + rejected.size());
    CHECK(stats.decodedSnapshots == 3);
    CHECK(stats.staleSnapshotPackets == 1);
    CHECK(stats.rejectedSnapshotPackets == 1);
    client.reconnect(issue_token("test-secret", room, 1030));
    CHECK(client.network_diagnostics().authenticatedSnapshotPackets == 0);
    CHECK(client.network_diagnostics().comparedMovementTicks == 0);
    CHECK_FALSE(client.network_diagnostics().arrivalJitterMs);
}

TEST_CASE("Experimental remote buffer ignores isolated delivery variation and bounds recurring bursts")
{
    ExperimentalJitterBuffer buffer;
    for (unsigned i = 0; i < 100; ++i) buffer.observe(0, 1.0);
    CHECK(buffer.extra() == 0);
    buffer.observe(0, 2.0);
    buffer.observe(0, 0.0);
    CHECK(buffer.extra() == 0);
    for (unsigned i = 0; i < ExperimentalJitterBuffer::stableDecayTicks; ++i)
        buffer.observe(0, 1.0);
    buffer.observe(0, 2.0);
    CHECK(buffer.extra() == 0);
    buffer.observe(0, 0.0);
    buffer.observe(0, 2.0);
    CHECK(buffer.extra() == 1);
    for (unsigned i = 0; i < 100; ++i) {
        buffer.observe(0, 0.0);
        buffer.observe(0, 2.0);
    }
    CHECK(buffer.extra() == maxAdaptiveBufferTicks);
    for (unsigned i = 0; i < ExperimentalJitterBuffer::stableDecayTicks - 1; ++i)
        buffer.observe(0, 1.0);
    CHECK(buffer.extra() == maxAdaptiveBufferTicks);
    buffer.observe(0, 1.0);
    CHECK(buffer.extra() == maxAdaptiveBufferTicks - 1);
    for (unsigned i = 0; i < (maxAdaptiveBufferTicks - 1) * ExperimentalJitterBuffer::stableDecayTicks; ++i)
        buffer.observe(0, 1.0);
    CHECK(buffer.extra() == 0);
}

TEST_CASE("Experimental remote buffer preserves gap growth but discards ambiguous timing evidence")
{
    ExperimentalJitterBuffer buffer;
    buffer.observe(0, 2.0);
    buffer.observe(1, std::nullopt); // Single loss or reordered snapshot.
    buffer.observe(0, 2.0);
    CHECK(buffer.extra() == 0);
    buffer.observe(2, 8.0); // Ignore variation on non-contiguous delivery.
    CHECK(buffer.extra() == 2);
    buffer.observe(0, 2.0);
    buffer.observe(0, std::nullopt);
    buffer.observe(0, 2.0);
    CHECK(buffer.extra() == 2);
    for (unsigned i = 0; i < ExperimentalJitterBuffer::evidenceWindow; ++i)
        buffer.observe(0, 0.5); // Non-late, but too variable to prove stability.
    buffer.observe(0, 2.0);
    CHECK(buffer.extra() == 2);
    buffer.observe(1000, std::nullopt);
    CHECK(buffer.extra() == maxAdaptiveBufferTicks);
    buffer.reset();
    CHECK(buffer.extra() == 0);
    buffer.observe(0, 2.0);
    CHECK(buffer.extra() == 0);
}

TEST_CASE("Client experimental buffer is enabled by default and clears accumulated ticks on reconnect")
{
    const auto room = random_tag();
    Tag key{};
    auto [client, ignored] = av::net::test::connect_client("test-secret", room, 77, key);
    CHECK(client.experimental_jitter_buffer());
    client.set_adaptive_remote_buffer(true);
    const auto snapshot = [&](Tick tick, std::uint64_t sequence) {
        Snapshot state{tick};
        state.players[0].id = 77;
        client.receive(seal(Kind::snapshot, {77, sequence, 0}, encode_snapshot(state, 0, {}), key), tick);
    };
    snapshot(1, 2);
    snapshot(4, 5);
    CHECK(client.adaptive_buffer_ticks() == 2);
    client.set_adaptive_remote_buffer(false);
    CHECK(client.adaptive_buffer_ticks() == 0);
    client.set_adaptive_remote_buffer(true);
    snapshot(7, 8);
    CHECK(client.adaptive_buffer_ticks() == 2);
    client.reconnect(issue_token("test-secret", room, 1030));
    CHECK(client.experimental_jitter_buffer());
    CHECK(client.adaptive_buffer_ticks() == 0);
    client.set_experimental_jitter_buffer(false);
    CHECK_FALSE(client.experimental_jitter_buffer());
}

TEST_CASE("Use and Reload stay independent locally and use compatible wire buttons")
{
    namespace sim = av::sim;
    const auto dir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto weapons = sim::WeaponRules::load(dir / "upstream-weapons.json",
                                               dir / "upstream.json");
    const auto rules = PlayerLoadoutRules::load(dir / "player-loadout.json");
    constexpr auto use = static_cast<std::uint32_t>(MoveButton::use);
    const auto wire = [](std::uint32_t buttons, bool shot = false) {
        MoveBatch batch;
        batch.count = 1;
        batch.moves[0].tick = 100;
        batch.moves[0].buttons = buttons;
        batch.moves[0].shotCount = shot;
        const auto bytes = encode_moves(batch);
        Reader body(bytes);
        const auto decoded = decode_moves(body);
        REQUIRE(decoded);
        // The button mask accepted by 0.3.1 peers.
        CHECK((decoded->moves[0].buttons & ~(0x3ffu | kitButtons)) == 0);
        return decoded->moves[0];
    };
    const auto reloads = [&](std::uint32_t buttons) {
        CombatLoadout loadout(weapons, rules);
        loadout.reset("vandal");
        sim::PlayerState player;
        player.grounded = true;
        sim::ShotRandom random(7);
        for (int tick = 0; tick < 256; ++tick) (void)loadout.advance({}, player, {}, random, false);
        sim::PlayerInput input;
        input.shotCount = 1;
        (void)loadout.advance(input, player, {}, random, false);
        REQUIRE(loadout.gun().magazine < loadout.weapon().magazineSize);
        input = {};
        for (int tick = 0; tick < 64; ++tick) (void)loadout.advance(input, player, {}, random, false);
        input.buttons = buttons;
        for (int tick = 0; tick < 16; ++tick) (void)loadout.advance(input, player, {}, random, false);
        return loadout.gun().reloadEndTick != 0;
    };
    CHECK((use & reloadButton) == 0);
    const auto both = use | reloadButton;
    for (const auto held : {0u, static_cast<std::uint32_t>(MoveButton::crouch), 3u << 6, 1u << 17}) {
        CHECK(wire(use | held).buttons == (held | useReloadWireButton | secondZoomButton));
        CHECK(wire(reloadButton | held).buttons == (held | useReloadWireButton | secondZoomButton | burstViewButton));
        CHECK(wire(both | held).buttons == (held | useReloadWireButton));
        CHECK(wire(use | held, true).buttons == (held | useReloadWireButton | secondZoomButton));
        CHECK(wire(use | held | burstViewButton, true).buttons ==
              (held | useReloadWireButton | secondZoomButton | burstViewButton));
    }
    for (const auto zoom : {aimButton, aimButton | secondZoomButton}) {
        CHECK(wire(use | zoom).buttons == (zoom | useReloadWireButton | burstViewButton));
        CHECK(wire(use | zoom, true).buttons == zoom);
        CHECK(wire(reloadButton | zoom).buttons == (zoom | useReloadWireButton));
        CHECK(wire(zoom).buttons == zoom);
    }
    for (const auto button : {use, reloadButton}) {
        CHECK((wire(button).buttons & useReloadWireButton) != 0);
        CHECK(requested_zoom(wire(button).buttons) == 0);
    }
    CHECK_FALSE(reloads(use));
    CHECK(reloads(reloadButton));
}

TEST_CASE("Move queue timing preserves original arrival and one-shots across redundant packets")
{
    MoveQueue queue;
    MoveQueueTiming timing;
    MoveBatch packet;
    packet.count = 3;
    packet.moves[0].tick = 103;
    packet.moves[0].buttons = static_cast<std::uint32_t>(MoveButton::jump) | reloadButton;
    packet.moves[0].shotCount = 1;
    packet.views[0][0] = ShotView{95, 7, 2, 1};
    packet.moves[1].tick = 99;
    packet.moves[2].tick = 100 + maxMoveLead;
    queue.insert(100, packet, &timing);
    REQUIRE(timing.acceptedCommands == 1);
    CHECK(timing.lateCommands == 1);
    CHECK(timing.tooEarlyCommands == 1);
    CHECK(timing.maxAcceptedLeadTicks == 3);

    // A later retransmission must not change the original accepted shot or residence.
    packet.count = 1;
    packet.moves[0].shotCount = 0;
    packet.views[0][0].reset();
    queue.insert(101, packet, &timing);
    CHECK(timing.duplicateCommands == 1);

    ShotViews views;
    bool fresh = true;
    CHECK(queue.take(102, &views, &fresh, &timing).shotCount == 0);
    CHECK_FALSE(fresh);
    const auto applied = queue.take(103, &views, &fresh, &timing);
    CHECK(fresh);
    CHECK(applied.tick == 103);
    CHECK(applied.shotCount == 1);
    CHECK((applied.buttons & reloadButton) != 0);
    REQUIRE(views[0]);
    CHECK(views[0]->tick == 95);
    CHECK(views[0]->fraction == 7);
    CHECK(timing.appliedCommands == 1);
    CHECK(timing.lastResidenceTicks == 3);
    CHECK(timing.maxResidenceTicks == 3);
    CHECK(timing.totalResidenceTicks == 3);

    const auto held = queue.take(104, &views, &fresh, &timing);
    CHECK_FALSE(fresh);
    CHECK(held.shotCount == 0);
    CHECK((held.buttons & (static_cast<std::uint32_t>(MoveButton::jump) | reloadButton)) == 0);
    CHECK_FALSE(views[0]);
    CHECK(timing.heldTicks == 2);

    queue.reset(0);
    CHECK(queue.take(105).shotCount == 0);
    // Diagnostics live in the reporting window, not the queue; a round reset does
    // not cause a duplicate sample or replay prior shot ticks.
    CHECK(timing.appliedCommands == 1);
}

TEST_CASE("Remote sampled authoritative age separates interpolation from latest receipt")
{
    const auto timing = remote_sample_age(103, 100, 32768, 15.0);
    REQUIRE(timing);
    CHECK(timing->behindNewestSnapshotTicks == doctest::Approx(2.5));
    CHECK(timing->newestSnapshotReceiveAgeMs == doctest::Approx(15.0));
    CHECK_FALSE(remote_sample_age(103, 104, 0, 5));
    CHECK_FALSE(remote_sample_age(103, 103, 1, 5));
    CHECK_FALSE(remote_sample_age(103, 102, 0, -1));

    const auto room = random_tag();
    Tag key{};
    auto [client, ignored] = av::net::test::connect_client("test-secret", room, 77, key);
    CHECK_FALSE(client.remote_sample_timing({1, 0, 1, 1}));
    const auto receive = [&](Tick tick, std::uint64_t sequence) {
        Snapshot state{tick};
        state.players[0] = {77, 0.0, 0.0};
        state.players[1] = {78, 0.0, 0.0};
        client.receive(seal(Kind::snapshot, {77, sequence, 0}, encode_snapshot(state, 0, {}), key), tick);
    };
    receive(100, 2);
    receive(103, 3);
    const auto measured = client.remote_sample_timing({101, 32768, 3, 2});
    REQUIRE(measured);
    CHECK(measured->behindNewestSnapshotTicks == doctest::Approx(1.5));
    CHECK(measured->newestSnapshotReceiveAgeMs >= 0);
    CHECK_FALSE(client.remote_sample_timing({99, 0, 3, 2}));
    CHECK_FALSE(client.remote_sample_timing({101, 0, 4, 2}));
    client.reconnect(issue_token("test-secret", room, 1030));
    CHECK_FALSE(client.remote_sample_timing({101, 32768, 3, 2}));
}

TEST_CASE("Experimental excess lead clock requires recurring fresh evidence and expires")
{
    ExperimentalMoveLeadRecovery recovery;
    recovery.observe(100, 10, 12, true);
    CHECK(recovery.clock_rate(100) == 0.75);
    recovery.observe(100, 11, 12, true); // same-tick delivery burst
    CHECK(recovery.clock_rate(100) == 0.75);
    recovery.observe(101, 12, 12, true);
    CHECK(recovery.clock_rate(101) == 0.5);
    recovery.observe(102, 12, 13, true); // duplicate ACK cannot extend feedback
    CHECK(recovery.clock_rate(105) == 0.5);
    CHECK(recovery.clock_rate(106) == 1.0);
    recovery.observe(110, 13, 12, true);
    CHECK(recovery.clock_rate(110) == 0.75); // expired evidence
    recovery.observe(111, 14, 7, true);
    CHECK(recovery.clock_rate(111) == 0.75);
    recovery.observe(112, 15, 6, true);
    CHECK(recovery.clock_rate(112) == 1.0);
    recovery.observe(113, 16, 11, false); // round/map reset, no eligible gameplay
    CHECK(recovery.clock_rate(113) == 1.0);

    // Deterministic idealized burst: queue debt reduces by one per server tick
    // and replenishes at the sampling rate. The severe candidate drains faster
    // without any tick deletion; this is a model, not measured network latency.
    double legacyDebt = 10, candidateDebt = 10;
    recovery.observe(200, 20, 12, true);
    recovery.observe(201, 21, 12, true);
    for (unsigned i = 0; i < 4; ++i) {
        legacyDebt -= 1.0 - 0.75;
        candidateDebt -= 1.0 - recovery.clock_rate(201 + i);
    }
    CHECK(legacyDebt == doctest::Approx(9.0));
    CHECK(candidateDebt == doctest::Approx(8.0));
}


TEST_CASE("Negotiated nominal cadence phase survives snapshot encoding and rebasing to another gun tick")
{
    namespace sim = av::sim;
    const auto dir = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/rulesets";
    const auto weapons = sim::WeaponRules::load(dir / "upstream-weapons.json", dir / "upstream.json");
    const auto rules = PlayerLoadoutRules::load(dir / "player-loadout.json");
    for (const auto* id : {"vandal", "phantom", "warden", "spectre"}) {
        CAPTURE(id);
        CombatLoadout authoritative(weapons, rules), predicted(weapons, rules);
        authoritative.reset(id);
        predicted.reset(id);
        sim::ShotRandom rng(7), peerRng(7);
        sim::PlayerState player;
        sim::PlayerInput fire;
        fire.shotCount = 1;
        for (int i = 0; i < 256; ++i)
            (void)authoritative.advance({}, player, {}, rng, false);
        int seen = 0;
        for (int i = 0; i < 1024 && seen < 4; ++i)
            if (authoritative.advance(fire, player, {}, rng, false, nullptr, {}, true)) ++seen;
        REQUIRE(seen == 4);
        const auto state = authoritative.snapshot();
        REQUIRE(state.nominalPhase.has_value());
        Snapshot snapshot{123};
        snapshot.players[0].id = 71;
        snapshot.players[0].weapon = state;
        const SnapshotHistory history;
        const auto legacy = encode_snapshot(snapshot, 0, history);
        Reader legacyReader(legacy);
        const auto legacyDecoded = decode_snapshot(legacyReader, history);
        REQUIRE(legacyDecoded);
        CHECK_FALSE(legacyDecoded->players[0].weapon.nominalPhase.has_value());
        const auto encoded = encode_snapshot(snapshot, 0, history, 0, {}, nullptr, GameProtocol::current, true, true);
        Reader reader(encoded);
        const auto decoded = decode_snapshot(reader, history);
        REQUIRE(decoded);
        CHECK(decoded->players[0].weapon.nominalPhase == state.nominalPhase);
        predicted.restore(decoded->players[0].weapon);
        REQUIRE(predicted.snapshot().nominalPhase == state.nominalPhase);
        REQUIRE(predicted.gun().tick != authoritative.gun().tick);
        for (int i = 0; i < 100; ++i) {
            const bool a = authoritative.advance(fire, player, {}, rng, false, nullptr, {}, true).has_value();
            const bool b = predicted.advance(fire, player, {}, peerRng, false, nullptr, {}, true).has_value();
            CHECK(a == b);
            CHECK(authoritative.snapshot().nominalPhase == predicted.snapshot().nominalPhase);
            CHECK(authoritative.snapshot().magazine == predicted.snapshot().magazine);
            // Rebase frequently, not just once at the beginning of a spray.
            predicted.restore(authoritative.snapshot());
        }
    }
}


TEST_CASE("Parity cadence capability requires negotiated welcome; old peers remain legacy")
{
    for (const bool supported : {false, true}) {
        const auto token = issue_token("test-secret", random_tag(), 600);
        Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; });
        const auto hello = client.step(0, {});
        Reader helloReader(hello);
        REQUIRE(read_kind(helloReader) == Kind::hello);
        Challenge proof{};
        REQUIRE(helloReader.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        client.receive(challenge.data, 0);
        CHECK_FALSE(client.parity_state_supported());
        const auto connect = client.step(1, {});
        REQUIRE(connect.size() >= 9);
        CHECK(static_cast<std::uint8_t>(connect[connect.size() - 9]) == doorDamageConnect);
        const auto key = session_key(proof, token);
        Writer welcome;
        write_welcome(welcome, 10, 0);
        client.receive(seal(Kind::welcome, {77, 1, shotAimCapability |
            (supported ? parityStateCapability : 0)}, welcome.data, key), 1);
        CHECK(client.parity_state_supported() == supported);
    }
}

TEST_CASE("Static door breakage requires its own welcome capability")
{
    for (const bool supported : {false, true}) {
        const auto token = issue_token("test-secret", random_tag(), 600);
        Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; });
        client.request_static_door_breakage();
        const auto hello = client.step(0, {});
        Reader helloReader(hello);
        REQUIRE(read_kind(helloReader) == Kind::hello);
        Challenge proof{};
        REQUIRE(helloReader.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        client.receive(challenge.data, 0);
        CHECK_FALSE(client.static_door_breakage_supported());
        const auto connect = client.step(1, {});
        REQUIRE(connect.size() >= 9);
        CHECK(static_cast<std::uint8_t>(connect[connect.size() - 9]) == staticDoorBreakageConnect);
        if (!supported) {
            const auto retry = client.step(17, {});
            REQUIRE(retry.size() >= 9);
            CHECK(static_cast<std::uint8_t>(retry[retry.size() - 9]) == staticDoorBreakageConnect);
            const auto fallback = client.step(33, {});
            REQUIRE(fallback.size() >= 9);
            CHECK(static_cast<std::uint8_t>(fallback[fallback.size() - 9]) == doorDamageConnect);
        }
        const auto key = session_key(proof, token);
        Writer welcome;
        write_welcome(welcome, 10, 0);
        client.receive(seal(Kind::welcome, {77, 1, doorDamageCapability |
            (supported ? staticDoorBreakageCapability : 0)}, welcome.data, key), supported ? 1 : 33);
        REQUIRE(client.status() == Client::Status::connected);
        CHECK(client.static_door_breakage_supported() == supported);
    }
}

TEST_CASE("Neon slide capability is negotiated and retries older feature levels")
{
    for (const bool supported : {false, true}) {
        const auto token = issue_token("test-secret", random_tag(), 600);
        Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; });
        const auto helloPacket = client.step(0, {});
        Reader hello(helloPacket);
        REQUIRE(read_kind(hello) == Kind::hello);
        Challenge proof{};
        REQUIRE(hello.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        client.receive(challenge.data, 0);
        CHECK_FALSE(client.neon_slide_accuracy_supported());
        CHECK_FALSE(client.deathmatch_reports_supported());
        for (const auto [tick, feature] : {std::pair{1, doorDamageConnect}, {17, doorDamageConnect},
                 {33, dmKillActorsConnect}, {49, dmKillActorsConnect},
                 {65, dmReportConnect}, {81, dmReportConnect},
                 {97, neonSlideAccuracyConnect}, {113, neonSlideAccuracyConnect}}) {
            const auto attempt = client.step(tick, {});
            REQUIRE(attempt.size() >= 9);
            CHECK(static_cast<std::uint8_t>(attempt[attempt.size() - 9]) == feature);
        }
        if (!supported) {
            const auto fallback = client.step(129, {});
            REQUIRE(fallback.size() >= 9);
            CHECK(static_cast<std::uint8_t>(fallback[fallback.size() - 9]) == dmPresentationConnect);
        }
        const auto key = session_key(proof, token);
        Writer welcome;
        write_welcome(welcome, 10, 0);
        client.receive(seal(Kind::welcome, {77, 1, shotAimCapability | parityStateCapability |
            observedViewCapability | dmPresentationCapability |
            (supported ? neonSlideAccuracyCapability : 0)}, welcome.data, key), 129);
        REQUIRE(client.status() == Client::Status::connected);
        CHECK(client.neon_slide_accuracy_supported() == supported);
        CHECK_FALSE(client.deathmatch_reports_supported());
        client.reconnect(token);
        CHECK_FALSE(client.neon_slide_accuracy_supported());
    }
}

TEST_CASE("Deathmatch snapshots carry names, walls and door damage together")
{
    Snapshot state{10};
    state.generation = 1;
    state.deathmatchActive = true;
    auto& duel = state.duel.emplace();
    duel.slot = 0;
    duel.mapGeneration = 1;
    state.players[0].id = 77;
    PlayerState other{};
    other.id = 88;
    other.weapon.slot = 1;
    state.deathmatch = {{other, 1, false, false, 0, 0, DeathmatchPresentation{"vandal", "", "", "Ryan"}, 27}};
    state.deathmatchWalls = DeathmatchWallState{1, 2, 1, {}};
    state.doorDamage = {0, 255};
    state.extraMapDoors = {18432};
    const auto bytes = encode_snapshot(state, 0, {}, 0, {}, nullptr, GameProtocol::current,
                                       true, false, false, false, true, true);
    Reader reader(bytes);
    const auto read = decode_snapshot(reader, {});
    REQUIRE(read);
    CHECK(reader.rest.empty());
    REQUIRE(read->deathmatch.size() == 1);
    REQUIRE(read->deathmatch[0].presentation);
    CHECK(read->deathmatch[0].presentation->name == "Ryan");
    CHECK(read->deathmatch[0].pingMs == state.deathmatch[0].pingMs);
    CHECK(read->deathmatchWalls == state.deathmatchWalls);
    CHECK(read->doorDamage == state.doorDamage);
    CHECK(read->extraMapDoors == state.extraMapDoors);
}

TEST_CASE("Door damage snapshots send full state, inherit only acknowledged state and clear it")
{
    SnapshotHistory history;
    Snapshot state{1};
    state.generation = 7;
    state.doorDamage = {0, 255};
    state.extraMapDoors = {18432};
    const auto read = [&](const std::string& bytes) {
        Reader reader(bytes);
        auto snapshot = decode_snapshot(reader, history);
        CHECK(reader.rest.empty());
        REQUIRE(snapshot);
        return *snapshot;
    };
    auto packet = encode_snapshot(state, 0, history);
    CHECK(packet.starts_with("AVDR1"));
    CHECK(read(packet).doorDamage == state.doorDamage);
    history.save(2, state);
    ++state.tick;
    packet = encode_snapshot(state, 2, history);
    CHECK_FALSE(packet.starts_with("AVDR1"));
    const auto inherited = read(packet);
    CHECK(inherited.doorDamage == state.doorDamage);
    CHECK(inherited.extraMapDoors == state.extraMapDoors);
    state.doorDamage.clear();
    state.extraMapDoors.clear();
    packet = encode_snapshot(state, 2, history);
    CHECK(packet.starts_with("AVDR1"));
    CHECK(read(packet).doorDamage.empty());
    ++state.generation;
    packet = encode_snapshot(state, 2, history);
    CHECK_FALSE(packet.starts_with("AVDR1"));
    CHECK(read(packet).doorDamage.empty());
}

TEST_CASE("AV23 levels 11 through 13 deliver compatible Deathmatch snapshots")
{
    for (const auto feature : {dmReportConnect, dmKillActorsConnect, doorDamageConnect}) {
        CAPTURE(feature);
        const bool hasActors = feature >= dmKillActorsConnect;
        const bool hasDoors = feature == doorDamageConnect;
        const auto token = issue_token("test-secret", random_tag(), 600);
        Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; });
        const auto helloPacket = client.step(0, {});
        Reader hello(helloPacket);
        REQUIRE(read_kind(hello) == Kind::hello);
        Challenge proof{};
        REQUIRE(hello.get(proof.nonce));
        proof.cookie = random_tag();
        auto challenge = message(Kind::challenge);
        challenge.put(proof.nonce);
        challenge.put(proof.cookie);
        client.receive(challenge.data, 0);

        // Model older servers by ignoring connect attempts above their feature level.
        Tick tick = 1;
        for (; tick <= 65; tick += 16) {
            const auto connect = client.step(tick, {});
            REQUIRE(connect.size() >= 9);
            const auto offered = static_cast<std::uint8_t>(connect[connect.size() - 9]);
            if (offered == feature) break;
            REQUIRE(offered > feature);
        }
        REQUIRE(tick <= 65);
        const auto key = session_key(proof, token);
        Writer welcome;
        write_welcome(welcome, 10, 0);
        const auto capabilities = dmPresentationCapability | dmReportCapability |
            (hasActors ? dmKillActorsCapability : 0) | (hasDoors ? doorDamageCapability : 0);
        client.receive(seal(Kind::welcome, {77, 1, capabilities}, welcome.data, key), tick);
        REQUIRE(client.status() == Client::Status::connected);

        Snapshot state{10};
        state.generation = 1;
        state.deathmatchActive = true;
        state.duel.emplace().slot = 0;
        state.players[0].id = 77;
        if (hasDoors) {
            state.doorDamage = {255};
            state.extraMapDoors = {18432};
        }
        KillEvent kill{.killer = 0, .victim = 1};
        if (hasActors) kill.deathmatch = DeathmatchKillActors{.killer = 77, .victim = 88};
        const std::array events{RoomEvent{1, 10, 0, 1, kill}};
        const auto bytes = encode_snapshot(state, 0, {}, 0, events);
        const auto killPrefix = bytes.find("AVDK1");
        const auto doorPrefix = bytes.find("AVDR1");
        CHECK((killPrefix != std::string::npos) == hasActors);
        CHECK((doorPrefix != std::string::npos) == hasDoors);
        if (hasDoors) CHECK(killPrefix < doorPrefix);

        client.receive(seal(Kind::snapshot, {77, 2, 0}, bytes, key), tick + 1);
        CHECK(client.latest().tick == state.tick);
        CHECK(client.latest().doorDamage == state.doorDamage);
        CHECK(client.latest().extraMapDoors == state.extraMapDoors);
        const auto delivered = client.take_events(tick + 1);
        REQUIRE(delivered.size() == 1);
        CHECK(std::get<KillEvent>(delivered.front().payload).deathmatch == kill.deathmatch);
    }
}

TEST_CASE("Deathmatch barrier clients retry the older connection feature")
{
    const auto token = issue_token("test-secret", random_tag(), 600);
    Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; });
    client.request_deathmatch_boundary();
    const auto packet = client.step(0, {});
    Reader hello(packet);
    REQUIRE(read_kind(hello) == Kind::hello);
    Challenge proof{};
    REQUIRE(hello.get(proof.nonce));
    proof.cookie = random_tag();
    auto challenge = message(Kind::challenge);
    challenge.put(proof.nonce);
    challenge.put(proof.cookie);
    client.receive(challenge.data, 0);
    for (const auto [tick, feature] : {std::pair{1, deathmatchAssistsConnect}, {17, deathmatchAssistsConnect},
             {33, deathmatchDoorsConnect}, {49, deathmatchDoorsConnect},
             {65, dmNamesConnect}, {81, dmNamesConnect}, {97, deathmatchBoundaryConnect},
             {113, deathmatchBoundaryConnect}, {129, doorDamageConnect}, {145, doorDamageConnect},
             {161, dmKillActorsConnect}, {177, dmKillActorsConnect}, {193, dmReportConnect},
             {209, dmReportConnect}, {225, neonSlideAccuracyConnect}}) {
        const auto connect = client.step(tick, {});
        REQUIRE(connect.size() >= 9);
        CHECK(static_cast<std::uint8_t>(connect[connect.size() - 9]) == feature);
    }
    Writer welcome;
    write_welcome(welcome, 10, 0);
    client.receive(seal(Kind::welcome, {77, 1, parityStateCapability | neonSlideAccuracyCapability},
        welcome.data, session_key(proof, token)), 225);
    CHECK(client.status() == Client::Status::connected);
    CHECK(client.neon_slide_accuracy_supported());
}

TEST_CASE("Reusable client event drain keeps delivery order and clears output without reallocating")
{
    const auto room = random_tag();
    Tag key{};
    auto [client, ignored] = av::net::test::connect_client("test-secret", room, 77, key);
    Snapshot state{1};
    state.generation = 1;
    state.players[0].id = 77;
    const std::array<RoomEvent, 2> events{{
        {1, 1, 0, 1, PhaseEvent{DuelPhase::fight}},
        {2, 1, 0, 1, VoteEvent{1}}
    }};
    const auto payload = encode_snapshot(state, 0, {}, 0, events);
    client.receive(seal(Kind::snapshot, {77, 2, 0}, payload, key), 1);
    std::vector<RoomEvent> out;
    out.reserve(16);
    const auto capacity = out.capacity();
    client.take_events(1, out);
    REQUIRE(out.size() == 2);
    CHECK(out[0] == events[0]);
    CHECK(out[1] == events[1]);
    CHECK(out.capacity() == capacity);
    client.take_events(1, out);
    CHECK(out.empty());
    CHECK(out.capacity() == capacity);
    CHECK(client.take_events(1).empty());
}

TEST_CASE("Map ready acknowledgements cannot leak to new pods with a reused load id")
{
    Tag key{};
    auto [client, ignored] = av::net::test::connect_client("test-secret", random_tag(), 77, key);
    const auto receive = [&](Tick tick, std::uint32_t generation, const char* map) {
        Snapshot state{tick};
        state.players[0].id = 77;
        state.generation = generation;
        auto& duel = state.duel.emplace();
        duel.phase = DuelPhase::loading;
        duel.loadId = 1;
        duel.mapGeneration = 1;
        duel.map = "ascent";
        duel.loadingMap = map;
        client.receive(seal(Kind::snapshot, {77, tick + 1, 0}, encode_snapshot(state, 0, {}), key), tick);
        REQUIRE(client.latest().duel);
        REQUIRE(client.latest().generation == generation);
    };
    const auto control = [&](Tick tick) {
        const auto packet = client.step(tick, {});
        Header opened;
        Reader payload("");
        REQUIRE(open(Kind::input, packet, key, opened, payload));
        const auto decoded = decode_moves(payload);
        REQUIRE(decoded);
        return decoded->control;
    };
    receive(1, 10, "ascent");
    client.map_ready(1);
    CHECK(control(2) == DuelControl::mapReady);
    receive(3, 11, "ascent"); // New same-map pod, same load id.
    CHECK(control(4) == DuelControl::none);
    client.map_ready(1);
    CHECK(control(5) == DuelControl::mapReady);
    receive(6, 11, "plummet"); // New target on reused id.
    CHECK(control(7) == DuelControl::none);
    client.map_ready(1, false);
    CHECK(control(8) == DuelControl::mapFailed);
    client.map_ready(0);
    CHECK(control(9) == DuelControl::none);
}

TEST_CASE("Map load identity does not alias consecutive arena pods")
{
    const aimval::MapLoadIdentity a{1, 1, 10, "ascent", "ascent"};
    const aimval::MapLoadIdentity b{1, 1, 11, "abyss", "ascent"};
    const aimval::MapLoadIdentity c{1, 1, 11, "ascent", "ascent"};
    CHECK(a != b);
    CHECK(a != c);
    CHECK(a.acknowledges(1, 1, 10, "ascent", "ascent"));
    CHECK_FALSE(a.acknowledges(1, 1, 11, "ascent", "ascent"));
    CHECK_FALSE(a.acknowledges(1, 1, 10, "abyss", "ascent"));
    CHECK_FALSE(a.acknowledges(1, 2, 10, "ascent", "ascent"));
    CHECK(a.commits_to(1, 1, 11, "ascent")); // Initial/same-map arena.
    CHECK_FALSE(a.commits_to(1, 1, 12, "ascent")); // Later pod.
    CHECK(b.commits_to(1, 2, 12, "abyss")); // Duel map change.
    CHECK_FALSE(b.commits_to(1, 1, 12, "ascent")); // Fallback to previous map.
    CHECK_FALSE(b.commits_to(1, 1, 12, "abyss")); // Invalid map generation.
    const aimval::MapLoadIdentity dm{4, 4, 10, "abyss", ""};
    CHECK(dm.commits_to(4, 4, 10, "abyss")); // DM personalized map arrives on spawn.
    CHECK(aimval::authoritative_map_recovery_matches(false, "abyss", 5, "abyss", 5));
    CHECK_FALSE(aimval::authoritative_map_recovery_matches(true, "abyss", 5, "abyss", 5));
    CHECK_FALSE(aimval::authoritative_map_recovery_matches(false, "ascent", 5, "abyss", 5));
    CHECK_FALSE(aimval::authoritative_map_recovery_matches(false, "abyss", 6, "abyss", 5));
    CHECK_FALSE(aimval::map_layers_agree("abyss", "ascent", "ascent"));
    CHECK_FALSE(aimval::map_layers_agree("ascent", "ascent", "abyss"));
    CHECK(aimval::map_layers_agree("ascent", "ascent", "ascent"));
}

TEST_CASE("Hush concuss minimap suppression belongs to the viewed victim only")
{
    ArenaKits kits;
    kits.seats[0].agent = av::sim::AgentId::hush;
    kits.seats[1].agent = av::sim::AgentId::jett;
    kits.seats[1].hushConcussed = true;
    CHECK_FALSE(viewed_hush_concussed(kits, 0, false, {}, false));
    CHECK(viewed_hush_concussed(kits, 1, false, {}, false));

    std::optional<DuelState> observed;
    observed.emplace().slot = 1;
    CHECK(viewed_hush_concussed(kits, 1, true, observed, true));
    CHECK_FALSE(viewed_hush_concussed(kits, 1, true, observed, false));
    CHECK_FALSE(viewed_hush_concussed(kits, 1, true, {}, true));
    observed->slot = 0;
    CHECK_FALSE(viewed_hush_concussed(kits, 1, true, observed, true));
    CHECK_FALSE(viewed_hush_concussed(kits, 0, true, observed, true));
    kits.seats[1].hushConcussed = false;
    observed->slot = 1;
    CHECK_FALSE(viewed_hush_concussed(kits, 1, true, observed, true));
}
