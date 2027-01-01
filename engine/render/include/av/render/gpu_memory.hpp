#pragma once

#include <dxgi1_4.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <optional>

namespace av {

// OS-accounted process usage/budget, not a sum of resource descriptor sizes.
// Local/non-local describe the DXGI segments (including UMA configurations).
struct GpuMemorySegment {
    std::uint64_t budget_bytes{};
    std::uint64_t current_usage_bytes{};
    std::uint64_t available_for_reservation_bytes{};
    std::uint64_t current_reservation_bytes{};
};

struct GpuMemorySnapshot {
    std::optional<GpuMemorySegment> local;
    std::optional<GpuMemorySegment> non_local;
};

// Read only, best effort. Obtain the actual device adapter, not the originally
// preferred adapter: device creation can fall back to another GPU. No driver
// or GPU queue flush is required. Unavailable segments remain disengaged.
[[nodiscard]] inline GpuMemorySnapshot query_gpu_memory(ID3D11Device* device) noexcept
{
    GpuMemorySnapshot snapshot;
    if (!device) return snapshot;

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> budget_adapter;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) ||
        FAILED(dxgi_device->GetAdapter(&adapter)) ||
        FAILED(adapter.As(&budget_adapter))) {
        return snapshot;
    }

    const auto query = [&](DXGI_MEMORY_SEGMENT_GROUP group)
        -> std::optional<GpuMemorySegment> {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        // A D3D11 client uses node 0 on the device's adapter.
        if (FAILED(budget_adapter->QueryVideoMemoryInfo(0, group, &info)))
            return std::nullopt;
        return GpuMemorySegment{info.Budget, info.CurrentUsage,
                                info.AvailableForReservation, info.CurrentReservation};
    };
    snapshot.local = query(DXGI_MEMORY_SEGMENT_GROUP_LOCAL);
    snapshot.non_local = query(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL);
    return snapshot;
}

} // namespace av
