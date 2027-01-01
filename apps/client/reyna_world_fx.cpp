#include "reyna_world_fx.hpp"

namespace aimval {

struct ReynaWorldFx::Impl {};
ReynaWorldFx::ReynaWorldFx(ID3D11Device*, const std::filesystem::path&) {}
ReynaWorldFx::~ReynaWorldFx() = default;
void ReynaWorldFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned,
                        unsigned, const av::MapCamera&, std::int64_t, std::int64_t,
                        std::span<const ReynaWorld>) {}
void ReynaWorldFx::reset() {}
std::size_t ReynaWorldFx::drawn() const noexcept { return 0; }
bool ReynaWorldFx::loaded() const noexcept { return false; }
bool ReynaWorldFx::owns_devour_beam() const noexcept { return false; }

} // namespace aimval
