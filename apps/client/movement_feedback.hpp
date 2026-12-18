#pragma once

#include <cstddef>
#include <optional>

namespace aimval {

struct MovementFeedback {
    enum class Side { left, right };
    struct Samples {
        std::size_t count{};
        double total_seconds{};
    };
    std::size_t shots{}, clean_shots{}, deadzone_shots{}, moving_shots{}, crouch_shots{}, overlaps{};
    Samples strafes{}, bursts{};
    double last_strafe_seconds{};

    void reset() { *this = {}; }

    void clear_input()
    {
        down_[0] = down_[1] = firing_ = false;
        started_[0] = started_[1] = burst_start_ = 0;
        release_side_.reset();
        release_.reset();
        flip_.reset();
    }

    void movement(Side side, bool pressed, double now)
    {
        const auto i = side == Side::left ? 0 : 1;
        if (down_[i] == pressed) return;
        down_[i] = pressed;
        if (pressed) {
            started_[i] = now;
            if (down_[1 - i]) {
                ++overlaps;
                flip_ = now;
            } else if (release_side_ && *release_side_ != side && now - *release_ <= .180) {
                flip_ = now;
            }
        } else {
            const double duration = now - started_[i];
            if (duration >= .035 && duration <= 1.2) {
                last_strafe_seconds = duration;
                ++strafes.count;
                strafes.total_seconds += duration;
            }
            release_side_ = side;
            release_ = now;
        }
    }

    void fire_edge(bool pressed, double now)
    {
        if (firing_ == pressed) return;
        firing_ = pressed;
        if (pressed) burst_start_ = now;
        else {
            const double duration = now - burst_start_;
            if (duration >= .015 && duration <= 1.5) {
                ++bursts.count;
                bursts.total_seconds += duration;
            }
        }
    }

    void shot(double now, double movement_error_degrees, bool crouched)
    {
        ++shots;
        if (crouched) ++crouch_shots;
        if (movement_error_degrees <= .02) {
            ++clean_shots;
            if ((flip_ && now - *flip_ <= .150) || (release_ && now - *release_ <= .150))
                ++deadzone_shots;
        } else ++moving_shots;
    }

private:
    bool down_[2]{}, firing_{};
    double started_[2]{}, burst_start_{};
    std::optional<Side> release_side_;
    std::optional<double> release_, flip_;
};

}
