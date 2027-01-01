#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace av::render_mt {

// CPU-only scheduler. Owner dispatches one synchronous frame-scoped group at
// a time; no work or borrowed references escape parallel_for. No D3D calls.
// Worker count is an explicit override, not a hardware-concurrency heuristic.
struct JobPoolConfig {
    unsigned workers{0};
    std::size_t queue_capacity{32};
    std::size_t max_tasks{64};
    std::size_t min_grain{64};
    std::size_t inline_threshold{128};
    std::size_t scratch_bytes{4096};
    void (*on_worker_start)(){}; // runs once on each worker, for example to set its priority
};

struct JobMetrics {
    std::uint64_t tasks{}, executed{}, skipped{}, inline_tasks{}, saturation_fallback{};
    std::uint64_t peak_queue_depth{}, service_ns{}, queue_ns{}, wait_ns{};
    bool cancelled{};
};

// Scratch is private to the executing lane, reused across tasks. Contents are
// unspecified on entry; copy outputs elsewhere before returning. Byte storage
// only: callers must respect alignment and object lifetime.
struct JobRange {
    std::size_t begin{}, end{}, index{}, lane{};
    std::span<std::byte> scratch;
    std::stop_token frame_stop;
    const std::atomic<bool>* pool_stop{};
    [[nodiscard]] bool stop_requested() const noexcept {
        return frame_stop.stop_requested() || (pool_stop && pool_stop->load(std::memory_order_acquire));
    }
};

// Phase 00 WorkSample-compatible adapter. Kept templated so Phase 02 can
// build independently while PR #75 is pending. Phase 01/08 own serialization
// of the extra counters; do not mislabel task counts as draw counts.
template<class WorkSample>
void apply_job_metrics(WorkSample& sample, const JobMetrics& metrics) {
    sample.cpu_ns = metrics.service_ns;
    sample.worker_queue_ns = metrics.queue_ns;
    sample.worker_wait_ns = metrics.wait_ns;
}

class RenderJobPool {
    using Clock = std::chrono::steady_clock;
    struct Group {
        void* callable{};
        void (*invoke)(void*, const JobRange&){};
        std::stop_token frame_stop;
        std::mutex mutex;
        std::condition_variable done;
        std::size_t remaining{};
        JobMetrics metrics;
        std::exception_ptr error;
    };
    struct Job {
        Group* group{};
        std::size_t begin{}, end{}, index{};
        Clock::time_point enqueued{};
    };
    struct alignas(64) Lane {
        std::vector<std::byte> scratch;
    };
    // Reject nested dispatch/shutdown on *any* pool from a callback rather than
    // deadlocking or aliasing the parent's scratch. No nested blocking waits.
    inline static thread_local bool in_callback_ = false;
    struct CallbackGuard {
        CallbackGuard() noexcept { in_callback_ = true; }
        ~CallbackGuard() { in_callback_ = false; }
    };
    static std::uint64_t ns(Clock::duration duration) noexcept {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
    }
    static std::size_t ceil_div(std::size_t a, std::size_t b) noexcept {
        return a / b + (a % b != 0);
    }
    static JobPoolConfig validate(JobPoolConfig config) {
        if (!config.queue_capacity || !config.max_tasks || !config.min_grain ||
            config.workers > 64)
            throw std::invalid_argument("invalid render job pool configuration");
        return config;
    }

public:
    explicit RenderJobPool(JobPoolConfig config = {})
        : config_(validate(config)), queue_(config_.queue_capacity),
          lanes_(static_cast<std::size_t>(config_.workers) + 1) {
        for (auto& lane : lanes_) lane.scratch.resize(config_.scratch_bytes);
        workers_.reserve(config_.workers);
        try {
            for (unsigned i = 0; i < config_.workers; ++i)
                workers_.emplace_back([this, i] { worker(i + 1); });
        } catch (...) {
            shutdown();
            throw;
        }
    }
    RenderJobPool(const RenderJobPool&) = delete;
    RenderJobPool& operator=(const RenderJobPool&) = delete;
    ~RenderJobPool() { shutdown(); }

    [[nodiscard]] const JobPoolConfig& config() const noexcept { return config_; }

    // Callable may run concurrently and must be safe to invoke on disjoint
    // ranges; capture immutable inputs and write disjoint output slots. The
    // same callable object is shared, not copied. For deterministic reduction
    // merge by range.index on the owner, never by completion order.
    // On exception, drain the group and rethrow; discard partial outputs.
    // Cancellation is cooperative: discard the group if cancelled or if the
    // owning FrameKey no longer passes Phase 00 can_publish after this join.
    template<class F>
    JobMetrics parallel_for(std::size_t items, F&& fn,
                            std::stop_token frame_stop = {}) {
        if (in_callback_) throw std::logic_error("nested render job dispatch");
        std::unique_lock owner(admission_);
        if (stopping_.load(std::memory_order_acquire)) throw std::logic_error("render job pool stopped");
        if (!items) {
            JobMetrics metrics;
            metrics.cancelled = frame_stop.stop_requested() || stopping_.load(std::memory_order_acquire);
            return metrics;
        }

        // Keep coarse contiguous ranges bounded, including very large inputs.
        const auto grain = (std::max)(config_.min_grain, ceil_div(items, config_.max_tasks));
        const auto count = ceil_div(items, grain);
        // An owner-only group cannot publish to any worker. Avoid constructing
        // or locking a Group, touching the queue, and waiting on its CV.
        // A single range has no parallelism regardless of the configured threshold.
        if (!config_.workers || items <= config_.inline_threshold || count == 1)
            return run_inline(items, grain, count, fn, frame_stop);

        Group group;
        auto wrapper = [&fn](const JobRange& range) { fn(range); };
        using Wrapper = decltype(wrapper);
        group.callable = &wrapper;
        group.invoke = [](void* p, const JobRange& range) {
            (*static_cast<Wrapper*>(p))(range);
        };
        group.frame_stop = frame_stop;
        group.remaining = count;
        group.metrics.tasks = count;
        std::size_t begin = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto end = begin + (std::min)(grain, items - begin);
            Job job{&group, begin, end, i, Clock::now()};
            begin = end;
            if (config_.workers > 1 && count <= static_cast<std::size_t>(config_.workers) + 1 && i + 1 == count) {
                // For small groups, reserve the final range for the already-running owner. For a
                // two-range group, wake one worker while the owner does useful
                // work rather than publishing both and immediately sleeping.
                // Single-worker and larger groups preserve the original queue/saturation policy.
                execute(job, 0, true, false, false);
                continue;
            }
            bool queued = false;
            {
                std::lock_guard lock(queue_mutex_);
                if (!stopping_.load(std::memory_order_acquire) && size_ < queue_.size()) {
                    queue_[(head_ + size_) % queue_.size()] = job;
                    ++size_;
                    // Queue lock -> group lock only; execute never locks queue.
                    std::lock_guard stats(group.mutex);
                    group.metrics.peak_queue_depth =
                        (std::max)(group.metrics.peak_queue_depth, static_cast<std::uint64_t>(size_));
                    queued = true;
                }
            }
            if (queued) ready_.notify_one();
            else execute(job, 0, true, true, false);
        }

        // Caller participates rather than waiting for work it can execute.
        Job job;
        while (try_pop(job)) execute(job, 0, true, false, true);

        const auto waiting = Clock::now();
        std::unique_lock lock(group.mutex);
        group.done.wait(lock, [&] { return group.remaining == 0; });
        group.metrics.wait_ns = ns(Clock::now() - waiting);
        group.metrics.cancelled = frame_stop.stop_requested() || stopping_.load(std::memory_order_acquire);
        if (group.error) std::rethrow_exception(group.error);
        return group.metrics;
    }

    // Stop admission, cancel pending work, drain running callbacks, then join.
    // Safe to race with an active dispatch; no owner resource may be released
    // before both dispatch and shutdown return. Destructor itself requires
    // external lifetime synchronization. Callback must eventually return.
    void shutdown() {
        if (in_callback_) throw std::logic_error("shutdown from render job callback");
        std::lock_guard lifecycle(lifecycle_);
        {
            std::lock_guard lock(queue_mutex_);
            stopping_.store(true, std::memory_order_release);
        }
        ready_.notify_all();
        for (auto& thread : workers_) if (thread.joinable()) thread.join();
        std::lock_guard owner(admission_);
    }

private:
    template<class F>
    JobMetrics run_inline(std::size_t items, std::size_t grain, std::size_t count,
                          F& fn, std::stop_token frame_stop) {
        JobMetrics m;
        m.tasks = m.inline_tasks = count;
        std::exception_ptr first_error;
        std::size_t begin = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto end = begin + (std::min)(grain, items - begin);
            JobRange range{begin, end, i, 0, lanes_[0].scratch, frame_stop, &stopping_};
            begin = end;
            const auto start = Clock::now();
            if (range.stop_requested()) {
                ++m.skipped;
            } else {
                CallbackGuard guard;
                try { fn(range); }
                catch (...) { if (!first_error) first_error = std::current_exception(); }
                ++m.executed;
                m.service_ns += ns(Clock::now() - start);
            }
        }
        m.cancelled = frame_stop.stop_requested() || stopping_.load(std::memory_order_acquire);
        if (first_error) std::rethrow_exception(first_error);
        return m;
    }

    bool try_pop(Job& job) {
        std::lock_guard lock(queue_mutex_);
        if (!size_) return false;
        job = pop_locked();
        return true;
    }
    Job pop_locked() noexcept {
        Job job = queue_[head_];
        head_ = (head_ + 1) % queue_.size();
        --size_;
        return job;
    }
    void worker(std::size_t lane) noexcept {
        if (config_.on_worker_start) config_.on_worker_start();
        for (;;) {
            Job job;
            {
                std::unique_lock lock(queue_mutex_);
                ready_.wait(lock, [&] { return size_ || stopping_.load(std::memory_order_acquire); });
                if (!size_) return;
                job = pop_locked();
            }
            execute(job, lane, false, false, true);
        }
    }
    void execute(Job job, std::size_t lane, bool inline_task,
                 bool saturation, bool queued) noexcept {
        Group& group = *job.group;
        const auto start = Clock::now();
        JobRange range{job.begin, job.end, job.index, lane,
                       lanes_[lane].scratch, group.frame_stop, &stopping_};
        const bool skip = range.stop_requested();
        std::exception_ptr error;
        if (!skip) {
            CallbackGuard guard;
            try { group.invoke(group.callable, range); }
            catch (...) { error = std::current_exception(); }
        }
        const auto end = Clock::now();
        // Mutex release/acquire establishes visibility of every job's writes.
        // Notify under lock: waiter cannot destroy Group until we leave it.
        std::lock_guard lock(group.mutex);
        auto& m = group.metrics;
        if (skip) ++m.skipped;
        else { ++m.executed; m.service_ns += ns(end - start); }
        if (inline_task) ++m.inline_tasks;
        if (saturation) ++m.saturation_fallback;
        if (queued) m.queue_ns += ns(start - job.enqueued);
        if (error && !group.error) group.error = error;
        if (--group.remaining == 0) group.done.notify_one();
    }

    const JobPoolConfig config_;
    std::vector<Job> queue_;
    std::vector<Lane> lanes_;
    std::vector<std::thread> workers_;
    std::mutex queue_mutex_, admission_, lifecycle_;
    std::condition_variable ready_;
    std::atomic<bool> stopping_{false};
    std::size_t head_{}, size_{};
};
} // namespace av::render_mt
