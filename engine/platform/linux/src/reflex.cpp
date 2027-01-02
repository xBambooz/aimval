#include <nvapi.h>

#include <wrl/client.h>

#include <atomic>

// Declared in DXVK's d3d11_interfaces.h, which is not installed. dxvk-nvapi uses it the same way.
struct ID3DLowLatencyDevice : IUnknown {
    virtual BOOL SupportsLowLatency() = 0;
    virtual HRESULT LatencySleep() = 0;
    virtual HRESULT SetLatencySleepMode(BOOL enable, BOOL boost, UINT32 minimum_interval_us) = 0;
    virtual HRESULT SetLatencyMarker(UINT64 frame, UINT32 marker) = 0;
    virtual HRESULT GetLatencyInfo(NV_LATENCY_RESULT_PARAMS* results) = 0;
};
__CRT_UUID_DECL(ID3DLowLatencyDevice, 0xf3112584, 0x41f9, 0x348d, 0xa5, 0x9b, 0x00, 0xb7, 0xe1, 0xd2, 0x85, 0xd6);

namespace {

using Microsoft::WRL::ComPtr;

std::atomic<bool> sleeping;
std::atomic<NvU32> interval;

ComPtr<ID3DLowLatencyDevice> low_latency(IUnknown* device)
{
    ComPtr<ID3DLowLatencyDevice> result;
    if (device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&result))) && !result->SupportsLowLatency())
        result.Reset();
    return result;
}

NvAPI_Status status(HRESULT result) { return SUCCEEDED(result) ? NVAPI_OK : NVAPI_ERROR; }

}

NvAPI_Status NvAPI_Initialize() { return NVAPI_OK; }
NvAPI_Status NvAPI_Unload() { return NVAPI_OK; }

NvAPI_Status NvAPI_D3D_SetSleepMode(IUnknown* device, NV_SET_SLEEP_MODE_PARAMS* params)
{
    const auto target = low_latency(device);
    if (!target) return NVAPI_NOT_SUPPORTED;
    const auto result = status(target->SetLatencySleepMode(params->bLowLatencyMode, params->bLowLatencyBoost,
                                                           params->minimumIntervalUs));
    if (result == NVAPI_OK) {
        sleeping = params->bLowLatencyMode;
        interval = params->minimumIntervalUs;
    }
    return result;
}

NvAPI_Status NvAPI_D3D_Sleep(IUnknown* device)
{
    const auto target = low_latency(device);
    return target ? status(target->LatencySleep()) : NVAPI_NOT_SUPPORTED;
}

NvAPI_Status NvAPI_D3D_SetLatencyMarker(IUnknown* device, NV_LATENCY_MARKER_PARAMS* params)
{
    const auto target = low_latency(device);
    return target ? status(target->SetLatencyMarker(params->frameID, params->markerType)) : NVAPI_NOT_SUPPORTED;
}

NvAPI_Status NvAPI_D3D_GetSleepStatus(IUnknown* device, NV_GET_SLEEP_STATUS_PARAMS* params)
{
    if (!low_latency(device)) return NVAPI_NOT_SUPPORTED;
    params->bUseGameSleep = sleeping;
    params->sleepIntervalUs = interval;
    return NVAPI_OK;
}

NvAPI_Status NvAPI_D3D_GetLatency(IUnknown* device, NV_LATENCY_RESULT_PARAMS* params)
{
    const auto target = low_latency(device);
    return target ? status(target->GetLatencyInfo(params)) : NVAPI_NOT_SUPPORTED;
}
