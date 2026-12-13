#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <ostream>
#include <string_view>

namespace av::server {

enum class TickPhase : std::size_t {
    console = 0,
    gameNet,
    admin,
    mapPoll,
    roomStep,
    report,
    count
};

struct TickPhaseStats {
    std::chrono::nanoseconds total{};
    std::chrono::nanoseconds maximum{};
    std::uint64_t samples = 0;
};

class TickPhaseProfile {
public:
    explicit TickPhaseProfile(bool enabled = false) : enabled_(enabled) {}

    [[nodiscard]] bool enabled() const { return enabled_; }

    void record(TickPhase phase, std::chrono::nanoseconds elapsed)
    {
        if (!enabled_) return;
        auto& entry = phases_[static_cast<std::size_t>(phase)];
        entry.total += elapsed;
        entry.maximum = std::max(entry.maximum, elapsed);
        ++entry.samples;
    }

    void finish_tick(std::chrono::nanoseconds total, bool late)
    {
        if (!enabled_) return;
        ++ticks_;
        if (late) ++late_;
        total_ += total;
        maximum_ = std::max(maximum_, total);
    }

    [[nodiscard]] std::uint64_t ticks() const { return ticks_; }
    [[nodiscard]] std::uint64_t late() const { return late_; }
    [[nodiscard]] const TickPhaseStats& phase(TickPhase phase) const
    {
        return phases_[static_cast<std::size_t>(phase)];
    }

    void report(std::ostream& out) const
    {
        if (!enabled_ || ticks_ == 0) return;
        const double tickCount = static_cast<double>(ticks_);
        const auto flags = out.flags();
        const auto precision = out.precision();
        out << std::fixed << std::setprecision(2)
            << "Tick phase profile: " << ticks_ << " ticks, late " << late_
            << ", mean total " << (total_.count() / (1000.0 * tickCount)) << " us"
            << ", max total " << (maximum_.count() / 1000.0) << " us";
        constexpr std::array<std::string_view, static_cast<std::size_t>(TickPhase::count)> names{
            "console", "gameNet", "admin", "mapPoll", "roomStep", "report"
        };
        for (std::size_t i = 0; i < phases_.size(); ++i) {
            const auto& entry = phases_[i];
            const double avgUs = entry.total.count() / (1000.0 * tickCount);
            const double maxUs = entry.maximum.count() / 1000.0;
            out << ", " << names[i] << " " << avgUs << " us (max " << maxUs << " us)";
        }
        out << std::endl;
        out.flags(flags);
        out.precision(precision);
    }

private:
    bool enabled_ = false;
    std::uint64_t ticks_ = 0;
    std::uint64_t late_ = 0;
    std::chrono::nanoseconds total_{};
    std::chrono::nanoseconds maximum_{};
    std::array<TickPhaseStats, static_cast<std::size_t>(TickPhase::count)> phases_{};
};

} // namespace av::server
