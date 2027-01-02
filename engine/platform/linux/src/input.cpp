#include "av/input/raw_input.hpp"

#include "av/core/clock.hpp"
#include "av/platform/sdl_keys.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

// Wayland hands over relative motion before pointer acceleration, and SDL stamps every report.
// RawInput queues them as they come in, so a drain sees them in order with their own times.

namespace av {

unsigned window_physical_key(unsigned key, LPARAM data) noexcept
{
    const auto scan = static_cast<unsigned>(data >> 16) & 0xff;
    const auto* position = key_position_from_scan(scan, (data & (1 << 24)) != 0);
    return position ? position->key : key;
}

unsigned physical_key_from_layout(unsigned key) noexcept
{
    if (key < 'A' || key > 'Z') return key;
    const auto* position = key_position(SDL_GetScancodeFromKey(SDLK_A + (key - 'A'), nullptr));
    return position ? position->key : key;
}

bool physical_key_down(unsigned key) noexcept
{
    const auto* position = physical_key_scan(key) ? key_position(key) : nullptr;
    if (!position) return (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
    return SDL_GetKeyboardState(nullptr)[position->scancode];
}

RawInput::RawInput(const Window* window) : window_(window)
{
    if (!window_) return;
    queue_.reserve(4096);
    window_->set_event_handler([this](const SDL_Event& event) { window_event(event); });
}

RawInput::~RawInput()
{
    if (!window_) return;
    window_->set_event_handler({});
    if (captured_) SDL_SetWindowRelativeMouseMode(static_cast<SDL_Window*>(window_->handle()), false);
}

void RawInput::window_event(const SDL_Event& event)
{
    switch (event.type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MINIMIZED:
        // Losing and regaining focus can both happen between two frame drains.
        capture_interrupted_ = true;
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        if (captured_) queue_.push_back(event);
        break;
    default:
        break;
    }
}

void RawInput::set_capture(bool capture)
{
    if (capture == captured_) return;
    auto* window = static_cast<SDL_Window*>(window_->handle());
    if (capture) {
        // A key already held when capture starts must not begin an action.
        std::bitset<256> held;
        for (unsigned key = 1; key < 255; ++key) {
            if (key_down(key)) held.set(key);
        }
        block_held_keys(held);
    }
    if (!SDL_SetWindowRelativeMouseMode(window, capture)) {
        throw std::runtime_error(std::string("SDL_SetWindowRelativeMouseMode: ") + SDL_GetError());
    }
    // An input method must not sit between the keyboard and the game.
    if (capture) SDL_StopTextInput(window);
    else SDL_StartTextInput(window);
    captured_ = capture;
    queue_.clear();
    motion_rest_x_ = motion_rest_y_ = 0;
    if (!capture) release_state(static_cast<std::int64_t>(monotonic_ns()));
}

void RawInput::read_queued_reports(bool discard, bool)
{
    // Events that are not ours stay in SDL's queue until the window is pumped.
    if (window_) SDL_PumpEvents();
    const bool interrupted = std::exchange(capture_interrupted_, false);
    if (!queue_.empty()) note_batch(static_cast<unsigned>(queue_.size()));
    if (discard || interrupted || !captured_) {
        stats_.discarded_reports += queue_.size();
    } else {
        for (const auto& event : queue_) consume(event);
    }
    queue_.clear();
    if (captured_ && (interrupted || !window_->focused())) set_capture(false);
}

void RawInput::consume(const SDL_Event& event)
{
    ++stats_.reports;
    const auto now = static_cast<std::int64_t>(monotonic_ns());
    const auto age = static_cast<std::int64_t>(SDL_GetTicksNS()) - static_cast<std::int64_t>(event.common.timestamp);
    const auto time = now - std::max<std::int64_t>(age, 0);

    const auto wheel_notches = [](int& rest, float amount) {
        // High resolution wheels report partial notches. A turn the other way drops the remainder.
        const int delta = static_cast<int>(std::lround(amount * WHEEL_DELTA));
        if ((delta > 0) != (rest > 0)) rest = 0;
        rest += delta;
        const int notches = rest / WHEEL_DELTA;
        rest %= WHEEL_DELTA;
        return notches;
    };

    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION: {
        ++stats_.mouse_reports;
        if (event.motion.which == SDL_TOUCH_MOUSEID || event.motion.which == SDL_PEN_MOUSEID) {
            ++stats_.absolute_ignored;
            break;
        }
        motion_rest_x_ += event.motion.xrel;
        motion_rest_y_ += event.motion.yrel;
        const double dx = std::trunc(motion_rest_x_);
        const double dy = std::trunc(motion_rest_y_);
        motion_rest_x_ -= dx;
        motion_rest_y_ -= dy;
        motion(static_cast<std::int64_t>(dx), static_cast<std::int64_t>(dy), time);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        ++stats_.mouse_reports;
        if (const auto key = mouse_key(event.button.button)) edge(key, event.button.down, time);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        ++stats_.mouse_reports;
        if (event.wheel.y != 0) {
            if (const int notches = wheel_notches(wheel_rest_, event.wheel.y)) {
                sample_.wheel += notches;
                sample_.wheel_runs.push_back(notches);
            }
        }
        if (event.wheel.x != 0) sample_.hwheel += wheel_notches(hwheel_rest_, event.wheel.x);
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (const auto* position = key_position(event.key.scancode)) edge(position->key, event.key.down, time);
        break;
    default:
        break;
    }
}

}
