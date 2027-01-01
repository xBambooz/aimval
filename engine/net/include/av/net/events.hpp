#pragma once

#include "av/core/step_surface.hpp"
#include "av/net/duel_state.hpp"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace av::net {

inline constexpr std::size_t maxEventsPerSnapshot = 6;
inline constexpr std::size_t eventHistory = 64;
inline constexpr Tick eventRetention = 5 * tickRate;
inline constexpr Tick effectLifetime = tickRate / 4;

using EventPoint = std::array<float, 3>;
inline constexpr std::size_t maxEventIdentity = 32;
inline constexpr std::size_t maxSkinIdentity = 48;
// Three weapon slot skins, then the player model id (empty for the default agent).
using SlotSkins = std::array<std::string, 4>;
inline constexpr std::size_t playerModelSlot = 3;
// Player models other than the default agent. The server accepts one only from an allowed player.
[[nodiscard]] inline bool is_player_model(std::string_view id) { return id == "tung"; }

// Duel agent and color travel in the player model slot as "look:<color><agent>".
struct DuelLook {
    std::string agent;
    int color = 0;
};
[[nodiscard]] inline std::string duel_look(std::string_view agent, int color)
{
    return "look:" + std::to_string(color & 7) + std::string(agent);
}
[[nodiscard]] inline std::optional<DuelLook> parse_duel_look(std::string_view id)
{
    constexpr std::string_view prefix = "look:";
    if (!id.starts_with(prefix)) return std::nullopt;
    id.remove_prefix(prefix.size());
    if (id.size() < 2 || id.size() > 24 || id[0] < '0' || id[0] > '7'
        || id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_", 1) != id.npos)
        return std::nullopt;
    return DuelLook{std::string(id.substr(1)), id[0] - '0'};
}

void write_slot_skins(Writer& writer, const SlotSkins& skins);
[[nodiscard]] bool read_slot_skins(Reader& reader, SlotSkins& skins);

// A contact-only melee ShotEvent can carry an audio-only swing start in fireSound.
inline constexpr std::string_view meleeSwingSoundPrefix = "melee.swing.";

struct ShotEvent {
    std::uint32_t shot = 0;
    std::uint8_t shooter = 0, slot = 0;
    EventPoint origin{}, direction{}, impact{}, normal{};
    std::uint8_t surface = 0;
    bool contact = false;
    bool contactOnly = false;
    std::string fireSound{};
    // Deathmatch shooter and life. Zero when the server or an older peer cannot name them.
    std::uint64_t actorId = 0;
    std::uint32_t actorLife = 0;
    bool operator==(const ShotEvent&) const = default;
};

// Optional negotiated visual metadata. The original damage/event fields and
// world point remain authoritative and compatible with legacy peers.
struct HitAnchorMetadata {
    std::uint64_t player{};
    std::uint32_t life{}, mapGeneration{};
    std::uint8_t shape{}, kind{};
    std::array<std::int16_t, 3> localMm{};
    bool operator==(const HitAnchorMetadata&) const = default;
};

struct HitEvent {
    std::uint32_t shot = 0;
    std::uint8_t shooter = 0, victim = 0, zone = 0;
    std::uint16_t damage = 0, absorbed = 0;
    EventPoint point{}, origin{};
    std::string weapon{};
    std::optional<HitAnchorMetadata> anchor;
    bool operator==(const HitEvent&) const = default;
};

inline constexpr std::size_t maxKillAssisters = 4;

struct DeathmatchKillActors {
    std::uint64_t killer = 0, victim = 0;
    std::string killerModel, victimModel;
    bool killerBot = false, victimBot = false, wallbang = false;
    std::array<std::uint64_t, maxKillAssisters> assisters{};
    bool operator==(const DeathmatchKillActors&) const = default;
};

struct KillEvent {
    std::uint8_t killer = 0, victim = 0;
    std::uint16_t health = 0, armor = 0;
    bool headshot = false;
    std::string weapon, skin;
    std::optional<DeathmatchKillActors> deathmatch;
    bool operator==(const KillEvent&) const = default;
};

struct PhaseEvent {
    DuelPhase phase = DuelPhase::waiting;
    bool operator==(const PhaseEvent&) const = default;
};

struct PauseEvent {
    bool paused = false;
    bool operator==(const PauseEvent&) const = default;
};

struct VoteEvent {
    std::uint8_t seats = 0;
    bool operator==(const VoteEvent&) const = default;
};

struct FlagEvent {
    std::uint8_t seats = 0;
    std::string scene;
    bool operator==(const FlagEvent&) const = default;
};

enum class FoleyCue : std::uint8_t { jump, land, reload, equip, footstep };
inline constexpr double footstepRangeMeters = 34.0;

enum class FoleyGait : std::uint8_t {
    unknown = 0,
    walk = 1,
    run = 2,
    crouch_walk = 3,
    jump = 4,
    land = 5,
};

// Optional AVFL1 snapshot metadata for peers that advertise foleyConnect.
struct FoleyMetadata {
    std::uint64_t actorId = 0;
    std::uint32_t eventSeq = 0;
    StepSurface surface = unknown_step_surface;
    FoleyGait gait = FoleyGait::unknown;
    std::string agentId{};
    std::uint32_t life = 0;
    bool operator==(const FoleyMetadata&) const = default;
};

struct FoleyEvent {
    std::uint8_t seat = 0;
    FoleyCue cue = FoleyCue::jump;
    EventPoint position{};
    std::string weapon{};
    std::optional<FoleyMetadata> meta{};
    bool operator==(const FoleyEvent&) const = default;
};

struct SkinsEvent {
    std::uint8_t seat = 0;
    SlotSkins skins{};
    bool operator==(const SkinsEvent&) const = default;
};

using EventPayload = std::variant<ShotEvent, HitEvent, KillEvent, PhaseEvent, PauseEvent,
                                  VoteEvent, FlagEvent, FoleyEvent, SkinsEvent>;

struct RoomEvent {
    std::uint64_t id = 0;
    Tick tick = 0, expiry = 0; // Zero expiry is for outcome and control events.
    std::uint32_t generation = 0;
    EventPayload payload;
    bool operator==(const RoomEvent&) const = default;
};

struct EventBatch {
    std::uint64_t through = 0;
    std::vector<RoomEvent> events;
};

std::size_t write_events(Writer& writer, std::uint64_t through, std::span<const RoomEvent> events,
                         std::size_t eventBytes);
[[nodiscard]] bool read_events(Reader& reader, Tick tick, std::uint32_t generation,
                               EventBatch& batch);

} // namespace av::net
