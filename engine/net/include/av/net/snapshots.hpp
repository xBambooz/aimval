#pragma once

#include "av/net/moves.hpp"
#include "av/net/deathmatch_boundary.hpp"
#include "av/net/deathmatch_layout.hpp"
#include "av/sim/movement.hpp"
#include "av/sim/neon_prediction.hpp"
#include "engine/render/agents/planted_turn.hpp"

#include <memory>

namespace av::agents { class Rig; struct BodyPoseKey; struct Pose; }

namespace av::net {

inline constexpr std::size_t roomCapacity = 2;
inline constexpr std::size_t snapshotHistory = 128;

// Movement precision carried by the Deathmatch roster extension.
[[nodiscard]] sim::PlayerState deathmatch_snapshot_movement(const sim::PlayerState& movement);

struct WeaponSnapshot {
    std::uint8_t stance = 0, slot = 0, zoom = 0, burst = 0;
    std::uint16_t magazine = 0, ads = 0, reload = 0, equip = 0, zoomLock = 0;
    std::uint16_t health = 0, armor = 0; // Hundredths of one point.
    std::uint32_t magazines = 0; // Three slot bytes, then the consumed primary-press flag.
    std::uint16_t fireAge = 0; // Tick distance from last shot, biased by 128.
    std::optional<std::uint32_t> nominalPhase; // Q32 lag from actual last shot; negotiated parity prefix.
};

struct PlayerState {
    std::uint64_t id = 0;
    sim::PlayerState movement;
    WeaponSnapshot weapon;

    PlayerState() = default;
    PlayerState(std::uint64_t id, sim::PlayerState movement) : id(id), movement(movement) {}
    PlayerState(std::uint64_t id, double x, double y) : id(id), movement{{x, y, 0}} {}
    bool operator==(const PlayerState&) const;
    [[nodiscard]] bool same_movement(const PlayerState& other) const;
};

using PlayerStates = std::array<PlayerState, roomCapacity>;

inline constexpr std::size_t maxDeathmatchPlayers = 24;
[[nodiscard]] std::string_view deathmatch_bot_model(std::uint64_t actor);
struct DeathmatchPresentation {
    std::string weapon, skin, model, name;
    bool operator==(const DeathmatchPresentation&) const = default;
};
struct DeathmatchPlayer {
    PlayerState player;
    std::uint32_t life = 0;
    bool bot = false, protectedSpawn = false;
    std::uint16_t kills = 0, deaths = 0;
    std::optional<DeathmatchPresentation> presentation;
    std::optional<std::uint16_t> pingMs;
    std::uint16_t assists = 0;
    [[nodiscard]] std::string_view model() const
    {
        if (presentation) return presentation->model;
        return bot ? deathmatch_bot_model(player.id) : std::string_view{};
    }
    bool operator==(const DeathmatchPlayer&) const = default;
};

[[nodiscard]] inline bool valid_dm_identity(std::string_view text, std::size_t limit, bool model = false)
{
    if (text == "." || text == "..") return false;
    return text.size() <= limit &&
        text.find_first_not_of(model ? "abcdefghijklmnopqrstuvwxyz0123456789._-:" :
                                     "abcdefghijklmnopqrstuvwxyz0123456789._-") == text.npos;
}

inline constexpr std::size_t maxDmPlayerName = 24;
[[nodiscard]] inline bool dm_presentation_valid(const DeathmatchPlayer& row)
{
    const auto& look = row.presentation;
    const auto slot = row.player.weapon.slot;
    return look && slot && slot <= 3 && !look->weapon.empty() &&
        valid_dm_identity(look->weapon, maxEventIdentity) &&
        valid_dm_identity(look->skin, maxSkinIdentity) &&
        valid_dm_identity(look->model, maxSkinIdentity, true) &&
        look->name.size() <= maxDmPlayerName;
}

// The server names the shooter for current peers. A stale life has no muzzle to anchor to.
[[nodiscard]] inline std::uint64_t deathmatch_shot_actor(std::span<const DeathmatchPlayer> roster,
                                                       const ShotEvent& shot)
{
    if (!shot.actorId) return 0;
    for (const auto& row : roster)
        if (row.player.id == shot.actorId) return row.life == shot.actorLife ? shot.actorId : 0;
    return 0;
}

struct SnapshotTurn {
    std::uint64_t id;
    agents::PlantedTurn state;
    bool operator==(const SnapshotTurn&) const = default;
};

[[nodiscard]] agents::PlantedTurn snapshot_turn(const agents::PlantedTurn& turn);

struct SnapshotBody {
    std::uint64_t id{};
    std::string packed;
    std::shared_ptr<const agents::BodyPoseKey> key;
    bool operator==(const SnapshotBody& other) const { return id == other.id && packed == other.packed; }
};

struct ObservedWeaponPose {
    Tick presentationTick = 0, equipTicks = 0;
    sim::ViewAngles cameraRecoil{};
    std::optional<ObservedViewInput> input;
    bool operator==(const ObservedWeaponPose& other) const
    {
        return presentationTick == other.presentationTick && equipTicks == other.equipTicks &&
            cameraRecoil.yaw == other.cameraRecoil.yaw && cameraRecoil.pitch == other.cameraRecoil.pitch &&
            input == other.input;
    }
};

[[nodiscard]] std::optional<SnapshotBody> snapshot_body(
    std::uint64_t id, const agents::Rig& rig, const agents::Pose& pose);

struct Snapshot {
    Tick tick = 0;
    PlayerStates players{};
    std::optional<DuelState> duel;
    std::uint32_t generation = 0;
    bool arenaWaiting = false; // Unpaired in the always-on arena.
    std::uint32_t mapDoors = 0;
    std::vector<std::uint8_t> doorDamage{};
    std::vector<std::uint16_t> extraMapDoors{};
    std::vector<DeathmatchPlayer> deathmatch{};
    bool deathmatchActive = false, protectedSpawn = false;
    std::uint16_t deathmatchAssists = 0;
    std::optional<DeathmatchBoundary> deathmatchBoundary;
    std::optional<DeathmatchWallState> deathmatchWalls;
    std::optional<std::vector<SnapshotTurn>> turns;
    std::optional<SnapshotBody> bodyPose;
    std::optional<sim::NeonPrediction> neonPrediction;
    std::optional<ObservedWeaponPose> observedPose;
    std::optional<std::array<SlotSkins, roomCapacity>> observedSkins;
    [[nodiscard]] const agents::PlantedTurn* turn_for(std::uint64_t id) const;
    [[nodiscard]] const DeathmatchBoundary* active_deathmatch_boundary() const {
        return deathmatchActive && duel && duel->phase != DuelPhase::loading && deathmatchBoundary &&
            deathmatchBoundary->valid() && deathmatchBoundary->mapGeneration == duel->mapGeneration
                ? &*deathmatchBoundary : nullptr;
    }
    bool operator==(const Snapshot&) const = default;
};

// Match acknowledged appearance metadata to the actual transmitted projection.
inline void project_deathmatch_presentation(Snapshot& snapshot, bool enabled)
{
    for (auto& row : snapshot.deathmatch)
        if (!enabled || !snapshot.deathmatchActive || !dm_presentation_valid(row))
            row.presentation.reset();
}

class SnapshotHistory {
public:
    void save(std::uint64_t sequence, const Snapshot& snapshot);
    [[nodiscard]] const Snapshot* find(std::uint64_t sequence) const;

private:
    struct Entry {
        std::uint64_t sequence = 0;
        Snapshot snapshot;
    };
    // Allocated by the first save: empty seats stay small and moving a player to a room is cheap.
    std::vector<Entry> entries_;
};

void keep_deathmatch_looks(Snapshot& snapshot, const Snapshot& previous);
[[nodiscard]] std::string encode_snapshot(const Snapshot& snapshot, std::uint64_t baseline,
                                          const SnapshotHistory& history,
                                          std::uint64_t eventThrough = 0,
                                          std::span<const RoomEvent> events = {},
                                          std::size_t* eventsWritten = nullptr,
                                          GameProtocol protocol = GameProtocol::current,
                                          bool eventWeapons = false,
                                          bool parityState = false,
                                          bool foleyMetadata = false,
                                          bool shotActors = false,
                                          bool dmPresentation = false,
                                          bool dmNames = false);
[[nodiscard]] std::optional<Snapshot> decode_snapshot(Reader& body,
                                                     const SnapshotHistory& history,
                                                     EventBatch* events = nullptr);

} // namespace av::net
