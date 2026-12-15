// Synthetic SM5 compute fixture. Not a replacement for the runtime shader.
// Input: two float4 irradiance texels, two float4 SH texels, already sampled linear RGB.
StructuredBuffer<float4> inputTexels : register(t0);
RWStructuredBuffer<float4> outputValues : register(u0);
cbuffer Parameters : register(b0) { float k; float range; float l0; uint packed; };
float3 decodeIrr(float4 v) {
    float exponent = packed != 0 ? floor(v.a * 255 + .5) - 255 : 0;
    return v.rgb * (k * exp2(exponent));
}
[numthreads(1,1,1)]
void main(uint3 tid : SV_DispatchThreadID) {
    float4 a=inputTexels[0], b=inputTexels[1];
    float3 sh=lerp(inputTexels[2].rgb,inputTexels[3].rgb,.5)*(2*range)-range;
    outputValues[0]=float4(decodeIrr(lerp(a,b,.5)),1);
    outputValues[1]=float4(lerp(decodeIrr(a),decodeIrr(b),.5),1);
    outputValues[2]=float4(sh,l0);
}
