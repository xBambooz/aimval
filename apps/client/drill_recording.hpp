#pragma once

#include "av/sim/drill_round.hpp"

#include <cstdint>
#include <vector>

namespace av::client {

class DrillRecording {
public:
    explicit DrillRecording(std::uint32_t seed) : seed_(seed) {}

    [[nodiscard]] std::uint32_t seed() const { return seed_; }
    [[nodiscard]] const std::vector<sim::DrillInput>& inputs() const { return inputs_; }

    bool append(std::uint64_t tick, const sim::DrillInput& input)
    {
        if (tick != inputs_.size()) return false;
        inputs_.push_back(input);
        return true;
    }

private:
    std::uint32_t seed_;
    std::vector<sim::DrillInput> inputs_;
};

}
