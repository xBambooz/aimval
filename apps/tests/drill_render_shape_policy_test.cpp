#include "../client/drill_render_shape_policy.hpp"
#include "../../engine/sim/include/av/sim/selected_shapes.hpp"
#include <array>
#include <cstdlib>
#include <iostream>

using aimval::DrillRenderShapeMode;
using aimval::drill_render_shape_mode;

constexpr bool policy()
{
    for (bool enabled : {false, true})
        for (bool rig : {false, true})
            for (bool alive : {false, true})
                for (bool anchor : {false, true}) {
                    const auto mode = drill_render_shape_mode(enabled, rig, alive, anchor);
                    const auto want = !enabled || !rig || anchor ? DrillRenderShapeMode::full :
                        alive ? DrillRenderShapeMode::skulls : DrillRenderShapeMode::none;
                    if (mode != want) return false;
                }
    return true;
}
static_assert(policy());

constexpr bool order()
{
    std::array<unsigned, 4> selected{};
    unsigned n = 0;
    av::sim::for_selected_shape(0b1000010000001000000011u,
        [&](unsigned i) { if (n < selected.size()) selected[n] = i; ++n; });
    return n == 5 && selected == std::array<unsigned, 4>{0,1,9,16};
}
static_assert(order());

int main()
{
    // Compare selected shape order against scanning the full body for every
    // single bit or pair of bits (including zero mask).
    for (unsigned a = 0; a <= 22; ++a)
        for (unsigned b = 0; b <= 22; ++b) {
            const std::uint32_t mask = (a < 22 ? (1u << a) : 0) |
                                       (b < 22 ? (1u << b) : 0);
            std::array<unsigned, 22> actual{}, expected{};
            unsigned n = 0, m = 0;
            av::sim::for_selected_shape(mask, [&](unsigned i) { actual[n++] = i; });
            for (unsigned i = 0; i < 22; ++i)
                if (mask & (1u << i)) expected[m++] = i;
            if (n != m || actual != expected) std::abort();
        }
    std::cout << "drill render shape policy passed\n";
}
