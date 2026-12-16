#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <stdexcept>
#include <utility>
#include <vector>

namespace av::render_mt {

// CPU-only static-map metadata. IDs are generation-local, assigned by the
// owner from the existing batch/material tables, not pointer addresses.
struct PacketMaterial {
    unsigned id{}, blend{}, bias{};
    bool two_sided{}, mask{}, cast_shadow{};
};
struct MeshDescriptor {
    unsigned start{}, count{};
    std::uint64_t geometry{};
    PacketMaterial normal, visual;
};

// Called on owner after StaticMap::Impl constructs its two material tables.
// This adapter reads values only; no COM resources are copied into packets.
template<class Batches, class Indices, class Materials>
std::vector<MeshDescriptor> freeze_map_meshes(const Batches& batches,
    const Indices& normal, const Indices& visual, const Materials& materials,
    std::uint64_t geometry) {
    if (normal.size() != batches.size() || visual.size() != batches.size())
        throw std::invalid_argument("map packet material table size mismatch");
    std::vector<MeshDescriptor> result;
    result.reserve(batches.size());
    auto material = [&](unsigned i) {
        const auto& m = materials.at(i);
        return PacketMaterial{i, m.blend, m.bias, m.two_sided, m.mask, m.cast_shadow};
    };
    for (std::size_t i = 0; i < batches.size(); ++i)
        result.push_back({batches[i].start, batches[i].count, geometry,
                          material(normal[i]), material(visual[i])});
    return result;
}

template<class Generation>
struct MeshSnapshot {
    Generation generation;
    std::uint64_t revision{}; // owner increments for relevant settings/shader changes
    std::vector<MeshDescriptor> meshes;
};

template<class Generation>
class MeshPacketCache {
public:
    using Snapshot = MeshSnapshot<Generation>;
    using Handle = std::shared_ptr<const Snapshot>;
    // Publish only outside frame preparation. Copy prevents a mutable alias
    // into the caller's descriptor storage.
    void publish(Generation generation, std::uint64_t revision,
                 std::span<const MeshDescriptor> meshes) {
        current_ = std::make_shared<const Snapshot>(
            Snapshot{generation, revision, {meshes.begin(), meshes.end()}});
    }
    Handle find(const Generation& generation, std::uint64_t revision) const {
        if (current_ && current_->generation == generation &&
            current_->revision == revision) return current_;
        return {};
    }
    void invalidate() noexcept { current_.reset(); }
    bool current(const Handle& handle) const noexcept {
        return handle && handle == current_;
    }
private:
    Handle current_; // owner-only
};

enum class MeshPass : unsigned { ssao_depth, prepass, opaque, transparent, shadow };
enum class PacketStream : unsigned { full, positions };
enum class PacketShader : unsigned { none, lit, cutout, shadow_cutout };
enum class PacketBinding : unsigned { full_material, raster_only, shadow_solid, shadow_mask };
enum class PacketTopology : unsigned { triangle_list };

struct PacketOptions {
    bool visual{}, valorant{}, depth_stream{}, depth_lean{}, prepass{}, ssao{};
    std::uint64_t revision{};
};

struct PacketState {
    PacketStream stream{};
    PacketShader shader{};
    PacketBinding binding{};
    unsigned material{}, blend{}, bias{};
    bool two_sided{}, depth_read_only{}, valorant{}, shadow_raster{};
    bool operator==(const PacketState&) const = default;
};

struct MeshPacket {
    MeshPass pass{};
    unsigned batch{};
    std::size_t ordinal{}; // position in exact legacy pass order
    float distance{}; // only transparent
    std::uint64_t geometry{};
    unsigned material{}, start{}, count{};
    PacketTopology topology{PacketTopology::triangle_list};
    PacketState state{};
    bool operator==(const MeshPacket&) const = default;
};

struct PacketMetrics {
    std::uint64_t elapsed_ns{};
    std::size_t cache_hits{}, cache_misses{}, draws{}, state_runs{};
};

// Key is Phase 00 FrameKey. Visibility is Phase 03 VisibilityResult<Key>.
// A result belongs to one pass and one frame, and must be consumed before
// the next prepare on this workspace. Owner keeps the actual StaticMap and
// resources alive through synchronous join AND existing GPU submission lifetime.
// This snapshot pins CPU metadata only, not COM objects.
template<class Key, class Generation>
struct PacketResult {
    Key key{};
    MeshPass pass{};
    bool complete{};
    PacketMetrics metrics{};
    std::shared_ptr<const MeshSnapshot<Generation>> snapshot;
    std::vector<MeshPacket> packets;
};

template<class Key, class Generation>
class MeshPacketWorkspace {
    using Cache = MeshPacketCache<Generation>;
    using Clock = std::chrono::steady_clock;
    using Entry = std::pair<float, unsigned>;
public:
    void reserve(std::size_t n) {
        order_.reserve(n);
        result_.packets.reserve(n);
        valid_.reserve(n);
    }
    template<class Visibility>
    const auto& serial(const Cache& cache, Key key, const Visibility& v,
                       MeshPass pass, PacketOptions options, std::stop_token stop = {}) {
        return prepare(cache, key, v, pass, options, stop, [&](auto&& run) {
            run(0, order_.size(), [&] { return stop.stop_requested(); });
            return !stop.stop_requested();
        });
    }
    template<class Pool, class Visibility>
    const auto& parallel(Pool& pool, const Cache& cache, Key key, const Visibility& v,
                         MeshPass pass, PacketOptions options, std::stop_token stop = {}) {
        return prepare(cache, key, v, pass, options, stop, [&](auto&& run) {
            if (order_.empty()) return !stop.stop_requested();
            auto m = pool.parallel_for(order_.size(), [&](const auto& range) {
                run(range.begin, range.end, [&] { return range.stop_requested(); });
            }, stop);
            return !m.cancelled;
        });
    }

private:
    static bool fill(MeshPacket& p, const MeshDescriptor& d, unsigned id,
                     std::size_t ordinal, float distance, MeshPass pass, PacketOptions o) {
        const auto m = o.visual ? d.visual : d.normal;
        const bool shadow = pass == MeshPass::shadow;
        const bool color = pass == MeshPass::opaque || pass == MeshPass::transparent;
        const bool lean = o.depth_stream || o.depth_lean;
        if (shadow ? !m.cast_shadow :
            ((pass == MeshPass::transparent) != (m.blend != 0))) return false;
        if (pass == MeshPass::prepass && m.mask) return false;
        const bool raster_only = !shadow && !color && lean && !m.mask;
        PacketState s;
        s.stream = !color && !m.mask && o.depth_stream
            ? PacketStream::positions : PacketStream::full;
        s.shader = color ? (m.mask ? PacketShader::cutout : PacketShader::lit)
                         : (m.mask ? PacketShader::shadow_cutout : PacketShader::none);
        s.binding = shadow ? (m.mask ? PacketBinding::shadow_mask : PacketBinding::shadow_solid)
                           : (raster_only ? PacketBinding::raster_only : PacketBinding::full_material);
        s.material = (raster_only || (shadow && !m.mask)) ? 0 : m.id;
        s.blend = shadow || raster_only ? 0 : m.blend;
        s.bias = shadow ? 0 : m.bias;
        s.two_sided = m.two_sided;
        s.depth_read_only = s.blend != 0;
        s.valorant = !shadow && !raster_only && o.valorant;
        s.shadow_raster = shadow;
        p = {pass, id, ordinal, distance, d.geometry, m.id, d.start, d.count,
             PacketTopology::triangle_list, s};
        return true;
    }

    template<class Visibility, class Dispatch>
    const PacketResult<Key, Generation>& prepare(const Cache& cache, Key key,
        const Visibility& v, MeshPass pass, PacketOptions o, std::stop_token stop,
        Dispatch&& dispatch) {
        const auto start = Clock::now();
        result_.key = key;
        result_.pass = pass;
        result_.complete = false;
        result_.metrics = {};
        result_.packets.clear();
        result_.snapshot.reset();
        order_.clear();
        if (!v.complete || v.key != key || stop.stop_requested()) return result_;
        auto snapshot = cache.find(key.generation, o.revision);
        if (!snapshot) { result_.metrics.cache_misses = 1; return result_; }
        result_.metrics.cache_hits = 1;
        const auto append = [&](const auto& ids) {
            for (unsigned id : ids) order_.emplace_back(0.f, id);
        };
        switch (pass) {
        case MeshPass::ssao_depth:
            if (o.ssao) {
                if (o.depth_lean || o.depth_stream) {
                    append(v.solid_depth); append(v.cutout_depth);
                } else append(v.opaque);
            }
            break;
        case MeshPass::prepass: if (o.prepass) append(v.solid_depth); break;
        case MeshPass::opaque: append(v.opaque); break;
        case MeshPass::transparent:
            order_.assign(v.transparent.begin(), v.transparent.end());
            // NaN breaks strict weak ordering. Fail closed; caller uses legacy.
            for (const auto& e : order_) if (!std::isfinite(e.first)) return result_;
            // Matches std::ranges::sort(m.transparent, std::greater{}):
            // equal projected depth resolves to descending batch index.
            std::sort(order_.begin(), order_.end(), std::greater<Entry>{});
            break;
        case MeshPass::shadow:
            if (o.depth_stream) { append(v.shadow_solid); append(v.shadow_cutout); }
            else append(v.shadow_all);
            break;
        }
        result_.packets.resize(order_.size());
        valid_.assign(order_.size(), 0);
        const auto run = [&](std::size_t begin, std::size_t end, const auto& cancelled) {
            for (std::size_t i = begin; i < end; ++i) {
                if (cancelled()) return;
                const auto [distance, id] = order_[i];
                if (id < snapshot->meshes.size())
                    valid_[i] = fill(result_.packets[i], snapshot->meshes[id],
                                     id, i, distance, pass, o);
            }
        };
        // Dispatch must be synchronous. Workers write disjoint non-bitpacked
        // slots; ordinal and merge order are independent of completion order.
        if (!dispatch(run) || stop.stop_requested() ||
            std::find(valid_.begin(), valid_.end(), 0) != valid_.end() ||
            !cache.current(snapshot)) {
            result_.packets.clear();
            return result_;
        }
        result_.metrics.draws = result_.packets.size();
        for (std::size_t i = 0; i < result_.packets.size(); ++i)
            if (!i || result_.packets[i].state != result_.packets[i-1].state)
                ++result_.metrics.state_runs;
        result_.metrics.elapsed_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
        if (stop.stop_requested()) {
            result_.packets.clear();
            result_.metrics = {};
            return result_;
        }
        result_.snapshot = std::move(snapshot);
        result_.complete = true;
        return result_;
    }
    std::vector<Entry> order_;
    std::vector<unsigned char> valid_;
    PacketResult<Key, Generation> result_;
};

} // namespace av::render_mt
