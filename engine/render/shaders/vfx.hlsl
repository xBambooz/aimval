cbuffer Effect : register(b0) {
    float4x4 world;      // effect local space to viewmodel view space
    float4x4 projection;
    float4 tint;         // rgb peak color, a overall alpha
    float4 mode;         // x time, y kind (0 mesh, 1 sprite, 2 beam, 4 ribbon), z layer count, w color mode
    float4 shape;        // fresnel mult, fresnel power, gradient mult, gradient power
    float4 extent;       // width, length (view meters), pivot, jitter (view meters)
    float4 axis;         // bone frame axis, w nonzero when axis locked
    float4 color_info;   // lut exponent, gradient u scale, gradient u offset, gradient v / opacity offset
    float4 color_extra;  // lut saturation, lut saturation multiplier, ramp floor, vertex color on
    float4 camera;       // camera direction in the bone frame, w glow intensity
    float4 layer_a[3];   // scale xy, offset zw
    float4 layer_b[3];   // scroll xy, rotate (turns), power
    float4 layer_op;     // 1 multiply, 0 add, per layer
    float4 layer_flags;  // 1 scale about the center, 0 scale from the origin, per layer
    float4 layer_srgb;   // 1 linearize the sample (Unreal SRGB), per layer
    float4 layer_polar;  // xyz: 1 UVPolar per layer, w: 1 Schlick fresnel for shape.xy
    float4 radial;       // radius, density, noise radius, noise density (radius 0 is off)
    float4 radial_shape; // multiplier, power, blade base
    float4 layer_clamp;  // 0 wrap, 1 clamp, 2 clip
    float4 blades;       // inner, outer, count, depth (outer 0 is off)
    float4 turbine_a;    // bladePower, bladeAdd, bladeMult, enabled
    float4 turbine_b;    // additivePower, additiveMult, gradientPower, gradientMult
    float4 turbine_c;    // add, subPower, subMult, square
    float4 layer_bias;   // per-layer post-power bias
    float4 wave_x;       // period, speed, amplitude
    float4 wave_y;       // period, speed, amplitude
    float4 distort;      // scale xy, scroll zw
    float4 distort_info; // x: distortion strength, y: 1 linearize distortMap (Unreal SRGB)
    float4 bounds_min;   // local AABB min xyz
    float4 bounds_span;  // local AABB size xyz
    float4 emission;     // low color rgb, w enables layer 0 green emission detail
    float4 dissolve;     // x = Cascade Dissolve threshold
    float4 style;        // additive, ribbon width and camera lift (meters), mote loop (seconds)
    float4 mote_offset;  // sine, cosine and rise (local centimeters)
    float4 ramp_control; // brightness layer (one-based), mesh V, age scroll, wrap brightness
    float4 post_mask;    // xyz: 1 multiplies that layer into alpha after the LUT, w: vertex RGB
    float4 layer_channel; // per-layer texture channel selector (0 r, 1 g, 2 b, 3 a)
    float4 ramp_range;    // x LUT_Min, y LUT_Max, z +vertex V or -inverse layer U power, w U edge gain
    // Material programs (run_program below).
    float4 program;       // x id, y clock seconds, z normalized age, w LUT nearest
    float4 particle;      // x particle alpha (unclamped), yzw particle rgb
    float4 dyn;           // Cascade ParameterDynamic 0..3
    float4 tracks;        // FXC timeline tracks 0..3
    float4 lut_map;       // LUT_Min, LUT_Max, u scale, u bias
    float4 sprite_geo;    // x rotation (radians), yz pivot, w lock (0 camera, 1 plane normal x, 2 normal y)
    float4 ptex_srgb[2];  // 1 linearizes program texture i
    float4 ptex_address[2]; // 0 wrap, 1 clamp, 2 clip
    float4 params[12];
    float4 color_multiplier; // RGB by normalized particle age, w is curved mesh handedness (0 for legacy).
};
Texture2D layer0 : register(t0);
Texture2D layer1 : register(t1);
Texture2D layer2 : register(t2);
Texture2D ramp : register(t3);
Texture2D distortMap : register(t4);
Texture2D ptex0 : register(t5);
Texture2D ptex1 : register(t6);
Texture2D ptex2 : register(t7);
Texture2D ptex3 : register(t8);
Texture2D ptex4 : register(t9);
Texture2D ptex5 : register(t10);
SamplerState wrap : register(s0);
SamplerState clamped : register(s1);
SamplerState nearest : register(s2);

struct Vertex {
    float3 p : POSITION;
    float3 n : NORMAL;
    float2 uv : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 color : COLOR0;
};
struct Pixel {
    float4 clip : SV_Position;
    float3 p : TEXCOORD0;
    float3 n : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float3 gen : TEXCOORD3;
    float2 uv1 : TEXCOORD4;
    float color_weight : TEXCOORD5;
    float4 color : COLOR0;
};

float3 strip_across(float3 tangent, float3 position) {
    float3 eye = position * rsqrt(max(dot(position, position), 1e-8));
    float3 across = cross(tangent, eye);
    if (dot(across, across) < 1e-6) {
        float3 fallback = abs(tangent.z) < .9 ? float3(0, 0, 1) : float3(0, 1, 0);
        across = cross(tangent, fallback);
    }
    return normalize(across);
}

float3 curved_mesh_normal(float3 n) {
    float3x3 columns = transpose((float3x3)world);
    float3 c0 = cross(columns[1], columns[2]);
    float3 c1 = cross(columns[2], columns[0]);
    float3 c2 = cross(columns[0], columns[1]);
    // The cofactor transform also preserves surface normals when only one axis collapses.
    float3 transformed = (c0 * n.x + c1 * n.y + c2 * n.z) * color_multiplier.w;
    float length_sq = dot(transformed, transformed);
    if (!isfinite(length_sq) || length_sq < 1e-30) {
        transformed = mul((float3x3)world, n);
        length_sq = dot(transformed, transformed);
    }
    return isfinite(length_sq) && length_sq >= 1e-30
        ? transformed * rsqrt(length_sq) : float3(0, 0, 1);
}

Pixel vs_main(Vertex v) {
    Pixel o;
    float3 center = float3(world[0][3], world[1][3], world[2][3]);
    float3 view_p;
    float3 normal = float3(0, 0, 1);
    float2 uv = v.uv;
    float particle_alpha = 1;
    if (mode.y > 3.5) {
        view_p = v.p + strip_across(v.n, v.p) * (v.uv.y - .5) * extent.x * v.uv1.x;
    } else if (axis.w > 1.5) {
        float t = v.uv.x;
        float wobble = extent.w * sin(t * 37.0 + mode.x * 23.0) * sin(3.14159265 * t)
            * sin(t * 11.0 - mode.x * 17.0);
        view_p = center + axis.xyz * t * extent.y;
        view_p += strip_across(axis.xyz, view_p) * ((v.uv.y - .5) * extent.x + wobble);
        uv.x *= extent.z;
    } else if (style.w > 0) {
        float life = frac(mode.x / style.w + v.uv1.x);
        float angle = 6.28318531 * (life + v.uv1.x);
        float3 drift = mote_offset.xyz * float3(sin(angle), cos(angle), life);
        view_p = mul(world, float4(v.p + drift, 1)).xyz;
        view_p.xy += (v.uv - .5) * extent.xy;
        particle_alpha = sin(3.14159265 * life) * (1 - life);
    } else if (style.y > 0) {
        view_p = mul(world, float4(v.p, 1)).xyz;
        float3 eye = normalize(-view_p);
        float3 tangent = normalize(mul((float3x3)world, v.n));
        float3 across = cross(tangent, eye);
        across *= rsqrt(max(dot(across, across), 1e-8));
        view_p += across * (v.uv.x - .5) * style.y + eye * style.z;
    } else if (mode.y < .5) {
        view_p = mul(world, float4(v.p, 1)).xyz;
        normal = color_multiplier.w != 0.0 ? curved_mesh_normal(v.n)
                                           : normalize(mul((float3x3)world, v.n));
    } else if (program.x > .5 && mode.y < 1.5) {
        // Cascade sprite: PivotOffset, StartRotation, then either facing the camera or locked to
        // the bone plane whose normal is x or y (EPAL_X, EPAL_Y).
        float2 q = float2(v.uv.x - .5 - sprite_geo.y, .5 - v.uv.y - sprite_geo.z) * extent.xy;
        float s = sin(sprite_geo.x);
        float k = cos(sprite_geo.x);
        q = float2(q.x * k - q.y * s, q.x * s + q.y * k);
        float3 right = float3(1, 0, 0);
        float3 up = float3(0, 1, 0);
        if (sprite_geo.w > 1.5) {
            right = normalize(mul((float3x3)world, float3(1, 0, 0)));
            up = normalize(mul((float3x3)world, float3(0, 0, 1)));
        } else if (sprite_geo.w > .5) {
            right = normalize(mul((float3x3)world, float3(0, 1, 0)));
            up = normalize(mul((float3x3)world, float3(0, 0, 1)));
        }
        view_p = center + right * q.x + up * q.y;
        normal = normalize(cross(right, up));
    } else {
        float3 eye = normalize(center);
        float3 along;
        float3 across;
        if (axis.w > .5) {
            // Sprites keep the authored axis in the plane that faces the camera. A muzzle flash
            // points down the barrel, which is nearly straight away from the camera; using the raw
            // 3D axis foreshortens its length to nothing and leaves the width axis to dominate, so
            // the flame reads as rotated across the barrel. Beams stay in 3D space.
            along = normalize(mul((float3x3)world, axis.xyz));
            if (mode.y < 1.5) {
                along = along - eye * dot(along, eye);
                if (dot(along, along) < 1e-6) {
                    along = cross(float3(1, 0, 0), eye);
                }
                along = normalize(along);
            }
            across = normalize(cross(along, eye));
        } else {
            across = float3(1, 0, 0);
            along = float3(0, 1, 0);
        }
        float t = v.uv.x;
        float side = v.uv.y - .5;
        if (mode.y < 1.5) {
            // Sprite: a quad centered on the bone, uv.x across and uv.y along.
            if (any(sprite_geo.xyz != 0)) {
                float2 q = float2(v.uv.x - .5 - sprite_geo.y, .5 - v.uv.y + extent.z - sprite_geo.z) * extent.xy;
                float s, k;
                sincos(sprite_geo.x, s, k);
                view_p = center + across * (q.x * k - q.y * s) + along * (q.x * s + q.y * k);
            } else {
                view_p = center + across * (v.uv.x - .5) * extent.x + along * (.5 - v.uv.y + extent.z) * extent.y;
            }
            uv = v.uv;
        } else {
            // Beam: a strip of segments, uv.x along the length, pivoting at one end.
            float wobble = extent.w * sin(t * 37.0 + mode.x * 23.0) * sin(3.14159265 * t)
                * sin(t * 11.0 - mode.x * 17.0);
            view_p = center + along * (t - extent.z) * extent.y + across * (side * extent.x + wobble);
            uv = float2(t, v.uv.y);
        }
        normal = float3(0, 0, 1);
    }
    o.p = view_p;
    o.clip = mul(projection, float4(view_p, 1));
    o.n = normal;
    o.uv = uv;
    // The material raises V to the power before rasterization.
    o.color_weight = ramp_range.z > 0 && v.uv.y > 0 ? pow(v.uv.y, ramp_range.z) : 0;
    o.uv1 = mode.y < .5 ? v.uv1 : uv;
    o.gen = (v.p - bounds_min.xyz) / max(bounds_span.xyz, 1e-5);
    o.color = v.color * float4(1, 1, 1, particle_alpha);
    return o;
}

float3 linear_from_srgb(float3 color) {
    return lerp(color / 12.92, pow(max((color + .055) / 1.055, 0), 2.4), step(.04045, color));
}

float2 layer_uv(float2 uv, int i) {
    float2 c = uv - .5;
    float turns = layer_b[i].z * 6.28318531;
    float s = sin(turns);
    float k = cos(turns);
    c = float2(c.x * k - c.y * s, c.x * s + c.y * k);
    float2 p = c + .5;
    // Scale about the center (VALORANT's Scale Center = true) or from the texture origin
    // (Scale Center = false), then offset and scroll.
    float2 scaled = layer_flags[i] > .5 ? c * layer_a[i].xy + .5 : p * layer_a[i].xy;
    return scaled + layer_a[i].zw + layer_b[i].xy * mode.x;
}

// Unreal's UVPolar (VectorToRadialValue): angle in [0, 1), radius scaled 4x from center.
float2 polar_uv(float2 uv) {
    float2 d = (uv - .5) * 4.0;
    return float2(frac(atan2(d.y, d.x) / 6.28318531), length(d));
}

float pick_channel(float4 value, float channel) {
    int c = (int)channel;
    return c <= 0 ? value.r : c == 1 ? value.g : c == 2 ? value.b : value.a;
}

float mask(int i, float2 uv, float2 ddx_uv, float2 ddy_uv, bool use_grad) {
    float2 p = layer_uv(uv, i);
    float a = 0;
    float b = 0;
    const float channel = layer_channel[i];
    if (use_grad) {
        float4 sa = i == 0 ? layer0.SampleGrad(wrap, p, ddx_uv, ddy_uv)
                   : i == 1 ? layer1.SampleGrad(wrap, p, ddx_uv, ddy_uv)
                            : layer2.SampleGrad(wrap, p, ddx_uv, ddy_uv);
        float4 sb = i == 0 ? layer0.SampleGrad(clamped, p, ddx_uv, ddy_uv)
                   : i == 1 ? layer1.SampleGrad(clamped, p, ddx_uv, ddy_uv)
                            : layer2.SampleGrad(clamped, p, ddx_uv, ddy_uv);
        a = pick_channel(sa, channel);
        b = pick_channel(sb, channel);
    } else {
        float4 sa = i == 0 ? layer0.Sample(wrap, p) : i == 1 ? layer1.Sample(wrap, p)
                                                             : layer2.Sample(wrap, p);
        float4 sb = i == 0 ? layer0.Sample(clamped, p) : i == 1 ? layer1.Sample(clamped, p)
                                                                 : layer2.Sample(clamped, p);
        a = pick_channel(sa, channel);
        b = pick_channel(sb, channel);
    }
    float clamp_mode = layer_clamp[i];
    float value = lerp(a, b, saturate(clamp_mode));
    if (clamp_mode > 1.5 && (p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1)) {
        value = 0;
    }
    // A texture with SRGB set in Unreal is linearized by the sampler; AimVal mask pngs keep the
    // encoded bytes, so decode here instead.
    if (layer_srgb[i] > .5) {
        value = linear_from_srgb(value.xxx).x;
    }
    float shaped = pow(saturate(value), max(layer_b[i].w, .01));
    if (layer_bias[i] != 0) {
        shaped = saturate(shaped + layer_bias[i]);
    }
    return shaped;
}

float3 srgb(float3 color) {
    return lerp(12.92 * color, 1.055 * pow(max(color, 0), 1.0 / 2.4) - .055, step(.0031308, color));
}

// Unreal ExponentialDensity / RadialGradientExponential: 1 - exp2(-pow(t * density, 2)).
float radial_gradient(float dist, float radius, float density) {
    float t = 1.0 - dist / max(radius, 1e-5);
    if (t <= 0.0 || abs(t) <= 1e-5) {
        return 0.0;
    }
    return 1.0 - exp2(-pow(t * density, 2.0));
}

// ---- material programs: decoded Cascade particle materials, parameters from the parsed facts ----
// Every program reads the mesh or sprite uv as Unreal and D3D do (v down). Texture k is bound at
// t5 + k with its Unreal sampler address and SRGB flag. The baker (tools/skins/lib/cascade-bake.cjs)
// writes params[] in the layouts listed per program below.

float4 ptex_raw(int k, SamplerState s, float2 uv) {
    return k == 0 ? ptex0.Sample(s, uv) : k == 1 ? ptex1.Sample(s, uv) : k == 2 ? ptex2.Sample(s, uv)
         : k == 3 ? ptex3.Sample(s, uv) : k == 4 ? ptex4.Sample(s, uv) : ptex5.Sample(s, uv);
}

float4 psample(int k, float2 uv) {
    float address = ptex_address[k / 4][k % 4];
    float4 value = address < .5 ? ptex_raw(k, wrap, uv) : ptex_raw(k, clamped, uv);
    if (address > 1.5 && (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1)) {
        value = 0;
    }
    if (ptex_srgb[k / 4][k % 4] > .5) {
        value.rgb = linear_from_srgb(value.rgb);
    }
    return value;
}

// u = sat(sat(LUT_Min + (LUT_Max - LUT_Min) * x) * scale + bias) on the effect's LUT row.
float lut_u(float x) {
    return saturate(lerp(lut_map.x, lut_map.y, x));
}

float3 lut(float x) {
    float2 at = float2(saturate(lut_u(x) * lut_map.z + lut_map.w), .5);
    return program.w > .5 ? ramp.Sample(nearest, at).rgb : ramp.Sample(clamped, at).rgb;
}

// Blender's Map Range smoothstep: a constant edge pair keeps its sign, a texture edge does not.
float smooth_edges(float lo, float hi, float x) {
    float t = saturate((x - lo) / (abs(hi - lo) > 1e-5 ? hi - lo : 1e-5));
    return t * t * (3 - 2 * t);
}

float smooth_texture_edge(float lo, float hi, float x) {
    float t = saturate((x - lo) / max(abs(hi - lo), 1e-4));
    return t * t * (3 - 2 * t);
}

float4 translucent(float3 color, float strength, float alpha) {
    alpha = saturate(alpha);
    return float4(max(color, 0) * strength * alpha, alpha);
}

float facing(Pixel i) {
    return saturate(abs(dot(normalize(i.n), normalize(-i.p))));
}

float4 run_program(Pixel i) {
    const int id = (int)program.x;
    const float clock = program.y;
    const float pa = particle.x;
    const float3 pc = particle.yzw;
    const float U = i.uv.x;
    const float V = i.uv.y;

    if (id == 1) {
        // Rose_AK_Equip_Reveal_MAT. p0 (UTile, VTile, UOffset, VOffset), p1 (Multiply,
        // EdgeThickness, DissolveOpacity), p2 (Rim_Fresnel * Rim_Power, Rim_Multiply).
        float noise = psample(0, float2(U * params[0].x + params[0].z,
                                        1 - ((1 - V) * params[0].y + params[0].w))).r;
        float base = U - dyn.x + noise * params[1].x;
        float eth = params[1].y;
        float edge = saturate(base * (2 * eth + 1) - eth);
        float dis = params[1].z;
        float inner = saturate(edge * 2) * (1 - dis) + dis;
        float comb = (1 - inner) * edge + inner;
        float m = (1 - U) * pa * max(comb, 0);
        clip(m - .3333);
        float rim = saturate(pow(max(1 - facing(i), 1e-5), params[2].x) * params[2].y);
        float e2 = saturate(edge * 2);
        float e2_hi = saturate((edge - .5) * 2);
        float r_ch = .5 + (1 - rim) * (.5 - e2 + (e2_hi - (1 - e2)) * edge);
        float g_ch = .5 + (1 - rim) * .5;
        float tip = saturate(1 - abs(edge * 2 - 1));
        float strength = .45 + 2.2 * max(rim, tip);
        return float4(lut(r_ch * .41 + g_ch * .59) * strength, 1);
    }
    if (id == 2) {
        // Rose_AK_Equip_Ribbon_MAT. p0 (Scale U, Scale V, Offset U, Offset V), p1 (U Scale,
        // V Scale, Ribbon Fill).
        float su = params[0].x;
        float sv = params[0].y;
        float u0 = dyn.y + .5 + params[0].z + U * su - .5 * su;
        float v0 = V * sv + .5 - .5 * sv + params[0].w;
        float t0 = psample(0, float2(u0, v0)).r;
        float t1 = psample(1, float2(U * params[1].x, V * params[1].y)).r;
        float t2 = psample(2, float2(U, V)).r;
        float p = t1 * t0;
        float lerp_tp = (p - t0) * dyn.x + t0;
        float extra = p * (1 - t1 * (1 - t0));
        float raw = saturate(t2 * 5) * (lerp_tp + extra) * params[1].z;
        return translucent(lut(raw), .55 + 2.2 * lut_u(raw), saturate(raw) * pa);
    }
    if (id == 3) {
        // Rose_AK_Idle_WispRibbons_MAT. p0 (Scale U, Scale V, Speed U, Speed V), p1 (Edge Break
        // Scale U, Edge Break Scale V * Scale V, Top Fill, Cap Fade), p2 (Blend Amount,
        // LUT Intensity), p3 Variant Color.
        float t0 = psample(0, float2(U, V)).r;
        float t1 = psample(1, float2(U * params[0].x + clock * params[0].z, V * params[0].y + clock * params[0].w)).r;
        float t2 = psample(2, float2(1 - V, U)).r;
        float t3 = psample(3, float2(1 - V, U)).r;
        float t4 = psample(4, float2(U * params[1].x + clock * params[0].z, V * params[1].y + clock * params[0].w)).r;
        float t5 = psample(5, float2(U, V)).r;
        float v94 = t2 * params[1].z + saturate(t1 + .3);
        float v117 = saturate(t4 - 1 + t3 * 2);
        float v130 = v117 * v94 * pow(max(t5, 1e-5), params[1].w);
        float v134 = saturate(max(v130, 0) * max(v130, 0));
        float v136 = t2 * 2 - t1;
        float v139 = saturate(v136 + dyn.x) * v134;
        float boost = (v136 + .8) * t0;
        float boost_mix = boost + (1 - boost) * params[2].x;
        return translucent(lut(v139) * params[3].rgb, max(boost_mix, 0) * params[2].y, v139 * pa);
    }
    if (id == 4) {
        // Rose_AK_Idle_GunMask_MI. p0.x LUT Intensity.
        return translucent(lut(.6), params[0].x, psample(0, float2(U, V)).r * pa);
    }
    if (id == 5) {
        // Rose_AK_MFlash_CoreMuzzle_MI. p0.x Radius.
        float2 core = psample(0, float2(V, U)).rg;
        float rad_t = saturate(1 - distance(float2(U, V), float2(.45, .5)) / max(params[0].x, .05));
        float rad_fall = saturate(3 - 3 / exp(rad_t * rad_t * 1.4427));
        float lut_in = saturate(1 + core.r * (rad_fall * .25 - 1));
        return translucent(lut(lut_in), 2.6, core.g * pa);
    }
    if (id == 6) {
        // Rose_AK_MFlash_HorizontalLineFlash_MI. p0.x Mask Amount.
        float t0 = psample(0, float2(V, U)).r;
        float t1 = psample(1, float2(V, U)).r;
        float lut_in = saturate(2 * pow(max(1 - V, 1e-5), params[0].x) * lerp(t0, t1, .7));
        return translucent(lut(lut_in), 1, t1);
    }
    if (id == 7) {
        // Rose_AK_MFlash_HorizontalLineCover_MI.
        float4 flare = psample(0, float2(U, V));
        return translucent(lut(flare.r), 1.6, flare.a * pa);
    }
    if (id == 8) {
        // Rose_AK_MFlash_MuzzleTr_MI.
        float w = psample(0, float2(V, U * .5 - clock)).r;
        float taper = pow(saturate(1 - U), 1.5);
        float m = saturate(w * taper * max(dyn.y, 0));
        return translucent(lut(w * w), 1.3, m * pa);
    }
    if (id == 9) {
        // Rose_AK_MFlash_Petals_MI. p0 (Texture Contrast, SubUV cell).
        float cell = params[0].y;
        float col = fmod(cell, 2);
        float row = floor(cell / 2);
        float2 petal = psample(0, float2(U * .5 + col * .5, .5 + .5 * V - .5 * row)).rg;
        return translucent(lut(saturate(petal.r * params[0].x)), 1, petal.g);
    }
    if (id == 10 || id == 11) {
        // Rose_AK_*_WispCircle_MAT and Rose_AK_MFlash_Wisp_MAT. p0 (Flowmap, Radius).
        float2 flow = psample(0, float2(U, 1 - V)).rg;
        float f = saturate(dyn.x * params[0].x);
        float fu = U + (flow.r - U) * f;
        float fv = V + (flow.g - V) * f;
        float a;
        if (id == 10) {
            float tr = psample(1, float2(fu, 1 - fv)).r;
            float cmask = saturate(1 - distance(float2(U, V), float2(.5, .5)) / params[0].y);
            a = cmask * tr * saturate(1 - dyn.y * .8) * pa;
        } else {
            float wm = psample(1, float2(fu, 1 - fv)).r;
            float sm = psample(2, float2(U, 1 - V)).r;
            float pm = psample(3, float2(fu, 1 - fv)).r;
            a = wm * sm * saturate(pm * 2.5) * saturate(1 - dyn.y * .7) * pa;
        }
        return translucent(pc.x * float3(.05, .35, .25), 1, a);
    }
    if (id == 12) {
        // Glow fallback. p0.x: 0 LUT glow, 1 Reload_Debris (LUT times particle RGB), 2 BasePistolGlow.
        float g = psample(0, float2(U, V)).g;
        float a = g * pa;
        if (params[0].x > 1.5) {
            return translucent(pc.x * float3(.1, .8, .5), 1, a);
        }
        if (params[0].x > .5) {
            return translucent(lut(g) * pc, 1.4, a);
        }
        return translucent(lut(g), max(pc.x, .4) * 1.4, a);
    }
    if (id == 13) {
        // Rose_AK_Insp_GunBody_MI. tracks.x _AppearWithFoam, tracks.y Wave_Dir time.
        // p0 (cos, sin of Wave_Rotation, Tex_distortion, Layer_distortion), p1 Distortion,
        // p2 Wave, p3 Layer tiling panners, p4 (Foam_backward_Area, Foam_Forward_Area,
        // Foam_Main_Trans, Foam_Fresnel_Pow), p5 (Foam_Fresnel_Scale, Foam_Detail_Trans,
        // Foam_Detail_Area, MagicColor_Backward), p6 (MagicColor_Forward, Foam_Contrast_Max,
        // Foam_Mask_Midtones, Foam_Mask_Opacity), p7 (Foam_Custom_Contrast, Foam_Softness,
        // Wave_Opacity_Softness, Opacity), p8 preshader (28.y, 27.z, 28.w, 28.z), p9 (29.x, 11.w,
        // 12.y), p10 preshader 14.xyzw. Textures: Wave, Masks, Water_Custom_Tex.
        float appear = tracks.x;
        float t = tracks.y;
        float du = U - .5;
        float dv = V - .5;
        float ru = du * params[0].x - dv * params[0].y + .5;
        float rv = du * params[0].y + dv * params[0].x + .5;
        float2 d = psample(0, float2(ru * params[1].x + t * params[1].z, rv * params[1].y + t * params[1].w)).rg;
        float2 smoke = float2(ru * params[2].x + d.r * params[0].z + t * params[2].z,
                              rv * params[2].y + d.g * params[0].z + t * params[2].w);
        float4 masks = psample(1, smoke);
        float wave2_b = psample(0, smoke).b;
        float noise_raw = psample(2, float2(U, V)).r;
        float lay_r = psample(2, float2(ru * params[3].x + d.r * params[0].w + t * params[3].z,
                                        rv * params[3].y + d.g * params[0].w + t * params[3].w)).r;

        float x = 1 - U;
        float t0_in = saturate((x - abs(appear)) / max(x, 1e-4));
        float t0 = t0_in * t0_in * (3 - 2 * t0_in);
        float base_step = t0 > 0 ? 1 : 0;
        float b2 = frac(appear + x) * 2;
        float f2 = frac(b2);
        float second = b2 > 1 ? 1 : 0;
        float cut = abs((appear + .5) * 2);
        float fwd_s = smooth_texture_edge(cut, 1, (1 - second) * (1 - f2));
        float bwd_s = smooth_texture_edge(cut, 1, second * f2);
        float fwd_p = pow(fwd_s, 1 / max(params[4].x, 1e-4));
        float bwd_p = pow(bwd_s, 1 / max(params[4].y, 1e-4));
        float i29 = saturate(base_step + fwd_p + bwd_p);
        float i30 = saturate((fwd_p + bwd_p) * params[4].z);
        float fres = saturate(pow(max(1 - facing(i), 1e-5), params[4].w) / max(params[5].x, .1));
        float i31 = fres * fres * (3 - 2 * fres);
        float i32 = params[5].y * pow(max(1 - t0, 1e-5), 1 / max(params[5].z, .1));
        float i26 = pow(max(fwd_s, 1e-5), 1 / max(params[5].w, 1e-4))
                  + pow(max(bwd_s, 1e-5), 1 / max(params[6].x, 1e-4));

        float dissolve = params[8].x == params[8].y ? (wave2_b > params[8].x ? 1 : 0)
                                                    : smooth_edges(params[8].x, params[8].y, wave2_b);
        float mask_c = params[8].z == params[8].w ? (wave2_b > params[8].z ? 1 : 0)
                                                  : smooth_edges(params[8].z, params[8].w, wave2_b);
        float ps92 = dissolve + (mask_c - dissolve) * params[9].x;
        float vt = saturate((x - params[9].y) / max(x, 1e-4));
        float vfade = pow(max(1 - vt * vt * (3 - 2 * vt), 0), params[9].z);
        float vdot = U * params[10].x + V * params[10].y + (1 - V) * params[10].z;
        float vertex_m = (1 - vdot) * vfade * params[10].w;

        float s102 = smooth_texture_edge(masks.r, params[6].y, ps92 * (i31 + i30 + masks.b * i32));
        float s121 = smooth_edges(0, params[7].x,
                                  noise_raw * pow(max(wave2_b, 1e-5), params[6].z) * params[6].w);
        float v123 = (s121 + s102) * i29;
        float v130 = smooth_edges(0, params[7].y, v123);
        float v148 = smooth_texture_edge(masks.r, params[7].z, i29);
        float a = saturate(v148 * ps92 * vertex_m * params[7].w);
        float lut_in = v130 * .5 + v123 * .25 + i26 * .125 + lay_r * .0625 + a * .0625;
        return translucent(lut(lut_in), 1, a);
    }
    return 0;
}

float4 ps_main(Pixel i) : SV_Target {
    float trail_alpha = mode.y > 3.5 ? i.color.a : 1.0;
    if (program.x > .5) {
        float4 color = run_program(i);
        return float4(color.rgb * color_multiplier.rgb, color.a) * trail_alpha;
    }
    float2 uv = i.uv;
    float2 ddx_uv = ddx_coarse(i.uv);
    float2 ddy_uv = ddy_coarse(i.uv);
    if (distort_info.x > 0) {
        float2 duv = (uv - .5) * distort.xy + .5 + distort.zw * mode.x;
        float2 sample_d = distortMap.Sample(wrap, duv).rg;
        if (distort_info.y > .5) {
            sample_d = linear_from_srgb(float3(sample_d, 0)).rg;
        }
        uv += (sample_d - .5) * distort_info.x;
    }
    float a = 1;
    float post = 1; // masks applied to the final alpha only, after the LUT read
    int count = (int)mode.z;
    float vertex_a = mode.y > 3.5 ? 1.0 : lerp(1.0, i.color.a, color_extra.w);
    if (blades.y > 0) {
        // Blender Texture Coordinate.Generated centered at (0.5, 0.5, 0.5): fades to zero at both
        // the center bottom and the outer rim of the turbine dish.
        float3 d = i.gen - .5;
        float angle = atan2(d.y, d.x);
        float falloff = saturate((blades.y - length(d)) / max(blades.y - blades.x, 1e-4));
        a = falloff * (radial_shape.z + blades.w * sin(angle * blades.z));
    } else if (turbine_a.w > .5) {
        // DStone_IdleTurbine_MAT: UV1 radial blade/rim equation with mesh vertex color alpha.
        float u = i.uv1.x;
        float v = i.uv1.y;
        float b_in = max(1.0 - v, 0.0);
        float b_pow = b_in > 0.0 ? pow(b_in, turbine_a.x) : 0.0;
        float blade = saturate((b_pow + turbine_a.y) * turbine_a.z);
        float add_t = u > 0.0 ? saturate(pow(u, turbine_b.x) * turbine_b.y) : 0.0;
        float grad = u > 0.0 ? pow(u, turbine_b.z) * turbine_b.w : 0.0;
        float sub_t = u > 0.0 ? saturate(pow(u, turbine_c.x) * turbine_c.y) : 0.0;
        float core = blade + add_t;
        if (turbine_c.w > .5) {
            core *= core;
        } else {
            core *= tint.a;
        }
        float inner = u > 0.0 ? saturate(core * grad) : 0.0;
        a = (inner + turbine_c.z - sub_t) * vertex_a;
    } else if (radial.x > 0) {
        // DStone_IdleRune_FakeLight_MAT: Fresnel ring + RadialGradientExponential + polar fire.
        float3 n = normalize(i.n);
        float3 v = normalize(-i.p);
        float facing = 1.0 - max(dot(n, v), 0.0);
        float schlick = facing <= 0.0 ? 0.04 : 0.96 * pow(facing, 5.0) + 0.04;
        float fresnel_in = radial_shape.x * schlick;
        float fresnel = fresnel_in <= 0.0 ? 0.0 : min(pow(fresnel_in, radial_shape.y), 1.0) * vertex_a;
        float dist = length(uv - .5);
        float rad = radial_gradient(dist, radial.x, radial.y);
        float fire = 1.0;
        if (count > 0) {
            float noise = radial_gradient(dist, radial.z, radial.w);
            fire = saturate(noise * mask(0, polar_uv(uv), ddx_uv, ddy_uv, true));
        }
        a = saturate((fresnel + rad + fire) * vertex_a);
    } else {
        for (int k = 0; k < 3; ++k) {
            if (k < count && k + 1 != (int)ramp_control.x) {
                float2 luv = uv;
                if (k == 0 && (wave_x.z != 0 || wave_y.z != 0)) {
                    float wx = wave_x.z != 0
                        ? sin((uv.y / max(wave_x.x, 1e-4) + mode.x * wave_x.y) * 6.28318531) * wave_x.z : 0;
                    float wy = wave_y.z != 0
                        ? sin((uv.x / max(wave_y.x, 1e-4) + mode.x * wave_y.y) * 6.28318531) * wave_y.z : 0;
                    luv += float2(wx, wy);
                }
                bool is_polar = layer_polar[k] > .5;
                if (is_polar) {
                    luv = polar_uv(luv);
                }
                float m = mask(k, luv, ddx_uv, ddy_uv, is_polar);
                if (post_mask[k] > .5) {
                    post *= m;
                } else {
                    a = layer_op[k] > .5 ? a * m : a + m;
                }
            }
        }
    }
    if (shape.x > 0) {
        float3 v = normalize(-i.p);
        float ndv = layer_polar.w > .5 ? max(dot(normalize(i.n), v), 0.0) : abs(dot(normalize(i.n), v));
        float facing = 1.0 - ndv;
        if (layer_polar.w > .5) {
            float schlick = facing <= 0.0 ? 0.04 : 0.96 * pow(facing, 5.0) + 0.04;
            float f_in = shape.x * schlick;
            a *= f_in <= 0.0 ? 0.0 : pow(f_in, shape.y);
        } else {
            a *= shape.x * pow(facing, shape.y);
        }
    }
    if (ramp_range.w > 0) {
        a *= saturate(i.uv.x * (1 - i.uv.x) * ramp_range.w);
    }
    if (shape.z > 0) {
        // Riot's LinearGradient: pow(max(0, uv.y * GradientMult), GradientPower). The meshes' V
        // runs from 1 at the narrow base to 0 at the open end.
        a *= pow(max(0, uv.y * shape.z), shape.w);
    }
    a = saturate(a - dissolve.x);
    // Riot's opacity: fire * gradient * ParticleColor.a * VertexColor.a, saturated. Radial and
    // turbine modes already fold VertexColor.a (and non-square turbine's tint.a) into `a`.
    float raw = a;
    float outer_vc = (radial.x > 0 || turbine_a.w > .5) ? 1.0 : vertex_a;
    float outer_alpha = (turbine_a.w > .5 && turbine_c.w <= .5) ? 1.0 : tint.a;
    float raw_op = raw * outer_alpha * outer_vc * trail_alpha;
    if (style.w > 0) {
        float radius = 2 * length(uv - .5);
        float dot_mask = 1 - smoothstep(.18, .26, radius) + .35 * pow(saturate(1 - radius), 6);
        raw_op *= dot_mask * i.color.a;
    }
    float opacity = saturate(raw_op);
    float3 c = tint.rgb;
    if (ramp_range.z != 0) {
        float weight = i.color_weight;
        if (ramp_range.z < 0) {
            float u = 1 - layer_uv(uv, 0).x;
            weight = u > 0 ? pow(u, -ramp_range.z) : 0;
        }
        c = max(0, lerp(emission.rgb, c, weight));
    }
    if (mode.w > .5 && mode.w < 1.5) {
        // The LUT is sampled at the unpowered opacity and can be desaturated (VALORANT's Saturation
        // and Saturation Multiplier on DStone_v3_IdleRune_Godrays_MAT).
        float brightness = opacity;
        if (ramp_control.y > .5) brightness = uv.y;
        if (ramp_control.x > .5) {
            brightness = mask((int)ramp_control.x - 1, uv, ddx_uv, ddy_uv, false);
            if (ramp_control.w > .5) {
                brightness = frac(brightness + ramp_control.z);
            }
        }
        float ramp_u = saturate(lerp(ramp_range.x, ramp_range.y, pow(brightness, color_info.x)));
        float3 ramp_color = ramp.Sample(clamped, float2(ramp_u, .5)).rgb;
        if (color_extra.z > .5) {
            // The ramp images keep a dark but nonzero left edge. Subtract it so the transparent
            // tail adds no color and the LUT floor is zero.
            ramp_color = max(ramp_color - ramp.Sample(clamped, float2(0, .5)).rgb, 0);
        }
        float luma = dot(ramp_color, float3(.3, .59, .11));
        c *= lerp(ramp_color, luma.xxx, color_extra.x) * color_extra.y;
    } else if (mode.w > 1.5) {
        float u = camera.x * color_info.y + color_info.z;
        float v = clamp(raw_op * color_info.w, -.99, .99);
        c *= ramp.Sample(wrap, float2(u, v)).rgb * (1 + camera.w * raw_op);
        if (color_info.x != 1.0) {
            c = pow(max(c, 0.0), color_info.x);
        }
        if (color_extra.x != 0.0 || color_extra.y != 1.0) {
            float luma = dot(c, float3(.3, .59, .11));
            c = lerp(c, luma.xxx, color_extra.x) * color_extra.y;
        }
    }
    if (emission.w > .5) {
        // The muzzle atlas alpha is a silhouette; its RGB carries the shaded flame interior.
        float detail = linear_from_srgb(layer0.Sample(clamped, layer_uv(uv, 0)).ggg).x;
        c = lerp(emission.rgb, c, detail);
    }
    c *= lerp(float3(1, 1, 1), i.color.rgb, post_mask.w);
    // Riot's DStone_IdleBeam_MAT: alpha = saturate(mask * op) with the LUT already read at op.
    opacity = saturate(raw_op * post);
    // BLEND_TranslucentGreyTransmittance: emissive * opacity + background * (1 - opacity). The
    // HDR layer keeps the premultiplied emission; ps_composite tone maps it after the bloom.
    return float4(c * opacity * color_multiplier.rgb, style.x > .5 ? 0 : opacity);
}

// ---- post: bloom and tone mapping of the effect layer ----
cbuffer Post : register(b1) {
    float4 post_a;  // texel size xy of the source, highlight threshold z, bloom strength w
    float4 post_b;  // soft knee x, bloom size y, bg_is_srgb z
};

struct Screen {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
};

Screen vs_screen(uint id : SV_VertexID) {
    Screen o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.clip = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

// Highlights above the threshold, with a soft knee (Blender's Glare Bloom: Threshold, Smoothness).
float4 ps_threshold(Screen i) : SV_Target {
    float3 c = layer0.Sample(clamped, i.uv).rgb;
    float peak = max(max(c.r, c.g), c.b);
    float knee = max(post_b.x, 1e-4);
    float soft = clamp(peak - post_a.z + knee, 0, 2 * knee);
    soft = soft * soft / (4 * knee);
    float contribution = max(soft, peak - post_a.z) / max(peak, 1e-4);
    return float4(c * contribution, 1);
}

float4 ps_down(Screen i) : SV_Target {
    float2 t = post_a.xy;
    float3 c = layer0.Sample(clamped, i.uv).rgb * 4;
    c += layer0.Sample(clamped, i.uv + float2(-t.x, -t.y)).rgb;
    c += layer0.Sample(clamped, i.uv + float2(t.x, -t.y)).rgb;
    c += layer0.Sample(clamped, i.uv + float2(-t.x, t.y)).rgb;
    c += layer0.Sample(clamped, i.uv + float2(t.x, t.y)).rgb;
    return float4(c / 8, 1);
}

float4 ps_up(Screen i) : SV_Target {
    float2 t = post_a.xy;
    float3 c = 0;
    c += layer0.Sample(clamped, i.uv + float2(-2 * t.x, 0)).rgb;
    c += layer0.Sample(clamped, i.uv + float2(2 * t.x, 0)).rgb;
    c += layer0.Sample(clamped, i.uv + float2(0, -2 * t.y)).rgb;
    c += layer0.Sample(clamped, i.uv + float2(0, 2 * t.y)).rgb;
    c += 2 * layer0.Sample(clamped, i.uv + float2(-t.x, -t.y)).rgb;
    c += 2 * layer0.Sample(clamped, i.uv + float2(t.x, -t.y)).rgb;
    c += 2 * layer0.Sample(clamped, i.uv + float2(-t.x, t.y)).rgb;
    c += 2 * layer0.Sample(clamped, i.uv + float2(t.x, t.y)).rgb;
    return float4(c / 12, saturate(post_b.y));
}

// AgX base contrast (Blender 5.3 AgX Base Rec.1886 view transform): fitted in linear sRGB
// against Blender's AgX_Base_sRGB.cube so saturated blues stay cyan-blue rather than shifting violet.
float3 agx_contrast(float3 x) {
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return saturate(37.339778 * x4 * x2 - 104.343354 * x4 * x + 102.369286 * x4
        - 41.705934 * x2 * x + 7.627430 * x2 - 0.261372 * x);
}

float3 agx(float3 c) {
    const float3x3 inset = float3x3(0.7287598, 0.1968213, 0.0744189,
                                    0.0986426, 0.8045093, 0.0968481,
                                    0.0749561, 0.1223291, 0.8027148);
    const float3x3 outset = float3x3(1.3639478, -0.1979224, -0.1660254,
                                     -0.1617480, 1.1494360, 0.0123120,
                                     -0.1596509, -0.1177905, 1.2774414);
    float3 v = mul(inset, max(c, 0));
    v = log2(max(v, 1e-10));
    v = saturate((v + 12.47393) / 16.5);
    v = agx_contrast(v);
    return pow(saturate(mul(outset, v)), 2.4);
}

Texture2D bloomMap : register(t1);
Texture2D bgMap : register(t2);

float4 ps_composite(Screen i) : SV_Target {
    float4 base = layer0.Sample(clamped, i.uv);
    float3 glow = bloomMap.Sample(clamped, i.uv).rgb;
    float3 bg_sample = bgMap.Sample(clamped, i.uv).rgb;
    float3 bg_lin = post_b.z > .5 ? bg_sample : linear_from_srgb(bg_sample);
    float3 hdr = base.rgb + glow * post_a.w;
    float3 attenuated = bg_lin * (1 - saturate(base.a));
    // Low-radiance tails (godrays, bloom halo) blend linearly so they never lift dark pixels;
    // bright HDR cores smoothly hand over to AgX on the full sum so highlights never clip flat.
    float k = saturate(max(hdr.r, max(hdr.g, hdr.b)));
    float3 out_lin = lerp(attenuated + agx(hdr), agx(attenuated + hdr), k);
    return float4(srgb(out_lin), 1);
}
