#pragma once

#include "av/sim/collision.hpp"
#include "av/sim/movement.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace av::sim {

class ProjectileWorld;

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

struct MapDoor {
    std::string id;
    DoorKind kind = DoorKind::slide;
    DoorPhase phase = DoorPhase::closed;
    double progress = 0; // 0 closed, 1 open
    double duration = 1.0;
    bool cycle = false;
    double useDistance = 2.8;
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
    std::array<std::string, 4> sounds; // Indexed by DoorPhase.
    std::vector<DoorMotionKey> motion;

    [[nodiscard]] double openness() const;

    [[nodiscard]] std::vector<Triangle> collision() const;
    [[nodiscard]] bool active() const noexcept
    {
        return phase == DoorPhase::opening || phase == DoorPhase::closing;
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
    bool set_progress(std::string_view id, double progress);
    [[nodiscard]] bool empty() const noexcept { return doors_.empty(); }
    [[nodiscard]] std::span<const MapDoor> doors() const noexcept { return doors_; }
    // Advances every door clock. Returns true when a collision shape changed.
    bool update(double seconds);
    void update_proximity(double seconds, std::span<const Vec3> feet, const Capsule& capsule);
    // Rising edge of the use key. Toggles the nearest door in reach and view.
    [[nodiscard]] std::optional<DoorTransition> use(Vec3 feet, ViewAngles view);
    // Server or test authority: sets a door open or closed regardless of the local player.
    [[nodiscard]] bool set_open(std::string_view id, bool open, bool instant = false);
    // Replaces the collision world's dynamic triangle set from the current door pose.
    void write_collision(CollisionWorld& world, ProjectileWorld* projectiles = nullptr) const;
    // The transition emitted by the latest update, if any finished.
    [[nodiscard]] const std::vector<DoorTransition>& transitions() const noexcept
    {
        return transitions_;
    }
    [[nodiscard]] const MapDoor* find(std::string_view id) const;

private:
    std::vector<MapDoor> doors_;
    std::vector<DoorTransition> transitions_;
};

} // namespace av::sim
