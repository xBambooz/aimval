#include "av/input/raw_input.hpp"

#include "av/core/clock.hpp"

#include <commctrl.h>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace av {
namespace {

bool register_devices(HWND window)
{
    const DWORD flags = window ? 0 : RIDEV_REMOVE;
    const RAWINPUTDEVICE devices[] = {
        {0x01, 0x02, window ? RIDEV_NOLEGACY : flags, window},
        {0x01, 0x06, flags, window},
    };
    return RegisterRawInputDevices(devices, ARRAYSIZE(devices), sizeof(RAWINPUTDEVICE)) != FALSE;
}

[[noreturn]] void input_error(const char* action)
{
    throw std::system_error(GetLastError(), std::system_category(), action);
}

std::int64_t qpc_now() noexcept
{
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

constexpr std::size_t max_buffer_words = 4 * 1024 * 1024 / sizeof(std::uint64_t);
// Bound on one drain's retrieval loop. Each pass takes at least one report, so this only
// matters under a flood, where the rest waits for the next drain instead of stalling the frame.
constexpr unsigned max_batches_per_drain = 4096;
// Upper bound on events kept for one frame. Past it motion folds into the previous motion
// event, which keeps every count and loses only intermediate pitch-clamp order.
constexpr std::size_t max_events = 1u << 15;

void add_angle(double& angle, double& error, double delta)
{
    const double corrected = delta - error;
    const double next = angle + corrected;
    error = (next - angle) - corrected;
    angle = next;
}

}

bool detail::MouseClip::on_window_message(UINT message, WPARAM state,
                                          decltype(&ClipCursor) apply,
                                          decltype(&GetClipCursor) query) noexcept
{
    const bool lost_focus = (message == WM_ACTIVATE && LOWORD(state) == WA_INACTIVE) ||
        (message == WM_ACTIVATEAPP && !state) ||
        (message == WM_SIZE && state == SIZE_MINIMIZED) || message == WM_KILLFOCUS;
    if (lost_focus || message == WM_CAPTURECHANGED || message == WM_ENTERMENULOOP ||
        message == WM_ENTERSIZEMOVE) {
        update(nullptr, apply, query);
    }
    return lost_focus;
}

void detail::MouseClip::update(const RECT* bounds, decltype(&ClipCursor) apply,
                               decltype(&GetClipCursor) query) noexcept
{
    if (!bounds) {
        if (!clipped_) return;
        // A new foreground window may already have installed its own clip.
        RECT current{};
        if ((query(&current) && !EqualRect(&current, &held_)) || apply(nullptr)) {
            clipped_ = false;
        }
        return;
    }
    bool stale = !clipped_ || !EqualRect(&bounds_, bounds);
    if (!stale) {
        RECT current{};
        stale = !query(&current) || !EqualRect(&current, &held_);
    }
    if (stale && apply(bounds)) {
        bounds_ = *bounds;
        held_ = *bounds;
        RECT now{};
        if (query(&now)) held_ = now;
        clipped_ = true;
    }
}

RawInput::RawInput(const Window* window) : window_(window)
{
    if (window_ && !SetWindowSubclass(window_->handle(), window_message, 0,
                                      reinterpret_cast<DWORD_PTR>(this))) {
        throw std::runtime_error("Could not register raw input window notifications");
    }
}

LRESULT CALLBACK RawInput::window_message(HWND window, UINT message, WPARAM state,
                                          LPARAM data, UINT_PTR, DWORD_PTR self)
{
    auto& input = *reinterpret_cast<RawInput*>(self);
    if (input.clip_.on_window_message(message, state) && input.captured_) {
        // Losing and regaining focus can both happen between two frame drains.
        input.capture_interrupted_ = true;
    }
    return DefSubclassProc(window, message, state, data);
}

RawInput::~RawInput()
{
    if (window_) RemoveWindowSubclass(window_->handle(), window_message, 0);
    clip_.update(nullptr);
    if (captured_) {
        register_devices(nullptr);
        while (hidden_ != 0) {
            ShowCursor(TRUE);
            --hidden_;
        }
    }
}

void RawInput::set_capture(bool capture)
{
    if (!capture) clip_.update(nullptr);
    if (capture != captured_) {
        if (!register_devices(capture ? window_->handle() : nullptr)) {
            input_error("RegisterRawInputDevices");
        }
        captured_ = capture;
        if (capture) {
            do {
                ++hidden_;
            } while (ShowCursor(FALSE) >= 0);
        } else {
            while (hidden_ != 0) {
                ShowCursor(TRUE);
                --hidden_;
            }
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            release_state(now.QuadPart);
        }
    }
    if (capture) {
        RECT rect{};
        POINT origin{};
        if (GetClientRect(window_->handle(), &rect) &&
            ClientToScreen(window_->handle(), &origin)) {
            OffsetRect(&rect, origin.x, origin.y);
            clip_.update(&rect);
        }
    }
}

bool RawInput::drain_buffered()
{
    for (unsigned pass = 0; pass < max_batches_per_drain; ++pass) {
        UINT size = static_cast<UINT>(buffer_.size() * sizeof(std::uint64_t));
        const UINT count = GetRawInputBuffer(reinterpret_cast<PRAWINPUT>(buffer_.data()),
                                             &size, sizeof(RAWINPUTHEADER));
        if (count == UINT(-1)) {
            const DWORD error = GetLastError();
            if (error == ERROR_INSUFFICIENT_BUFFER && buffer_.size() < max_buffer_words) {
                // A single report outgrew the buffer. Nothing was read, so grow and retry.
                const std::size_t needed = (std::size_t{size} + 7) / 8;
                buffer_.resize(std::min(max_buffer_words, std::max(buffer_.size() * 2, needed)));
                ++stats_.buffer_grows;
                continue;
            }
            ++stats_.api_errors;
            stats_.last_error_code = error;
            return false;
        }
        if (count == 0) {
            return true;
        }
        note_batch(count);
        if (captured_) {
            consume(std::as_bytes(std::span{buffer_}), count, qpc_now());
        } else {
            stats_.discarded_reports += count;
        }
    }
    return true;
}

void RawInput::drain_messages()
{
    // The window pump leaves WM_INPUT in the queue, so this is the only place it is read.
    MSG message{};
    unsigned batch = 0;
    while (PeekMessageW(&message, nullptr, WM_INPUT, WM_INPUT, PM_REMOVE)) {
        // GetRawInputData needs the same alignment the buffered path keeps.
        UINT size = static_cast<UINT>(buffer_.size() * sizeof(std::uint64_t));
        const UINT bytes = GetRawInputData(reinterpret_cast<HRAWINPUT>(message.lParam), RID_INPUT,
                                           buffer_.data(), &size, sizeof(RAWINPUTHEADER));
        // We removed WM_INPUT ourselves. Windows still needs to clean up the
        // original foreground message, including on a skipped or stale report.
        if (GET_RAWINPUT_CODE_WPARAM(message.wParam) == RIM_INPUT) {
            DefWindowProcW(message.hwnd, message.message, message.wParam, message.lParam);
        }
        // A report whose data is already gone (device removed) is skipped, not an error.
        if (bytes == UINT(-1) || bytes == 0) {
            continue;
        }
        ++batch;
        if (!captured_) {
            ++stats_.discarded_reports;
            continue;
        }
        consume(std::span<const std::byte>(reinterpret_cast<const std::byte*>(buffer_.data()), bytes),
                1, qpc_now());
    }
    if (batch) note_batch(batch);
}

void RawInput::note_batch(unsigned records)
{
    ++stats_.batches;
    stats_.max_batch = std::max<std::uint64_t>(stats_.max_batch, records);
}

void RawInput::set_diagnostics(bool on)
{
    diagnostics_ = on;
    if (on) ages_us_.reserve(1u << 20);
}

InputAgeSummary RawInput::age_summary() const
{
    InputAgeSummary out;
    out.samples = ages_us_.size();
    if (ages_us_.empty()) return out;
    auto sorted = ages_us_;
    std::ranges::sort(sorted);
    const auto at = [&](double fraction) {
        return static_cast<double>(sorted[static_cast<std::size_t>(
                   fraction * static_cast<double>(sorted.size() - 1))]) / 1000.0;
    };
    out.p50_ms = at(.50);
    out.p95_ms = at(.95);
    out.p99_ms = at(.99);
    out.max_ms = static_cast<double>(sorted.back()) / 1000.0;
    return out;
}

const InputSample& RawInput::drain(bool capture)
{
    begin_sample();
    const bool interrupted = std::exchange(capture_interrupted_, false);
    set_capture(!interrupted && capture && window_ && window_->focused());
    if (standard_ || !drain_buffered()) {
        if (!standard_) ++stats_.fallback_drains;
        drain_messages();
    }
    // PeekMessageW can deliver a sent focus change while draining WM_INPUT.
    // Cancel this sample before any of it reaches smoothing or the simulation.
    if (std::exchange(capture_interrupted_, false) && captured_) {
        set_capture(false);
    }
    if (captured_) finish_sample();
    return sample_;
}

void RawInput::finish_sample()
{
    // Always consume the immediate path too: switching smoothing off flushes
    // the previous frame's pending counts into it.
    const bool smooth = retimer_.enabled();
    const bool mouse_press = smooth && std::ranges::any_of(sample_.edges, [](const auto& edge) {
        return edge.down && edge.key >= VK_LBUTTON && edge.key <= VK_XBUTTON2;
    });
    const double now_ms = smooth ? static_cast<double>(monotonic_ns()) / 1'000'000.0 : 0;
    const auto raw_dx = sample_.dx;
    const auto raw_dy = sample_.dy;
    retimer_.feed(sample_.dx, sample_.dy, now_ms);
    const auto delta = retimer_.take(now_ms - MouseRetimer::delay_ms, mouse_press);
    sample_.dx = delta.dx;
    sample_.dy = delta.dy;
    if (smooth || delta.dx != raw_dx || delta.dy != raw_dy) {
        // Parity mode never gets here. Smooth aim, or the flush that follows turning it off,
        // moves motion in time, so click-time orientation no longer exists. Replace the motion
        // with one event holding the retimed counts, ahead of the key events.
        std::erase_if(sample_.events, [](const InputEvent& event) {
            return event.kind == InputEvent::Kind::motion;
        });
        if (delta.dx || delta.dy) {
            InputEvent merged;
            merged.dx = delta.dx;
            merged.dy = delta.dy;
            merged.qpc = qpc_now();
            merged.sequence = next_sequence_++;
            sample_.events.insert(sample_.events.begin(), merged);
        }
    }
    stats_.max_events_in_sample = std::max<std::uint64_t>(stats_.max_events_in_sample,
                                                         sample_.events.size());
    if (diagnostics_) {
        const auto done = qpc_now();
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        for (const auto& event : sample_.events) {
            if (event.kind != InputEvent::Kind::motion || event.qpc == 0) continue;
            const double age_us = static_cast<double>(done - event.qpc) * 1e6 /
                                  static_cast<double>(frequency.QuadPart);
            if (ages_us_.size() < ages_us_.capacity()) ages_us_.push_back(static_cast<float>(age_us));
        }
    }
}

void RawInput::begin_sample()
{
    sample_.dx = 0;
    sample_.dy = 0;
    sample_.wheel = 0;
    sample_.edges.clear();
    sample_.events.clear();
    has_motion_ = false;
}

void RawInput::release_state(std::int64_t qpc)
{
    sample_.dx = 0;
    sample_.dy = 0;
    sample_.wheel = 0;
    wheel_rest_ = 0;
    retimer_.clear();
    has_motion_ = false;
    // edge() only records transitions. A first up releases an already published
    // press. A first down and any subsequent changes belong to the canceled sample.
    decltype(held_) changed;
    std::size_t kept = 0;
    for (const auto event : sample_.edges) {
        if (!changed[event.key] && !event.down) sample_.edges[kept++] = event;
        changed.set(event.key);
    }
    sample_.edges.resize(kept);
    // The ordered stream drops its motion and the same canceled key edges.
    decltype(held_) seen;
    std::size_t kept_events = 0;
    for (const auto& event : sample_.events) {
        if (event.kind != InputEvent::Kind::key) continue;
        if (!seen[event.key] && !event.down) sample_.events[kept_events++] = event;
        seen.set(event.key);
    }
    sample_.events.resize(kept_events);
    held_ &= ~changed;
    for (unsigned key = 0; key < held_.size(); ++key) {
        if (held_[key]) edge(key, false, qpc);
    }
}

void RawInput::edge(unsigned key, bool down, std::int64_t qpc)
{
    if (key >= 255 || held_[key] == down) {
        return;
    }
    held_[key] = down;
    sample_.edges.push_back({key, down, qpc});
    InputEvent event;
    event.kind = InputEvent::Kind::key;
    event.down = down;
    event.key = key;
    event.qpc = qpc;
    event.sequence = next_sequence_++;
    sample_.events.push_back(event);
    ++stats_.events;
    has_motion_ = false;
}

void RawInput::motion(std::int64_t dx, std::int64_t dy, std::int64_t qpc)
{
    if (dx == 0 && dy == 0) return;
    sample_.dx += dx;
    sample_.dy += dy;
    stats_.counts_x += static_cast<std::uint64_t>(dx < 0 ? -dx : dx);
    stats_.counts_y += static_cast<std::uint64_t>(dy < 0 ? -dy : dy);
    if (has_motion_) {
        auto& last = sample_.events[last_motion_];
        // Summing is exact for yaw, which has no limit, and for pitch while it keeps moving
        // one way. A reversal could change what a pitch clamp does in between, so it starts
        // a new event. A full event list merges anyway to keep every count.
        const bool same_pitch_direction = (last.dy >= 0) == (dy >= 0) || last.dy == 0 || dy == 0;
        const bool full = sample_.events.size() >= max_events;
        if (same_pitch_direction || full) {
            last.dx += dx;
            last.dy += dy;
            ++stats_.merged_motion;
            if (!same_pitch_direction) ++stats_.overflow_merges;
            return;
        }
    }
    InputEvent event;
    event.dx = dx;
    event.dy = dy;
    event.qpc = qpc;
    event.sequence = next_sequence_++;
    last_motion_ = sample_.events.size();
    has_motion_ = true;
    sample_.events.push_back(event);
    ++stats_.events;
}

void RawInput::consume(std::span<const std::byte> bytes, unsigned count, std::int64_t qpc)
{
    constexpr auto payload_offset = offsetof(RAWINPUT, data);
    for (unsigned i = 0; i < count; ++i) {
        RAWINPUTHEADER header{};
        if (bytes.size() < sizeof(header)) {
            throw std::runtime_error("Truncated raw input header");
        }
        std::memcpy(&header, bytes.data(), sizeof(header));
        if (header.dwSize < payload_offset || header.dwSize > bytes.size()) {
            throw std::runtime_error("Invalid raw input record size");
        }
        ++stats_.reports;
        const auto* data = bytes.data() + payload_offset;
        const auto payload_size = header.dwSize - payload_offset;

        if (header.dwType == RIM_TYPEKEYBOARD && payload_size >= sizeof(RAWKEYBOARD)) {
            RAWKEYBOARD key{};
            std::memcpy(&key, data, sizeof(key));
            unsigned code = key.VKey;
            const bool extended = (key.Flags & RI_KEY_E0) != 0;
            if (code == VK_SHIFT) {
                code = MapVirtualKeyW(key.MakeCode, MAPVK_VSC_TO_VK_EX);
            } else if (code == VK_CONTROL) {
                code = extended ? VK_RCONTROL : VK_LCONTROL;
            } else if (code == VK_MENU) {
                code = extended ? VK_RMENU : VK_LMENU;
            }
            if (code != 0) {
                edge(code, (key.Flags & RI_KEY_BREAK) == 0, qpc);
            }
        } else if (header.dwType == RIM_TYPEMOUSE && payload_size >= sizeof(RAWMOUSE)) {
            RAWMOUSE mouse{};
            std::memcpy(&mouse, data, sizeof(mouse));
            ++stats_.mouse_reports;
            // Absolute reports (remote desktop, tablets, some synthetic input) carry a screen
            // position, not a delta. They never turn the camera.
            if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                motion(mouse.lLastX, mouse.lLastY, qpc);
            } else {
                ++stats_.absolute_ignored;
            }
            constexpr unsigned buttons[] = {
                VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2
            };
            for (unsigned index = 0; index < std::size(buttons); ++index) {
                const unsigned down = RI_MOUSE_LEFT_BUTTON_DOWN << (2 * index);
                if (mouse.usButtonFlags & down) {
                    edge(buttons[index], true, qpc);
                }
                if (mouse.usButtonFlags & (down << 1)) {
                    edge(buttons[index], false, qpc);
                }
            }
            if (mouse.usButtonFlags & RI_MOUSE_WHEEL) {
                // High resolution wheels report partial notches, so they add up to whole
                // notches and a turn the other way drops the partial remainder.
                const int delta = static_cast<short>(mouse.usButtonData);
                if ((delta > 0) != (wheel_rest_ > 0)) wheel_rest_ = 0;
                wheel_rest_ += delta;
                sample_.wheel += wheel_rest_ / WHEEL_DELTA;
                wheel_rest_ %= WHEEL_DELTA;
            }
        }
        if (i + 1 < count) {
            const auto alignment = alignof(RAWINPUT);
            const auto stride = (std::size_t{header.dwSize} + alignment - 1) & ~(alignment - 1);
            if (stride > bytes.size()) {
                throw std::runtime_error("Truncated raw input padding");
            }
            bytes = bytes.subspan(stride);
        }
    }
}

void ViewAngles::apply_counts(std::int64_t dx, std::int64_t dy, double degrees_per_count,
                              double pitch_limit, double zoom, bool invert)
{
    const double scale = degrees_per_count * zoom;
    add_angle(yaw, yaw_error_, -static_cast<double>(dx) * scale);
    add_angle(pitch, pitch_error_, -static_cast<double>(dy) * scale * (invert ? -1 : 1));
    if (pitch < -pitch_limit || pitch > pitch_limit) {
        pitch = std::clamp(pitch, -pitch_limit, pitch_limit);
        pitch_error_ = 0;
    }
}

void ViewAngles::apply_look(const InputSample& sample, double degrees_per_count,
                            double pitch_limit, double zoom, bool invert)
{
    if (sample.events.empty()) {
        apply_counts(sample.dx, sample.dy, degrees_per_count, pitch_limit, zoom, invert);
        return;
    }
    for (const auto& event : sample.events) {
        if (event.kind == InputEvent::Kind::motion) {
            apply_counts(event.dx, event.dy, degrees_per_count, pitch_limit, zoom, invert);
        }
    }
}

void InputSample::prepend(const InputSample& earlier)
{
    if (events.empty() && (dx || dy)) {
        InputEvent own;
        own.dx = dx;
        own.dy = dy;
        events.push_back(own);
    }
    dx += earlier.dx;
    dy += earlier.dy;
    wheel += earlier.wheel;
    edges.insert(edges.begin(), earlier.edges.begin(), earlier.edges.end());
    if (earlier.events.empty() && (earlier.dx || earlier.dy)) {
        InputEvent motion_event;
        motion_event.dx = earlier.dx;
        motion_event.dy = earlier.dy;
        events.insert(events.begin(), motion_event);
    } else {
        events.insert(events.begin(), earlier.events.begin(), earlier.events.end());
    }
}

}
