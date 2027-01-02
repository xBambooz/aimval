#pragma once

#include <unknwn.h>

// The Reflex calls from NVAPI, answered by DXVK's ID3DLowLatencyDevice and VK_NV_low_latency2.
// Names and values follow NVAPI so latency code is the same on both systems.

struct ID3D11Device;

using NvU32 = std::uint32_t;
using NvU64 = std::uint64_t;
using NvAPI_Status = int;
inline constexpr NvAPI_Status NVAPI_OK = 0;
inline constexpr NvAPI_Status NVAPI_ERROR = -1;
inline constexpr NvAPI_Status NVAPI_INVALID_POINTER = -136;
inline constexpr NvAPI_Status NVAPI_NOT_SUPPORTED = -104;

enum NV_LATENCY_MARKER_TYPE : std::uint32_t {
    SIMULATION_START, SIMULATION_END, RENDERSUBMIT_START, RENDERSUBMIT_END,
    PRESENT_START, PRESENT_END, INPUT_SAMPLE, TRIGGER_FLASH,
};

struct NV_SET_SLEEP_MODE_PARAMS {
    NvU32 version;
    bool bLowLatencyMode;
    bool bLowLatencyBoost;
    bool bUseMarkersToOptimize;
    NvU32 minimumIntervalUs;
};
struct NV_LATENCY_MARKER_PARAMS {
    NvU32 version;
    NvU64 frameID;
    NV_LATENCY_MARKER_TYPE markerType;
};
struct NV_GET_SLEEP_STATUS_PARAMS {
    NvU32 version;
    bool bUseGameSleep;
    bool bFsVrr;
    bool bCplVsyncOn;
    NvU32 sleepIntervalUs;
};
struct NV_LATENCY_FRAME_REPORT {
    NvU64 frameID;
    NvU64 inputSampleTime;
    NvU64 simStartTime;
    NvU64 simEndTime;
    NvU64 renderSubmitStartTime;
    NvU64 renderSubmitEndTime;
    NvU64 presentStartTime;
    NvU64 presentEndTime;
    NvU64 driverStartTime;
    NvU64 driverEndTime;
    NvU64 osRenderQueueStartTime;
    NvU64 osRenderQueueEndTime;
    NvU64 gpuRenderStartTime;
    NvU64 gpuRenderEndTime;
    NvU32 gpuActiveRenderTimeUs;
    NvU32 gpuFrameTimeUs;
    std::uint8_t reserved[120];
};
struct NV_LATENCY_RESULT_PARAMS {
    NvU32 version;
    NV_LATENCY_FRAME_REPORT frameReport[64];
    std::uint8_t reserved[32];
};

inline constexpr NvU32 NV_SET_SLEEP_MODE_PARAMS_VER = 1;
inline constexpr NvU32 NV_LATENCY_MARKER_PARAMS_VER = 1;
inline constexpr NvU32 NV_GET_SLEEP_STATUS_PARAMS_VER = 1;
inline constexpr NvU32 NV_LATENCY_RESULT_PARAMS_VER = 1;

NvAPI_Status NvAPI_Initialize();
NvAPI_Status NvAPI_Unload();
NvAPI_Status NvAPI_D3D_SetSleepMode(IUnknown* device, NV_SET_SLEEP_MODE_PARAMS* params);
NvAPI_Status NvAPI_D3D_Sleep(IUnknown* device);
NvAPI_Status NvAPI_D3D_SetLatencyMarker(IUnknown* device, NV_LATENCY_MARKER_PARAMS* params);
NvAPI_Status NvAPI_D3D_GetSleepStatus(IUnknown* device, NV_GET_SLEEP_STATUS_PARAMS* params);
NvAPI_Status NvAPI_D3D_GetLatency(IUnknown* device, NV_LATENCY_RESULT_PARAMS* params);
