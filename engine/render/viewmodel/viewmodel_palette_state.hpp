#pragma once

namespace av::vm {

// A single constant buffer is shared by all meshes in a viewmodel draw.
// A rig palette is valid only until another palette (including the spare
// magazine override or a prop) replaces it. Reset for every draw.
enum class MeshPaletteKind { none, arms, custom_arms, gun, spare_magazine };

class MeshPaletteState {
public:
    constexpr bool needs_upload(MeshPaletteKind kind) noexcept
    {
        if (kind == current_ && kind != MeshPaletteKind::none) return false;
        current_ = kind;
        return true;
    }

    constexpr void invalidate() noexcept { current_ = MeshPaletteKind::none; }

private:
    MeshPaletteKind current_{MeshPaletteKind::none};
};

} // namespace av::vm
