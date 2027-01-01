#pragma once

#include "av/input/input_sample.hpp"
#include "av/input/mouse_retimer.hpp"

#include <algorithm>

namespace av::detail {

// Motion-only samples use the existing delayed retimer. A discrete action
// cannot be moved across later raw motion, so deliver all prior pending counts
// before the action-bearing sample and keep its acquired event ordering.
template<class Clock>
void retime_sample(InputSample& sample, MouseRetimer& retimer, double now_ms,
                   std::uint64_t& next_sequence, Clock qpc_now)
{
    const bool smooth = retimer.enabled();
    const bool boundary = !sample.edges.empty() || sample.wheel || sample.hwheel ||
                          !sample.wheel_runs.empty();
    if (smooth && !boundary) {
        retimer.feed(sample.dx, sample.dy, now_ms);
        const auto delta = retimer.take(now_ms - MouseRetimer::delay_ms);
        sample.dx = delta.dx;
        sample.dy = delta.dy;
        std::erase_if(sample.events, [](const InputEvent& event) {
            return event.kind == InputEvent::Kind::motion;
        });
        if (delta.dx || delta.dy) {
            InputEvent merged;
            merged.dx = delta.dx;
            merged.dy = delta.dy;
            merged.qpc = qpc_now();
            merged.sequence = next_sequence++;
            sample.events.insert(sample.events.begin(), merged);
        }
        return;
    }

    // A completed wheel notch is a boundary too, but wheel_runs remain a
    // separate aggregate: no sub-frame wheel ordering is invented here.
    if (smooth) retimer.feed(0, 0, now_ms);
    const auto pending = retimer.take(now_ms - MouseRetimer::delay_ms, smooth);
    if (!pending.dx && !pending.dy) return;
    if (sample.events.empty() && (sample.dx || sample.dy)) {
        InputEvent own;
        own.dx = sample.dx;
        own.dy = sample.dy;
        own.qpc = qpc_now();
        sample.events.push_back(own);
    }
    sample.dx += pending.dx;
    sample.dy += pending.dy;
    InputEvent prefix;
    prefix.dx = pending.dx;
    prefix.dy = pending.dy;
    prefix.qpc = qpc_now();
    sample.events.insert(sample.events.begin(), prefix);
    // The retimed prefix was not a new hardware report. Assign emitted order
    // to this transformed sample; raw event timestamps and relative order stay.
    for (auto& event : sample.events) event.sequence = next_sequence++;
}

} // namespace av::detail
