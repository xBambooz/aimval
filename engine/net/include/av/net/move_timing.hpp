#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace av::net {

// Optional server-side diagnostic window. Counts individual commands, not packets.
// A redundant packet cannot replace an accepted command's first-arrival timestamp.
struct MoveQueueTiming {
    std::uint64_t acceptedCommands = 0, duplicateCommands = 0;
    std::uint64_t lateCommands = 0, tooEarlyCommands = 0;
    std::uint64_t appliedCommands = 0, heldTicks = 0;
    std::uint64_t maxAcceptedLeadTicks = 0;
    std::uint64_t lastResidenceTicks = 0, maxResidenceTicks = 0, totalResidenceTicks = 0;

    constexpr void accepted(std::uint64_t arrival, std::uint64_t due)
    {
        ++acceptedCommands;
        maxAcceptedLeadTicks = std::max(maxAcceptedLeadTicks, due - arrival);
    }

    constexpr void applied(std::uint64_t arrival, std::uint64_t due)
    {
        ++appliedCommands;
        lastResidenceTicks = due - arrival;
        totalResidenceTicks += lastResidenceTicks;
        maxResidenceTicks = std::max(maxResidenceTicks, lastResidenceTicks);
    }
};

struct RemoteSampleTiming {
    // How far the sampled authoritative view is behind the newest decoded snapshot.
    // Extrapolation, smoothing, network flight and rendering latency are NOT included.
    double behindNewestSnapshotTicks;
    double newestSnapshotReceiveAgeMs;
};

[[nodiscard]] inline std::optional<RemoteSampleTiming> remote_sample_age(
    std::uint64_t newestTick, std::uint64_t sampleTick, std::uint16_t fraction,
    double receiveAgeMs)
{
    if (sampleTick > newestTick || (sampleTick == newestTick && fraction != 0) || !std::isfinite(receiveAgeMs) || receiveAgeMs < 0)
        return std::nullopt;
    return RemoteSampleTiming{static_cast<double>(newestTick - sampleTick) -
        static_cast<double>(fraction) / 65536.0, receiveAgeMs};
}

// Client excess-lead recovery. Never skips a queued tick, never runs a
// simulation tick faster than the server, and does not claim to match
// proprietary buffering policy.
// Feed only fresh acknowledged input lead, not RTT or remote interpolation age.
class ExperimentalMoveLeadRecovery {
public:
    constexpr void reset() { *this = {}; }

    constexpr void observe(std::uint64_t localTick, std::uint64_t ack,
                           double leadTicks, bool eligible)
    {
        if (!eligible) { reset(); return; }
        if (ack == 0 || ack <= lastAck_) return;
        if (lastAck_ != 0 && localTick < lastTick_) return;

        // Bursts with several fresh ACKs in one local sample count as one severe
        // observation. Evidence expires promptly if new ACKs stop.
        const bool distinct = lastAck_ == 0 || localTick > lastTick_;
        if (lastAck_ && localTick - lastTick_ >= feedbackLifetime_) severeEvidence_ = 0;
        lastAck_ = ack;
        lastTick_ = localTick;

        if (!(leadTicks > 6.0) || leadTicks > 128.0) {
            draining_ = false;
            severeEvidence_ = 0;
            return;
        }
        draining_ = true;
        if (leadTicks >= 10.0) {
            if (distinct) severeEvidence_ = std::min(2u, severeEvidence_ + 1u);
        } else {
            severeEvidence_ = 0;
        }
    }

    [[nodiscard]] constexpr double clock_rate(std::uint64_t localTick) const
    {
        if (!draining_ || localTick < lastTick_ || localTick - lastTick_ >= feedbackLifetime_)
            return 1.0;
        return severeEvidence_ >= 2 ? 0.5 : 0.75;
    }

private:
    static constexpr std::uint64_t feedbackLifetime_ = 5;
    std::uint64_t lastAck_ = 0, lastTick_ = 0;
    unsigned severeEvidence_ = 0;
    bool draining_ = false;
};

} // namespace av::net
