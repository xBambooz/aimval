#pragma once

#include "av/render/static_map.hpp"

#include <wrl/client.h>
#include <string>

struct NVSDK_NGX_Handle;
struct NVSDK_NGX_Parameter;

namespace aimval {

class FrameWarp {
public:
    ~FrameWarp();
    bool ready(ID3D11Device* device);
    const std::string& error() const { return error_; }
    bool apply(ID3D11DeviceContext* context, ID3D11RenderTargetView* scene,
               ID3D11Texture2D* depth, const av::MapCamera& rendered, const av::MapCamera& target);

private:
    bool prepare(ID3D11DeviceContext* context, const D3D11_TEXTURE2D_DESC& scene);
    bool fail(std::string message);
    bool check(unsigned result, const char* operation);
    void release_feature();

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> output_, depth_;
    NVSDK_NGX_Parameter* parameters_{};
    NVSDK_NGX_Handle* feature_{};
    unsigned width_{}, height_{}, frame_{};
    bool tried_{}, initialized_{}, failed_{};
    std::string error_;
};

}
