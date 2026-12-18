#pragma once

#include "av/sim/movement.hpp"
#include "av/sim/abilities.hpp"
#include <cmath>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <utility>
#include <array>
#include <algorithm>

namespace av::client {

class CreatorTake {
public:
    bool append(std::uint64_t tick, const av::sim::PlayerState& p, bool fire,
                const av::sim::AbilityState& a, const av::sim::MovementInput& move,
                bool shot = false, int prior_blades = 0)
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
        auto& row = rows_[tick];
        const auto event = [&](int kind, double x = 0, double y = 0, double z = 0,
                               double u = 0, double v = 0, double w = 0) {
            const auto round = [&](double value) { return agent == 3 ? std::round(value * 1000) / 1000 : r4(value); };
            for (double value : {double(kind), round(x), round(y), round(z), round(u), round(v), round(w)}) row.push_back(value);
        };
        if (agent == 3) {
            const auto& r = a.raze;
            const auto& s = r.satchel;
            const std::array<std::int64_t, 6> now{r.throwAt, s && s->stuck ? std::int64_t(s->id) : -1,
                r.satchelBoomTick, r.equipAt, r.fireAt, r.rocketBoom ? r.rocketBoomTick : -1};
            const auto old = active_ && last_ + 1 == tick && last_agent_ == agent ? raze_events_ : std::array<std::int64_t, 6>{-1,-1,-1,-1,-1,-1};
            if (now[2] != old[2] && now[2] == t && r.satchelBoom) event(3, r.satchelBoom->x, r.satchelBoom->y, r.satchelBoom->z, r.satchelBoomArmed ? 1 : 0);
            if (now[0] != old[0] && now[0] == t && s && s->born == t) event(1, s->position.x, s->position.y, s->position.z, s->velocity.x, s->velocity.y, s->velocity.z);
            if (now[1] != old[1] && now[1] >= 0) event(2, s->position.x, s->position.y, s->position.z, s->normal.x, s->normal.y, s->normal.z);
            if (now[3] != old[3] && now[3] == t) event(4, r.quick ? 1 : 0);
            if (now[4] != old[4] && now[4] == t && r.rocket) event(5, r.rocket->position.x, r.rocket->position.y, r.rocket->position.z, r.rocket->direction.x, r.rocket->direction.y, r.rocket->direction.z);
            if (now[5] != old[5] && now[5] == t && r.rocketBoom) event(6, r.rocketBoom->x, r.rocketBoom->y, r.rocketBoom->z);
            if (old[3] >= 0 && now[3] < 0 && now[4] < 0 && old[4] < 0 && now[0] != t) event(7);
            raze_events_ = now;
        }
        if (agent == 1) {
            const bool prior = active_ && last_ + 1 == tick && last_agent_ == agent && jett_active_;
            if (a.bladestormActive && !prior) event(8);
            const bool burst = shot && a.bladeBurst;
            if (a.bladestormActive && (burst || (prior && (shot || a.blades < jett_blades_)))) {
                const double c = std::cos(p.view.pitch);
                event(9, -std::sin(p.view.yaw) * c, std::sin(p.view.pitch), -std::cos(p.view.yaw) * c,
                      burst ? std::max(1, prior_blades) : 1, burst ? 1 : 0);
            }
            if (!a.bladestormActive && prior) event(11);
            if (a.cloudburst.phase == 1 && a.cloudburst.since == t && (!active_ || last_ + 1 != tick || last_agent_ != agent || cloudburst_since_ != t)) event(12);
            jett_active_ = a.bladestormActive;
            jett_blades_ = a.blades;
            cloudburst_since_ = a.cloudburst.phase == 1 ? a.cloudburst.since : -1;
        }
        for (const auto& zone : a.cloudburst.zones) {
            if (zone.bornTick == t) { smokes_[std::to_string(tick)] = {zone.position.x, zone.position.y, zone.position.z}; break; }
        }
        last_ = tick;
        last_agent_ = agent;
        active_ = true;
        return true;
    }

    nlohmann::json finish()
    {
        nlohmann::json take{{"dt", av::sim::tick_seconds}, {"last", last_},
                            {"ticks", std::move(rows_)}, {"smokes", std::move(smokes_)}};
        rows_ = nlohmann::json::array();
        last_ = 0;
        active_ = false;
        raze_start_ = -1;
        smokes_ = nlohmann::json::object();
        raze_events_ = {-1,-1,-1,-1,-1,-1};
        jett_active_ = false;
        jett_blades_ = 5;
        cloudburst_since_ = -1;
        last_agent_ = 0;
        return take;
    }

private:
    nlohmann::json rows_ = nlohmann::json::array();
    std::uint64_t last_ = 0;
    bool active_ = false;
    std::int64_t raze_start_ = -1;
    nlohmann::json smokes_ = nlohmann::json::object();
    std::array<std::int64_t, 6> raze_events_{-1,-1,-1,-1,-1,-1};
    bool jett_active_ = false;
    int jett_blades_ = 5;
    std::int64_t cloudburst_since_ = -1;
    int last_agent_ = 0;
};

}
