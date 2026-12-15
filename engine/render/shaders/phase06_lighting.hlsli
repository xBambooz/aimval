// AimVal-authored candidates. No imported shader bytecode or material inference.
// Keep specular energy: these approximate existing arithmetic, not Riot's current shader.
#ifndef AV_PHASE06_LIGHTING_HLSLI
#define AV_PHASE06_LIGHTING_HLSLI
float phase06_sun_angle(float cosine) {
    float x = clamp(cosine, -1.0, 1.0);
    float a = abs(x);
    float p = ((-0.0187293 * a + 0.0742610) * a - 0.2121144) * a + 1.5707288;
    p *= sqrt(max(0.0, 1.0 - a));
    return x < 0.0 ? 3.14159265359 - p : p;
}
float phase06_pow5(float x) {
    float x2 = x * x;
    return x2 * x2 * x;
}
float phase06_sun_lobe(float x, float roughness) {
    // Preserve the old out-of-range material behavior rather than guessing a clamp.
    if (roughness < 0.0 || roughness > 1.0)
        return pow(x, lerp(16.0, 2.0, roughness));
    float e = lerp(16.0, 2.0, roughness);
    float p2 = x * x;
    float p4 = p2 * p2;
    float p8 = p4 * p4;
    float p16 = p8 * p8;
    if (e <= 4.0) return lerp(p2, p4, (e - 2.0) / 2.0);
    if (e <= 8.0) return lerp(p4, p8, (e - 4.0) / 4.0);
    return lerp(p8, p16, (e - 8.0) / 8.0);
}
#endif
