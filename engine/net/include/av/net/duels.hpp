#pragma once

#include "av/net/simulation.hpp"
#include "av/net/combat_loadout.hpp"
#include "av/net/smokes.hpp"
#include "av/sim/drill_body.hpp"

#include <numbers>
#include <optional>

namespace av::net {

struct DuelSide {
    sim::Vec3 low, high;
    double yawLow, yawHigh;
    sim::Vec3 peek;
    std::vector<sim::Vec3> checkedSpawns;
    // Extra authored spawns for this side. A round spawns on the primary area or one of these.
    std::vector<DuelSide> alts;
    // Where a peek that needs a turn changes heading. Zero for a straight peek.
    sim::Vec3 peekTurn{};
};
inline constexpr std::size_t maxDuelSpawnAlts = 16;

// A smoke authored in the Duel editor. delay is seconds from round start, 0 forms at round start.
struct DuelSmoke {
    std::uint8_t agent = 0;
    sim::Vec3 position{};
    double delay = 0;
};

struct DuelSetup {
    std::string id;
    std::array<DuelSide, roomCapacity> sides; // Attacker, defender.
    Tick freeze, limit;
    double weight;
    std::optional<bool> playerAttacker{};
    std::vector<DuelSmoke> smokes;
};

struct DuelSceneList {
    std::uint64_t revision = 0;
    std::vector<DuelSetup> scenes;
};

class DuelSceneLists {
public:
    bool publish(std::shared_ptr<const DuelSceneList> next);
    [[nodiscard]] const std::shared_ptr<const DuelSceneList>& latest() const { return latest_; }

private:
    std::shared_ptr<const DuelSceneList> latest_;
};

struct DuelMap {
    std::shared_ptr<const MovementMap> movement;
    std::shared_ptr<const DuelSceneLists> lists;
};

using LoadDuelMap = std::function<std::optional<DuelMap>(std::string_view)>;
inline constexpr Tick duelLoadTimeout = 90 * tickRate;

// snapToFloor resolves spawn heights to the walkable floor (and shrinks an area only as far as
// needed) when the authored heights fail validation. Pass false to see the authored faults.
[[nodiscard]] DuelSceneList validate_duel_list(const nlohmann::json& doc, std::string_view map,
    const MovementMap& movement, const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid,
    bool snapToFloor = true);
void validate_duel_spawns(const nlohmann::json& doc, std::string_view map,
    const sim::CollisionWorld& collision, const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid);
[[nodiscard]] std::shared_ptr<DuelSceneLists> load_duel_scene_lists(
    const std::filesystem::path& folder, std::string_view map, bool drafts,
    const MovementMap& movement, const sim::MovementRules& rules,
    const std::function<void(std::string_view, std::string_view)>& invalid,
    const std::function<void(std::string_view)>& failed = {});

struct DuelRules {
    explicit DuelRules(const std::filesystem::path& root);
    sim::WeaponRules weapons;
    sim::AbilityRules abilities;
    sim::DrillBodies bodies;
    PlayerLoadoutRules loadout;
    double health, armor, absorption;
    std::map<std::string, double, std::less<>> loadoutArmor;
    // Buyable armor: points, absorbed share, regeneration pool.
    std::map<std::string, std::array<double, 3>, std::less<>> armorKinds;
    std::map<std::string, std::vector<std::string>, std::less<>> loadoutTiers;
    Tick resultTicks;
    std::uint16_t sceneLimit = 0;
    SmokeTable smokes;
};

[[nodiscard]] std::vector<DuelSetup> load_duel_setups(const std::filesystem::path& folder,
                                                    std::string_view map, bool drafts);
[[nodiscard]] std::vector<DuelSetup> parse_duel_setups(const nlohmann::json& doc,
                                                     std::string_view map);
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
void find_duel_peeks(std::span<DuelSetup> setups, const MovementMap& map,
                     const sim::MovementRules& rules);
[[nodiscard]] std::unique_ptr<RoomSimulation> make_duel_simulation(
    std::shared_ptr<const MovementMap> map, const sim::MovementRules& movement,
    std::shared_ptr<const DuelRules> rules, std::shared_ptr<const std::vector<DuelSetup>> setups,
    std::uint32_t seed, std::string_view weapon = "vandal", std::uint16_t sceneLimit = 0);
[[nodiscard]] std::unique_ptr<RoomSimulation> make_duel_simulation(
    DuelMap map, const sim::MovementRules& movement, std::shared_ptr<const DuelRules> rules,
    std::uint32_t seed, std::string_view weapon, std::string_view name, LoadDuelMap load,
    std::uint16_t sceneLimit = 0);
[[nodiscard]] std::unique_ptr<RoomSimulation> make_pvp_simulation(
    std::shared_ptr<const MovementMap> map, const sim::MovementRules& movement,
    std::shared_ptr<const DuelRules> rules);

} // namespace av::net
