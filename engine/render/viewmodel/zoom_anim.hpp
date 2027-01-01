#pragma once

#include <engine/render/viewmodel/rig.hpp>

#include <cstddef>
#include <string_view>

namespace av::vm {

// Fire clips the game cooks as full poses (no AdditiveAnimType). Every other gun fire clip is
// AAT_RotationOffsetMeshSpace over its idle pose, so while aimed it plays on top of the aimed pose.
inline bool full_pose_fire(std::string_view source)
{
    return source == "FP_Core_Doublesniper_S0_Fire" || source == "FP_Deadeye_S0_X_Ultimate_Fire";
}

// BlendOut.BlendTime of the game's zoom montages. An unset BlendOut is the engine default, .25.
inline float zoom_blend_out(std::string_view source)
{
    if (source == "FP_Deadeye_S0_Q_DestabilizePistol_ADS_In") return 0.f;
    if (source == "FP_Deadeye_S0_X_Ultimate_ADS_in") return .015f;
    if (source == "FP_Core_HMG_S0_ZoomIn") return .1f;
    return .25f;
}

// The game starts its zoom-in or zoom-out montage when the zoom state flips, at rate 1.
struct ZoomTransition {
    bool zoomed{};
    float started{-1.f};
    float last_ads{-1.f};
    float last_seconds{};

    void update(float ads, float seconds)
    {
        if (last_ads < 0.f || seconds < last_seconds) {
            zoomed = ads > 0.f;
            started = -1.f;
        } else if ((ads > last_ads && !zoomed) || (ads < last_ads && zoomed)) {
            zoomed = !zoomed;
            started = seconds;
        }
        last_ads = ads;
        last_seconds = seconds;
    }
};

// Plays an additive fire clip (held as the full pose it makes over idle) on another base pose.
inline void add_fire_delta(Pose& base, const Pose& idle, const Pose& fire)
{
    for (std::size_t i = 0; i < base.size(); ++i) {
        base[i].position += fire[i].position - idle[i].position;
        base[i].rotation *= glm::conjugate(idle[i].rotation) * fire[i].rotation;
    }
}

}
