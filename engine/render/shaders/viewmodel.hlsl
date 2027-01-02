cbuffer Pose : register(b2) {
    float4x4 bones[256];
};
cbuffer Model : register(b0) {
    float4x4 projection;
    float4 tint;
    float4 material;
    float4 emissive;
    float4 glowMask;
    float4 kuronami;
    float4 viewTime;
    float4 surface;
    float4 iridescence;
    float4 lightingFlags;
    float4 sunDirection;
    float4 sunColor;
    float4 skyLight;
    float4 skyUp;
    float4 viewToWorld[4];
    float4 shadowMatrix[4];
    float4 shadowParams;
    float4 locals[16];
    float4 armTint;
    float4 armMaskInfo;
    float4 albedo;
    float4 skinMode;
    float4 skinParams;
    float4 skinParams2;
    float4 skinColor;
    float4 skinColor2;
    float4 ambientIrradiance;
    float4 ambientSh;
    float4 fadeAxis;
    float4 fadeNoise;
    float4 fadeClip;
    float4 fadeEdge;
    float4 fadeEmit;
    float4 fresnel;
    float4 volumeSh[9];
    float4 mnState;
    float4 mnAction;
    float4 mnTimes;
    float4 mnEvent;
    float4 mnShots;
};
Texture2D colorMap : register(t0);
Texture2D normalMap : register(t1);
Texture2D ormMap : register(t2);
Texture2D glowMap : register(t3);
SamplerState materialSampler : register(s0);
SamplerState clampedSampler : register(s1);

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

static const float MN_AURA_SIZE = 0.82;

Pixel vs_main(Vertex v, uint vid : SV_VertexID) {
    float4x4 skin = bones[v.joints.x] * v.weights.x + bones[v.joints.y] * v.weights.y
        + bones[v.joints.z] * v.weights.z + bones[v.joints.w] * v.weights.w;
    Pixel o;
    float3 pos = v.p;
    if (mnState.x < -1.5) {
        static const float2 corner[6] = { float2(-1, 0), float2(1, 0), float2(-1, 1), float2(-1, 1), float2(1, 0), float2(1, 1) };
        float2 c = corner[vid % 6];
        float2 q = float2(c.x * 4.0, lerp(-4.0, 5.8, c.y)) * MN_AURA_SIZE;
        float scale = length(mul((float3x3)bones[1], float3(1.0, 0.0, 0.0)));
        float3 centre = mul(bones[1], float4(mnShots.xyz, 1.0)).xyz;
        float3 view = centre + float3(q, 0.0) * scale;
        view *= 1.0 + 1.2 * scale / max(length(centre), 1e-4);
        Pixel a = (Pixel)0;
        a.p = view;
        a.clip = mul(projection, float4(view, 1.0));
        a.lp = float3(q, 0.0);
        return a;
    }
    if (mnState.x < -0.5) {
        float mnPid = mnState.y;
        float mnF = mnState.z;
        bool mnIsShard = (mnPid > 4.5 && mnPid < 5.5);
        bool mnIsHeart = (mnPid > 0.5 && !mnIsShard);
        bool mnShattered = (mnF >= 147.0 && mnF < 205.0);
        if ((mnIsShard && !mnShattered) || ((mnPid > 2.5 && mnPid < 4.5 || mnPid > 6.5) && mnShattered)) {
            o.clip = float4(0.0, 0.0, -2.0, 1.0);
            o.p = float3(0.0, 0.0, 0.0);
            o.n = float3(0.0, 0.0, 1.0);
            o.uv = float2(0.0, 0.0);
            o.t = float4(1.0, 0.0, 0.0, 1.0);
            o.lp = v.p;
            o.ln = v.n;
            return o;
        }
        if (mnIsHeart && mnF > 132.0 && mnF < 147.0) {
            float vib = smoothstep(132.0, 146.5, mnF) * 0.032;
            pos += float3(sin(mnState.w * 73.0 + v.p.z * 9.0), cos(mnState.w * 61.0 + v.p.x * 7.0), sin(mnState.w * 89.0)) * vib;
        }
        if (mnIsShard && mnShattered) {
            float u = saturate(mnEvent.z);
            float3 dir = v.tangent.xyz;
            float seed = v.tangent.w;
            float dlen = dot(dir, dir);
            dir = dlen > 1e-6 ? dir * rsqrt(dlen) : float3(0.0, -1.0, 0.0);
            float speed = 2.6 + seed * 3.8;
            float3 sway = float3(sin(u * 9.0 + seed * 31.0), cos(u * 7.0 + seed * 19.0), sin(u * 11.0 + seed * 43.0)) * (0.28 * u);
            pos += dir * (u * speed + u * u * 1.1) + sway;
            pos.z -= u * u * (1.8 + seed * 1.2);
            float fadeScale = 1.0 - smoothstep(0.68, 1.0, u) * 0.85;
            float3 hc = mnShots.xyz;
            pos = hc + (pos - hc) * (0.85 + 0.15 * fadeScale);
        }
    }
    o.p = mul(skin, float4(pos, 1)).xyz;
    o.clip = mul(projection, float4(o.p, 1));
    o.n = mul((float3x3)skin, v.n);
    o.t = float4(mul((float3x3)skin, v.tangent.xyz), v.tangent.w);
    o.uv = v.uv;
    o.lp = v.p;
    o.ln = v.n;
    return o;
}

float3 encode_color(float3 rgb) {
    rgb = saturate(rgb);
    return lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - .055, step(.0031308, rgb));
}

// midnight-shader-v2: exact Blender RefProjection + HeartProj + HeartState + Caustic + FX_shard
float3 mn_to_blend_pos(float3 p) {
    float bx = (p.x * 0.7489557f + p.y * -0.6626201f) * 1.6670217f + -0.9601194f;
    float by = (p.x * 0.6626201f + p.y * 0.7489557f) * 1.6670217f + -0.0629559f;
    float bz = p.z * 1.6670217f + 5.7261256f;
    return float3(bx, by, bz);
}
float3 mn_to_blend_nrm(float3 n) {
    return normalize(float3(n.x * 0.7489557f + n.y * -0.6626201f, n.x * 0.6626201f + n.y * 0.7489557f, n.z));
}
float2 mn_blend_uv(float3 pb) {
    float dx = pb.x + 0.466, dz = pb.z - 0.022;
    float lx = 0.99568 * dx - 0.09287 * dz;
    float lz = 0.09287 * dx + 0.99568 * dz;
    return float2((lx * 100.0 + 432.0) / 864.0, (lz * 100.0 + 462.0) / 1152.0);
}
float2 mn_to_dx_uv(float2 buv) {
    return clamp(float2(buv.x, 1.0 - buv.y), float2(0.001, 0.001), float2(0.999, 0.999));
}
float mn_map_smooth(float x, float a, float b) {
    float t = saturate((x - a) / (b - a));
    return t * t * (3.0 - 2.0 * t);
}
float mn_hash31(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}
float3 mn_hash33(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}
float mn_noise3_val(float3 p) {
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = mn_hash31(i + float3(0, 0, 0));
    float n100 = mn_hash31(i + float3(1, 0, 0));
    float n010 = mn_hash31(i + float3(0, 1, 0));
    float n110 = mn_hash31(i + float3(1, 1, 0));
    float n001 = mn_hash31(i + float3(0, 0, 1));
    float n101 = mn_hash31(i + float3(1, 0, 1));
    float n011 = mn_hash31(i + float3(0, 1, 1));
    float n111 = mn_hash31(i + float3(1, 1, 1));
    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    return lerp(lerp(nx00, nx10, f.y), lerp(nx01, nx11, f.y), f.z);
}


float3 mn_noise3_rgb(float3 p) {
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float3 c000 = mn_hash33(i + float3(0, 0, 0));
    float3 c100 = mn_hash33(i + float3(1, 0, 0));
    float3 c010 = mn_hash33(i + float3(0, 1, 0));
    float3 c110 = mn_hash33(i + float3(1, 1, 0));
    float3 c001 = mn_hash33(i + float3(0, 0, 1));
    float3 c101 = mn_hash33(i + float3(1, 0, 1));
    float3 c011 = mn_hash33(i + float3(0, 1, 1));
    float3 c111 = mn_hash33(i + float3(1, 1, 1));
    float3 cx00 = lerp(c000, c100, f.x);
    float3 cx10 = lerp(c010, c110, f.x);
    float3 cx01 = lerp(c001, c101, f.x);
    float3 cx11 = lerp(c011, c111, f.x);
    return lerp(lerp(cx00, cx10, f.y), lerp(cx01, cx11, f.y), f.z);
}
float mn_fbm3_val(float3 p, int octs) {
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int k = 0; k < 4; ++k) {
        if (k >= octs) break;
        sum += amp * mn_noise3_val(p);
        norm += amp;
        p = p * 2.0 + float3(17.1, 31.7, 47.3);
        amp *= 0.5;
    }
    return sum / max(norm, 1e-4);
}
float3 mn_fbm3_rgb(float3 p, int octs) {
    float3 sum = float3(0.0, 0.0, 0.0);
    float amp = 0.5;
    float norm = 0.0;
    for (int k = 0; k < 3; ++k) {
        if (k >= octs) break;
        sum += amp * mn_noise3_rgb(p);
        norm += amp;
        p = p * 2.0 + float3(13.7, 29.3, 41.9);
        amp *= 0.5;
    }
    return sum / max(norm, 1e-4);
}
float mn_voronoi3_edge(float3 p) {
    float3 n = floor(p);
    float3 f = frac(p);
    float3 mr = float3(0.0, 0.0, 0.0);
    float md = 8.0;
    for (int z = -1; z <= 1; ++z) {
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                float3 g = float3(x, y, z);
                float3 o = mn_hash33(n + g);
                float3 r = g + o - f;
                float d = dot(r, r);
                if (d < md) {
                    md = d;
                    mr = r;
                }
            }
        }
    }
    float edge = 8.0;
    for (int z2 = -1; z2 <= 1; ++z2) {
        for (int y2 = -1; y2 <= 1; ++y2) {
            for (int x2 = -1; x2 <= 1; ++x2) {
                float3 g = float3(x2, y2, z2);
                float3 o = mn_hash33(n + g);
                float3 r = g + o - f;
                float3 diff = r - mr;
                float d2 = dot(diff, diff);
                if (d2 > 1e-5) {
                    edge = min(edge, dot(0.5 * (mr + r), diff * rsqrt(d2)));
                }
            }
        }
    }
    return edge;
}


float3 mn_crimson_ramp(float t) {
    t = saturate(t);
    float3 c0 = float3(0.012, 0.000, 0.001);
    float3 c1 = float3(0.110, 0.001, 0.003);
    float3 c2 = float3(0.420, 0.004, 0.008);
    float3 c3 = float3(0.800, 0.016, 0.022);
    float3 c4 = float3(1.000, 0.270, 0.270);
    if (t < 0.30) return lerp(c0, c1, t / 0.30);
    if (t < 0.55) return lerp(c1, c2, (t - 0.30) / 0.25);
    if (t < 0.78) return lerp(c2, c3, (t - 0.55) / 0.23);
    return lerp(c3, c4, (t - 0.78) / 0.22);
}
float3 mn_obsidian_ramp(float t) {
    t = saturate(t);
    float3 c0 = float3(0.001, 0.001, 0.002);
    float3 c1 = float3(0.006, 0.005, 0.009);
    float3 c2 = float3(0.045, 0.040, 0.062);
    float3 c3 = float3(0.200, 0.180, 0.270);
    float3 c4 = float3(0.700, 0.640, 0.840);
    if (t < 0.50) return lerp(c0, c1, t / 0.50);
    if (t < 0.72) return lerp(c1, c2, (t - 0.50) / 0.22);
    if (t < 0.90) return lerp(c2, c3, (t - 0.72) / 0.18);
    return lerp(c3, c4, (t - 0.90) / 0.10);
}
float3 mn_shard_ramp(float t) {
    t = saturate(t);
    float3 c0 = float3(0.020, 0.000, 0.001);
    float3 c1 = float3(0.200, 0.001, 0.004);
    float3 c2 = float3(0.650, 0.006, 0.012);
    float3 c3 = float3(1.000, 0.050, 0.050);
    float3 c4 = float3(1.000, 0.300, 0.300);
    if (t < 0.25) return lerp(c0, c1, t / 0.25);
    if (t < 0.50) return lerp(c1, c2, (t - 0.25) / 0.25);
    if (t < 0.75) return lerp(c2, c3, (t - 0.50) / 0.25);
    return lerp(c3, c4, (t - 0.75) / 0.25);
}
void mn_heart_warp_and_flow(float3 pb, out float2 warp, out float3 n0Signed, out float3 tVec) {
    float ht = mnTimes.w;
    float boil = mnTimes.z;
    float3 p0 = float3(pb.x, 0.0, pb.z);
    tVec = float3(ht * 0.35, ht * 0.60, ht * -1.0);
    n0Signed = mn_fbm3_rgb((p0 + tVec) * 0.75, 3) - 0.5;
    float rWarp = length(float2(pb.x, pb.z + 0.35));
    float warpMask = mn_map_smooth(rWarp, 2.55, 1.85);
    warp = float2(n0Signed.x * 0.045, n0Signed.y * 0.035) * (warpMask * boil);
}
float3 mn_heart_state(float3 pb, float3 cIn, float3 n0Signed, float3 tVec, out float fillOut, out float crackOut, out float coreOut) {
    float fillVal = mnAction.x;
    float crackVal = mnAction.y;
    float glowVal = mnAction.z;
    float obsVal = mnAction.w;
    float streakVal = mnTimes.x;
    float coreVal = mnTimes.y;

    float3 p0 = float3(pb.x, 0.0, pb.z);
    float3 pWarped = p0 + n0Signed * 2.2;

    float lum = dot(cIn, float3(0.3, 0.6, 0.1));
    float cmax = max(cIn.r, max(cIn.g, cIn.b));
    float cmin = min(cIn.r, min(cIn.g, cIn.b));
    float sat = (cmax - cmin) / (cmax + 0.001);
    float satMask = mn_map_smooth(sat, 0.12, 0.60);
    float3 cIdle = cIn;

    fillOut = 0.0;
    crackOut = 0.0;
    coreOut = 0.0;
    float3 cStep = cIdle;

    if (obsVal < 0.999) {
        if (fillVal > -4.35) {
            float n1 = mn_fbm3_val((pWarped + tVec) * 1.3, 4);
            float zFill = pWarped.z + (n1 - 0.5) * 2.6;
            float fillMain = mn_map_smooth(zFill, fillVal + 0.22, fillVal - 0.22);
            float n2 = mn_fbm3_val((pWarped + tVec) * float3(1.5, 1.0, 0.55) * 1.15, 2);
            float tendril = mn_map_smooth(abs(n2 - 0.5), 0.045, 0.012);
            float aboveFill = mn_map_smooth(pWarped.z, fillVal + 2.0, fillVal);
            float fillActive = mn_map_smooth(fillVal, -4.2, -3.2);
            fillOut = max(fillMain, tendril * aboveFill * fillActive);
            float3 cCrim = mn_crimson_ramp(lum + (n1 - 0.5) * 0.25) * glowVal;
            cStep = lerp(cStep, cCrim, fillOut);
        }
        if (streakVal > 0.001) {
            float n3 = mn_noise3_val(pWarped * float3(1.8, 1.0, 0.45));
            float sMask = mn_map_smooth(abs(n3 - 0.47), 0.016, 0.003) * streakVal;
            cStep = lerp(cStep, float3(0.015, 0.30, 0.55), sMask);
        }
        if (crackVal > 0.001) {
            float3 n4 = mn_fbm3_rgb(p0 * 2.4, 3);
            float3 pCrack = p0 + (n4 - 0.5) * 0.45;
            float vEdge = mn_voronoi3_edge(pCrack * 1.15);
            float cLine = mn_map_smooth(vEdge, 0.038, 0.004);
            float n5 = mn_fbm3_val(p0 * 0.7, 2);
            float cThr = 0.78 - crackVal * 0.60;
            float cSpread = mn_map_smooth(n5, cThr, cThr + 0.08);
            float cOn = mn_map_smooth(crackVal, 0.0, 0.05);
            crackOut = cLine * cSpread * cOn * glowVal;
            cStep += float3(2.4, 0.07, 0.09) * crackOut;
        }
    }
    if (obsVal > 0.001) {
        float3 obsBase = mn_obsidian_ramp(lum);
        float rCore = length(float2(pb.x, pb.z + 0.45)) / 0.82;
        float coreGauss = exp(-(rCore * rCore));
        float n6 = mn_fbm3_val((pWarped + tVec) * 0.9, 2);
        float coreNoise = 0.12 + 1.7 * mn_map_smooth(n6, 0.42, 0.68);
        coreOut = coreGauss * coreNoise * coreVal;
        float3 cObs = obsBase + float3(0.62, 0.05, 1.25) * coreOut;
        cStep = lerp(cStep, cObs, obsVal);
    }
    return cStep;
}


float3 mn_pbr_metal(float3 baseCol, float3 n, float3 v, float rough, float metal, float ao,
                    float3 lKey, float3 cKey, float3 lRim, float3 cRim, float3 lBack, float3 cBack, float3 hemi) {
    float ndv = saturate(dot(n, v));
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseCol, metal);
    float3 diff = baseCol * (1.0 - metal);
    float r2 = max(rough * rough, 0.015);
    float specExp = max(8.0, 2.0 / (r2 * r2) - 2.0);
    float specNorm = (specExp + 8.0) * 0.04;

    float3 hKey = normalize(lKey + v);
    float3 hRim = normalize(lRim + v);
    float3 hBack = normalize(lBack + v);
    float ndlK = saturate(dot(n, lKey));
    float ndlR = saturate(dot(n, lRim));
    float ndlB = saturate(dot(n, lBack));
    float3 fres = f0 + (1.0 - f0) * pow(max(1.0 - ndv, 0.0), 5.0);

    float sK = pow(max(saturate(dot(n, hKey)), 0.0), min(specExp, 140.0)) * specNorm;
    float sR = pow(max(saturate(dot(n, hRim)), 0.0), min(specExp * 0.8, 110.0)) * specNorm;
    float sB = pow(max(saturate(dot(n, hBack)), 0.0), min(specExp * 0.6, 80.0)) * specNorm;

    float3 lit = diff * (hemi * 0.55 + cKey * ndlK * 0.65 + cRim * ndlR * 0.35 + cBack * ndlB * 0.25);
    lit += fres * (cKey * sK * ndlK + cRim * sR * ndlR * 0.8 + cBack * sB * ndlB * 0.5);
    lit += fres * hemi * (0.55 * (1.0 - rough * 0.65));
    return lit * lerp(0.55, 1.0, ao);
}


// midnight-shell-v1: during the burst the crystal keeps only its outer rim (hollow shell)
static const float MN_SHELL_INNER = 0.80; // higher = thinner shell
static const float MN_HEART_R[64] = {
    1.971, 2.139, 2.336, 2.494, 2.696, 2.750, 2.833, 2.900,
    2.997, 3.037, 3.051, 3.055, 3.041, 3.037, 3.017, 3.026,
    3.058, 2.999, 2.970, 2.919, 2.894, 2.881, 2.855, 2.856,
    2.886, 2.869, 2.880, 2.918, 2.987, 3.024, 3.090, 3.190,
    3.329, 3.190, 3.090, 3.024, 2.987, 2.918, 2.880, 2.869,
    2.886, 2.856, 2.855, 2.881, 2.894, 2.919, 2.970, 2.999,
    3.058, 3.026, 3.017, 3.037, 3.041, 3.055, 3.051, 3.037,
    2.997, 2.900, 2.833, 2.750, 2.696, 2.494, 2.336, 2.139
};
float mn_shell_radius(float3 pb) {
    float2 d = float2(pb.x - (-0.4692), pb.z);
    float a = frac(atan2(d.x, d.y) / 6.2831853) * 64.0;
    int k = (int)a;
    float edge = lerp(MN_HEART_R[k & 63], MN_HEART_R[(k + 1) & 63], frac(a));
    return length(d) / edge;
}


// midnight-aura-v1: 6th kill onward. Blacks become royal purple, violet cracks pulse, black smoke rises.
static const float MN_AURA_DARK = 0.92;  // smoke opacity
float3 mn_void_purple(float3 c, float3 pb, float fres, float pid) {
    float t = sqrt(saturate(dot(c, float3(0.2126, 0.7152, 0.0722))));
    float3 p = lerp(float3(0.022, 0.001, 0.062), float3(0.130, 0.012, 0.340), saturate(t / 0.55));
    p = lerp(p, float3(0.450, 0.140, 0.880), saturate((t - 0.55) / 0.25));
    p = lerp(p, float3(0.950, 0.820, 1.000), saturate((t - 0.80) / 0.20));
    float time = mnState.w;
    float pulse = 0.65 + 0.35 * sin(time * 2.4);
    p *= 1.35; // frame and glass: lighter than the heart, so the shapes stay readable
    p += float3(0.42, 0.06, 0.95) * fres * (0.45 + 0.35 * pulse);
    return p;
}
// The heart itself from the 6th kill: the original wave art in purple, a slow vortex and a glowing core.
static const float MN_HEART_SWIRL = 1.00; // strength of the moving nebula (0 = wave art only)
float3 mn_void_heart(float3 pb, float2 buv) {
    float time = mnState.w;
    float2 d = float2(pb.x + 0.47, pb.z);
    float r = length(d);
    // twist more near the middle and keep turning
    float ang = 1.6 * exp(-r * 0.7) - time * 0.35;
    float2 sp = float2(d.x * cos(ang) - d.y * sin(ang), d.x * sin(ang) + d.y * cos(ang));
    float3 q = float3(sp * 1.1, time * 0.12);
    float w = mn_fbm3_val(q * 1.3 + 5.0, 3);
    float n = mn_fbm3_val(q + w * 1.8, 4);
    float ribbon = pow(saturate(1.0 - abs(n - 0.5) * 6.0), 3.0) * MN_HEART_SWIRL;
    // original art, gently rippled so it stays recognisable
    float2 ripple = float2(n - 0.5, w - 0.5) * 0.018 * MN_HEART_SWIRL;
    float3 art = glowMap.Sample(materialSampler, mn_to_dx_uv(buv + ripple)).rgb;
    float detail = smoothstep(0.02, 0.60, dot(art, float3(0.3, 0.6, 0.1)));
    float3 c = lerp(float3(0.012, 0.000, 0.045), float3(0.200, 0.015, 0.520), saturate(detail * 1.6));
    c = lerp(c, float3(0.620, 0.240, 1.000), saturate(detail * 1.6 - 0.7));
    c = lerp(c, float3(0.960, 0.850, 1.000), saturate(detail * 2.2 - 1.55));
    c += float3(0.550, 0.060, 0.900) * ribbon * 0.55 * saturate(n * 1.6);
    float beat = 0.75 + 0.25 * sin(time * 2.4);
    c += float3(0.750, 0.250, 1.000) * exp(-r * r * 1.1) * beat * 0.85;
    // twinkling stars
    float2 cell = d * 4.5;
    float3 h = mn_hash33(float3(floor(cell), 3.0));
    float star = step(0.80, h.z) * (1.0 - smoothstep(0.02, 0.13, length(frac(cell) - (0.2 + 0.6 * h.xy))));
    c += float3(0.900, 0.750, 1.000) * star * pow(0.5 + 0.5 * sin(time * 3.0 + h.x * 40.0), 3.0);
    return c;
}
float4 midnight_aura(float2 q) {
    // q is in mesh units around the heart centre; the heart is about 1.9 units in radius
    float2 h = q / (1.9 * MN_AURA_SIZE);
    float time = mnState.w;
    float burst = mnState.y;
    float3 flow = float3(h.x * 2.1, h.y * 1.5 - time * 1.15, time * 0.22);
    flow.x += (mn_noise3_val(flow * 0.9) - 0.5) * 1.1;
    float n = mn_fbm3_val(flow, 4);
    float2 shaped = float2(h.x * (1.0 + 0.30 * saturate(h.y)), h.y * (h.y > 0.0 ? 0.55 : 0.95));
    float d = length(shaped) - (n - 0.5) * (1.3 + 1.1 * saturate(h.y)) - burst * 0.35;
    float smoke = 1.0 - smoothstep(0.75, 1.65, d);
    float rim = exp(-pow((smoke - 0.22) / 0.13, 2.0));
    // small violet embers drifting up
    float2 cell = float2(h.x * 6.0 + sin(h.y * 3.0 + time) * 0.35, h.y * 6.0 - time * 2.6);
    float3 r = mn_hash33(float3(floor(cell), 7.0));
    float ember = step(0.86, r.z) * (1.0 - smoothstep(0.04, 0.16, length(frac(cell) - (0.25 + 0.5 * r.xy))));
    ember *= (1.0 - smoothstep(1.2, 2.0, length(shaped)));
    float edge = (1.0 - smoothstep(1.55, 2.0, abs(h.x))) * smoothstep(-2.0, -1.5, h.y) * (1.0 - smoothstep(2.2, 2.9, h.y));
    float3 col = float3(0.004, 0.000, 0.010);
    col = lerp(col, float3(0.300, 0.030, 0.720), saturate(rim * 0.85 + burst * smoke * 0.5));
    col = lerp(col, float3(0.800, 0.450, 1.000), ember);
    float alpha = max(max(smoke * MN_AURA_DARK, rim * 0.50), ember) * edge;
    clip(alpha - 0.004);
    return float4(encode_color(col), saturate(alpha));
}
float4 midnight_shade(Pixel i, float4 color, float3 n, float3 orm, float3 glow, float roughness, float metalness, float3 v) {
    float pid = mnState.y;
    float obs = mnAction.w;
    float crimFlash = mnShots.w;
    float rebFlash = mnEvent.w;
    float ndv = saturate(dot(n, v));
    float fres = pow(max(1.0 - ndv, 0.0), 3.0);

    float3 lKey  = normalize(lightingFlags.x > 0.5 ? sunDirection.xyz : float3(-0.55, 0.72, 0.42));
    float3 cKey  = lightingFlags.x > 0.5 ? max(sunColor.rgb, float3(0.9, 0.9, 0.95)) : float3(1.55, 1.52, 1.48);
    float3 lRim  = normalize(float3(0.75, 0.25, -0.60));
    float3 cRim  = float3(0.95, 1.02, 1.22);
    float3 lBack = normalize(float3(-0.35, -0.80, 0.45));
    float3 cBack = float3(0.55, 0.60, 0.72);
    float3 hemi  = lightingFlags.x > 0.5 ? lerp(skyLight.rgb * 0.55, skyLight.rgb * 1.15, saturate(n.y * 0.5 + 0.5))
                                         : lerp(float3(0.20, 0.22, 0.27), float3(0.62, 0.66, 0.74), saturate(n.y * 0.5 + 0.5));

    float3 pb = mn_to_blend_pos(i.lp);
    float3 nb = mn_to_blend_nrm(i.ln);
    float2 buv = mn_blend_uv(pb);
    float projFront = saturate((-nb.y - 0.03) / 0.22) * 0.92;
    float projBack  = saturate(( nb.y - 0.03) / 0.22) * 0.74;
    float projW = max(projFront, projBack);

    float3 rgb = float3(0.0, 0.0, 0.0);
    float outAlpha = 1.0;

    bool shattered = (mnState.z >= 147.0 && mnState.z < 205.0);

    if (shattered && pid > 1.5 && pid < 2.5) {
        // hollow shell left behind after the burst: clear silver crystal rim
        float3 shell = mn_pbr_metal(float3(0.50, 0.55, 0.64), n, v, 0.20, 0.85, orm.r,
                                    lKey, cKey, lRim, cRim, lBack, cBack, hemi);
        float glint = pow(max(saturate(dot(n, normalize(lKey + v))), 0.0), 120.0);
        rgb = shell + float3(0.85, 0.90, 1.0) * (glint + fres * 0.30) + float3(1.0, 0.12, 0.10) * crimFlash * 0.65;
    } else if (pid > 4.5 && pid < 5.5) {
        // FX_shard: exact waves_clean rest-position lookup + crimson shard ramp + glossy red highlight
        float u = saturate(mnEvent.z);
        float3 wCol = glowMap.Sample(materialSampler, mn_to_dx_uv(buv)).rgb;
        float lum = dot(wCol, float3(0.3, 0.6, 0.1));
        float nNrm = mn_noise3_val(nb * 2.2);
        float fac = saturate(lum * 0.6 + (nNrm - 0.5) * 2.4);
        float3 shardCol = mn_shard_ramp(fac);
        float3 h1 = normalize(lKey + v);
        float3 h2 = normalize(lRim + v);
        float gloss = pow(max(saturate(dot(n, h1)), 0.0), 96.0) * 1.1 + pow(max(saturate(dot(n, h2)), 0.0), 64.0) * 0.6;
        rgb = shardCol + float3(1.0, 0.25, 0.25) * (gloss + fres * 0.35);
        rgb += float3(1.0, 0.12, 0.10) * crimFlash * 0.8;
        outAlpha = saturate(1.0 - smoothstep(0.72, 1.0, u));
    } else if (pid > 2.5 && pid < 3.5) {
        // Mat_Waves: pure projected waves_clean.png with HeartState.Warp + HeartState.Color
        float2 warp; float3 n0S, tVec;
        mn_heart_warp_and_flow(pb, warp, n0S, tVec);
        float3 wCol = glowMap.Sample(materialSampler, mn_to_dx_uv(buv + warp)).rgb;
        float fillOut, crackOut, coreOut;
        rgb = mn_heart_state(pb, wCol, n0S, tVec, fillOut, crackOut, coreOut);
        rgb += float3(1.0, 0.10, 0.10) * crimFlash * 0.55 + float3(0.35, 0.25, 0.65) * rebFlash * 0.45;
        outAlpha = 1.0;
    } else if ((pid > 1.5 && pid < 2.5) || pid > 6.5) {
        // Mat_Crystal_*: HeartProj (waves_clean + HeartState blended over HeartState-tinted crystal PBR)
        float2 warp; float3 n0S, tVec;
        mn_heart_warp_and_flow(pb, warp, n0S, tVec);
        if (pid > 6.5) warp = float2(0.0, 0.0);
        float3 wCol = glowMap.Sample(materialSampler, mn_to_dx_uv(buv + warp)).rgb;
        float fillOut, crackOut, coreOut;
        float3 projCol = mn_heart_state(pb, wCol, n0S, tVec, fillOut, crackOut, coreOut);
        float fDummy, cDummy, kDummy;
        float3 baseTinted = mn_heart_state(pb, color.rgb, n0S, tVec, fDummy, cDummy, kDummy);
        float3 crystalPbr = mn_pbr_metal(baseTinted, n, v, max(roughness * 0.45, 0.06), metalness * 0.35, orm.r,
                                         lKey, cKey, lRim, cRim, lBack, cBack, hemi);
        if (pid > 6.5) projCol = lerp(projCol, wCol, obs);
        // same blend on every facet of the heart, so tilted facets no longer make a patchwork
        rgb = lerp(crystalPbr, projCol, pid < 2.5 ? 0.88 : projW);
        float3 h1 = normalize(lKey + v);
        float3 h2 = normalize(lRim + v);
        float spark = pow(max(saturate(dot(n, h1)), 0.0), 120.0) * 1.05 + pow(max(saturate(dot(n, h2)), 0.0), 84.0) * 0.55;
        float3 sparkTint = lerp(lerp(float3(0.92, 0.96, 1.0), float3(1.0, 0.45, 0.45), fillOut), float3(0.80, 0.72, 0.96), obs);
        rgb += spark * sparkTint * (0.55 + 0.45 * fres) * 0.45;
        rgb += lerp(float3(0.65, 0.80, 1.0), float3(1.0, 0.18, 0.16), fillOut) * fres * 0.24 * (1.0 - obs);
        rgb += float3(0.45, 0.36, 0.68) * fres * 0.22 * obs;
        rgb += float3(1.0, 0.12, 0.10) * crimFlash * 0.65 + float3(0.38, 0.28, 0.70) * rebFlash * 0.55;
        outAlpha = max(color.a, 0.96);
    } else if (pid > 3.5 && pid < 4.5) {
        // Mat_Heart_Pane (glass): clear glossy pane with subtle HeartState tint & crisp speculars
        float2 warp; float3 n0S, tVec;
        mn_heart_warp_and_flow(pb, warp, n0S, tVec);
        float fillOut, crackOut, coreOut;
        float3 paneTint = mn_heart_state(pb, float3(0.95, 0.97, 1.0), n0S, tVec, fillOut, crackOut, coreOut);
        float3 h1 = normalize(lKey + v);
        float3 h2 = normalize(lRim + v);
        float spec = pow(max(saturate(dot(n, h1)), 0.0), 160.0) * 1.4 + pow(max(saturate(dot(n, h2)), 0.0), 96.0) * 0.7;
        rgb = paneTint * (0.14 + 0.26 * fres) + lerp(float3(0.92, 0.96, 1.0), paneTint, 0.4) * spec;
        rgb += float3(1.0, 0.14, 0.12) * crimFlash * 0.4 + float3(0.45, 0.35, 0.80) * rebFlash * 0.35;
        outAlpha = saturate(0.14 + fres * 0.42 + spec * 0.35 + obs * 0.10);
    } else {
        // clasp (0), bezel (1), heart_bezel (6): exact RefProjection (ref_image.png) over metallic PBR
        float3 refCol = glowMap.Sample(materialSampler, mn_to_dx_uv(buv)).rgb;
        float3 metalPbr = mn_pbr_metal(color.rgb, n, v, max(roughness, 0.16), max(metalness, 0.75), orm.r,
                                       lKey, cKey, lRim, cRim, lBack, cBack, hemi);
        rgb = lerp(metalPbr, refCol, projW);
        float3 h1 = normalize(lKey + v);
        float3 h2 = normalize(lRim + v);
        float coat = pow(max(saturate(dot(n, h1)), 0.0), 72.0) * 0.28 + pow(max(saturate(dot(n, h2)), 0.0), 48.0) * 0.16;
        rgb += float3(0.92, 0.95, 1.0) * coat + hemi * fres * 0.12;
        if (!shattered && pid > 0.5 && (mnAction.x > -3.5 || obs > 0.5)) {
            float cGlow = saturate((mnAction.x + 3.5) / 6.0) * 0.12 * (1.0 - obs) + obs * 0.08;
            float zCaustic = mn_map_smooth(pb.z, -0.2, -1.6);
            if (zCaustic > 0.01 && cGlow > 0.005) {
                float3 cp = pb + float3(mnTimes.w * 0.4, 0.0, mnTimes.w * 0.7);
                float cv = mn_map_smooth(mn_voronoi3_edge(cp * 2.2), 0.12, 0.0);
                rgb += float3(1.0, 0.01, 0.01) * (cv * zCaustic * cGlow);
            }
        }
        rgb += float3(1.0, 0.08, 0.06) * (crimFlash * 0.35 * fres) + float3(0.35, 0.25, 0.65) * (rebFlash * 0.25 * fres);
        outAlpha = 1.0;
    }

    // 6th kill onward: everything, blacks included, turns purple
    if (obs > 0.001) {
        float3 voidCol = mn_void_purple(rgb, pb, fres, pid);
        if (pid > 1.5 && pid < 3.5)
            voidCol = mn_void_heart(pb, buv) + float3(0.42, 0.06, 0.95) * fres * 0.5;
        rgb = lerp(rgb, voidCol, saturate(obs));
    }
    return float4(encode_color(saturate(rgb)), outAlpha);
}


float4 midnight_emissive(Pixel i) {
    float pid = mnState.y;
    float f = mnState.z;
    bool mnIsShard = (pid > 4.5 && pid < 5.5);
    bool mnIsHeart = (pid > 0.5 && !mnIsShard);
    bool mnShattered = (f >= 147.0 && f < 205.0);
    if ((mnIsShard && !mnShattered) || (mnShattered && (pid > 1.5 && pid < 4.5 || pid > 6.5))) clip(-1.0);
    if (pid < 1.5 || pid > 5.5) return float4(0.0, 0.0, 0.0, 0.0);

    float3 pb = mn_to_blend_pos(i.lp);
    float2 buv = mn_blend_uv(pb);
    if (mnIsShard) {
        float u = saturate(mnEvent.z);
        float3 wCol = glowMap.Sample(materialSampler, mn_to_dx_uv(buv)).rgb;
        float lum = dot(wCol, float3(0.3, 0.6, 0.1));
        float3 sc = mn_shard_ramp(saturate(lum * 0.8 + 0.25));
        float fade = saturate(1.0 - smoothstep(0.68, 1.0, u));
        return float4(sc * (0.85 * fade), 0.0);
    }
    if (pid > 1.5 && pid < 3.5) {
        float2 warp; float3 n0S, tVec;
        mn_heart_warp_and_flow(pb, warp, n0S, tVec);
        float3 wCol = glowMap.Sample(materialSampler, mn_to_dx_uv(buv + warp)).rgb;
        float fillOut, crackOut, coreOut;
        float3 hs = mn_heart_state(pb, wCol, n0S, tVec, fillOut, crackOut, coreOut);
        // Match Blender Composite_6Kill Glare threshold (~1.05) so bloom hits crimson cracks, core & flashes
        float3 hdr = max(hs - float3(1.02, 1.02, 1.02), float3(0.0, 0.0, 0.0)) * 0.65;
        hdr += float3(1.0, 0.05, 0.06) * (crackOut * 0.55) + float3(0.45, 0.05, 1.0) * (coreOut * 0.45);
        hdr += float3(1.0, 0.10, 0.08) * (mnShots.w * 0.60) + float3(0.35, 0.25, 0.65) * (mnEvent.w * 0.45);
        return float4(hdr, 0.0);
    }
    return float4(0.0, 0.0, 0.0, 0.0);
}



float4 ps_main(Pixel input) : SV_Target {
    if (mnState.x < -1.5) return midnight_aura(input.lp.xy);
    if (mnState.x < -0.5) {
        bool mnIsShard = (mnState.y > 4.5 && mnState.y < 5.5);
        bool mnShattered = (mnState.z >= 147.0 && mnState.z < 205.0);
        if ((mnIsShard && !mnShattered) || (mnShattered && (mnState.y > 2.5 && mnState.y < 4.5 || mnState.y > 6.5))) clip(-1.0);
        if (mnShattered && mnState.y > 1.5 && mnState.y < 2.5) {
            clip(mn_shell_radius(mn_to_blend_pos(input.lp)) - MN_SHELL_INNER);
        }
        float4 mnColor = colorMap.Sample(materialSampler, input.uv) * tint;
        float3 n = input.n * rsqrt(max(dot(input.n, input.n), 1e-6));
        float3 nmap = normalMap.Sample(materialSampler, input.uv).xyz * 2.0 - 1.0;
        float tlen = dot(input.t.xyz, input.t.xyz);
        if (tlen > 1e-6) {
            float3 T0 = input.t.xyz * rsqrt(tlen);
            float3 T1 = T0 - n * dot(T0, n);
            float t1len = dot(T1, T1);
            if (t1len > 1e-6) {
                float3 T = T1 * rsqrt(t1len);
                float3 B = cross(n, T) * (input.t.w < 0.0 ? -1.0 : 1.0);
                float3 nn = T * nmap.x + B * nmap.y + n * nmap.z;
                n = nn * rsqrt(max(dot(nn, nn), 1e-6));
            }
        }
        float3 orm = ormMap.Sample(materialSampler, input.uv).rgb;
        float3 glow = glowMap.Sample(materialSampler, input.uv).rgb;
        float rough = saturate(material.x * orm.g);
        float metal = saturate(material.y * orm.b);
        float3 v = -input.p * rsqrt(max(dot(input.p, input.p), 1e-6));
        return midnight_shade(input, mnColor, n, orm, glow, rough, metal, v);
    }
    float4 base = colorMap.Sample(materialSampler, input.uv) * tint;
    float3 n = input.n * rsqrt(max(dot(input.n, input.n), 1e-6));
    float light = .55 + .45 * saturate(dot(n, normalize(float3(-.3, .8, .5))));
    return float4(encode_color(base.rgb * light), base.a);
}
float4 ps_low_candidate(Pixel input) : SV_Target { return ps_main(input); }
float4 ps_emissive(Pixel input) : SV_Target {
    if (mnState.x < -0.5) return midnight_emissive(input);
    discard;
    return 0;
}
float4 ps_emissive_hdr(Pixel input) : SV_Target { discard; return 0; }
float4 ps_ads_ring(Pixel input) : SV_Target { discard; return 0; }
float4 ps_gaia_sight(Pixel input) : SV_Target { discard; return 0; }
float4 ps_gaia_projector(Pixel input) : SV_Target { discard; return 0; }
float4 ps_primordium_sight(Pixel input) : SV_Target { discard; return 0; }
