#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <vector>

namespace av::agents {

// Key is the Phase 00 FrameKey (or a synthetic fixture key). Input owns its
// resolved CPU pose. No renderer, immediate context or cache in the callback.
// One owner, one synchronous dispatch, no retained spans across prepare/reset.
struct PoseBatchMetrics {
    std::size_t requested{}, completed{};
    std::uint64_t elapsed_ns{};
    bool cancelled{};
};

template<class Key, class Input, class Output>
class PoseBatch {
public:
    explicit PoseBatch(std::size_t capacity) : capacity_(capacity) {
        outputs_.reserve(capacity);
    }

    void invalidate() noexcept { key_.reset(); outputs_.clear(); }

    // Dispatcher must join before returning (including on exception).
    // Signature matches Phase 02 RenderJobPool::parallel_for. Compute must
    // only read input and write its private output slot; false = missing data.
    template<class Dispatch, class Compute>
    PoseBatchMetrics prepare(const Key& key, std::span<const Input> inputs,
                             Dispatch&& dispatch, Compute&& compute,
                             std::stop_token stop = {}) {
        invalidate();
        PoseBatchMetrics metrics{inputs.size()};
        if (inputs.size() > capacity_) throw std::length_error("pose batch capacity");
        // Renderer animation history is keyed by id, not born: duplicates
        // require the legacy serial path, even if their born values differ.
        for (std::size_t i = 0; i < inputs.size(); ++i)
            for (std::size_t j = 0; j < i; ++j)
                if (inputs[i].id == inputs[j].id)
                    throw std::invalid_argument("duplicate pose entity");
        outputs_.resize(inputs.size());
        const auto start = std::chrono::steady_clock::now();
        try {
            if (!stop.stop_requested() && !inputs.empty()) {
                const auto jobs = dispatch(inputs.size(), [&](const auto& range) {
                    for (auto i = range.begin; i < range.end; ++i) {
                        if (range.stop_requested() || stop.stop_requested()) return;
                        auto& slot = outputs_[i];
                        slot.id = inputs[i].id;
                        slot.born = inputs[i].born;
                        slot.ready = compute(inputs[i], slot.value);
                    }
                }, stop);
                metrics.cancelled = jobs.cancelled;
            }
            metrics.cancelled = metrics.cancelled || stop.stop_requested();
            for (const auto& slot : outputs_) if (slot.ready) ++metrics.completed;
            if (metrics.cancelled) invalidate();
            else key_ = key;
        } catch (...) {
            invalidate();
            throw;
        }
        metrics.elapsed_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count());
        return metrics;
    }

    struct Slot {
        unsigned id{};
        std::uint64_t born{};
        bool ready{};
        Output value{};
    };

    // Also require Phase 00 can_publish on the owner before consuming.
    // Missing rigs remain holes; no output from a previous frame is exposed.
    [[nodiscard]] std::span<const Slot> results(const Key& current,
                                               std::stop_token stop = {}) const {
        if (stop.stop_requested() || !key_ || *key_ != current) return {};
        return outputs_;
    }

private:
    std::size_t capacity_;
    std::optional<Key> key_;
    std::vector<Slot> outputs_;
};

} // namespace av::agents
