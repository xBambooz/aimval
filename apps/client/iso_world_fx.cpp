#include "iso_world_fx.hpp"

namespace aimval {

struct IsoWorldFx::Impl {};
IsoWorldFx::IsoWorldFx(ID3D11Device*, const std::filesystem::path&) {}
IsoWorldFx::~IsoWorldFx() = default;
void IsoWorldFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned,
                      unsigned, const av::MapCamera&, std::int64_t, std::span<const IsoActor>,
                      std::span<const av::sim::IsoOrb>) {}
void IsoWorldFx::reset() {}
std::size_t IsoWorldFx::drawn() const noexcept { return 0; }

} // namespace aimval
