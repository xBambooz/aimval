#pragma once

#include "av/net/moves.hpp"
#include "av/net/rewind_limits.hpp"
#include "av/net/smokes.hpp"
#include "av/net/snapshots.hpp"
#include "av/sim/abilities.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/doors.hpp"
#include "av/sim/hitscan.hpp"
#include "engine/render/agents/planted_turn.hpp"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What the client needs to join and predict an online room.
namespace av::net {

// Riot FFA Deathmatch 1.10: ordinary active guns refill; Ares/Odin gain
// at most 30 rounds. Sidearms not held, melee and other modes are unaffected.
constexpr int deathmatch_kill_magazine(std::string_view weapon, int current, int capacity)
{
    capacity = std::max(0, capacity);
    current = std::clamp(current, 0, capacity);
    if (weapon == "ares" || weapon == "odin")
        return current + std::min(30, capacity - current);
    return capacity;
}

struct TurnTuning {
    agents::TurnSettings settings;
    double seconds;
    float exitSeconds;

    [[nodiscard]] static std::optional<TurnTuning> from(const agents::Locomotion* locomotion);
    void advance(agents::PlantedTurn& turn, const sim::PlayerState& movement) const;
    void advance_gap(agents::PlantedTurn& turn, const sim::PlayerState& older,
                     const sim::PlayerState& newer, Tick ticks) const;
};

[[nodiscard]] sim::PlayerState interpolate_movement(const sim::PlayerState& a,
    const sim::PlayerState& b, double fraction);

struct SnapshotPose {
    sim::PlayerState movement;
    agents::PlantedTurn turn;
};

struct SnapshotBodyView {
    std::shared_ptr<const agents::BodyPoseKey> older, newer;
    float fraction{};
    // Presentation-only: at least one sampled key was held through a live
    // snapshot omission.
    bool carriedLive{};
};

[[nodiscard]] SnapshotBodyView sample_snapshot_body(
    std::uint64_t id, const Snapshot* older, const Snapshot* newer, double fraction);

[[nodiscard]] SnapshotPose sample_snapshot_pose(const agents::PlantedTurn& a, const agents::PlantedTurn& b,
    const sim::PlayerState& older, const sim::PlayerState& newer, Tick gap, double offset);

using PredictMove = std::function<PlayerState(PlayerState, const sim::PlayerInput&)>;

struct MovementMap {
    sim::CollisionWorld collision;
    std::array<sim::PlayerState, roomCapacity> spawns;
    sim::ProjectileWorld projectiles{};
    sim::MapDoors doors{};
};

[[nodiscard]] PlayerState predict_movement(PlayerState state, const sim::PlayerInput& input,
                                            const sim::MovementRules& rules,
                                            const sim::CollisionWorld& world,
                                            std::string_view weapon = "vandal",
                                            double zoomMoveRatio = 1,
                                            std::span<const sim::MovementBlocker> blockers = {});
// Another player as a movement blocker: capsules stop at the sum of their radii and only
// overlap while their heights do. Server and client prediction build it the same way.
[[nodiscard]] sim::MovementBlocker player_blocker(const sim::MovementRules& rules,
                                                  const PlayerState& other);

inline constexpr Tick peerTimeout = 5 * tickRate;
inline constexpr Tick emptyRoomTimeout = 60 * tickRate;

// The token room ID of the always-on arena.
inline constexpr Tag arenaRoomId{'A', 'R', 'E', 'N', 'A'};
inline constexpr Tag deathmatchRoomId{'D', 'M'};

inline constexpr std::size_t maxArenaCapacity = 64;

struct ArenaKits {
    std::uint8_t mask = 0;
    bool forceDefault = false;
    sim::AgentId selected{};
    std::array<sim::AbilityView, roomCapacity> seats{};
    std::array<std::uint8_t, roomCapacity> buttons{};
};

inline constexpr std::size_t arenaPageSize = 12;
inline constexpr std::uint8_t arenaStatePageMarker = 255;
// Older clients read a marker as a page start past the capacity and drop the page.
inline constexpr std::uint8_t arenaLookPageMarker = 254;
inline constexpr std::uint8_t arenaAfkPageMarker = 253;
inline constexpr std::uint8_t arenaAfkKick = 255;
inline constexpr std::uint8_t arenaFullNamePageFlag = 128;
inline constexpr char arenaFullNameMessage = '\x01';
inline constexpr std::size_t arenaNameSize = 18;
inline bool valid_arena_name(std::string_view name)
{
    return !name.empty() && name.size() <= arenaNameSize
        && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _.-") == name.npos
        && name.find_first_not_of(' ') != name.npos;
}
enum class ArenaChoice : std::uint8_t { roam, practice, watch, rtv, challenge, unpair, spectate, play, accept, activity };
struct ArenaRow {
    std::uint64_t session = 0, opponent = 0;
    std::uint64_t watching = 0;
    std::uint32_t kills = 0, deaths = 0, streak = 0, headshots = 0, hits = 0;
    std::uint32_t wins = 0, losses = 0, draws = 0;
    std::uint16_t ping = 0;
    std::string name;
    std::uint64_t challenge = 0, partner = 0;
    bool spectator = false;
    std::optional<std::string> look; // Player model slot; empty is the default agent, unset is unknown.
    std::string weapon; // Held weapon ID from the same roster page as the look.
};

struct RoomToken {
    Tag room{};
    Tag nonce{};
    std::uint64_t expires = 0; // Unix seconds.
    Tag signature{};
};

[[nodiscard]] std::optional<RoomToken> read_token(Reader& reader);
[[nodiscard]] Tag session_key(const Challenge& proof, const RoomToken& token);
void write_token(Writer& writer, const RoomToken& token);

[[nodiscard]] bool duel_visible(const sim::ProjectileWorld& world, sim::Vec3 a, sim::Vec3 b,
                                std::uint32_t* blocker = nullptr);

// The smokes of a snapshot's duel state as instances, and the ones blocking sight at now.
[[nodiscard]] std::vector<SmokeInstance> smoke_instances(std::span<const DuelSmokeState> wire);
[[nodiscard]] std::vector<SmokeSphere> snapshot_smokes(const std::optional<DuelState>& duel,
                                                       const SmokeTable& table, Tick now);

struct SightConfig {
    double maxRangeMeters = 90.0;
    double coneHalfAngleRadians = 51.5 * std::numbers::pi / 180.0;
    Tick lingerTicks = tickRate / 2;
};

inline constexpr SightConfig defaultSightConfig{};

// The triangles that last hid the target's head, chest and feet, kept between ticks for speed only.
using SightBlockers = std::array<std::uint32_t, 3>;

[[nodiscard]] bool duel_can_see(const sim::ProjectileWorld* world,
                                const sim::MovementRules& rules,
                                const sim::PlayerState& viewer,
                                const sim::PlayerState& target,
                                const SightConfig& config = defaultSightConfig,
                                std::span<const SmokeSphere> smokes = {},
                                SightBlockers* blockers = nullptr);

class SightTracker {
public:
    void reset() { lastSeen_.reset(); }
    [[nodiscard]] bool update(Tick now, bool directSight,
                              Tick lingerTicks = defaultSightConfig.lingerTicks)
    {
        if (directSight) {
            lastSeen_ = now;
            return true;
        }
        return lastSeen_ && now >= *lastSeen_ && now - *lastSeen_ <= lingerTicks;
    }

private:
    std::optional<Tick> lastSeen_;
};

} // namespace av::net
