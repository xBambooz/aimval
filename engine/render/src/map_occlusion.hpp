#pragma once

#include "av/render/render_mt/render_jobs.hpp"
#include "map_occlusion_phases.hpp"
#include "map_data.hpp"

#include <windows.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace av::map_detail {

struct OcclusionView {
    // Unit camera axes. The half tangents are the ones the projection uses.
    std::array<float, 3> eye{}, right{}, up{}, forward{};
    float tan_x{}, tan_y{}, near_plane{};
    unsigned width{}, height{}, samples{1};
};

// Finds batches that sit completely behind the map's own walls, so neither the GPU nor the
// submit loop has to touch them. The large triangles of the drawn solid batches go into a
// coverage buffer of 8x8 pixel tiles. A pixel only counts as covered when all of its samples are,
// and every stored depth is the farthest one of its tile, so a batch is only reported hidden
// when the depth test would have rejected all of it. Any subset of the occluders is
// safe, so only faces that filled tiles the last time they were tried are used again. The
// others get another try in turn, which keeps the cost flat when the camera moves.
class MapOccluders {
public:
    // Needs AVX2. ready() stays false without it and the caller draws everything.
    void build(const Geometry& geometry, unsigned workers);
    [[nodiscard]] bool ready() const noexcept { return !faces_.empty(); }

    void begin(const OcclusionView& view);
    // Adds one drawn solid batch. A one sided batch only hides things with its front faces.
    void add(unsigned batch, const BoundingBox& box, bool two_sided);
    // Draws the added batches, then calls test(begin, end) for parts of a list of that size, from
    // several threads. hidden() is ready there and afterwards.
    template<class Test>
    void cull(std::size_t size, Test&& test)
    {
        prepare();
        run_occlusion_phases(jobs_.get(), parts,
            [&](std::size_t part) { collect(part); },
            [&] { count(); },
            [&](std::size_t band) { rasterize(band); },
            [&](std::size_t part) {
                test(size * part / parts, size * (part + 1) / parts);
            });
        remember();
    }
    [[nodiscard]] bool hidden(const BoundingBox& box) const;

private:
    // A triangle, or two flat ones that share an edge, which most walls are made of.
    struct Face {
        std::array<std::array<float, 3>, 4> points;
        std::array<float, 3> normal;
        unsigned corners{};
    };
    static void join(std::vector<Face>& faces, std::size_t begin);
    struct Range {
        unsigned begin{}, end{};
    };
    struct Queued {
        float distance{};
        unsigned batch{};
        bool two_sided{};
    };
    struct Edge {
        double x{}, slope{}; // x at pixel row zero, change per row
    };
    // Convex screen polygon. depth is 1/w as a plane over pixels.
    struct Polygon {
        std::array<Edge, 5> left, right;
        unsigned lefts{}, rights{};
        int top{}, bottom{};
        float depth{}, depth_x{}, depth_y{}, farthest{};
        unsigned face{};
    };
    static constexpr std::size_t parts = 8;
    void prepare();
    void collect(std::size_t part);
    void count();
    void rasterize(std::size_t band);
    void remember();
    void collect(const Queued& queued, std::vector<Polygon>& polygons);
    // False when the face cannot help from this side or distance.
    bool project(unsigned index, bool two_sided, std::vector<Polygon>& polygons) const;
    void rasterize_rows(int begin, int end, std::span<const Polygon> polygons,
                        std::span<unsigned> filled);

    std::unique_ptr<render_mt::RenderJobPool> jobs_;
    std::vector<Face> faces_;
    std::vector<std::uint8_t> useful_; // per face, 0 or 255
    std::vector<Range> ranges_;
    std::vector<Queued> queued_;
    std::array<std::vector<Polygon>, parts> polygons_; // near to far, one part per worker job
    std::array<std::size_t, parts + 1> offsets_{}; // of each part in one list of all polygons
    std::vector<unsigned> filled_; // tiles each polygon improved, per screen band
    // Per tile: depth of the full layer, then depth and coverage of the layer being filled.
    std::vector<float> full_, partial_;
    std::vector<std::uint64_t> coverage_;
    OcclusionView view_;
    int columns_{}, rows_{};
    unsigned frame_{};
};

}
