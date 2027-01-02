#include "av/sim/drill_round.hpp"
#include "terrain_load.hpp"

#include <av/core/json.hpp>
#include <glm/geometric.hpp>

#if defined(_WIN32) && __has_include(<xxhash.h>)
#define XXH_INLINE_ALL
#include <xxhash.h>
#endif

#include <algorithm>
#include <fstream>
#include <iterator>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace av::sim {

namespace {

namespace fs = std::filesystem;
using TerrainDigest = std::array<std::uint64_t, 2>;

// Check the bytes, including absent sidecars. Content updates can preserve timestamps.
std::optional<TerrainDigest> terrain_digest(const fs::path& path, const fs::path& ropeOverride)
{
#if defined(_WIN32) && __has_include(<xxhash.h>)
    const auto sibling = [&](const char* suffix) {
        return path.parent_path() / path.stem().replace_extension(suffix);
    };
    const auto ropes = sibling(".ropes.json");
    std::array inputs{path, sibling(".glb"), ropes, sibling(".surfaces.json"), fs::path{}};
    std::error_code ec;
    // The explicitly selected sidecar is part of the cache key and digest.
    // Without one, retain the legacy ancestor search and sibling-art inputs.
    if (!ropeOverride.empty()) {
        inputs.back() = ropeOverride;
    } else if (path.parent_path().filename() == "aim-maps") {
        for (auto dir = path.parent_path(); !dir.empty(); dir = dir.parent_path()) {
            const auto file = dir / "data/overrides/aim-maps" / ropes.filename();
            const auto status = fs::status(file, ec);
            if (ec && status.type() != fs::file_type::not_found) return std::nullopt;
            if (fs::is_regular_file(status)) {
                inputs.back() = file;
                break;
            }
            if (dir == dir.root_path()) break;
        }
    }

    XXH3_state_t hash{};
    XXH3_128bits_reset(&hash);
    constexpr std::size_t chunk = 1024 * 1024;
    auto buffer = std::make_unique_for_overwrite<char[]>(chunk);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto& file = inputs[i];
        const bool present = !file.empty() && fs::exists(file, ec);
        if (ec || (i < 2 && !present)) return std::nullopt;
        XXH3_128bits_update(&hash, &present, sizeof(present));
        if (!present) continue;
        const auto size = fs::file_size(file, ec);
        if (ec) return std::nullopt;
        XXH3_128bits_update(&hash, &size, sizeof(size));
        std::ifstream stream(file, std::ios::binary);
        if (!stream) return std::nullopt;
        for (auto left = size; left > 0;) {
            const auto count = std::min<std::uintmax_t>(left, chunk);
            if (!stream.read(buffer.get(), count)) return std::nullopt;
            XXH3_128bits_update(&hash, buffer.get(), count);
            left -= count;
        }
        if (stream.peek() != std::char_traits<char>::eof() || stream.bad()) return std::nullopt;
    }
    const auto digest = XXH3_128bits_digest(&hash);
    return TerrainDigest{digest.low64, digest.high64};
#else
    // Shared simulation builds without the client hash header always use a fresh load.
    (void)path;
    (void)ropeOverride;
    return std::nullopt;
#endif
}

struct DrillCache {
    std::mutex mutex;
    fs::path path;
    fs::path ropeOverride;
    std::string ropeBytes;
    std::array<fs::file_time_type, 3> times;
    double normal = 0;
    std::optional<TerrainDigest> digest;
    std::optional<DrillMapWorlds> worlds;
};

DrillCache& drill_cache()
{
    static DrillCache cache;
    return cache;
}

// Upward copies of the triangles flat enough to stand on.
std::vector<Triangle> floors(std::span<const Triangle> triangles, double walkableNormal)
{
    std::vector<Triangle> result;
    for (auto triangle : triangles) {
        const auto normal = glm::cross(Vec3(triangle[1]) - Vec3(triangle[0]),
                                       Vec3(triangle[2]) - Vec3(triangle[0]));
        const double length = glm::length(normal);
        if (length <= 0 || std::abs(normal.y) < length * walkableNormal) {
            continue;
        }
        if (normal.y < 0) {
            std::swap(triangle[1], triangle[2]);
        }
        result.push_back(triangle);
    }
    return result;
}

ProjectileWorld build_ground_world(std::span<const Triangle> blocks,
                                   std::span<const Triangle> terrain, double walkableNormal)
{
    std::vector<ProjectileTriangle> solid;
    for (const auto& triangle : floors(terrain, walkableNormal)) {
        solid.push_back({triangle, ShotSurface::impenetrable});
    }
    return ProjectileWorld(solid).with_blocks(floors(blocks, walkableNormal));
}

} // namespace

// port: app/site/next/js/BiMsX6Xn.js (beautified 42145-42215, 42338-42362) @f74986c
ProjectileWorld drill_ground(const std::filesystem::path& collision,
                             std::span<const Triangle> blocks, double walkableNormal)
{
    std::vector<Triangle> terrain;
    if (!collision.empty()) {
        terrain = CollisionWorld::load_map(collision).terrain_triangles(true);
    }
    return build_ground_world(blocks, terrain, walkableNormal);
}

MapWorlds load_map_worlds(const std::filesystem::path& collisionPath,
                          std::span<const Triangle> blocks,
                          std::span<const Triangle> projectileBlocks,
                          const std::filesystem::path& ropeOverride)
{
    const auto doc = av::read_json(collisionPath);
    if (doc.at("space") != "studio-m") {
        throw std::runtime_error("Unsupported map collision space in " + collisionPath.string());
    }
    const auto art = load_terrain_art(collisionPath, doc, true, ropeOverride);
    auto projectiles = std::async(std::launch::async, [&] {
        return ProjectileWorld::load_map(collisionPath, doc, projectileBlocks, &art);
    });
    auto collision = CollisionWorld::load(collisionPath, doc, blocks, &art, ropeOverride);
    return {std::move(collision), projectiles.get()};
}

MapWorlds load_client_map_worlds(const std::filesystem::path& collisionPath,
                                 const std::filesystem::path& ropeOverride)
{
    auto& cache = drill_cache();
    {
        std::unique_lock lock(cache.mutex, std::try_to_lock);
        if (lock && cache.worlds && cache.path == collisionPath &&
            cache.ropeOverride == ropeOverride && cache.digest) {
            const auto digest = cache.digest;
            MapWorlds worlds{cache.worlds->collision, cache.worlds->projectiles};
            lock.unlock();
            if (terrain_digest(collisionPath, ropeOverride) == digest) return worlds;
        }
    }
    return load_map_worlds(collisionPath, {}, {}, ropeOverride);
}

DrillMapWorlds load_drill_map_worlds(
    const std::filesystem::path& collisionPath,
    std::span<const Triangle> blocks,
    std::span<const Triangle> projectileBlocks,
    double walkableNormal,
    const std::filesystem::path& ropeOverride)
{
    // Keeps the last map without scenario blocks. Callers get copies that share the static trees.
    auto& cache = drill_cache();

    // foo.collision.json sits beside foo.glb.
    const auto art = collisionPath.parent_path() / collisionPath.stem().replace_extension(".glb");
    // A pack-only practice map has authored collision sets without its source GLB.
    if (!fs::is_regular_file(art)) {
        auto collision = CollisionWorld::load(collisionPath, {}, ropeOverride);
        auto projectiles = ProjectileWorld::load_map(collisionPath, projectileBlocks);
        auto ground = build_ground_world(blocks, collision.terrain_triangles(true), walkableNormal);
        return {collision.with_blocks(blocks), std::move(projectiles), std::move(ground)};
    }
    std::error_code missing;
    const std::array times{std::filesystem::last_write_time(collisionPath, missing),
                           std::filesystem::last_write_time(art, missing),
                           ropeOverride.empty() ? fs::file_time_type{} :
                               fs::last_write_time(ropeOverride, missing)};
    // Explicit sidecar is small; compare its bytes as well as its path/time
    // so replacing rope metadata with the same file timestamp cannot reuse it.
    std::string ropeBytes;
    if (!ropeOverride.empty()) {
        std::ifstream stream(ropeOverride, std::ios::binary);
        if (!stream) throw std::runtime_error("Cannot read map rope sidecar: " + ropeOverride.string());
        ropeBytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        if (stream.bad()) throw std::runtime_error("Cannot read map rope sidecar: " + ropeOverride.string());
    }
    std::scoped_lock lock(cache.mutex);
    auto& cached = cache.worlds;
    if (!cached || cache.path != collisionPath || cache.ropeOverride != ropeOverride ||
        cache.ropeBytes != ropeBytes || cache.times != times || cache.normal != walkableNormal) {
        cached.reset();
        const auto digest = terrain_digest(collisionPath, ropeOverride);
        auto worlds = load_map_worlds(collisionPath, {}, {}, ropeOverride);
        auto ground = build_ground_world({}, worlds.collision.terrain_triangles(true), walkableNormal);
        // A drill built during a map update must not be offered to a Duel.
        cache.digest = digest && digest == terrain_digest(collisionPath, ropeOverride) ?
            digest : std::nullopt;
        cache.path = collisionPath;
        cache.ropeOverride = ropeOverride;
        cache.ropeBytes = std::move(ropeBytes);
        cache.times = times;
        cache.normal = walkableNormal;
        cached = DrillMapWorlds{std::move(worlds.collision), std::move(worlds.projectiles),
                                std::move(ground)};
    }
    return {cached->collision.with_blocks(blocks), cached->projectiles.with_blocks(projectileBlocks),
            cached->ground.with_blocks(floors(blocks, walkableNormal))};
}

}
