#ifndef AV_COLOR_PIPELINE_HLSLI
#define AV_COLOR_PIPELINE_HLSLI
// Developer-only source switch. Never driven by a settings file or material.
// Keep the existing response until calibrated SDR captures justify a replacement.
#ifndef AV_COLOR_LEGACY
#define AV_COLOR_LEGACY 0
#endif

// Scene-linear input -> existing ACES approximation -> display-linear RGB.
// Exposure / 0.6 is inherited, NOT a measured Valorant value.
float3 av_color_aces(float3 color) {
    color = mul(float3x3(.59719, .35458, .04823, .07600, .90834, .01566,
                        .02840, .13383, .83777), color / .6);
    float3 a = color * (color + .0245786) - .000090537;
    float3 b = color * (color * .983729 + .4329510) + .238081;
    return saturate(mul(float3x3(1.60475, -.53108, -.07367, -.10208, 1.10813, -.00605,
                                 -.00327, -.07276, 1.07602), a / b));
}

// Display-linear RGB -> sRGB-encoded RGB for the UNORM (not SRGB) scene RTV.
// Alpha must never pass through this transfer. Do not encode sampled scene color again.
float3 av_color_encode(float3 rgb) {
    return lerp(rgb * 12.92, 1.055 * pow(max(rgb, 0), 1 / 2.4) - .055,
                step(.0031308, rgb));
}

// Fog constant is consumed in the existing encoded space. Its authored space
// is unverified; this is deliberately not a new physical fog model.
float3 av_color_fog_encoded(float3 encoded, float3 fogEncoded, float factor) {
    return lerp(encoded, fogEncoded, factor);
}
#endif
