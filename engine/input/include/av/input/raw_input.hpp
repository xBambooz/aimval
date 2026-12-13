#pragma once

#include "av/input/mouse_retimer.hpp"
#include "av/platform/window.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>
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
    // The same motion and key edges in acquisition order. Contiguous motion is merged unless
    // the vertical direction changes (a pitch clamp makes that merge inexact). A sample built
    // by hand with only dx, dy and edges has no events and is read as motion after the edges.
    std::vector<InputEvent> events;

    // Add a late sample in front of this one, keeping aggregates and ordered events in step.
    void prepend(const InputSample& earlier);
};

// Counters for one RawInput. Plain integers, always on; the optional timing arrays are filled
// only after set_diagnostics(true).
struct RawInputStats {
    std::uint64_t reports{};            // RAWINPUT records decoded (any device type).
    std::uint64_t mouse_reports{};
    std::uint64_t batches{};            // Successful GetRawInputBuffer calls or WM_INPUT drains with data.
    std::uint64_t max_batch{};          // Most records in one batch.
    std::uint64_t counts_x{};           // Sum of |dx| delivered (relative motion only).
    std::uint64_t counts_y{};
    std::uint64_t events{};
    std::uint64_t merged_motion{};      // Motion events folded into a neighbour.
    std::uint64_t overflow_merges{};    // Motion folded because the event list hit its cap.
    std::uint64_t absolute_ignored{};   // Absolute-position reports (remote desktop, tablets).
    std::uint64_t discarded_reports{};  // Read while capture was off, dropped on purpose.
    std::uint64_t buffer_grows{};
    std::uint64_t api_errors{};
    std::uint64_t fallback_drains{};    // Drains served by WM_INPUT after a buffered failure.
    std::uint64_t last_error_code{};
    std::uint64_t max_events_in_sample{};
};

struct InputAgeSummary {
    std::size_t samples{};
    double p50_ms{};
    double p95_ms{};
    double p99_ms{};
    double max_ms{};
};

namespace detail {
class MouseClip {
public:
    // True when a focus loss invalidates the current input sample.
    bool on_window_message(UINT message, WPARAM state,
                           decltype(&ClipCursor) apply = ClipCursor,
                           decltype(&GetClipCursor) query = GetClipCursor) noexcept;
    void update(const RECT* bounds,
                decltype(&ClipCursor) apply = ClipCursor,
                decltype(&GetClipCursor) query = GetClipCursor) noexcept;

private:
    RECT bounds_{};
    // The clip Windows reported right after ours was applied. Another program that lifts or
    // changes the clip makes the current one differ, and the next update puts ours back.
    RECT held_{};
    bool clipped_{};
};
}

class RawInput {
public:
    explicit RawInput(const Window* window);
    ~RawInput();
    RawInput(const RawInput&) = delete;
    RawInput& operator=(const RawInput&) = delete;

    const InputSample& drain(bool capture);

    // Gameplay always reads with GetRawInputBuffer (VALORANT removed its setting in patch 11.06
    // because buffered reading became the only path). Standard retrieval, one WM_INPUT message
    // at a time through GetRawInputData, stays as a developer diagnostic. A drain uses exactly
    // one of the two, so a report is never read twice. If GetRawInputBuffer fails with
    // anything but a too-small buffer, that drain falls back to WM_INPUT, which still holds
    // every report the failed call did not return, and stats().api_errors counts it.
    void set_standard_retrieval(bool standard) noexcept { standard_ = standard; }
    [[nodiscard]] bool standard_retrieval() const noexcept { return standard_; }

    [[nodiscard]] const RawInputStats& stats() const noexcept { return stats_; }
    // Reports in each batch and the age of each motion event when its drain finished, sorted
    // and summarized. Age is retrieval time to end of drain, not hardware to screen.
    void set_diagnostics(bool on);
    [[nodiscard]] InputAgeSummary age_summary() const;

    // A key held across a cursor overlay must still deliver its next raw key-up.
    void sync_movement(const InputSample& movement)
    {
        for (const auto& event : movement.edges) {
            if (event.key < held_.size()) held_.set(event.key, event.down);
        }
    }

    void begin_sample();
    void consume(std::span<const std::byte> bytes, unsigned count, std::int64_t qpc);
    // Test seam: end a drain the way drain() does, without a window.
    void finish_sample();
    // Cancel the in-progress sample, keeping one release per previously held key.
    void release_state(std::int64_t qpc);

    [[nodiscard]] const InputSample& sample() const noexcept { return sample_; }

    // openVaim 1.5.0 Smooth aim (mouse-retime-v1). Off by default; when on, the
    // drained mouse counts are spread over the frame span with a short delay.
    void set_smooth_aim(bool enabled) noexcept { retimer_.set_enabled(enabled); }
    [[nodiscard]] bool smooth_aim() const noexcept { return retimer_.enabled(); }

private:
    static LRESULT CALLBACK window_message(HWND window, UINT message, WPARAM state,
                                           LPARAM data, UINT_PTR id, DWORD_PTR self);
    void set_capture(bool capture);
    // Both return false when the API failed before delivering anything, so the caller may
    // serve the drain another way without a double read.
    bool drain_buffered();
    void drain_messages();
    void edge(unsigned key, bool down, std::int64_t qpc);
    void motion(std::int64_t dx, std::int64_t dy, std::int64_t qpc);
    void note_batch(unsigned records);

    const Window* window_;
    std::bitset<256> held_;
    InputSample sample_;
    int wheel_rest_{};
    // 8-byte words keep every RAWINPUT block aligned. Grows on ERROR_INSUFFICIENT_BUFFER.
    std::vector<std::uint64_t> buffer_ = std::vector<std::uint64_t>(8 * 1024);
    std::uint64_t next_sequence_{};
    std::size_t last_motion_{};
    bool has_motion_{};
    RawInputStats stats_;
    bool diagnostics_{};
    std::vector<float> ages_us_;
    detail::MouseClip clip_;
    MouseRetimer retimer_;
    unsigned hidden_{};
    bool captured_{};
    bool capture_interrupted_{};
    bool standard_{false};
};

class ViewAngles {
public:
    // Applies the sample's ordered motion one event at a time at a single sensitivity.
    void apply_look(const InputSample& sample, double degrees_per_count, double pitch_limit,
                    double zoom = 1, bool invert = false);
    // One step of motion in counts. Pitch clamps here, so a reversal after the limit matches
    // a sequential reference instead of a summed delta.
    void apply_counts(std::int64_t dx, std::int64_t dy, double degrees_per_count,
                      double pitch_limit, double zoom = 1, bool invert = false);
    double yaw{};
    double pitch{};

private:
    double yaw_error_{};
    double pitch_error_{};
};

}
