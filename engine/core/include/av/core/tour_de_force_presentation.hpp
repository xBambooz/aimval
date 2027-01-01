#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace av {

// Authored 13.09 montage section metadata, not a promise of current patch parity.
// The item has a three-second loop after the actual fast acquisition section.
inline constexpr float tour_fast_draw_section = 2.3167f;
inline constexpr float tour_fast_item_montage = 5.3167f;
inline constexpr float tour_fast_arms_blend_out = .35f;

struct TourFastEquipClock {
    float section_end{}, arms_blend_out{};
};

inline std::optional<TourFastEquipClock> source_tour_fast_equip_clock(
    std::string_view version, std::string_view arms_montage, std::string_view item_montage,
    float arms_length, float item_length, float arms_rate, float item_rate)
{
    if (version != "VALORANT_13.09" ||
        arms_montage != "FP_Deadeye_S0_X_Ultimate_Fast_Equip_Montage" ||
        item_montage != "AB_Deadeye_S0_X_Ultimate_Fast_Equip_Montage") return {};
    const auto within_frame = [](float actual,float expected) {
        // One source frame accommodates an exporter retaining or dropping the
        // final sample. Never infer a montage from a coincidentally matching length.
        return std::isfinite(actual) && std::abs(actual-expected) <= 1.f/30.f+.001f;
    };
    if (!within_frame(arms_length,tour_fast_draw_section) ||
        !(within_frame(item_length,tour_fast_item_montage) || within_frame(item_length,tour_fast_draw_section)) ||
        !std::isfinite(arms_rate) || !std::isfinite(item_rate) ||
        std::abs(arms_rate-1.f)>1e-4f || std::abs(item_rate-1.f)>1e-4f) return {};
    return TourFastEquipClock{tour_fast_draw_section,tour_fast_arms_blend_out};
}

// Keep the track's full source duration for sampling. Only the active action
// ends at the montage section boundary; shortening the track itself retimes frames.
inline float packed_equip_seconds(float track_seconds,float rate,float section_end=0.f)
{
    if (!std::isfinite(track_seconds) || !std::isfinite(rate) ||
        track_seconds<=0.f || rate<=0.f) return 0.f;
    const float end = std::isfinite(section_end) && section_end>0.f
        ? std::min(track_seconds,section_end) : track_seconds;
    return end/rate;
}

// First acquisition (including a shop purchase) materializes the weapon. Re-equips use
// the authored fast draw. Scope the tracker to one local session/round.
struct TourDeForcePresentation {
    void observe(std::string_view weapon, std::uint32_t equip_count)
    {
        if (weapon == "tourdeforce" && !seen_) {
            seen_ = true;
            initial_ = equip_count;
        }
    }

    void purchase(std::string_view weapon, std::uint32_t equip_count)
    {
        if (weapon == "tourdeforce") {
            seen_ = true;
            initial_ = equip_count;
        }
    }

    [[nodiscard]] bool initial(std::string_view weapon, std::uint32_t equip_count) const
    {
        return weapon == "tourdeforce" && initial_ && *initial_ == equip_count;
    }

private:
    std::optional<std::uint32_t> initial_;
    bool seen_{};
};

} // namespace av
