#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <span>
#include <stop_token>
#include <utility>
#include <vector>

namespace av::render_mt {

// Identical conservative bit test to map_detail::Pvs::visible. Missing masks,
// unbound batches and out-of-range bits must never cull.
inline bool pvs_visible(std::span<const unsigned char> mask,
                        std::span<const unsigned> indices) {
    return mask.empty() || indices.empty() || std::ranges::any_of(indices, [&](unsigned i) {
        return i / 8 >= mask.size() || ((mask[i / 8] >> (i % 8)) & 1);
    });
}

struct VisibilityMaterial {
    bool blend{}, mask{}, cast_shadow{};
};

// Freeze once per map/material generation after the existing PVS exemptions
// have been applied. Select the normal/visual material variant on the owner.
template<class Box>
struct VisibilityBatch {
    Box box;
    std::vector<unsigned> pvs_bits;
    VisibilityMaterial normal, visual;
};

// Key is Phase 00 FrameKey at integration; templated so this independent
// kernel does not duplicate that contract before #75 merges. The caller pins
// all backing storage until the synchronous dispatch returns.
template<class Key, class Box, class Camera>
struct VisibilityInput {
    Key key;
    std::span<const VisibilityBatch<Box>> batches;
    std::span<const unsigned char> mask;
    Camera camera; // value only; contains the exact native frustum/eye/forward
    float near_radius{};
    int extra_batch{-1};
    bool visual_enabled{};
    bool shadow_requested{};
    // A single cascade per invocation. Empty pointer disables caster culling.
    const Box* caster_box{};
    std::span<const Box> light_bounds;
    // openVaim tiny-cull-v1: hide a batch under 5 px on screen and show it again at
    // 6.5 px. tiny_state holds one hysteresis byte per batch; index i writes only
    // tiny_state[i], so disjoint ranges stay race free. Empty span disables it.
    std::span<std::uint8_t> tiny_state;
    float tiny_scale{};
    // Optional untransformed batch visibility for this mask, including the out-of-range fallback.
    std::span<const std::uint8_t> pvs_visible_batches;
    // Live camera submission consumes only opaque/transparent, not the unused
    // depth/shadow duplicate lists. Existing full workspace clients are unchanged.
    bool camera_lists_only{};
};

struct VisibilityCounts {
    std::size_t pvs_hidden{}, frustum_hidden{}, tiny_hidden{}, near_eye{}, color_candidates{};
    std::size_t shadow_candidates{};
};

// Shared by the legacy loop and the job kernel so both apply the same thresholds.
[[nodiscard]] inline bool update_tiny_hidden(std::uint8_t& hidden, float pixels) noexcept {
    hidden = hidden ? (pixels < 6.5f) : (pixels < 5.0f);
    return hidden != 0;
}

template<class Key>
struct VisibilityResult {
    Key key{};
    bool complete{};
    VisibilityCounts counts{};
    std::uint64_t elapsed_ns{};
    std::vector<unsigned> opaque, solid_depth, cutout_depth;
    // Unsorted original order; submission uses the existing descending
    // pair sort (including descending index for equal projected distance).
    std::vector<std::pair<float, unsigned>> transparent;
    // Shadow stream disabled: shadow_all. Enabled: solid then cutout.
    std::vector<unsigned> shadow_all, shadow_solid, shadow_cutout;
};

namespace visibility_detail {
enum class Color : unsigned char { pvs_hidden, frustum_hidden, tiny_hidden, opaque, transparent };
struct Candidate {
    Color color{Color::pvs_hidden};
    bool near_eye{}, cutout{}, shadow{};
    float distance{};
};

template<class Key, class Box, class Camera, class Ops>
Candidate classify(const VisibilityInput<Key, Box, Camera>& in, unsigned i, const Ops& ops) {
    const auto& b = in.batches[i];
    const auto material = in.visual_enabled ? b.visual : b.normal;
    Candidate c;
    c.cutout = material.mask;
    // Shadow selection is independent of camera PVS and frustum.
    c.shadow = in.shadow_requested && material.cast_shadow &&
        (!in.caster_box || ops.caster_intersects(*in.caster_box, in.light_bounds[i]));
    const bool visible = static_cast<int>(i) == in.extra_batch ||
        (i < in.pvs_visible_batches.size()
            ? b.pvs_bits.empty() || in.pvs_visible_batches[i] != 0
            : pvs_visible(in.mask, b.pvs_bits));
    if (!visible && !ops.near_eye(b.box, in.camera, in.near_radius)) return c;
    if (!ops.frustum_intersects(b.box, in.camera)) {
        c.color = Color::frustum_hidden;
        return c;
    }
    if constexpr (requires { ops.screen_pixels(b.box, in.camera, in.tiny_scale); }) {
        if (i < in.tiny_state.size() && static_cast<int>(i) != in.extra_batch &&
            update_tiny_hidden(in.tiny_state[i], ops.screen_pixels(b.box, in.camera, in.tiny_scale))) {
            c.color = Color::tiny_hidden;
            return c;
        }
    }
    c.near_eye = !visible;
    c.color = material.blend ? Color::transparent : Color::opaque;
    if (material.blend) c.distance = ops.distance(b.box, in.camera);
    return c;
}
} // namespace visibility_detail

// Owner-only reusable storage. Each coarse range writes only its own slice of
// slots_, with no vector growth or locking by workers. After join the owner
// compacts in original batch order. No result may outlive the next prepare;
// consumers must use the Phase 00 can_publish gate before reading it.
template<class Key>
class VisibilityWorkspace {
    using Candidate = visibility_detail::Candidate;
    using Color = visibility_detail::Color;
    using Clock = std::chrono::steady_clock;
public:
    // Reserve during map generation publication, not in the hot path.
    void reserve(std::size_t n, bool camera_lists_only = false) {
        slots_.reserve(n);
        result_.opaque.reserve(n);
        result_.transparent.reserve(n);
        if (!camera_lists_only) {
            result_.solid_depth.reserve(n);
            result_.cutout_depth.reserve(n);
            result_.shadow_all.reserve(n);
            result_.shadow_solid.reserve(n);
            result_.shadow_cutout.reserve(n);
        }
    }

    // Owner consumes exactly one completed camera-only result. Swap the
    // reused vectors instead of copying every visible batch after compaction;
    // workspace receives the caller's old capacity for the next invocation.
    // Counts and timings remain readable; complete becomes false after take.
    bool take_camera(Key key, std::vector<unsigned>& opaque,
                     std::vector<std::pair<float, unsigned>>& transparent) {
        if (!camera_lists_only_ || !result_.complete || result_.key != key) return false;
        opaque.swap(result_.opaque);
        transparent.swap(result_.transparent);
        result_.opaque.clear();
        result_.transparent.clear();
        result_.complete = false;
        return true;
    }

    template<class Box, class Camera, class Ops>
    const VisibilityResult<Key>& serial(const VisibilityInput<Key, Box, Camera>& in,
                                       const Ops& ops, std::stop_token stop = {}) {
        return prepare(in, ops, stop, [&](auto&& run) {
            run(0, in.batches.size(), [&] { return stop.stop_requested(); });
            return !stop.stop_requested();
        });
    }

    // Matches the actual Phase 02 RenderJobPool::parallel_for and JobRange
    // interfaces. No new pool, worker threads, frame queue or GPU calls.
    // Its configured inline_threshold is the small-map fallback; select
    // threshold/worker count by measured baseline, not a claimed FPS gain.
    template<class Pool, class Box, class Camera, class Ops>
    const VisibilityResult<Key>& parallel(Pool& pool,
        const VisibilityInput<Key, Box, Camera>& in, const Ops& ops,
        std::stop_token stop = {}) {
        return prepare(in, ops, stop, [&](auto&& run) {
            const auto metrics = pool.parallel_for(in.batches.size(), [&](const auto& range) {
                run(range.begin, range.end, [&] { return range.stop_requested(); });
            }, stop);
            return !metrics.cancelled;
        });
    }

private:
    void clear(Key key) {
        result_.key = key;
        result_.complete = false;
        result_.counts = {};
        result_.elapsed_ns = 0;
        result_.opaque.clear();
        result_.solid_depth.clear();
        result_.cutout_depth.clear();
        result_.transparent.clear();
        result_.shadow_all.clear();
        result_.shadow_solid.clear();
        result_.shadow_cutout.clear();
    }

    template<class Box, class Camera, class Ops, class Dispatch>
    const VisibilityResult<Key>& prepare(const VisibilityInput<Key, Box, Camera>& in,
        const Ops& ops, std::stop_token stop, Dispatch&& dispatch) {
        const auto start = Clock::now();
        clear(in.key);
        camera_lists_only_ = in.camera_lists_only;
        if (stop.stop_requested() || (camera_lists_only_ && in.shadow_requested) ||
            (in.shadow_requested && in.caster_box && in.light_bounds.size() != in.batches.size()))
            return result_;
        slots_.resize(in.batches.size());
        const auto run = [&](std::size_t begin, std::size_t end, const auto& cancelled) {
            for (auto i = begin; i < end; ++i) {
                if (cancelled()) return;
                slots_[i] = visibility_detail::classify(in, static_cast<unsigned>(i), ops);
            }
        };
        if (!dispatch(run) || stop.stop_requested()) return result_;
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            const auto& c = slots_[i];
            const auto id = static_cast<unsigned>(i);
            if (c.shadow) {
                result_.shadow_all.push_back(id);
                (c.cutout ? result_.shadow_cutout : result_.shadow_solid).push_back(id);
                ++result_.counts.shadow_candidates;
            }
            switch (c.color) {
            case Color::pvs_hidden: ++result_.counts.pvs_hidden; break;
            case Color::frustum_hidden: ++result_.counts.frustum_hidden; break;
            case Color::tiny_hidden: ++result_.counts.tiny_hidden; break;
            case Color::opaque:
                result_.opaque.push_back(id);
                if (!camera_lists_only_)
                    (c.cutout ? result_.cutout_depth : result_.solid_depth).push_back(id);
                ++result_.counts.color_candidates;
                break;
            case Color::transparent:
                result_.transparent.emplace_back(c.distance, id);
                ++result_.counts.color_candidates;
                break;
            }
            if (c.near_eye) ++result_.counts.near_eye;
        }
        if (stop.stop_requested()) {
            clear(in.key);
            return result_;
        }
        result_.elapsed_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
        result_.complete = true;
        return result_;
    }

    bool camera_lists_only_{};
    std::vector<Candidate> slots_;
    VisibilityResult<Key> result_;
};

} // namespace av::render_mt
