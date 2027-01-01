#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

namespace aimval {

// One pip of the kill wheel: offset from the wheel centre in pixels (y down) and the sprite
// rotation in radians (clockwise positive) that keeps the arc tangent to the ring.
struct KillPipSlot {
    float x{}, y{}, rotation{};
};

// openVaim Hwnlm6zD.js Ln(): n pips are spaced evenly around the ring, the newest one at the
// top, and two pips sit left and right. x = -r sin(a), y = -r cos(a), rotation = -a.
// spin is the KillBanner_Wheel SpinHolder turn in slice steps (counterclockwise positive);
// the default 1 is where a spin of fewer than five slices settles.
inline std::vector<KillPipSlot> kill_pip_slots(unsigned count, float radius, float spin = 1.f)
{
    std::vector<KillPipSlot> slots;
    const auto n = count < 1 ? 1u : count;
    const auto step = 2.f * std::numbers::pi_v<float> / static_cast<float>(n);
    for (unsigned i = 0; i < n; ++i) {
        const auto angle = step * (static_cast<float>(i) + spin) +
                           (n == 2 ? std::numbers::pi_v<float> * .5f : 0.f);
        slots.push_back({-radius * std::sin(angle), -radius * std::cos(angle), -angle});
    }
    return slots;
}

// KillBanner_Wheel DelayedSpin: fewer than five slices turn one slice step counterclockwise
// (GoalAngle -360/n) at FInterpTo speed 8; five or more turn 720 degrees clockwise at speed 5.
// FInterpTo snaps to the goal within 0.1 degrees. Returns the turn in slice steps, seconds
// after TriggerWheelSpin; one kill never spins.
inline float kill_wheel_spin(unsigned count, double seconds)
{
    if (count < 2 || seconds <= 0) {
        return 0.f;
    }
    const bool full = count >= 5;
    const double goal = full ? -2.0 * count : 1.0;
    const double remaining = std::exp(-(full ? 5.0 : 8.0) * seconds);
    const double step_degrees = 360.0 / count;
    if (std::abs(goal) * remaining * step_degrees < .1) {
        return static_cast<float>(goal);
    }
    return static_cast<float>(goal * (1 - remaining));
}

// HeadshotFlicker color keys: 1, 0, 1, ... one interval apart, eased, 0 from the end on.
inline float headshot_shade(double seconds, double interval, double duration)
{
    if (seconds >= duration) return 0.f;
    const auto position = std::max(0., seconds / interval);
    const auto key = static_cast<int>(position);
    const auto f = static_cast<float>(position - key);
    const auto eased = f * f * (3 - 2 * f);
    return key % 2 ? eased : 1 - eased;
}

// KillBanner_PieSlice State2_CurrentlyLit, seconds after TriggerPieSliceFadeIn: every pip starts
// enlarged and 15 units farther out, then settles from 0.3 to 0.75 s. hover is the glow opacity.
struct KillPipPop {
    float scale_x{1.2f}, scale_y{1.2f}, offset{15}, hover{};
};

inline KillPipPop kill_pip_pop(double seconds)
{
    // Unreal's cubic keys, tangents in value per second.
    const auto cubic = [&](double from, double to, double a, double leave, double b,
                           double arrive) {
        const auto span = to - from;
        const auto x = std::clamp((seconds - from) / span, 0., 1.);
        const auto y = 1 - x;
        return static_cast<float>(y * y * (1 + 2 * x) * a + x * y * y * span * leave +
                                  x * x * (3 - 2 * x) * b - x * x * y * span * arrive);
    };
    KillPipPop pop;
    pop.scale_x = cubic(.3, .75, 1.2, -1.41245532, 1, 0);
    pop.scale_y = static_cast<float>(1.2 - .2 * std::clamp((seconds - .3) / .45, 0., 1.));
    pop.offset = cubic(.3, .75, 15, -78.564612, 0, 0);
    pop.hover = seconds < .15 ? cubic(0, .15, 0, 0, 1, 3.33333336)
              : seconds < .3  ? cubic(.15, .3, 1, 3.33333336, 1, -1.66666668)
                              : cubic(.3, .75, 1, -1.66666668, .6, 0);
    return pop;
}

// PaperFlipbook playback at fps: lead blank frames, then each of frames images held for run
// frames, then trailing blanks unless the last image holds. Returns the image index, or -1 for
// a blank or finished flipbook.
inline int flipbook_frame(double seconds, double fps, int lead, int frames, int run,
                          bool hold = false)
{
    if (seconds < 0 || fps <= 0 || frames <= 0 || run <= 0) {
        return -1;
    }
    const auto shown = static_cast<long long>(seconds * fps) - lead;
    if (shown < 0 || shown >= static_cast<long long>(frames) * run) {
        return hold && shown >= 0 ? frames - 1 : -1;
    }
    return static_cast<int>(shown / run);
}

// The session reports the round's whole kill list every frame. Returns the index of the first
// kill the banner has not shown yet and records the new total; a shorter list means a new round.
inline std::size_t first_unseen_kill(std::size_t& seen, std::size_t total)
{
    if (total < seen) {
        seen = 0;
    }
    const auto first = seen;
    seen = total;
    return first;
}

inline bool kill_banner_restart(double previous_seconds, double seconds,
                                std::size_t seen, std::size_t total)
{
    return seconds < previous_seconds || total < seen;
}

} // namespace aimval
