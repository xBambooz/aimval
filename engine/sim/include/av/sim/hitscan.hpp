#pragma once

#include "av/core/step_surface.hpp"
#include "av/sim/weapons.hpp"

#include <glm/gtc/quaternion.hpp>
#include <limits>
#include <nlohmann/json_fwd.hpp>

namespace av::sim {

struct TerrainArt;
struct MapWorlds;

enum class ShotSurface : std::uint8_t {
    ignored, free, glass, dirt, wood, concrete, metal, impenetrable,
};

struct ProjectileTriangle {
    Triangle vertices;
    ShotSurface surface;
    bool isVolume = false; // Stops ability projectiles only.
    // Material of the map art triangle (data/footstep-materials.json), for impact audio.
    StepSurface material = unknown_step_surface;
    std::uint32_t object = 0; // Collision instance, or zero for ungrouped geometry.
    std::uint32_t door = 0; // One-based MapDoors index.
};

struct SurfaceCrossing {
    double distance;
    ShotSurface surface;
    bool entering;
    std::uint32_t triangle;
    Vec3 normal{};
    std::uint64_t object = 0;
    std::uint32_t door = 0;
};

struct ProjectileHit {
    double distance = 0.0;
    Vec3 normal{};
    StepSurface material = unknown_step_surface;
    std::uint32_t door = 0;
};

class ProjectileWorld {
public:
    explicit ProjectileWorld(std::span<const ProjectileTriangle> triangles = {});
    // Loads the authored projectile volumes and, when present, the sibling map art.
    [[nodiscard]] static ProjectileWorld load_map(const std::filesystem::path& collision,
                                                  std::span<const Triangle> blocks = {});
    [[nodiscard]] std::size_t triangle_count() const
    {
        return bvh_->triangles.size() + (blocks_ ? blocks_->triangle_count() : 0);
    }
    void set_dynamic_triangles(std::span<const ProjectileTriangle> triangles);
    [[nodiscard]] bool shares_solid_geometry(const ProjectileWorld& other) const
    {
        return bvh_ == other.bvh_ && dynamic_ == other.dynamic_ && blocks_ == other.blocks_;
    }
    // This world plus solid scenario blocks. The copy shares the map tree and skips its rebuild.
    [[nodiscard]] ProjectileWorld with_blocks(std::span<const Triangle> blocks) const;
    // Art triangles in load order, without the blocks of with_blocks.
    [[nodiscard]] std::span<const ProjectileTriangle> triangles() const { return bvh_->triangles; }
    // The authored volumes that stop ability projectiles and nothing else.
    [[nodiscard]] std::span<const ProjectileTriangle> ability_volumes() const
    {
        return volumes_ ? std::span<const ProjectileTriangle>(volumes_->triangles)
                        : std::span<const ProjectileTriangle>{};
    }
    [[nodiscard]] std::vector<SurfaceCrossing> crossings(Vec3 origin, Vec3 direction,
                                                        double limit) const;
    // Closest triangle hit within `limit` (port: app/site/next/js/BiMsX6Xn.js:48 Al
    // with sightSkip at OkAdunfX.js:841 at 91eb5be). Ability volumes never count.
    [[nodiscard]] std::optional<ProjectileHit> raycast_solid(
        Vec3 origin, Vec3 direction,
        double limit = std::numeric_limits<double>::infinity()) const;
    // raycast_solid that also stops at the ability volumes. For flying ability projectiles only:
    // bullets, sight, blasts and aim traces pass those volumes.
    [[nodiscard]] std::optional<ProjectileHit> raycast_ability(
        Vec3 origin, Vec3 direction,
        double limit = std::numeric_limits<double>::infinity()) const;
    // The raycast_solid distance of every ray of a horizontal fan, or `limit` on a miss.
    // Directions run counterclockwise seen from above, within a quarter turn of the middle one.
    void solid_fan(Vec3 origin, std::span<const Vec3> directions, double limit,
                   std::span<double> distances) const;
    // Material of the art triangle a bullet hit at `point`, whose surface faces along `normal`,
    // found by casting a short ray into the surface. unknown_step_surface when the map carries no
    // material there (scenario blocks, authored volumes, old data). Impact audio plays it.
    [[nodiscard]] StepSurface material_at(Vec3 point, Vec3 normal) const;
    // Fast sight-line check matching upstream Fs(...) (OkAdunfX.js:39 at 91eb5be).
    [[nodiscard]] bool sight_clear(Vec3 from, Vec3 to, double margin = 0.03) const;
    // Stops at the first surface above transparentThrough. Drill shooters count glass as cover.
    // blocker names a triangle to try first and receives the one that blocked. Repeated checks
    // along almost the same line then rarely search the tree.
    [[nodiscard]] bool opaque_crossing(Vec3 origin, Vec3 direction, double limit,
                                       std::uint32_t* blocker = nullptr,
                                       ShotSurface transparentThrough = ShotSurface::glass) const;

private:
    friend MapWorlds load_map_worlds(const std::filesystem::path&, std::span<const Triangle>,
                                     std::span<const Triangle>, const std::filesystem::path&);
    static ProjectileWorld load_map(const std::filesystem::path& path, const nlohmann::json& map,
                                    std::span<const Triangle> blocks, const TerrainArt* art);
    ProjectileWorld(std::span<const ProjectileTriangle> triangles, bool retainWeaponIgnored);
    struct Node {
        Vec3 low, high;
        std::uint32_t first, last, right;
    };
    struct Bvh {
        std::vector<ProjectileTriangle> triangles;
        std::vector<std::uint32_t> order;
        std::vector<Node> nodes;
    };
    static std::shared_ptr<const Bvh> make_bvh(std::vector<ProjectileTriangle> triangles);
    static std::optional<ProjectileHit> closest(const Bvh& bvh, Vec3 origin, Vec3 direction,
                                                double limit, std::optional<ProjectileHit> best,
                                                bool skipIgnored = false);
    static void build(Bvh& bvh, std::vector<Node>& nodes, std::uint32_t first, std::uint32_t last);

    // Copies share the static tree; a room's door world only owns its dynamic part.
    std::shared_ptr<const Bvh> bvh_;
    std::shared_ptr<const Bvh> volumes_; // null without ability volumes
    std::shared_ptr<const ProjectileWorld> dynamic_;
    std::shared_ptr<const ProjectileWorld> blocks_;
};

enum class HitShapeKind { sphere, capsule, box };

struct HitShape {
    HitShapeKind kind;
    HitZone zone;
    Vec3 center{};
    glm::dquat orientation{1, 0, 0, 0};
    double radius = 0;
    double halfLength = 0;
    Vec3 halfExtents{};
};

struct ShotTarget {
    std::uint32_t id; // Must be unique among targets in the query.
    std::span<const HitShape> shapes;
    bool passThrough = true; // Humanoid targets allow a bullet to continue.
    Vec3 position{};
    std::optional<double> viewYaw;
};

struct ShotImpact {
    Vec3 point{};
    double distance = 0;
    std::optional<std::uint32_t> actor;
    std::optional<HitZone> zone;
    double damage = 0;
    double wallMultiplier = 1;
};

struct WallImpact {
    Vec3 point{};
    Vec3 normal{};
    ShotSurface surface = ShotSurface::ignored;
    bool exit = false;
    std::uint32_t door = 0;
    double damage = 0;

    // Surface classification is available on predicted and authoritative contacts.
    [[nodiscard]] bool surface_penetrable() const
    {
        return surface > ShotSurface::ignored && surface < ShotSurface::impenetrable;
    }
};

struct PelletResult {
    Vec3 origin{};
    Vec3 direction{};
    std::optional<ShotImpact> first;
    std::vector<ShotImpact> additional;
    std::vector<WallImpact> holes;
    double range = std::numeric_limits<double>::infinity();
    ShotSurface firstWallSurface = ShotSurface::ignored;
};

struct ResolvedShot {
    std::vector<PelletResult> pellets;
    std::size_t primary = 0;
};

// Directions must have unit length. Hitboxes use world-space poses supplied by the caller.
[[nodiscard]] std::optional<double> ray_hit_shape(Vec3 origin, Vec3 direction, const HitShape& shape);
[[nodiscard]] PelletResult hitscan(const ProjectileWorld& world, const WeaponRules& rules,
                                   const WeaponDefinition& weapon, Vec3 origin, Vec3 direction,
                                   std::span<const ShotTarget> targets);
[[nodiscard]] ResolvedShot resolve_weapon_shot(const ProjectileWorld& world,
                                               const WeaponRules& rules,
                                               const WeaponDefinition& weapon,
                                               const WeaponShot& shot,
                                               std::span<const ShotTarget> targets);

}
