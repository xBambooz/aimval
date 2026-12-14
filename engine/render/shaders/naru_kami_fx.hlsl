cbuffer NaruFx : register(b0) {
    float4x4 world;
    float4x4 projection;
    float4 tint;         // rgb color, a opacity
    float4 uv_xform;     // xy repeat, zw offset
    float4 mode;         // x is_sprite, y out_srgb, z water_time, w water_reveal
    float4 sprite_size;  // xy view-space meters
    float4 water_low;
    float4 water_high;
    float4 water_edge;
};

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState wrap_sampler : register(s0);

struct BasicVertex {
    float3 p : POSITION;
    float2 uv : TEXCOORD0;
};

struct SweepVertex {
    float3 p : POSITION;
    float2 uv : TEXCOORD0;
    float alpha : TEXCOORD1;
};

struct BasicPixel {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
};

struct WaterPixel {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
    float blade_along : TEXCOORD1;
};

struct SweepPixel {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
    float alpha : TEXCOORD1;
};

float3 srgb_from_linear(float3 c) {
    return lerp(12.92 * c, 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055, step(0.0031308, c));
}

float3 linear_from_srgb(float3 c) {
    return lerp(c / 12.92, pow(max((c + 0.055) / 1.055, 0.0), 2.4), step(0.04045, c));
}

BasicPixel vs_basic(BasicVertex v) {
    BasicPixel o;
    float3 view_p;
    float2 uv;
    if (mode.x > 0.5) {
        float3 center = float3(world[0][3], world[1][3], world[2][3]);
        view_p = center + float3((v.uv.x - 0.5) * sprite_size.x,
                                 (0.5 - v.uv.y) * sprite_size.y, 0.0);
        float v_three = 1.0 - v.uv.y;
        uv = float2(v.uv.x * uv_xform.x + uv_xform.z,
                    1.0 - (v_three * uv_xform.y + uv_xform.w));
    } else {
        view_p = mul(world, float4(v.p, 1.0)).xyz;
        uv = float2(v.uv.x * uv_xform.x + uv_xform.z,
                    1.0 - (v.uv.y * uv_xform.y + uv_xform.w));
    }
    o.clip = mul(projection, float4(view_p, 1.0));
    o.uv = uv;
    return o;
}

float4 ps_basic(BasicPixel i) : SV_Target {
    float4 tex = tex0.Sample(wrap_sampler, i.uv);
    float3 c = tint.rgb * tex.rgb;
    float a = saturate(tint.a * tex.a);
    if (mode.y < 0.5) {
        c = srgb_from_linear(c);
    }
    return float4(c, a);
}

WaterPixel vs_water(BasicVertex v) {
    WaterPixel o;
    float3 view_p = mul(world, float4(v.p, 1.0)).xyz;
    o.clip = mul(projection, float4(view_p, 1.0));
    o.uv = v.uv;
    o.blade_along = clamp((v.p.y - 10.71) / 85.02, 0.0, 1.0);
    return o;
}

float4 ps_water(WaterPixel i) : SV_Target {
    float reveal = mode.w >= 1.0
        ? 1.0
        : 1.0 - smoothstep(mode.w - 0.035, mode.w + 0.035, i.blade_along);
    if (reveal <= 0.0) discard;
    float2 p = i.uv;
    float2 u1 = p * float2(1.1, 2.0) + float2(0.012, -0.035) * mode.z;
    float2 u2 = p * float2(2.4, 1.7) + float2(-0.018, 0.026) * mode.z;
    float2 u3 = p * float2(1.5, 1.5) + float2(-0.014, 0.025) * mode.z;
    float n = tex0.Sample(wrap_sampler, float2(u1.x, 1.0 - u1.y)).r;
    float n2 = tex0.Sample(wrap_sampler, float2(u2.x, 1.0 - u2.y)).r;
    float c = tex1.Sample(wrap_sampler, float2(u3.x, 1.0 - u3.y)).r;
    float wave = max(smoothstep(0.025, 0.32, c) * (0.5 + 0.5 * n2),
                     smoothstep(0.25, 0.65, 0.65 * n + 0.35 * n2) * 0.55);
    float edge = 1.0 - smoothstep(0.02, 0.15, min(p.y, 1.0 - p.y));
    float3 base = lerp(water_low.rgb, water_high.rgb, clamp(0.23 + n * 0.60, 0.0, 1.0));
    float3 col = lerp(base, water_high.rgb, clamp(wave * 0.85 + edge * 0.55, 0.0, 0.9))
               + water_edge.rgb * edge;
    if (mode.y > 0.5) {
        col = linear_from_srgb(col);
    }
    return float4(col, 0.88 * reveal);
}

SweepPixel vs_sweep(SweepVertex v) {
    SweepPixel o;
    o.clip = mul(projection, float4(v.p, 1.0));
    o.uv = v.uv;
    o.alpha = v.alpha;
    return o;
}

float4 ps_sweep(SweepPixel i) : SV_Target {
    float n = tex0.Sample(wrap_sampler, float2(i.uv.x * 2.0, 1.0 - i.uv.y)).r;
    float edge = smoothstep(0.0, 0.12, i.uv.y) * (1.0 - smoothstep(0.88, 1.0, i.uv.y));
    float3 c = tint.rgb * (0.5 + 0.5 * n);
    if (mode.y < 0.5) {
        c = srgb_from_linear(c);
    }
    return float4(c, i.alpha * edge * 0.48);
}
