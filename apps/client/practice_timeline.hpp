#pragma once

#include "av/sim/drill_round.hpp"

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace aimval {

class PracticeTimeline {
public:
    struct Enemy {
        std::uint32_t id;
        double x, z;
    };
    struct Sample {
        std::uint64_t tick;
        double x, z, yaw;
        std::vector<Enemy> enemies;
    };

    void record(std::uint64_t tick, av::sim::Vec3 feet, double yaw,
                std::span<const av::sim::DrillBot> bots, bool shot)
    {
        if (shot && shots_.size() < 1000000) shots_.push_back(tick);
        if ((!samples_.empty() && (tick < samples_.back().tick || tick - samples_.back().tick < 13)) ||
            samples_.size() >= 100000) return;
        Sample sample{tick, feet.x, feet.z, yaw, {}};
        for (const auto& bot : bots) {
            if (bot.alive && bot.visible && sample.enemies.size() < 128)
                sample.enemies.push_back({bot.id, bot.position.x, bot.position.z});
        }
        samples_.push_back(std::move(sample));
    }

    [[nodiscard]] const std::vector<Sample>& samples() const { return samples_; }
    [[nodiscard]] const std::vector<std::uint64_t>& shots() const { return shots_; }

private:
    std::vector<Sample> samples_;
    std::vector<std::uint64_t> shots_;
};

}
