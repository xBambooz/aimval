#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <stdexcept>
#include <string>

namespace av {

enum class DxgiFailureKind {
    none,
    occluded,
    would_block,
    swapchain_lost,
    device_lost,
    other_error,
};

class DeviceRemovedError final : public std::runtime_error {
public:
    DeviceRemovedError(HRESULT status, HRESULT reason, const char* operation);

    [[nodiscard]] HRESULT status() const noexcept { return status_; }
    [[nodiscard]] HRESULT reason() const noexcept { return reason_; }

private:
    HRESULT status_;
    HRESULT reason_;
};

[[nodiscard]] DxgiFailureKind classify_dxgi_result(HRESULT hr) noexcept;
[[nodiscard]] const char* dxgi_error_name(HRESULT hr) noexcept;
[[nodiscard]] std::string format_device_removed_message(
    const char* operation, HRESULT status, HRESULT reason);

class D3D11Renderer {
public:
    explicit D3D11Renderer(HWND window, bool stretched, SIZE fixed_size = {});
    ~D3D11Renderer();
    D3D11Renderer(const D3D11Renderer&) = delete;
    D3D11Renderer& operator=(const D3D11Renderer&) = delete;

    [[nodiscard]] ID3D11Device* device() const noexcept { return device_.Get(); }
    [[nodiscard]] ID3D11DeviceContext* context() const noexcept { return context_.Get(); }
    [[nodiscard]] ID3D11RenderTargetView* target() const noexcept { return target_.Get(); }
    [[nodiscard]] UINT width() const noexcept { return width_; }
    [[nodiscard]] UINT height() const noexcept { return height_; }
    [[nodiscard]] bool tearing() const noexcept;
    // VALORANT stretch: the back buffer is this many times narrower than the window and the
    // swap chain stretches it across. Takes effect at the next resize().
    void set_width_scale(double scale) noexcept { width_scale_ = scale >= 1 ? scale : 1; }
    // The window's client size, before any stretch.
    [[nodiscard]] SIZE client_size() const;
    [[nodiscard]] bool resize();
    [[nodiscard]] bool present(bool vsync);
    [[nodiscard]] bool recreate_swapchain();
    void wait_for_frame() const;
    void clear(const float (&color)[4]);
    void draw_reference(double yaw, double pitch, double fov_16_9,
                        ID3D11RenderTargetView* target = nullptr,
                        unsigned width = 0, unsigned height = 0);

private:
    void create_swapchain();
    void create_target();
    void check_result(HRESULT result, const char* operation) const;
    [[noreturn]] void fail_device_lost(HRESULT status, const char* operation) const;

    HWND window_;
    bool stretched_;
    SIZE fixed_size_;
    double width_scale_{1};
    UINT width_{};
    UINT height_{};
    UINT flags_{};
    HANDLE frame_ready_{};
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain2> swapchain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory_;
    bool occluded_{};
};

}
