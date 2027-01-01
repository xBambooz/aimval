#pragma once

#include <limits>

namespace av::map_detail {

// Caller supplies ranges in original draw order. Only contiguous ranges with
// matching raster state and identity door constants can merge. Exceptional
// draws and skipped ranges must flush before continuing.
template<class Raster>
struct SolidDepthRun {
    unsigned start{}, count{}, first_batch{};
    Raster raster{};

    template<class Draw>
    void flush(const Draw& draw)
    {
        if (count) draw(start, count, first_batch, raster);
        count = 0;
    }

    template<class Draw>
    void append(unsigned first, unsigned size, unsigned batch, Raster state, const Draw& draw)
    {
        if (!size) return;
        constexpr auto max = (std::numeric_limits<unsigned>::max)();
        if (count && (raster != state || start > max - count || start + count != first ||
                      size > max - count)) {
            flush(draw);
        }
        if (!count) {
            start = first;
            first_batch = batch;
            raster = state;
        }
        count += size;
    }
};

} // namespace av::map_detail
