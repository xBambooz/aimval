// Authored SM5 synthetic fixture ONLY. These registers are fixture-local,
// not claims about Unreal or AimVal production binding identity.
TextureCube<float4> fixtureCube : register(t0);
SamplerState fixtureSampler : register(s0);
cbuffer Fixture : register(b0) {
 float4 directionLod; // already transformed to documented cube space
 float4 enableBrightness; // x=explicit enable, y=brightness
};
float4 main() : SV_Target {
 if (enableBrightness.x != 1.0) return float4(0,0,0,1);
 return float4(fixtureCube.SampleLevel(fixtureSampler, directionLod.xyz,
     directionLod.w).rgb * enableBrightness.y, 1);
}
