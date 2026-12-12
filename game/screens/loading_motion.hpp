#pragma once

#include <algorithm>
#include <cmath>

// Loading screen motion. Reference: openVaim 1.5.1 app/site/next/js/ChJ6FlD4.js
// (z7 progress limiter at 900 ms, j7 hold at 280 ms) and app/theme-esports.css
// (aim-load-sweep on an active loading track). The values are reused, not the
// upstream CSS or bundles. Upstream's loading art is static; the 14 s map drift
// belongs to the startup screen, which this client does not show.
namespace aimval::loading {

// The local deadline includes time spent staging the map between presents.
inline constexpr double fill_ms = 900.0;
inline constexpr double hold_ms = 280.0;

inline float local_fill(double elapsed_ms)
{
    return static_cast<float>(std::clamp(elapsed_ms / fill_ms, 0.0, 1.0));
}

inline bool local_complete(double elapsed_ms)
{
    return elapsed_ms >= fill_ms + hold_ms;
}

// A staging boundary can present a frame before the route knows a percentage. Local
// loads advance their own fill; online room and map work reports no measurable
// progress, so the track stays in the unknown state with a sweeping segment.
inline float stage_fill(double elapsed_ms, bool measurable)
{
    return measurable ? local_fill(elapsed_ms) : -1.f;
}

inline float ease_in_out(float t)
{
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// aim-load-sweep: a 45% segment moves from -100% to 230% of its own width over
// 1.1 s ease-in-out. Without motion it rests at the left edge.
inline float sweep_percent(float elapsed_seconds, bool motion)
{
    if (!motion) {
        return 0.f;
    }
    const float t = std::fmod(std::max(0.f, elapsed_seconds), 1.1f) / 1.1f;
    return -100.f + 330.f * ease_in_out(t);
}

struct SweepBounds {
    float left;
    float right;
};

// Clip before drawing. A transformed child can escape the track's overflow clip.
inline SweepBounds visible_sweep(float elapsed_seconds, bool motion)
{
    constexpr float width = .45f;
    const float start = width * sweep_percent(elapsed_seconds, motion) / 100.f;
    return {std::clamp(start, 0.f, 1.f), std::clamp(start + width, 0.f, 1.f)};
}

} // namespace aimval::loading
