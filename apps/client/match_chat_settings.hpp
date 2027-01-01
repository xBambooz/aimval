#pragma once

#include "chat_color.hpp"

namespace aimval {

struct ChatRect {
    float left{}, top{}, right{}, bottom{};

    bool contains(float x, float y) const
    {
        return x >= left && x < right && y >= top && y < bottom;
    }
};

struct ChatSettingsViewport {
    float backbuffer_width{}, backbuffer_height{};
    float x{}, y{}, width{}, height{};
};

} // namespace aimval
