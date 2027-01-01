#pragma once

namespace aimval {

// Rig-present local drill actors only. The analytical full body remains the
// source for fallback meshes and any current local impact attachment.
enum class DrillRenderShapeMode { full, skulls, none };

[[nodiscard]] constexpr DrillRenderShapeMode drill_render_shape_mode(
    bool optimize, bool rig, bool alive, bool needs_anchor) noexcept
{
    if (!optimize || !rig || needs_anchor) return DrillRenderShapeMode::full;
    return alive ? DrillRenderShapeMode::skulls : DrillRenderShapeMode::none;
}

} // namespace aimval
