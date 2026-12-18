#pragma once

#include "av/sim/movement.hpp"
#include "av/sim/abilities.hpp"
#include <cmath>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <utility>

namespace av::client {

class CreatorTake {
public:
    bool append(std::uint64_t tick, const av::sim::PlayerState& p, bool fire,
                const av::sim::AbilityState& a, const av::sim::MovementInput& move)
    {
        if (tick > 30 * 128 || (active_ ? tick <= last_ : tick > 1)) return false;
        const auto t = static_cast<std::int64_t>(tick);
        std::int64_t q = -1;
        if (!p.grounded) {
            for (const auto& launch : a.raze.launches)
                if (!launch.ult && launch.at == t) q = t;
            if (q < 0 && active_ && last_ + 1 == tick) q = raze_start_;
        }
        raze_start_ = q;
        int state = 0;
        std::int64_t at = -1;
        const bool reyna = a.enabled && a.agent == av::sim::AgentId::reyna;
        if (reyna && a.reyna.dismissUntil > t) { state = 8; at = a.reyna.dismissAt >= 0 ? a.reyna.dismissAt : t; }
        else if (reyna && a.reyna.recoveryUntil > t) { state = 9; at = a.reyna.dismissUntil; }
        else if (a.iso.castUntil > t) { state = 10; at = a.iso.focusAt >= 0 ? a.iso.focusAt : t; }
        else if (a.slideAt >= 0) { state = 2; at = a.slideAt; }
        else if (a.gliding) state = 5;
        else {
            if (a.tailwindPhase == 3) { state = 3; at = a.tailwindSince; }
            if (a.updraftAt >= 0 && t < a.updraftUntil && a.updraftAt >= at) { state = 4; at = a.updraftAt; }
            if (q >= 0 && q >= at) { state = 6; at = q; }
            if (state == 0 && a.highGear) { state = 1; at = a.highGearAt; }
            if (state == 0 && move.walk && p.grounded) state = 7;
        }
        if (at < 0) at = active_ && last_ + 1 == tick && rows_[last_][6] == state
            ? rows_[last_][7].get<std::int64_t>() : t;
        const double direction = state == 2 && (a.slideDirX != 0 || a.slideDirZ != 0) ? std::atan2(-a.slideDirX, -a.slideDirZ)
            : state == 3 && (a.tailwindDirX != 0 || a.tailwindDirZ != 0) ? std::atan2(-a.tailwindDirX, -a.tailwindDirZ)
            : std::hypot(p.velocity.x, p.velocity.z) > .1 ? std::atan2(-p.velocity.x, -p.velocity.z) : p.view.yaw;
        const auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
        int agent = 0;
        if (a.enabled) {
            switch (a.agent) {
            case av::sim::AgentId::jett: agent = 1; break;
            case av::sim::AgentId::neon: agent = 2; break;
            case av::sim::AgentId::raze: agent = 3; break;
            case av::sim::AgentId::reyna: agent = 4; break;
            case av::sim::AgentId::iso: agent = 5; break;
            case av::sim::AgentId::chamber: agent = 6; break;
            default: break;
            }
        }
        while (rows_.size() <= tick) rows_.push_back(nullptr);
        rows_[tick] = nlohmann::json::array({p.position.x, p.position.y, p.position.z,
                                            p.crouchAmount, fire ? 1 : 0, p.grounded ? 0 : 1,
                                            state, at, r4(p.view.yaw), r4(direction), agent});
        last_ = tick;
        active_ = true;
        return true;
    }

    nlohmann::json finish()
    {
        nlohmann::json take{{"dt", av::sim::tick_seconds}, {"last", last_},
                            {"ticks", std::move(rows_)}, {"smokes", nlohmann::json::object()}};
        rows_ = nlohmann::json::array();
        last_ = 0;
        active_ = false;
        raze_start_ = -1;
        return take;
    }

private:
    nlohmann::json rows_ = nlohmann::json::array();
    std::uint64_t last_ = 0;
    bool active_ = false;
    std::int64_t raze_start_ = -1;
};

}
