#pragma once
#include <d3d11.h>
#include <wrl/client.h>

namespace av::vfx::features {
// Opt-in single-sample D24 snapshot. No allocations or copies when not requested.
// The caller must unbind the source DSV and all conflicting SRVs before capture,
// keep this object on one device, and bind the original DSV again for hard testing.
// Never reuse a previous frame's view after a false return.
class DepthSnapshot {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view_;
    UINT width_{}, height_{};
    bool ready_{};
public:
    ID3D11ShaderResourceView* view() const { return ready_ ? view_.Get() : nullptr; }
    bool capture(ID3D11Device* device, ID3D11DeviceContext* context,
                 ID3D11DepthStencilView* source, bool requested) {
        ready_ = false;
        if (!requested || !device || !context || !source) return false;
        D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
        source->GetDesc(&ds);
        if (ds.Format != DXGI_FORMAT_D24_UNORM_S8_UINT ||
            ds.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D || ds.Texture2D.MipSlice != 0)
            return false;
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        source->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> input;
        if (FAILED(resource.As(&input))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        input->GetDesc(&desc);
        if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1 ||
            (desc.Format != DXGI_FORMAT_D24_UNORM_S8_UINT &&
             desc.Format != DXGI_FORMAT_R24G8_TYPELESS)) return false;
        if (!view_ || width_ != desc.Width || height_ != desc.Height) {
            D3D11_TEXTURE2D_DESC copy{};
            copy.Width = desc.Width; copy.Height = desc.Height;
            copy.MipLevels = copy.ArraySize = copy.SampleDesc.Count = 1;
            copy.Format = DXGI_FORMAT_R24G8_TYPELESS;
            copy.Usage = D3D11_USAGE_DEFAULT;
            copy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> new_texture;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> new_view;
            if (FAILED(device->CreateTexture2D(&copy, nullptr, &new_texture))) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv.Texture2D.MipLevels = 1;
            if (FAILED(device->CreateShaderResourceView(new_texture.Get(), &srv, &new_view)))
                return false;
            texture_ = new_texture;
            view_ = new_view;
            width_ = desc.Width; height_ = desc.Height;
        }
        // Both textures belong to the R24G8 typeless family; no MSAA resolve.
        context->CopyResource(texture_.Get(), input.Get());
        ready_ = true;
        return true;
    }
};
}
