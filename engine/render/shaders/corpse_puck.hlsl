cbuffer Frame : register(b0) {
    row_major float4x4 projection;
    float4 origin;
    float4 eye;
    float4 settings;
};
Texture2D baseTex : register(t0);
Texture2D alphaTex : register(t1);
Texture2D noiseTex : register(t2);
SamplerState samp : register(s0);
SamplerState clamped : register(s1);
struct Vertex { float3 pos : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD; };
struct Pixel { float4 pos : SV_POSITION; float3 world : TEXCOORD0; float3 normal : TEXCOORD1; float2 uv : TEXCOORD2; };
Pixel vs(Vertex v) {
    Pixel o; o.world = v.pos + origin.xyz; o.pos = mul(float4(o.world, 1), projection);
    o.normal = v.normal; o.uv = v.uv; return o;
}
float4 ps(Pixel p) : SV_TARGET {
    if (settings.x < 0.5) {
        float4 c = baseTex.Sample(samp, p.uv);
        float mask = alphaTex.Sample(samp, p.uv).r;
        return float4(c.rgb * (0.55 + 0.45 * saturate(p.normal.y)) + c.rgb * mask * 0.1, 1);
    }
    float fade = settings.z;
    if (settings.x < 1.5) {
        float4 c = baseTex.Sample(samp, p.uv + float2(0, settings.y * 0.5));
        float noise = noiseTex.Sample(samp, p.uv * 20 + float2(0, settings.y * 10)).r;
        float rim = abs(dot(normalize(p.normal), normalize(eye.xyz - p.world)));
        float a = saturate(alphaTex.Sample(clamped, p.uv).r * noise * rim * fade * settings.w);
        return float4(pow(max(c.rgb, 0), 0.5) * float3(0.55, 0.88, 1.0), a);
    }
    if (settings.x < 2.5) {
        float4 c = baseTex.Sample(clamped, float2(p.uv.x, p.uv.y - 0.1));
        float noise = noiseTex.Sample(samp, p.uv * 30 + float2(0, settings.y * 10)).r;
        float2 auv = float2(1 - p.uv.y, p.uv.x);
        float beam = pow(max(alphaTex.Sample(clamped, auv).r, 0), 1.1);
        float a = saturate(beam * noise * c.a * fade);
        return float4(c.rgb * 2, a);
    }
    float2 d = (p.uv - 0.5) * 4.0;
    float2 polar = float2(atan2(d.y, d.x) / 6.2831853 + 0.5, length(d));
    float ring = alphaTex.Sample(clamped, float2(polar.x * 3, saturate(polar.y * 0.3))).r;
    return float4(0.45, 0.85, 1, saturate(ring * 0.2 * fade));
}
