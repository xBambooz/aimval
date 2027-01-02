#pragma once

#include "av/input/mouse_retimer.hpp"
#include "av/input/input_sample.hpp"
#include "av/platform/window.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <SDL3/SDL_events.h>
#endif

namespace av {

// Typing bindings use the virtual key belonging to the US position, independent of layout.
[[nodiscard]] unsigned physical_key(unsigned scan, bool extended, unsigned fallback) noexcept;
[[nodiscard]] unsigned window_physical_key(unsigned key, LPARAM data) noexcept;
[[nodiscard]] unsigned physical_key_from_layout(unsigned key) noexcept;
[[nodiscard]] bool physical_key_down(unsigned key) noexcept;
[[nodiscard]] unsigned physical_key_scan(unsigned key) noexcept;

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
struct RawInputTestAccess;

[[nodiscard]] inline constexpr bool is_side_button(unsigned key) noexcept
{
    return key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

[[nodiscard]] inline constexpr unsigned window_side_button(UINT message, WPARAM state) noexcept
{
    if (message != WM_XBUTTONDOWN && message != WM_XBUTTONDBLCLK && message != WM_XBUTTONUP) return 0;
    const auto button = HIWORD(state);
    return button == XBUTTON1 ? VK_XBUTTON1 : button == XBUTTON2 ? VK_XBUTTON2 : 0;
}

#ifndef _WIN32
// SDL reports side buttons as buttons.
[[nodiscard]] inline constexpr unsigned browser_command_key(UINT, LPARAM) noexcept { return 0; }
#else
[[nodiscard]] inline constexpr unsigned browser_command_key(UINT message, LPARAM data) noexcept
{
    if (message != WM_APPCOMMAND) return 0;
    const bool keyboard = GET_DEVICE_LPARAM(data) == FAPPCOMMAND_KEY;
    switch (GET_APPCOMMAND_LPARAM(data)) {
    case APPCOMMAND_BROWSER_BACKWARD: return keyboard ? VK_BROWSER_BACK : VK_XBUTTON1;
    case APPCOMMAND_BROWSER_FORWARD: return keyboard ? VK_BROWSER_FORWARD : VK_XBUTTON2;
    default: return 0;
    }
}

class MouseClip {
public:
    // True when a window transition invalidates the current input sample.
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
#endif
}

class RawInput {
public:
    explicit RawInput(const Window* window);
    ~RawInput();
    RawInput(const RawInput&) = delete;
    RawInput& operator=(const RawInput&) = delete;

    const InputSample& drain(bool capture);
    // Samples for presentation. Gameplay can replay the pending sample if capture survives.
    const InputSample* drain_late();
    [[nodiscard]] InputSample& late_sample() noexcept { return late_sample_; }

    // Gameplay always reads with GetRawInputBuffer (VALORANT removed its setting in patch 11.06
    // because buffered reading became the only path). Standard retrieval, one WM_INPUT message
    // at a time through GetRawInputData, stays as a developer diagnostic. On a buffered
    // failure it also reads the remaining WM_INPUT messages, after any successful batches.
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
            if (event.key < held_.size()) {
                blocked_until_release_.reset(event.key);
                held_.set(event.key, event.down);
            }
        }
    }

    void block_held_keys(const std::bitset<256>& keys) noexcept
    {
        blocked_until_release_ = keys & ~held_;
    }
    void discard_wheel() noexcept
    {
        sample_.clear_wheel();
        wheel_rest_ = hwheel_rest_ = 0;
    }
    void begin_sample();
#ifdef _WIN32
    void consume(std::span<const std::byte> bytes, unsigned count, std::int64_t qpc,
                 bool side_buttons_only = false);
#else
    void consume(const SDL_Event& event);
#endif
    // Test seam: end a drain the way drain() does, without a window.
    void finish_sample();
    void finish_late_sample() { std::swap(late_sample_, sample_); }
    // Cancel the in-progress sample, keeping one release per previously held key.
    void release_state(std::int64_t qpc);
    // A driver can deliver an X-button window message even during raw capture.
    void finish_side_buttons(std::span<const KeyEdge> window_edges);

    [[nodiscard]] const InputSample& sample() const noexcept { return sample_; }
    [[nodiscard]] bool captured_key_down(unsigned key) const noexcept
    {
        return key < held_.size() && held_[key];
    }
    [[nodiscard]] bool key_down(unsigned key) const noexcept
    {
        return (detail::is_side_button(key) && (side_held_[key - VK_XBUTTON1] || held_[key])) ||
            physical_key_down(key);
    }

    // openVaim 1.5.0 Smooth aim (mouse-retime-v1). Off by default; when on, the
    // drained mouse counts are spread over the frame span with a short delay.
    void set_smooth_aim(bool enabled) noexcept { retimer_.set_enabled(enabled); }
    [[nodiscard]] bool smooth_aim() const noexcept { return retimer_.enabled(); }

private:
    friend struct detail::RawInputTestAccess;
#ifdef _WIN32
    static LRESULT CALLBACK window_message(HWND window, UINT message, WPARAM state,
                                           LPARAM data, UINT_PTR id, DWORD_PTR self);
#else
    void window_event(const SDL_Event& event);
#endif
    void set_capture(bool capture);
    void read_queued_reports(bool discard = false, bool dispatch_passive = true);
#ifdef _WIN32
    // On failure, previously returned batches have already been removed from the queue.
    bool drain_buffered(bool discard, decltype(&GetRawInputBuffer) read = GetRawInputBuffer);
    void drain_messages(bool discard);
    void finish_passive_side_buttons(bool dispatch);
#endif
    void edge(unsigned key, bool down, std::int64_t qpc);
    void motion(std::int64_t dx, std::int64_t dy, std::int64_t qpc);
    void note_batch(unsigned records);

    const Window* window_;
    std::bitset<256> held_;
    std::bitset<256> blocked_until_release_;
    InputSample sample_;
    InputSample late_sample_;
    int wheel_rest_{};
    int hwheel_rest_{};
    // 8-byte words keep every RAWINPUT block aligned. Grows on ERROR_INSUFFICIENT_BUFFER.
    std::vector<std::uint64_t> buffer_ = std::vector<std::uint64_t>(8 * 1024);
    std::uint64_t next_sequence_{};
    std::size_t last_motion_{};
    bool has_motion_{};
    RawInputStats stats_;
    bool diagnostics_{};
    std::vector<float> ages_us_;
#ifdef _WIN32
    detail::MouseClip clip_;
#else
    std::vector<SDL_Event> queue_;
    double motion_rest_x_{};
    double motion_rest_y_{};
#endif
    MouseRetimer retimer_;
    unsigned hidden_{};
    bool captured_{};
    std::vector<KeyEdge> window_side_edges_;
    std::vector<KeyEdge> browser_commands_;
    std::bitset<2> side_held_;
    std::bitset<2> passive_presses_;
    std::bitset<2> passive_window_presses_;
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
