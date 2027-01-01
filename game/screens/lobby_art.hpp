#pragma once

#include "av/sim/drill_history.hpp"
#include "av/sim/lobby_data.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

// Returns %APPDATA%/AimVal/lobby-cache (or AIMVAL_LOBBY_CACHE override for isolated tests).
[[nodiscard]] std::filesystem::path lobby_cache_dir();

// Recolors a transparent map plan with the Lab's floor, site and door palette.
[[nodiscard]] std::string ensure_loading_minimap_png(
    std::string_view png, const struct Theme& theme, int turns = 0);
[[nodiscard]] std::string ensure_loading_map_fallback_png(const std::filesystem::path& data,
    std::string_view map, const struct Theme& theme);

// Renders the flat drill plan (desaturated minimap or arena blocks, patrol lines, bot dots, player chevron).
// Returns virtual RmlUi path under "lobby-cache/...".
[[nodiscard]] std::string ensure_drill_plan_png(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& data_root,
    const av::sim::DrillPlan& plan,
    std::string_view code,
    bool whole_map, const struct Theme& theme, bool loading_preview = false);

// Renders the last-N runs polyline chart to PNG (520x320 @ 2x -> 1040x640).
[[nodiscard]] std::string ensure_stats_chart_png(
    const std::filesystem::path& cache_dir,
    std::string_view code,
    const std::vector<av::sim::DrillHistory::RunSummary>& runs,
    bool timed,
    double best_value);

// Renders left-sidebar banner art (480x168) with left dark fade, bottom diagonal cut and accent underline.
[[nodiscard]] std::string ensure_banner_png(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& data_root,
    std::string_view map_id);

// Renders a 72x72 map icon (minimap alpha tint or drawn diamond/bars/bolt/swords/target/plus/list).
[[nodiscard]] std::string ensure_map_icon_png(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& data_root,
    std::string_view map_id,
    bool red_tint = false);

// Renders one slanted map-picker strip backdrop (480x64) clipped on the right along the picker slant.
[[nodiscard]] std::string ensure_picker_strip_png(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& data_root,
    std::string_view map_id,
    int row_index,
    int total_rows,
    bool active);

// Upstream agent table entry for a map (empty when the map has no figure).
[[nodiscard]] std::string picker_agent_name(std::string_view map_id);

// Cache file name for a picker scene. The input hash covers the layout revision
// and the source map and agent art so stale composites are rebuilt.
[[nodiscard]] std::string picker_scene_cache_name(std::string_view map_id, std::uint64_t input_hash);

// Renders the full-stage picker scene backdrop (1660x1020): map cover + agent portrait + bottom gradient.
[[nodiscard]] std::string ensure_picker_scene_png(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& data_root,
    std::string_view map_id);

// Renders the 240x1016 diagonal red slash overlay separating the slanted picker from the scene.
[[nodiscard]] std::string ensure_picker_slash_png(const std::filesystem::path& cache_dir);

// Renders the 480x58 slanted header strip for "Pick a map".
[[nodiscard]] std::string ensure_picker_head_png(const std::filesystem::path& cache_dir);

// Renders crisp 32x32 UI tool icons (full, fav, stats, rename, search, close, go, chev-down, chev-up).
void set_tool_icon_theme(std::string_view accent, std::string_view text);

[[nodiscard]] std::string ensure_tool_icon_png(
    const std::filesystem::path& cache_dir,
    std::string_view name,
    bool active = false);

// Crops any WIC readable image to its centred square and saves it as a 128x128 PNG.
[[nodiscard]] bool crop_square_avatar_png(
    const std::filesystem::path& source,
    const std::filesystem::path& destination,
    int size = 128);

// Center-crops a local or cached Discord avatar for the profile card and stores it in
// the lobby cache. When source is missing, draws a muted silhouette on a dark tile.
[[nodiscard]] std::string ensure_account_avatar_png(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& source,
    std::string_view key);

} // namespace aimval
