#pragma once

#include <bit>
#include <cstdint>

namespace av::sim {

// Iterate set shape bits in the same increasing index order as a full body.
// No allocations and no traversal of attachment slots that aren't requested.
template<class F>
constexpr void for_selected_shape(std::uint32_t mask, const F& function)
{
    while (mask) {
        function(static_cast<unsigned>(std::countr_zero(mask)));
        mask &= mask - 1;
    }
}

} // namespace av::sim
