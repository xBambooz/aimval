#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include "av/render/render_mt/deferred_policy.hpp"
#include <chrono>
#include <stop_token>
#include <thread>
#include <string>
#include <utility>

namespace av::render_mt {
using Microsoft::WRL::ComPtr;
struct DeferredDeviceInfo {
    DeferredCaps caps{};
    DXGI_ADAPTER_DESC adapter{};
    LARGE_INTEGER driver{};
    bool adapter_known{}, driver_known{};
    HRESULT feature_status{E_FAIL};
};
inline DeferredDeviceInfo query_deferred_device(ID3D11Device* device) noexcept {
    DeferredDeviceInfo info;
    if (!device) return info;
    D3D11_FEATURE_DATA_THREADING data{};
    info.feature_status = device->CheckFeatureSupport(D3D11_FEATURE_THREADING, &data, sizeof(data));
    info.caps = {SUCCEEDED(info.feature_status), data.DriverCommandLists != FALSE,
        data.DriverConcurrentCreates != FALSE,
        (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0};
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()))) &&
        SUCCEEDED(dxgi->GetAdapter(adapter.GetAddressOf()))) {
        info.adapter_known = SUCCEEDED(adapter->GetDesc(&info.adapter));
        // DXGI may not expose a driver version for this interface. Preserve unknown.
        info.driver_known = SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &info.driver));
    }
    return info;
}
inline std::wstring describe_deferred_device(const DeferredDeviceInfo& i) {
    return std::wstring(L"adapter=") + (i.adapter_known ? i.adapter.Description : L"not_available") +
        L" driver=" + (i.driver_known ? std::to_wstring(i.driver.QuadPart) : L"not_available") +
        L" threading_query=" + std::to_wstring(i.feature_status) +
        L" DriverCommandLists=" + std::to_wstring(i.caps.command_lists) +
        L" DriverConcurrentCreates=" + std::to_wstring(i.caps.concurrent_creates) +
        L" single_threaded=" + std::to_wstring(i.caps.single_threaded);
}

struct DeferredMetrics {
    std::uint64_t record_wall_ns{}, record_service_ns{}, execute_ns{}, total_ns{};
    std::size_t planned_packets{}, submitted_packets{}, submitted_lists{};
    HRESULT failure{S_OK};
};

// Owner-only lifecycle: construct on the actual submission thread, initialize
// once per device, stop admission and join before reset/resize/reload/destruction.
// One context per Phase 02 lane (including lane 0 caller), never per task.
// No member access from another owner; transfer by destroying/recreating after drain.
class DeferredRecorder {
    using Clock = std::chrono::steady_clock;
    struct Slot {
        ComPtr<ID3D11CommandList> list;
        std::uint64_t ns{};
        HRESULT status{E_FAIL};
    };
    static std::uint64_t elapsed(Clock::time_point start) noexcept {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
    }
public:
    DeferredRecorder() = default;
    DeferredRecorder(const DeferredRecorder&) = delete;
    DeferredRecorder& operator=(const DeferredRecorder&) = delete;
    [[nodiscard]] const DeferredDeviceInfo& info() const noexcept { return info_; }
    [[nodiscard]] HRESULT initialization_status() const noexcept { return init_status_; }
    // The caller must pass validated=true only after explicit native validation,
    // or in an isolated correctness fixture. Capability alone never activates.
    bool initialize(ID3D11Device* device, std::size_t lanes, bool requested = false,
                    bool validated = false) noexcept {
        if (!on_owner() || busy_) return false;
        reset();
        info_ = query_deferred_device(device);
        init_status_ = S_FALSE;
        if (!allow_deferred(info_.caps, requested, validated) ||
            !lanes || lanes > max_record_lanes) return false;
        return create_contexts(device, lanes);
    }
    // Explicit fixture-only path for WARP/emulated command lists. Never set an
    // installed stage bit based on this; production initialize remains strict.
    bool initialize_correctness_fixture(ID3D11Device* device, std::size_t lanes) noexcept {
        if (!on_owner() || busy_) return false;
        reset();
        info_ = query_deferred_device(device);
        init_status_ = S_FALSE;
        if (!device || !info_.caps.queried || info_.caps.single_threaded ||
            !lanes || lanes > max_record_lanes) return false;
        return create_contexts(device, lanes);
    }
    bool reset() noexcept {
        if (!on_owner() || busy_) return false;
        for (auto& c : contexts_) c.Reset();
        device_.Reset();
        lanes_ = 0;
        return true;
    }

    // Dispatch(count, callback) MUST synchronously join every admitted callback,
    // including on error. Each callback receives (chunk index, exclusive lane
    // index). Phase 02 adapter iterates JobRange.begin/end with JobRange.lane.
    // Record(ctx, chunk) returns true only after binding all state from frozen
    // inputs and issuing exactly the range's opaque/depth draws. No clears,
    // shared writes/maps, queries, uploads or immediate-context use in Record.
    // Current() is owner-only, noexcept; checks generation/revision/cancellation.
    // Caller pins resources through record + execute, owns pass boundaries,
    // GPU timers and fallback. No serial retry except on serial_fallback.
    template<class Dispatch, class Record, class Current>
    RecordResult run(ID3D11DeviceContext* immediate, const RecordPlan& plan,
                     std::stop_token stop, Dispatch&& dispatch, Record&& record,
                     Current&& current, DeferredMetrics& metrics) {
        metrics = {};
        if (!on_owner() || busy_) return RecordResult::invalid_owner;
        if (!current() || stop.stop_requested()) return RecordResult::stale;
        if (!immediate || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            return RecordResult::invalid_owner;
        ComPtr<ID3D11Device> immediate_device;
        immediate->GetDevice(immediate_device.GetAddressOf());
        if (FAILED(immediate_device->GetDeviceRemovedReason())) return RecordResult::device_lost;
        if (!lanes_) return RecordResult::serial_fallback;
        if (immediate_device.Get() != device_.Get()) return RecordResult::stale;
        if (plan.count < 2 || plan.count > max_record_chunks) return RecordResult::serial_fallback;
        std::size_t end = 0;
        for (std::size_t i = 0; i < plan.count; ++i) {
            if (plan.chunks[i].begin != end || plan.chunks[i].end <= end)
                return RecordResult::serial_fallback;
            end = plan.chunks[i].end;
        }
        metrics.planned_packets = end;
        const auto total_start = Clock::now();
        busy_ = true;
        struct BusyGuard { bool& busy; ~BusyGuard() { busy = false; } } guard{busy_};
        std::array<Slot, max_record_chunks> slots{};
        const auto record_start = Clock::now();
        bool dispatch_ok = true;
        try {
            dispatch(plan.count, [&](std::size_t index, std::size_t lane) {
                if (index >= plan.count || lane >= lanes_ || stop.stop_requested()) return;
                auto& slot = slots[index];
                auto* ctx = contexts_[lane].Get();
                const auto start = Clock::now();
                // No inherited state. Finish(FALSE) also resets deferred state.
                ctx->ClearState();
                bool ok = false;
                try { ok = record(ctx, plan.chunks[index]); } catch (...) {}
                // Even on callback failure finish/discard to release the recorded
                // stream. A Finish failure poisons all contexts after join.
                const HRESULT hr = ctx->FinishCommandList(FALSE, slot.list.GetAddressOf());
                slot.status = FAILED(hr) ? hr : (ok ? S_OK : S_FALSE);
                if (!ok || FAILED(hr)) slot.list.Reset();
                slot.ns = elapsed(start);
            });
        } catch (...) { dispatch_ok = false; }
        metrics.record_wall_ns = elapsed(record_start);
        bool complete = dispatch_ok, poison = !dispatch_ok;
        for (std::size_t i = 0; i < plan.count; ++i) {
            const auto& s = slots[i];
            metrics.record_service_ns += s.ns;
            complete = complete && s.status == S_OK && s.list;
            if (FAILED(s.status)) { poison = true; metrics.failure = s.status; }
        }
        const bool healthy = SUCCEEDED(device_->GetDeviceRemovedReason());
        auto result = decide_recording(current() && !stop.stop_requested(), complete, healthy);
        if (result != RecordResult::submitted) {
            for (auto& s : slots) s.list.Reset();
            if (poison || !healthy) {
                for (auto& c : contexts_) c.Reset();
                device_.Reset(); lanes_ = 0;
            }
            metrics.total_ns = elapsed(total_start);
            return result;
        }
        // Commit boundary: after the first Execute there is no serial fallback,
        // even if device removal/cancellation occurs. Owner serializes generation
        // changes around this block. Preserve preexisting immediate state via TRUE.
        const auto execute_start = Clock::now();
        for (std::size_t i = 0; i < plan.count; ++i) {
            immediate->ExecuteCommandList(slots[i].list.Get(), TRUE);
            ++metrics.submitted_lists;
            metrics.submitted_packets += plan.chunks[i].end-plan.chunks[i].begin;
        }
        metrics.execute_ns = elapsed(execute_start);
        metrics.total_ns = elapsed(total_start);
        return FAILED(device_->GetDeviceRemovedReason()) ? RecordResult::device_lost : RecordResult::submitted;
    }
private:
    bool on_owner() const noexcept { return owner_ == std::this_thread::get_id(); }
    bool create_contexts(ID3D11Device* device, std::size_t lanes) noexcept {
        for (std::size_t i = 0; i < lanes; ++i) {
            init_status_ = device->CreateDeferredContext(0, contexts_[i].GetAddressOf());
            if (FAILED(init_status_)) { reset(); return false; }
        }
        device_ = device; lanes_ = lanes;
        return true;
    }
    const std::thread::id owner_{std::this_thread::get_id()};
    std::array<ComPtr<ID3D11DeviceContext>, max_record_lanes> contexts_{};
    ComPtr<ID3D11Device> device_;
    DeferredDeviceInfo info_{};
    std::size_t lanes_{};
    HRESULT init_status_{S_FALSE};
    bool busy_{};
};
} // namespace av::render_mt
