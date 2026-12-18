#include "color_pipeline.hlsli"
#include "ground_shadow.hlsli"
#include "sun_shadow.hlsli"
#include "surface_blend.hlsli"

struct LocalLight {
    float4 positionRadius;
    float4 color;
    float4 directionOuter;
    float4 inner;
};

cbuffer Frame : register(b0) {
    row_major float4x4 viewProjection;
    float4 eye;
    float4 sunDirection; // w is set for a static sun.
    float4 sunColor;
    float4 skyLight;
    float4 fog;
    float4 fogParams;
    float4 cameraRight;
    float4 cameraUp;
    float4 cameraForward;
    LocalLight lights[14];
    float4 lightingParams;
    float4 skyParams;
    float4 skyTint;
    AgentShadowParams agentShadows;
    float4 arenaSuns[4];
    float4 arenaFootprints[22];
    float4 heightFog;            // height, falloff, start, cutoff (metres)
    float4 heightFogDirectional; // rgb, exponent
    float4 heightFogExtra;       // directional start, min opacity, density, enabled
};

struct Mapping {
    float4 scaleOffset;
    float4 rotationUv;
};

cbuffer Door : register(b4) {
    row_major float4x4 doorWorld;
    float4 doorParams;
};

cbuffer Material : register(b1) {
    float4 baseColor;
    float4 emissive;
    float4 surface;
    float4 lightmap;
    uint4 flags;
    Mapping maps[5];
    float4 scroll[4];
    float4 emissionParams;
    float4 layerTint;
    float4 layerParams;
    float4 paintParams;
    float4 overlayParams;
};

Texture2D albedo : register(t0);
Texture2D normals : register(t1);
Texture2D properties : register(t2);
Texture2D occlusion : register(t3);
Texture2D emission : register(t4);
Texture2D bakedIrr : register(t5);
Texture2D bakedSH : register(t6);
Texture2D layerColor : register(t7);
Texture2D layerNormal : register(t8);
Texture2D screenTexture : register(t9);
Texture2D bakedAo : register(t17);
Texture2D surfaceOverlay : register(t18);
SamplerState colorSampler : register(s0);
SamplerState normalSampler : register(s1);
SamplerState propertySampler : register(s2);
SamplerState occlusionSampler : register(s3);
SamplerState emissionSampler : register(s4);
SamplerState linearClamp : register(s5);
SamplerState linearWrap : register(s6);
SamplerState layerSampler : register(s8);

struct Vertex {
    float3 world : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 color : COLOR;
    float2 lightUV : TEXCOORD2;
};

struct Pixel {
    float4 position : SV_Position;
    float3 world : POSITION;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 color : COLOR;
    float2 lightUV : TEXCOORD2;
    float depth : TEXCOORD3;
    nointerpolation float3 doorIrradiance : TEXCOORD4;
};

// A depth from the full matrix carries the rounding error of world coordinates, which is larger
// than the gap between a wall and what hangs on it. Taking it from w keeps that gap.
// Shadow matrices leave cameraUp.w at zero.
float4 clip_position(float3 world) {
    precise float4 position = mul(float4(world, 1), viewProjection);
    if (cameraUp.w != 0) position.z = position.w * cameraRight.w + cameraUp.w;
    return position;
}

Pixel map_vs(Vertex input) {
    Pixel output;
    float3 world = input.world;
    float3 normal = input.normal;
    float4 tangent = input.tangent;
    if (doorParams.x != 0) {
        world = mul(float4(input.world, 1), doorWorld).xyz;
        normal = mul(float4(input.normal, 0), doorWorld).xyz;
        tangent = float4(mul(float4(input.tangent.xyz, 0), doorWorld).xyz, input.tangent.w);
    }
    output.position = clip_position(world);
    output.world = world;
    output.normal = normal;
    output.tangent = tangent;
    output.uv = input.uv;
    output.uv1 = input.uv1;
    output.color = input.color;
    output.lightUV = input.lightUV;
    output.depth = output.position.w;
    output.doorIrradiance = doorParams.yzw;
    return output;
}

// Depth only stream for solid batches. It must compute the clip position with the exact
// expression map_vs uses, so the lit pass LESS_EQUAL test against the prepass depth holds.
struct DepthVertex {
    float3 world : POSITION;
};

float4 depth_vs(DepthVertex input) : SV_Position {
    float3 world = doorParams.x != 0
        ? mul(float4(input.world, 1), doorWorld).xyz : input.world;
    return clip_position(world);
}

float2 uv_for(Pixel input, uint index) {
    Mapping map = maps[index];
    float2 uv = (map.rotationUv.z != 0 ? input.uv1 : input.uv) * map.scaleOffset.xy;
    float c = map.rotationUv.x, s = map.rotationUv.y;
    float2 drift = 0;
    if (index != 3) {
        drift = scroll[min(index, 3)].xy * lightingParams.y;
    }
    return float2(c * uv.x - s * uv.y, s * uv.x + c * uv.y) + map.scaleOffset.zw + drift;
}

// openVaim app/site/next/js/BiMsX6Xn.js:4178-4213 (f74986c), b0, bv and _v.
// The original AVIF atlas carries irradiance/K without the packed exponent.
float3 baked_diffuse(float2 uv, float3 worldNormal) {
    float4 irradiance = bakedIrr.Sample(linearClamp, uv);
    float exponent = lightmap.w != 0 ? floor(irradiance.a * 255 + .5) - 255 : 0;
    float3 ue = float3(-worldNormal.z, worldNormal.x, worldNormal.y);
    float3 sh = bakedSH.Sample(linearClamp, uv).rgb * (2 * lightmap.y) - lightmap.y;
    float directional = max(0, dot(sh, ue.yzx) + lightmap.z) / lightmap.z;
    return irradiance.rgb * (lightmap.x * exp2(exponent) * directional);
}

// openVaim app/site/next/js/BiMsX6Xn.js:2201-2221,4164 (f74986c), ACES and cL.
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

#if AV_COLOR_LEGACY
float3 srgb(float3 rgb) {
    return lerp(rgb * 12.92, 1.055 * pow(max(rgb, 0), 1 / 2.4) - .055,
                step(.0031308, rgb));
}
#else
float3 srgb(float3 rgb) { return av_color_encode(rgb); }
#endif

float3 mapped_normal(Pixel input, float3 normal, float2 uv, float3 bump) {
    // Derivatives preserve the tangent frame when glTF did not supply tangents
    // and when a texture uses KHR_texture_transform or a different UV set.
    float3 dx = ddx(input.world), dy = ddy(input.world);
    float2 tx = ddx(uv), ty = ddy(uv);
    float3 tangent = cross(normal, dy) * tx.x + cross(dx, normal) * ty.x;
    float3 bitangent = cross(normal, dy) * tx.y + cross(dx, normal) * ty.y;
    float size = max(dot(tangent, tangent), dot(bitangent, bitangent));
    return size > 1e-16
        ? normalize((tangent * bump.x + bitangent * bump.y) * rsqrt(size) + normal * bump.z)
        : normal;
}

float3 surface_normal(Pixel input, float3 normal, float2 uv, float3 bump,
                      float2 scale, float3 rotationUv) {
    float3 tangent = input.tangent.xyz - normal * dot(normal, input.tangent.xyz);
    if (rotationUv.z != 0 || any(abs(scale) < 1e-5) || dot(tangent, tangent) <= .01) {
        return mapped_normal(input, normal, uv, bump);
    }
    tangent = normalize(tangent);
    float3 bitangent = cross(normal, tangent) * input.tangent.w;
    float c = rotationUv.x, s = rotationUv.y;
    float3 u = normalize(tangent * (c / scale.x) - bitangent * (s / scale.y));
    float3 v = normalize(tangent * (s / scale.x) + bitangent * (c / scale.y));
    return normalize(u * bump.x + v * bump.y + normal * bump.z);
}

static const float pi = 3.14159265;
static const float3 luminance = float3(.2126, .7152, .0722);

// After AO and shadowing, leave surface luminance through 0.25 alone and scale RGB
// together by one continuous, monotone gain that approaches two stops at high luminance.
float3 highlight_response(float3 rgb) {
    float excess = max(dot(rgb, luminance) - .25, 0);
    return rgb * (1 - .75 * excess / (excess + .25));
}

bool has_baked_sun() {
    return sunDirection.w != 0 && lightmap.x > 0;
}

float map_sun_visibility(Pixel input, float3 geometric) {
    if (has_baked_sun()) return 0;
    if (shadowParams.w != 0) {
        return sun_shadow(input.world, input.depth, geometric);
    }
    return lightmap.x > 0 ? bakedAo.Sample(linearClamp, input.lightUV).a : 1;
}

float3 illuminate(Pixel input, float3 normal, float3 geometric) {
    float3 direct = sunColor.rgb * saturate(dot(normal, sunDirection.xyz)) *
                    map_sun_visibility(input, geometric);
    [loop] for (uint i = 0; i < (uint)eye.w; ++i) {
        LocalLight light = lights[i];
        float3 toLight = light.positionRadius.xyz - input.world;
        float d2 = dot(toLight, toLight);
        float ratio = d2 * light.positionRadius.w;
        if (ratio >= 1.0) continue;
        float3 direction = toLight * rsqrt(max(d2, 1e-8));
        float attenuation = 1 - ratio * ratio;
        attenuation *= attenuation / max(d2, .01);
        if (light.directionOuter.w >= 0) {
            float cone = dot(direction, light.directionOuter.xyz);
            attenuation *= smoothstep(light.directionOuter.w, light.inner.x, cone);
        }
        direct += light.color.rgb * (attenuation * saturate(dot(normal, direction)));
    }
    return direct;
}

float3 ggx_light(float3 normal, float3 view, float3 direction, float ndv,
                 float roughness, float3 f0, float3 diffuseColor) {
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
    float3 fresnel = lerp(f0, 1, pow(1 - vdh, 5));
    return ndl * (diffuseColor * (1 - fresnel) / pi + distribution * visibility * fresnel);
}

float3 env_brdf_approx(float3 f0, float roughness, float ndv) {
    float4 r = roughness * float4(-1, -.0275, -.572, .022) +
               float4(1, .0425, 1.04, -.04);
    float a004 = min(r.x * r.x, exp2(-9.28 * ndv)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return max(0, f0 * ab.x + ab.y);
}

float3 valorant_light(Pixel input, float3 normal, float3 geometric, float3 bakeNormal,
                      float3 color, float ao) {
    float roughness = surface.x > .01 ? clamp(surface.x, .25, .96) : .82;
    float metallic = 0;
    if (flags.x & 4) {
        float2 rm = properties.Sample(propertySampler, uv_for(input, 2)).gb * surface.xy;
        roughness = clamp(rm.x, .08, 1);
        metallic = saturate(rm.y);
    }
    float3 diffuseColor = color * (1 - metallic);
    float3 f0 = lerp(.04, color, metallic);
    float3 toEye = eye.xyz - input.world;
    float3 view = toEye * rsqrt(max(dot(toEye, toEye), 1e-8));
    float ndv = saturate(dot(normal, view));
    float3 ambient = any(input.doorIrradiance > 0) ? input.doorIrradiance :
        skyLight.rgb * (.5 + .5 * normal.y);
    float3 light = lightmap.x > 0 ? baked_diffuse(input.lightUV, bakeNormal) : ambient;
    // Empirical correction for magenta bounce in packed atlases. Above diffuse
    // white, trim blue on cool surfaces without darkening warm sunlit materials.
    if (lightmap.w != 0) {
        float deficit = max(0, min(light.r, light.b) - light.g);
        float bright = smoothstep(.75, 1.25, light.g / pi);
        float3 reflected = diffuseColor * light;
        float cool = smoothstep(.25, .75, reflected.b / max(reflected.r, .001));
        light.g += (1 - bright) * min(deficit, light.g * .25);
        light.b -= bright * cool * min(2 * deficit, light.b * .35);
    }
    float bakedOcclusion = lightmap.x > 0 ? bakedAo.Sample(linearClamp, input.lightUV).r : 1;
    float3 rgb = diffuseColor * (light * ao * bakedOcclusion / pi);
    rgb += ggx_light(normal, view, sunDirection.xyz, ndv, roughness, f0, diffuseColor) *
           sunColor.rgb * map_sun_visibility(input, geometric);
    [loop] for (uint i = 0; i < (uint)eye.w; ++i) {
        LocalLight local = lights[i];
        float3 toLight = local.positionRadius.xyz - input.world;
        float d2 = dot(toLight, toLight);
        float ratio = d2 * local.positionRadius.w;
        if (ratio >= 1.0) continue;
        float3 direction = toLight * rsqrt(max(d2, 1e-8));
        float attenuation = 1 - ratio * ratio;
        attenuation *= attenuation / max(d2, .01);
        if (local.directionOuter.w >= 0) {
            float cone = dot(direction, local.directionOuter.xyz);
            attenuation *= smoothstep(local.directionOuter.w, local.inner.x, cone);
        }
        rgb += ggx_light(normal, view, direction, ndv, roughness, f0, diffuseColor) *
               local.color.rgb * attenuation;
    }
    float3 reflection = reflect(-view, normal);
    float sky = lerp(.55, 1, saturate(reflection.y));
    float ground = lerp(.55, .24, saturate(-reflection.y));
    float sun = has_baked_sun() ? 0 :
        pow(saturate(dot(reflection, sunDirection.xyz)), lerp(16, 2, roughness));
    float3 environment = skyLight.rgb * (reflection.y >= 0 ? sky : ground) +
                         sunColor.rgb * (.10 * sun);
    float bounce = clamp(dot(light / pi, luminance), .18, 1);
    float specBounce = (flags.x & 256) ? lerp(bounce, max(bounce, .42), metallic) : bounce;
    // Use the local baked probe for indirect specular on moving panels.
    float3 indirectSpecular = any(input.doorIrradiance > 0)
        ? light / pi : environment * specBounce;
    return rgb + indirectSpecular * ao * env_brdf_approx(f0, roughness, ndv);
}

float arena_shadow(uint index, float3 world, float3 normal) {
    if (shadowParams.w == 0) return 1;
    float4 p = float4(world + normal * shadowParams.y, 1);
    float3 clipPosition = index == 0 ? mul(p, shadowMatrix).xyz
                                    : mul(p, cascadeMatrices[max(1, index) - 1]).xyz;
    float2 uv = clipPosition.xy * float2(.5, -.5) + .5;
    if (any(uv < 0) || any(uv > 1) || clipPosition.z > 1) return 1;
    float z = clipPosition.z + shadowParams.x;
    float visibility = 0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 tap = uv + float2(x, y) * (2 * shadowParams.z);
            visibility += index == 0 ? shadowMap.SampleCmpLevelZero(shadowSampler, tap, z)
                : cascadeMaps.SampleCmpLevelZero(shadowSampler, float3(tap, max(1, index) - 1), z);
        }
    }
    return visibility / 9;
}

// Cardinal samples of openVaim's procedural PMREM at roughness 1 and .8.
// The arena's floor, walls and crates use cardinal normals and roughness .95.
float3 arena_environment(float3 direction, float sharper) {
    float3 x = direction.x >= 0
        ? lerp(float3(.6949, .7006, .7074), float3(.7283, .7367, .7457), sharper)
        : lerp(float3(.6665, .6786, .6910), float3(.7081, .7209, .7340), sharper);
    float3 y = direction.y >= 0
        ? lerp(float3(.1983, .2011, .2040), float3(.0762, .0772, .0782), sharper)
        : lerp(float3(.9972, 1.0026, 1.0098), float3(1.0457, 1.0461, 1.0503), sharper);
    float3 z = direction.z >= 0
        ? lerp(float3(.6840, .6921, .7009), float3(.7180, .7286, .7396), sharper)
        : lerp(float3(.6699, .6813, .6931), float3(.7098, .7223, .7352), sharper);
    float3 weight = direction * direction;
    return x * weight.x + y * weight.y + z * weight.z;
}

// openVaim's approved arena rig uses contact occlusion on indirect diffuse only.
float3 arena_light(Pixel input, float3 normal, float3 color) {
    float nearGround = exp(-max(input.world.y, 0) * 3);
    float ao = 1;
    [loop] for (uint i = 0; i < 22; ++i) {
        float4 box = arenaFootprints[i];
        float d = length(max(abs(input.world.xz - box.xy) - box.zw, 0));
        ao *= 1 - .32 * exp(-d * 3.1) * nearGround;
    }
    float2 edge = abs(abs(input.world.xz) - 26.8224);
    ao *= 1 - .24 * exp(-min(edge.x, edge.y) * 2.8) * nearGround;
    float3 diffuse = color / pi;
    // Linear RGB for #777568, #e6edf2 and #fff0cf.
    float3 hemi = lerp(float3(.184475, .177888, .138432), float3(.791298, .846873, .887923),
                       .5 + .5 * normal.y) * 1.8;
    const float3 sunColor = float3(1, .871367, .623960) * .55;
    const float roughness = .95;
    const float a2 = roughness * roughness * roughness * roughness;
    float3 view = normalize(eye.xyz - input.world);
    float ndv = saturate(dot(normal, view));
    float3 irradiance = arena_environment(normal, 0);
    float3 reflection = normalize(lerp(reflect(-view, normal), normal, a2));
    float3 radiance = arena_environment(reflection, .25);
    float3 specular = env_brdf_approx(.04, roughness, ndv);
    float3 rgb = (diffuse * hemi + color * (1 - specular) * irradiance) * max(ao, .42)
               + specular * radiance;
    [unroll] for (uint sun = 0; sun < 4; ++sun) {
        float3 direction = arenaSuns[sun].xyz;
        float ndl = saturate(dot(normal, direction));
        if (ndl <= 0) continue;
        float3 halfAngle = normalize(direction + view);
        float ndh = saturate(dot(normal, halfAngle));
        float vdh = saturate(dot(view, halfAngle));
        float d = (ndh * a2 - ndh) * ndh + 1;
        float distribution = a2 / (pi * d * d);
        float gv = ndl * sqrt(ndv * ndv * (1 - a2) + a2);
        float gl = ndv * sqrt(ndl * ndl * (1 - a2) + a2);
        float visibility = .5 / max(gv + gl, 1e-6);
        float fresnel = lerp(.04, 1, exp2((-5.55473 * vdh - 6.98316) * vdh));
        rgb += (diffuse + distribution * visibility * fresnel) * ndl * sunColor *
               arena_shadow(sun, input.world, normal);
    }
    return rgb;
}

// UE5 HeightFogCommon.ush GetExponentialHeightFog: one fog layer, no volumetric fog,
// no sky atmosphere. Returns inscattered light and the scene transmittance.
float4 height_fog(float3 world) {
    float3 toReceiver = world - eye.xyz;
    float lengthSqr = dot(toReceiver, toReceiver);
    float lengthInv = rsqrt(max(lengthSqr, 1e-8));
    float receiverDistance = lengthSqr * lengthInv;
    float rayLength = receiverDistance;
    float rayZ = toReceiver.y;
    float originZ = eye.y;
    if (heightFog.z > 0) {
        float t = heightFog.z * lengthInv;
        originZ += t * toReceiver.y;
        rayZ -= t * toReceiver.y;
        rayLength = (1 - t) * receiverDistance;
    }
    float originTerms = heightFogExtra.z * exp2(-max(-127, heightFog.y * (originZ - heightFog.x)));
    float falloff = max(-127, heightFog.y * rayZ);
    float lineIntegral = originTerms * (abs(falloff) > .01 ? (1 - exp2(-falloff)) / falloff
                                                     : .693147 - .240227 * falloff);
    float sunFactor = pow(saturate(dot(toReceiver * lengthInv, sunDirection.xyz)),
                          heightFogDirectional.w);
    float3 directional = heightFogDirectional.rgb * sunFactor *
        (1 - saturate(exp2(-lineIntegral * max(rayLength - heightFogExtra.x, 0))));
    float transmittance = max(saturate(exp2(-lineIntegral * rayLength)), heightFogExtra.y);
    if (heightFog.w > 0 && receiverDistance > heightFog.w) {
        transmittance = 1;
        directional = 0;
    }
    return float4(fog.rgb * (1 - transmittance) + directional, transmittance);
}

// Scene-linear, before tonemapping, as UE composites height fog.
float3 apply_height_fog(float3 rgb, float3 world) {
    if (fog.w <= 0 || heightFogExtra.w <= 0) return rgb;
    float4 f = height_fog(world);
    return rgb * f.a + f.rgb;
}

float3 apply_map_fog(float3 rgb, float depth) {
    if (fog.w <= 0 || heightFogExtra.w > 0) return rgb;
    float factor = smoothstep(fogParams.x, fogParams.y, depth);
    if (fogParams.z > 0) {
        float thickness = max(0, depth - fogParams.x) * fogParams.z;
        factor = (1 - exp(-thickness * thickness)) * fogParams.w;
    }
#if AV_COLOR_LEGACY
    return lerp(rgb, fog.rgb, factor);
#else
    return av_color_fog_encoded(rgb, fog.rgb, factor);
#endif
}

// Smooth compression blocks on magnified legacy surfaces. Keep high contrast edges
// and let the normal anisotropic sampler handle oblique and distant surfaces.
float3 reconstruct_albedo(float2 uv, float3 center) {
    uint w, h;
    albedo.GetDimensions(w, h);
    float2 size = float2(w, h);
    float2 dx = ddx(uv) * size, dy = ddy(uv) * size;
    float weight = 1 - smoothstep(.04, .25, max(dot(dx, dx), dot(dy, dy)));
    [branch] if (weight <= 0 || max(w, h) > 256) return center;
    float2 stepUV = .85 / size;
    float3 mean = .25 * (albedo.SampleLevel(colorSampler, uv + stepUV, 0).rgb +
                          albedo.SampleLevel(colorSampler, uv - stepUV, 0).rgb +
                          albedo.SampleLevel(colorSampler, uv + float2(stepUV.x, -stepUV.y), 0).rgb +
                          albedo.SampleLevel(colorSampler, uv + float2(-stepUV.x, stepUV.y), 0).rgb);
    float3 delta = abs(mean - center);
    return lerp(center, mean, weight * .75 * (1 - smoothstep(.02, .08, max(delta.r, max(delta.g, delta.b)))));
}

float material_alpha(float alpha) {
    return emissionParams.z > 0 ? pow(saturate(alpha), emissionParams.z) : alpha;
}

float4 shade(Pixel input, bool front, bool masked) {
    bool valorant = lightingParams.x != 0;
    // openVaim 1.5.0 map-style-v1: flat map surfaces sample only the 1x1 mip.
    // Cutout and blended surfaces keep their textures, as upstream does.
    bool flat = lightingParams.z > 0 && !masked && flags.y == 0;
    float4 color = (flags.x & 576)
        ? float4(baseColor.rgb, baseColor.a * (flags.y == 1 ? input.color.a : 1.0))
        : baseColor * input.color;
    float diffuseAlpha = 1;
    float emissionMask = 0;
    if (flags.x & 1) {
        float2 uv = uv_for(input, 0);
        float4 sampled = flat ? albedo.SampleLevel(colorSampler, uv, 16)
                              : albedo.Sample(colorSampler, uv);
        emissionMask = material_alpha(sampled.a);
        if (valorant && !flat && (flags.x & 2048)) sampled.rgb = reconstruct_albedo(uv, sampled.rgb);
        // Split overlays store layer B in the base slot. Apply its mask before vertex coverage.
        if (!(flags.x & 64) && layerParams.z > 0) {
            sampled.a = pow(saturate(sampled.a), layerParams.z);
        }
        sampled.a = material_alpha(sampled.a);
        diffuseAlpha = sampled.a;
        color *= sampled;
    }
    if (masked) {
        clip(color.a - emissive.w);
    }
    if (flags.y == 2) {
        return float4(lerp(1, color.rgb, color.a), 1);
    }

    float3 face = cross(ddy(input.world), ddx(input.world));
    bool hasAuthoredNormal = dot(input.normal, input.normal) > .01;
    float3 authoredNormal = normalize(hasAuthoredNormal ? input.normal : face);
    float3 geometric = authoredNormal * (hasAuthoredNormal && !front ? -1 : 1);
    // Directional foliage bakes reference the authored normal on both faces.
    float3 bakeNormal = (flags.x & 1024) ? authoredNormal : geometric;
    if (flags.w != 0) {
        float3 rgb = arena_light(input, geometric, color.rgb);
        rgb *= agent_ground_visibility(input.world, geometric, agentShadows);
        return float4(apply_map_fog(srgb(aces(highlight_response(rgb * .82))), input.depth),
                      color.a);
    }
    float3 normal = geometric;
    if (flags.x & 2) {
        float2 uv = uv_for(input, 1);
        float3 bump = normals.Sample(normalSampler, uv).xyz * 2 - 1;
        if (flags.x & 32) {
            bump.z = sqrt(saturate(1 - dot(bump.xy, bump.xy)));
        }
        bump.xy *= surface.z * .25;
        normal = valorant
            ? surface_normal(input, geometric, uv, bump, maps[1].scaleOffset.xy, maps[1].rotationUv.xyz)
            : mapped_normal(input, geometric, uv, bump);
    }
    float debugBlend = flags.y == 1 ? color.a : 0;
    if (flags.x & 64) {
        // UE horizontal axes are -Z and X in the map's meter coordinates.
        float2 uv = ((flags.x & 8192) ? float2(-input.world.z, input.world.x) : input.uv) * layerTint.w;
        float ch = layerParams.x < 0.5 ? input.color.r :
                   layerParams.x < 1.5 ? input.color.g :
                   layerParams.x < 2.5 ? input.color.b : input.color.a;
        float blend = saturate(layerParams.y > 0.5 ? (1 - ch) : ch);
        float4 layerSample = flat
            ? layerColor.SampleLevel(layerSampler, uv, 16)
            : layerColor.Sample(layerSampler, uv);
        bool flatBlend = paintParams.w != 0;
        if (flatBlend) {
            float mask = (flags.x & 524288) ? 1 - diffuseAlpha : diffuseAlpha;
            float coverage = input.color.a * (1 + mask * layerParams.z);
            blend = coverage > 0 ? saturate(pow(coverage, paintParams.w)) : 0;
        } else if (flags.x & 16384) {
            blend = surface_blend(input.color.a, diffuseAlpha, layerSample.a, (flags.x & 32768) != 0,
                                  paintParams.x, paintParams.y, paintParams.z);
        } else if (layerParams.z > 0) {
            blend *= pow(saturate(layerSample.a), layerParams.z);
        }
        debugBlend = blend;
        float3 layerRgb = flatBlend ? layerTint.rgb : layerSample.rgb * layerTint.rgb;
        if (flags.x & 65536) {
            float3 overlay = flat ? surfaceOverlay.SampleLevel(layerSampler, input.color.xy, 16).rgb
                                  : surfaceOverlay.Sample(layerSampler, input.color.xy).rgb;
            float2 amount = overlayParams.xy * saturate(input.color.z);
            color.rgb = surface_overlay(color.rgb, overlay, amount.x);
            layerRgb = surface_overlay(layerRgb, overlay, amount.y);
        }
        color.rgb = lerp(color.rgb, layerRgb, blend);
        float3 layer = geometric;
        if (flags.x & 4096) {
            float3 bump = layerNormal.Sample(layerSampler, uv).xyz * 2 - 1;
            if (flags.x & 128) {
                bump.z = sqrt(saturate(1 - dot(bump.xy, bump.xy)));
            }
            bump.xy *= surface.z * .25;
            layer = valorant
                ? surface_normal(input, geometric, uv, bump, float2(1, 1), float3(1, 0, 0))
                : mapped_normal(input, geometric, uv, bump);
        }
        normal = normalize(lerp(normal, layer, blend));
    }
    if (valorant && has_baked_sun() && !(flags.x & 1024)) bakeNormal = normal;
    if (layerParams.w > 0.5) {
        if (layerParams.w < 1.5) return float4(color.rgb, color.a);
        if (layerParams.w < 2.5) return float4(debugBlend.xxx, 1);
        float3 dbgLight = lightmap.x > 0 ? baked_diffuse(input.lightUV, bakeNormal)
                                         : skyLight.rgb * (.5 + .5 * normal.y);
        return float4(dbgLight / pi, 1);
    }
    float ao = (flags.x & 8)
        ? lerp(1, occlusion.Sample(occlusionSampler, uv_for(input, 3)).r, surface.w) : 1;
    float3 rgb;
    float3 glow = 0;
    bool texturedGlow = (flags.x & 16) && (lightmap.x <= 0 || emissionParams.y > 0);
    [branch] if (valorant) {
        rgb = valorant_light(input, normal, geometric, bakeNormal, color.rgb, ao);
        if (lightmap.x > 0 && !texturedGlow) {
            glow = color.rgb * emissive.rgb;
        }
    } else {
        float3 diffuse = color.rgb;
        if (flags.x & 4) {
            float2 rm = properties.Sample(propertySampler, uv_for(input, 2)).gb * surface.xy;
            // Upstream maps use Lambert shading. Keep the packed material properties
            // available for authored PBR materials without changing that map lighting.
            if (flags.z) {
                diffuse *= (1 - rm.y);
                float3 halfAngle = normalize(sunDirection.xyz + normalize(eye.xyz - input.world));
                float spec = has_baked_sun() ? 0 :
                    pow(saturate(dot(normal, halfAngle)), lerp(128, 2, saturate(rm.x)));
                diffuse += lerp(.04, color.rgb, rm.y) * spec;
            }
        }
        float3 ambient = any(input.doorIrradiance > 0) ? input.doorIrradiance :
            skyLight.rgb * (.5 + .5 * normal.y);
        float3 light = lightmap.x > 0 ? baked_diffuse(input.lightUV, bakeNormal) : ambient;
        float bakedOcclusion = lightmap.x > 0 ? bakedAo.Sample(linearClamp, input.lightUV).r : 1;
        float3 lit = (light * ao * bakedOcclusion + illuminate(input, normal, geometric)) / 3.14159265;
        rgb = diffuse * lit;
        if (any(input.doorIrradiance > 0)) {
            // Legacy map shading has no environment reflection for unbaked panels.
            float3 view = normalize(eye.xyz - input.world);
            float ndv = saturate(dot(normal, view));
            rgb += light * ao / pi * env_brdf_approx(.08, .6, ndv);
        }
        if (lightmap.x > 0 && !texturedGlow) {
            glow = diffuse * emissive.rgb;
        }
    }
    if (texturedGlow) {
        glow = emission.Sample(emissionSampler, uv_for(input, 4)).rgb *
               emissive.rgb * emissionParams.x;
    } else if (lightmap.x <= 0) {
        glow = emissive.rgb * ((flags.x & 1) ?
            albedo.Sample(colorSampler, uv_for(input, 0)).rgb : float3(1, 1, 1));
    }
    if (flags.x & 131072) {
        // Unlit source materials output their colour as emission only.
        rgb = 0;
        glow = color.rgb * emissive.rgb;
    }
    if (flags.x & 262144) {
        glow = emissionMask * emissive.rgb;
    }
    float visibility = agent_ground_visibility(input.world, geometric, agentShadows);
    rgb *= visibility;
    float3 exposed;
    if (has_baked_sun()) {
        // Calibrated against sunlit pavement, shaded timber and plaster in Corrode.
        float y = dot(rgb, luminance);
        float up = saturate(geometric.y);
        float toe = .055 * y / (y + .035) * (1 - smoothstep(.055, .16, y));
        float3 walls = rgb * lerp(1, .65, smoothstep(.085, .32, y)) + toe;
        exposed = lerp(walls, rgb * 1.5, up);
    } else {
        exposed = highlight_response(rgb);
    }
    rgb = aces(apply_height_fog(exposed + glow, input.world));
    if (valorant) {
        float gray = dot(rgb, luminance);
        rgb = lerp(rgb, gray, .08 * smoothstep(.65, 1, gray));
    }
    return float4(apply_map_fog(srgb(rgb), input.depth), flags.y == 1 ? color.a : 1);
}

float4 map_ps(Pixel input, bool front : SV_IsFrontFace) : SV_Target {
    return shade(input, front, false);
}

float4 cutout_ps(Pixel input, bool front : SV_IsFrontFace) : SV_Target {
    return shade(input, front, true);
}

// Offline depth attribution (AIMVAL_DEPTH_ATTRIBUTION): a solid batch writes one, so the
// coverage count is independent of the material colour. Used only by the diagnostic pass.
float4 coverage_ps(Pixel input) : SV_Target {
    return float4(1, 1, 1, 1);
}

// Alpha-tested coverage keeps the colour pass clip and writes the same constant, so cutout
// texels that the frame discards do not count as covered geometry.
float4 cutout_coverage_ps(Pixel input) : SV_Target {
    float4 color = (flags.x & 576)
        ? float4(baseColor.rgb, baseColor.a * (flags.y == 1 ? input.color.a : 1.0))
        : baseColor * input.color;
    if (flags.x & 1) {
        float alpha = albedo.Sample(colorSampler, uv_for(input, 0)).a;
        color.a *= material_alpha(alpha);
    }
    clip(color.a - emissive.w);
    return float4(1, 1, 1, 1);
}

struct ScreenVertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

ScreenVertex screen_vs(uint vertex : SV_VertexID) {
    ScreenVertex output;
    output.uv = float2((vertex << 1) & 2, vertex & 2);
    output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 1, 1);
    return output;
}

float4 copy_ps(ScreenVertex input) : SV_Target {
    return screenTexture.SampleLevel(linearClamp, input.uv, 0);
}

// Depth pass for the sun shadow map: alpha cutouts clip like the colour pass.
void shadow_ps(Pixel input) {
    float4 color = (flags.x & 576)
        ? float4(baseColor.rgb, baseColor.a * (flags.y == 1 ? input.color.a : 1.0))
        : baseColor * input.color;
    if (flags.x & 1) {
        float alpha = albedo.Sample(colorSampler, uv_for(input, 0)).a;
        color.a *= material_alpha(alpha);
    }
    clip(color.a - emissive.w);
}

float4 decode_ps(ScreenVertex input) : SV_Target {
    return screenTexture.Load(int3(input.position.xy, 0));
}

// openVaim app/site/local/sky-background.mjs:1-44 (f74986c) and the equirectUv
// shader in app/site/next/js/BiMsX6Xn.js, plus VALORANT per-map skydome UVs.
float4 sky_ps(ScreenVertex input) : SV_Target {
    float2 ndc = input.uv * float2(2, -2) + float2(-1, 1);
    float3 d = normalize(cameraForward.xyz + cameraRight.xyz * ndc.x + cameraUp.xyz * ndc.y);
    float2 uv;
    if (skyParams.x > 0) {
        float yaw = atan2(d.x, -d.z) - skyParams.y;
        float elev = asin(saturate(d.y));
        uv = float2(.75 - yaw / (2 * pi), (1 - elev / (pi * .5)) * skyParams.z);
    } else {
        uv = float2(atan2(d.z, d.x) / (2 * pi) + .5 + skyParams.y / (2 * pi),
                    .5 - asin(clamp(d.y, -1.0, 1.0)) / pi);
    }
    float3 rgb = screenTexture.SampleLevel(linearWrap, uv, 0).rgb * skyTint.rgb;
    if (skyParams.w > 0) {
        rgb = aces(rgb);
    }
    return float4(srgb(rgb), 1);
}

cbuffer MapVfx : register(b2) {
    float4 vfxPositionAge;
    float4 vfxSizeCard;
    float4 vfxTint;
    float4 vfxMotion;
    float4 vfxLayer[2];
    float4 vfxProjection;
};

Texture2D<float> vfxDepth : register(t15);
Texture2DMS<float> vfxDepthMS : register(t16);

struct VfxPixel {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float viewDepth : TEXCOORD1;
};

VfxPixel map_vfx_vs(float3 position : POSITION, float2 uv : TEXCOORD0) {
    VfxPixel output;
    float3 local = position * vfxSizeCard.xyz;
    float time = lightingParams.y;
    float bend = sin(time * vfxMotion.y + uv.x * 6.2831853) * vfxMotion.x * uv.y;
    if (vfxSizeCard.w != 0) {
        local = normalize(cameraRight.xyz) * local.x + normalize(cameraUp.xyz) * local.y;
    }
    local.y += bend;
    output.position = mul(float4(vfxPositionAge.xyz + local, 1), viewProjection);
    output.viewDepth = output.position.w;
    output.uv = uv;
    return output;
}

float4 map_vfx_ps(VfxPixel input) : SV_Target {
    float time = lightingParams.y;
    float4 first = albedo.Sample(linearWrap, input.uv * vfxLayer[0].xy + time * vfxLayer[0].zw);
    float alpha = first.r * first.a;
    if (vfxMotion.w != 0) {
        float4 second = normals.Sample(linearWrap,
            input.uv * vfxLayer[1].xy + time * vfxLayer[1].zw);
        alpha *= second.r * second.a;
    }
    if (vfxMotion.z > 0) {
        int2 pixel = int2(input.position.xy);
        float z = vfxProjection.z > 1 ? vfxDepthMS.Load(pixel, 0) : vfxDepth.Load(int3(pixel, 0));
        float depth = vfxProjection.y / (z + vfxProjection.x);
        alpha *= saturate((depth - input.viewDepth) / vfxMotion.z);
    }
    float age = vfxPositionAge.w;
    if (vfxSizeCard.w == 1) {
        // Scrolling wrapped layers cut through the quad border, so cards fade to zero at every edge.
        float2 edge = min(input.uv, 1 - input.uv);
        alpha *= smoothstep(0, .22, edge.x) * smoothstep(0, .3, edge.y);
    } else {
        // Sprites (w = 2) and mesh particles fade in and out over their life.
        alpha *= smoothstep(0, .1, age) * (1 - smoothstep(.75, 1, age));
    }
    return float4(srgb(aces(vfxTint.rgb)), saturate(vfxTint.a * alpha));
}
