#include "skin_fx.hpp"

namespace av::vm {
struct SkinFx::Impl {};
SkinFx::~SkinFx() = default;
std::unique_ptr<SkinFx> SkinFx::create(ID3D11Device*, const assets::Pack&,
                                       const std::filesystem::path&, std::string_view,
                                       const nlohmann::json&, std::span<const std::byte>,
                                       const Rig&, const Rig&)
{
    return nullptr;
}
void SkinFx::draw(ID3D11DeviceContext*, const glm::mat4&, const glm::mat4&,
                  std::span<const glm::mat4>, std::span<const glm::mat4>, const SkinFxFrame&) {}
}
