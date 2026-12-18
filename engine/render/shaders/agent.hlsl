cbuffer Scene : register(b0) {
    row_major float4x4 viewProjection;
    float4 eye;
    float4 sunDirection;
    float4 sun;
    float4 sky;
    float4 groundLight;
    float4 environmentSky;
    float4 environmentSun;
    float4 fogColor;       // see av::HeightFogConstants
    float4 fogParams;
    float4 fogDirectional;
    float4 fogExtra;
};
cbuffer Actor : register(b1) {
    column_major float4x4 model;
    column_major float4x4 bones[128];
    float4 actorOptions;
    float4 outlineRgb;
    float4 teamTint;
    float4 contact;
    float4 faceOptions;
};
Texture2D albedo : register(t0);
Texture2D orm : register(t1);
Texture2D teamMask : register(t2);
SamplerState atlas : register(s0);

struct Vtx {
    float3 position : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    uint4 joints : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
};
struct Pixel {
    float4 position : SV_POSITION;
    float3 world : TEXCOORD0;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD1;
    float height : TEXCOORD2;
    float depth : TEXCOORD3;
};
Pixel vs(Vtx input) {
    float3 p = 0;
    float3 n = 0;
    [unroll] for (uint i = 0; i < 4; ++i) {
        p += mul(bones[input.joints[i]], float4(input.position, 1)).xyz * input.weights[i];
        n += mul((float3x3)bones[input.joints[i]], input.normal) * input.weights[i];
    }
    Pixel output;
    output.world = mul(model, float4(p, 1)).xyz;
    output.position = mul(float4(output.world, 1), viewProjection);
    output.depth = output.position.w;
    output.normal = mul((float3x3)model, n);
    output.uv = input.uv;
    output.height = input.position.z / 180;
    return output;
}

float3 encode_color(float3 rgb) {
    rgb = saturate(rgb);
    return lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - .055, step(.0031308, rgb));
}

float4 ps(Pixel input) : SV_Target {
    float4 color = albedo.Sample(atlas, input.uv);
    float3 n = input.normal * rsqrt(max(dot(input.normal, input.normal), 1e-6));
    float light = .5 + .5 * saturate(dot(n, normalize(float3(-.3, .8, .5))));
    return float4(encode_color(color.rgb * light), color.a);
}
float4 ps_low_candidate(Pixel input) : SV_Target { return ps(input); }
float4 ps_face(Pixel input) : SV_Target {
    if (any(input.uv < 0) || any(input.uv > 1)) discard;
    float4 face = albedo.Sample(atlas, actorOptions.xy + input.uv * actorOptions.zw);
    return float4(encode_color(face.rgb), face.a);
}
float4 ps_xray(Pixel input) : SV_Target { return float4(encode_color(outlineRgb.rgb), .65); }
