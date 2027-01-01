#include "smoke_draw.hpp"

namespace aimval {
struct SmokeDraw::Impl {};
SmokeDraw::SmokeDraw(ID3D11Device*, const std::filesystem::path&) {}
SmokeDraw::~SmokeDraw() = default;
bool SmokeDraw::available(int) const { return false; }
bool SmokeDraw::available(int, bool) const { return false; }
void SmokeDraw::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                     unsigned, unsigned, const av::MapCamera&, const std::vector<CloudburstVisual>&) {}
void SmokeDraw::draw_contacts(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                              unsigned, unsigned, const av::MapCamera&,
                              std::span<const CloudburstVisual>) {}
void SmokeDraw::clear() {}
}
