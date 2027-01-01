#pragma once

#include "av/sim/collision.hpp"
#include "av/sim/hitscan.hpp"
#include "av/sim/movement.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av::sim {

class ProjectileWorld;
struct PelletResult;
struct ProjectileTriangle;

enum class DoorKind : std::uint8_t { slide, rotate };
enum class DoorPhase : std::uint8_t { closed, opening, open, closing };

struct DoorPart {
    // Closed state world-space collision triangles.
    std::vector<Triangle> closed;
    // World-space translation at a fully open state (slide doors).
    Vec3 translation{};
};

struct DoorMotionKey {
    double time;
    double amount;
    double arrive;
    double leave;
    bool linear;
};

struct SwitchPressMotion {
    std::string mesh;
    Vec3 axis{};
    double time = 0;
    double angle = 0;
    double offset = 0;
    bool smooth = false;
    // The part stays over until the door is switched back.
    bool hold = false;
};

struct DoorDamageStage {
    double health;
    std::string mesh;
};

struct DoorHealth {
    static constexpr std::uint8_t brokenStage = 255;
    double maxHealth = 0;
    double health = 0;
    std::vector<DoorDamageStage> stages;
    // With stages this is the visible stage. Without them it is how much life is gone, 254 parts.
    std::uint8_t stage = 0;
    [[nodiscard]] double life() const noexcept { return stages.empty() ? 1 - std::min<int>(stage, 254) / 254.0 : 1; }
    [[nodiscard]] bool broken() const noexcept { return stage == brokenStage; }
    void reset();
    bool damage(double amount);
    [[nodiscard]] bool accepts(std::uint8_t value) const;
};

struct ShootableSwitch {
    DoorHealth health;
    std::string mesh;
    std::string brokenMesh;
    Vec3 center{};
    Vec3 half{};
    double timer = 0;
    double remaining = 0;
};

struct MapDoor {
    std::string id;
    DoorKind kind = DoorKind::slide;
    DoorPhase phase = DoorPhase::closed;
    double progress = 0; // 0 closed, 1 open
    double duration = 1.0;
    bool cycle = false;
    double useDistance = 2.8;
    std::vector<Vec3> switches;
    // World meters per local centimeter along each switch's local Z, for placing its prompt.
    std::vector<Vec3> switchAxes;
    std::vector<SwitchPressMotion> switchPress;
    [[nodiscard]] double switch_press_amount(const SwitchPressMotion& press) const;
    double switchCooldown = 0;
    double switchCooldownRemaining = 0;
    bool resetOnRound = false;
    bool initialOpen = false;
    // Switches need a clear line from the eye to within this distance. 0 skips the test.
    double switchSight = 0;
    // What a bullet meets, from the source door component's physical material.
    ShotSurface surface = ShotSurface::metal;
    std::optional<Vec3> triggerCenter;
    Vec3 triggerHalf{};
    Vec3 doorwayCenter{};
    Vec3 doorwayHalf{};
    double closeDelay = 0;
    double openCooldown = 0;
    double unoccupiedSeconds = 0;
    double cooldownRemaining = 0;
    // World-space pivot (centre of the doorway) and bounds radius for the use prompt.
    Vec3 center{};
    double radius = 0;
    double angle = 0; // radians rotated around the vertical axis at progress 1
    std::vector<DoorPart> parts;
    DoorHealth health;
    bool damageLights = false; // Its light strips turn red as it loses life.
    std::optional<ShootableSwitch> shootable;
    [[nodiscard]] bool broken() const noexcept { return health.broken(); }
    std::array<std::string, 4> sounds; // Indexed by DoorPhase.
    std::optional<unsigned> movementStopFadeMs; // Unset lets the movement clip finish after normal travel.
    std::vector<DoorMotionKey> motion;

    [[nodiscard]] double openness() const;

    [[nodiscard]] std::vector<Triangle> collision() const;
    [[nodiscard]] bool active() const noexcept
    {
        return !broken() && (phase == DoorPhase::opening || phase == DoorPhase::closing);
    }
};

struct DoorTransition {
    std::string id;
    bool open = false;
};

class MapDoors {
public:
    // Loads the map's doors from data/map-doors.json and the collision sidecar.
    [[nodiscard]] static MapDoors load(const std::filesystem::path& definitions,
                                       std::string_view map,
                                       const std::filesystem::path& collision);
    void add(MapDoor door);
    // The two exported door actors are ordered identically on server and client.
    [[nodiscard]] std::uint32_t packed_state() const;
    bool apply_state(std::uint32_t state);
    [[nodiscard]] std::vector<std::uint16_t> extra_motion_state() const;
    bool apply_extra_motion_state(std::span<const std::uint16_t> states);
    bool set_progress(std::string_view id, double progress);
    [[nodiscard]] bool empty() const noexcept { return doors_.empty(); }
    [[nodiscard]] std::span<const MapDoor> doors() const noexcept { return doors_; }
    // Advances every door clock. Returns true when a collision shape changed.
    bool update(double seconds);
    bool reset_round();
    // Returns true when passability changes and collision must be refreshed.
    bool damage(std::uint32_t door, double amount);
    bool damage(std::span<const PelletResult> pellets);
    bool set_breakage_enabled(bool enabled);
    [[nodiscard]] bool keeps_closed_without_breakage() const noexcept { return keepClosedWithoutBreakage_; }
    [[nodiscard]] std::vector<std::uint8_t> damage_state() const;
    bool apply_damage_state(std::span<const std::uint8_t> stages);
    void update_proximity(double seconds, std::span<const Vec3> feet, const Capsule& capsule);
    // Doors that start open stay open while a player has a client that cannot show them moving.
    void hold_open(bool hold);
    struct SwitchPlace {
        Vec3 position;
        Vec3 axis;
    };
    // False while the door ignores its switches after a press.
    [[nodiscard]] static bool switch_ready(const MapDoor& door);
    // The switch the use key would press, for the prompt.
    [[nodiscard]] std::optional<SwitchPlace> switch_in_reach(Vec3 feet, const ProjectileWorld* world = nullptr) const;
    // Rising edge of the use key. Toggles the nearest door in reach and view.
    [[nodiscard]] std::optional<DoorTransition> use(Vec3 feet, ViewAngles view,
                                                    const ProjectileWorld* world = nullptr);
    // Server or test authority: sets a door open or closed regardless of the local player.
    [[nodiscard]] bool set_open(std::string_view id, bool open, bool instant = false);
    // Replaces the collision world's dynamic triangle set from the current door pose.
    void write_collision(CollisionWorld& world, ProjectileWorld* projectiles = nullptr,
                         std::span<const ProjectileTriangle> extra = {}) const;
    // The transition emitted by the latest update, if any finished.
    [[nodiscard]] const std::vector<DoorTransition>& transitions() const noexcept
    {
        return transitions_;
    }
    [[nodiscard]] const MapDoor* find(std::string_view id) const;

private:
    struct SwitchTarget {
        std::size_t door;
        SwitchPlace place;
        double distance;
    };
    [[nodiscard]] std::optional<SwitchTarget> nearest_switch(Vec3 eye, const ProjectileWorld* world) const;

    std::vector<MapDoor> doors_;
    bool holdOpen_ = false;
    bool breakageEnabled_ = true;
    bool keepClosedWithoutBreakage_ = false;
    std::vector<DoorTransition> transitions_;
};

} // namespace av::sim
