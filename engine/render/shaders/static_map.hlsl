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
};

struct Mapping {
    float4 scaleOffset;
    float4 rotationUv;
};

cbuffer Door : register(b4) {
    row_major float4x4 doorWorld;
    float4 doorParams;
    float4 bendCenter;
    float4 bendDisplacement;
    float4 doorGlow;
};

cbuffer Material : register(b1) {
    float4 baseColor;
    float4 emissive;
    float4 surface;
    float4 lightmap;
    uint4 flags;
    Mapping maps[5];
};

Texture2D albedo : register(t0);
Texture2D screenTexture : register(t9);
SamplerState colorSampler : register(s0);
SamplerState linearClamp : register(s5);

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
};

// A depth from the full matrix carries the rounding error of world coordinates, which is larger
// than the gap between a wall and what hangs on it. Taking it from w keeps that gap.
// Shadow matrices leave cameraUp.w at zero.
float4 clip_position(float3 world) {
    precise float4 position = mul(float4(world, 1), viewProjection);
    if (cameraUp.w != 0) position.z = position.w * cameraRight.w + cameraUp.w;
    return position;
}

float3 bend_rope(float3 world) {
    if (bendCenter.w <= 0) return world;
    const float amount = 1 - smoothstep(0, bendCenter.w, distance(world, bendCenter.xyz));
    return world + bendDisplacement.xyz * amount;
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
    world = bend_rope(world);
    output.position = clip_position(world);
    output.world = world;
    output.normal = normal;
    output.tangent = tangent;
    output.uv = input.uv;
    output.uv1 = input.uv1;
    output.color = input.color;
    output.lightUV = input.lightUV;
    output.depth = output.position.w;
    return output;
}

// Depth only stream for solid batches. It must compute the clip position with the exact
// expression map_vs uses, so the lit pass LESS_EQUAL test against the prepass depth holds.
struct DepthVertex { float3 world : POSITION; };
float4 depth_vs(DepthVertex v) : SV_Position {
    float3 world = doorParams.x != 0 ? mul(float4(v.world, 1), doorWorld).xyz : v.world;
    return clip_position(bend_rope(world));
}

float3 encode_color(float3 rgb) {
    rgb = saturate(rgb);
    return lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - .055, step(.0031308, rgb));
}

float4 sample_base(Pixel input) {
    float4 color = baseColor * input.color;
    if (flags.x & 1) {
        float2 uv = maps[0].rotationUv.z == 0 ? input.uv : input.uv1;
        uv *= maps[0].scaleOffset.xy;
        float2 rotation = maps[0].rotationUv.xy;
        uv = float2(dot(uv, float2(rotation.x, -rotation.y)),
                    dot(uv, rotation.yx)) + maps[0].scaleOffset.zw;
        color *= albedo.Sample(colorSampler, uv);
    }
    return color;
}

float4 shade(Pixel input, bool front, float4 color) {
    float3 n = input.normal * rsqrt(max(dot(input.normal, input.normal), 1e-6)) * (front ? 1 : -1);
    float3 light = .45 + sunColor.rgb * saturate(dot(n, sunDirection.xyz));
    return float4(encode_color(color.rgb * light), flags.y == 1 ? color.a : 1);
}

float4 map_ps(Pixel input, bool front : SV_IsFrontFace) : SV_Target {
    return shade(input, front, sample_base(input));
}
float4 cutout_ps(Pixel input, bool front : SV_IsFrontFace) : SV_Target {
    float4 color = sample_base(input);
    clip(color.a - emissive.w);
    return shade(input, front, color);
}
float4 coverage_ps(Pixel input) : SV_Target { return 1; }
float4 cutout_coverage_ps(Pixel input) : SV_Target {
    clip(sample_base(input).a - emissive.w);
    return 1;
}
void shadow_ps(Pixel input) { clip(sample_base(input).a - emissive.w); }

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

float4 decode_ps(ScreenVertex input) : SV_Target {
    return screenTexture.Load(int3(input.position.xy, 0));
}
float4 sky_ps(ScreenVertex input) : SV_Target { return float4(.2, .24, .3, 1); }

struct ScoreboardVertex {
    float3 world : POSITION;
    float2 uv : TEXCOORD0;
    float2 atlas : TEXCOORD1;
};

struct ScoreboardPixel {
    float4 position : SV_Position;
    float3 world : POSITION;
    float2 uv : TEXCOORD0;
    float2 atlas : TEXCOORD1;
    float depth : TEXCOORD2;
};

ScoreboardPixel range_scoreboard_vs(ScoreboardVertex input) {
    ScoreboardPixel output;
    output.position = clip_position(input.world);
    output.world = input.world;
    output.uv = input.uv;
    output.atlas = input.atlas;
    output.depth = output.position.w;
    return output;
}

float4 range_scoreboard_lcd_ps(ScoreboardPixel input) : SV_Target {
    return float4(encode_color(albedo.Sample(colorSampler, input.uv).rgb), 1.0);
}

float4 range_scoreboard_label_ps(ScoreboardPixel input) : SV_Target {
    float mask = albedo.Sample(linearClamp, input.atlas).r;
    return float4(encode_color(float3(0.397, 0.827, 0.827)), saturate(1.975548 * saturate(0.8 * mask - 0.4)));
}

float4 range_scoreboard_digit_ps(ScoreboardPixel input) : SV_Target {
    float sdf = albedo.Sample(linearClamp, input.atlas).r;
    float core = saturate(100.0 * sdf - 50.0);
    return float4(encode_color(float3(0.28, 0.8, 0.8) * core), 1.0);
}
