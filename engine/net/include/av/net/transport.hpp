#pragma once

#include "av/net/udp_socket.hpp"

#include <array>
#include <bit>
#include <concepts>
#include <string>
#include <string_view>
#include <type_traits>

namespace av::net {

inline constexpr std::size_t maxDatagram = 1024;
inline constexpr int tickRate = 128;
// AV17 added the snapshot arenaWaiting flag for the always-on arena.
// AV18 adds the player model identity to the slot skins (join, moves and skins events).
// AV19 adds the scene smokes to the duel snapshot state.
// AV20 adds rope traversal state so a remote player renders on the same rope.
// AV21 adds authoritative moving map door poses to snapshots.
// AV22 adds Hush: timed local-seat blind state in duel snapshots, her kit and the hand clips.
// AV23 adds the authoritative planted turn block to snapshots.
inline constexpr std::string_view gameUdpVersion = "AV23";
inline constexpr std::string_view previousGameUdpVersion = "AV22";
enum class GameProtocol { current, previous };
// Optional trailing byte in a current-version connect message.
inline constexpr std::uint8_t roundClockConnect = 1;
// Round clock and rig-keyed opponent poses. Old servers still accept the normal retry.
inline constexpr std::uint8_t bodyPoseConnect = 2;
// Round clock, optional rig key (zero if absent), and snapshot event weapons.
inline constexpr std::uint8_t eventWeaponConnect = 3;
// Parity state extensions; same rig payload as eventWeaponConnect.
inline constexpr std::uint8_t parityConnect = 4;
// Parity state plus snapshot foley metadata. Clients retry with parityConnect for older AV23 servers.
inline constexpr std::uint8_t foleyConnect = 5;
// Level 7 and welcome bit 8 are reserved for Deathmatch combat metadata.
inline constexpr std::uint8_t observedViewConnect = 8;
inline constexpr std::uint64_t observedViewCapability = 16;
// DM appearance extends current snapshots; older peers retain their pose-only wire.
inline constexpr std::uint8_t dmPresentationConnect = 9;
inline constexpr std::uint64_t dmPresentationCapability = 32;
// Feature 10 changes local-seat Neon slide spread; no snapshot payload changes.
inline constexpr std::uint8_t neonSlideAccuracyConnect = 10;
inline constexpr std::uint64_t neonSlideAccuracyCapability = 64;
inline constexpr std::uint8_t dmReportConnect = 11;
inline constexpr std::uint64_t dmReportCapability = 128;
inline constexpr std::uint8_t dmKillActorsConnect = 12;
inline constexpr std::uint64_t dmKillActorsCapability = 256;
inline constexpr std::uint8_t doorDamageConnect = 13;
inline constexpr std::uint64_t doorDamageCapability = 512;
// 15 (names) belongs to another branch. 14 adds Deathmatch walls and the boundary to everything 12 has.
inline constexpr std::uint8_t deathmatchBoundaryConnect = 14;
inline constexpr std::uint64_t deathmatchBoundaryCapability = 1024;
// Feature 15 appends Deathmatch player names (AVDMN1) after AVDMV1 (12: AVDK1, 13: doors, 14: boundary/walls).
inline constexpr std::uint8_t dmNamesConnect = 15;
inline constexpr std::uint64_t dmNamesCapability = 2048;
// Everything 15 has plus door damage, for Deathmatch clients. Welcome bits are those of 13 and 15.
inline constexpr std::uint8_t deathmatchDoorsConnect = 16;
inline constexpr std::uint8_t deathmatchAssistsConnect = 17;
inline constexpr std::uint64_t deathmatchAssistsCapability = 4096;
// These peers can replace a formerly static collision wall after it breaks.
inline constexpr std::uint8_t staticDoorBreakageConnect = 18;
inline constexpr std::uint64_t staticDoorBreakageCapability = 8192;
inline constexpr std::uint64_t parityStateCapability = 2;
[[nodiscard]] constexpr bool neon_slide_accuracy_connect(std::uint8_t feature, GameProtocol protocol) noexcept
{
    return protocol == GameProtocol::current &&
        (feature == neonSlideAccuracyConnect || feature == deathmatchBoundaryConnect ||
            feature == deathmatchDoorsConnect);
}
[[nodiscard]] constexpr bool neon_slide_accuracy_welcome(std::uint64_t ack, GameProtocol protocol) noexcept
{
    constexpr auto required = parityStateCapability | neonSlideAccuracyCapability;
    return protocol == GameProtocol::current && (ack & required) == required;
}
inline constexpr std::string_view adminProtocolVersion = "AV3";
inline constexpr std::size_t sealedOverhead = gameUdpVersion.size() + sizeof(std::uint8_t)
    + 3 * sizeof(std::uint64_t) + 16;
inline constexpr std::size_t maxSealedBody = maxDatagram - sealedOverhead;
using Tick = std::uint64_t;
using Tag = std::array<char, 16>;

enum class Kind : std::uint8_t {
    movementReport = 33,
    duelPings = 34,
    fleetPoll = 35, fleetReport = 36,
    roomCommand = 51,
    deathmatchReport = 52,
    deathmatchWalls = 53,
    hello = 1, challenge, connect, welcome, input, snapshot, leave,
    adminHello, adminChallenge, createRoom, roomCreated, lookupRoom, roomStatus,
    sessionStatus, sessionReport, endSession, loadRoomMap, refreshScenes,
    roomError, sessionScene, sceneReport, listRooms, roomList,
    arenaRoster, arenaChoice, arenaView, arenaName, arenaAgent, arenaKit, arenaCrosshair,
};

enum class RoomError : std::uint8_t {
    none = 0,
    noPlayableScenes = 1,
    mapBusy = 2,
    rulesetMissing = 3,
};

inline bool is_admin_request(std::optional<Kind> kind)
{
    return kind == Kind::adminHello || kind == Kind::createRoom || kind == Kind::lookupRoom
        || kind == Kind::sessionStatus || kind == Kind::endSession || kind == Kind::loadRoomMap
        || kind == Kind::refreshScenes || kind == Kind::sessionScene || kind == Kind::listRooms
        || kind == Kind::fleetPoll || kind == Kind::roomCommand;
}

inline std::string_view bytes(const Tag& tag) { return {tag.data(), tag.size()}; }

// Integers are little endian. All reads consume complete fields or fail.
class Writer {
public:
    template <std::integral T>
    void put(T field)
    {
        using U = std::make_unsigned_t<T>;
        auto value = std::bit_cast<U>(field);
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            data.push_back(static_cast<char>(value & 0xff));
            value >>= 8;
        }
    }

    void put(const Tag& tag) { data.append(bytes(tag)); }
    std::string data;
};

class Reader {
public:
    explicit Reader(std::string_view data) : rest(data) {}

    template <std::integral T>
    bool get(T& field)
    {
        if (rest.size() < sizeof(T)) {
            return false;
        }
        using U = std::make_unsigned_t<T>;
        U value{};
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            value |= static_cast<U>(static_cast<unsigned char>(rest[i])) << (i * 8);
        }
        field = std::bit_cast<T>(value);
        rest.remove_prefix(sizeof(T));
        return true;
    }

    bool get(Tag& tag);
    std::string_view rest;
};

[[nodiscard]] std::string random_secret();
[[nodiscard]] Tag random_tag();
[[nodiscard]] Tag mac(std::string_view key, std::string_view data);
[[nodiscard]] bool same_tag(const Tag& a, const Tag& b);

[[nodiscard]] Writer message(Kind kind, GameProtocol protocol = GameProtocol::current);
[[nodiscard]] std::optional<Kind> read_kind(Reader& reader, GameProtocol protocol = GameProtocol::current);

struct Challenge {
    Tag nonce{};
    Tag cookie{};
};

[[nodiscard]] std::string hello(Kind kind, const Tag& nonce, GameProtocol protocol = GameProtocol::current);
[[nodiscard]] std::optional<Challenge> read_challenge(Reader& body);

class Cookies {
public:
    [[nodiscard]] Tag issue(UdpEndpoint peer, const Tag& nonce, Tick now, Kind kind,
                            GameProtocol protocol = GameProtocol::current) const;
    [[nodiscard]] bool verify(UdpEndpoint peer, const Challenge& proof, Tick now, Kind kind,
                              GameProtocol protocol = GameProtocol::current) const;

private:
    std::string key_ = random_secret();
};

struct Header {
    std::uint64_t session = 0;
    std::uint64_t sequence = 0;
    std::uint64_t ack = 0;
};

[[nodiscard]] std::string seal(Kind kind, Header header, std::string_view body, const Tag& key,
                               GameProtocol protocol = GameProtocol::current);
[[nodiscard]] bool open(Kind kind, std::string_view packet, const Tag& key, Header& header,
                        Reader& body, GameProtocol protocol = GameProtocol::current);

class ReceiveWindow {
public:
    [[nodiscard]] bool accept(std::uint64_t sequence);
    [[nodiscard]] std::uint64_t newest() const { return newest_; }

private:
    std::uint64_t newest_ = 0;
    std::uint64_t seen_ = 0;
};

} // namespace av::net
