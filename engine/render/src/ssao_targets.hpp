#pragma once

#include "av/render/d3d11_renderer.hpp"

#include <DirectXMath.h>
#include <array>
#include <stdexcept>

namespace av::map_detail {

struct SsaoParams {
    std::array<float, 4> projection{};
    std::array<float, 4> extent{};
};

struct SsaoTargets {
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth_view;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    unsigned width{}, height{};

    void reset(ID3D11Device*, unsigned, unsigned) {}
    [[nodiscard]] SsaoParams parameters(const DirectX::XMFLOAT4X4&, unsigned, unsigned) const
    {
        return {};
    }
};

}
