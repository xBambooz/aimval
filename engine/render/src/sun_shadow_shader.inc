R"(
cbuffer MapSunShadow : register(b3) {
    row_major float4x4 shadowMatrix;
    float4 shadowParams;
    float4 shadowSunDirection;
    row_major float4x4 cascadeMatrices[3];
    float4 cascadeSplits;
    float4 cascadeBlends;
};
Texture2D shadowMap : register(t10);
Texture2DArray cascadeMaps : register(t11);
SamplerComparisonState shadowSampler : register(s7);

// openVaim app/site/next/js/BiMsX6Xn.js:4164 (f74986c), UL and three.js PCF directional
// shadows: bias, normal bias and a 3x3 compare filter. Outside the shadow frustum is lit.
float full_map_shadow(float3 world, float3 normal) {
    float4 p = mul(float4(world + normal * shadowParams.y, 1), shadowMatrix);
    float3 c = p.xyz / p.w;
    float2 uv = c.xy * float2(.5, -.5) + .5;
    if (any(uv < 0) || any(uv > 1) || c.z > 1) {
        return 1;
    }
    float z = c.z + shadowParams.x;
    float sum = 0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            sum += shadowMap.SampleCmpLevelZero(shadowSampler,
                                                uv + float2(x, y) * shadowParams.z, z);
        }
    }
    return sum / 9;
}

float cascade_shadow(uint index, float3 world, float3 normal) {
    float3 c = mul(float4(world + normal * .03, 1), cascadeMatrices[index]).xyz;
    float2 uv = c.xy * float2(.5, -.5) + .5;
    float cosine = saturate(dot(normal, shadowSunDirection.xyz));
    float slope = sqrt(1 - cosine * cosine) / max(cosine, .2);
    float z = c.z - (.00008 + .00006 * slope);
    static const float2 poisson[9] = {
        float2(0.00, 0.00), float2(-2.20, 0.45), float2(-0.58, -2.15),
        float2(2.25, -0.30), float2(0.45, 2.20), float2(1.45, 1.40),
        float2(-1.50, -1.35), float2(1.40, -1.55), float2(-1.45, 1.50)
    };
    float sum = 0;
    [unroll] for (uint i = 0; i < 9; ++i) {
        sum += cascadeMaps.SampleCmpLevelZero(shadowSampler,
            float3(uv + poisson[i] * cascadeSplits.w, index), z);
    }
    return sum / 9;
}

float sun_shadow(float3 world, float depth, float3 normal) {
    if (shadowParams.w == 0) {
        return 1;
    }
    if (cascadeSplits.w == 0 || depth >= cascadeSplits.z) {
        return full_map_shadow(world, normal);
    }
    uint index = depth < cascadeSplits.x ? 0 : depth < cascadeSplits.y ? 1 : 2;
    float shadow = cascade_shadow(index, world, normal);
    if (depth > cascadeBlends[index]) {
        float next = index < 2 ? cascade_shadow(min(index + 1, 2), world, normal)
                              : full_map_shadow(world, normal);
        shadow = lerp(shadow, next, smoothstep(cascadeBlends[index], cascadeSplits[index],
                                             depth));
    }
    return shadow;
}
)"
