#include "raze_world_fx.hpp"

namespace aimval {

struct RazeWorldFx::Impl {};
RazeWorldFx::RazeWorldFx(ID3D11Device*, const std::filesystem::path&) {}
RazeWorldFx::~RazeWorldFx() = default;
void RazeWorldFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                       unsigned, unsigned, const av::MapCamera&, std::int64_t, std::int64_t,
                       std::span<const RazeWorld>) {}
void RazeWorldFx::reset() {}
std::size_t RazeWorldFx::drawn() const noexcept { return 0; }
bool RazeWorldFx::loaded() const noexcept { return false; }

} // namespace aimval
