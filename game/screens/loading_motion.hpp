#pragma once

#include <algorithm>
#include <cmath>

// Loading animation is decorative: elapsed wall time never represents progress.
/* Completion comes only from the real load-ready boundary. */
namespace aimval::loading {

inline constexpr float max_art_zoom = 1.12f;
inline constexpr float art_zoom_seconds = 12.f;

[[nodiscard]] inline float cinematic_zoom(float elapsed_seconds, bool motion)
{
    if (!motion || !std::isfinite(elapsed_seconds)) return 1.f;
    const float t = std::clamp(elapsed_seconds / art_zoom_seconds, 0.f, 1.f);
    // Ease out: perceptible during short real loads, no endless movement or snap-back.
    const float ease = 1.f - (1.f - t) * (1.f - t);
    return 1.f + (max_art_zoom - 1.f) * ease;
}

[[nodiscard]] inline float status_pulse(float elapsed_seconds, bool motion)
{
    if (!motion || !std::isfinite(elapsed_seconds)) return 1.f;
    return .72f + .28f * std::cos(std::fmod(std::max(0.f, elapsed_seconds), 2.f) * 3.14159265f);
}

[[nodiscard]] constexpr float ready_marker(bool real_load_ready) noexcept
{
    return real_load_ready ? 1.f : -1.f;
}

} // namespace aimval::loading

