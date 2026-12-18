#pragma once

#include "av/sim/drill_round.hpp"

#include <cstdint>
#include <algorithm>
#include <cmath>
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
    struct Bounds { double min_x, max_x, min_z, max_z; };

    void record(std::uint64_t tick, av::sim::Vec3 feet, double yaw,
                std::span<const av::sim::DrillBot> bots, bool shot)
    {
        if (shot && shots_.size() < 1000000) shots_.push_back(tick);
        if ((!samples_.empty() && (tick < samples_.back().tick || tick - samples_.back().tick < 13)) ||
            samples_.size() >= 100000) return;
        Sample sample{tick, feet.x, feet.z, yaw, {}};
        if (samples_.empty()) bounds_ = {feet.x, feet.x, feet.z, feet.z};
        const auto include = [this](double x, double z) {
            bounds_.min_x = std::min(bounds_.min_x, x); bounds_.max_x = std::max(bounds_.max_x, x);
            bounds_.min_z = std::min(bounds_.min_z, z); bounds_.max_z = std::max(bounds_.max_z, z);
        };
        include(feet.x, feet.z);
        for (const auto& bot : bots) {
            if (bot.alive && bot.visible && sample.enemies.size() < 128) {
                sample.enemies.push_back({bot.id, bot.position.x, bot.position.z});
                include(bot.position.x, bot.position.z);
            }
        }
        samples_.push_back(std::move(sample));
    }

    [[nodiscard]] const std::vector<Sample>& samples() const { return samples_; }
    [[nodiscard]] const Bounds& bounds() const { return bounds_; }
    [[nodiscard]] const std::vector<std::uint64_t>& shots() const { return shots_; }

private:
    Bounds bounds_{};
    std::vector<Sample> samples_;
    std::vector<std::uint64_t> shots_;
};

class PracticePlayback {
public:
    void reset() { tick_ = 0; playing_ = false; }
    void play() { playing_ = true; }
    void pause() { playing_ = false; }
    [[nodiscard]] bool playing() const { return playing_; }
    [[nodiscard]] double elapsed() const { return tick_ / av::sim::tick_rate; }
    [[nodiscard]] double progress(const PracticeTimeline& timeline) const
    {
        const auto& samples = timeline.samples();
        if (samples.size() < 2 || samples.back().tick == samples.front().tick) return 0;
        return tick_ / (samples.back().tick - samples.front().tick);
    }

    void seek(const PracticeTimeline& timeline, double value)
    {
        const auto& samples = timeline.samples();
        if (samples.empty() || !std::isfinite(value)) { tick_ = 0; return; }
        tick_ = (samples.back().tick - samples.front().tick) * std::clamp(value, 0.0, 1000.0) / 1000.0;
    }

    void advance(const PracticeTimeline& timeline, double seconds, double speed)
    {
        const auto& samples = timeline.samples();
        if (samples.empty()) { reset(); return; }
        const double end = static_cast<double>(samples.back().tick - samples.front().tick);
        if (playing_ && std::isfinite(seconds) && std::isfinite(speed) && seconds > 0 && speed > 0)
            tick_ = std::min(end, tick_ + seconds * speed * av::sim::tick_rate);
        if (tick_ >= end) { tick_ = end; playing_ = false; }
    }

    [[nodiscard]] const PracticeTimeline::Sample* current_sample(const PracticeTimeline& timeline) const
    {
        const auto& samples = timeline.samples();
        if (samples.empty()) return nullptr;
        const double tick = static_cast<double>(samples.front().tick) + tick_;
        const auto it = std::upper_bound(samples.begin(), samples.end(), tick,
            [](double value, const auto& sample) { return value < static_cast<double>(sample.tick); });
        return &*(it == samples.begin() ? it : it - 1);
    }

private:
    double tick_ = 0;
    bool playing_ = false;
};

}
