#pragma once

#include "av/input/input_sample.hpp"
#include "av/input/keys.hpp"

#include <algorithm>
#include <functional>

namespace aimval {

// The keybind editor and the VALORANT import store the wheel as these codes.
inline constexpr unsigned wheel_up_key = 255;
inline constexpr unsigned wheel_down_key = 256;
inline constexpr unsigned wheel_left_key = 257;
inline constexpr unsigned wheel_right_key = 258;

// The key a wheel notch presses, or 0 when the wheel did not move.
inline unsigned wheel_key(int wheel)
{
    return wheel > 0 ? wheel_up_key : wheel < 0 ? wheel_down_key : 0;
}

// Positive horizontal wheel delta tilts right; negative tilts left.
inline unsigned hwheel_key(int hwheel)
{
    return hwheel > 0 ? wheel_right_key : hwheel < 0 ? wheel_left_key : 0;
}

inline void for_each_wheel_run(const av::InputSample& sample, auto action)
{
    if (sample.wheel_runs.empty()) {
        if (sample.wheel) action(sample.wheel);
    } else {
        for (const int run : sample.wheel_runs) action(run);
    }
}

inline bool wheel_is_bound(const auto& binds, unsigned key)
{
    return std::ranges::any_of(binds, [key](const auto& slots) {
        return std::ranges::any_of(slots, [key](const auto& slot) { return slot == key; });
    });
}

inline bool any_input_press(const av::InputSample& sample, auto matches)
{
    bool vertical = false;
    for_each_wheel_run(sample, [&](int run) { vertical |= matches(wheel_key(run)); });
    const auto horizontal = hwheel_key(sample.hwheel);
    return vertical || (horizontal && matches(horizontal)) ||
        std::ranges::any_of(sample.edges, [&](const av::KeyEdge& edge) {
            return edge.down && edge.key && matches(edge.key);
        });
}

struct ScrollAction {
    bool jump{};
    // Signed step count: positive is next (wheel down), negative is previous.
    int cycle{};
    int jump_mode{};
};

// mode follows PlayerSettings::scroll_jump: 0 off, 1 wheel up, 2 wheel down, 3 both.
// A direction used for jumping never also cycles weapons.
inline ScrollAction scroll_action(int wheel, int mode, bool cycle)
{
    const bool up = wheel > 0;
    const bool jump = wheel != 0 && (mode == 3 || (up ? mode == 1 : mode == 2));
    return {jump, cycle && !jump ? -wheel : 0, mode};
}

struct RosterScroll {
    int selection{};
    bool jump{};
};

inline RosterScroll roster_scroll(const av::InputSample& sample, int cursor_wheel,
                                  int jump_mode, bool focused, bool cursor, auto jump_bound)
{
    if (!focused) return {};
    if (cursor) return {cursor_wheel, false};
    const auto horizontal = hwheel_key(sample.hwheel);
    RosterScroll result{0, horizontal && jump_bound(horizontal)};
    for_each_wheel_run(sample, [&](int run) {
        if (jump_bound(wheel_key(run)) || scroll_action(run, jump_mode, false).jump)
            result.jump = true;
        else
            result.selection += run;
    });
    return result;
}

// Resolve each notch against the prior selection, skipping empty slots.
inline int cycle_slot(int current, int steps, int slots, const std::function<bool(int)>& held)
{
    const int direction = steps < 0 ? -1 : 1;
    while (steps != 0) {
        steps -= direction;
        for (int i = 1; i < slots; ++i) {
            const int slot = (current + direction * i + slots) % slots;
            if (!held(slot)) continue;
            current = slot;
            break;
        }
    }
    return current;
}

}
