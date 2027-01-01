#pragma once

#include "av/sim/movement.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <limits>
#include <span>
#include <string_view>

namespace aimval {

enum class SourceCameraCue : std::uint8_t {
    hush_concuss, hush_x_equip, hush_x_fast, jett_dash, count
};

struct SourceCueSpec {
    std::string_view name;
    float forward_cm{};
    bool hud{}; // Comp_FXC_HUD_Particle has its own 70-degree projection
};

inline constexpr std::array<SourceCueSpec, static_cast<std::size_t>(SourceCameraCue::count)> source_camera_cues{{
    {"source-ability_hush_concuss_hud", 17.f, true},
    {"source-ability_hush_x_equip_hud", 0.f, true},
    {"source-ability_hush_x_fast_hud", 0.f, true},
    {"source-ability_jett_dash_camera", 150.f, false},
}};

struct SourceCameraInput {
    std::uint64_t epoch{}, viewer{};
    std::int64_t snapshot_tick{}, visual_tick{};
    bool active{}, concussed{};
    std::optional<std::int64_t> exact_concuss_start;
    std::string_view montage;
    std::uint32_t serial{};
    float montage_seconds{-1.f};
};

struct SourceCameraSample {
    SourceCameraCue cue{};
    std::uint64_t id{};
    float age{};
    float stop{(std::numeric_limits<float>::max)()};
};

struct SourceCameraSamples {
    std::array<SourceCameraSample, 3> values{};
    std::size_t count{};
    void push(SourceCameraCue cue, std::uint64_t id, double age,
              float stop = (std::numeric_limits<float>::max)())
    {
        if (count < values.size() && std::isfinite(age) && age >= 0)
            values[count++] = {cue, id, static_cast<float>(age), stop};
    }
    [[nodiscard]] std::span<const SourceCameraSample> view() const { return {values.data(), count}; }
};

class SourceCameraClock {
public:
    SourceCameraSamples sample(const SourceCameraInput& in)
    {
        SourceCameraSamples out;
        if (!in.active || in.snapshot_tick < 0 || in.visual_tick < 0) {
            if (seen_) reset();
            return out;
        }
        if (!seen_ || epoch_ != in.epoch || viewer_ != in.viewer || in.snapshot_tick < snapshot_tick_) {
            reset();
            seen_ = true;
            epoch_ = in.epoch;
            viewer_ = in.viewer;
            previous_concussed_ = in.concussed;
        }
        snapshot_tick_ = in.snapshot_tick;
        // Drills know the exact application tick. Network snapshots only have the
        // victim flag, so a late observer must not replay the start of an unknown effect.
        if (!in.concussed) concuss_start_.reset();
        else if (in.exact_concuss_start && *in.exact_concuss_start >= 0 &&
                   *in.exact_concuss_start <= in.snapshot_tick) {
            concuss_start_ = in.exact_concuss_start;
        } else if (!previous_concussed_) {
            concuss_start_ = in.snapshot_tick;
        }
        previous_concussed_ = in.concussed;
        if (concuss_start_)
            out.push(SourceCameraCue::hush_concuss, cue_id(static_cast<std::uint64_t>(*concuss_start_)),
                     (std::max)(std::int64_t{0}, in.visual_tick - *concuss_start_) * av::sim::tick_seconds);

        const auto selected = montage_cue(in.montage);
        const bool active_montage = selected && std::isfinite(in.montage_seconds) && in.montage_seconds >= 0.f;
        if (active_montage) {
            const bool different = !montage_ || montage_->cue != *selected || montage_->id != in.serial;
            if (different) montage_ = Track{*selected, in.serial, in.visual_tick, in.montage_seconds};
            else {
                montage_->at = in.visual_tick;
                montage_->age = in.montage_seconds;
            }
        } else if (montage_ && montage_->cue == SourceCameraCue::jett_dash) {
            montage_.reset();
        }
        if (montage_) {
            const double since_last = (std::max)(std::int64_t{0}, in.visual_tick - montage_->at) * av::sim::tick_seconds;
            const auto age = montage_->age + since_last;
            // Hush's source HUD component is not destroyed on Stop; the authored
            // normal/fast tails are 2/3 seconds. The dash follows the active
            // authoritative hand clip; the source .75 is an animation rate, not a lifetime.
            const bool alive = montage_->cue == SourceCameraCue::hush_x_equip ? since_last <= 2.
                : montage_->cue == SourceCameraCue::hush_x_fast ? since_last <= 3. : active_montage;
            if (alive) out.push(montage_->cue, cue_id(montage_->id), age,
                active_montage && *selected == montage_->cue ? (std::numeric_limits<float>::max)() : montage_->age);
            else montage_.reset();
        }

        return out;
    }

    void reset()
    {
        seen_ = false;
        previous_concussed_ = false;
        concuss_start_.reset();
        montage_.reset();
        ++generation_;
    }
    [[nodiscard]] std::uint64_t generation() const { return generation_; }

private:
    struct Track { SourceCameraCue cue; std::uint64_t id; std::int64_t at; float age; };
    static std::optional<SourceCameraCue> montage_cue(std::string_view montage)
    {
        if (montage == "hush.X.equip") return SourceCameraCue::hush_x_equip;
        if (montage == "hush.X.reequip") return SourceCameraCue::hush_x_fast;
        if (montage == "jett.E.dashN" || montage == "jett.E.dashE" ||
            montage == "jett.E.dashS" || montage == "jett.E.dashW") return SourceCameraCue::jett_dash;
        return std::nullopt;
    }
    [[nodiscard]] std::uint64_t cue_id(std::uint64_t id) const
    {
        return (generation_ << 32) ^ id;
    }
    bool seen_{}, previous_concussed_{};
    std::uint64_t epoch_{}, viewer_{}, generation_{};
    std::int64_t snapshot_tick_{};
    std::optional<std::int64_t> concuss_start_;
    std::optional<Track> montage_;
};

} // namespace aimval
