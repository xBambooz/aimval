#include "color_pipeline.hlsli"
cbuffer Material : register(b0) {
    float4x4 projection;
    float4 mode;
    float4 flags;
    float4 params;
    float4 tint;
    float4 coords[6];
};
Texture2D image : register(t0);
Texture2D auxiliary : register(t1);
SamplerState imageSampler : register(s0);
SamplerState auxSampler : register(s1);

struct Pixel {
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR;
    float depth : TEXCOORD1;
};

Pixel particle_vs(float3 p : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR) {
    Pixel output;
    output.position = mul(projection, float4(p, 1));
    output.uv = uv;
    output.color = color;
    output.depth = -p.z;
    return output;
}

float3 filmic(float3 linearColor) {
    const float3 Y = float3(.2722287, .6740818, .0536895);
    const float3x3 toAp1 = float3x3(.6131915, .3395121, .0473663,
        .0702069, .9163358, .0134500, .0206189, .1095673, .8706067);
    const float3x3 toWorking = float3x3(.9386394, 0, .0613606,
        0, .8307941, .1692059, 0, 0, 1);
    const float3x3 toAp0 = float3x3(.6954522, .1406787, .1638691,
        .0447946, .8596711, .0955343, -.0055259, .0040252, 1.0015007);
    const float3x3 fromAp0 = float3x3(1.4514393, -.2365107, -.2149286,
        -.0765538, 1.1762297, -.0996759, .0083161, -.0060324, .9977163);
    const float3x3 grade = float3x3(1.0653749, .0000014, -.0653710,
        -.0000003, 1.2036635, -.2036677, 0, 0, .9999996);
    const float3x3 toOutput = float3x3(1.7050515, -.6217907, -.0832584,
        -.1302571, 1.1408029, -.0105485, -.0240033, -.1289688, 1.1529717);
    float3 ap1 = mul(toAp1, max(linearColor, 0));
    const float luma = dot(ap1, Y);
    const float3 chroma = ap1 / max(luma, 1.e-6);
    const float ch = dot(chroma - 1, chroma - 1);
    const float amount = (1 - exp2(-4 * ch)) * (1 - exp2(-4 * luma * luma));
    ap1 = lerp(ap1, mul(float3x3(1.3704127, -.3292913, -.0636828,
        -.0834342, 1.0970910, -.0108616, -.0257933, -.0986256, 1.2036943), ap1), amount);
    ap1 = lerp(ap1, mul(toWorking, ap1), .6);
    float3 ap0 = mul(toAp0, ap1);
    float minimum = min(ap0.r, min(ap0.g, ap0.b));
    float maximum = max(ap0.r, max(ap0.g, ap0.b));
    float saturation = (max(maximum, 1.e-10) - max(minimum, 1.e-10)) / max(maximum, 1.e-2);
    float yc = (ap0.r + ap0.g + ap0.b + 1.75 * sqrt(max(0,
        ap0.b * (ap0.b - ap0.g) + ap0.g * (ap0.g - ap0.r) +
        ap0.r * (ap0.r - ap0.b)))) / 3;
    float sx = (saturation - .4) / .2;
    float tt = max(1 - abs(.5 * sx), 0);
    float s = .5 * (1 + sign(sx) * (1 - tt * tt));
    float gain = .05 * s;
    ap0 *= 1 + (yc <= .0533333 ? gain : yc >= .16 ? 0 : gain * (.08 / yc - .5));
    float hue = all(ap0 == ap0.r) ? 0 :
        degrees(atan2(1.7320508 * (ap0.g - ap0.b), 2 * ap0.r - ap0.g - ap0.b));
    float hueWeight = smoothstep(0, 1, 1 - abs(2 * hue / 135));
    ap0.r += hueWeight * hueWeight * s * (.03 - ap0.r) * .18;
    float3 working = max(mul(fromAp0, ap0), 0);
    working = lerp(dot(working, Y), working, .96);
    const float slope = .88, toeStrength = .45, shoulderStrength = .78;
    const float toeMatch = -.3902772, straightMatch = .9016409, shoulderMatch = -.6061863;
    float3 L = log10(max(working, 1.e-10));
    float3 straight = slope * (L + straightMatch);
    float3 toe = 2 * toeStrength / (1 + exp(-2 * slope / toeStrength * (L - toeMatch)));
    float3 shoulder = 1.04 - 2 * shoulderStrength /
        (1 + exp(2 * slope / shoulderStrength * (L - shoulderMatch)));
    toe = lerp(toe, straight, step(toeMatch, L));
    shoulder = lerp(straight, shoulder, step(shoulderMatch, L));
    float3 blend = 1 - saturate((L - toeMatch) / (shoulderMatch - toeMatch));
    float3 tone = lerp(toe, shoulder, blend * blend * (3 - 2 * blend));
    tone = max(lerp(dot(tone, Y), tone, .93), 0);
    return max(mul(toOutput, lerp(tone, mul(grade, tone), .6)), 0);
}

float3 tonemap(float3 x) {
    if (mode.y > .5) return filmic(x);
    return saturate(x * (2.51 * x + .03) / (x * (2.43 * x + .59) + .14));
}

float2 tiled(float2 uv, int k) {
    float s, c;
    sincos((coords[k].x + coords[k].y * mode.z) * 6.28, s, c);
    float2 rotated = float2(c * uv.x - s * uv.y, s * uv.x + c * uv.y);
    return (rotated + .5) * coords[k + 1].xy + coords[k + 1].zw + coords[k].zw * mode.z;
}

float4 particle_ps(Pixel vertex) : SV_TARGET {
    float2 uv = vertex.uv;
    float3 color = vertex.color.rgb, emission = 0;
    float opacity = 0;
    if (mode.x < .5) {
        if (flags.x > .5) uv = float2(1 - uv.y, uv.x);
        float4 texel = image.Sample(imageSampler, uv);
        if (flags.w > .5) {
            emission = texel.rgb * params.z;
        } else {
            float k = lerp(params.x, params.y, texel.g);
            float2 lookup = lerp(float2(k, (k + tint.x) / params.w),
                                 (tint.x + .5) / params.w, tint.y);
            emission = flags.y > .5 ? auxiliary.Sample(auxSampler, lookup).rgb : texel.g;
            emission *= params.z * (tint.z > .5 ? color : 1);
        }
        opacity = flags.z > .5 ? texel.a : texel.g;
    } else if (mode.x < 1.5) {
        float4 texel = image.Sample(imageSampler, uv);
        float gray = saturate(dot(texel.rgb, float3(.299, .587, .114)));
        emission = gray * color;
        opacity = flags.x > .5 ? gray : texel.a;
        if (flags.y > .5) opacity *= 1 - smoothstep(.25, 1, length(uv - .5) * 2);
    } else if (mode.x < 2.5) {
        opacity = image.Sample(imageSampler, saturate(uv)).r;
        emission = tint.rgb * opacity * color;
    } else if (mode.x < 3.5) {
        // FakeLighting_Test_1 compiled pixel shader (ColoredTransmittanceOnly): clamp(.3 * particle
        // color * Variant Color (1) * LUT * mask^4, 1, MaxValue 100) multiplies the HDR scene.
        // shortcut: its two soft depth fades are skipped (they only dim it), port them if the glow
        // still reads too strong where the card meets the gun.
        float mask = saturate(1 - length(uv - .5) * 2);
        mask *= mask;
        const float3 k = .3 * image.Sample(imageSampler, float2(params.x, .125)).rgb * color * mask * mask;
        return float4(clamp(k, 1, 100), 1);
    } else {
        float cameraFade = 1 - saturate((1 - abs(vertex.depth) * mode.w) * params.w);
        if (mode.x < 4.5) {
            float2 p = uv * 4 - 2;
            float2 q = float2(frac(atan2(p.y, p.x) * .159155), length(p)) - .5;
            float2 gx = ddx(uv), gy = ddy(uv);
            float2 auv = tiled(q, 2), buv = tiled(q, 4);
            auv.y = clamp(auv.y, .01, .99);
            buv.y = clamp(buv.y, .01, .99);
            opacity = auxiliary.SampleGrad(auxSampler, auv, gx, gy).r *
                auxiliary.SampleGrad(auxSampler, buv, gx, gy).r * cameraFade;
            emission = image.SampleGrad(imageSampler, tiled(q, 0), gx, gy).r * color;
        } else {
            float4 texel = image.Sample(imageSampler, tiled(uv - .5, 0));
            float a = auxiliary.Sample(auxSampler, tiled(uv - .5, 2)).r;
            opacity = pow(a, params.x) * texel.a * params.y * cameraFade;
            emission = pow(texel.rgb, params.z) * tint.rgb * color;
        }
    }
    opacity = saturate(opacity * vertex.color.a);
    return float4(max(emission, 0) * opacity, opacity);
}

float4 screen_vs(uint vertex : SV_VertexID) : SV_POSITION {
    float2 p = float2((vertex << 1) & 2, vertex & 2);
    return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 composite_ps(float4 position : SV_POSITION) : SV_TARGET {
    const float4 value = image.Load(int3(position.xy, 0));
    float3 color = tonemap(value.rgb);
    color = lerp(color * 12.92, 1.055 * pow(color, 1 / 2.4) - .055, step(.0031308, color));
    return float4(color, saturate(value.a));
}

// Inverse of av_color_aces: display-linear RGB back to scene-linear RGB.
float3 av_color_aces_inverse(float3 display) {
    float3 t = min(mul(float3x3(.643038, .311187, .045775, .059269, .931436, .009295,
                                .005962, .063929, .930118), saturate(display)), .99);
    float3 a = 1 - .983729 * t, b = .0245786 - .432951 * t, c = -(.000090537 + .238081 * t);
    float3 u = (-b + sqrt(max(b * b - 4 * a * c, 0))) / (2 * a);
    return max(.6 * mul(float3x3(1.764741, -.675778, -.088963, -.147028, 1.160252, -.013224,
                                 -.036337, -.162436, 1.198773), u), 0);
}

float3 av_color_decode(float3 encoded) {
    return lerp(encoded / 12.92, pow(max((encoded + .055) / 1.055, 0), 2.4),
                step(.04045, encoded));
}

// The gun is already tonemapped and sRGB encoded in the scene target, so undo both, scale the
// scene-linear color by the stacked light multiplier and tonemap again. Bright metal then rolls
// off through the ACES shoulder instead of being multiplied past white.
float4 light_ps(float4 position : SV_POSITION) : SV_TARGET {
    const int3 texel = int3(position.xy, 0);
    const float3 multiplier = clamp(image.Load(texel).rgb, 1, 100);
    const float3 encoded = auxiliary.Load(texel).rgb;
    const float3 lit = av_color_encode(av_color_aces(
        av_color_aces_inverse(av_color_decode(encoded)) * multiplier));
    // The combine blend computes dst * (1 + src); UNORM targets clamp src to [0, 1].
    return float4(saturate(lit / max(encoded, 1e-4) - 1), 1);
}
