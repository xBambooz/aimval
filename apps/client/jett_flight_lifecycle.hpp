#pragma once

#include "jett_world_fx.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace aimval {

// A projectile's cue follows its lifetime, not the particles' standalone lifespan.
class JettFlightLifecycle {
public:
    [[nodiscard]] static std::size_t owner(const JettCloud& cloud)
    {
        return static_cast<std::size_t>(cloud.born) * 2 + static_cast<std::size_t>(cloud.enemy);
    }

    void reset() { flights_.clear(); }

    [[nodiscard]] std::vector<std::size_t> update(std::int64_t tick, std::span<const JettCloud> clouds)
    {
        for (const auto& cloud : clouds) {
            if (cloud.flying && cloud.born >= 0 && cloud.born <= tick)
                flights_[owner(cloud)] = tick;
        }
        std::vector<std::size_t> retired;
        // Briefly tolerate a missed interpolated tick. Once absent for two ticks, destroy
        // the flight component instead of draining a stationary ribbon for several seconds.
        std::erase_if(flights_, [&](const auto& pair) {
            if (tick - pair.second < 2) return false;
            retired.push_back(pair.first);
            return true;
        });
        return retired;
    }

private:
    std::map<std::size_t, std::int64_t> flights_;
};

} // namespace aimval
