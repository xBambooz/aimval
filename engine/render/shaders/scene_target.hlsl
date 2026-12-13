Texture2D image : register(t0);
SamplerState linearClamp : register(s0);
cbuffer Post : register(b0) { float fxaa; float fade; float2 pad; }
struct Vertex { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
Vertex vs(uint id : SV_VertexID) {
    Vertex v; v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2,-2) + float2(-1,1), 0, 1); return v;
}
float luma(float3 c) { return dot(c, float3(.299,.587,.114)); }
float3 antiAlias(float2 uv, float3 c) {
    uint w,h; image.GetDimensions(w,h); float2 px = 1.0 / float2(w,h);
    float3 nw = image.Sample(linearClamp,uv+float2(-1,-1)*px).rgb;
    float3 ne = image.Sample(linearClamp,uv+float2(1,-1)*px).rgb;
    float3 sw = image.Sample(linearClamp,uv+float2(-1,1)*px).rgb;
    float3 se = image.Sample(linearClamp,uv+float2(1,1)*px).rgb;
    float m=luma(c), a=luma(nw), b=luma(ne), d=luma(sw), e=luma(se);
    float low=min(m,min(min(a,b),min(d,e))), high=max(m,max(max(a,b),max(d,e)));
    if (high-low < max(.0312,high*.125)) return c;
    float2 dir=float2(-((a+b)-(d+e)), (a+d)-(b+e));
    float reduce=max((a+b+d+e)*(.25*.125),1.0/128.0);
    dir=clamp(dir/(min(abs(dir.x),abs(dir.y))+reduce),-8,8)*px;
    float3 ca=.5*(image.Sample(linearClamp,uv+dir*(1.0/3.0-.5)).rgb+
                  image.Sample(linearClamp,uv+dir*(2.0/3.0-.5)).rgb);
    float3 cb=ca*.5+.25*(image.Sample(linearClamp,uv-dir*.5).rgb+
                           image.Sample(linearClamp,uv+dir*.5).rgb);
    float lb=luma(cb); return lb<low || lb>high ? ca : cb;
}
float4 ps(Vertex v) : SV_TARGET {
    float3 c = image.Sample(linearClamp,v.uv).rgb;
    if (fxaa > 0) c = antiAlias(v.uv, c);
    return float4(c * (1.0 - fade), 1);
}
