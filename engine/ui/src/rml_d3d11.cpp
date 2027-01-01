#include "rml_d3d11.hpp"

#include "av/assets/image.hpp"
#include "av/core/log.hpp"

#include <RmlUi/Core.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <stdexcept>

namespace av {
namespace {

using Microsoft::WRL::ComPtr;

constexpr char shader[] = R"(
cbuffer Draw : register(b0) {
    column_major float4x4 transform;
    float2 translation;
    float2 scale;
};
struct Vertex {
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
};
Vertex vs(float2 position : POSITION, float4 color : COLOR0, float2 uv : TEXCOORD0) {
    Vertex result;
    float4 p = mul(transform, float4(position + translation, 0, 1));
    result.position = float4(p.xy * scale + float2(-p.w, p.w), 0, p.w);
    result.color = color;
    result.uv = uv;
    return result;
}
Texture2D image : register(t0);
SamplerState image_sampler : register(s0);
float4 ps(Vertex input) : SV_Target {
    return input.color * image.Sample(image_sampler, input.uv);
}
float4 cover(uint index : SV_VertexID) : SV_Position {
    return float4(float2((index << 1) & 2, index & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 layer(float4 position : SV_Position) : SV_Target {
    return image.Load(int3(position.xy, 0));
}
)";

struct Geometry {
    ComPtr<ID3D11Buffer> vertices, indices;
    UINT count{};
    DXGI_FORMAT index_format{DXGI_FORMAT_R32_UINT};
};

void require(HRESULT result)
{
    if (FAILED(result)) {
        throw std::runtime_error("Could not initialize the RmlUi D3D11 pipeline");
    }
}

ComPtr<ID3DBlob> compile(const char* entry, const char* profile)
{
    ComPtr<ID3DBlob> code, errors;
    const auto result = D3DCompile(shader, sizeof(shader) - 1, "RmlUi", nullptr, nullptr,
                                   entry, profile, 0, 0, &code, &errors);
    if (errors) {
        log(LogLevel::warning, static_cast<const char*>(errors->GetBufferPointer()));
    }
    require(result);
    return code;
}

}

RmlD3D11::RmlD3D11(ID3D11Device* device, ID3D11DeviceContext* gpu) : device_(device)
{
    ComPtr<ID3D11Device1> device1;
    require(device->QueryInterface(IID_PPV_ARGS(&device1)));
    require(gpu->QueryInterface(IID_PPV_ARGS(&context_)));
    const auto level = device->GetFeatureLevel();
    require(device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
                                              __uuidof(ID3D11Device), nullptr, &ui_state_));

    const auto vs = compile("vs", "vs_4_0");
    const auto ps = compile("ps", "ps_4_0");
    require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(),
                                        nullptr, &vertex_shader_));
    require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(),
                                       nullptr, &pixel_shader_));
    const auto cover = compile("cover", "vs_4_0");
    const auto layer = compile("layer", "ps_4_0");
    require(device->CreateVertexShader(cover->GetBufferPointer(), cover->GetBufferSize(),
                                        nullptr, &cover_shader_));
    require(device->CreatePixelShader(layer->GetBufferPointer(), layer->GetBufferSize(),
                                       nullptr, &layer_shader_));
    constexpr D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Rml::Vertex, position)},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Rml::Vertex, colour)},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Rml::Vertex, tex_coord)},
    };
    require(device->CreateInputLayout(elements, UINT(std::size(elements)),
                                       vs->GetBufferPointer(), vs->GetBufferSize(), &layout_));

    const D3D11_BUFFER_DESC draw{80, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    require(device->CreateBuffer(&draw, nullptr, &constants_));

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    raster.MultisampleEnable = TRUE;
    require(device->CreateRasterizerState(&raster, &raster_));

    D3D11_BLEND_DESC blend{};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require(device->CreateBlendState(&blend, &blend_));

    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthFunc = D3D11_COMPARISON_ALWAYS;
    require(device->CreateDepthStencilState(&depth, &depth_));

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&sampler, &sampler_));

    static constexpr Rml::byte white[] = {255, 255, 255, 255};
    white_.Attach(reinterpret_cast<ID3D11ShaderResourceView*>(
        GenerateTexture({white, std::size(white)}, {1, 1})));
    require(white_ ? S_OK : E_FAIL);
}

void RmlD3D11::begin(int width, int height)
{
    target_.Reset();
    context_->OMGetRenderTargets(1, &target_, nullptr);
    context_->SwapDeviceContextState(ui_state_.Get(), &prior_state_);
    width_ = width;
    height_ = height;
    layer_used_ = false;
    constants_cache_.invalidate();
    bind_target(target_.Get());
    context_->RSSetState(raster_.Get());
    context_->OMSetBlendState(blend_.Get(), nullptr, UINT_MAX);
    context_->OMSetDepthStencilState(depth_.Get(), 0);
    context_->IASetInputLayout(layout_.Get());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    context_->PSSetShader(pixel_shader_.Get(), nullptr, 0);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    EnableScissorRegion(false);
    SetTransform(nullptr);
}

void RmlD3D11::bind_target(ID3D11RenderTargetView* target)
{
    context_->OMSetRenderTargets(1, &target, nullptr);
    const D3D11_VIEWPORT viewport{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &viewport);
}

bool RmlD3D11::prepare_layer()
{
    if (!target_) return false;
    D3D11_RENDER_TARGET_VIEW_DESC view{};
    target_->GetDesc(&view);
    if (view.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D) return false;
    if (view.Format != layer_format_ || width_ != layer_width_ || height_ != layer_height_) {
        layer_target_.Reset();
        layer_.Reset();
        resolved_view_.Reset();
        resolved_.Reset();
        layer_format_ = view.Format;
        layer_width_ = width_;
        layer_height_ = height_;
        D3D11_TEXTURE2D_DESC desc{UINT(width_), UINT(height_), 1, 1, view.Format, {1, 0},
                                  D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE};
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &resolved_)) ||
            FAILED(device_->CreateShaderResourceView(resolved_.Get(), nullptr, &resolved_view_))) return false;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        // Eight samples at 4K would take over 250 MB.
        for (UINT samples = width_ * height_ > 2560 * 1440 ? 4 : 8; samples > 1; samples /= 2) {
            UINT quality{};
            if (FAILED(device_->CheckMultisampleQualityLevels(view.Format, samples, &quality)) || !quality) continue;
            desc.SampleDesc = {samples, 0};
            if (SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &layer_)) &&
                SUCCEEDED(device_->CreateRenderTargetView(layer_.Get(), nullptr, &layer_target_))) break;
            layer_.Reset();
        }
    }
    return layer_target_ && resolved_view_;
}

void RmlD3D11::end()
{
    ID3D11ShaderResourceView* empty{};
    if (layer_used_) {
        context_->PSSetShaderResources(0, 1, &empty);
        context_->ResolveSubresource(resolved_.Get(), 0, layer_.Get(), 0, layer_format_);
        bind_target(target_.Get());
        EnableScissorRegion(false);
        context_->IASetInputLayout(nullptr);
        context_->VSSetShader(cover_shader_.Get(), nullptr, 0);
        context_->PSSetShader(layer_shader_.Get(), nullptr, 0);
        context_->PSSetShaderResources(0, 1, resolved_view_.GetAddressOf());
        context_->Draw(3, 0);
    }
    target_.Reset();
    context_->PSSetShaderResources(0, 1, &empty);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->SwapDeviceContextState(prior_state_.Get(), nullptr);
    prior_state_.Reset();
}

Rml::CompiledGeometryHandle RmlD3D11::CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                    Rml::Span<const int> indices)
{
    if (vertices.empty() || indices.empty() ||
        vertices.size() > UINT_MAX / sizeof(Rml::Vertex) ||
        indices.size() > UINT_MAX / sizeof(int)) {
        return 0;
    }
    auto geometry = std::make_unique<Geometry>();
    const D3D11_BUFFER_DESC vb{UINT(vertices.size() * sizeof(Rml::Vertex)),
                               D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER};
    // RmlUi supplies int indices; most individual UI meshes fit in 16 bits.
    // Triangle-list topology makes even index 65535 valid (no strip restart).
    std::vector<std::uint16_t> compact;
    const bool use16 = ui::compact_indices({indices.data(), indices.size()}, compact);
    geometry->index_format = use16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
    const D3D11_BUFFER_DESC ib{UINT(indices.size() * (use16 ? sizeof(std::uint16_t) : sizeof(int))),
                               D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER};
    const D3D11_SUBRESOURCE_DATA vertex_data{vertices.data()};
    const D3D11_SUBRESOURCE_DATA index_data{use16 ? static_cast<const void*>(compact.data())
                                                 : static_cast<const void*>(indices.data())};
    if (FAILED(device_->CreateBuffer(&vb, &vertex_data, &geometry->vertices)) ||
        FAILED(device_->CreateBuffer(&ib, &index_data, &geometry->indices))) {
        return 0;
    }
    geometry->count = UINT(indices.size());
    return reinterpret_cast<Rml::CompiledGeometryHandle>(geometry.release());
}

void RmlD3D11::RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation,
                              Rml::TextureHandle texture)
{
    auto* geometry = reinterpret_cast<Geometry*>(handle);
    if (!geometry) {
        return;
    }
    if (!layer_used_ && prepare_layer()) {
        constexpr float clear[4]{};
        layer_used_ = true;
        bind_target(layer_target_.Get());
        context_->ClearRenderTargetView(layer_target_.Get(), clear);
    }
    const struct {
        Rml::Matrix4f transform;
        Rml::Vector2f translation, scale;
    } draw{transform_, translation, {2.0f / width_, -2.0f / height_}};
    const UINT stride = sizeof(Rml::Vertex), offset = 0;
    auto* srv = texture ? reinterpret_cast<ID3D11ShaderResourceView*>(texture) : white_.Get();
    if (constants_cache_.needs_upload(draw))
        context_->UpdateSubresource(constants_.Get(), 0, nullptr, &draw, 0, 0);
    context_->IASetVertexBuffers(0, 1, geometry->vertices.GetAddressOf(), &stride, &offset);
    context_->IASetIndexBuffer(geometry->indices.Get(), geometry->index_format, 0);
    context_->PSSetShaderResources(0, 1, &srv);
    context_->DrawIndexed(geometry->count, 0, 0);
}

void RmlD3D11::ReleaseGeometry(Rml::CompiledGeometryHandle handle)
{
    delete reinterpret_cast<Geometry*>(handle);
}

Rml::TextureHandle RmlD3D11::LoadTexture(Rml::Vector2i& dimensions, const Rml::String& name)
{
    Rml::String bytes;
    if (!Rml::GetFileInterface()->LoadFile(name, bytes)) {
        return 0;
    }
    try {
        auto image = assets::decode_image(std::as_bytes(std::span(bytes)), name,
                                          assets::ImageUsage::color);
        auto& mip = image.mips.at(0);
        for (size_t index = 0; index < mip.bytes.size(); index += 4) {
            const auto alpha = mip.bytes[index + 3];
            for (size_t component = 0; component < 3; ++component) {
                auto& channel = mip.bytes[index + component];
                channel = Rml::byte((unsigned(channel) * alpha + 127) / 255);
            }
        }
        dimensions = {int(mip.width), int(mip.height)};
        if (mip.width == 1 && mip.height == 1) return GenerateTexture(mip.bytes, dimensions);

        // File-backed art can be shown at several scales. Downsample premultiplied pixels.
        const D3D11_TEXTURE2D_DESC desc{mip.width, mip.height, 0, 1,
            DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
            D3D11_RESOURCE_MISC_GENERATE_MIPS};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture)) ||
            FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view))) {
            return GenerateTexture(mip.bytes, dimensions);
        }
        context_->UpdateSubresource(texture.Get(), 0, nullptr, mip.bytes.data(), mip.width * 4, 0);
        context_->GenerateMips(view.Get());
        return reinterpret_cast<Rml::TextureHandle>(view.Detach());
    } catch (const std::exception& error) {
        log(LogLevel::warning, error.what());
        return 0;
    }
}

Rml::TextureHandle RmlD3D11::GenerateTexture(Rml::Span<const Rml::byte> bytes, Rml::Vector2i size)
{
    constexpr int limit = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (size.x < 1 || size.y < 1 || size.x > limit || size.y > limit ||
        bytes.size() != size_t(size.x) * size.y * 4) {
        return 0;
    }
    const D3D11_TEXTURE2D_DESC desc{UINT(size.x), UINT(size.y), 1, 1,
        DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
    const D3D11_SUBRESOURCE_DATA data{bytes.data(), UINT(size.x) * 4};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(device_->CreateTexture2D(&desc, &data, &texture)) ||
        FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view))) {
        return 0;
    }
    return reinterpret_cast<Rml::TextureHandle>(view.Detach());
}

void RmlD3D11::ReleaseTexture(Rml::TextureHandle handle)
{
    if (handle) {
        reinterpret_cast<ID3D11ShaderResourceView*>(handle)->Release();
    }
}

bool RmlD3D11::update_video_texture(Rml::TextureHandle& handle, const std::uint8_t* bgrx, Rml::Vector2i size)
{
    if (!handle) {
        const D3D11_TEXTURE2D_DESC desc{UINT(size.x), UINT(size.y), 1, 1,
            DXGI_FORMAT_B8G8R8X8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE};
        const D3D11_SUBRESOURCE_DATA data{bgrx, UINT(size.x) * 4};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device_->CreateTexture2D(&desc, &data, &texture)) ||
            FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view))) return false;
        handle = reinterpret_cast<Rml::TextureHandle>(view.Detach());
    } else {
        ComPtr<ID3D11Resource> texture;
        reinterpret_cast<ID3D11ShaderResourceView*>(handle)->GetResource(&texture);
        context_->UpdateSubresource(texture.Get(), 0, nullptr, bgrx, UINT(size.x) * 4, 0);
    }
    return true;
}

void RmlD3D11::EnableScissorRegion(bool enable)
{
    clip_ = enable;
    const D3D11_RECT full{0, 0, width_, height_};
    context_->RSSetScissorRects(1, clip_ ? &scissor_ : &full);
}

void RmlD3D11::SetScissorRegion(Rml::Rectanglei rectangle)
{
    const int left = std::clamp(rectangle.Left(), 0, width_);
    const int top = std::clamp(rectangle.Top(), 0, height_);
    const int right = std::clamp(rectangle.Right(), left, width_);
    const int bottom = std::clamp(rectangle.Bottom(), top, height_);
    scissor_ = {left, top, right, bottom};
    if (clip_) {
        context_->RSSetScissorRects(1, &scissor_);
    }
}

void RmlD3D11::SetTransform(const Rml::Matrix4f* transform)
{
    transform_ = transform ? *transform : Rml::Matrix4f::Identity();
}

}
