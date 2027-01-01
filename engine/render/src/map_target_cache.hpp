#pragma once

namespace av::map_detail {

// Match a complete allocation, not just its dimensions. D3D11 can fail
// midway through creating the texture and its dependent views.
struct MapTargetCacheState {
    unsigned width{}, height{}, samples{};
    bool complete{};
    bool depth{}, dsv{}, read_only_dsv{}, depth_view{};
    bool color{}, rtv{}, resolved{}, color_view{};
};

[[nodiscard]] constexpr bool map_target_cache_matches(
    MapTargetCacheState state, unsigned width, unsigned height, unsigned samples,
    bool intermediate, bool sampled_depth) noexcept
{
    return state.complete && state.width == width && state.height == height &&
        state.samples == samples && state.depth && state.dsv &&
        state.read_only_dsv == sampled_depth && state.depth_view == sampled_depth &&
        state.color == intermediate && state.rtv == intermediate &&
        state.color_view == intermediate &&
        state.resolved == (intermediate && samples > 1);
}

} // namespace av::map_detail
