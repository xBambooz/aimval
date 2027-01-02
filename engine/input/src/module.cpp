#include "av/input/raw_input.hpp"
#include "av/input/retime_sample.hpp"

#include "av/core/clock.hpp"

#ifdef _WIN32
#include <commctrl.h>
#endif
#include <algorithm>
#include <cstring>
#include <cmath>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace av {
namespace {

constexpr std::pair<unsigned, unsigned> typing_keys[]{
    {0x02, '1'}, {0x03, '2'}, {0x04, '3'}, {0x05, '4'}, {0x06, '5'},
    {0x07, '6'}, {0x08, '7'}, {0x09, '8'}, {0x0A, '9'}, {0x0B, '0'},
    {0x0C, VK_OEM_MINUS}, {0x0D, VK_OEM_PLUS},
    {0x10, 'Q'}, {0x11, 'W'}, {0x12, 'E'}, {0x13, 'R'}, {0x14, 'T'},
    {0x15, 'Y'}, {0x16, 'U'}, {0x17, 'I'}, {0x18, 'O'}, {0x19, 'P'},
    {0x1A, VK_OEM_4}, {0x1B, VK_OEM_6},
    {0x1E, 'A'}, {0x1F, 'S'}, {0x20, 'D'}, {0x21, 'F'}, {0x22, 'G'},
    {0x23, 'H'}, {0x24, 'J'}, {0x25, 'K'}, {0x26, 'L'},
    {0x27, VK_OEM_1}, {0x28, VK_OEM_7}, {0x29, VK_OEM_3}, {0x2B, VK_OEM_5},
    {0x2C, 'Z'}, {0x2D, 'X'}, {0x2E, 'C'}, {0x2F, 'V'}, {0x30, 'B'},
    {0x31, 'N'}, {0x32, 'M'}, {0x33, VK_OEM_COMMA}, {0x34, VK_OEM_PERIOD}, {0x35, VK_OEM_2},
    {0x56, VK_OEM_102}, {0x73, 0xC1}, {0x7D, 0xC2},
};

#ifdef _WIN32
bool register_devices(HWND window, bool capture)
{
    const DWORD mouse_flags = !window ? RIDEV_REMOVE : capture ? RIDEV_NOLEGACY : 0;
    const DWORD keyboard_flags = capture ? 0 : RIDEV_REMOVE;
    const RAWINPUTDEVICE devices[] = {
        {0x01, 0x02, mouse_flags, window},
        {0x01, 0x06, keyboard_flags, capture ? window : nullptr},
    };
    return RegisterRawInputDevices(devices, ARRAYSIZE(devices), sizeof(RAWINPUTDEVICE)) != FALSE;
}

[[noreturn]] void input_error(const char* action)
{
    throw std::system_error(GetLastError(), std::system_category(), action);
}
#endif

std::int64_t qpc_now() noexcept
{
#ifdef _WIN32
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
#else
    return static_cast<std::int64_t>(monotonic_ns());
#endif
}

std::int64_t qpc_frequency() noexcept
{
#ifdef _WIN32
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    return frequency.QuadPart;
#else
    return 1'000'000'000;
#endif
}

#ifdef _WIN32
constexpr std::size_t max_buffer_words = 4 * 1024 * 1024 / sizeof(std::uint64_t);
// Bound on one drain's retrieval loop. Each pass takes at least one report, so this only
// matters under a flood, where the rest waits for the next drain instead of stalling the frame.
constexpr unsigned max_batches_per_drain = 4096;
#endif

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

unsigned physical_key(unsigned scan, bool extended, unsigned fallback) noexcept
{
    if (!extended) {
        for (const auto& [position, key] : typing_keys) {
            if (position == scan) return key;
        }
    }
    return fallback;
}

unsigned physical_key_scan(unsigned key) noexcept
{
    for (const auto& [position, code] : typing_keys) {
        if (code == key) return position;
    }
    return 0;
}

#ifdef _WIN32
unsigned window_physical_key(unsigned key, LPARAM data) noexcept
{
    const auto scan = static_cast<unsigned>(data >> 16) & 0xff;
    const bool extended = (data & (1 << 24)) != 0;
    if (scan && (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU))
        key = MapVirtualKeyW(scan | (extended ? 0xe000 : 0), MAPVK_VSC_TO_VK_EX);
    return physical_key(scan, extended, key);
}

unsigned physical_key_from_layout(unsigned key) noexcept
{
    if (!physical_key_scan(key)) return key;
    const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    return physical_key(scan & 0xff, (scan & 0xff00) != 0, key);
}

bool physical_key_down(unsigned key) noexcept
{
    if (const auto scan = physical_key_scan(key)) {
        if (const auto mapped = MapVirtualKeyW(scan, MAPVK_VSC_TO_VK)) key = mapped;
    }
    return (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
}

bool detail::MouseClip::on_window_message(UINT message, WPARAM state,
                                          decltype(&ClipCursor) apply,
                                          decltype(&GetClipCursor) query) noexcept
{
    const bool lost_focus = (message == WM_ACTIVATE && LOWORD(state) == WA_INACTIVE) ||
        (message == WM_ACTIVATEAPP && !state) ||
        (message == WM_SIZE && state == SIZE_MINIMIZED) || message == WM_KILLFOCUS;
    const bool interrupted = lost_focus || message == WM_CAPTURECHANGED ||
        message == WM_ENTERMENULOOP || message == WM_ENTERSIZEMOVE;
    if (interrupted) {
        update(nullptr, apply, query);
    }
    return interrupted;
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
    if (window_ && !register_devices(window_->handle(), false)) {
        RemoveWindowSubclass(window_->handle(), window_message, 0);
        input_error("RegisterRawInputDevices");
    }
}

LRESULT CALLBACK RawInput::window_message(HWND window, UINT message, WPARAM state,
                                          LPARAM data, UINT_PTR, DWORD_PTR self)
{
    auto& input = *reinterpret_cast<RawInput*>(self);
    if (input.clip_.on_window_message(message, state) &&
        (input.captured_ || message != WM_CAPTURECHANGED)) {
        // Losing and regaining focus can both happen between two frame drains.
        input.capture_interrupted_ = true;
        input.side_held_.reset();
    }
    if (const auto button = detail::window_side_button(message, state)) {
        const bool down = message != WM_XBUTTONUP;
        if (!down) input.side_held_.reset(button - VK_XBUTTON1);
        if (input.captured_ && !input.capture_interrupted_ && input.window_->focused()) {
            input.window_side_edges_.push_back({button, down, qpc_now()});
        } else if (!input.captured_ && down) {
            input.passive_window_presses_.set(button - VK_XBUTTON1);
        }
        return TRUE;
    }
    if (const auto key = detail::browser_command_key(message, data)) {
        if (input.captured_ && !input.capture_interrupted_ && input.window_->focused()) {
            input.browser_commands_.push_back({key, true, qpc_now()});
            return TRUE;
        }
        if (!input.captured_ && detail::is_side_button(key)) {
            input.passive_window_presses_.set(key - VK_XBUTTON1);
            return TRUE;
        }
    }
    return DefSubclassProc(window, message, state, data);
}

RawInput::~RawInput()
{
    if (window_) {
        RemoveWindowSubclass(window_->handle(), window_message, 0);
        register_devices(nullptr, false);
    }
    clip_.update(nullptr);
    if (captured_) {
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
        if (capture) {
            // A repeated keydown after closing settings or refocusing must not
            // start an action with a key that was already held outside capture.
            std::bitset<256> held;
            for (unsigned key = 1; key < 255; ++key) {
                if (key_down(key)) held.set(key);
            }
            block_held_keys(held);
        }
        if (!register_devices(window_->handle(), capture)) {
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

bool RawInput::drain_buffered(bool discard, decltype(&GetRawInputBuffer) read)
{
    for (unsigned pass = 0; pass < max_batches_per_drain; ++pass) {
        UINT size = static_cast<UINT>(buffer_.size() * sizeof(std::uint64_t));
        const UINT count = read(reinterpret_cast<PRAWINPUT>(buffer_.data()), &size, sizeof(RAWINPUTHEADER));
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
        if (!discard && !capture_interrupted_) {
            consume(std::as_bytes(std::span{buffer_}), count, qpc_now(), !captured_);
        } else {
            stats_.discarded_reports += count;
        }
    }
    return true;
}

void RawInput::drain_messages(bool discard)
{
    // The window pump leaves WM_INPUT in the queue, so this is the only place it is read.
    MSG message{};
    unsigned batch = 0;
    while (PeekMessageW(&message, nullptr, WM_INPUT, WM_INPUT, PM_REMOVE)) {
        // GetRawInputData needs the same alignment the buffered path keeps.
        UINT size = static_cast<UINT>(buffer_.size() * sizeof(std::uint64_t));
        const auto handle = reinterpret_cast<HRAWINPUT>(message.lParam);
        UINT bytes = GetRawInputData(handle, RID_INPUT, buffer_.data(), &size, sizeof(RAWINPUTHEADER));
        DWORD error = bytes == UINT(-1) ? GetLastError() : ERROR_SUCCESS;
        if (error == ERROR_INSUFFICIENT_BUFFER &&
            GetRawInputData(handle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) == 0) {
            const std::size_t needed = (std::size_t{size} + 7) / 8;
            if (needed > buffer_.size() && needed <= max_buffer_words) {
                buffer_.resize(needed);
                ++stats_.buffer_grows;
                bytes = GetRawInputData(handle, RID_INPUT, buffer_.data(), &size, sizeof(RAWINPUTHEADER));
                if (bytes == UINT(-1)) error = GetLastError();
            }
        }
        if (bytes == UINT(-1)) {
            ++stats_.api_errors;
            stats_.last_error_code = error;
        }
        // We removed WM_INPUT ourselves. Windows still needs to clean up the
        // original foreground message, including on a skipped or stale report.
        if (GET_RAWINPUT_CODE_WPARAM(message.wParam) == RIM_INPUT) {
            DefWindowProcW(message.hwnd, message.message, message.wParam, message.lParam);
        }
        if (bytes == UINT(-1) || bytes == 0) {
            continue;
        }
        ++batch;
        if (discard || capture_interrupted_) {
            ++stats_.discarded_reports;
            continue;
        }
        consume(std::span<const std::byte>(reinterpret_cast<const std::byte*>(buffer_.data()), bytes),
                1, qpc_now(), !captured_);
    }
    if (batch) note_batch(batch);
}
#endif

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
    // If capture ended during the late drain, hand its remaining releases to gameplay.
    if (!captured_) std::swap(sample_, late_sample_);
    const bool interrupted = std::exchange(capture_interrupted_, false);
    const bool acquire = !interrupted && capture && window_ && window_->focused();
    const bool relinquish = captured_ && !acquire;
    // Queued reports from before capture belong to the previous input owner.
    if (acquire && !captured_) read_queued_reports(false, false);
    if (!acquire && !captured_ && held_.any()) release_state(qpc_now());
    set_capture(acquire && window_->focused());
    read_queued_reports(interrupted, !relinquish);
    if (captured_) finish_sample();
    return sample_;
}

const InputSample* RawInput::drain_late()
{
    if (!captured_ || capture_interrupted_ || smooth_aim() || !window_->focused()) {
        return nullptr;
    }
    begin_sample();
    read_queued_reports();
    if (captured_) finish_sample();
    finish_late_sample();
    return captured_ ? &late_sample_ : nullptr;
}

#ifdef _WIN32
void RawInput::read_queued_reports(bool discard, bool dispatch_passive)
{
    if (standard_ || !drain_buffered(discard)) {
        if (!standard_) ++stats_.fallback_drains;
        drain_messages(discard);
    }
    // PeekMessageW can deliver a sent focus change while draining WM_INPUT.
    // Cancel this sample before any of it reaches smoothing or the simulation.
    const bool interrupted = std::exchange(capture_interrupted_, false);
    const bool focused = window_ && window_->focused();
    if (!focused || interrupted) side_held_.reset();
    if (captured_ && (interrupted || !focused)) {
        set_capture(false);
    }
    if (captured_) {
        finish_side_buttons(window_side_edges_);
        const auto paired_edges = sample_.edges.size();
        for (const auto& command : browser_commands_) {
            if (!held_[command.key] && !std::ranges::any_of(std::span{sample_.edges}.first(paired_edges), [&](const auto& event) {
                    return event.key == command.key;
                })) {
                edge(command.key, true, command.qpc);
                if (held_[command.key]) edge(command.key, false, command.qpc);
            }
        }
    }
    window_side_edges_.clear();
    browser_commands_.clear();
    finish_passive_side_buttons(!captured_ && dispatch_passive && !discard && !interrupted && focused);
}

void RawInput::finish_passive_side_buttons(bool dispatch)
{
    if (dispatch) {
        // The menu already handled the window messages pumped before this drain.
        const auto raw_only = passive_presses_ & ~passive_window_presses_;
        for (unsigned index = 0; index < raw_only.size(); ++index) {
            if (raw_only[index])
                SendMessageW(window_->handle(), WM_XBUTTONDOWN, MAKEWPARAM(0, index + XBUTTON1), 0);
        }
    }
    passive_presses_.reset();
    passive_window_presses_.reset();
}
#endif

void RawInput::finish_side_buttons(std::span<const KeyEdge> window_edges)
{
    if (window_edges.empty()) return;
    std::bitset<4> raw_edges;
    const auto index = [](const KeyEdge& event) {
        return 2 * (event.key - VK_XBUTTON1) + unsigned(event.down);
    };
    for (const auto& event : sample_.edges) {
        if (detail::is_side_button(event.key)) raw_edges.set(index(event));
    }
    std::bitset<2> fallback_down;
    for (const auto& event : window_edges) {
        if (!detail::is_side_button(event.key)) continue;
        const auto side = event.key - VK_XBUTTON1;
        if (raw_edges[index(event)] && (event.down || !fallback_down[side])) continue;
        fallback_down.set(side, event.down);
        if (!event.down) side_held_.reset(side);
        edge(event.key, event.down, event.qpc);
    }
}

void RawInput::finish_sample()
{
    const double now_ms = retimer_.enabled() ? static_cast<double>(monotonic_ns()) / 1'000'000.0 : 0;
    detail::retime_sample(sample_, retimer_, now_ms, next_sequence_, qpc_now);
    stats_.max_events_in_sample = std::max<std::uint64_t>(stats_.max_events_in_sample,
                                                         sample_.events.size());
    if (diagnostics_) {
        const auto done = qpc_now();
        const auto frequency = static_cast<double>(qpc_frequency());
        for (const auto& event : sample_.events) {
            if (event.kind != InputEvent::Kind::motion || event.qpc == 0) continue;
            const double age_us = static_cast<double>(done - event.qpc) * 1e6 / frequency;
            if (ages_us_.size() < ages_us_.capacity()) ages_us_.push_back(static_cast<float>(age_us));
        }
    }
}

void RawInput::begin_sample()
{
    sample_.dx = 0;
    sample_.dy = 0;
    sample_.clear_wheel();
    sample_.edges.clear();
    sample_.events.clear();
    has_motion_ = false;
}

void RawInput::release_state(std::int64_t qpc)
{
    // Late edges already changed held_, even though gameplay has not seen them yet.
    sample_.prepend(late_sample_);
    late_sample_ = {};
    sample_.dx = 0;
    sample_.dy = 0;
    discard_wheel();
    retimer_.clear();
    has_motion_ = false;
    // Keep first releases, including keys held by the simulation across an overlay.
    // A first down and any subsequent changes belong to the canceled sample.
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
    // The simulation can have seen an overlay press while raw capture was off.
    if (key >= 255 || (down && held_[key])) {
        return;
    }
    if (blocked_until_release_[key]) {
        if (!down) blocked_until_release_.reset(key);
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

#ifdef _WIN32
void RawInput::consume(std::span<const std::byte> bytes, unsigned count, std::int64_t qpc,
                       bool side_buttons_only)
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

        if (GET_RAWINPUT_CODE_WPARAM(header.wParam) != RIM_INPUT) {
            ++stats_.discarded_reports;
        } else if (!side_buttons_only && header.dwType == RIM_TYPEKEYBOARD && payload_size >= sizeof(RAWKEYBOARD)) {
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
            if (!(key.Flags & RI_KEY_E1)) code = physical_key(key.MakeCode, extended, code);
            if (code != 0) {
                edge(code, (key.Flags & RI_KEY_BREAK) == 0, qpc);
            }
        } else if (header.dwType == RIM_TYPEMOUSE && payload_size >= sizeof(RAWMOUSE)) {
            RAWMOUSE mouse{};
            std::memcpy(&mouse, data, sizeof(mouse));
            ++stats_.mouse_reports;
            if (!side_buttons_only) {
                // Absolute reports carry a screen position, so they never turn the camera.
                if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
                    motion(mouse.lLastX, mouse.lLastY, qpc);
                else
                    ++stats_.absolute_ignored;
            }
            constexpr unsigned buttons[] = {
                VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2
            };
            for (unsigned index = side_buttons_only ? 3 : 0; index < std::size(buttons); ++index) {
                const auto key = buttons[index];
                const unsigned down = RI_MOUSE_LEFT_BUTTON_DOWN << (2 * index);
                if (mouse.usButtonFlags & down) {
                    if (detail::is_side_button(key)) {
                        const auto side = key - VK_XBUTTON1;
                        if (side_buttons_only && !side_held_[side]) passive_presses_.set(side);
                        side_held_.set(side);
                    }
                    if (!side_buttons_only) edge(key, true, qpc);
                }
                if (mouse.usButtonFlags & (down << 1)) {
                    if (detail::is_side_button(key)) side_held_.reset(key - VK_XBUTTON1);
                    if (!side_buttons_only) edge(key, false, qpc);
                }
            }
            if (!side_buttons_only && (mouse.usButtonFlags & RI_MOUSE_WHEEL)) {
                // High resolution wheels report partial notches, so they add up to whole
                // notches and a turn the other way drops the partial remainder.
                const int delta = static_cast<short>(mouse.usButtonData);
                if ((delta > 0) != (wheel_rest_ > 0)) wheel_rest_ = 0;
                wheel_rest_ += delta;
                if (const int notches = wheel_rest_ / WHEEL_DELTA; notches != 0) {
                    sample_.wheel += notches;
                    sample_.wheel_runs.push_back(notches);
                }
                wheel_rest_ %= WHEEL_DELTA;
            }
            if (!side_buttons_only && (mouse.usButtonFlags & RI_MOUSE_HWHEEL)) {
                const int delta = static_cast<short>(mouse.usButtonData);
                if ((delta > 0) != (hwheel_rest_ > 0)) hwheel_rest_ = 0;
                hwheel_rest_ += delta;
                sample_.hwheel += hwheel_rest_ / WHEEL_DELTA;
                hwheel_rest_ %= WHEEL_DELTA;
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
#endif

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
    if (wheel_runs.empty() && wheel) wheel_runs.push_back(wheel);
    if (earlier.wheel_runs.empty()) {
        if (earlier.wheel) wheel_runs.insert(wheel_runs.begin(), earlier.wheel);
    } else {
        wheel_runs.insert(wheel_runs.begin(), earlier.wheel_runs.begin(), earlier.wheel_runs.end());
    }
    wheel += earlier.wheel;
    hwheel += earlier.hwheel;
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
