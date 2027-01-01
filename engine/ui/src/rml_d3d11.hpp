#pragma once

#include "rml_upload_policy.hpp"

#include <RmlUi/Core/RenderInterface.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <cstdint>

namespace av {

class RmlD3D11 final : public Rml::RenderInterface {
public:
    RmlD3D11(ID3D11Device*, ID3D11DeviceContext*);
    void begin(int width, int height);
    void end();
    bool update_video_texture(Rml::TextureHandle&, const std::uint8_t* bgrx, Rml::Vector2i size);

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>,
                                                Rml::Span<const int>) override;
    void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f,
                        Rml::TextureHandle) override;
    void ReleaseGeometry(Rml::CompiledGeometryHandle) override;
    Rml::TextureHandle LoadTexture(Rml::Vector2i&, const Rml::String&) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override;
    void ReleaseTexture(Rml::TextureHandle) override;
    void EnableScissorRegion(bool) override;
    void SetScissorRegion(Rml::Rectanglei) override;
    void SetTransform(const Rml::Matrix4f*) override;

private:
    bool prepare_layer();
    void bind_target(ID3D11RenderTargetView*);

    ID3D11Device* device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context_;
    Microsoft::WRL::ComPtr<ID3DDeviceContextState> ui_state_, prior_state_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    ui::ExactUploadCache<80> constants_cache_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> white_;
    // The UI draws into a multisampled layer, then goes over the scene once. This smooths every rounded edge.
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_, layer_target_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> layer_, resolved_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resolved_view_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> cover_shader_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> layer_shader_;
    DXGI_FORMAT layer_format_{};
    int layer_width_{}, layer_height_{};
    bool layer_used_{};
    Rml::Matrix4f transform_ = Rml::Matrix4f::Identity();
    D3D11_RECT scissor_{};
    bool clip_{};
    int width_{}, height_{};
};

}
