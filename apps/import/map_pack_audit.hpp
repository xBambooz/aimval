#pragma once

#include "map_texture_dedup.hpp"
#include <array>
#include <cstdint>

namespace av::import {

struct MapGeometryAudit {
    std::uint64_t triangle_primitives{}, triangles{}, vertex_slots{}, referenced_vertices{};
    std::uint64_t unused_vertices{}, malformed_primitives{}, skipped_modes{};
    std::uint64_t cache16_misses{}, cache32_misses{};
    std::uint64_t used_materials{}, max_primitives_per_material{}, small_primitives{}, unbound_primitives{};
};

// Per-source-primitive LRU post-transform cache model. This is NOT GPU
// counters or exact runtime batching; it provides a reproducible locality
// diagnostic without modifying geometry or alpha/decal draw order.
template<std::size_t N>
struct IndexCache {
    std::array<std::uint32_t, N> entries{};
    std::size_t count{};
    std::uint64_t misses{};
    void use(std::uint32_t index)
    {
        std::size_t i = 0;
        while (i < count && entries[i] != index) ++i;
        if (i == count) {
            ++misses;
            if (count < N) ++count;
            else --i;
        }
        while (i > 0) { entries[i] = entries[i - 1]; --i; }
        entries[0] = index;
    }
};

inline MapGeometryAudit audit_map_geometry(const assets::Scene& scene)
{
    MapGeometryAudit out;
    std::vector<std::uint64_t> material_counts(scene.materials.size());
    for (const auto& mesh : scene.meshes) for (const auto& primitive : mesh.primitives) {
        if (primitive.mode != 4) { ++out.skipped_modes; continue; }
        if (primitive.indices.empty()) continue;
        if (primitive.indices.size() % 3 ||
            std::ranges::any_of(primitive.indices, [&](auto i) { return i >= primitive.vertices.size(); })) {
            ++out.malformed_primitives;
            continue;
        }
        ++out.triangle_primitives;
        const auto triangles = primitive.indices.size() / 3;
        out.triangles += triangles;
        out.small_primitives += triangles <= 32;
        if (primitive.material < material_counts.size()) ++material_counts[primitive.material];
        else ++out.unbound_primitives;
        out.vertex_slots += primitive.vertices.size();
        std::vector<bool> referenced(primitive.vertices.size());
        std::uint64_t unique = 0;
        IndexCache<16> small;
        IndexCache<32> large;
        for (auto index : primitive.indices) {
            if (!referenced[index]) { referenced[index] = true; ++unique; }
            small.use(index);
            large.use(index);
        }
        out.referenced_vertices += unique;
        out.unused_vertices += primitive.vertices.size() - unique;
        out.cache16_misses += small.misses;
        out.cache32_misses += large.misses;
    }
    for (const auto count : material_counts) {
        out.used_materials += count > 0;
        out.max_primitives_per_material = std::max(out.max_primitives_per_material, count);
    }
    return out;
}

} // namespace av::import
