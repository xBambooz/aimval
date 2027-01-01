#include "jett_world_fx.hpp"

namespace aimval {

struct JettWorldFx::Impl {};
JettWorldFx::JettWorldFx(ID3D11Device*, const std::filesystem::path&) {}
JettWorldFx::~JettWorldFx() = default;
void JettWorldFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned,
                       unsigned, const av::MapCamera&, std::int64_t, std::span<const JettCloud>,
                       const av::sim::ProjectileWorld*) {}
void JettWorldFx::reset() {}
std::size_t JettWorldFx::drawn() const noexcept { return 0; }

} // namespace aimval
