#pragma once

#include "frame_profile.hpp"
#include "av/core/clock.hpp"
#include "av/core/log.hpp"
#include "av/latency/cpu_frame_backlog.hpp"
#include "av/platform/window.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace aimval {

enum class RenderStage : std::uint8_t {
    idle,
    wait_latency,
    resize,
    render,
    ui,
    present,
    post_present,
};

inline const char* stage_name(RenderStage stage) noexcept
{
    switch (stage) {
    case RenderStage::idle: return "idle";
    case RenderStage::wait_latency: return "wait_latency";
    case RenderStage::resize: return "resize";
    case RenderStage::render: return "render";
    case RenderStage::ui: return "ui";
    case RenderStage::present: return "present";
    case RenderStage::post_present: return "post_present";
    }
    return "unknown";
}

struct RenderStageTracker {
    std::atomic<RenderStage> stage{RenderStage::idle};
    std::atomic<std::uint64_t> started_ns{0};
    std::atomic<std::uint64_t> frame_id{0};

    void set(RenderStage next, std::uint64_t id = 0) noexcept
    {
        if (id) {
            frame_id.store(id, std::memory_order_relaxed);
        }
        started_ns.store(av::monotonic_ns(), std::memory_order_relaxed);
        stage.store(next, std::memory_order_release);
    }
};

// The game waits for the oldest in-flight job before sampling another frame.
// Dispatch sent messages while waiting because DXGI can call into the window thread.
template<class Frame>
class RenderThread {
public:
    template<class Draw>
    RenderThread(unsigned lag, Draw draw, std::uint64_t previous = 0,
                 av::Window* window = nullptr, RenderStageTracker* tracker = nullptr)
        : lag_(lag), progress_(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle),
          window_(window), tracker_(tracker),
          submitted_(previous), completed_(previous)
    {
        if (!progress_) {
            throw std::runtime_error("Cannot create the render completion event");
        }
        worker_ = std::thread([this, draw] {
            AV_TRACY_SET_THREAD_NAME("RenderWorker");
            try {
                for (;;) {
                    if (tracker_) {
                        tracker_->set(RenderStage::idle);
                    }
                    std::unique_lock lock(mutex_);
                    {
                        AV_TRACY_ZONE("RenderThread::idle_wait");
                        ready_.wait(lock, [&] {
                            return stopping_ || (!pending_.empty() &&
                                   started_ >= pending_.front().id + lag_);
                        });
                    }
                    if (pending_.empty()) {
                        return;
                    }
                    auto frame = std::move(pending_.front());
                    pending_.pop_front();
                    executing_ = true;
                    lock.unlock();
                    if (tracker_) {
                        tracker_->set(RenderStage::render, frame.id);
                    }
                    {
                        AV_TRACY_ZONE("RenderThread::draw");
                        draw(frame);
                    }
                    if (tracker_) {
                        tracker_->set(RenderStage::idle);
                    }
                    lock.lock();
                    completed_ = frame.id;
                    executing_ = false;
                    SetEvent(progress_.get());
                }
            } catch (...) {
                if (tracker_) {
                    tracker_->set(RenderStage::idle);
                }
                std::scoped_lock lock(mutex_);
                executing_ = false;
                error_ = std::current_exception();
                SetEvent(progress_.get());
            }
        });
    }

    ~RenderThread()
    {
        finish();
    }

    [[nodiscard]] bool wait_for_slot(std::uint64_t id)
    {
        return wait_until(id > lag_ ? id - lag_ - 1 : 0);
    }

    void begin(std::uint64_t id)
    {
        AV_TRACY_ZONE("RenderThread::begin");
        {
            std::scoped_lock lock(mutex_);
            started_ = id;
        }
        ready_.notify_one();
    }

    void submit(Frame frame)
    {
        AV_TRACY_ZONE("RenderThread::submit");
        {
            std::scoped_lock lock(mutex_);
            pending_.push_back(std::move(frame));
            submitted_ = pending_.back().id;
            backlog_.observe(pending_.size(), executing_);
        }
        ready_.notify_one();
    }

    void flush()
    {
        AV_TRACY_ZONE("RenderThread::flush");
        finish();
        if (error_) {
            std::rethrow_exception(error_);
        }
    }

private:
    void finish() noexcept
    {
        if (!worker_.joinable()) return;
        {
            std::scoped_lock lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();

        // DXGI can send messages even after WM_CLOSE. Drain queued work before
        // releasing the window, renderer or any other state borrowed by draw.
        const auto result = av::wait_bounded_pumping(
            worker_.native_handle(), 10000, 50, 2000, {},
            [this](std::uint64_t waited_ms) { log_watchdog("finish", submitted_, waited_ms); },
            [this] {
                if (window_) (void)window_->pump_messages();
                return true;
            });
        if (result != av::WaitResult::signaled) {
            // A stuck driver cannot be cancelled safely. Do not unwind under a live worker.
            av::log(av::LogLevel::error, "Render worker failed to stop within 10 seconds");
            std::_Exit(EXIT_FAILURE);
        }
        worker_.join();
        av::log(av::LogLevel::info, std::format(
            "Legacy threaded renderer stopped: submission_workers=1, peak_cpu_frame_backlog={}, "
            "remaining_cpu_frame_backlog={} (not DXGI queue depth)",
            backlog_.peak, av::cpu_frame_backlog(pending_.size(), executing_)));
    }

    void log_watchdog(const char* context, std::uint64_t frame, std::uint64_t waited_ms)
    {
        std::uint64_t completed{};
        std::uint64_t submitted{};
        std::size_t queued{};
        bool executing{};
        std::size_t peak{};
        {
            std::scoped_lock lock(mutex_);
            completed = completed_;
            submitted = submitted_;
            queued = pending_.size();
            executing = executing_;
            peak = backlog_.peak;
        }
        const auto now = av::monotonic_ns();
        const auto stage = tracker_
            ? tracker_->stage.load(std::memory_order_acquire)
            : RenderStage::idle;
        const auto stage_start = tracker_
            ? tracker_->started_ns.load(std::memory_order_relaxed)
            : 0ULL;
        const auto stage_ms = stage_start && now >= stage_start
            ? (now - stage_start) / 1'000'000ULL : 0ULL;
        const auto worker_frame = tracker_
            ? tracker_->frame_id.load(std::memory_order_relaxed)
            : 0ULL;
        const auto messages = window_
            ? window_->recent_messages_summary()
            : std::string("unavailable");
        av::log(av::LogLevel::warning, std::format(
            "RenderThread::{} waited {} ms for frame {} (completed {}, submitted {}); "
            "CPU backlog={} (queued={}, executing={}, peak={}); "
            "worker stage={} ({} ms, frame {}); recent window msgs: {}",
            context, waited_ms, frame, completed, submitted,
            av::cpu_frame_backlog(queued, executing), queued, executing, peak,
            stage_name(stage), stage_ms, worker_frame, messages));
    }

    bool wait_until(std::uint64_t frame)
    {
        AV_TRACY_ZONE("RenderThread::wait_until");
        std::exception_ptr pending_error;
        const auto ready = [&] {
            std::scoped_lock lock(mutex_);
            if (error_) {
                pending_error = error_;
                return true;
            }
            return completed_ >= frame;
        };
        const auto pump = [this] {
            return window_ ? window_->pump_messages() : true;
        };
        const auto result = av::wait_bounded_pumping(
            progress_.get(), 5000, 50, 2000, ready,
            [this, frame](std::uint64_t waited_ms) { log_watchdog("wait_until", frame, waited_ms); },
            pump);
        if (pending_error) {
            std::rethrow_exception(pending_error);
        }
        if (result == av::WaitResult::timed_out) {
            log_watchdog("wait_until_timeout", frame, 5000);
        }
        return result == av::WaitResult::signaled;
    }

    unsigned lag_;
    std::unique_ptr<void, decltype(&CloseHandle)> progress_;
    av::Window* window_{};
    RenderStageTracker* tracker_{};
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Frame> pending_;
    std::exception_ptr error_;
    std::uint64_t started_{};
    std::uint64_t submitted_{};
    std::uint64_t completed_{};
    bool stopping_{};
    // Protected by mutex_ until the worker is joined. Not GPU/DXGI queue depth.
    bool executing_{};
    av::CpuFrameBacklog backlog_;
};

} // namespace aimval
