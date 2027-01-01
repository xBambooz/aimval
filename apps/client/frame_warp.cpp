#include "frame_warp.hpp"

#include "av/core/log.hpp"

#include <DirectXMath.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_params.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <numbers>

namespace aimval {
namespace {

using namespace DirectX;
using Microsoft::WRL::ComPtr;

XMFLOAT4X4 view_matrix(const av::MapCamera& camera)
{
    const auto forward = av::map_forward(camera.yaw, camera.pitch);
    XMFLOAT4X4 matrix;
    XMStoreFloat4x4(&matrix,
        XMMatrixLookToRH(XMVectorSet(camera.eye[0], camera.eye[1], camera.eye[2], 1),
                         XMVectorSet(forward[0], forward[1], forward[2], 0),
                         XMVectorSet(0, 1, 0, 0)) * XMMatrixRotationZ(camera.roll));
    return matrix;
}

}

bool FrameWarp::fail(std::string message)
{
    error_ = std::move(message);
    av::log(av::LogLevel::warning, error_);
    return false;
}

bool FrameWarp::check(unsigned result, const char* operation)
{
    if (NVSDK_NGX_SUCCEED(static_cast<NVSDK_NGX_Result>(result))) return true;
    return fail(std::format("Frame Warp {} failed ({:#010x})", operation, result));
}

FrameWarp::~FrameWarp()
{
    release_feature();
    if (parameters_) NVSDK_NGX_D3D11_DestroyParameters(parameters_);
    if (initialized_) NVSDK_NGX_D3D11_Shutdown1(device_.Get());
}

bool FrameWarp::ready(ID3D11Device* device)
{
    if (tried_) return parameters_ && !failed_;
    tried_ = true;
    const auto* configured = _wgetenv(L"AIMVAL_FRAME_WARP_RUNTIME");
    const auto* local_app_data = _wgetenv(L"LOCALAPPDATA");
    std::filesystem::path runtime;
    if (configured && *configured) {
        runtime = configured;
    } else if (local_app_data && *local_app_data) {
        runtime = std::filesystem::path(local_app_data) / L"AimVal" / L"FrameWarp";
    }
    std::error_code error;
    if (!runtime.is_absolute() ||
        !std::filesystem::is_regular_file(runtime / L"nvngx_latewarp.dll", error)) {
        return fail("Frame Warp requires nvngx_latewarp.dll in the local AimVal FrameWarp folder "
                    "or in the folder set by AIMVAL_FRAME_WARP_RUNTIME");
    }
    const auto logs = std::filesystem::temp_directory_path(error) / L"AimVal-NGX";
    if (error) return fail("Frame Warp cannot locate the temporary directory: " + error.message());
    std::filesystem::create_directories(logs, error);
    if (error) return fail("Frame Warp cannot create its log directory: " + error.message());
    const wchar_t* paths[]{runtime.c_str()};
    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo = {paths, 1};
    // Public NGX sample application ID for the experimental build.
    device_ = device;
    initialized_ = check(NVSDK_NGX_D3D11_Init(231313132ull, logs.c_str(), device, &info), "init");
    return initialized_ &&
        check(NVSDK_NGX_D3D11_AllocateParameters(&parameters_), "allocate parameters");
}

void FrameWarp::release_feature()
{
    if (feature_) {
        NVSDK_NGX_D3D11_ReleaseFeature(feature_);
        feature_ = nullptr;
    }
}

bool FrameWarp::prepare(ID3D11DeviceContext* context, const D3D11_TEXTURE2D_DESC& scene)
{
    if (feature_ && width_ == scene.Width && height_ == scene.Height) return true;
    release_feature();
    output_.Reset();
    depth_.Reset();
    auto desc = scene;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &output_))) {
        return fail("Frame Warp could not allocate the color output");
    }
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &depth_))) {
        return fail("Frame Warp could not allocate the depth input");
    }
    width_ = scene.Width;
    height_ = scene.Height;
    parameters_->Set("Latewarp.Output.Width", width_);
    parameters_->Set("Latewarp.Output.Height", height_);
    return check(NVSDK_NGX_D3D11_CreateFeature(context, NVSDK_NGX_Feature_Reserved15,
                                              parameters_, &feature_), "create feature");
}

bool FrameWarp::apply(ID3D11DeviceContext* context, ID3D11RenderTargetView* scene,
                      ID3D11Texture2D* depth, const av::MapCamera& rendered,
                      const av::MapCamera& target)
{
    ComPtr<ID3D11Resource> resource;
    scene->GetResource(&resource);
    ComPtr<ID3D11Texture2D> color;
    if (FAILED(resource.As(&color)) || !depth) return fail("Frame Warp is missing color or depth");
    D3D11_TEXTURE2D_DESC desc{}, depth_desc{};
    color->GetDesc(&desc);
    depth->GetDesc(&depth_desc);
    if (desc.SampleDesc.Count != 1 || depth_desc.SampleDesc.Count != 1 ||
        depth_desc.Width != desc.Width || depth_desc.Height != desc.Height) {
        failed_ = true;
        return fail(std::format("Frame Warp input mismatch: color {}x{} at {} samples, depth {}x{} at {} samples",
                                desc.Width, desc.Height, desc.SampleDesc.Count,
                                depth_desc.Width, depth_desc.Height, depth_desc.SampleDesc.Count));
    }
    context->OMSetRenderTargets(0, nullptr, nullptr);
    if (!prepare(context, desc)) {
        failed_ = true;
        return false;
    }
    context->CopyResource(depth_.Get(), depth);

    auto from = view_matrix(rendered);
    auto to = view_matrix(target);
    XMFLOAT4X4 projection;
    const auto tan_y = std::tan(rendered.fov_16_9 * (std::numbers::pi_v<float> / 360)) * 9 / 16;
    XMStoreFloat4x4(&projection, XMMatrixPerspectiveFovRH(std::atan(tan_y) * 2,
                    static_cast<float>(width_) / static_cast<float>(height_),
                    av::map_camera_near, av::map_camera_far));
    auto* p = parameters_;
    p->Set("Latewarp.HudlessColor", resource.Get());
    p->Set("Depth", static_cast<ID3D11Resource*>(depth_.Get()));
    p->Set("Output", static_cast<ID3D11Resource*>(output_.Get()));
    p->Set("Latewarp.HudlessColor.Subrect.Width", width_);
    p->Set("Latewarp.HudlessColor.Subrect.Height", height_);
    p->Set("Latewarp.Depth.Subrect.Width", width_);
    p->Set("Latewarp.Depth.Subrect.Height", height_);
    p->Set("Latewarp.Output.Subrect.Width", width_);
    p->Set("Latewarp.Output.Subrect.Height", height_);
    p->Set("Latewarp.WorldToViewMatrix", static_cast<void*>(&to));
    p->Set("Latewarp.PrevRenderedWorldToViewMatrix", static_cast<void*>(&from));
    p->Set("Latewarp.ViewToClipMatrix", static_cast<void*>(&projection));
    p->Set("Latewarp.PrevRenderedViewToClipMatrix", static_cast<void*>(&projection));
    p->Set("Latewarp.FrameID", ++frame_);
    failed_ = !check(NVSDK_NGX_D3D11_EvaluateFeature(context, feature_, p, nullptr), "evaluate");
    context->ClearState();
    if (!failed_) {
        context->CopyResource(resource.Get(), output_.Get());
        if (frame_ == 1) {
            av::log(av::LogLevel::info, std::format("Frame Warp active at {}x{}", width_, height_));
        }
    }
    return !failed_;
}

}
