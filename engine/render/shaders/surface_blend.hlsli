// Approximate the cooked overlay with the standard per-channel Overlay operation.
float3 surface_overlay(float3 base, float3 tint, float amount) {
    float3 low = 2 * base * tint;
    float3 high = 1 - 2 * (1 - base) * (1 - tint);
    return max(0, lerp(base, lerp(low, high, step(.5, base)), amount));
}

// Piana VALORANT_Blend: select diffuse alpha, Color Dodge, Map Range, B Opacity.
float surface_blend(float paint, float alphaA, float alphaB, bool useB,
                    float vertexMix, float vertexBlend, float opacityB) {
    float mask = saturate(useB ? alphaB : alphaA);
    float divisor = 1 - saturate(vertexMix) * mask;
    float dodge = paint <= 0 ? 0 : (divisor <= 0 ? 1 : saturate(paint / divisor));
    return saturate(lerp(vertexBlend, 1, dodge) * saturate(opacityB));
}
