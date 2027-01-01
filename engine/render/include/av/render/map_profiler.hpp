#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace av {

// GPU passes inside one StaticMap::draw call that the bench can time separately.
enum class MapPass : unsigned {
    full_shadow = 0,
    cascade0,
    cascade1,
    cascade2,
    map_draw,
    // Client passes after the map, timed when the frame loop owns the profiler frame.
    viewmodel,
    finish,
    ui,
    // Detail passes, recorded only after set_detail(true). The first four nest inside
    // map_draw; map_post covers the drill shapes, map effects and the resolve after it.
    map_sky,
    map_prepass,
    map_lit,
    map_blend,
    map_post,
    // Appended diagnostic children of the legacy map_post aggregate.
    map_post_opaque,
    map_post_vfx,
    map_post_cues,
    map_post_resolve,
};

inline constexpr unsigned map_pass_count = 17;
inline constexpr unsigned map_first_detail_pass = static_cast<unsigned>(MapPass::map_sky);

[[nodiscard]] const char* map_pass_name(MapPass pass);

namespace map_profiler_detail {
// Every rejected/overflowed begin still owns a matching end. A discarded
// child must never close its measured parent.
class PassStack {
public:
    constexpr bool push(int pass) noexcept
    {
        if (depth_ == entries_.size() || overflow_depth_) {
            ++overflow_depth_;
            invalid_ = true;
            return false;
        }
        entries_[depth_++] = pass;
        return true;
    }
    constexpr int pop() noexcept
    {
        if (overflow_depth_) {
            --overflow_depth_;
            return -1;
        }
        if (!depth_) {
            invalid_ = true;
            return -1;
        }
        return entries_[--depth_];
    }
    [[nodiscard]] constexpr bool complete() const noexcept
    {
        return !invalid_ && depth_ == 0 && overflow_depth_ == 0;
    }
    constexpr void clear() noexcept { *this = {}; }
private:
    std::array<int, 4> entries_{};
    std::size_t depth_{};
    std::size_t overflow_depth_{};
    bool invalid_{};
};

// A failed query is not retried indefinitely or treated as reusable. The
// caller supplies one common deadline for all slots and retains pending state.
template<class Slots, class Collect>
bool drain_pending(Slots& slots, Collect collect)
{
    for (auto& slot : slots) {
        if (slot.pending && !collect(slot)) return false;
    }
    return true;
}
} // namespace map_profiler_detail

// One frame of map GPU timings in milliseconds. A negative pass value means the pass did not run
// that frame, for example a cached cascade or shadows disabled.
struct MapPassSample {
    unsigned frame{};
    std::array<float, map_pass_count> pass_ms{};
    float span_ms{};
};

// Records a timestamp pair per pass inside a ring of query frames and harvests them a few frames
// later. Nothing in the draw path blocks, so an unready ring slot is skipped instead of stalling.
// The map only records when a profiler is passed to draw, so normal play pays nothing.
class MapGpuProfiler {
public:
    explicit MapGpuProfiler(ID3D11Device* device, unsigned history = 4,
                            unsigned sample_limit = 0);
    ~MapGpuProfiler();
    MapGpuProfiler(const MapGpuProfiler&) = delete;
    MapGpuProfiler& operator=(const MapGpuProfiler&) = delete;

    // Returns true when this call opened the frame, so a nested caller leaves it open.
    bool begin_frame(ID3D11DeviceContext* context);
    void end_frame(ID3D11DeviceContext* context);
    // Passes nest to a depth of four; every begin_pass needs its own end_pass.
    void begin_pass(ID3D11DeviceContext* context, MapPass pass);
    void end_pass(ID3D11DeviceContext* context);
    void set_detail(bool enabled);

    // Harvest finished frames. Returns the number of samples added; wait false never blocks.
    unsigned collect(ID3D11DeviceContext* context, bool wait);
    // Wait for every pending frame within one bounded diagnostic deadline, then
    // drop samples/counters. Failure throws and preserves pending query state.
    void reset(ID3D11DeviceContext* context);

    [[nodiscard]] const std::vector<MapPassSample>& samples() const;
    [[nodiscard]] unsigned skipped_frames() const;
    [[nodiscard]] unsigned disjoint_frames() const;
    [[nodiscard]] unsigned begun_frames() const;
    [[nodiscard]] unsigned recorded_frames() const;
    [[nodiscard]] unsigned wait_failures() const;
    [[nodiscard]] unsigned incomplete_frames() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Resource identifiers for passes in StaticMap::draw and the client render loop.
enum class PassResource : unsigned {
    scene_geometry = 0,
    sky_texture,
    shadow_map,
    shadow_cascades,
    scene_color,
    scene_depth,
    hud_target,
    back_buffer,
};

inline constexpr unsigned pass_resource_count = 8;

[[nodiscard]] constexpr const char* pass_resource_name(PassResource resource) noexcept
{
    switch (resource) {
    case PassResource::scene_geometry: return "scene_geometry";
    case PassResource::sky_texture: return "sky_texture";
    case PassResource::shadow_map: return "shadow_map";
    case PassResource::shadow_cascades: return "shadow_cascades";
    case PassResource::scene_color: return "scene_color";
    case PassResource::scene_depth: return "scene_depth";
    case PassResource::hud_target: return "hud_target";
    case PassResource::back_buffer: return "back_buffer";
    }
    return "unknown";
}

[[nodiscard]] constexpr bool pass_resource_is_external_input(PassResource resource) noexcept
{
    return resource == PassResource::scene_geometry || resource == PassResource::sky_texture;
}

enum class PassAccess : unsigned {
    read = 0,
    write,
    read_write,
};

struct PassResourceUse {
    PassResource resource{};
    PassAccess access{PassAccess::read};
};

enum class PassScope : unsigned {
    map = 0,
    map_detail,
    client,
};

struct PassDependency {
    MapPass pass{};
    bool required_if_active{false};
};

struct PassDescriptor {
    MapPass pass{};
    std::string name{};
    PassScope scope{PassScope::map};
    bool optional{true};
    bool has_parent{false};
    MapPass parent{};
    unsigned execution_order{};
    std::vector<PassResourceUse> resources{};
    std::vector<PassDependency> dependencies{};
};

struct PassValidationResult {
    bool valid{true};
    std::vector<std::string> errors{};
};

// Lightweight pass registry built around MapPass. It models explicit resources, ordering and
// runtime dependencies, optional passes, and validation without altering execution order.
class MapPassRegistry {
public:
    void add_pass(PassDescriptor descriptor)
    {
        passes_.push_back(std::move(descriptor));
    }

    [[nodiscard]] const std::vector<PassDescriptor>& passes() const noexcept
    {
        return passes_;
    }

    [[nodiscard]] const PassDescriptor* find(MapPass pass) const noexcept
    {
        for (const auto& entry : passes_) {
            if (entry.pass == pass) {
                return &entry;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const PassDescriptor* find(std::string_view name) const noexcept
    {
        for (const auto& entry : passes_) {
            if (entry.name == name) {
                return &entry;
            }
        }
        return nullptr;
    }

    [[nodiscard]] std::vector<const PassDescriptor*> ordered_passes() const
    {
        std::vector<const PassDescriptor*> ordered;
        ordered.reserve(passes_.size());
        for (const auto& entry : passes_) {
            ordered.push_back(&entry);
        }
        std::ranges::stable_sort(ordered, [](const PassDescriptor* a, const PassDescriptor* b) {
            return a->execution_order < b->execution_order;
        });
        return ordered;
    }

    [[nodiscard]] PassValidationResult validate(bool require_all_map_passes = true) const
    {
        PassValidationResult result;
        std::array<unsigned, map_pass_count> seen{};
        for (const auto& entry : passes_) {
            const auto index = static_cast<unsigned>(entry.pass);
            if (index >= map_pass_count) {
                result.errors.push_back("Pass index out of range: " + entry.name);
                continue;
            }
            if (entry.name.empty()) {
                result.errors.push_back("Pass missing name at index " + std::to_string(index));
            }
            ++seen[index];
            if (seen[index] > 1) {
                result.errors.push_back("Duplicate pass registration: " + entry.name);
            }
        }
        {
            std::vector<unsigned> orders;
            orders.reserve(passes_.size());
            for (const auto& entry : passes_) {
                if (std::ranges::find(orders, entry.execution_order) != orders.end()) {
                    result.errors.push_back("Duplicate execution order " +
                                            std::to_string(entry.execution_order) +
                                            " for pass " + entry.name);
                } else {
                    orders.push_back(entry.execution_order);
                }
            }
        }
        if (require_all_map_passes) {
            for (unsigned i = 0; i < map_pass_count; ++i) {
                if (seen[i] == 0) {
                    result.errors.push_back("Missing pass registration for index " +
                                            std::to_string(i));
                }
            }
        }

        for (const auto& entry : passes_) {
            if (entry.has_parent) {
                const auto* parent = find(entry.parent);
                if (!parent) {
                    result.errors.push_back("Pass " + entry.name + " references missing parent");
                } else if (parent->pass == entry.pass) {
                    result.errors.push_back("Pass " + entry.name + " cannot be its own parent");
                } else if (entry.execution_order <= parent->execution_order) {
                    result.errors.push_back("Child pass " + entry.name +
                                            " must execute after parent " + parent->name);
                }
            }

            for (const auto& dep : entry.dependencies) {
                const auto* upstream = find(dep.pass);
                if (!upstream) {
                    result.errors.push_back("Pass " + entry.name +
                                            " depends on unregistered pass");
                    continue;
                }
                if (upstream->pass == entry.pass) {
                    result.errors.push_back("Pass " + entry.name + " cannot depend on itself");
                    continue;
                }
                if (upstream->execution_order >= entry.execution_order) {
                    result.errors.push_back("Pass " + entry.name + " (order " +
                                            std::to_string(entry.execution_order) +
                                            ") depends on " + upstream->name + " (order " +
                                            std::to_string(upstream->execution_order) + ")");
                }
            }
        }

        // Cycle check over dependency edges.
        enum class Visit : unsigned char { unvisited = 0, visiting, visited };
        std::array<Visit, map_pass_count> state{};
        auto dfs = [&](auto& self, const PassDescriptor* node) -> bool {
            const auto idx = static_cast<unsigned>(node->pass);
            if (idx >= map_pass_count) {
                return false;
            }
            if (state[idx] == Visit::visiting) {
                return true;
            }
            if (state[idx] == Visit::visited) {
                return false;
            }
            state[idx] = Visit::visiting;
            for (const auto& dep : node->dependencies) {
                if (const auto* upstream = find(dep.pass)) {
                    if (self(self, upstream)) {
                        return true;
                    }
                }
            }
            state[idx] = Visit::visited;
            return false;
        };
        for (const auto& entry : passes_) {
            if (dfs(dfs, &entry)) {
                result.errors.push_back("Dependency cycle detected involving " + entry.name);
                break;
            }
        }

        // Resource producer check in execution order.
        std::array<bool, pass_resource_count> produced{};
        for (const auto* entry : ordered_passes()) {
            for (const auto& use : entry->resources) {
                const auto res_idx = static_cast<unsigned>(use.resource);
                if (res_idx >= pass_resource_count) {
                    result.errors.push_back("Pass " + entry->name + " uses invalid resource");
                    continue;
                }
                if ((use.access == PassAccess::read || use.access == PassAccess::read_write) &&
                    !pass_resource_is_external_input(use.resource) && !produced[res_idx]) {
                    result.errors.push_back(
                        "Pass " + entry->name + " reads " + pass_resource_name(use.resource) +
                        " before any upstream pass writes it");
                }
            }
            for (const auto& use : entry->resources) {
                const auto res_idx = static_cast<unsigned>(use.resource);
                if (res_idx < pass_resource_count &&
                    (use.access == PassAccess::write || use.access == PassAccess::read_write)) {
                    produced[res_idx] = true;
                }
            }
        }

        result.valid = result.errors.empty();
        return result;
    }

    [[nodiscard]] PassValidationResult validate_sample(const MapPassSample& sample,
                                                       bool detail_enabled,
                                                       bool client_passes_active = false) const
    {
        PassValidationResult result;
        if (!std::isfinite(sample.span_ms) || sample.span_ms < 0.0f) {
            result.errors.push_back("Invalid frame span_ms in MapPassSample");
        }
        const auto ran = [&](MapPass pass) {
            const auto idx = static_cast<unsigned>(pass);
            return idx < map_pass_count && std::isfinite(sample.pass_ms[idx]) &&
                   sample.pass_ms[idx] >= 0.0f;
        };

        for (const auto& entry : passes_) {
            const auto idx = static_cast<unsigned>(entry.pass);
            if (idx < map_pass_count && !std::isfinite(sample.pass_ms[idx])) {
                result.errors.push_back("Non-finite pass timing: " + entry.name);
                continue;
            }
            const bool active = ran(entry.pass);
            const bool scope_active =
                entry.scope == PassScope::map ||
                (entry.scope == PassScope::map_detail && detail_enabled) ||
                (entry.scope == PassScope::client && client_passes_active);

            if (scope_active && !entry.optional && !active) {
                result.errors.push_back("Required pass did not run: " + entry.name);
            }
            if (active && entry.scope == PassScope::map_detail && !detail_enabled) {
                result.errors.push_back("Detail pass ran while detail is disabled: " + entry.name);
            }
            if (active && entry.has_parent && !ran(entry.parent)) {
                const auto* parent = find(entry.parent);
                result.errors.push_back("Child pass " + entry.name + " ran without parent " +
                                        (parent ? parent->name : "unknown"));
            }
            if (active) {
                for (const auto& dep : entry.dependencies) {
                    if (dep.required_if_active && !ran(dep.pass)) {
                        const auto* upstream = find(dep.pass);
                        result.errors.push_back(
                            "Pass " + entry.name + " ran without required dependency " +
                            (upstream ? upstream->name : "unknown"));
                    }
                }
            }
        }

        result.valid = result.errors.empty();
        return result;
    }

private:
    std::vector<PassDescriptor> passes_{};
};

// Returns the canonical pass registry matching StaticMap::draw and apps/client/frame_loop.cpp.
[[nodiscard]] inline const MapPassRegistry& default_map_pass_registry()
{
    static const MapPassRegistry registry = [] {
        MapPassRegistry r;
        r.add_pass({
            MapPass::full_shadow,
            "full_shadow",
            PassScope::map,
            true,
            false,
            {},
            0,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::shadow_map, PassAccess::write}},
            {},
        });
        r.add_pass({
            MapPass::cascade0,
            "cascade0",
            PassScope::map,
            true,
            false,
            {},
            1,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::shadow_cascades, PassAccess::write}},
            {{MapPass::full_shadow, false}},
        });
        r.add_pass({
            MapPass::cascade1,
            "cascade1",
            PassScope::map,
            true,
            false,
            {},
            2,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::shadow_cascades, PassAccess::read_write}},
            {{MapPass::cascade0, false}},
        });
        r.add_pass({
            MapPass::cascade2,
            "cascade2",
            PassScope::map,
            true,
            false,
            {},
            3,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::shadow_cascades, PassAccess::read_write}},
            {{MapPass::cascade1, false}},
        });
        r.add_pass({
            MapPass::map_draw,
            "map_draw",
            PassScope::map,
            false,
            false,
            {},
            6,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::sky_texture, PassAccess::read},
             {PassResource::shadow_map, PassAccess::read},
             {PassResource::shadow_cascades, PassAccess::read},
             {PassResource::scene_color, PassAccess::write},
             {PassResource::scene_depth, PassAccess::write}},
            {{MapPass::full_shadow, false},
             {MapPass::cascade0, false},
             {MapPass::cascade1, false},
             {MapPass::cascade2, false}},
        });
        r.add_pass({
            MapPass::map_sky,
            "map_sky",
            PassScope::map_detail,
            true,
            true,
            MapPass::map_draw,
            7,
            {{PassResource::sky_texture, PassAccess::read},
             {PassResource::scene_color, PassAccess::write}},
            {{MapPass::map_draw, true}},
        });
        r.add_pass({
            MapPass::map_prepass,
            "map_prepass",
            PassScope::map_detail,
            true,
            true,
            MapPass::map_draw,
            8,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::scene_depth, PassAccess::write}},
            {{MapPass::map_draw, true}, {MapPass::map_sky, false}},
        });
        r.add_pass({
            MapPass::map_lit,
            "map_lit",
            PassScope::map_detail,
            false,
            true,
            MapPass::map_draw,
            9,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::shadow_map, PassAccess::read},
             {PassResource::shadow_cascades, PassAccess::read},
             {PassResource::scene_depth, PassAccess::read_write},
             {PassResource::scene_color, PassAccess::read_write}},
            {{MapPass::map_draw, true},
             {MapPass::map_prepass, false},
             {MapPass::full_shadow, false},
             {MapPass::cascade0, false},
             {MapPass::cascade1, false},
             {MapPass::cascade2, false}},
        });
        r.add_pass({
            MapPass::map_blend,
            "map_blend",
            PassScope::map_detail,
            false,
            true,
            MapPass::map_draw,
            10,
            {{PassResource::scene_geometry, PassAccess::read},
             {PassResource::shadow_map, PassAccess::read},
             {PassResource::shadow_cascades, PassAccess::read},
             {PassResource::scene_depth, PassAccess::read},
             {PassResource::scene_color, PassAccess::read_write}},
            {{MapPass::map_draw, true}, {MapPass::map_lit, true}},
        });
        r.add_pass({
            MapPass::map_post,
            "map_post",
            PassScope::map_detail,
            true,
            false,
            {},
            11,
            {{PassResource::scene_color, PassAccess::read_write},
             {PassResource::scene_depth, PassAccess::read},
             {PassResource::back_buffer, PassAccess::write}},
            {{MapPass::map_draw, true}, {MapPass::map_blend, false}},
        });
        r.add_pass({
            MapPass::map_post_opaque,
            "map_post_opaque",
            PassScope::map_detail,
            true,
            true,
            MapPass::map_post,
            12,
            {{PassResource::scene_color, PassAccess::read_write},
             {PassResource::scene_depth, PassAccess::read_write}},
            {{MapPass::map_post, true}},
        });
        r.add_pass({
            MapPass::map_post_vfx,
            "map_post_vfx",
            PassScope::map_detail,
            true,
            true,
            MapPass::map_post,
            13,
            {{PassResource::scene_color, PassAccess::read_write},
             {PassResource::scene_depth, PassAccess::read}},
            {{MapPass::map_post, true}, {MapPass::map_post_opaque, false}},
        });
        r.add_pass({
            MapPass::map_post_cues,
            "map_post_cues",
            PassScope::map_detail,
            true,
            true,
            MapPass::map_post,
            14,
            {{PassResource::scene_color, PassAccess::read_write},
             {PassResource::scene_depth, PassAccess::read_write}},
            {{MapPass::map_post, true}, {MapPass::map_post_vfx, false}},
        });
        r.add_pass({
            MapPass::map_post_resolve,
            "map_post_resolve",
            PassScope::map_detail,
            true,
            true,
            MapPass::map_post,
            15,
            {{PassResource::scene_color, PassAccess::read},
             {PassResource::back_buffer, PassAccess::write}},
            {{MapPass::map_post, true}, {MapPass::map_post_cues, false}},
        });
        r.add_pass({
            MapPass::viewmodel,
            "viewmodel",
            PassScope::client,
            true,
            false,
            {},
            16,
            {{PassResource::scene_depth, PassAccess::read},
             {PassResource::scene_color, PassAccess::read_write}},
            {{MapPass::map_draw, false}, {MapPass::map_post, false}},
        });
        r.add_pass({
            MapPass::finish,
            "finish",
            PassScope::client,
            false,
            false,
            {},
            17,
            {{PassResource::scene_color, PassAccess::read},
             {PassResource::hud_target, PassAccess::write}},
            {{MapPass::map_draw, false}, {MapPass::viewmodel, false}},
        });
        r.add_pass({
            MapPass::ui,
            "ui",
            PassScope::client,
            false,
            false,
            {},
            18,
            {{PassResource::hud_target, PassAccess::read},
             {PassResource::back_buffer, PassAccess::write}},
            {{MapPass::finish, true}},
        });
        return r;
    }();
    return registry;
}

} // namespace av
