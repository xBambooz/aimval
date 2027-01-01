#pragma once

#include <array>
#include <bitset>
#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json_fwd.hpp>

namespace aimval {

struct ReplayBar {
    static constexpr std::array speeds{.25, .5, 1., 2., 4.};
    std::string name;
    std::optional<double> board_score, recorded_score;
    double score{};
    std::size_t tick{}, size{};
    std::vector<std::size_t> kills;
    int speed = 2, hover = -1;
    bool paused{}, ended{}, dragging{};
};

struct ReplayControls {
    ReplayBar bar;
    std::bitset<256> held;
    bool focused{}, leave{};
    std::optional<std::size_t> poll(bool active, float width, float height, float x, float y,
                                    const nlohmann::json& binds);
};

} // namespace aimval
