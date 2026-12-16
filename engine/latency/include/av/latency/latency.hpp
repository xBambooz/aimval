#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <span>

struct ID3D11Device;

namespace av {

enum class ReflexMode { off, on, boost };

enum class LatencyMarker {
    simulation_start,
    input_sample,
    trigger_flash,
    simulation_end,
    render_submit_start,
    render_submit_end,
    present_start,
    present_end
};

struct LatencyStats {
    unsigned frames{};
    unsigned camera_frames{};
    double camera_to_gpu_ms{};
    double pc_ms{};
    double simulation_ms{};
    double render_submit_ms{};
    double present_ms{};
    double gpu_ms{};
    bool driver_sleep{};
    int report_status{};
};

class Latency {
public:
    explicit Latency(ID3D11Device* device) noexcept;
    ~Latency();
    Latency(const Latency&) = delete;
    Latency& operator=(const Latency&) = delete;

    void configure(ReflexMode mode, unsigned cap_fps, unsigned spin_us,
                   bool foreground = true) noexcept;
    void sleep();
    void mark(std::uint64_t frame, LatencyMarker marker) noexcept;
    [[nodiscard]] LatencyStats stats(std::span<const double> camera_offsets_ms = {}) const noexcept;
    [[nodiscard]] bool available() const noexcept { return available_; }
    [[nodiscard]] ReflexMode effective_mode() const noexcept;
    [[nodiscard]] unsigned driver_interval_us() const noexcept;
    [[nodiscard]] unsigned marker_errors() const noexcept { return marker_errors_.load(); }
    [[nodiscard]] int last_marker_error() const noexcept { return last_marker_error_.load(); }
    [[nodiscard]] int mode_status() const noexcept { return mode_status_; }
    [[nodiscard]] unsigned sleep_errors() const noexcept { return sleep_errors_; }

private:
    ID3D11Device* device_;
    void* timer_{};
    bool initialized_{};
    std::atomic<bool> available_{};
    std::atomic<bool> foreground_{true};
    bool driver_sleep_failed_{};
    ReflexMode mode_{};
    unsigned cap_fps_{};
    unsigned spin_us_{};
    unsigned sleep_errors_{};
    std::uint64_t frame_start_ns_{};
    std::atomic<int> mode_status_{};
    std::atomic<unsigned> marker_errors_{};
    std::atomic<int> last_marker_error_{};
};

enum class FrameStep : unsigned {
    sleep,
    simulation_start,
    pump_messages,
    // Marked right before the raw input read, the point where the frame takes its input.
    input_sample,
    drain,
    apply_look,
    advance,
    fire,
    trigger_flash,
    simulation_end,
    render_submit_start,
    render,
    render_submit_end,
    present_start,
    present,
    present_end,
    count
};

struct FrameTrace {
    static constexpr auto step_count = static_cast<unsigned>(FrameStep::count);
    struct Entry {
        FrameStep step{};
        unsigned thread{};
        std::uint64_t time_ns{};
    };

    std::array<Entry, step_count> entries{};
    unsigned size{};

    void record(FrameStep step) noexcept;
    [[nodiscard]] bool valid(bool threaded) const noexcept
    {
        if (size != step_count && size != step_count - 1) {
            return false;
        }
        constexpr auto flash = static_cast<unsigned>(FrameStep::trigger_flash);
        constexpr auto render = static_cast<unsigned>(FrameStep::render_submit_start);
        const unsigned game_thread = entries[0].thread;
        const unsigned render_thread = entries[render - (size != step_count)].thread;
        if (!game_thread || !render_thread || (game_thread != render_thread) != threaded) {
            return false;
        }
    
        for (unsigned i = 0; i < size; ++i) {
            const unsigned expected = i + (size != step_count && i >= flash);
            if (static_cast<unsigned>(entries[i].step) != expected ||
                entries[i].thread != (expected < render ? game_thread : render_thread) ||
                (i && entries[i - 1].time_ns > entries[i].time_ns)) {
                return false;
            }
        }
        return true;
    }
};

}
