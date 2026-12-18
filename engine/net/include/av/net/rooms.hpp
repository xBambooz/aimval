#pragma once

#include "av/net/simulation.hpp"

#include <functional>
#include <memory>

namespace av::net {

class DuelBot;
using SoloBotFactory = std::function<std::unique_ptr<DuelBot>(std::string_view rank)>;
using DuelHistory = std::function<void(const Tag&, std::string_view map, std::string_view setup,
                                       const DuelState&)>;
using DuelFlagSink = std::function<bool(const Tag&, std::string_view map, const DuelFlag&)>;

// Sends packets in order. Worker threads call it at the same time for different rooms.
using SendBatch = std::function<void(std::span<const Datagram>)>;

struct DuelStorage {
    std::size_t pvp = 0;
    std::size_t solo = 0;
};

inline constexpr Tick peerTimeout = 5 * tickRate;
inline constexpr Tick noHumanTimeout = 10 * tickRate;
inline constexpr Tick emptyRoomTimeout = 60 * tickRate;
inline constexpr std::uint64_t maxTokenLifetime = 60;

// The always-on arena: one standing room on the game server where players run
// independent 1v1 Duels at once. Its token room ID is fixed; every pairing is a pod.
inline constexpr Tag arenaRoomId{'A', 'R', 'E', 'N', 'A'};
inline constexpr std::size_t maxArenaCapacity = 64;
inline constexpr Tick arenaPairDelay = tickRate;

struct ArenaConfig {
    std::string map;
    std::string mode = "duels"; // Pod mode for a pairing, passed to the simulation factory.
    std::string weapon = "vandal"; // The loadout the lobby shows for the arena.
    std::size_t capacity = 8;
    std::uint32_t seed = 0; // Pairing randomness, 0 for a random seed.
    bool forceDefaultModel = false;
    bool abilities = false;
    std::vector<std::string> allowedAgents;
    [[nodiscard]] std::uint8_t agent_mask() const
    {
        unsigned mask = 0;
        for (const auto& name : allowedAgents) {
            const auto id = sim::agent_from_string(name);
            const unsigned bit = 1u << static_cast<unsigned>(id);
            if (id == sim::AgentId::none || sim::agent_name(id) != name || (mask & bit))
                throw std::invalid_argument("Invalid or duplicate arena agent");
            mask |= bit;
        }
        if (abilities && !mask) throw std::invalid_argument("Arena abilities require allowedAgents");
        return abilities ? static_cast<std::uint8_t>(mask) : 0;
    }
    std::function<void(const Tag&, const std::array<Tag, roomCapacity>&, const DuelResult&)> completed;
};

struct ArenaKits {
    std::uint8_t mask = 0;
    bool forceDefault = false;
    sim::AgentId selected{};
    std::array<sim::AbilityView, roomCapacity> seats{};
    std::array<std::uint8_t, roomCapacity> buttons{};
};

struct ArenaPod {
    std::array<std::uint64_t, roomCapacity> sessions{}; // 0 is an empty seat.
    bool duel = false; // False for a player waiting alone.
};

inline constexpr std::size_t arenaPageSize = 12;
inline constexpr std::size_t arenaNameSize = 18;
inline bool valid_arena_name(std::string_view name)
{
    return !name.empty() && name.size() <= arenaNameSize
        && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _.-") == name.npos
        && name.find_first_not_of(' ') != name.npos;
}
enum class ArenaChoice : std::uint8_t { roam, practice, watch };
struct ArenaRow {
    std::uint64_t session = 0, opponent = 0;
    std::uint64_t watching = 0;
    std::uint32_t kills = 0, deaths = 0, streak = 0, headshots = 0, hits = 0;
    std::uint32_t wins = 0, losses = 0, draws = 0;
    std::uint16_t ping = 0;
    std::string name;
};

struct RoomToken {
    Tag room{};
    Tag nonce{};
    std::uint64_t expires = 0; // Unix seconds.
    Tag signature{};
};

void write_token(Writer& writer, const RoomToken& token);
[[nodiscard]] std::optional<RoomToken> read_token(Reader& reader);
[[nodiscard]] RoomToken issue_token(std::string_view secret, const Tag& room,
                                    std::uint64_t expires, const Tag& seat = {});
[[nodiscard]] Tag session_key(const Challenge& proof, const RoomToken& token);
void write_welcome(Writer& writer, Tick tick, std::uint8_t seat,
                   const std::array<SlotSkins, roomCapacity>& skins = {});
[[nodiscard]] std::string create_room_request(const Challenge& proof, std::string_view secret,
                                              std::string_view map, std::string_view mode,
                                              std::string_view bot = {},
                                              const std::array<Tag, roomCapacity>& seats = {},
                                              DuelTiming timing = {});

using SendPacket = std::function<void(UdpEndpoint, std::string_view)>;
enum class RewindMode { enabled, disabled };

class Rooms {
public:
    Rooms(std::size_t limit, std::string secret,
          SimulationFactory simulation = make_placeholder_simulation,
          RewindMode rewind = RewindMode::enabled, SoloBotFactory soloBot = {},
          DuelHistory history = {}, std::function<bool(std::string_view)> refreshScenes = {},
          DuelFlagSink flags = {});
    ~Rooms();
    void set_movement_log(std::function<void(std::string)> sink);

    void receive(UdpEndpoint from, std::string_view packet, Tick now, std::uint64_t unixSeconds,
                 const SendPacket& send);
    void admin(UdpEndpoint from, std::string_view packet, Tick now, const SendPacket& send);
    // With batch, worker threads send their own rooms' packets. Without it, send gets every packet
    // on the calling thread.
    std::size_t step(Tick now, const SendPacket& send, const SendBatch& batch = {});
    [[nodiscard]] std::size_t room_count() const;
    [[nodiscard]] std::size_t peer_count() const;
    [[nodiscard]] std::uint64_t hit_count() const;
    [[nodiscard]] DuelStorage duel_storage() const;
    // Turns on the arena. Call once before the first packet.
    void enable_arena(ArenaConfig config);
    [[nodiscard]] std::size_t arena_players() const;
    [[nodiscard]] std::vector<ArenaPod> arena_pods() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace av::net
