// Synthetic standalone SM5 compute fixture, not a production manifest entry.
// Compile from repository root: fxc /T cs_5_0 /E cs_main /Fo phase04_color_probe.cso tools\lighting-regression\phase04_color_probe.hlsl
#include "../../engine/render/shaders/color_pipeline.hlsli"
RWStructuredBuffer<float4> result : register(u0);
// Dispatch(65,1,1), allocate 4097 float4 elements. Compare against CPU reference.
[numthreads(64,1,1)]
void cs_main(uint3 id : SV_DispatchThreadID) {
    if (id.x > 4096) return;
    float x = float(id.x) / 4096.0;
    float3 rgb = float3(x, x, x);
    float encoded = av_color_encode(rgb).r;
    float mapped = av_color_aces(rgb * 16.0).r;
    float fog = av_color_fog_encoded(float3(.2,.2,.2), float3(.8,.8,.8), x).r;
    result[id.x] = float4(encoded, mapped, fog, x);
}
