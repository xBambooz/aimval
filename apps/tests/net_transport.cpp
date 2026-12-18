#include "av/net/client.hpp"
#include "av/net/transport.hpp"
#include "av/net/lobby_protocol.hpp"
#include "../server/status.hpp"

#include <doctest/doctest.h>

#include <limits>
#include <thread>
#include <vector>

using namespace av::net;

TEST_CASE("lobby preflight requires all three matching protocol versions")
{
    const nlohmann::json current{{"ok", true}, {"lobbyApiVersion", 2},
        {"gameUdpVersion", "AV21"}, {"adminProtocolVersion", "AV3"}};
    CHECK_NOTHROW(require_lobby_protocols(current));

    const char* message = "Update AimVal to join";
    CHECK_THROWS_WITH(require_lobby_protocols(nullptr), message);
    CHECK_THROWS_WITH(require_lobby_protocols({{"ok", true}}), message);
    const nlohmann::json mismatches{
        {"lobbyApiVersion", 1}, {"gameUdpVersion", "AV4"}, {"adminProtocolVersion", "AV1"}};
    for (const auto& [field, value] : mismatches.items()) {
        auto health = current;
        health[field] = value;
        CHECK_THROWS_WITH(require_lobby_protocols(health), message);
        health[field] = nullptr;
        CHECK_THROWS_WITH(require_lobby_protocols(health), message);
    }
}

TEST_CASE("UDP transport separates game and admin versions")
{
    const auto status = av::server::status_json({}, "0.1.0", "abc123", 0, std::chrono::seconds(0));
    CHECK(status.at("gameUdpVersion") == "AV21");
    CHECK(status.at("adminProtocolVersion") == "AV3");
    CHECK(status.at("movementRuleset") == "valorant");
    for (const auto [prefix, kind] : {std::pair{"AV21", Kind::hello},
                                      std::pair{"AV3", Kind::adminHello}}) {
        std::string legacy(prefix);
        legacy.push_back(static_cast<char>(kind));
        CHECK(message(kind).data == legacy);
        Reader current(legacy);
        CHECK(read_kind(current) == kind);
    }
    for (const std::string_view prefix : {"AV8", "AV9", "AV10", "AV11", "AV13"}) {
        auto legacy = std::string(prefix) + static_cast<char>(Kind::hello);
        Reader mismatch(legacy);
        CHECK_FALSE(read_kind(mismatch).has_value());
    }
}

TEST_CASE("UDP cookie is bound to datagram source, purpose, server and lifetime")
{
    const auto endpoint = UdpSocket::resolve("127.0.0.1", 5700);
    const auto nonce = random_tag();
    const Cookies cookies;
    constexpr Tick issued = 511;
    const Challenge proof{nonce, cookies.issue(endpoint, nonce, issued, Kind::hello)};
    CHECK(cookies.verify(endpoint, proof, issued, Kind::hello));
    CHECK(cookies.verify(endpoint, proof, issued + 1, Kind::hello));
    CHECK_FALSE(cookies.verify(endpoint, proof, issued + 513, Kind::hello));
    CHECK_FALSE(cookies.verify(endpoint, proof, issued, Kind::adminHello));
    CHECK_FALSE(cookies.verify({endpoint.ipv4, 5701}, proof, issued, Kind::hello));
    CHECK_FALSE(Cookies{}.verify(endpoint, proof, issued, Kind::hello));
}

TEST_CASE("authenticated UDP headers carry a sequence and ack with a replay window")
{
    const auto key = random_tag();
    auto packet = seal(Kind::input, {12, 100, 75}, "inputs", key);
    Header header;
    Reader payload({});
    REQUIRE(open(Kind::input, packet, key, header, payload));
    CHECK(header.session == 12);
    CHECK(header.sequence == 100);
    CHECK(header.ack == 75);
    CHECK(payload.rest == "inputs");
    CHECK_FALSE(open(Kind::snapshot, packet, key, header, payload));
    packet.back() ^= 1;
    CHECK_FALSE(open(Kind::input, packet, key, header, payload));
    CHECK_THROWS(static_cast<void>(
        seal(Kind::input, {12, 100, 75}, std::string(maxDatagram, 'a'), key)));

    ReceiveWindow window;
    CHECK_FALSE(window.accept(0));
    CHECK(window.accept(100));
    CHECK(window.accept(98));
    CHECK_FALSE(window.accept(98));
    CHECK(window.accept(37));
    CHECK_FALSE(window.accept(36));
    CHECK(window.accept(164));
    CHECK_FALSE(window.accept(100));
}

TEST_CASE("UDP batch send keeps every datagram whole and in order")
{
    using namespace std::chrono_literals;
    const UdpSocket sender;
    std::array<UdpSocket, 2> receivers;
    for (auto& receiver : receivers) receiver.bind(0, true);
    std::vector<Datagram> packets;
    std::array<std::vector<std::string>, 2> expected;
    // Runs of one to three packets per player, with the second shorter, equal and longer.
    const std::array<std::size_t, 6> sizes{900, 200, 200, 64, maxDatagram, 1};
    for (std::size_t i = 0; i < 90; ++i) {
        const std::size_t to = i / 3 % 2;
        std::string bytes(sizes[i % sizes.size()], static_cast<char>('!' + i));
        expected[to].push_back(bytes);
        packets.push_back({UdpSocket::resolve("127.0.0.1", receivers[to].port()), std::move(bytes)});
    }
    sender.send(std::span<const Datagram>(packets));
    sender.send(std::span<const Datagram>{});

    std::array<char, maxDatagram> buffer{};
    UdpEndpoint from{};
    for (std::size_t to = 0; to < receivers.size(); ++to) {
        std::vector<std::string> received;
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (received.size() < expected[to].size() && std::chrono::steady_clock::now() < deadline) {
            if (const auto packet = receivers[to].receive(buffer, from)) received.emplace_back(*packet);
            else std::this_thread::sleep_for(1ms);
        }
        CHECK(received == expected[to]);
    }
}

TEST_CASE("short and truncated UDP status requests elicit no reply")
{
    using namespace std::chrono_literals;
    const UdpSocket client;
    UdpSocket server;
    server.bind(0, true);
    const auto endpoint = UdpSocket::resolve("127.0.0.1", server.port());
    auto oversized = std::string(av::server::statusQuery);
    oversized.push_back('\0');
    REQUIRE(client.send(endpoint, av::server::statusPrefix));
    REQUIRE(client.send(endpoint, oversized));
    REQUIRE(client.send(endpoint, av::server::statusQuery));

    std::array<char, maxDatagram> buffer{};
    UdpEndpoint from{};
    int statuses = 0;
    std::vector<std::string> replies;
    const auto deadline = std::chrono::steady_clock::now() + 200ms;
    while (std::chrono::steady_clock::now() < deadline) {
        av::server::handle_status_requests(server, [&] {
            ++statuses;
            return std::string{"{\"status\":\"ready\"}"};
        });
        while (const auto reply = client.receive(buffer, from)) {
            CHECK(from == endpoint);
            replies.emplace_back(*reply);
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(statuses == 1);
    REQUIRE(replies.size() == 1);
    CHECK(replies.front() == "{\"status\":\"ready\"}");
}

TEST_CASE("UDP transport rejects truncated headers, unknown kinds and version mismatches")
{
    {
        std::string validKind(gameUdpVersion);
        validKind.push_back(static_cast<char>(Kind::hello));
        Reader intact(validKind);
        CHECK(read_kind(intact) == Kind::hello);
        CHECK(intact.rest.empty());
    }

    for (const std::string_view truncated : {"", "A", "AV", "AV2", "AV21", "AV3"}) {
        Reader r(truncated);
        CHECK_FALSE(read_kind(r).has_value());
        CHECK(r.rest == truncated);
    }

    // Unknown Kind bytes (0, 31, 32, 34, 255) on both game and admin prefixes.
    for (const auto prefix : {gameUdpVersion, adminProtocolVersion}) {
        for (const std::uint8_t badKind : {std::uint8_t{0}, std::uint8_t{31}, std::uint8_t{32},
                                            std::uint8_t{34}, std::uint8_t{255}}) {
            std::string wire(prefix);
            wire.push_back(static_cast<char>(badKind));
            Reader r(wire);
            CHECK_FALSE(read_kind(r).has_value());
        }
    }

    // Cross-version kind/prefix combinations must fail.
    {
        std::string gameOnAdmin(adminProtocolVersion);
        gameOnAdmin.push_back(static_cast<char>(Kind::hello));
        Reader r1(gameOnAdmin);
        CHECK_FALSE(read_kind(r1).has_value());

        std::string adminOnGame(gameUdpVersion);
        adminOnGame.push_back(static_cast<char>(Kind::adminHello));
        Reader r2(adminOnGame);
        CHECK_FALSE(read_kind(r2).has_value());
    }

    // Oversized datagram (> maxDatagram) fails read_kind.
    {
        std::string oversized(gameUdpVersion);
        oversized.push_back(static_cast<char>(Kind::hello));
        oversized.resize(maxDatagram + 1, '\0');
        Reader r(oversized);
        CHECK_FALSE(read_kind(r).has_value());
    }

    // read_challenge accepts 32-byte bodies and rejects any other length while preserving Reader::rest.
    {
        const std::string validChallenge(32, 'x');
        Reader intact(validChallenge);
        CHECK(read_challenge(intact).has_value());
        CHECK(intact.rest.empty());
    }
    for (const std::size_t len : {std::size_t{0}, std::size_t{31}, std::size_t{33}}) {
        const std::string body(len, 'x');
        Reader r(body);
        CHECK_FALSE(read_challenge(r).has_value());
        CHECK(r.rest == body);
    }

    // open rejects truncated packets, unknown kind bytes and mismatched headers.
    const Tag key = random_tag();
    const auto valid = seal(Kind::input, {1, 2, 3}, "ok", key);
    Header hdr{};
    Reader body({});
    REQUIRE(open(Kind::input, valid, key, hdr, body));
    REQUIRE(valid.size() >= sealedOverhead);
    for (std::size_t len = 0; len < sealedOverhead; ++len) {
        CHECK_FALSE(open(Kind::input, std::string_view(valid).substr(0, len), key, hdr, body));
    }
    auto badKindPacket = valid;
    REQUIRE(badKindPacket.size() > gameUdpVersion.size());
    badKindPacket[gameUdpVersion.size()] = 31;
    CHECK_FALSE(open(Kind::input, badKindPacket, key, hdr, body));
}

TEST_CASE("Client receive rejects malformed post-auth welcome, kit, roster and snapshot bodies")
{
    const auto token = issue_token("test-secret", arenaRoomId, 600);
    Client client(token, [](PlayerState state, const av::sim::PlayerInput&) { return state; });
    const auto helloPkt = client.step(0, {});
    Reader helloReader(helloPkt);
    REQUIRE(read_kind(helloReader) == Kind::hello);
    Tag nonce{};
    REQUIRE(helloReader.get(nonce));

    const Challenge proof{nonce, random_tag()};
    Writer challengeMsg = message(Kind::challenge);
    challengeMsg.put(proof.nonce);
    challengeMsg.put(proof.cookie);
    client.receive(challengeMsg.data, 0);
    const Tag key = session_key(proof, token);

    // Malformed welcome packets leave client in joining state.
    {
        Writer badSeat;
        write_welcome(badSeat, 10, static_cast<std::uint8_t>(roomCapacity));
        client.receive(seal(Kind::welcome, {77, 1, 0}, badSeat.data, key), 1);
        CHECK(client.status() == Client::Status::joining);

        Writer validWelcome;
        write_welcome(validWelcome, 10, 0);
        REQUIRE(validWelcome.data.size() > 1);
        auto truncated = validWelcome.data;
        truncated.resize(truncated.size() - 1);
        client.receive(seal(Kind::welcome, {77, 1, 0}, truncated, key), 1);
        CHECK(client.status() == Client::Status::joining);

        auto trailing = validWelcome.data;
        trailing.push_back('\x01');
        client.receive(seal(Kind::welcome, {77, 1, 0}, trailing, key), 1);
        CHECK(client.status() == Client::Status::joining);
    }

    // Complete handshake and establish snapshotAck_ == 2.
    {
        Writer validWelcome;
        write_welcome(validWelcome, 10, 0);
        client.receive(seal(Kind::welcome, {77, 1, 0}, validWelcome.data, key), 1);
        REQUIRE(client.status() == Client::Status::connected);
        REQUIRE(client.id() == 77);

        Snapshot initial{11};
        initial.players[0].id = 77;
        const auto snapBody = encode_snapshot(initial, 0, SnapshotHistory{});
        client.receive(seal(Kind::snapshot, {77, 2, 0}, snapBody, key), 2);
        REQUIRE(client.snapshot_count() == 1);
    }

    // Malformed Kind::arenaKit payloads (seq == snapshotAck_ == 2) are rejected.
    {
        client.receive(seal(Kind::arenaKit, {77, 2, 0}, "", key), 2);
        CHECK(client.kits().mask == 0);

        Writer reservedMask;
        reservedMask.put<std::uint8_t>(0x01);
        reservedMask.put<std::uint8_t>(0);
        reservedMask.put<std::uint8_t>(0);
        client.receive(seal(Kind::arenaKit, {77, 2, 0}, reservedMask.data, key), 2);
        CHECK(client.kits().mask == 0);

        Writer unselectedBit;
        unselectedBit.put<std::uint8_t>(0x02);
        unselectedBit.put<std::uint8_t>(0);
        unselectedBit.put<std::uint8_t>(2);
        client.receive(seal(Kind::arenaKit, {77, 2, 0}, unselectedBit.data, key), 2);
        CHECK(client.kits().mask == 0);

        Writer mismatchedEnabled;
        mismatchedEnabled.put<std::uint8_t>(0x02);
        mismatchedEnabled.put<std::uint8_t>(0);
        mismatchedEnabled.put<std::uint8_t>(1);
        mismatchedEnabled.put<std::uint8_t>(1); // seat 0 agent id = 1
        mismatchedEnabled.put<std::uint8_t>(0); // buttons
        mismatchedEnabled.put<std::uint32_t>(0); // enabled bit 0 is false while id != 0
        client.receive(seal(Kind::arenaKit, {77, 2, 0}, mismatchedEnabled.data, key), 2);
        CHECK(client.kits().mask == 0);

        // Positive control: valid Kind::arenaKit at the same sequence updates kits().
        Writer validKit;
        validKit.put<std::uint8_t>(0x02);
        validKit.put<std::uint8_t>(0);
        validKit.put<std::uint8_t>(1);
        for (std::size_t seat = 0; seat < roomCapacity; ++seat) {
            const std::uint8_t agentId = seat == 0 ? 1 : 0;
            validKit.put<std::uint8_t>(agentId);
            validKit.put<std::uint8_t>(0);
            validKit.put<std::uint32_t>(agentId != 0 ? 1u : 0u);
            for (int c = 0; c < 9; ++c) validKit.put<std::uint8_t>(0);
            for (int t = 0; t < 6; ++t) validKit.put<std::uint32_t>(0);
            validKit.put<std::uint8_t>(0);
            validKit.put<std::uint8_t>(0);
        }
        client.receive(seal(Kind::arenaKit, {77, 2, 0}, validKit.data, key), 2);
        CHECK(client.kits().mask == 0x02);
    }

    // Malformed Kind::arenaRoster payloads are rejected.
    {
        Writer badTotal;
        badTotal.put<std::uint8_t>(0);
        badTotal.put<std::uint8_t>(static_cast<std::uint8_t>(maxArenaCapacity + 1));
        client.receive(seal(Kind::arenaRoster, {77, 1, 0}, badTotal.data, key), 2);
        CHECK(client.roster().empty());

        Writer badStart;
        badStart.put<std::uint8_t>(1);
        badStart.put<std::uint8_t>(2);
        client.receive(seal(Kind::arenaRoster, {77, 1, 0}, badStart.data, key), 2);
        CHECK(client.roster().empty());

        auto writeRowHeader = [](Writer& w, std::uint64_t session) {
            w.put<std::uint64_t>(session);
            w.put<std::uint64_t>(0);
            w.put<std::uint64_t>(0);
            for (int i = 0; i < 8; ++i) w.put<std::uint32_t>(0);
            w.put<std::uint16_t>(0);
        };

        Writer zeroSession;
        zeroSession.put<std::uint8_t>(0);
        zeroSession.put<std::uint8_t>(1);
        writeRowHeader(zeroSession, 0);
        zeroSession.put<std::uint8_t>(0);
        client.receive(seal(Kind::arenaRoster, {77, 1, 0}, zeroSession.data, key), 2);
        CHECK(client.roster().empty());

        Writer badNameLen;
        badNameLen.put<std::uint8_t>(0);
        badNameLen.put<std::uint8_t>(1);
        writeRowHeader(badNameLen, 77);
        badNameLen.put<std::uint8_t>(10);
        badNameLen.data.push_back('a');
        client.receive(seal(Kind::arenaRoster, {77, 1, 0}, badNameLen.data, key), 2);
        CHECK(client.roster().empty());

        Writer badNameChar;
        badNameChar.put<std::uint8_t>(0);
        badNameChar.put<std::uint8_t>(1);
        writeRowHeader(badNameChar, 77);
        badNameChar.put<std::uint8_t>(1);
        badNameChar.data.push_back('\x01');
        client.receive(seal(Kind::arenaRoster, {77, 1, 0}, badNameChar.data, key), 2);
        CHECK(client.roster().empty());

        // Positive control: valid Kind::arenaRoster at the same sequence populates roster().
        Writer validRoster;
        validRoster.put<std::uint8_t>(0);
        validRoster.put<std::uint8_t>(1);
        writeRowHeader(validRoster, 77);
        validRoster.put<std::uint8_t>(7);
        validRoster.data.append("player1");
        client.receive(seal(Kind::arenaRoster, {77, 1, 0}, validRoster.data, key), 2);
        REQUIRE(client.roster().size() == 1);
        CHECK(client.roster()[0].name == "player1");
    }

    // Malformed Kind::snapshot bodies do not advance snapshot_count().
    {
        Snapshot badSnap{12};
        badSnap.players[0].id = 77;
        badSnap.players[0].movement.position.x = std::numeric_limits<double>::quiet_NaN();
        const auto nonFiniteBody = encode_snapshot(badSnap, 0, SnapshotHistory{});
        client.receive(seal(Kind::snapshot, {77, 3, 0}, nonFiniteBody, key), 3);
        CHECK(client.snapshot_count() == 1);

        client.receive(seal(Kind::snapshot, {77, 4, 0}, "short", key), 4);
        CHECK(client.snapshot_count() == 1);

        // Positive control: valid Kind::snapshot at a newer sequence advances snapshot_count().
        Snapshot validSnap{13};
        validSnap.players[0].id = 77;
        const auto validSnapBody = encode_snapshot(validSnap, 0, SnapshotHistory{});
        client.receive(seal(Kind::snapshot, {77, 5, 0}, validSnapBody, key), 5);
        CHECK(client.snapshot_count() == 2);
    }
}
