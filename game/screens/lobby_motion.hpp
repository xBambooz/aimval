#pragma once

// Timing helpers for the home map picker and lobby panels. Pure math only so the
// regression tests can exercise reversal, cancellation and stale completions
// without a window or a running context.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace aimval::lobby_motion {

inline constexpr double picker_wipe = 0.45;
inline constexpr double band_expand = 0.14;
inline constexpr double preview_fade = 0.20;
inline constexpr double caption_delay = 0.40;
inline constexpr double caption_in = 0.20;
inline constexpr double caption_out = 0.12;
inline constexpr double chevron_turn = 0.15;
inline constexpr double stats_shade = 0.15;
inline constexpr double stats_panel = 0.20;
inline constexpr double duels_slide = 0.18;
inline constexpr double nav_fade = 0.12;

inline double clamp01(double t) { return std::clamp(t, 0.0, 1.0); }

inline double linear(double t) { return clamp01(t); }

// The scene is revealed along the same slanted line as the picker edge, so the
// side and stage are wiped away instead of disappearing as the overlay mounts.
// Endpoints are measured from the left edge of the lobby shell. The slash art
// spans 240 units with the line running from x=235 at the top to x=5 at the
// bottom, drawn into a 218 px wide edge at x=266.
inline constexpr double scene_edge_left = 266.0;
inline constexpr double scene_edge_width = 218.0;
inline constexpr double scene_slash_top = 235.0 / 240.0;
inline constexpr double scene_slash_bottom = 5.0 / 240.0;

struct RevealLine {
    double top{};
    double bottom{};
};

inline RevealLine reveal_line(double wipe, double width)
{
    const double travel = std::max(0.0, width - scene_edge_left);
    const double shift = travel * (1.0 - clamp01(wipe));
    return {scene_edge_left + scene_edge_width * scene_slash_top + shift,
            scene_edge_left + scene_edge_width * scene_slash_bottom + shift};
}

// One coordinate of a CSS cubic-bezier solved for t on the x axis.
inline double bezier_axis(double t, double p1, double p2)
{
    const double u = 1.0 - t;
    return 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 + t * t * t;
}

inline double cubic_bezier(double x, double x1, double y1, double x2, double y2)
{
    x = clamp01(x);
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    double lo = 0.0, hi = 1.0, t = x;
    for (int i = 0; i < 8; ++i) {
        const double at = bezier_axis(t, x1, x2);
        if (at < x) lo = t;
        else hi = t;
        t = (lo + hi) * 0.5;
    }
    return bezier_axis(t, y1, y2);
}

inline double wipe_ease(double t) { return cubic_bezier(t, 0.65, 0.0, 0.15, 1.0); }
inline double expand_ease(double t) { return cubic_bezier(t, 0.25, 0.1, 0.25, 1.0); }
inline double panel_ease(double t) { return cubic_bezier(t, 0.2, 0.8, 0.2, 1.0); }

// A retargetable scalar. The value is continuous across rapid reversals
// because retarget captures the currently displayed value first.
struct Eased {
    double from{};
    double to{};
    double start{};
    double duration{};

    [[nodiscard]] double value(double now, double (*ease)(double) = linear) const
    {
        if (duration <= 0.0) return to;
        const double t = (now - start) / duration;
        if (t <= 0.0) return from;
        if (t >= 1.0) return to;
        return from + (to - from) * ease(t);
    }

    [[nodiscard]] bool moving(double now) const
    {
        return duration > 0.0 && (now - start) < duration;
    }

    void set(double at, double v)
    {
        from = to = v;
        start = at;
        duration = 0.0;
    }

    void retarget(double now, double v, double seconds,
                  double (*ease)(double) = linear)
    {
        const double current = value(now, ease);
        from = current;
        to = v;
        start = now;
        duration = seconds;
        if (seconds <= 0.0 || std::abs(to - from) < 1e-9) {
            from = to;
            duration = 0.0;
        }
    }
};

// Retarget only when the target changes, so a per-frame caller never resets a
// running transition.
inline void aim(Eased& timer, double now, double to, double seconds,
                double (*ease)(double) = linear)
{
    if (timer.to == to) return;
    timer.retarget(now, to, seconds, ease);
}

// The picker fan answers input as soon as the picker opens. The stage scene
// joins the same wipe only once its first prepared image exists, so a cold
// cache leaves the lobby visible instead of opening onto a flat panel and
// then popping the artwork in. Closing reverses both from their displayed
// values. A scene that arrives after the picker closed never starts a wipe.
struct Intro {
    Eased fan;
    Eased scene;
    bool scene_started{};

    void open(double now, bool scene_ready, bool animate)
    {
        const double duration = animate ? picker_wipe : 0.0;
        fan.set(now, 0.0);
        fan.retarget(now, 1.0, duration, wipe_ease);
        scene.set(now, 0.0);
        scene_started = false;
        if (scene_ready) start_scene(now, animate);
    }

    // Returns true only on the call that starts the scene wipe.
    bool start_scene(double now, bool animate)
    {
        if (scene_started) return false;
        scene_started = true;
        scene.retarget(now, 1.0, animate ? picker_wipe : 0.0, wipe_ease);
        return true;
    }

    void close(double now, bool animate)
    {
        // A per-frame caller must not restart the reversal every frame.
        if (fan.to == 0.0 && scene.to == 0.0) return;
        const double duration = animate ? picker_wipe : 0.0;
        fan.retarget(now, 0.0, duration, wipe_ease);
        scene.retarget(now, 0.0, duration, wipe_ease);
    }

    // Rapid reversal: reopen from the displayed values instead of starting over.
    // A scene that never appeared stays held for its first prepared image.
    void reopen(double now, bool animate)
    {
        const double duration = animate ? picker_wipe : 0.0;
        fan.retarget(now, 1.0, duration, wipe_ease);
        if (scene_started || scene.value(now, wipe_ease) > 0.001)
            scene.retarget(now, 1.0, duration, wipe_ease);
    }

    [[nodiscard]] double fan_at(double now) const { return fan.value(now, wipe_ease); }
    [[nodiscard]] double scene_at(double now) const { return scene.value(now, wipe_ease); }

    // True once both layers have finished reversing out of view.
    [[nodiscard]] bool settled_closed(double now) const
    {
        return !fan.moving(now) && !scene.moving(now) &&
               fan_at(now) <= 0.001 && scene_at(now) <= 0.001;
    }
};

// Only the newest request may reach the screen. Older asynchronous image
// completions are dropped even when they finish after the newer one.
struct RequestGate {
    std::uint64_t issued{};
    std::uint64_t latest{};

    std::uint64_t issue()
    {
        latest = ++issued;
        return latest;
    }

    [[nodiscard]] bool is_latest(std::uint64_t request) const { return request == latest; }

    void reset()
    {
        issued = 0;
        latest = 0;
    }
};

// Coalescing state for asynchronous scene preparation. Only one build may run
// at a time, a newer request replaces any queued target, and a completion is
// accepted only while it is still the newest target. A build already running
// for the requested id is reused instead of started again, so a rapid A B A
// sequence never writes the same cache file twice at once. reset() abandons
// the result but keeps the running id, so a build still in flight is not
// duplicated and the caller never waits on it.
struct SceneQueue {
    std::string wanted;
    std::string running;
    std::string ready;
    bool has_ready{};

    void request(std::string id)
    {
        wanted = id.empty() ? std::string("all") : std::move(id);
    }

    [[nodiscard]] bool has_work() const
    {
        return !wanted.empty() && wanted != running && !(has_ready && ready == wanted);
    }

    [[nodiscard]] const std::string& wanted_id() const { return wanted; }

    // Claims the newest target for a worker. Only call this when no build is
    // running: `running` must always name the one build in flight.
    [[nodiscard]] std::string next()
    {
        if (!has_work()) return {};
        running = wanted;
        return running;
    }

    // Returns true when the finished build is still the newest target. The
    // result can then be shown; otherwise it is stale and is dropped.
    bool finish(std::string_view id)
    {
        if (running == id) running.clear();
        if (id != wanted) return false;
        ready = std::string(id);
        has_ready = true;
        return true;
    }

    [[nodiscard]] bool has_result() const { return has_ready; }

    // The accepted id, or empty when nothing is waiting to be shown.
    [[nodiscard]] std::string take()
    {
        if (!has_ready) return {};
        has_ready = false;
        std::string out = std::move(ready);
        ready.clear();
        return out;
    }

    // Drop an accepted result without clearing the target, so the caller can
    // prepare it again (for example after a request-generation reset).
    void discard_result()
    {
        has_ready = false;
        ready.clear();
    }

    void reset()
    {
        wanted.clear();
        ready.clear();
        has_ready = false;
    }
};

} // namespace aimval::lobby_motion
