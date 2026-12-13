cbuffer SkinFxCB : register(b0) {
    float4x4 mvp;
    float4x4 mv;
    float4 color;
    float4 color2;
    float4 params;  // x: time, y: alpha/fade, z: speed/sharpness, w: fade/activity
    float4 params2; // x: near, y: far, z: distance, w: mode
};

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState sampWrap : register(s0);
SamplerState sampClamp : register(s1);

struct FxVert {
    float3 p : POSITION;
    float3 n : NORMAL;
    float2 uv : TEXCOORD0;
};

struct FxOut {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
    float3 lp : TEXCOORD1;
};

FxOut vs_unlit(FxVert v) {
    FxOut o;
    o.clip = mul(mvp, float4(v.p, 1));
    o.uv = v.uv;
    o.lp = v.p;
    return o;
}

FxOut vs_hull(FxVert v) {
    FxOut o;
    float dist = length(mul(mv, float4(v.p, 1)).xyz);
    float ext = lerp(params2.x, params2.y, saturate(dist / max(params2.z, 1e-4)));
    float3 p = v.p + normalize(v.n) * ext;
    o.clip = mul(mvp, float4(p, 1));
    o.uv = v.uv;
    o.lp = v.p;
    return o;
}

float4 ps_unlit(FxOut i) : SV_Target {
    float4 t = tex0.Sample(sampWrap, i.uv);
    float mask = params2.w > .5 ? t.g : 1.0;
    return float4(color.rgb * t.rgb, color.a * params.y * mask);
}

float4 ps_hull(FxOut i) : SV_Target {
    if (params2.w > .5) {
        // sigilOutline: scrolling smoke
        float2 drift = float2(params.x * params.z, 0.0);
        float smoke = tex0.Sample(sampWrap, i.uv + drift).r;
        float scroll = tex1.Sample(sampWrap, i.uv * float2(1.0, 1.5) - drift * 1.4).r;
        float a = params.y * saturate(smoke * (0.45 + 0.85 * scroll));
        return float4(color.rgb, a);
    }
    return float4(color.rgb, params.y);
}

float4 ps_beam(FxOut i) : SV_Target {
    float across = pow(max(0.0, 1.0 - abs(i.uv.x * 2.0 - 1.0)), params.z);
    float along = smoothstep(0.0, 0.03, i.uv.y) * pow(max(0.0, 1.0 - i.uv.y), params.w);
    return float4(color.rgb * across * along * params.y, 1.0);
}

float4 ps_blade_rays(FxOut i) : SV_Target {
    float taper = pow(max(0.0, 1.0 - i.uv.x), 1.7);
    float pulse = 0.65 + 0.35 * sin(params.x * 2.4);
    float a = taper * (0.13 * pulse + 0.24 * params.w);
    return float4(lerp(float3(0.65, 0.16, 1.0), float3(1.0, 0.65, 0.12), i.uv.x), a);
}

float4 ps_blade_aura(FxOut i) : SV_Target {
    float wave = 0.7 + 0.3 * sin(i.uv.y * 31.0 - params.x * 3.0);
    float core = exp(-pow((i.uv.x - 0.25) * 12.0, 2.0));
    float fade = pow(max(0.0, 1.0 - i.uv.x), 1.7) * smoothstep(0.0, 0.2, i.uv.x);
    float3 c = lerp(float3(0.65, 0.025, 1.1), float3(1.8, 0.65, 0.035), core);
    return float4(c, fade * (0.5 + 0.15 * wave + 0.2 * params.w));
}

float4 ps_solar_mid(FxOut i) : SV_Target {
    float yc = (i.lp.y - 12.2) / 1.6;
    float beam = exp(-yc * yc * 0.9);
    float zt = (i.lp.z + 16.7) / 49.3;
    float env = smoothstep(0.45, 0.6, zt) * smoothstep(1.0, 0.85, zt);
    float n = tex0.Sample(sampWrap, float2(i.lp.z * 0.035 - params.x * 0.22, i.lp.y * 0.09 + params.x * 0.05)).r;
    float pulse = 0.85 + 0.15 * sin(params.x * 2.4);
    float3 c = color.rgb * beam * env * (0.6 + 0.9 * n) * pulse * params.y * (1.0 + 0.8 * params.w);
    return float4(c + float3(0.25, 0.25, 0.25) * beam * beam * env * params.y, 1.0);
}

float4 ps_headhunter(FxOut i) : SV_Target {
    float4 m = tex1.Sample(sampClamp, i.uv);
    float mapV = tex0.Sample(sampClamp, i.uv).r;
    if (params2.w < 0.5) {
        // frame
        float v = pow(max(mapV, 0.0), params.z) * params.w * (1.0 - m.g);
        float3 c = lerp(color.rgb, color2.rgb, v * v) * (color.a * 0.42);
        return float4(c * v * params.y, 1.0);
    }
    // dots
    float3 c = lerp(color.rgb, color2.rgb, mapV) * mapV * color.a * params.y * 3.0;
    return float4(c, 1.0);
}
