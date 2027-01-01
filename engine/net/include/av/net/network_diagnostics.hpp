#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

namespace av::net {

// Observational only: no changes to wire format, clock, prediction or buffering.
// Bytes count application datagrams, not UDP/IP overhead or actual socket sends.
struct NetworkDiagnostics {
    std::uint64_t inputPacketsProduced = 0, inputBytesProduced = 0;
    std::uint64_t authenticatedSnapshotPackets = 0, authenticatedSnapshotBytes = 0;
    std::uint64_t decodedSnapshots = 0, staleSnapshotPackets = 0, rejectedSnapshotPackets = 0;
    std::uint64_t deliveryGapSamples = 0, contiguousArrivalSamples = 0;
    // Receive-call spacing relative to server tick spacing, only contiguous decoded snapshots.
    // Includes local polling/scheduling and server send cadence, not pure network flight jitter.
    std::optional<double> arrivalJitterMs;
    std::optional<double> lastArrivalIntervalMs;
    // Latest acknowledged input tick minus authoritative snapshot tick; not RTT.
    std::optional<double> acknowledgedMoveLeadTicks;
    std::uint64_t comparedMovementTicks = 0, mismatchedMovementTicks = 0;
    std::optional<std::uint64_t> lastMovementMismatchTick;
    std::uint64_t mismatchReplayCorrections = 0;
};

class SnapshotArrivalDiagnostics {
public:
    using Clock = std::chrono::steady_clock;

    void observe(NetworkDiagnostics& stats, std::uint64_t seq, std::uint64_t tick,
                 Clock::time_point now, double ticksPerSecond)
    {
        if (previous_ && seq > previous_->seq && tick > previous_->tick
            && now >= previous_->time && ticksPerSecond > 0) {
            if (seq - previous_->seq == 1 && tick - previous_->tick == 1) {
                const double interval = std::chrono::duration<double, std::milli>(
                    now - previous_->time).count();
                const double variation = std::abs(interval - 1000.0 / ticksPerSecond);
                stats.lastArrivalIntervalMs = interval;
                // Smoothed absolute deviation, not an RTT variance estimate.
                stats.arrivalJitterMs = stats.arrivalJitterMs
                    ? *stats.arrivalJitterMs + (variation - *stats.arrivalJitterMs) / 16.0
                    : variation;
                ++stats.contiguousArrivalSamples;
            } else {
                // Loss, reordering, or non-contiguous server ticks must not inflate
                // the contiguous delivery-jitter sample.
                ++stats.deliveryGapSamples;
            }
        }
        previous_ = Sample{seq, tick, now};
    }
    void reset() { previous_.reset(); }

private:
    struct Sample {
        std::uint64_t seq, tick;
        Clock::time_point time;
    };
    std::optional<Sample> previous_;
};

} // namespace av::net
