// Proposed Phase 04 opt-in bindings. Not included in legacy shaders yet.
// Texture dimensions must match the active viewport (origin zero).
// Depth is single-sample D3D ZO from the SAME projection as the effect.
Texture2D<float> phase04Depth : register(t7);
Texture2D<float4> phase04Scene : register(t8); // immutable linear-light snapshot
SamplerState phase04Clamp : register(s2);
cbuffer Phase04 : register(b2) {
    float4 phase04Projection; // a, b, fade metres, max distortion pixels
    float4 phase04Viewport;   // width, height, depth available, scene available
};

float phase04_scene_metres(int2 pixel) {
    float z = phase04Depth.Load(int3(pixel, 0));
    return phase04Projection.y / (z - phase04Projection.x);
}
float phase04_fade(float2 pixel, float particleMetres) {
    float distance = phase04Projection.z;
    if (!isfinite(distance) || distance < 0) return 0;
    if (distance == 0) return 1;
    if (phase04Viewport.z < .5 || !isfinite(particleMetres) || particleMetres <= 0)
        return 0;
    float sceneMetres = phase04_scene_metres(int2(pixel));
    if (!isfinite(sceneMetres) || sceneMetres <= 0) return 0;
    return saturate((sceneMetres - particleMetres) / distance);
}
// Use only in a separate pass with a linear destination, premultiplied blend
// ONE / INV_SRC_ALPHA. The snapshot MUST NOT alias the output RTV.
// A shifted sample that crosses foreground geometry is rejected.
float4 phase04_refract(float2 pixel, float2 offsetPixels, float particleMetres, float coverage) {
    if (phase04Viewport.z < .5 || phase04Viewport.w < .5 ||
        !isfinite(particleMetres) || particleMetres <= 0 ||
        !all(isfinite(offsetPixels)) || !isfinite(coverage) ||
        !isfinite(phase04Projection.w) || phase04Projection.w <= 0)
        return 0;
    float2 size = phase04Viewport.xy;
    float limit = phase04Projection.w;
    float2 shifted = clamp(pixel + clamp(offsetPixels, -limit, limit), .5, size - .5);
    float shiftedDepth = phase04_scene_metres(int2(shifted));
    if (!isfinite(shiftedDepth) || shiftedDepth < particleMetres)
        shifted = pixel;
    float alpha = saturate(coverage) * phase04_fade(pixel, particleMetres);
    return float4(phase04Scene.SampleLevel(phase04Clamp, shifted / size, 0).rgb * alpha, alpha);
}
