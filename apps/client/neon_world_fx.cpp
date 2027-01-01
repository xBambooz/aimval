#include "neon_world_fx.hpp"

namespace aimval {

struct NeonWorldFx::Impl {};
NeonWorldFx::NeonWorldFx(ID3D11Device*, const std::filesystem::path&) {}
NeonWorldFx::~NeonWorldFx() = default;
std::span<const std::string_view> NeonWorldFx::bone_names() noexcept { return {}; }
void NeonWorldFx::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*, unsigned,
                       unsigned, const av::MapCamera&, std::int64_t, std::span<const NeonWorld>,
                       const ObserveCue&) {}
void NeonWorldFx::reset() {}
std::size_t NeonWorldFx::drawn() const noexcept { return 0; }

} // namespace aimval
