#pragma once

#include <limits>
#include <span>

namespace av::map_detail {

// The live owner describes post-culling/post-LOD batches in exact draw order.
// mergeable means identical per-draw transform/constants are guaranteed and
// the shader/pipeline has no per-draw primitive identity dependency.
struct LitBatch {
    unsigned start{}, count{}, material{};
    bool mergeable{};
};
struct LitRun {
    unsigned first_batch{}, start{}, count{}, material{}, logical_batches{};
};

template<class Describe, class Submit>
void submit_lit_runs(std::span<const unsigned> order, const Describe& describe,
                     const Submit& submit)
{
    constexpr auto max = (std::numeric_limits<unsigned>::max)();
    LitRun active{};
    const auto flush = [&] {
        if (active.logical_batches) submit(active);
        active = {};
    };
    for (const auto index : order) {
        const auto b = describe(index);
        // Keep exceptional and malformed batches in the same draw order,
        // including zero-count draws, rather than crossing them with a run.
        if (!b.mergeable || b.count == 0 || b.count % 3 || b.start > max - b.count) {
            flush();
            submit(LitRun{index, b.start, b.count, b.material, 1});
            continue;
        }
        if (active.logical_batches &&
            (active.material != b.material || active.start > max - active.count ||
             active.start + active.count != b.start || b.count > max - active.count)) flush();
        if (!active.logical_batches)
            active = {index, b.start, b.count, b.material, 1};
        else {
            active.count += b.count;
            ++active.logical_batches;
        }
    }
    flush();
}

} // namespace av::map_detail
