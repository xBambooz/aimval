#include "av/net/snapshots.hpp"
#include "av/net/hit_attachment.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <random>

using namespace av::net;

TEST_CASE("Deathmatch barrier snapshot round trips and still decodes legacy snapshots")
{
    Snapshot view{12, {PlayerState{1, 0, 0}}};
    view.deathmatchActive = true;
    view.duel.emplace();
    view.duel->mapGeneration = 9;
    view.duel->phase = DuelPhase::fight;
    const DeathmatchBoundary boundary{9, -7500, 3225, 32900};
    view.deathmatchBoundary = boundary;
    SnapshotHistory history;
    const auto encoded = encode_snapshot(view, 0, history);
    REQUIRE_FALSE(encoded.empty());
    Reader body(encoded);
    const auto decoded = decode_snapshot(body, history);
    REQUIRE(decoded);
    CHECK(decoded->deathmatchBoundary == boundary);
    REQUIRE(decoded->active_deathmatch_boundary());
    CHECK(body.rest.empty());

    history.save(1, *decoded);
    auto open_map = view;
    ++open_map.tick;
    open_map.deathmatchBoundary = make_deathmatch_boundary(9, 0, 0, std::numeric_limits<double>::infinity());
    const auto delta = encode_snapshot(open_map, 1, history);
    REQUIRE_FALSE(delta.empty());
    Reader delta_body(delta);
    const auto no_boundary = decode_snapshot(delta_body, history);
    REQUIRE(no_boundary);
    CHECK_FALSE(no_boundary->deathmatchBoundary);

    auto stale = *decoded;
    ++stale.duel->mapGeneration;
    CHECK_FALSE(stale.active_deathmatch_boundary());
    CHECK(encode_snapshot(stale, 0, history).empty());
    stale = *decoded;
    stale.duel->phase = DuelPhase::loading;
    CHECK_FALSE(stale.active_deathmatch_boundary());
    stale = *decoded;
    stale.deathmatchActive = false;
    CHECK_FALSE(stale.active_deathmatch_boundary());

    const auto marker = encoded.find("AVDL1");
    REQUIRE(marker != std::string::npos);
    auto zero_radius = encoded;
    zero_radius.replace(marker + 5 + 1 + 3 * sizeof(std::uint32_t), sizeof(std::uint32_t), sizeof(std::uint32_t), '\0');
    Reader invalid(zero_radius);
    CHECK_FALSE(decode_snapshot(invalid, history));

    for (const auto protocol : {GameProtocol::previous, GameProtocol::current}) {
        auto legacy = view;
        if (protocol == GameProtocol::current) legacy.deathmatchBoundary.reset();
        const auto bytes = encode_snapshot(legacy, 0, history, 0, {}, nullptr, protocol);
        REQUIRE_FALSE(bytes.empty());
        CHECK(bytes.find("AVDL1") == std::string::npos);
        Reader old_body(bytes);
        const auto legacyDecoded = decode_snapshot(old_body, history);
        REQUIRE(legacyDecoded);
        CHECK(legacyDecoded->deathmatchActive);
        CHECK_FALSE(legacyDecoded->deathmatchBoundary);
    }
}

TEST_CASE("movement snapshots preserve replay fields and one-bit position changes")
{
    Snapshot before{510};
    auto& state = before.players[0];
    state.id = 17;
    state.movement = {
        {12.75, 4.001, -31.27}, {1.125, -3.5, 0.75}, {1.25, -0.625}, 0.5,
        false, 41, 4.001, 5.0, 0.75, 0.25, true
    };
    state.weapon = {1, 1, 0, 0, 25, 0, 0, 0, 0, 10000, 5000};
    before.players[1] = {29, -4.2, 2.0};
    Snapshot after = before;
    ++after.tick;
    auto& movement = after.players[0].movement;
    movement.position.z = std::nextafter(movement.position.z, 0.0);
    movement.grounded = true;
    movement.inKillVolume = false;
    after.players[0].weapon.stance = 3;
    after.players[0].weapon.magazine = 24;
    after.players[1] = {};

    SnapshotHistory history;
    const auto full = encode_snapshot(before, 0, history);
    Reader baseline(full);
    REQUIRE(decode_snapshot(baseline, history) == before);
    history.save(42, before);
    const auto delta = encode_snapshot(after, 42, history);
    Reader updated(delta);
    REQUIRE(decode_snapshot(updated, history) == after);
    Reader truncated(std::string_view(delta).substr(0, delta.size() - 1));
    CHECK_FALSE(decode_snapshot(truncated, history));

    movement.velocity.y = std::numeric_limits<double>::infinity();
    const auto invalid = encode_snapshot(after, 42, history);
    Reader nonfinite(invalid);
    CHECK_FALSE(decode_snapshot(nonfinite, history));
}

TEST_CASE("Two full player deltas pack the largest event burst across the UDP budget")
{
    Snapshot snapshot{90};
    snapshot.generation = 5;
    for (std::size_t i = 0; i < roomCapacity; ++i) {
        snapshot.players[i] = {i + 1, av::sim::PlayerState{
            {12.75, 4.001, -31.27}, {1.125, -3.5, 0.75}, {1.25, -0.625}, 0.5,
            false, 41, 4.001, 5.0, 0.75, 0.25, true
        }};
        snapshot.players[i].weapon = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10000, 5000, 0x00000c19, 133};
    }
    snapshot.duel = DuelState{DuelPhase::result, 5, 128, 1, true, {20, -60}, {30, -40}, {1, 2},
        {5, 4, 2, {1800, 15000}, {12, 9}, 23}, true, 3, 3};
    snapshot.duel->result.scene.assign(maxDuelSceneId, 's');
    snapshot.duel->result.map.assign(maxDuelMapId, 'o');
    snapshot.duel->result.mapGeneration = 9;
    snapshot.duel->result.duration = 76'800;
    snapshot.duel->result.shots[0] = {true, true, true, {10, 20, 15}};
    snapshot.duel->map.assign(maxDuelMapId, 'm');
    snapshot.duel->loadingMap.assign(maxDuelMapId, 'n');
    snapshot.duel->weapon.assign(maxDuelWeaponId, 'w');

    std::array<RoomEvent, maxEventsPerSnapshot> events;
    for (std::size_t i = 0; i < events.size(); ++i) {
        events[i] = {10 + i, 90, 0, 5, KillEvent{1, 0, 10000, 5000, true,
                                               std::string(33, 'w'), std::string(32, 's')}};
    }
    const SnapshotHistory history;
    std::size_t written = 0;
    const auto payload = encode_snapshot(snapshot, 0, history, 9, events, &written);
    const auto datagram = seal(Kind::snapshot, {1, 2, 0}, payload, random_tag());
    CAPTURE(datagram.size());
    CHECK(datagram.size() <= maxDatagram - 32);

    Reader reader(payload);
    EventBatch batch;
    CHECK(decode_snapshot(reader, history, &batch) == snapshot);
    REQUIRE(written > 0);
    REQUIRE(written < events.size());
    REQUIRE(batch.events.size() == written);
    for (auto& event : events) std::get<KillEvent>(event.payload).weapon.resize(32);
    CHECK(batch.events == std::vector<RoomEvent>(events.begin(), events.begin() + written));
    CHECK(batch.through == 9);

    auto carried = written;
    while (carried < events.size()) {
        std::size_t sent = 0;
        const auto next = encode_snapshot(snapshot, 0, history, 9 + carried,
                                          std::span(events).subspan(carried), &sent);
        REQUIRE(sent > 0);
        CHECK(seal(Kind::snapshot, {1, 3, 0}, next, Tag{}).size() <= maxDatagram - 32);
        Reader nextReader(next);
        CHECK(decode_snapshot(nextReader, history, &batch) == snapshot);
        CHECK(batch.events == std::vector<RoomEvent>(events.begin() + carried,
                                                     events.begin() + carried + sent));
        carried += sent;
    }

    reader = Reader(payload);
    Tick tick = 0;
    std::uint64_t baseline = 0, mask = 0, mask_high = 0;
    std::uint32_t generation = 0;
    std::uint8_t flags = 0;
    REQUIRE(reader.get(tick));
    REQUIRE(reader.get(baseline));
    REQUIRE(reader.get(generation));
    REQUIRE(reader.get(flags));
    REQUIRE(read_events(reader, tick, generation, batch));
    // AV20: two mask words cover both players' fields (rope state widened the player).
    REQUIRE(reader.get(mask));
    REQUIRE(reader.get(mask_high));
    CHECK(std::popcount(mask) + std::popcount(mask_high) == 60);
}

TEST_CASE("Duel result round trips D13 first shot and zone stats")
{
    Snapshot snapshot{32};
    snapshot.generation = 7;
    snapshot.players[0].id = 1;
    snapshot.players[1].id = 2;
    snapshot.players[0].weapon.slot = 1;
    snapshot.players[1].weapon.slot = 1;
    snapshot.players[0].weapon.health = 0;
    snapshot.players[1].weapon.health = 10000;
    DuelState duel;
    duel.phase = DuelPhase::death;
    duel.round = 3;
    duel.slot = 0;
    duel.mapGeneration = 2;
    duel.result.round = 3;
    duel.result.setup = 1;
    duel.result.winner = 1;
    duel.result.damage = {1500, 0};
    duel.result.reaction = {70'000, missingReaction};
    duel.result.duration = 76'800;
    duel.result.reason = DuelEnd::elimination;
    duel.result.scene = "ascent-3";
    duel.result.map = "ascent";
    duel.result.mapGeneration = 2;
    duel.result.shots[0] = {true, true, true, {2, 3, 1}};
    duel.result.shots[1] = {true, false, false, {0, 1, 0}};
    snapshot.duel = duel;

    const SnapshotHistory history;
    const auto encoded = encode_snapshot(snapshot, 0, history);
    Reader reader(encoded);
    const auto decoded = decode_snapshot(reader, history);
    REQUIRE(decoded);
    REQUIRE(decoded->duel);
    CHECK(decoded->duel->result.shots[0].fired);
    CHECK(decoded->duel->result.shots[0].hit);
    CHECK(decoded->duel->result.shots[0].counterStrafe);
    CHECK(decoded->duel->result.shots[0].zoneHits == std::array<std::uint16_t, 3>{2, 3, 1});
    CHECK(decoded->duel->result.shots[1].fired);
    CHECK_FALSE(decoded->duel->result.shots[1].hit);
    CHECK_FALSE(decoded->duel->result.shots[1].counterStrafe);
    CHECK(decoded->duel->result.shots[1].zoneHits == std::array<std::uint16_t, 3>{0, 1, 0});
    CHECK(*decoded == snapshot);
}

TEST_CASE("Event payloads round trip with separate IDs, generation and expiry")
{
    const std::array<RoomEvent, maxEventsPerSnapshot> events{{
        {3, 50, 62, 1, ShotEvent{4, 0, 1, {1, 2, 3}, {1, 0, 0}, {4, 2, 3}, {-1, 0, 0}, 5, true}},
        {4, 50, 0, 1, HitEvent{4, 0, 1, 2, 2900, 1900}},
        {5, 51, 0, 1, PhaseEvent{DuelPhase::result}},
        {6, 52, 0, 1, PauseEvent{true}},
        {7, 53, 0, 1, VoteEvent{3}},
        {8, 54, 0, 1, SkinsEvent{1, {"prelude-chaos-vandal-standard", "sheriff-reaver", "melee-prime"}}},
    }};
    Snapshot snapshot{55};
    snapshot.generation = 1;
    const auto encoded = encode_snapshot(snapshot, 0, SnapshotHistory{}, 2, events);
    EventBatch batch;
    Reader reader(encoded);
    CHECK(decode_snapshot(reader, SnapshotHistory{}, &batch) == snapshot);
    CHECK(batch.events == std::vector<RoomEvent>(events.begin(), events.end()));

    auto invalid = events;
    invalid[0].expiry = 0;
    const auto invalidPacket = encode_snapshot(snapshot, 0, SnapshotHistory{}, 2, invalid);
    reader = Reader(invalidPacket);
    CHECK_FALSE(decode_snapshot(reader, SnapshotHistory{}, &batch));
}

namespace {

std::uint64_t read_env_u64(const char* name, std::uint64_t fallback)
{
    const char* raw = std::getenv(name);
    if (!raw || !*raw) {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(raw, &end, 10);
    return (end != raw && *end == '\0') ? static_cast<std::uint64_t>(parsed) : fallback;
}

double random_finite(std::mt19937_64& rng, double lo, double hi)
{
    std::uniform_real_distribution<double> dist(lo, hi);
    return dist(rng);
}

bool random_bool(std::mt19937_64& rng)
{
    return (rng() & 1u) != 0;
}

PlayerState random_player_state(std::mt19937_64& rng, std::uint64_t id)
{
    PlayerState player;
    player.id = id;
    auto& m = player.movement;
    m.position = {random_finite(rng, -500.0, 500.0), random_finite(rng, -500.0, 500.0),
                  random_finite(rng, -500.0, 500.0)};
    m.velocity = {random_finite(rng, -100.0, 100.0), random_finite(rng, -100.0, 100.0),
                  random_finite(rng, -100.0, 100.0)};
    m.view = {random_finite(rng, -180.0, 180.0), random_finite(rng, -89.0, 89.0)};
    m.crouchAmount = random_finite(rng, 0.0, 1.0);
    m.grounded = random_bool(rng);
    m.stationaryTicks = std::uniform_int_distribution<std::uint64_t>(0, 100000)(rng);
    m.jumpStartY = random_finite(rng, -500.0, 500.0);
    m.jumpHighY = random_finite(rng, -500.0, 500.0);
    m.landSlowElapsed = random_finite(rng, 0.0, 5.0);
    m.landSlowIntensity = random_finite(rng, 0.0, 1.0);
    m.hitTagType = static_cast<std::int8_t>(std::uniform_int_distribution<int>(-1, 2)(rng));
    m.hitTagElapsed = random_finite(rng, 0.0, 5.0);
    m.inKillVolume = random_bool(rng);
    m.ropeIndex = std::uniform_int_distribution<int>(-1, 32)(rng);
    m.ropeT = random_finite(rng, 0.0, 100.0);
    m.ropeSpeed = random_finite(rng, -20.0, 20.0);
    m.ropeOffsetX = random_finite(rng, -10.0, 10.0);
    m.ropeOffsetY = random_finite(rng, -10.0, 10.0);
    m.ropeOffsetZ = random_finite(rng, -10.0, 10.0);
    m.ropePull = random_finite(rng, -10.0, 10.0);
    m.ropeTicks = std::uniform_int_distribution<int>(0, 1 << 24)(rng);

    auto& w = player.weapon;
    w.stance = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(0, 3)(rng));
    w.slot = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(0, 3)(rng));
    w.zoom = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(0, 2)(rng));
    w.burst = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(0, 3)(rng));
    w.magazine = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 100)(rng));
    w.ads = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 2000)(rng));
    w.reload = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 2000)(rng));
    w.equip = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 2000)(rng));
    w.zoomLock = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 2000)(rng));
    w.health = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 15000)(rng));
    w.armor = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 5000)(rng));
    w.magazines = static_cast<std::uint32_t>(rng());
    w.fireAge = static_cast<std::uint16_t>(std::uniform_int_distribution<int>(0, 1024)(rng));
    return player;
}

} // namespace

TEST_CASE("Movement snapshot property round trips")
{
    const std::uint64_t seed = read_env_u64("AIMVAL_SNAPSHOT_SEED", 0x5EED2026ULL);
    const std::size_t iterations = static_cast<std::size_t>(
        std::clamp<std::uint64_t>(read_env_u64("AIMVAL_SNAPSHOT_ITERS", 128), 1, 4096));
    std::mt19937_64 rng(seed);
    SnapshotHistory history;

    Snapshot previous{};
    std::uint64_t tick = 1;
    std::uint32_t generation = 1;

    for (std::size_t iter = 0; iter < iterations; ++iter) {
        CAPTURE(seed);
        CAPTURE(iter);

        tick += std::uniform_int_distribution<std::uint64_t>(1, 8)(rng);
        if (std::uniform_int_distribution<int>(0, 15)(rng) == 0) {
            ++generation;
        }

        Snapshot snap{tick};
        snap.generation = generation;
        snap.arenaWaiting = random_bool(rng);

        const int mode = std::uniform_int_distribution<int>(0, 3)(rng);
        if (mode == 0 && iter > 0) {
            // Small perturbation from previous snapshot (including 1-ULP position step).
            snap.players = previous.players;
            for (std::size_t i = 0; i < roomCapacity; ++i) {
                if (snap.players[i].id != 0) {
                    snap.players[i].movement.position.x =
                        std::nextafter(snap.players[i].movement.position.x, 0.0);
                    snap.players[i].movement.grounded = !snap.players[i].movement.grounded;
                }
            }
        } else {
            for (std::size_t i = 0; i < roomCapacity; ++i) {
                const bool active = std::uniform_int_distribution<int>(0, 4)(rng) != 0;
                snap.players[i] = active ? random_player_state(rng, 10 + i + iter) : PlayerState{};
            }
        }

        const auto full = encode_snapshot(snap, 0, history);
        Reader fullReader(full);
        const auto decodedFull = decode_snapshot(fullReader, history);
        REQUIRE(decodedFull.has_value());
        CHECK(*decodedFull == snap);
        CHECK(fullReader.rest.empty());

        const std::uint64_t seq = iter + 1;
        std::uint64_t baseline = 0;
        if (iter > 0) {
            const std::uint64_t maxBack = std::min<std::uint64_t>(iter, snapshotHistory - 1);
            const std::uint64_t back = std::uniform_int_distribution<std::uint64_t>(0, maxBack)(rng);
            baseline = seq - 1 - back;
        }
        const auto delta = encode_snapshot(snap, baseline, history);
        Reader deltaReader(delta);
        const auto decodedDelta = decode_snapshot(deltaReader, history);
        REQUIRE(decodedDelta.has_value());
        CHECK(*decodedDelta == snap);
        CHECK(deltaReader.rest.empty());

        history.save(seq, snap);
        previous = snap;
    }
}

TEST_CASE("decode_snapshot rejects truncated headers, invalid enums and out-of-range fields")
{
    Snapshot base{120};
    base.generation = 2;
    base.players[0] = {11, av::sim::PlayerState{{1.0, 2.0, 3.0}, {0.0, 0.0, 0.0}, {0.5, 0.25}, 0.0, true}};
    base.duel = DuelState{DuelPhase::fight, 3, 250, 0, true};
    base.duel->map = "abyss";
    base.duel->weapon = "vandal";
    const SnapshotHistory history;
    const auto encoded = encode_snapshot(base, 0, history);

    // Positive control: intact snapshot decodes cleanly and consumes all bytes.
    {
        Reader intact(encoded);
        const auto decoded = decode_snapshot(intact, history);
        REQUIRE(decoded.has_value());
        CHECK(*decoded == base);
        CHECK(intact.rest.empty());
    }

    constexpr std::size_t flagsOffset = 20;
    constexpr std::size_t maskHighMsbOffset = 21 + 8 + 1 + 15;
    REQUIRE(encoded.size() > maskHighMsbOffset);

    // Every prefix shorter than the 21-byte header must fail cleanly.
    for (std::size_t len = 0; len < 21; ++len) {
        Reader r(std::string_view(encoded).substr(0, len));
        CHECK_FALSE(decode_snapshot(r, history));
    }

    // Non-zero flags > 1 at offset 20.
    {
        auto bad = encoded;
        bad[flagsOffset] = 2;
        Reader r(bad);
        CHECK_FALSE(decode_snapshot(r, history));
    }

    // Unused high bits in the 128-bit player field mask (offsets 30..45 when 0 events).
    {
        auto bad = encoded;
        bad[maskHighMsbOffset] |= static_cast<char>(0x80);
        Reader r(bad);
        CHECK_FALSE(decode_snapshot(r, history));
    }

    // Unknown event kind (kind >= 9) inside a complete EventBatch snapshot.
    {
        const std::array<RoomEvent, 1> events{{
            {1, 120, 0, 2, PhaseEvent{DuelPhase::fight}},
        }};
        const auto withEvent = encode_snapshot(base, 0, history, 0, events);
        constexpr std::size_t eventKindOffset = 21 + 8 + 1 + 8 + 4 + 1;
        REQUIRE(withEvent.size() > eventKindOffset);
        REQUIRE(static_cast<std::uint8_t>(withEvent[eventKindOffset]) == 3);

        EventBatch batch;
        Reader intact(withEvent);
        const auto decoded = decode_snapshot(intact, history, &batch);
        REQUIRE(decoded.has_value());
        CHECK(*decoded == base);
        REQUIRE(batch.events.size() == 1);
        CHECK(intact.rest.empty());

        auto badEvent = withEvent;
        badEvent[eventKindOffset] = 9;
        Reader r(badEvent);
        CHECK_FALSE(decode_snapshot(r, history, &batch));
    }

    // Truncated duel state (cut 1 byte before end of encoded snapshot with duel).
    {
        Reader r(std::string_view(encoded).substr(0, encoded.size() - 1));
        CHECK_FALSE(decode_snapshot(r, history));
    }
}

TEST_CASE("Snapshot deltas replace prior duel data and reject invalid baseline enums")
{
    Snapshot base{120};
    base.players[0] = {11, 1.0, 2.0};
    auto& duel = base.duel.emplace();
    duel.phase = DuelPhase::fight;
    duel.map = "ascent";
    duel.smokes.resize(2);
    Snapshot next = base;
    ++next.tick;
    next.duel->map = "bind";
    next.duel->smokes.clear();

    SnapshotHistory history;
    history.save(42, base);
    const auto full = encode_snapshot(next, 0, history);
    const auto delta = encode_snapshot(next, 42, history);
    REQUIRE(delta.size() < full.size());
    Reader reader(delta);
    CHECK(decode_snapshot(reader, history) == next);

    SUBCASE("invalid phase") { duel.phase = static_cast<DuelPhase>(255); }
    SUBCASE("invalid result") { duel.result.reason = static_cast<DuelEnd>(255); }
    history.save(42, base);
    CHECK(encode_snapshot(next, 42, history) == full);
    Reader invalid(delta);
    CHECK_FALSE(decode_snapshot(invalid, history));
}

TEST_CASE("decode_snapshot rejects stale baseline generation and accepts matching baseline")
{
    Snapshot base{120};
    base.generation = 2;
    base.players[0] = {11, av::sim::PlayerState{{1.0, 2.0, 3.0}, {0.0, 0.0, 0.0}, {0.5, 0.25}, 0.0, true}};

    Snapshot next = base;
    next.tick = 121;
    next.players[0].movement.position.x = 2.0;

    constexpr std::uint64_t baselineSeq = 42;
    SnapshotHistory matchingHistory;
    matchingHistory.save(baselineSeq, base);

    const auto delta = encode_snapshot(next, baselineSeq, matchingHistory);
    const auto full = encode_snapshot(next, 0, matchingHistory);
    REQUIRE(delta.size() < full.size());

    // Positive control: matching baseline sequence and generation decodes cleanly.
    {
        Reader intact(delta);
        const auto decoded = decode_snapshot(intact, matchingHistory);
        REQUIRE(decoded.has_value());
        CHECK(*decoded == next);
        CHECK(intact.rest.empty());
    }

    // Stale generation at the same baseline sequence must be rejected.
    {
        Snapshot stale = base;
        stale.generation = 1;
        SnapshotHistory staleHistory;
        staleHistory.save(baselineSeq, stale);
        Reader staleReader(delta);
        CHECK_FALSE(decode_snapshot(staleReader, staleHistory));
    }
}

TEST_CASE("Negotiated Neon snapshot carries bounded actor- and tick-matched movement baseline")
{
    Snapshot state{100};
    state.players[0] = {79, 1.0, 2.0};
    state.duel.emplace();
    state.duel->slot = 0;
    state.duel->phase = DuelPhase::fight;
    state.duel->round = 1;
    state.duel->map = "ascent";
    state.duel->weapon = "vandal";
    av::sim::AbilityState ability;
    ability.agent = av::sim::AgentId::neon;
    ability.enabled = true;
    ability.highGear = true;
    ability.highGearAt = 10;
    ability.neonFuel = av::sim::NeonFuel(av::sim::NeonFuel::Mode::finite);
    ability.neonFuel.advance_non_ultimate_tick(true);
    state.neonPrediction = av::sim::NeonPrediction::capture(79, ability, 4);
    const SnapshotHistory history;
    const auto wire = encode_snapshot(state, 0, history, 0, {}, nullptr, GameProtocol::current, false, true);
    Reader reader(wire);
    const auto decoded = decode_snapshot(reader, history);
    REQUIRE(decoded);
    CHECK(decoded->neonPrediction == state.neonPrediction);
    auto replay = decoded->neonPrediction->restore();
    CHECK(replay.highGear);
    CHECK(replay.neonFuel == ability.neonFuel);
    const auto legacy = encode_snapshot(state, 0, history);
    Reader older(legacy);
    const auto decodedLegacy = decode_snapshot(older, history);
    REQUIRE(decodedLegacy);
    CHECK_FALSE(decodedLegacy->neonPrediction);
    state.neonPrediction->actor = 80;
    const auto wrong = encode_snapshot(state, 0, history, 0, {}, nullptr, GameProtocol::current, false, true);
    Reader invalid(wrong);
    CHECK_FALSE(decode_snapshot(invalid, history));
}

TEST_CASE("Negotiated hit anchor metadata is per-event and legacy compatible")
{
    Snapshot snapshot{55};
    snapshot.generation = 1;
    HitEvent hit{4, 0, 1, 0, 2900, 1900};
    hit.anchor = HitAnchorMetadata{123456, 3, 4, 1, 0, {0, 20, -150}};
    const std::array<RoomEvent, 2> events{{
        {3, 50, 0, 1, hit}, {4, 50, 0, 1, HitEvent{4, 0, 1, 1, 200, 100}}
    }};
    SnapshotHistory history;
    EventBatch batch;
    const auto legacy = encode_snapshot(snapshot, 0, history, 2, events, nullptr,
                                        GameProtocol::current, false, false);
    REQUIRE_FALSE(legacy.empty());
    CHECK(legacy.find("AVHT1") == std::string::npos);
    Reader reader(legacy);
    REQUIRE(decode_snapshot(reader, history, &batch));
    REQUIRE(batch.events.size() == 2);
    CHECK_FALSE(std::get<HitEvent>(batch.events[0].payload).anchor);
    CHECK(std::get<HitEvent>(batch.events[0].payload).damage == hit.damage);

    const auto current = encode_snapshot(snapshot, 0, history, 2, events, nullptr,
                                         GameProtocol::current, false, true);
    const auto marker = current.find("AVHT1");
    REQUIRE(marker != std::string::npos);
    reader = Reader(current);
    REQUIRE(decode_snapshot(reader, history, &batch));
    REQUIRE(batch.events.size() == 2);
    CHECK(batch.events[0] == events[0]);
    CHECK(batch.events[1] == events[1]);
    // An invalid event-index row must not be misapplied to another hit.
    auto malformed = current;
    malformed[marker + 6] = static_cast<char>(maxEventsPerSnapshot);
    reader = Reader(malformed);
    CHECK_FALSE(decode_snapshot(reader, history, &batch));
}

TEST_CASE("Authoritative hit anchor follows adjudicated zone without changing physical contact")
{
    using namespace av::sim;
    DrillBodies::Shapes shapes{};
    for (auto& shape : shapes)
        shape = {HitShapeKind::sphere, HitZone::legs, {50, 50, 50}, {1, 0, 0, 0}, .1};
    shapes[0] = {HitShapeKind::sphere, HitZone::body, {0, 0, 3}, {1, 0, 0, 0}, .5};
    shapes[1] = {HitShapeKind::sphere, HitZone::head, {0, 0, 5}, {1, 0, 0, 0}, .5};
    const ShotTarget target{1, shapes};
    PelletResult pellet;
    pellet.origin = {0, 0, 0};
    pellet.direction = {0, 0, 1};
    pellet.range = 10;
    const ShotImpact impact{{0, 0, 2.5}, 2.5, 1, HitZone::head, 100};
    const auto anchor = make_hit_anchor(impact, pellet, target, 123456, 3, 4);
    REQUIRE(anchor);
    CHECK(anchor->shape == 1);
    CHECK(anchor->localMm[2] == -500);
    CHECK(impact.distance == 2.5);
    CHECK(impact.damage == 100);
    shapes[1].center = {2, 1, 6};
    const auto point = resolve_hit_anchor(*anchor, HitZone::head, shapes);
    REQUIRE(point);
    CHECK(point->x == doctest::Approx(2));
    CHECK(point->y == doctest::Approx(1));
    CHECK(point->z == doctest::Approx(5.5));
    CHECK_FALSE(resolve_hit_anchor(*anchor, HitZone::body, shapes));
}


TEST_CASE("Atomic parity packet preserves nominal phase, Neon baseline, weapon and hit anchor in one snapshot")
{
    Snapshot state{100};
    state.generation = 1;
    state.players[0] = {79, 1.0, 2.0};
    state.players[0].weapon.nominalPhase = 123456u;
    state.duel.emplace();
    state.duel->slot = 0;
    state.duel->phase = DuelPhase::fight;
    state.duel->round = 1;
    state.duel->map = "ascent";
    state.duel->weapon = "vandal";
    av::sim::AbilityState ability;
    ability.agent = av::sim::AgentId::neon;
    ability.enabled = true;
    ability.highGear = true;
    ability.highGearAt = 10;
    ability.neonFuel = av::sim::NeonFuel(av::sim::NeonFuel::Mode::finite);
    ability.neonFuel.advance_non_ultimate_tick(true);
    state.neonPrediction = av::sim::NeonPrediction::capture(79, ability, 4);
    HitEvent hit{4, 0, 1, 0, 2900, 1900};
    hit.weapon = "vandal";
    hit.anchor = HitAnchorMetadata{123456, 3, 4, 1, 0, {0, 20, -150}};
    const std::array<RoomEvent, 1> events{{{3, 50, 0, 1, hit}}};
    SnapshotHistory history;
    const auto packet = encode_snapshot(state, 0, history, 2, events, nullptr,
                                        GameProtocol::current, true, true);
    REQUIRE_FALSE(packet.empty());
    REQUIRE(packet.size() <= maxSealedBody);
    const auto cadence = packet.find("AVFC1");
    const auto neon = packet.find("AVNEON1");
    const auto weapon = packet.find("AVWEAPON");
    const auto anchor = packet.find("AVHT1");
    REQUIRE(anchor != std::string::npos);
    CHECK(cadence < neon);
    CHECK(neon < weapon);
    CHECK(weapon < anchor);
    Reader reader(packet);
    EventBatch batch;
    const auto decoded = decode_snapshot(reader, history, &batch);
    REQUIRE(decoded);
    CHECK(decoded->players[0].weapon.nominalPhase == state.players[0].weapon.nominalPhase);
    CHECK(decoded->neonPrediction == state.neonPrediction);
    REQUIRE(batch.events.size() == 1);
    CHECK(batch.events[0] == events[0]);
    const auto legacy = encode_snapshot(state, 0, history, 2, events, nullptr,
                                        GameProtocol::current, true, false);
    Reader legacy_reader(legacy);
    const auto legacy_decoded = decode_snapshot(legacy_reader, history, &batch);
    REQUIRE(legacy_decoded);
    CHECK_FALSE(legacy_decoded->players[0].weapon.nominalPhase);
    CHECK_FALSE(legacy_decoded->neonPrediction);
    REQUIRE(batch.events.size() == 1);
    CHECK_FALSE(std::get<HitEvent>(batch.events[0].payload).anchor);
    CHECK(std::get<HitEvent>(batch.events[0].payload).weapon == hit.weapon);
}
