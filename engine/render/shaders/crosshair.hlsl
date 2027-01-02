cbuffer Overlay : register(b0) {
    float4 rects[64];
    float4 colors[64];
    float2 center;
    float scope;
    float stretch;
    uint count;
    uint textured;
    float spreadRadius;
    float scopeDot;
    uint scopeStyle;
    uint quads;
    float2 pixelToClip;
};
Texture2D housing : register(t0);
SamplerState scopeSampler : register(s0);

struct Vertex {
    float4 position : SV_Position;
    nointerpolation float4 color : COLOR0;
};

Vertex vs_main(uint id : SV_VertexID, uint instance : SV_InstanceID) {
    Vertex vertex;
    vertex.color = 0;
    if (quads) {
        float4 rect = rects[instance];
        float2 corner = float2(id == 1 || id >= 4 ? rect.z : rect.x,
                               id == 2 || id == 3 || id == 5 ? rect.w : rect.y);
        vertex.position = float4((center + corner) * pixelToClip + float2(-1, 1), 0, 1);
        vertex.color = colors[instance];
    } else {
        vertex.position = float4(id == 2 ? 3 : -1, id == 1 ? -3 : 1, 0, 1);
    }
    return vertex;
}

float segment(float2 p, float2 a, float2 b) {
    float2 v = b - a;
    return length(p - a - v * saturate(dot(p - a, v) / dot(v, v)));
}

float4 over(float4 behind, float4 front) {
    return float4(behind.rgb * (1 - front.a) + front.rgb * front.a,
                  behind.a * (1 - front.a) + front.a);
}

float reticle_alpha(float2 q, float radius) {
    float2 v = abs(q);
    float reticle = 1 - smoothstep(.2, .65, min(v.x, v.y));
    float distanceToMark = segment(v, float2(265, 25), float2(276, 25));
    distanceToMark = min(distanceToMark, segment(v, float2(276, 0), float2(276, 25)));
    distanceToMark = min(distanceToMark, segment(v, float2(255, 0), float2(255, 6)));
    float hardware = 1 - smoothstep(.6, 1.4, distanceToMark);
    hardware = max(hardware, 1 - smoothstep(2.1, 2.9,
        segment(v, float2(0, 246), float2(0, 286))));
    distanceToMark = min(segment(v, float2(105, 264), float2(245, 225)),
        segment(v, float2(21, 264), float2(105, 264)));
    float angle = atan2(v.y, max(.0001, q.x));
    if (angle >= .14 && angle <= .39)
        distanceToMark = min(distanceToMark, min(abs(radius - 279), abs(radius - 286)));
    hardware = max(hardware, 1 - smoothstep(.1, .9, distanceToMark));
    return max(reticle * .78, hardware);
}

// port: app/sniper-scopes.js:38-59 (drawScope, tick) @f74986c
float4 scoped(float2 p) {
    float opacity = smoothstep(0, 1, scope);
    float scale = center.y * 2 / 572 * (1 + .12 * (1 - opacity));
    float2 q = p / float2(scale * stretch, scale);
    float2 v = abs(q);
    float y = 286 - v.y;
    float wedge = y < 65 ? lerp(390, 464, saturate(y / 65))
                         : lerp(464, 512, saturate((y - 65) / 15));
    if (y < 80 && v.x > wedge)
        return 0;

    float radius = length(q);
    float mask = smoothstep(319.6, 320.4, radius);
    float3 textureColor = 0;
    if (textured && v.x <= 512 && v.y <= 286)
        textureColor = housing.Sample(scopeSampler, q / float2(1024, 572) + .5).rgb;

    float alpha = reticle_alpha(q, radius) * (1 - mask);
    float3 ink = float3(8, 10, 11) / 255;
    return float4((textureColor * mask + ink * alpha) * opacity, (mask + alpha) * opacity);
}

// port: app/sniper-scopes.js:29-34 (drawWardenScope, tick) @91eb5be
float4 warden_scoped(float2 p) {
    float opacity = smoothstep(0, 1, scope);
    float zoomScale = 1 + .12 * (1 - opacity);
    float size = center.y * 2 * (.60 / .276) * zoomScale;
    float2 uv = p / float2(size * stretch, size) + .5;
    float4 housingSample = 0;
    if (textured && all(uv >= 0) && all(uv <= 1))
        housingSample = housing.Sample(scopeSampler, uv);

    float reticleScale = center.y * 2 * (.60 / 320) * zoomScale;
    float2 q = p / float2(reticleScale * stretch, reticleScale);
    float radius = length(q);
    float lens = 1 - smoothstep(319.6, 320.4, radius);
    float alpha = reticle_alpha(q, radius) * lens;
    float3 ink = float3(8, 10, 11) / 255;
    float4 behind = float4(housingSample.rgb * housingSample.a, housingSample.a);
    return over(behind, float4(ink, alpha)) * opacity;
}

// port: app/sniper-scopes.js:29-34 (drawTourScope) @f74986c
float4 tour_scoped(float2 p) {
    float opacity = smoothstep(0, 1, scope);
    float sightHeight = center.y * 2;
    float sightWidth = sightHeight * (1600.0 / 900.0) * stretch;
    float2 uv = p / float2(sightWidth, sightHeight) + .5;
    float4 housingSample = 0;
    if (textured && all(uv >= 0) && all(uv <= 1))
        housingSample = housing.Sample(scopeSampler, uv);
    float4 behind = float4(housingSample.rgb * housingSample.a, housingSample.a);
    float edge = max(.75, sightHeight / 900.0);
    float horizontal = abs(p.x) <= sightWidth * .335
        ? 1.0 - smoothstep(edge * .5, edge, abs(p.y)) : 0.0;
    float vertical = abs(p.y) <= sightHeight * .32
        ? 1.0 - smoothstep(edge * .5, edge, abs(p.x)) : 0.0;
    float mark = max(horizontal, vertical);
    float3 amber = float3(255.0, 198.0, 69.0) / 255.0;
    return over(behind, float4(amber, .65 * mark)) * opacity;
}

float4 ps_main(Vertex vertex) : SV_Target {
    if (quads)
        return float4(vertex.color.rgb * vertex.color.a, vertex.color.a);

    float2 p = vertex.position.xy - center;
    float4 result = scope > 0
        ? (scopeStyle == 2 ? tour_scoped(p) : scopeStyle == 1 ? warden_scoped(p) : scoped(p))
        : float4(0, 0, 0, 0);
    if (spreadRadius > 0) {
        float distanceToRing = abs(length(p / float2(stretch, 1)) - spreadRadius);
        result = over(result, float4(1, 1, 1, .65 * (1 - smoothstep(.1, .9, distanceToRing))));
    }
    if (scope > 0 && count > 0) {
        float dotAlpha = 1 - smoothstep(scopeDot - .5, scopeDot + .5, length(p));
        result = over(result, float4(colors[0].rgb, colors[0].a * dotAlpha));
    }
    return result;
}
