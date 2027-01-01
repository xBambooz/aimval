#pragma once

#include "av/render/static_map.hpp"

#include <d3d11.h>

#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace aimval {

struct CloudburstVisual;

// Renders scene smokes from the openVaim smoke packs in `<pack root>/effects/smokes`.
// Omen ships both ally and enemy variants; a missing agent keeps the caller's stand-in.
class SmokeDraw {
public:
    SmokeDraw(ID3D11Device*, const std::filesystem::path& pack_root);
    ~SmokeDraw();

    SmokeDraw(const SmokeDraw&) = delete;
    SmokeDraw& operator=(const SmokeDraw&) = delete;

    [[nodiscard]] bool available(int agent) const;
    [[nodiscard]] bool available(int agent, bool enemy) const;

    // `clouds` is the shared scene smoke list; tint 1..4 is the smoke agent + 1, and a scene
    // smoke draws the enemy variant. Draws through the map depth buffer.
    void draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
              unsigned width, unsigned height, const av::MapCamera&,
              const std::vector<CloudburstVisual>& clouds);
    void draw_contacts(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                       unsigned width, unsigned height, const av::MapCamera&,
                       std::span<const CloudburstVisual> clouds);
    void clear();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aimval
