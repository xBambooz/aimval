#pragma once
#include "av/core/calibration_contracts.hpp"
#include <atomic>
#include <mutex>
#include <ostream>
#include <vector>
#include <array>

namespace av::calibration {
// All times use one explicitly calibrated session epoch; no hardware time inference.
struct QpcEpoch {
    std::int64_t origin{}, frequency{};
    TimeNs origin_ns{};
    std::optional<TimeNs> convert(std::int64_t qpc) const noexcept;
};
enum class RecordKind { edge, analog, sim, shot, cue, attempt };
enum class Fault { none, focus_loss, disconnect, clock, lost_packet, overflow, revoked };
enum class WeaponCode { unknown, vandal, phantom };
struct CaptureContext {
    std::optional<unsigned> report_hz, fixed_deadzone_um, quantization_um;
    std::optional<double> fps;
    unsigned firmware_bucket{}; // coarse, local, no serial or arbitrary strings
};
struct Record {
    RecordKind kind{};
    TimeNs arrival{};
    std::optional<TimeNs> sample_time;
    std::uint64_t sequence{}, tick{};
    std::optional<std::uint64_t> cue, consumed_edge;
    Key key{Key::w};
    Action action{Action::unbound};
    bool down{}, missing{}, valid{}, warmup{}, hit{}, intended{};
    DepthKind depth{DepthKind::unavailable};
    std::optional<double> normalized;
    std::optional<Micrometers> depth_um;
    double vx{}, vz{}, speed{}, dx{}, dz{};
    std::optional<double> reference, movement_error, recoil, base_error, final_spread;
    Accuracy accuracy{Accuracy::unknown};
    WeaponCode weapon{WeaponCode::unknown};
    unsigned stance{};
    bool ads{}, airborne{}, tagged{}, crouched{}, walking{};
    CueKind cue_kind{CueKind::rest};
    InvalidReason invalid{InvalidReason::none};
};
struct CaptureStats {
    std::uint64_t dropped{}, ignored_devices{}, repeats{}, missing{}, sequence_gaps{};
    Fault fault{Fault::none};
};
struct KeyDiagnostics {
    std::uint64_t edges{}, analog_samples{}, missing{}, intervals{};
    double mean_interval_ns{}, interval_stddev_ns{};
};
struct SessionConfig {
    std::uint64_t session{}, device{};
    bool offline{}, focused{}, mapping_verified{}, initially_released{};
    bool contiguous_sequence{true};
    Consent consent;
    std::array<Action,4> actions{Action::forward,Action::left,Action::backward,Action::right};
    Evidence evidence{Evidence::unavailable};
    CaptureContext context;
};
// Controller owns lifetime. Quiesce producers and consumer before begin/revoke/destruction;
// capture calls are nonblocking, one writer per stream, consumer drains on analysis worker.
// Fault terminates a segment; never resume it across a gap.
class Telemetry {
public:
    explicit Telemetry(unsigned input_capacity=max_input_samples,
                       unsigned sim_capacity=max_sim_samples);
    bool begin(const SessionConfig&);
    void stop(Fault reason=Fault::none) noexcept;
    void revoke(); // after worker quiescence; caller also erases any drained copies
    bool active() const noexcept { return active_.load(std::memory_order_acquire); }
    bool edge(const DigitalEdge&) noexcept;
    bool analog(const InputSample&, bool sample_clock_verified=false) noexcept;
    bool sim(const SimSample&, std::optional<std::uint64_t> consumed_edge={}) noexcept;
    bool shot(const ShotEvent&) noexcept;
    bool cue(std::uint64_t session, TimeNs arrival, const Cue&) noexcept;
    bool attempt(std::uint64_t session, TimeNs arrival, const CueAttempt&) noexcept;
    // Separate FIFO lanes. Ordering across lanes is not inferred from equal timestamps.
    std::size_t drain_input(std::span<Record>);
    std::size_t drain_sim(std::span<Record>);
    CaptureStats stats() const noexcept;
    CaptureContext context() const;
    Evidence evidence() const;
private:
    struct Ring {
        explicit Ring(unsigned n): data(std::size_t(n) + 1) {}
        std::vector<Record> data;
        std::atomic<std::size_t> head{0}, tail{0};
        bool push(const Record&) noexcept;
        std::size_t drain(std::span<Record>) noexcept;
        void clear() noexcept;
    };
    struct Cursor { bool seen{}; TimeNs arrival{}; std::uint64_t seq{}; };
    bool check(std::uint64_t session, std::uint64_t device, Key, Action, unsigned&) noexcept;
    bool ordered(Cursor&, TimeNs, std::uint64_t, bool check_sequence, bool track_gaps=false) noexcept;
    bool push(Ring&, const Record&) noexcept;
    void lose(Fault) noexcept;
    mutable std::mutex config_mutex_, input_mutex_, sim_mutex_;
    Ring input_, sim_;
    SessionConfig config_{};
    std::array<bool,4> held_{};
    Cursor digital_, analog_, sim_cursor_, shot_cursor_, cue_cursor_, attempt_cursor_;
    std::atomic<bool> active_{false};
    std::atomic<Fault> fault_{Fault::none};
    std::atomic<std::uint64_t> dropped_{}, ignored_{}, repeats_{}, missing_{}, gaps_{};
};
// Worker-only: no interpolation; exact consumed-edge reference required and segment valid.
std::optional<double> input_to_sim_ms(const Record& edge, const Record& sim,
                                      const CaptureStats&) noexcept;
std::array<KeyDiagnostics,4> diagnose(std::span<const Record> input) noexcept;
// Versioned local-only export; no session/device IDs, hardware paths, free text or target IDs.
// Caller owns an explicitly user-selected local stream and deletes it on request.
bool export_local(std::ostream&, std::span<const Record> input, std::span<const Record> sim,
                  const CaptureStats&, Evidence, const CaptureContext&, bool consent);
} // namespace av::calibration
