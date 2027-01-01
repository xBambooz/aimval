#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>

namespace aimval {

class TracerOriginCache {
public:
    using Point = glm::dvec3;

    template<class Tracer>
    void begin(std::uint64_t epoch, std::span<Tracer> tracers)
    {
        if (epoch_ != epoch) {
            clear();
            epoch_ = epoch;
        }
        std::erase_if(points_, [&](const auto& entry) {
            return std::ranges::none_of(tracers, [&](const auto& tracer) {
                return tracer.id == entry.first;
            });
        });
    }

    void clear() { points_.clear(); }

    Point resolve(std::uint64_t id, Point origin, Point end,
                  std::optional<Point> muzzle, bool follow, bool compatible = true)
    {
        if (!id) return origin;
        auto& anchor = points_[id];
        if (!compatible) anchor.detached = true;
        if (anchor.detached || (!follow && anchor.point)) return anchor.point.value_or(origin);
        if (muzzle && glm::dot(end - *muzzle, end - origin) > 0.) {
            anchor.point = *muzzle;
            return *muzzle;
        }
        return anchor.point.value_or(origin);
    }

private:
    std::uint64_t epoch_{};
    struct Anchor {
        std::optional<Point> point;
        bool detached{};
    };
    std::unordered_map<std::uint64_t, Anchor> points_;
};

}  // namespace aimval
