#pragma once

#include "name_gradient.hpp"
#include <imgui.h>

#include <cfloat>

namespace aimval {

inline ImU32 name_ink(std::uint32_t rgb, ImU32 alpha = IM_COL32_A_MASK)
{
    return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 0) | (alpha & IM_COL32_A_MASK);
}

inline void draw_name(ImDrawList& draw, ImFont* font, float size, ImVec2 at, ImU32 color,
                      std::string_view name, const NameGradient& gradient, bool motion = false, double now = 0.)
{
    if (name.empty()) return;
    const char* end = name.data() + name.size();
    if (!gradient[0]) {
        draw.AddText(font, size, at, color, name.data(), end);
        return;
    }
    const auto first = draw.VtxBuffer.Size;
    const float width = std::max(1.f, font->CalcTextSizeA(size, FLT_MAX, 0, name.data(), end).x);
    draw.AddText(font, size, at, (color & IM_COL32_A_MASK) | IM_COL32(255, 255, 255, 0), name.data(), end);
    const bool animated = gradient.animated && motion;
    const double phase = animated ? name_gradient_phase(gradient, now) : 0.;
    const float scale = 100.f / gradient.motion.scale;
    for (int i = first; i < draw.VtxBuffer.Size; ++i) {
        auto& vertex = draw.VtxBuffer[i];
        const float x = (vertex.pos.x - at.x) / width;
        vertex.col = name_ink(gradient_rgb(gradient, animated ? moving_gradient_position(x, scale, phase) : x),
                              vertex.col);
    }
}

} // namespace aimval
