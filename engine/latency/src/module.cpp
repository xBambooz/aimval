#include "av/latency/latency.hpp"

#include "av/core/clock.hpp"
#include "av/render/d3d11_renderer.hpp"

#include <nvapi.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <new>
#include <cstdlib>
#include <string_view>

#if AV_AMD_ANTILAG2
#include "ffx_antilag2_dx11.h"
#endif

namespace av {
namespace {

bool is_amd_device(ID3D11Device* device) noexcept
{
    if (!device) return false;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    return SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
        SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetDesc(&desc)) && use_amd_anti_lag_adapter(desc.VendorId);
}

constexpr NV_LATENCY_MARKER_TYPE driver_markers[] = {
    SIMULATION_START, INPUT_SAMPLE, TRIGGER_FLASH, SIMULATION_END,
    RENDERSUBMIT_START, RENDERSUBMIT_END, PRESENT_START, PRESENT_END,
};

double duration_ms(std::uint64_t start, std::uint64_t end)
{
    return start && end > start ? static_cast<double>(end - start) / 1000.0 : 0.0;
}

}

struct Latency::AmdState {
#if AV_AMD_ANTILAG2
    AMD::AntiLag2DX11::Context context{};
#endif
};

bool Latency::amd_sdk_built() noexcept
{
    return AV_AMD_ANTILAG2 != 0;
}

Latency::Latency(ID3D11Device* device) noexcept : device_(device)
{
    const auto* limiter = std::getenv("AIMVAL_FPS_LIMITER");
    force_application_ = limiter && std::string_view(limiter) == "application";
    amd_device_ = is_amd_device(device);
    amd_status_ = E_NOINTERFACE;
    if (amd_device_) {
        // DX11 SDK discovers the active AMD user-mode driver. Never select it
        // from a secondary iGPU while D3D renders on NVIDIA (or vice versa).
        mode_status_ = NVAPI_NOT_SUPPORTED;
#if AV_AMD_ANTILAG2
        amd_.reset(new (std::nothrow) AmdState);
        if (amd_) {
            const HRESULT status = AMD::AntiLag2DX11::Initialize(&amd_->context);
            amd_status_ = status;
            amd_available_ = status == S_OK;
            if (!amd_available_) amd_.reset();
        } else {
            amd_status_ = E_OUTOFMEMORY;
        }
#endif
    } else if (device_) {
        mode_status_ = NvAPI_Initialize();
        initialized_ = mode_status_ == NVAPI_OK;
    } else {
        mode_status_ = NVAPI_INVALID_POINTER;
    }
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!timer_) {
        timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
}

Latency::~Latency()
{
    shutdown_amd();
    if (timer_) {
        CloseHandle(timer_);
    }
    if (initialized_) {
        NvAPI_Unload();
    }
}

void Latency::configure(ReflexMode mode, unsigned cap_fps, unsigned spin_us,
                        bool foreground) noexcept
{
    foreground_ = foreground;
    mode_ = foreground ? mode : ReflexMode::off;
    mode = mode_;
    cap_fps_ = cap_fps;
    spin_us_ = spin_us;
    driver_sleep_failed_ = false;
    deadline_.reset(cap_fps);
    learned_spin_ns_ = 250'000;
    pacing_ = {};
    pacing_.cap_fps = cap_fps;
    pacing_.force_application = force_application_;
    if (initialized_) {
        NV_SET_SLEEP_MODE_PARAMS params{};
        params.version = NV_SET_SLEEP_MODE_PARAMS_VER;
        params.bLowLatencyMode = mode != ReflexMode::off;
        params.bLowLatencyBoost = mode == ReflexMode::boost;
        params.bUseMarkersToOptimize = params.bLowLatencyMode;
        // NVIDIA's cap and Reflex low-latency mode are independent. Prefer
        // the vendor's presentation-aware limiter even with Reflex Off.
        // Background and explicit A/B application pacing request no driver cap.
        params.minimumIntervalUs = foreground && !force_application_
            ? vendor_interval_us(cap_fps) : 0;
        mode_status_ = NvAPI_D3D_SetSleepMode(device_, &params);
        available_ = mode_status_ == NVAPI_OK;
    }
}

ReflexMode Latency::effective_mode() const noexcept
{
    return available_ && !driver_sleep_failed_ ? mode_ : ReflexMode::off;
}

unsigned Latency::driver_interval_us() const noexcept
{
    return foreground_ && available_ && !driver_sleep_failed_ && !force_application_
        ? vendor_interval_us(cap_fps_) : 0;
}

void Latency::wait_until(std::uint64_t target)
{
    auto now = monotonic_ns();
    if (now >= target) return;
    const auto guard = pacing_spin_ns(foreground_, spin_us_, learned_spin_ns_, deadline_.period());
    if (timer_ && target - now > guard) {
        const auto wake = target - guard;
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>((wake - now + 99) / 100);
        const DWORD timeout = static_cast<DWORD>((target - now) / 1'000'000 + 2);
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) ||
            WaitForSingleObject(timer_, timeout) == WAIT_FAILED) {
            CloseHandle(timer_);
            timer_ = nullptr;
        } else if (foreground_) {
            const auto woke = monotonic_ns();
            learned_spin_ns_ = pacing_learn_ns(learned_spin_ns_, woke > wake ? woke - wake : 0);
        }
    }
    for (now = monotonic_ns(); now < target; now = monotonic_ns()) {
        const auto remaining = target - now;
        if (!foreground_) {
            // A sleeping/minimized window should never busy-spin.
            Sleep(static_cast<DWORD>((remaining + 999'999) / 1'000'000));
        } else if (remaining > guard + 1'000'000) {
            // Coarse fallback only for the whole milliseconds before the
            // short final guard. Never round the residual UP to a full ms.
            Sleep(static_cast<DWORD>((remaining - guard) / 1'000'000));
        } else if (remaining > guard && remaining > 250'000) {
            Sleep(0);
        } else {
            YieldProcessor();
        }
    }
}

void Latency::sleep()
{
    const auto begin = monotonic_ns();
    const auto target = deadline_.target(begin);

    // One driver pacing call, before simulation/input. NVAPI recommends
    // calling once per frame even when Reflex and the app cap are both off.
    bool driver_called = false;
    if (foreground_ && available_ && !driver_sleep_failed_) {
        driver_called = true;
        if (NvAPI_D3D_Sleep(device_) != NVAPI_OK) {
            ++sleep_errors_;
            driver_sleep_failed_ = true;
            // Do not intentionally leave an unsuccessful vendor cap armed
            // while falling back to application pacing.
            NV_SET_SLEEP_MODE_PARAMS off{};
            off.version = NV_SET_SLEEP_MODE_PARAMS_VER;
            (void)NvAPI_D3D_SetSleepMode(device_, &off);
        }
    } else if (amd_ && amd_available_) {
        driver_called = true;
        const bool enabled = amd_anti_lag_requested(mode_, foreground_);
        update_amd(enabled && !force_application_ ? cap_fps_ : 0);
    }
    const auto driver_done = monotonic_ns();
    if (driver_called) {
        ++pacing_.driver_calls;
        pacing_.driver_wait_ns += driver_done - begin;
    }

    // A single common deadline covers unsupported hardware, failed driver
    // calls or non-presenting paths where the vendor returns early. This is
    // only the remaining time, never a separate full-period sleep after it.
    if (cap_fps_ && driver_done < target) {
        ++pacing_.app_wait_frames;
        wait_until(target);
    }
    const auto now = monotonic_ns();
    if (cap_fps_ && driver_done < target) {
        pacing_.app_wait_ns += now - driver_done;
        if (now > target)
            pacing_.max_app_overshoot_ns = (std::max)(pacing_.max_app_overshoot_ns, now - target);
    }
    if (deadline_.armed() && now >= deadline_.last()) {
        ++pacing_.intervals;
        pacing_.interval_ns += now - deadline_.last();
    }
    ++pacing_.frames;
    deadline_.complete(now);
}

void Latency::before_input() noexcept
{
    // Non-presenting connection/pump paths: disable the vendor cap.
    update_amd(0);
}

void Latency::update_amd(unsigned limiter_fps) noexcept
{
#if AV_AMD_ANTILAG2
    if (!amd_ || !amd_available_) return;
    const bool enabled = amd_anti_lag_requested(mode_, foreground_);
    const HRESULT status = AMD::AntiLag2DX11::Update(&amd_->context, enabled, limiter_fps);
    ++amd_updates_;
    amd_status_ = status;
    amd_effective_ = status == S_OK && enabled;
    pacing_.amd_limiter_fps = status == S_OK ? limiter_fps : 0;
    if (status != S_OK) {
        ++amd_update_errors_;
        // Stop issuing failed calls, and retain app pacing. Try to disable
        // the driver state once before releasing the SDK reference.
        shutdown_amd();
    }
#else
    (void)limiter_fps;
#endif
}

void Latency::shutdown_amd() noexcept
{
#if AV_AMD_ANTILAG2
    if (amd_) {
        (void)AMD::AntiLag2DX11::Update(&amd_->context, false, 0);
        (void)AMD::AntiLag2DX11::DeInitialize(&amd_->context);
        amd_.reset();
    }
#endif
    amd_effective_ = false;
    amd_available_ = false;
}

void Latency::mark(std::uint64_t frame, LatencyMarker marker) noexcept
{
    if (foreground_ && available_) {
        NV_LATENCY_MARKER_PARAMS params{};
        params.version = NV_LATENCY_MARKER_PARAMS_VER;
        params.frameID = frame;
        params.markerType = driver_markers[static_cast<unsigned>(marker)];
        const auto status = NvAPI_D3D_SetLatencyMarker(device_, &params);
        if (status != NVAPI_OK) {
            last_marker_error_.store(status, std::memory_order_relaxed);
            marker_errors_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

LatencyStats Latency::stats(std::span<const double> camera_offsets_ms) const noexcept
{
    LatencyStats result{};
    result.report_status = mode_status_;
    if (!available_) {
        return result;
    }

    NV_GET_SLEEP_STATUS_PARAMS sleep{};
    sleep.version = NV_GET_SLEEP_STATUS_PARAMS_VER;
    if (NvAPI_D3D_GetSleepStatus(device_, &sleep) == NVAPI_OK) {
        result.sleep_status_valid = true;
        result.driver_sleep = sleep.bUseGameSleep;
        result.driver_vrr = sleep.bFsVrr;
        result.driver_vsync_override = sleep.bCplVsyncOn;
        result.driver_sleep_interval_us = sleep.sleepIntervalUs;
    }

    NV_LATENCY_RESULT_PARAMS params{};
    params.version = NV_LATENCY_RESULT_PARAMS_VER;
    result.report_status = NvAPI_D3D_GetLatency(device_, &params);
    if (result.report_status != NVAPI_OK) {
        return result;
    }
    for (const auto& report : params.frameReport) {
        const double pc_ms = duration_ms(report.simStartTime, report.gpuRenderEndTime);
        if (report.frameID == 0 || pc_ms <= 0) {
            continue;
        }
        ++result.frames;
        result.pc_ms += pc_ms;
        if (report.frameID < camera_offsets_ms.size()) {
            const double offset = camera_offsets_ms[report.frameID];
            if (offset > 0 && offset < pc_ms) {
                ++result.camera_frames;
                result.camera_to_gpu_ms += pc_ms - offset;
            }
        }
        result.simulation_ms += duration_ms(report.simStartTime, report.simEndTime);
        result.render_submit_ms +=
            duration_ms(report.renderSubmitStartTime, report.renderSubmitEndTime);
        result.present_ms += duration_ms(report.presentStartTime, report.presentEndTime);
        result.gpu_ms += duration_ms(report.gpuRenderStartTime, report.gpuRenderEndTime);
    }
    if (result.frames) {
        result.pc_ms /= result.frames;
        result.simulation_ms /= result.frames;
        result.render_submit_ms /= result.frames;
        result.present_ms /= result.frames;
        result.gpu_ms /= result.frames;
    }
    if (result.camera_frames) result.camera_to_gpu_ms /= result.camera_frames;
    return result;
}

void FrameTrace::record(FrameStep step) noexcept
{
    if (size < entries.size()) {
        entries[size] = {step, GetCurrentThreadId(), monotonic_ns()};
    }
    ++size;
}


}
