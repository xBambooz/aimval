#include "hush_world_fx.hpp"

namespace aimval {

struct HushWorldFx::Impl {};
HushWorldFx::HushWorldFx(ID3D11Device*, const std::filesystem::path&) {}
HushWorldFx::~HushWorldFx() = default;
void HushWorldFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned,
                       unsigned, const av::MapCamera&, std::int64_t,
                       std::span<const av::sim::HushWorld>, std::span<const HushBody>,
                       const av::sim::ProjectileWorld*) {}
void HushWorldFx::reset() {}
std::size_t HushWorldFx::drawn() const noexcept { return 0; }

} // namespace aimval
