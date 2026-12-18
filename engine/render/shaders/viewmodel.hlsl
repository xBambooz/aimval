#include "color_pipeline.hlsli"
struct ViewmodelLocalLight {
    float4 positionRadius;
    float4 color;
    float4 directionOuter;
    float4 inner;
};

cbuffer Model : register(b0) {
    float4x4 bones[256];
    float4x4 projection;
    float4 tint;
    float4 material;
    float4 emissive;
    float4 glowMask;  // x: 0 = glow.rgb, 1 = AEM green, 2 = albedo alpha
    float4 kuronami;  // x: 1 standard steel, 2 black steel, 3 standard water, 4 black water
    float4 viewTime;  // x: seconds, for the water seam scroll
    float4 surface;
    float4 iridescence;  // mode 1: diffuse offset, contrast, intensity; mode 2: minU, maxU, sheen
    float4 lightingFlags;  // x = valorant_lighting, y = local_count, z = shadows
    float4 sunDirection;
    float4 sunColor;
    float4 skyLight;
    float4 skyUp;
    row_major float4x4 viewToWorld;
    row_major float4x4 shadowMatrix;
    float4 shadowParams;
    ViewmodelLocalLight locals[4];
    float4 armTint;
    float4 armMaskInfo; // x = channel (0..3), y = mask strength (0 = off)
    float4 albedo;      // x = albedo lift, y = albedo floor (0 lift = off)
    float4 skinMode;    // x = skin shader mode, y = skip ACES, z/w = extra flags
    float4 skinParams;  // mode-specific scalar parameters
    float4 skinParams2; // mode-specific vector parameters
    float4 skinColor;   // mode-specific primary color
    float4 skinColor2;  // mode-specific secondary color
    float4 ambientIrradiance; // rgb baked map probe irradiance, a = 1 when present
    float4 ambientSh;         // rgb baked map SH vector, a = SH L0 scale
    float4 fadeAxis; // view to local X (cm), mode (0 off, 1 clip, 2 hot edge)
    float4 fadeNoise; // screen tiling per pixel, multiplier, offset
    float4 fadeClip; // front, thickness, opacity, LUT row
    float4 fadeEdge; // LUT min/max, power, intensity
    float4 fadeEmit; // base RGB, edge blend
    float4 fresnelLut; // exponent, base, value, row
};
Texture2D colorMap : register(t0);
Texture2D normalMap : register(t1);
Texture2D ormMap : register(t2);
Texture2D glowMap : register(t3);
Texture2D iridescenceMask : register(t4);
Texture2D iridescenceGradient : register(t5);
Texture2D shadowMap : register(t6);
Texture2D armMask : register(t7);
Texture2D skinTex0 : register(t8);
Texture2D skinTex1 : register(t9);
Texture2D fadeMask : register(t10);
Texture2D edgeLut : register(t11);
Texture2D rimLut : register(t12);
SamplerState materialSampler : register(s0);
SamplerState clampedSampler : register(s1);
SamplerComparisonState shadowSampler : register(s2);

struct Vertex {
    float3 p : POSITION;
    float3 n : NORMAL;
    float2 uv : TEXCOORD;
    uint4 joints : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
    float4 tangent : TANGENT;
};
struct Pixel {
    float4 clip : SV_Position;
    float3 p : TEXCOORD0;
    float3 n : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float4 t : TEXCOORD3;
    float3 lp : TEXCOORD4;
    float3 ln : TEXCOORD5;
};
Pixel vs_main(Vertex v) {
    float4x4 skin = bones[v.joints.x] * v.weights.x + bones[v.joints.y] * v.weights.y
        + bones[v.joints.z] * v.weights.z + bones[v.joints.w] * v.weights.w;
    Pixel o;
    o.p = mul(skin, float4(v.p, 1)).xyz;
    o.clip = mul(projection, float4(o.p, 1));
    o.n = mul((float3x3)skin, v.n);
    o.t = float4(mul((float3x3)skin, v.tangent.xyz), v.tangent.w);
    o.uv = v.uv;
    o.lp = v.p;
    o.ln = v.n;
    return o;
}

#if AV_COLOR_LEGACY
float3 srgb(float3 color) {
    return lerp(12.92 * color, 1.055 * pow(max(color, 0), 1.0 / 2.4) - .055,
                step(.0031308, color));
}
#else
float3 srgb(float3 color) { return av_color_encode(color); }
#endif

float3 sample_normal(Pixel i) {
    float3 n = normalize(i.n);
    float3 m = normalMap.Sample(materialSampler, i.uv).xyz * 2 - 1;
    m.xy *= material.xy;
    if (dot(i.t.xyz, i.t.xyz) > 1e-10) {
        float3 t = normalize(i.t.xyz);
        n = normalize(t * m.x + cross(n, t) * i.t.w * m.y + n * m.z);
    } else {
        float3 px = ddx(i.p);
        float3 py = ddy(i.p);
        float2 ux = ddx(i.uv);
        float2 uy = ddy(i.uv);
        float3 t = cross(py, n) * ux.x + cross(n, px) * uy.x;
        float3 b = cross(py, n) * ux.y + cross(n, px) * uy.y;
        float length2 = max(dot(t, t), dot(b, b));
        if (length2 > 1e-20)
            n = normalize((t * m.x + b * m.y) * rsqrt(length2) + n * m.z);
    }
    return n;
}

float3 blend_iridescence_grad(float3 n, float3 view_pos) {
    // PreludeToChaos_Vandal.blend AK_DemonStone_v1_MI: LayerWeight Facing mapped onto [minU, maxU].
    float facing = 1 - saturate(dot(n, -normalize(view_pos)));
    float u = lerp(iridescence.x, iridescence.y, facing);
    return iridescenceGradient.Sample(clampedSampler, float2(u, .5)).rgb;
}

#if AV_COLOR_LEGACY
float3 aces(float3 color) {
    color = mul(float3x3(.59719, .35458, .04823, .07600, .90834, .01566,
                        .02840, .13383, .83777), color / .6);
    float3 a = color * (color + .0245786) - .000090537;
    float3 b = color * (color * .983729 + .4329510) + .238081;
    return saturate(mul(float3x3(1.60475, -.53108, -.07367, -.10208, 1.10813, -.00605,
                                 -.00327, -.07276, 1.07602), a / b));
}
#else
float3 aces(float3 color) { return av_color_aces(color); }
#endif

float3 env_brdf_approx(float3 f0, float roughness, float ndv) {
    float4 r = roughness * float4(-1, -.0275, -.572, .022) +
               float4(1, .0425, 1.04, -.04);
    float a004 = min(r.x * r.x, exp2(-9.28 * ndv)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return max(0, f0 * ab.x + ab.y);
}

// Valorant lights 1P weapons and arms with its own reflection capture: every map's
// AresWorldSettings.AresAmbientReflection is AresCapture_WeaponsCharacter, a specified cubemap of
// Ares_HDRI_FirstPerson at Brightness 1.6 (Ascent SourceCubemapAngle 180, Duality 90). These are
// its L2 radiance SH in renderer world space (Y up) with Ascent's angle and the brightness applied.
// The HDRI sun (half the capture's energy in 0.004 sr) is clamped to luminance 50 before the
// projection: L2 SH would smear it over the whole sky, and the map sun already lights the gun.
// shortcut: L2 SH blurs mirror-like metal and bakes Ascent's yaw; ship the prefiltered cube and a
// per-map angle when glossy skins or more maps need it.
static const float3 first_person_sh[9] = {
    float3(2.54292, 2.07712, 2.17318), float3(1.31147, 1.13312, 1.45360),
    float3(0.86300, 0.61032, 0.49404), float3(-0.92556, -0.42798, -0.05801),
    float3(-0.80195, -0.37651, 0.07689), float3(0.39011, 0.33635, 0.31326),
    float3(-0.99093, -0.73966, -0.41325), float3(-0.97211, -1.08447, -1.29651),
    float3(0.71197, 0.64257, 0.60581),
};
// Average luminance of the whole capture, sun included and before Brightness, as UE mixes with.
static const float first_person_capture_average = .75568;

// Radiance around world direction d, widened from the L2 lobe toward the cosine lobe as
// roughness rises.
float3 first_person_reflection(float3 d, float roughness) {
    float w1 = lerp(1, 2.0 / 3, roughness);
    float w2 = lerp(1, .25, roughness);
    float3 c = first_person_sh[0] * .282095;
    c += w1 * .488603 * (first_person_sh[1] * d.y + first_person_sh[2] * d.z +
                         first_person_sh[3] * d.x);
    c += w2 * (1.092548 * (first_person_sh[4] * d.x * d.y + first_person_sh[5] * d.y * d.z +
                           first_person_sh[7] * d.x * d.z) +
               .315392 * first_person_sh[6] * (3 * d.y * d.y - 1) +
               .546274 * first_person_sh[8] * (d.x * d.x - d.z * d.z));
    return max(c, 0);
}

#include "phase06_lighting.hlsli"
float3 ggx_light(float3 normal, float3 view, float3 direction, float ndv,
                 float roughness, float3 f0, float3 diffuseColor, bool candidate) {
    static const float pi = 3.14159265;
    float ndl = saturate(dot(normal, direction));
    float3 halfAngle = view + direction;
    halfAngle *= rsqrt(max(dot(halfAngle, halfAngle), 1e-8));
    float ndh = saturate(dot(normal, halfAngle));
    float vdh = saturate(dot(view, halfAngle));
    float alpha = roughness * roughness;
    float a2 = alpha * alpha;
    float d = (ndh * a2 - ndh) * ndh + 1;
    float distribution = a2 / (pi * d * d);
    float k = (roughness + 1) * (roughness + 1) / 8;
    float visibility = .25 / (lerp(k, 1, ndv) * lerp(k, 1, ndl));
    float3 fresnel = lerp(f0, 1, candidate ? phase06_pow5(1 - vdh) : pow(1 - vdh, 5));
    return ndl * (diffuseColor * (1 - fresnel) / pi + distribution * visibility * fresnel);
}

float sun_shadow(float3 world, float3 worldNormal) {
    if (lightingFlags.z <= 0) {
        return 1;
    }
    float4 p = mul(float4(world + worldNormal * shadowParams.y, 1), shadowMatrix);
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

float sample_arm_mask(float2 uv) {
    if (armMaskInfo.y <= 0) {
        return 0;
    }
    float4 m = armMask.Sample(materialSampler, uv);
    int ch = (int)armMaskInfo.x;
    float value = ch == 1 ? m.g : (ch == 2 ? m.b : (ch == 3 ? m.a : m.r));
    return saturate(value * armMaskInfo.y);
}

float3 display_emission(float3 emitTint, float3 emitMask) {
    return emissive.rgb * emitTint * emitMask;
}

float3 kayo_hue_tint(float3 tint, float degrees, float saturation, float value) {
    // Rotate a linear team color around the luminance axis in YIQ space.
    float angle = degrees * .01745329252;
    float c = cos(angle);
    float s = sin(angle);
    float y = dot(tint, float3(.299, .587, .114));
    float i = dot(tint, float3(.596, -.274, -.322)) * saturation;
    float q = dot(tint, float3(.211, -.523, .312)) * saturation;
    float i2 = i * c - q * s;
    float q2 = i * s + q * c;
    float3 rotated = float3(y + .956 * i2 + .621 * q2,
                            y - .272 * i2 - .647 * q2,
                            y - 1.106 * i2 + 1.703 * q2);
    return max(rotated, 0) * value;
}

float3 kayo_arm_emission(float3 albedo, float orm_g, float arm_mask, float3 tint, float ndv,
                         float3 emissive_rgb) {
    // FP_Base_Skin_V5_S0_MI_PS: saturate(MRAE.g * 2 - 1.05) * Albedo * EmissiveBrightness.
    float mrae_emit = saturate(orm_g * 2.0 - 1.05);
    float panel = arm_mask * mrae_emit;
    if (panel <= 0) {
        return float3(0, 0, 0);
    }
    float lum = dot(albedo, float3(.2126, .7152, .0722));
    float depth = saturate(.50 * saturate(lum * 3.0) + .25 * saturate(mrae_emit * 5.0)
                           + .25 * saturate(ndv));
    // A subtle depth shift: deeper cooler edge tint into a slightly lifted adjacent-hue core.
    float3 deep_tint = kayo_hue_tint(tint, -12.0, 1.05, .84);
    float3 core_tint = kayo_hue_tint(tint, 3.0, 1.06, 1.10);
    float3 panel_tint = lerp(deep_tint, core_tint, depth);
    // Lift the Vulcan DF albedo ramp into ACES range while keeping its internal detail.
    float3 detail = .03 + pow(max(albedo, 0), .70);
    return panel_tint * emissive_rgb * detail * panel;
}

float2 material_fade(Pixel i) {
    if (fadeAxis.w == 0) return 0;
    float noise = fadeMask.Sample(materialSampler, i.clip.xy * fadeNoise.xy).r;
    float raw = 1 - dot(i.p, fadeAxis.xyz) + fadeClip.x + noise * fadeNoise.z;
    float s = saturate((1 + 2 * fadeClip.y) * (raw - fadeNoise.w) - fadeClip.y);
    float opacity = lerp(fadeClip.z, 1, saturate(2 * s));
    clip(lerp(opacity, 1, s) - .3333);
    return float2(raw, s);
}

float3 material_emission(float2 fade, float3 n, float3 view, float3 glow, float3 original) {
    if (fadeAxis.w > 1.5) {
        float s = fade.y;
        float u = saturate(lerp(fadeEdge.x, fadeEdge.y, s));
        float3 ramp = edgeLut.SampleLevel(clampedSampler, float2(.95 * u + .03125, fadeClip.w), 0).rgb;
        float3 hot = edgeLut.SampleLevel(clampedSampler, float2(.50625, fadeClip.w), 0).rgb;
        float power = fade.x < 1 ? pow(max(1 - fade.x, 0), fadeEdge.z) : 0;
        float3 edge = lerp(hot * power * fadeEdge.w, ramp, fadeEmit.w);
        float3 base = fadeEmit.rgb * glow.g;
        return lerp(lerp(base, edge, saturate(2 * s)), lerp(edge, base, saturate(2 * s - 1)), s);
    }
    if (fresnelLut.w > 0) {
        float x = max(1 - saturate(dot(n, view)), 1e-5);
        float f = saturate(fresnelLut.z * lerp(fresnelLut.y, 1, pow(x, fresnelLut.x)));
        return rimLut.SampleLevel(clampedSampler, float2(.95 * f + .025, fresnelLut.w), 0).rgb * glow.r;
    }
    return original;
}

// Packed linear masks: ambient occlusion, crack emission, inner sphere.
float3 inner_glow(float3 n, float3 v, float3 masks) {
    float core = pow(saturate(dot(n, v)), skinParams.x);
    float3 interior = skinColor.rgb * skinColor.a * masks.b * masks.r;
    return core * (interior + emissive.rgb * masks.g);
}

float3 skin_emission(Pixel i, float3 n, float3 v, float3 glow, float3 base_emit, float3 ch_emit) {
    if (skinMode.x == 11) return inner_glow(n, v, glow);
    if (skinMode.x > 8.5 && skinMode.x < 9.5) {
        return float3(0, 0, 0); // reconProjectedCamo suppresses glowMap emission
    }
    if (skinMode.x > 9.5 && skinMode.x < 10.5) {
        return ch_emit;
    }
    float3 out_e = base_emit;
    if (skinMode.x > 1.5 && skinMode.x < 2.5) {
        float n1 = skinTex0.Sample(materialSampler, i.uv * 1.6 + float2(0, -viewTime.x * .05)).r;
        float n2 = skinTex0.Sample(materialSampler, i.uv * 3.2 + float2(viewTime.x * .035, -viewTime.x * .09)).r;
        float smoke = smoothstep(.4, .95, n1 * .6 + n2 * .4);
        float pulse = .85 + .15 * sin(viewTime.x * 1.6);
        float edge = dot(out_e, float3(.333, .333, .333));
        float rim = pow(1 - abs(dot(n, v)), 3);
        return skinColor.rgb * skinParams.x * (edge * (.45 + .9 * smoke) * pulse + rim * (.35 + smoke) * .18);
    }
    if (skinMode.x > 2.5 && skinMode.x < 3.5) {
        float vein = glow.g;
        float feather = glowMap.SampleBias(materialSampler, i.uv, 2.25).g;
        float core = smoothstep(.025, .60, vein);
        return float3(.015, .42, 1.06) * core + float3(.012, .14, .47) * max(0, feather - vein) * .62;
    }
    if (skinMode.x > 3.5 && skinMode.x < 4.5) {
        float rim = pow(1 - abs(dot(n, v)), 3);
        float3 halfA = normalize(v + normalize(float3(-.55, .84, .76)));
        float glint = pow(max(0, dot(n, halfA)), 28);
        return out_e + float3(.025, .25, .54) * rim + float3(.55, .77, 1.) * glint * .34;
    }
    if (skinMode.x > 4.5 && skinMode.x < 5.5) {
        float2 tDx = ddx(i.uv) * 1.4;
        float2 tDy = ddy(i.uv) * 1.4;
        float trim = glow.r;
        float n0 = glowMap.Sample(materialSampler, i.uv - tDx).r;
        float n1 = glowMap.Sample(materialSampler, i.uv + tDx).r;
        float n2 = glowMap.Sample(materialSampler, i.uv - tDy).r;
        float n3 = glowMap.Sample(materialSampler, i.uv + tDy).r;
        float trimMin = min(min(n0, n1), min(n2, n3));
        float trimCore = saturate(trim - trimMin);
        float trimHalo = .25 * (n0 + n1 + n2 + n3);
        return out_e * (.045 * trim + .18 * trimHalo) + float3(1., .82, .58) * trimCore * .95;
    }
    return out_e;
}

float3 kuronami_water(float3 base, float3 aem, float2 uv) {
    float crystal = pow(saturate(aem.b), .66);
    float2 cuv = uv * 1.3 + viewTime.x * float2(.02, .06);
    float raw = iridescenceMask.Sample(materialSampler, cuv).r;
    float smoke = smoothstep(.002, .5, raw) * 6.6;
    float3 grad = iridescenceGradient.Sample(materialSampler, float2(saturate(raw), .5)).rgb;
    if (kuronami.x > 3.5) {
        return base + crystal * float3(.10, .12, .16) + base * .34 + grad * smoke * .12;
    }
    return base + crystal * 1.75 * float3(.15, .65, 1.20) + base * .46 + grad * smoke;
}

// Skin body pass.
float4 weapon_body(Pixel i, bool candidate) {
    float2 fade = material_fade(i);
    if (skinMode.z > 0.5) {
        // Three.js MeshBasicMaterial with toneMapped false and no map: the authored color
        // is shown directly and ignores scene lighting, shadows, and environment probes.
        return float4(srgb(saturate(tint.rgb)), 1);
    }
    float4 color = colorMap.Sample(materialSampler, i.uv) * tint;
    clip(color.a - emissive.w);
    if (albedo.x > 0) {
        // Upstream albedoLift/albedoFloor: floor + (1 - floor) * pow(albedo, lift).
        color.rgb = albedo.y + (1 - albedo.y) * pow(max(color.rgb, 0), albedo.x);
    } else {
        color.rgb = pow(max(color.rgb, 0), surface.x);
    }
    float mask = sample_arm_mask(i.uv);
    float3 panel_albedo = color.rgb;
    if (armTint.w > 0 && armMaskInfo.y <= 0) {
        color.rgb = lerp(color.rgb, color.rgb * armTint.rgb * 1.4, .45);
    }
    float3 n = sample_normal(i);
    float3 orm = ormMap.Sample(materialSampler, i.uv).rgb;
    if (armMaskInfo.y > 0 && armTint.w > 0) {
        float mrae_emit = saturate(orm.g * 2.0 - 1.05);
        float panel_weight = mask * saturate(mrae_emit * 8.0);
        color.rgb *= lerp(float3(1, 1, 1), armTint.rgb, panel_weight);
    }
    float3 glow = glowMap.Sample(materialSampler, i.uv).rgb;
    // three.js alphaMap multiplies diffuseColor.a (sampled from green) before blending, so the
    // additive Edge overlays fade their whole outgoing color by the mask.
    float alpha_out = color.a;
    if (albedo.z > .5) {
        alpha_out *= glow.g;
    }
    if (skinMode.x > 6.5 && skinMode.x < 8.5) {
        // Midas animated glow/line unlit shader.
        float alpha_m = color.a * skinParams.y;
        float3 out_c = color.rgb;
        if (skinMode.x < 7.5) {
            float mMain = skinTex0.Sample(materialSampler, frac(i.uv * skinParams2.zw + skinParams2.xy * viewTime.x)).r;
            float mNoise = skinTex1.Sample(materialSampler, frac(i.uv * skinColor2.zw + skinColor2.xy * viewTime.x)).r;
            float2 packed = colorMap.Sample(materialSampler, i.uv).rg;
            float gMask = max(packed.r, packed.g);
            out_c = skinColor.rgb * gMask * lerp(.35, 1., pow(max(mMain, 0), skinParams.z));
            alpha_m *= lerp(1., mNoise, saturate(skinParams.w / 6.));
        } else {
            float reveal = skinParams.x <= 0 ? 1. : smoothstep(skinParams.x - .05, skinParams.x + .05, i.uv.x);
            float shimmer = skinTex0.Sample(materialSampler, frac(i.uv * skinParams2.zw + skinParams2.xy * viewTime.x)).r;
            alpha_m *= reveal * lerp(.7, 1., shimmer);
        }
        return float4(srgb(out_c), alpha_m);
    }
    if (skinMode.x > 2.5 && skinMode.x < 3.5) {
        color.rgb = pow(max(color.rgb, 0), .75) * float3(1.12, 1.05, .99);
    } else if (skinMode.x > 5.5 && skinMode.x < 6.5) {
        float lMask = colorMap.Sample(materialSampler, i.uv).a;
        float core = smoothstep(.32, .84, lMask);
        float2 dx = ddx(i.uv) * .85;
        float2 dy = ddy(i.uv) * .85;
        float halo = .25 * (colorMap.Sample(materialSampler, i.uv - dx).a +
            colorMap.Sample(materialSampler, i.uv + dx).a +
            colorMap.Sample(materialSampler, i.uv - dy).a +
            colorMap.Sample(materialSampler, i.uv + dy).a);
        color.rgb = lerp(float3(1, .57, .22), float3(1, .94, .79), core);
        alpha_out *= min(1., 1.4 * core + .17 * halo);
    } else if (skinMode.x > 8.5 && skinMode.x < 9.5) {
        if (skinParams.x > 1.5) {
            float uMask = smoothstep(skinParams2.x, skinParams2.y, i.lp.z);
            float3 rcN = glowMap.Sample(materialSampler, i.uv).rgb;
            float rcNL = dot(rcN, float3(.2126, .7152, .0722));
            float3 rcChar = clamp(rcNL * .22 + .008, .008, .085).xxx * float3(.97, .985, 1.);
            color.rgb = lerp(color.rgb, rcChar, uMask);
        } else {
            float3 rcP = i.lp * .061 + skinParams2.xyz;
            rcP += .11 * sin(rcP.zxy * 2.7 + float3(.7, 2.1, 4.3));
            float3 rcW = pow(abs(normalize(i.ln)), 6.);
            rcW /= max(.001, rcW.x + rcW.y + rcW.z);
            float3 rcPat = glowMap.Sample(materialSampler, frac(rcP.yz)).rgb * rcW.x +
                glowMap.Sample(materialSampler, frac(rcP.xz)).rgb * rcW.y +
                glowMap.Sample(materialSampler, frac(rcP.xy)).rgb * rcW.z;
            float rcL = dot(color.rgb, float3(.2126, .7152, .0722));
            float rcM = skinParams.x > .5
                ? smoothstep(.05, .2, i.lp.z - 9.3) * smoothstep(1.15, 1.65, color.r / max(.008, max(color.g, color.b)))
                : smoothstep(.012, .065, rcL);
            float3 rcPaint = rcPat * clamp(pow(max(rcL, .001), .32) * 1.5, .38, 1.15);
            color.rgb = lerp(color.rgb, rcPaint, rcM);
        }
    }
    if (skinMode.x > 4.5 && skinMode.x < 5.5) {
        color.rgb *= 1 - .12 * glow.r;
    }
    if (skinMode.x > 9.5 && skinMode.x < 10.5) {
        orm = float3(glow.r, orm.g, orm.r);
    } else if (surface.w > .5) {
        orm = float3(glow.r, orm.g, orm.r);
        glow = color.rgb * glow.g;
    }
    if (iridescence.w > 1.5) {
        color.rgb = saturate(color.rgb + iridescence.z * blend_iridescence_grad(n, i.p));
    } else if (iridescence.z > 0) {
        // 1P_Iridescence3, recovered from SM5 bytecode: the gradient is read on its diagonal at
        // the facing term plus the albedo red times Diffuse Offset, and blended over the albedo by
        // saturate(AEM.b ^ Contrast * Intensity).
        float facing = saturate(dot(n, -normalize(i.p)));
        float q = facing + color.r * iridescence.x;
        float3 gradient = iridescenceGradient.Sample(materialSampler, float2(q, q)).rgb;
        float weight = saturate(pow(max(iridescenceMask.Sample(materialSampler, i.uv).r, 0), iridescence.y)
                                * iridescence.z);
        color.rgb = saturate(lerp(color.rgb, gradient, weight));
    }
    float roughness = max(.06, material.z * orm.g);
    float metalness = saturate(material.w * orm.b);
    float3 v = -normalize(i.p);
    float3 ch_emit = float3(0, 0, 0);
    if (skinMode.x > 9.5 && skinMode.x < 10.5) {
        float2 logoUv = float2(.5 - (i.lp.x - skinParams2.x) / skinParams2.z,
                               .5 - (i.lp.z - skinParams2.y) / skinParams2.w);
        float bounds = step(0., logoUv.x) * step(logoUv.x, 1.) * step(0., logoUv.y) * step(logoUv.y, 1.);
        float side = step(.5, abs(normalize(i.ln).y));
        float logo = skinTex0.Sample(clampedSampler, saturate(logoUv)).b * bounds * side * skinParams.w;
        float3 gold = iridescenceGradient.Sample(clampedSampler, float2(saturate(abs(dot(n, v))), .5)).rgb;
        color.rgb = lerp(color.rgb, gold, logo);
        metalness = lerp(metalness, .95, logo);
        roughness = lerp(roughness, .15, logo);
        float goldTrim = step(color.b * 1.25, color.g) * step(color.b * 1.5, color.r) *
                         step(color.r * .48, color.g) * step(.08, color.r);
        roughness = max(roughness, goldTrim * .36);
        float song = skinParams.y * skinParams.z;
        ch_emit = color.rgb * goldTrim * (.12 + skinParams.x * .30) +
                  skinColor.rgb * logo * (skinColor.a * skinParams.x + song) +
                  skinColor2.rgb * glow.g * song;
    }
    if (lightingFlags.x > 0) {
        static const float pi = 3.14159265;
        static const float3 luminance = float3(.2126, .7152, .0722);
        float3 diffuseColor = color.rgb * (1 - metalness);
        float3 f0 = lerp(.04, color.rgb, metalness);
        float ndv = saturate(dot(n, v));
        float3 worldPos = mul(float4(i.p, 1), viewToWorld).xyz;
        float3 worldNormal = normalize(mul(float4(n, 0), viewToWorld).xyz);
        float shadow = sun_shadow(worldPos, worldNormal);
        float skyLum = max(dot(skyLight.rgb, luminance), 1e-4);
        float3 diffuseSky = skyLight.rgb * max(1.0, 1.25 / skyLum);
        float worldY = dot(n, skyUp.xyz);
        float3 hemiSky = lerp(diffuseSky * .72, diffuseSky * 1.15, worldY * .5 + .5);
        float3 bakedAmbient = float3(0, 0, 0);
        if (ambientIrradiance.w > .5) {
            // Same baked diffuse decode as map_shader.inc, sampled at the eye's map probe.
            float l0 = max(ambientSh.w, 1e-4);
            float directional = max(0.0, dot(ambientSh.xyz,
                float3(worldNormal.x, worldNormal.y, -worldNormal.z)) + l0) / l0;
            bakedAmbient = ambientIrradiance.rgb * directional;
            // Match the sky fallback reference luminance so bright outdoor probes do not
            // blow out the first-person weapon while dim indoor probes keep their room light.
            float bakedLum = dot(bakedAmbient, luminance);
            bakedAmbient *= min(1.0, max(skyLum, 1.25) / max(bakedLum, 1e-4));
        }
        float3 ambientLight = ambientIrradiance.w > .5 ? bakedAmbient : hemiSky;
        float3 rgb = diffuseColor * (ambientLight * orm.r / pi);
        rgb += ggx_light(n, v, sunDirection.xyz, ndv, roughness, f0, diffuseColor, candidate) *
               sunColor.rgb * shadow;
        [loop] for (uint idx = 0; idx < (uint)lightingFlags.y; ++idx) {
            ViewmodelLocalLight local = locals[idx];
            float3 toLight = local.positionRadius.xyz - i.p;
            float d2 = dot(toLight, toLight);
            float3 direction = toLight * rsqrt(max(d2, 1e-8));
            float ratio = d2 * local.positionRadius.w;
            float attenuation = saturate(1 - ratio * ratio);
            attenuation *= attenuation / max(d2, .01);
            if (local.directionOuter.w >= 0) {
                float cone = dot(direction, local.directionOuter.xyz);
                attenuation *= smoothstep(local.directionOuter.w, local.inner.x, cone);
            }
            rgb += ggx_light(n, v, direction, ndv, roughness, f0, diffuseColor, candidate) *
                   local.color.rgb * attenuation;
        }
        float3 reflection = normalize(mul(float4(reflect(-v, n), 0), viewToWorld).xyz);
        float3 envLight = first_person_reflection(reflection, roughness);
        // UE ComputeMixingWeight with default cvars (mixing roughness .1 to .3, largest weight
        // 10000): rough reflections follow the local indirect diffuse brightness over the
        // capture's own average, so only near-mirror surfaces see the HDRI at full strength.
        float mixing = lerp(1, dot(ambientLight / pi, luminance) / first_person_capture_average,
                            smoothstep(0, 1, saturate(roughness * 5 - .5)));
        rgb += envLight * mixing * orm.r * env_brdf_approx(f0, roughness, ndv);
        if (surface.z < .5) {
            if (iridescence.w > 1.5) {
                glow *= blend_iridescence_grad(n, i.p);
            }
            float3 emitBase;
            if (armMaskInfo.y > 0) {
                emitBase = kayo_arm_emission(panel_albedo, orm.g, mask,
                    armTint.w > 0 ? armTint.rgb : float3(0, 0, 0), ndv, emissive.rgb);
            } else {
                float3 emitTint = armTint.w > 0 ? armTint.rgb : float3(1, 1, 1);
                float3 emitMask = glow;
                if (glowMask.x > .5) {
                    float m = glowMask.x < 1.5 ? glow.g : color.a;
                    emitMask = m.xxx;
                }
                // The alpha map already scales the whole outgoing color through alpha_out, so the
                // additive overlay's constant emissive must not be masked a second time.
                if (albedo.z > .5) {
                    emitMask = float3(1, 1, 1);
                }
                emitBase = display_emission(emitTint, emitMask);
            }
            rgb += material_emission(fade, n, v, glow, skin_emission(i, n, v, glow, emitBase, ch_emit));
        }
        if (armTint.w > 0 && armMaskInfo.y <= 0) {
            float armRim = pow(1 - saturate(dot(n, v)), 3);
            rgb += armTint.rgb * armRim * .35;
        }
        if (kuronami.x > 2.5 && kuronami.x < 4.5) {
            float2 wuv = i.uv + float2(.030, .050) * viewTime.x;
            rgb = kuronami_water(rgb, glowMap.Sample(materialSampler, wuv).rgb, i.uv);
        }
        if (skinMode.y < .5) {
            rgb = aces(rgb);
            float gray = dot(rgb, luminance);
            rgb = lerp(rgb, gray, .08 * smoothstep(.65, 1, gray));
        }
        return float4(srgb(rgb), alpha_out);
    }
    float3 l = normalize(float3(.6, 1, .8));
    float3 h = normalize(l - normalize(i.p));
    float nl = saturate(dot(n, l));
    float nv = saturate(dot(n, v));
    float nh = saturate(dot(n, h));
    float a2 = roughness * roughness;
    a2 *= a2;
    float denom = nh * nh * (a2 - 1) + 1;
    float d = a2 / (3.14159265 * denom * denom);
    float k = (roughness + 1) * (roughness + 1) * .125;
    float3 f0 = lerp(float3(.04, .04, .04), color.rgb, metalness);
    float oneMinusVh = 1 - saturate(dot(v, h));
    float3 f = f0 + (1 - f0) * (candidate ? phase06_pow5(oneMinusVh) : pow(oneMinusVh, 5));
    float3 spec = f * d / max(.001, 4 * lerp(nl, 1, k) * lerp(nv, 1, k));
    float3 illumination = .52 * orm.r + .96 * nl * float3(1, .89, .745)
        + .32 * saturate(dot(n, normalize(float3(-.8, .2, -.6)))) * float3(.323, .468, .687);
    float3 diffuse = color.rgb * illumination * (1 - metalness) / 3.14159265;
    float3 environment = f0 * orm.r * surface.y * metalness;
    float3 lit = diffuse + spec * nl + environment;
    if (surface.z < .5) {
        if (iridescence.w > 1.5) {
            glow *= blend_iridescence_grad(n, i.p);
        }
        float3 emitBase;
        if (armMaskInfo.y > 0) {
            emitBase = kayo_arm_emission(panel_albedo, orm.g, mask,
                armTint.w > 0 ? armTint.rgb : float3(0, 0, 0), nv, emissive.rgb);
        } else {
            float3 emitTint = armTint.w > 0 ? armTint.rgb : float3(1, 1, 1);
            float3 emitMask = glow;
            if (glowMask.x > .5) {
                float m = glowMask.x < 1.5 ? glow.g : color.a;
                emitMask = m.xxx;
            }
            if (albedo.z > .5) {
                emitMask = float3(1, 1, 1);
            }
            emitBase = display_emission(emitTint, emitMask);
        }
        lit += material_emission(fade, n, v, glow, skin_emission(i, n, v, glow, emitBase, ch_emit));
    }
    if (armTint.w > 0 && armMaskInfo.y <= 0) {
        float armRim = pow(1 - saturate(dot(n, v)), 3);
        lit += armTint.rgb * armRim * .35;
    }
    if (kuronami.x > .5 && kuronami.x < 2.5) {
        float2 wuv = i.uv + float2(.015, .025) * viewTime.x;
        float crystal = pow(saturate(glowMap.Sample(materialSampler, wuv).b), .66);
        lit += crystal * (kuronami.x < 1.5 ? float3(.10, .38, .70) : float3(.04, .06, .09));
    }
    if (kuronami.x > 2.5 && kuronami.x < 4.5) {
        float2 wuv = i.uv + float2(.030, .050) * viewTime.x;
        lit = kuronami_water(lit, glowMap.Sample(materialSampler, wuv).rgb, i.uv);
    }
    return float4(srgb(lit), alpha_out);
}

float4 ps_main(Pixel i) : SV_Target { return weapon_body(i, false); }
// No skin, hand, or effect is automatically routed to this capture candidate.
float4 ps_low_candidate(Pixel i) : SV_Target { return weapon_body(i, true); }

float4 ps_emissive(Pixel i) : SV_Target {
    float2 fade = material_fade(i);
    float4 color = colorMap.Sample(materialSampler, i.uv) * tint;
    clip(color.a - emissive.w);
    float3 glow = glowMap.Sample(materialSampler, i.uv).rgb;
    if (surface.w > .5) {
        glow = color.rgb * glow.g;
    }
    if (armMaskInfo.y > 0) {
        float3 n = sample_normal(i);
        float ndv = saturate(dot(n, -normalize(i.p)));
        float orm_g = ormMap.Sample(materialSampler, i.uv).g;
        float3 emission = kayo_arm_emission(color.rgb, orm_g, sample_arm_mask(i.uv),
            armTint.a > 0.5 ? armTint.rgb : float3(0, 0, 0), ndv, emissive.rgb);
        return float4(emission, 0);
    }
    if (iridescence.w > 1.5) {
        float3 n = sample_normal(i);
        glow *= blend_iridescence_grad(n, i.p);
    }
    float3 emitTint = armTint.a > 0.5 ? armTint.rgb : float3(1, 1, 1);
    float3 emitMask = glow;
    if (glowMask.x > .5) {
        float m = glowMask.x < 1.5 ? glow.g : color.a;
        emitMask = m.xxx;
    }
    if (skinMode.x == 11) return float4(inner_glow(sample_normal(i), -normalize(i.p), glow), 0);
    float3 original = display_emission(emitTint, emitMask);
    if (fadeAxis.w > 1.5 || fresnelLut.w > 0)
        original = material_emission(fade, sample_normal(i), -normalize(i.p), glow, original);
    return float4(original, 0);
}

// Skin ADS ring: white core and tinted glow from a soft mask. emissive is hue and visibility.
float4 ps_ads_ring(Pixel i) : SV_Target {
    float m = colorMap.Sample(materialSampler, i.uv).r;
    float core = smoothstep(.55, .95, m);
    float lum = dot(emissive.rgb, float3(.3, .59, .11));
    float lo = lerp(.04, .34, smoothstep(.25, .7, lum));
    float3 c = lerp(emissive.rgb * 1.25, float3(1, 1, 1), core * .85);
    return float4(c, clamp(smoothstep(lo, .62, m) * emissive.w, 0, .97));
}

// Gaia reticle mask: Catmull-Rom over the 128x512 projector mask (gaia-runtime.mjs maskBicubic).
float4 gaia_weights(float t) {
    float t2 = t * t;
    float t3 = t2 * t;
    return float4(-.5 * t + t2 - .5 * t3, 1. - 2.5 * t2 + 1.5 * t3,
                  .5 * t + 2. * t2 - 1.5 * t3, -.5 * t2 + .5 * t3);
}

float gaia_mask(float2 uv) {
    uint w, h;
    colorMap.GetDimensions(w, h);
    float2 size = float2(w, h);
    float2 p = uv * size - .5;
    float2 cell = floor(p);
    float2 f = p - cell;
    float4 wx = gaia_weights(f.x);
    float4 wy = gaia_weights(f.y);
    int2 last = int2(w, h) - 1;
    float result = 0;
    [unroll] for (int y = 0; y < 4; ++y) {
        [unroll] for (int x = 0; x < 4; ++x) {
            int2 texel = clamp(int2(cell) + int2(x - 1, y - 1), int2(0, 0), last);
            result += colorMap.Load(int3(texel, 0)).r * wx[x] * wy[y];
        }
    }
    return saturate(result);
}

// Gaia crystal reticle on the Lens bone: emissive is hue and visibility.
float4 ps_gaia_sight(Pixel i) : SV_Target {
    float field = gaia_mask(i.uv);
    float edge = max(fwidth(field) * .6, .003);
    float core = smoothstep(.03 - edge, .75 + edge, field);
    float alpha = emissive.w * clamp(core * .8 + field * .12, 0., .94);
    float3 radiance = lerp(emissive.rgb * 1.35, float3(1, 1, 1), core * .16);
    return float4(srgb(radiance * alpha), alpha);
}

// Gaia wing projector, additive: faint beam from the same mask.
float4 ps_gaia_projector(Pixel i) : SV_Target {
    float field = gaia_mask(i.uv);
    float alpha = emissive.w * field * field * .22;
    return float4(srgb(emissive.rgb * .65 * alpha), alpha);
}

// Primordium (Hellfire) fiery reflex sight reticle on the Lens bone: emissive is sourceHue and visibility.
float4 ps_primordium_sight(Pixel i) : SV_Target {
    float clock = viewTime.x;
    float2 drift = ormMap.Sample(materialSampler, i.uv * .5 + float2(0., clock * .045)).rg * 2. - 1.;
    float noise = normalMap.Sample(materialSampler, i.uv * float2(.7, 2.) + float2(0., -clock * .4)).r;
    float field = colorMap.Sample(clampedSampler, i.uv + drift * .004).r;
    field *= .78 + .22 * noise;
    float alpha = smoothstep(.015, .34, field) * i.t.w;
    float peak = max(max(emissive.r, emissive.g), emissive.b);
    float3 hue = emissive.rgb / max(peak, .001);
    float3 hot = emissive.r > emissive.b ? float3(1., .48, .018) : float3(.08, .65, 1.);
    float3 radiance = lerp(hue * 1.7, hot * 2., smoothstep(.16, .7, field) * .72);
    return float4(srgb(radiance), clamp(alpha * emissive.w, 0., .98));
}
