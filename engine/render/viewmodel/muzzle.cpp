#include "muzzle.hpp"

namespace av {
struct MuzzleFlash::Impl {};
MuzzleFlash::~MuzzleFlash() = default;
std::unique_ptr<MuzzleFlash> MuzzleFlash::load(ID3D11Device*, const std::filesystem::path&,
                                             std::string_view, const vfx::TextureLookup&, bool)
{
    return nullptr;
}
void MuzzleFlash::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                       unsigned, unsigned, const ViewmodelInput&, const glm::mat4&, glm::vec3) {}
}
