#pragma once

#include <filesystem>

namespace aimval {

// Dev aid: renders the ported scene smoke VFX offscreen at the Omen phase ages and saves one
// PNG per age. No window and no OS input. Used by tools/render/capture-smoke-vfx.ps1.
void run_smoke_vfx_capture(const std::filesystem::path& out, const std::filesystem::path& root);

} // namespace aimval
