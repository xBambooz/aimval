#include "av/render/scene_target.hpp"

#include "shader_bytecode.hpp"
#include <climits>
#include <stdexcept>

namespace av
{
using Microsoft::WRL::ComPtr;
namespace
{
void require(HRESULT hr)
{
    if (FAILED(hr))
        throw std::runtime_error("Scene target D3D11 operation failed");
}

D3D11_TEXTURE2D_DESC target_desc(ID3D11RenderTargetView *target, ComPtr<ID3D11Resource> &resource)
{
    target->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    require(resource.As(&texture));
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc;
}
} // namespace

unsigned target_samples(ID3D11RenderTargetView *target)
{
    ComPtr<ID3D11Resource> resource;
    return target_desc(target, resource).SampleDesc.Count;
}

void target_extent(ID3D11RenderTargetView *target, unsigned &width, unsigned &height)
{
    ComPtr<ID3D11Resource> resource;
    const auto desc = target_desc(target, resource);
    width = desc.Width;
    height = desc.Height;
}

void set_texture_filter(ID3D11Device *device, ComPtr<ID3D11SamplerState> &state, unsigned value)
{
    D3D11_SAMPLER_DESC desc{};
    state->GetDesc(&desc);
    desc.Filter = value > 1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.MaxAnisotropy = valid_anisotropy(value) ? value : 1;
    ComPtr<ID3D11SamplerState> next;
    require(device->CreateSamplerState(&desc, &next));
    state = next;
}

void SceneTarget::reset(ID3D11Device *device, unsigned w, unsigned h, unsigned samples, bool fxaa)
{
    if (samples != 1 && samples != 2 && samples != 4 && samples != 8)
        samples = 1;
    if (device_.Get() != device)
    {
        *this = SceneTarget{};
        device_ = device;
    }
    fxaa_ = fxaa;
    // Cache the requested count too, since unsupported modes fall back to one sample.
    if (requested_samples_ == samples)
        samples = samples_;
    else
    {
        requested_samples_ = samples;
        for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT,
                            DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT})
        {
            UINT levels{};
            if (FAILED(device->CheckMultisampleQualityLevels(format, samples, &levels)) || !levels)
            {
                samples = 1;
                break;
            }
        }
    }
    if (width_ == w && height_ == h && samples_ == samples && post_constants_ && view_)
        return;
    width_ = w;
    height_ = h;
    samples_ = samples;
    target_.Reset();
    color_.Reset();
    resolved_.Reset();
    view_.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = samples;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | (samples == 1 ? D3D11_BIND_SHADER_RESOURCE : 0);
    require(device->CreateTexture2D(&desc, nullptr, &color_));
    require(device->CreateRenderTargetView(color_.Get(), nullptr, &target_));
    if (samples > 1)
    {
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        require(device->CreateTexture2D(&desc, nullptr, &resolved_));
    }
    require(device->CreateShaderResourceView(resolved_ ? resolved_.Get() : color_.Get(), nullptr,
                                             &view_));
    if (!post_constants_)
    {
        static ShaderBytecode bytecode = ShaderBytecode::from_library("scene_target");
        const auto vs_code = bytecode.get("vs", "vs_5_0");
        require(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr,
                                           &vs_));
        const auto ps_code = bytecode.get("ps", "ps_5_0");
        require(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr,
                                          &ps_));
        D3D11_SAMPLER_DESC sampling{};
        sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampling.MaxLOD = D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&sampling, &sampler_));
        D3D11_BUFFER_DESC post{};
        post.ByteWidth = 4 * sizeof(float);
        post.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        require(device->CreateBuffer(&post, nullptr, &post_constants_));
    }
}

void SceneTarget::finish(ID3D11DeviceContext *context, ID3D11RenderTargetView *output, float fade)
{
    context->OMSetRenderTargets(0, nullptr, nullptr);
    ComPtr<ID3D11Resource> resource;
    const auto desc = target_desc(output, resource);
    unsigned output_width = desc.Width, output_height = desc.Height;
    if (!output_width || !output_height)
    {
        output_width = width_;
        output_height = height_;
    }
    // A 3D render scale below or above 1 leaves the scene size different from
    // the back buffer, so the copy is only valid when both match.
    const bool same_size = output_width == width_ && output_height == height_;
    const bool passthrough = !fxaa_ && fade == 0 && same_size;
    const bool direct = passthrough && resolved_ && desc.SampleDesc.Count == 1 &&
                        desc.MipLevels == 1 && desc.ArraySize == 1 &&
                        (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                         desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS);
    if (resolved_)
        context->ResolveSubresource(direct ? resource.Get() : resolved_.Get(), 0, color_.Get(), 0,
                                    DXGI_FORMAT_R8G8B8A8_UNORM);
    if (passthrough)
    {
        if (!direct)
            context->CopyResource(resource.Get(), resolved_ ? resolved_.Get() : color_.Get());
    }
    else
    {
        context->OMSetRenderTargets(1, &output, nullptr);
        const D3D11_VIEWPORT viewport{0, 0, float(output_width), float(output_height), 0, 1};
        context->RSSetViewports(1, &viewport);
        context->RSSetState(nullptr);
        context->OMSetDepthStencilState(nullptr, 0);
        context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs_.Get(), nullptr, 0);
        context->PSSetShader(ps_.Get(), nullptr, 0);
        const float post[]{fxaa_ ? 1.f : 0.f, fade, 0, 0};
        context->UpdateSubresource(post_constants_.Get(), 0, nullptr, post, 0, 0);
        context->PSSetConstantBuffers(0, 1, post_constants_.GetAddressOf());
        context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        context->PSSetShaderResources(0, 1, view_.GetAddressOf());
        context->Draw(3, 0);
        ID3D11ShaderResourceView *none{};
        context->PSSetShaderResources(0, 1, &none);
    }
    context->OMSetRenderTargets(1, &output, nullptr);
}
} // namespace av
