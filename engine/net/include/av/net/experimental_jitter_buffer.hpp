#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace av::net {

// Experimental observation-based playback delay, in server ticks. No claim of
// Riot's implementation. Never changes the local move clock or shot authority.
// Incoming intervals include client polling and server delivery variation.
class ExperimentalJitterBuffer {
public:
    static constexpr std::uint64_t maxExtra = 8;
    static constexpr unsigned evidenceWindow = 16;
    static constexpr unsigned stableDecayTicks = 12;

    [[nodiscard]] std::uint64_t extra() const { return extra_; }
    void reset() { *this = {}; }

    void observe(std::uint64_t missing, std::optional<double> intervalTicks)
    {
        if (missing) {
            // Exactly the legacy growth for a multi-snapshot gap. A single
            // lost/reordered snapshot isn't additional timing evidence.
            if (missing >= 2)
                extra_ = std::min(maxExtra, extra_ + std::min(maxExtra, missing));
            stable_ = evidenceAge_ = 0;
            lateEvidence_ = false;
            return;
        }
        if (!intervalTicks || !std::isfinite(*intervalTicks) || *intervalTicks < 0) {
            stable_ = evidenceAge_ = 0;
            lateEvidence_ = false;
            return;
        }

        if (lateEvidence_ && ++evidenceAge_ >= evidenceWindow) lateEvidence_ = false;
        const double interval = *intervalTicks;
        if (interval >= 1.5) {
            stable_ = 0;
            // Two late contiguous arrivals in a short window are evidence of
            // recurrent delivery stalls. One late+immediate catch-up pair
            // does not grow the buffer. Growth is one tick per evidence pair.
            if (lateEvidence_) {
                extra_ = std::min(maxExtra, extra_ + 1);
                lateEvidence_ = false;
                evidenceAge_ = 0;
            } else {
                lateEvidence_ = true;
                evidenceAge_ = 0;
            }
            return;
        }
        if (interval < 0.75 || interval > 1.25) {
            stable_ = 0;
            return;
        }
        // Require 12 consecutive low-variation samples for each one-tick
        // release. Clear old growth evidence once a stable streak is proven.
        if (++stable_ == stableDecayTicks) {
            if (extra_) --extra_;
            stable_ = evidenceAge_ = 0;
            lateEvidence_ = false;
        }
    }

private:
    std::uint64_t extra_ = 0;
    unsigned stable_ = 0, evidenceAge_ = 0;
    bool lateEvidence_ = false;
};

} // namespace av::net
