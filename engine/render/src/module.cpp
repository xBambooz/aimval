#include "av/render/d3d11_renderer.hpp"

#include "av/core/log.hpp"
#include "av/platform/window.hpp"

#include <dxgi1_6.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <stdexcept>
#include <string>

namespace av {
namespace {

using Microsoft::WRL::ComPtr;

void require(HRESULT result, const char* operation)
{
    if (FAILED(result)) {
        throw std::runtime_error(std::string(operation) + " failed (" +
                                 std::to_string(result) + ")");
    }
}

SIZE render_size(HWND window, bool stretched, double width_scale)
{
    RECT client{};
    GetClientRect(window, &client);
    const LONG height = client.bottom - client.top;
    const LONG width = stretched ? height * 4 / 3
        : static_cast<LONG>(std::lround((client.right - client.left) / width_scale));
    return {width, height};
}

// Hybrid laptops expose the iGPU as the default adapter; prefer the first hardware high-performance GPU.
ComPtr<IDXGIAdapter> high_performance_adapter()
{
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return nullptr;
    }
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapterByGpuPreference(
                index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)))) {
            return nullptr;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            return adapter;
        }
    }
}

} // namespace

DeviceRemovedError::DeviceRemovedError(HRESULT status, HRESULT reason, const char* operation)
    : std::runtime_error(format_device_removed_message(operation, status, reason))
    , status_(status)
    , reason_(reason)
{
}

DxgiFailureKind classify_dxgi_result(HRESULT hr) noexcept
{
    switch (hr) {
    case DXGI_STATUS_OCCLUDED:
        return DxgiFailureKind::occluded;
    case DXGI_ERROR_WAS_STILL_DRAWING:
        return DxgiFailureKind::would_block;
    case DXGI_STATUS_MODE_CHANGED:
    case DXGI_ERROR_INVALID_CALL:
        return DxgiFailureKind::swapchain_lost;
    case DXGI_ERROR_DEVICE_REMOVED:
    case DXGI_ERROR_DEVICE_RESET:
    case DXGI_ERROR_DEVICE_HUNG:
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
        return DxgiFailureKind::device_lost;
    default:
        return SUCCEEDED(hr) ? DxgiFailureKind::none : DxgiFailureKind::other_error;
    }
}

const char* dxgi_error_name(HRESULT hr) noexcept
{
    switch (hr) {
    case S_OK:
        return "S_OK";
    case DXGI_ERROR_DEVICE_REMOVED:
        return "DXGI_ERROR_DEVICE_REMOVED";
    case DXGI_ERROR_DEVICE_RESET:
        return "DXGI_ERROR_DEVICE_RESET";
    case DXGI_ERROR_DEVICE_HUNG:
        return "DXGI_ERROR_DEVICE_HUNG";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
        return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL:
        return "DXGI_ERROR_INVALID_CALL";
    case DXGI_STATUS_MODE_CHANGED:
        return "DXGI_STATUS_MODE_CHANGED";
    case DXGI_STATUS_OCCLUDED:
        return "DXGI_STATUS_OCCLUDED";
    case DXGI_ERROR_WAS_STILL_DRAWING:
        return "DXGI_ERROR_WAS_STILL_DRAWING";
    case DXGI_ERROR_ACCESS_DENIED:
        return "DXGI_ERROR_ACCESS_DENIED";
    case E_OUTOFMEMORY:
        return "E_OUTOFMEMORY";
    default:
        return "HRESULT";
    }
}

std::string format_device_removed_message(const char* operation, HRESULT status, HRESULT reason)
{
    const char* op = (operation && *operation) ? operation : "D3D11";
    return std::format(
        "D3D11 device lost during {}: status={} (0x{:08X}), reason={} (0x{:08X})",
        op, dxgi_error_name(status), static_cast<unsigned long>(status),
        dxgi_error_name(reason), static_cast<unsigned long>(reason));
}

D3D11Renderer::D3D11Renderer(HWND window, bool stretched, SIZE fixed_size, unsigned buffer_count)
    : window_(window), stretched_(stretched), fixed_size_(fixed_size), buffer_count_(buffer_count)
{
    ComPtr<ID3D11DeviceContext> context;
    const auto preferred = high_performance_adapter();
    if (!preferred ||
        FAILED(D3D11CreateDevice(preferred.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &device_, nullptr, &context))) {
        device_.Reset();
        context.Reset();
        require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                  D3D11_SDK_VERSION, &device_, nullptr, &context),
                "D3D11CreateDevice");
    }
    require(context.As(&context_), "Query ID3D11DeviceContext1");
    create_swapchain();
}

D3D11Renderer::~D3D11Renderer()
{
    leave_exclusive();
    if (frame_ready_) {
        CloseHandle(frame_ready_);
    }
}

void D3D11Renderer::create_swapchain()
{
    // A new factory each time: the one behind the device stays out of date after a display change.
    ComPtr<IDXGIFactory2> factory;
    require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

    // D3D11 has no waitable chain in exclusive fullscreen. The device limit holds the queue there.
#ifdef _WIN32
    flags_ = fullscreen_selected_ ? 0 : DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
#else
    // DXVK Native can't hand out the wait handle, and a waitable chain without it queues every buffer.
    flags_ = 0;
#endif
    ComPtr<IDXGIFactory5> factory5;
    BOOL allow_tearing = FALSE;
    if (SUCCEEDED(factory.As(&factory5)) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                &allow_tearing, sizeof(allow_tearing))) &&
        allow_tearing) {
        flags_ |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }

    const auto size = fixed_size_.cx ? fixed_size_ : render_size(window_, stretched_, width_scale_);
    width_ = static_cast<UINT>(std::max<LONG>(size.cx, 1));
    height_ = static_cast<UINT>(std::max<LONG>(size.cy, 1));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = buffer_count_;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGISwapChain1> basic;
    const auto create_chain = [&] {
        desc.Flags = flags_;
        return factory->CreateSwapChainForHwnd(device_.Get(), window_, &desc,
                                               nullptr, nullptr, basic.ReleaseAndGetAddressOf());
    };
    auto created = create_chain();
    if (!fullscreen_selected_ && (created == DXGI_ERROR_UNSUPPORTED ||
                        created == DXGI_ERROR_INVALID_CALL || created == E_INVALIDARG ||
                        created == E_NOTIMPL)) {
        flags_ &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        created = create_chain();
        if (SUCCEEDED(created)) {
            av::log(av::LogLevel::warning, "DXGI frame wait unsupported; using the device queue limit");
        }
    }
    check_result(created, "CreateSwapChainForHwnd");
    // The game switches exclusive fullscreen itself as focus moves, so DXGI leaves the window alone.
    check_result(factory->MakeWindowAssociation(
                     window_, DXGI_MWA_NO_ALT_ENTER | (fullscreen_selected_ ? DXGI_MWA_NO_WINDOW_CHANGES : 0)),
                 "MakeWindowAssociation");
    check_result(basic.As(&swapchain_), "Query IDXGISwapChain2");
    if (!(flags_ & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) {
        ComPtr<IDXGIDevice1> dxgi;
        check_result(device_.As(&dxgi), "Query IDXGIDevice1");
        check_result(dxgi->SetMaximumFrameLatency(1), "SetMaximumFrameLatency");
    }
    create_target();
    if (flags_ & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
        // DXGI defaults waitable chains to one queued frame, even without an event handle.
        frame_ready_ = swapchain_->GetFrameLatencyWaitableObject();
        if (!frame_ready_) {
            av::log(av::LogLevel::warning, "DXGI frame latency event unavailable; Present will pace the queue");
        }
    }
    factory_ = std::move(factory);
    occluded_ = false;
}

void D3D11Renderer::leave_exclusive() noexcept
{
    // DXGI does not allow releasing a chain that still owns the display.
    if (exclusive_ && swapchain_) {
        (void)swapchain_->SetFullscreenState(FALSE, nullptr);
    }
}

void D3D11Renderer::set_fullscreen(bool selected, bool focused)
{
    const bool lost = exclusive_lost_.exchange(false);
    // Only a mode change needs a new chain. A focus change keeps the D3D11 queue policy.
    if (selected != fullscreen_selected_ || lost || !swapchain_) {
        fullscreen_selected_ = selected;
        if (!recreate_swapchain()) return;
    }
    const bool wanted = selected && focused;
    if (wanted == exclusive_) return;

    const HRESULT result = swapchain_->SetFullscreenState(wanted, nullptr);
    if (result != S_OK) {
        if (classify_dxgi_result(result) == DxgiFailureKind::device_lost)
            fail_device_lost(result, "SetFullscreenState");
        if (!wanted || result == DXGI_STATUS_MODE_CHANGE_IN_PROGRESS) exclusive_lost_ = true;
        av::log(av::LogLevel::warning, std::format("Fullscreen transition refused: 0x{:08X}",
                                                   static_cast<unsigned long>(result)));
        return;
    }
    exclusive_ = wanted;
    // Flip-model chains must release and resize their buffers after a transition.
    context_->ClearState();
    target_.Reset();
    const HRESULT resized = swapchain_->ResizeBuffers(0, width_, height_, DXGI_FORMAT_UNKNOWN, flags_);
    if (classify_dxgi_result(resized) == DxgiFailureKind::swapchain_lost) {
        exclusive_lost_ = true;
        return;
    }
    check_result(resized, "ResizeBuffers after fullscreen transition");
    create_target();
    occluded_ = false;
}

bool D3D11Renderer::recreate_swapchain()
{
    if (device_) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (classify_dxgi_result(reason) == DxgiFailureKind::device_lost) {
            fail_device_lost(reason, "recreate_swapchain");
        }
    }
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
    target_.Reset();
    leave_exclusive();
    exclusive_ = false;
    swapchain_.Reset();
    if (frame_ready_) {
        CloseHandle(frame_ready_);
        frame_ready_ = nullptr;
    }
    factory_.Reset();
    occluded_ = false;
    const auto size = fixed_size_.cx ? fixed_size_ : render_size(window_, stretched_, width_scale_);
    if (!fixed_size_.cx && (size.cx <= 0 || size.cy <= 0 || IsIconic(window_))) {
        return false;
    }
    try {
        create_swapchain();
        return true;
    } catch (const DeviceRemovedError&) {
        throw;
    } catch (const std::exception& error) {
        av::log(av::LogLevel::warning,
                std::string("Swap chain recreation deferred: ") + error.what());
        return false;
    }
}

void D3D11Renderer::create_target()
{
    ComPtr<ID3D11Texture2D> buffer;
    check_result(swapchain_->GetBuffer(0, IID_PPV_ARGS(&buffer)), "GetBuffer");
    check_result(device_->CreateRenderTargetView(buffer.Get(), nullptr, &target_),
                 "CreateRenderTargetView");
    published_extent_.publish({width_, height_});
}

void D3D11Renderer::check_result(HRESULT result, const char* operation) const
{
    if (SUCCEEDED(result)) {
        return;
    }
    if (classify_dxgi_result(result) == DxgiFailureKind::device_lost) {
        fail_device_lost(result, operation);
    }
    if (device_) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (classify_dxgi_result(reason) == DxgiFailureKind::device_lost) {
            fail_device_lost(result, operation);
        }
    }
    require(result, operation);
}

void D3D11Renderer::fail_device_lost(HRESULT status, const char* operation) const
{
    const HRESULT reason = device_ ? device_->GetDeviceRemovedReason() : status;
    const std::string message = format_device_removed_message(operation, status, reason);
    av::log(av::LogLevel::error, message);
    throw DeviceRemovedError(status, reason, operation);
}

SIZE D3D11Renderer::client_size() const
{
    RECT client{};
    GetClientRect(window_, &client);
    return {client.right - client.left, client.bottom - client.top};
}

bool D3D11Renderer::resize()
{
    const auto size = render_size(window_, stretched_, width_scale_);
    if (size.cx <= 0 || size.cy <= 0 || IsIconic(window_)) {
        return false;
    }
    // Entering exclusive fullscreen changes the display, so its factory always looks out of date.
    if (exclusive_lost_) return false;
    if (!swapchain_ || (!fullscreen_selected_ && factory_ && !factory_->IsCurrent())) {
        if (!recreate_swapchain()) {
            return false;
        }
    }
    if (occluded_) {
        const HRESULT test = swapchain_->Present(0, DXGI_PRESENT_TEST);
        switch (classify_dxgi_result(test)) {
        case DxgiFailureKind::occluded:
            return false;
        case DxgiFailureKind::device_lost:
            fail_device_lost(test, "Present(DXGI_PRESENT_TEST)");
        case DxgiFailureKind::swapchain_lost:
            if (exclusive_) {
                exclusive_lost_ = true;
                return false;
            }
            if (!recreate_swapchain()) {
                return false;
            }
            break;
        case DxgiFailureKind::none:
            occluded_ = false;
            break;
        case DxgiFailureKind::would_block:
        case DxgiFailureKind::other_error:
            break;
        }
    }
    const auto width = static_cast<UINT>(fixed_size_.cx ? fixed_size_.cx : size.cx);
    const auto height = static_cast<UINT>(fixed_size_.cy ? fixed_size_.cy : size.cy);
    if (width != width_ || height != height_) {
        context_->ClearState();
        target_.Reset();
        const HRESULT hr = swapchain_->ResizeBuffers(
            0, width, height, DXGI_FORMAT_UNKNOWN, flags_);
        switch (classify_dxgi_result(hr)) {
        case DxgiFailureKind::device_lost:
            fail_device_lost(hr, "ResizeBuffers");
        case DxgiFailureKind::swapchain_lost:
            if (exclusive_) {
                exclusive_lost_ = true;
                return false;
            }
            return recreate_swapchain();
        case DxgiFailureKind::none:
            break;
        case DxgiFailureKind::occluded:
        case DxgiFailureKind::would_block:
        case DxgiFailureKind::other_error:
            check_result(hr, "ResizeBuffers");
            break;
        }
        width_ = width;
        height_ = height;
        create_target();
    }
    return true;
}

bool D3D11Renderer::wait_for_frame(Window* pump_window) const
{
    if (!frame_ready_ || GetForegroundWindow() != window_ || IsIconic(window_) || occluded_) {
        return true;
    }
    if (pump_window) {
        // If DXGI misses a signal, let the next frame drain input within two 60 Hz intervals.
        return wait_bounded_pumping(frame_ready_, 34, 0, 0, {}, {},
                                    [pump_window] { return pump_window->pump_messages(); }) != WaitResult::quit;
    }
    if (WaitForSingleObject(frame_ready_, 250) == WAIT_FAILED) {
        throw std::runtime_error("DXGI frame latency wait failed");
    }
    return true;
}

void D3D11Renderer::clear(const float (&color)[4])
{
    ID3D11RenderTargetView* target = target_.Get();
    context_->OMSetRenderTargets(1, &target, nullptr);
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(width_);
    viewport.Height = static_cast<float>(height_);
    viewport.MaxDepth = 1;
    context_->RSSetViewports(1, &viewport);
    context_->ClearRenderTargetView(target, color);
}

bool D3D11Renderer::tearing() const noexcept
{
    return (flags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0;
}

void D3D11Renderer::draw_reference(double yaw, double pitch, double fov_16_9,
                                  ID3D11RenderTargetView* target, unsigned width, unsigned height)
{
    // A fixed world point makes mouse look visible before map rendering lands in M2.
    constexpr double radians = std::numbers::pi / 180;
    const double horizontal = yaw * radians;
    const double vertical = pitch * radians;
    const double x = std::sin(horizontal);
    const double y = -std::cos(horizontal) * std::sin(vertical);
    const double depth = std::cos(horizontal) * std::cos(vertical);
    if (depth <= 0) {
        return;
    }
    const unsigned draw_width = width ? width : width_;
    const unsigned draw_height = height ? height : height_;
    // Keep vertical FOV fixed when the aspect ratio changes.
    const double tan_half_y = std::tan(fov_16_9 * radians / 2) * 9 / 16;
    const double tan_half_x = tan_half_y * draw_width / draw_height;
    const double ndc_x = x / (depth * tan_half_x);
    const double ndc_y = y / (depth * tan_half_y);
    if (std::abs(ndc_x) >= 1 || std::abs(ndc_y) >= 1) {
        return;
    }
    const LONG px = static_cast<LONG>((1 + ndc_x) * draw_width / 2);
    const LONG py = static_cast<LONG>((1 - ndc_y) * draw_height / 2);
    const D3D11_RECT lines[] = {
        {px - 8, py - 1, px + 9, py + 2},
        {px - 1, py - 8, px + 2, py + 9},
    };
    const float color[] = {0.58f, 0.74f, 0.78f, 1.0f};
    context_->ClearView(target ? target : target_.Get(), color, lines, ARRAYSIZE(lines));
}

HRESULT D3D11Renderer::presentation_statistics(UINT& last_id, DXGI_FRAME_STATISTICS_MEDIA& stats) const
{
    Microsoft::WRL::ComPtr<IDXGISwapChainMedia> media;
    if (!swapchain_) return E_POINTER;
    const auto query = swapchain_.As(&media);
    if (FAILED(query)) return query;
    const auto present_id = swapchain_->GetLastPresentCount(&last_id);
    if (FAILED(present_id)) return present_id;
    return media->GetFrameStatisticsMedia(&stats);
}

bool D3D11Renderer::present(bool vsync, HRESULT* status)
{
    if (status) *status = E_POINTER;
    if (!swapchain_) {
        return false;
    }
    // A covered window can stop draining its present queue. Drop background frames
    // instead of blocking the message pump or the render worker on the compositor.
    // Exclusive fullscreen tears by itself without vsync and rejects the windowed flag.
    last_present_ = present_parameters(vsync, tearing(), exclusive_, GetForegroundWindow() == window_);
    const UINT flags = last_present_.flags;
    const auto result = swapchain_->Present(vsync ? 1 : 0, flags);
    if (status) *status = result;
    switch (classify_dxgi_result(result)) {
    case DxgiFailureKind::occluded:
        occluded_ = true;
        return false;
    case DxgiFailureKind::device_lost:
        fail_device_lost(result, "Present");
    case DxgiFailureKind::swapchain_lost:
        if (exclusive_) {
            // Only the window's thread may leave fullscreen. set_fullscreen() does it there.
            exclusive_lost_ = true;
        } else {
            (void)recreate_swapchain();
        }
        return false;
    case DxgiFailureKind::would_block:
        return false;
    case DxgiFailureKind::none:
        occluded_ = false;
        return result == S_OK;
    case DxgiFailureKind::other_error:
        check_result(result, "Present");
        return false;
    }
    return false;
}

}
