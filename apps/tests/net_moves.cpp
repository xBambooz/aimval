#include "av/net/moves.hpp"
#include "av/net/snapshots.hpp"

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
