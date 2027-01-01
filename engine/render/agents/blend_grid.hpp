#pragma once

#include <glm/common.hpp>
#include <glm/vec2.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>
#include <utility>
#include <vector>

namespace av::agents {

// Unreal's 2D blendspace: samples joined into Delaunay triangles, their weights baked at the nodes of a
// square grid over [-half, half] and read back bilinearly. cells 0 means the sheet's grid is unknown.
struct BlendGrid {
    std::vector<glm::vec2> points;
    std::vector<std::array<int, 3>> triangles;
    float half{};
    int cells{};

    // Bowyer-Watson. The tiny per point offset settles the many cocircular samples one way.
    void triangulate()
    {
        const int n = static_cast<int>(points.size());
        std::vector<glm::dvec2> p;
        for (int i = 0; i < n; ++i) p.emplace_back(points[i].x + i * 1e-4, points[i].y + i * i * 1e-6);
        p.insert(p.end(), {{-1e6, -1e6}, {1e6, -1e6}, {0, 1e6}});
        std::vector<std::array<int, 3>> all{{n, n + 1, n + 2}};
        for (int i = 0; i < n; ++i) {
            std::map<std::pair<int, int>, int> edges;
            std::erase_if(all, [&](const std::array<int, 3>& t) {
                const auto a = p[t[0]] - p[i], b = p[t[1]] - p[i], c = p[t[2]] - p[i];
                const auto side = p[t[1]] - p[t[0]], other = p[t[2]] - p[t[0]];
                const double turn = side.x * other.y - side.y * other.x;
                const double in = (a.x * a.x + a.y * a.y) * (b.x * c.y - c.x * b.y) -
                    (b.x * b.x + b.y * b.y) * (a.x * c.y - c.x * a.y) +
                    (c.x * c.x + c.y * c.y) * (a.x * b.y - b.x * a.y);
                if (turn * in <= 0) return false;
                for (int e = 0; e < 3; ++e) ++edges[std::minmax(t[e], t[(e + 1) % 3])];
                return true;
            });
            for (const auto& [edge, count] : edges) {
                if (count == 1) all.push_back({edge.first, edge.second, i});
            }
        }
        std::erase_if(all, [n](const auto& t) { return t[0] >= n || t[1] >= n || t[2] >= n; });
        triangles = std::move(all);
    }

    // Adds `scale` times the weights at one position: the containing triangle, else the nearest one
    // with its weights clamped to the hull.
    void triangle_weights(glm::vec2 at, float scale, std::span<float> out) const
    {
        float best = -1e9f;
        std::array<float, 3> weights{};
        std::array<int, 3> corners{};
        for (const auto& t : triangles) {
            const auto a = points[t[0]], b = points[t[1]], c = points[t[2]];
            const float d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
            if (std::abs(d) < 1e-3f) continue;
            const float u = ((b.y - c.y) * (at.x - c.x) + (c.x - b.x) * (at.y - c.y)) / d;
            const float v = ((c.y - a.y) * (at.x - c.x) + (a.x - c.x) * (at.y - c.y)) / d;
            const float low = std::min({u, v, 1 - u - v});
            if (low <= best) continue;
            best = low;
            weights = {u, v, 1 - u - v};
            corners = t;
            if (low >= -1e-5f) break;
        }
        float total = 0;
        for (auto& w : weights) total += w = std::max(w, 0.f);
        if (total <= 0) return;
        for (int i = 0; i < 3; ++i) out[corners[i]] += scale * weights[i] / total;
    }

    // One weight per point, written into `out` (sized to points).
    void sample(glm::vec2 at, std::span<float> out) const
    {
        std::ranges::fill(out, 0.f);
        const float size = 2 * half / static_cast<float>(cells);
        const auto cell = glm::clamp((at + half) / size, glm::vec2(0), glm::vec2(static_cast<float>(cells)));
        const auto low = glm::min(glm::floor(cell), glm::vec2(static_cast<float>(cells - 1)));
        const auto f = cell - low;
        for (int x = 0; x < 2; ++x) for (int y = 0; y < 2; ++y) {
            const float share = (x ? f.x : 1 - f.x) * (y ? f.y : 1 - f.y);
            if (share > 0) triangle_weights((low + glm::vec2(x, y)) * size - half, share, out);
        }
    }
};

} // namespace av::agents
