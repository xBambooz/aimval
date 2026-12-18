R"(
struct SsaoParams {
    float4 projection;
    float4 extent;
};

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

float sample_ssao(float2 position, float depth, SsaoParams params) { return 1; }
float horizon_ssao(float2 position, SsaoParams params) { return 1; }
)"
