// UE5 HeightFogCommon.ush GetExponentialHeightFog: one fog layer, no volumetric fog, no sky
// atmosphere. Constants come from av::height_fog_constants (metres, Y up). Returns inscattered
// light and the scene transmittance; composite in scene linear before tonemapping.
float4 av_height_fog(float4 color, float4 params, float4 directional, float4 extra,
                     float3 eyePosition, float3 world, float3 sunDirection) {
    float3 toReceiver = world - eyePosition;
    float lengthSqr = dot(toReceiver, toReceiver);
    float lengthInv = rsqrt(max(lengthSqr, 1e-8));
    float receiverDistance = lengthSqr * lengthInv;
    float rayLength = receiverDistance;
    float rayZ = toReceiver.y;
    float originZ = eyePosition.y;
    if (params.z > 0) {
        float t = params.z * lengthInv;
        originZ += t * toReceiver.y;
        rayZ -= t * toReceiver.y;
        rayLength = (1 - t) * receiverDistance;
    }
    float originTerms = extra.z * exp2(-max(-127, params.y * (originZ - params.x)));
    float falloff = max(-127, params.y * rayZ);
    float lineIntegral = originTerms * (abs(falloff) > .01 ? (1 - exp2(-falloff)) / falloff
                                                     : .693147 - .240227 * falloff);
    float sunFactor = pow(saturate(dot(toReceiver * lengthInv, sunDirection)), directional.w);
    float3 sun = directional.rgb * sunFactor *
        (1 - saturate(exp2(-lineIntegral * max(rayLength - extra.x, 0))));
    float transmittance = max(saturate(exp2(-lineIntegral * rayLength)), extra.y);
    if (params.w > 0 && receiverDistance > params.w) {
        return float4(0, 0, 0, 1);
    }
    return float4(color.rgb * (1 - transmittance) + sun, transmittance);
}

// Opaque and alpha blended surfaces (UE BLEND_Translucent): rgb * T + inscattering.
float3 av_apply_height_fog(float3 rgb, float4 color, float4 params, float4 directional,
                           float4 extra, float3 eyePosition, float3 world, float3 sunDirection) {
    if (color.w <= 0) return rgb;
    float4 f = av_height_fog(color, params, directional, extra, eyePosition, world, sunDirection);
    return rgb * f.a + f.rgb;
}
