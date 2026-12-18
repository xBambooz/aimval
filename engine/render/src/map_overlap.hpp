#pragma once

#include "map_data.hpp"

#include <span>

namespace av::map_detail {

// Map pieces meet at rounded coordinates, which leaves a crack that shows the sky. Every open
// border grows this far inside its own face, so neighbors overlap instead.
inline constexpr float seam_overlap = 0.001f;

struct OpenEdges {
    // First vertex at the same position, for every vertex.
    std::vector<unsigned> weld;
    // Both ends of an edge that one triangle of the whole mesh uses, then that triangle's third
    // corner.
    std::vector<std::array<unsigned, 3>> edges;
};

// One entry per primitive.
[[nodiscard]] std::vector<OpenEdges> find_open_edges(const assets::Mesh& mesh);
void extend_open_edges(std::span<Geometry::Vertex> vertices, const OpenEdges& open);

// Picks Batch::depth. Material names alone can lift a board over the paper pinned to it once
// the bias outgrows the gap between them, so the surface that stands in front always wins here.
// Between surfaces that share a plane, Geometry::layers decides first and names second.
void order_overlaps(Geometry& geometry, const assets::Scene& scene);

}
