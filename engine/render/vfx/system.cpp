#include "system.hpp"

namespace av::vfx {
struct System::Impl {};
System::System(ID3D11Device*, Descriptor, const nlohmann::json&,
               std::span<const std::byte>, TextureLookup) {}
System::~System() = default;
void System::prepare(ID3D11RenderTargetView*) {}
ID3D11RenderTargetView* System::begin_hdr(ID3D11DeviceContext*, ID3D11RenderTargetView*,
                                           ID3D11DepthStencilView*) { return nullptr; }
void System::draw(ID3D11DeviceContext*, const Frame&) {}
std::vector<Placement> System::placements(const Frame&) const { return {}; }
void System::update_materials(float, bool, float, float) {}
float System::material_strength(const std::string&) const { return 1; }
}
