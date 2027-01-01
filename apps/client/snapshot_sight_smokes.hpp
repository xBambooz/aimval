#pragma once

#include "av/net/client_types.hpp"

#include <algorithm>
#include <optional>
#include <span>
#include <vector>
#include <utility>

namespace aimval {

// Snapshot smoke activation is a function of the authoritative tick and exact
// wire list, not render alpha. Retain scratch capacity and rebuild only when
// either input changes. The smoke tuning is immutable for this session.
class SnapshotSightSmokes {
public:
    explicit SnapshotSightSmokes(av::net::SmokeTable table) : table_(std::move(table)) {}

    [[nodiscard]] std::span<const av::net::SmokeSphere> get(
        const std::optional<av::net::DuelState>& duel, av::net::Tick now)
    {
        if (!duel || duel->smokes.empty()) {
            tick_.reset();
            wire_.clear();
            spheres_.clear();
            return {};
        }
        if (tick_ != now || !std::ranges::equal(wire_, duel->smokes)) {
            tick_ = now;
            wire_ = duel->smokes;
            spheres_.clear();
            for (const auto& smoke : wire_) {
                const auto* kind = table_.find(smoke.agent);
                if (kind && av::net::smoke_blocks_sight(*kind, smoke.form, now))
                    spheres_.push_back({{smoke.position[0] / 1000.0,
                                         smoke.position[1] / 1000.0,
                                         smoke.position[2] / 1000.0}, kind->radius});
            }
        }
        return spheres_;
    }

private:
    av::net::SmokeTable table_;
    std::optional<av::net::Tick> tick_;
    std::vector<av::net::DuelSmokeState> wire_;
    std::vector<av::net::SmokeSphere> spheres_;
};

} // namespace aimval
