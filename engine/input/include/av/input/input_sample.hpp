#pragma once

#include <cstdint>
#include <vector>

namespace av {

struct KeyEdge {
    unsigned key;
    bool down;
    std::int64_t qpc;
};

// One step of the ordered input stream. Windows hands reports over in the order it queued
// them, so `sequence` (acquisition order) and not `qpc` decides which came first. `qpc` is the
// time the report was read from Windows, not a hardware sample time, and every report of one
// GetRawInputBuffer batch shares it. Within one RAWMOUSE report the motion comes before its
// button transitions (the device reports counts gathered up to the poll, then the button
// state at the poll), buttons in index order with a press before its release.
struct InputEvent {
    enum class Kind : std::uint8_t { motion, key };
    Kind kind{Kind::motion};
    bool down{};
    unsigned key{};
    std::int64_t dx{};
    std::int64_t dy{};
    std::int64_t qpc{};
    std::uint64_t sequence{};
};

struct InputSample {
    // Frame totals, kept for consumers that only need the aggregate (HUD, free camera, render
    // snapshot). Orientation and shot aim use `events` instead.
    std::int64_t dx{};
    std::int64_t dy{};
    std::vector<KeyEdge> edges;
    // Mouse wheel notches this sample, positive for wheel up. Wheel order does not affect aim.
    int wheel{};
    // Horizontal (tilt) wheel notches this sample, positive for wheel right.
    int hwheel{};
    // The same motion and key edges in acquisition order. Contiguous motion is merged unless
    // the vertical direction changes (a pitch clamp makes that merge inexact). A sample built
    // by hand with only dx, dy and edges has no events and is read as motion after the edges.
    std::vector<InputEvent> events;
    // Completed vertical notches per report, preserving reversals within a frame.
    std::vector<int> wheel_runs;

    void clear_wheel() noexcept
    {
        wheel = hwheel = 0;
        wheel_runs.clear();
    }

    // Add a late sample in front of this one, keeping aggregates and ordered events in step.
    void prepend(const InputSample& earlier);
};

} // namespace av
