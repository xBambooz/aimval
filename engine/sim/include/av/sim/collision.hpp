#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "av/core/step_surface.hpp"

#include <glm/vec3.hpp>
#include <nlohmann/json_fwd.hpp>

namespace av::sim {

using Vec3 = glm::dvec3;
using Triangle = std::array<glm::vec3, 3>;
struct StudioLevels;
struct TerrainArt;
class StepSurfaceMap;
struct MapWorlds;

struct MapRope {
    // Oriented attach volume from the source actor; invalid uses the capsule centre test only.
    struct Volume {
        Vec3 center{};
        std::array<Vec3, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        Vec3 half{};
        bool valid = false;
    };
    std::string label;
    std::vector<Vec3> points;
    // Interaction points used for the attach ray when the rope authors them.
    std::vector<Vec3> usePath;
    // Velocities are centimetres per second in the source data, divided by 100 by the sim.
    double runSpeed = 675.0;
    double walkSpeed = 345.0;
    double accel = 3500.0;
    double braking = 3500.0;
    double lateral = 10000.0;
    double useDistance = 800.0;
    double minAttachSeconds = 0.6;
    double minDetachSeconds = 0.6;
    bool detachAnywhere = true;
    bool automatic = false;
    Volume attachVolume;
    struct Bend {
        std::string mesh;
        double distance = 0;
        double startTime = 0;
        Vec3 offset{};
    };
    std::optional<Bend> bend;
};

struct Capsule {
    double radius;
    double halfHeight; // From center to foot, including the end cap.
    double stepHeight;
    double walkableNormal;
    double crouchedHalfHeight = 0; // Falls back to standing halfHeight when zero.
    bool flatFoot = true;

    [[nodiscard]] double half_height(double crouchAmount) const noexcept
    {
        const double crouched = crouchedHalfHeight > 0 ? crouchedHalfHeight : halfHeight;
        return halfHeight + (crouched - halfHeight) * crouchAmount;
    }
};

struct CollisionResult {
    Vec3 center{};
    Vec3 wallNormal{};
    bool grounded = false;
    bool hitWall = false;
    bool hitCeiling = false;
    Vec3 slideNormal{};
    Vec3 ceilingNormal{};
};

class CollisionWorld {
public:
    // Scenario blocks are a separate BVH and are checked before map terrain.
    explicit CollisionWorld(std::span<const Triangle> blocks = {});
    [[nodiscard]] static CollisionWorld load(const std::filesystem::path& file,
                                             std::span<const Triangle> blocks = {},
                                             const std::filesystem::path& ropeOverride = {});
    // Loads the collision sidecar and sibling GLB, with optional surface and rope sidecars.
    // decorFilter drops VALORANT decor meshes that do not block the pawn. Upstream parity
    // replays pass false because the reference traces were recorded with every art mesh solid.
    [[nodiscard]] static CollisionWorld load_map(const std::filesystem::path& file,
                                                 std::span<const Triangle> blocks = {},
                                                 bool decorFilter = true,
                                                 const std::filesystem::path& ropeOverride = {});
    [[nodiscard]] static StudioLevels load_studio_levels(const std::filesystem::path& file);

    [[nodiscard]] CollisionResult move(Vec3 center, Vec3 displacement, const Capsule& capsule,
                                       bool snapToGround) const;
    // Distance to the first walkable floor under origin, clamped to reach when nothing hits.
    [[nodiscard]] double floor_distance(Vec3 origin, double reach, double minNormal, bool walking = false) const
    {
        return floor_hit(origin, reach, minNormal, walking);
    }
    [[nodiscard]] bool in_kill_volume(Vec3 feet) const;
    // Footstep surface under feet from the map art materials; unknown_step_surface when the map
    // has none (scenario blocks, old content, nothing mapped there).
    [[nodiscard]] StepSurface step_surface(Vec3 feet) const;
    [[nodiscard]] std::optional<double> ray_hit(
        Vec3 origin, Vec3 direction, double maxDistance,
        double minAbsNy = -std::numeric_limits<double>::infinity()) const;
    [[nodiscard]] bool ray_blocked(Vec3 origin, Vec3 direction, double maxDistance) const;
    [[nodiscard]] bool overlaps_capsule(Vec3 center, double radius, double halfSegment) const;
    // Swept upright capsule, restricted to non-walkable wall faces.
    [[nodiscard]] bool sweep_wall_capsule(Vec3 center, Vec3 horizontal, double radius,
                                          double halfSegment, double walkableNormal) const;
    [[nodiscard]] std::span<const MapRope> ropes() const { return ropes_; }
    // Scene assembly (and tests) may inject ropes before the world is used for movement.
    void add_rope(MapRope rope) { ropes_.push_back(std::move(rope)); }
    [[nodiscard]] std::size_t triangle_count() const;
    // Terrain triangles in their source order.
    [[nodiscard]] std::vector<Triangle> terrain_triangles(bool walkableOnly = false) const;
    // Flags use terrain source order. Missing entries are walkable.
    void set_terrain_unwalkable(std::span<const std::uint8_t> flags);
    // The same map with other scenario blocks. The terrain tree is shared.
    [[nodiscard]] CollisionWorld with_blocks(std::span<const Triangle> blocks) const;
    // Moving geometry (doors) that replaces the dynamic BVH used by every query.
    void set_dynamic_triangles(std::vector<Triangle> triangles);
    [[nodiscard]] bool has_dynamic_triangles() const noexcept { return !dynamic_.triangles.empty(); }

private:
    friend MapWorlds load_map_worlds(const std::filesystem::path&, std::span<const Triangle>,
                                     std::span<const Triangle>, const std::filesystem::path&);
    static CollisionWorld load(const std::filesystem::path& file,
                               std::span<const Triangle> blocks, bool withArt,
                               bool decorFilter, const std::filesystem::path& ropeOverride);
    static CollisionWorld load(const std::filesystem::path& file, const nlohmann::json& doc,
                               std::span<const Triangle> blocks, const TerrainArt* art,
                               const std::filesystem::path& ropeOverride);

    struct Bounds {
        // The extrema come from stored float vertices. Comparisons promote them to double.
        glm::vec3 min;
        glm::vec3 max;
    };
    struct Node {
        Bounds bounds;
        std::uint32_t first;
        std::uint32_t end;
        std::uint32_t right = 0;
    };
    struct Tree {
        explicit Tree(std::vector<Triangle> source);
        void build(std::vector<Node>& output, std::size_t first, std::size_t end,
                   std::span<const Vec3> centroids);
        bool traverse(const auto& overlaps, auto&& visit) const;

        // Stored in leaf order so a leaf reads adjacent memory. order holds the source indices.
        std::vector<Triangle> triangles;
        std::vector<std::uint32_t> order;
        std::vector<Node> nodes;
    };
    static StudioLevels studio_levels(std::vector<Triangle> walls, std::vector<Triangle> solids,
                                      std::vector<Triangle> volumes, std::vector<Triangle> nav);
    struct KillVolume {
        Bounds bounds;
        std::vector<Triangle> triangles;
    };
    struct Contact {
        Vec3 normal;
        double depth;
        double faceY;
        double faceDistance;
        bool atFoot;
        double pointY;
        bool unwalkable;

        [[nodiscard]] bool supports(const Capsule& capsule) const;
    };

    // Triangles near a move, gathered once and reused by each capsule probe inside the box.
    struct Nearby {
        struct Item {
            Bounds bounds;
            const Triangle* triangle;
        };
        Vec3 min, max;
        std::array<Item, 256> items;
        std::size_t count = 0;
        const Triangle* lastHit = nullptr;
        bool usable = false;

        bool contains(Vec3 low, Vec3 high) const
        {
            return usable && low.x >= min.x && low.y >= min.y && low.z >= min.z
                && high.x <= max.x && high.y <= max.y && high.z <= max.z;
        }
    };
    // Gathers the triangles around a box unless nearby already covers it.
    void cover(Vec3 min, Vec3 max, Nearby& nearby) const;

    static constexpr std::size_t contactLimit = 32;
    using Contacts = std::array<Contact, contactLimit>;

    bool query_capsule(Vec3 center, double radius, double halfSegment,
                       Contacts* contacts, std::size_t& count, Nearby* nearby = nullptr) const;
    bool unwalkable(const Triangle& triangle) const;
    double floor_hit(Vec3 origin, double reach, double minNormal, bool flatFoot, bool* slope = nullptr) const;
    std::optional<double> flat_floor(Vec3 feet, double low, double high,
                                     const Capsule& capsule, Nearby& nearby,
                                     bool inclined) const;
    CollisionResult depenetrate(Vec3 center, const Capsule& capsule,
                                Nearby* nearby = nullptr) const;
    CollisionResult snap_down(Vec3 center, const Capsule& capsule, double reach, Nearby& nearby) const;

    // Copies share the static trees; a room's door world only owns its dynamic tree.
    std::shared_ptr<const Tree> blocks_;
    std::shared_ptr<const Tree> terrain_;
    std::shared_ptr<const std::vector<std::uint8_t>> unwalkable_;
    Tree dynamic_;
    std::vector<KillVolume> killVolumes_;
    std::vector<MapRope> ropes_;
    std::shared_ptr<const StepSurfaceMap> stepSurfaces_;
};

}
