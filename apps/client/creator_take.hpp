#pragma once

#include "av/sim/movement.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <utility>

namespace av::client {

class CreatorTake {
public:
    bool append(std::uint64_t tick, const av::sim::PlayerState& p, bool fire)
    {
        if (tick > 30 * 128 || (active_ ? tick <= last_ : tick > 1)) return false;
        while (rows_.size() <= tick) rows_.push_back(nullptr);
        rows_[tick] = nlohmann::json::array({p.position.x, p.position.y, p.position.z,
                                            p.crouchAmount, fire ? 1 : 0, p.grounded ? 0 : 1});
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
        return take;
    }

private:
    nlohmann::json rows_ = nlohmann::json::array();
    std::uint64_t last_ = 0;
    bool active_ = false;
};

}
