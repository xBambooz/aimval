cbuffer Pose : register(b2) {
    float4x4 bones[256];
};
cbuffer Model : register(b0) {
    float4x4 projection;
    float4 tint;
    float4 material;
};
Texture2D colorMap : register(t0);
SamplerState materialSampler : register(s0);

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

float3 encode_color(float3 rgb) {
    rgb = saturate(rgb);
    return lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - .055, step(.0031308, rgb));
}

float4 ps_main(Pixel input) : SV_Target {
    float4 base = colorMap.Sample(materialSampler, input.uv) * tint;
    float3 n = input.n * rsqrt(max(dot(input.n, input.n), 1e-6));
    float light = .55 + .45 * saturate(dot(n, normalize(float3(-.3, .8, .5))));
    return float4(encode_color(base.rgb * light), base.a);
}
float4 ps_low_candidate(Pixel input) : SV_Target { return ps_main(input); }
float4 ps_emissive(Pixel input) : SV_Target { discard; return 0; }
float4 ps_emissive_hdr(Pixel input) : SV_Target { discard; return 0; }
float4 ps_ads_ring(Pixel input) : SV_Target { discard; return 0; }
float4 ps_gaia_sight(Pixel input) : SV_Target { discard; return 0; }
float4 ps_gaia_projector(Pixel input) : SV_Target { discard; return 0; }
float4 ps_primordium_sight(Pixel input) : SV_Target { discard; return 0; }
