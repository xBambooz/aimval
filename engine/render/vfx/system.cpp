#include "system.hpp"

#include <d3d11.h>
#include "../shader_bytecode.hpp"
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace av::vfx {
namespace {

using Microsoft::WRL::ComPtr;

struct Vertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    glm::vec2 uv1;
    glm::vec4 color{1};
};

struct Constants {
    glm::mat4 world;
    glm::mat4 projection;
    glm::vec4 tint;
    glm::vec4 mode;
    glm::vec4 shape;
    glm::vec4 extent;
    glm::vec4 axis;
    glm::vec4 color_info;
    glm::vec4 color_extra;
    glm::vec4 camera;
    std::array<glm::vec4, 3> layer_a;
    std::array<glm::vec4, 3> layer_b;
    glm::vec4 layer_op;
    glm::vec4 layer_flags;
    glm::vec4 layer_srgb;
    glm::vec4 layer_polar;
    glm::vec4 radial;
    glm::vec4 radial_shape;
    glm::vec4 layer_clamp;
    glm::vec4 blades;
    glm::vec4 turbine_a;
    glm::vec4 turbine_b;
    glm::vec4 turbine_c;
    glm::vec4 layer_bias;
    glm::vec4 wave_x;
    glm::vec4 wave_y;
    glm::vec4 distort;
    glm::vec4 distort_info;
    glm::vec4 bounds_min;
    glm::vec4 bounds_span;
    glm::vec4 emission;
    glm::vec4 dissolve{0};
    glm::vec4 style;
    glm::vec4 mote_offset;
    glm::vec4 ramp_control;
    glm::vec4 post_mask; // xyz: 1 multiplies that layer into alpha after the LUT; w: vertex RGB
    glm::vec4 layer_channel; // per-layer texture channel selector (0 r, 1 g, 2 b, 3 a)
    glm::vec4 ramp_range;    // x LUT_Min, y LUT_Max, z +vertex V or -inverse layer U power, w U edge gain
    // Material programs (vfx.hlsl run_program).
    glm::vec4 program;       // x id, y clock seconds, z normalized age, w LUT nearest
    glm::vec4 particle;      // x particle alpha (unclamped), yzw particle rgb
    glm::vec4 dynamic;       // Cascade ParameterDynamic 0..3
    glm::vec4 tracks;        // FXC timeline tracks 0..3
    glm::vec4 lut_map;       // LUT_Min, LUT_Max, u scale, u bias
    glm::vec4 sprite_geo;    // x rotation (radians), yz pivot, w lock plane
    std::array<glm::vec4, 2> ptex_srgb;
    std::array<glm::vec4, 2> ptex_address;
    std::array<glm::vec4, 12> params;
    glm::vec4 color_multiplier;
};

constexpr int program_textures = 6;

struct PostConstants {
    glm::vec4 a;  // texel size xy, threshold, strength
    glm::vec4 b;  // soft knee, bloom size, bg_is_srgb, 0
};

struct Target {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11Texture2D> resolved;
    unsigned samples{1};
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    unsigned width{};
    unsigned height{};
    DXGI_FORMAT format{DXGI_FORMAT_UNKNOWN};
};

constexpr int bloom_levels = 5;

void require(HRESULT status, const char* action);

Target make_target(ID3D11Device* device, unsigned width, unsigned height,
                   DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT, bool with_rtv = true, unsigned samples = 1)
{
    Target target;
    target.width = (std::max)(width, 1u);
    target.height = (std::max)(height, 1u);
    target.format = format;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = target.width;
    desc.Height = target.height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.SampleDesc.Count = samples;
    target.samples = samples;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (with_rtv ? D3D11_BIND_RENDER_TARGET : 0);
    require(device->CreateTexture2D(&desc, nullptr, &target.texture), "Create VFX target");
    if (with_rtv) {
        require(device->CreateRenderTargetView(target.texture.Get(), nullptr, &target.rtv),
                "Create VFX target view");
    }
    if (samples > 1) {
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        require(device->CreateTexture2D(&desc, nullptr, &target.resolved), "Create VFX resolve");
    }
    require(device->CreateShaderResourceView(target.resolved ? target.resolved.Get() : target.texture.Get(), nullptr, &target.srv),
            "Create VFX sampler view");
    return target;
}

bool is_srgb_format(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

struct Mesh {
    ComPtr<ID3D11Buffer> vertices;
    ComPtr<ID3D11Buffer> indices;
    unsigned count{};
    glm::vec3 bounds_min{0};
    glm::vec3 bounds_span{1};
};

void require(HRESULT status, const char* action)
{
    if (FAILED(status)) {
        throw std::runtime_error(std::string(action) + " (" + std::to_string(status) + ")");
    }
}

ShaderBlob compile(const char* entry, const char* profile)
{
    static ShaderBytecode bytecode = ShaderBytecode::from_library("vfx");
    return bytecode.get(entry, profile);
}

ComPtr<ID3D11Buffer> buffer(ID3D11Device* device, unsigned bytes, unsigned binding,
                             const void* contents)
{
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = bytes;
    desc.BindFlags = binding;
    desc.Usage = contents ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA initial{contents, 0, 0};
    ComPtr<ID3D11Buffer> result;
    require(device->CreateBuffer(&desc, contents ? &initial : nullptr, &result),
            "Create VFX buffer");
    return result;
}

Mesh upload(ID3D11Device* device, const std::vector<Vertex>& vertices,
            const std::vector<std::uint16_t>& indices, glm::vec3 bounds_min = {0, 0, 0},
            glm::vec3 bounds_span = {1, 1, 1})
{
    Mesh mesh;
    mesh.vertices = buffer(device, static_cast<unsigned>(vertices.size() * sizeof(Vertex)),
                           D3D11_BIND_VERTEX_BUFFER, vertices.data());
    mesh.indices = buffer(device, static_cast<unsigned>(indices.size() * sizeof(std::uint16_t)),
                          D3D11_BIND_INDEX_BUFFER, indices.data());
    mesh.count = static_cast<unsigned>(indices.size());
    mesh.bounds_min = bounds_min;
    mesh.bounds_span = bounds_span;
    return mesh;
}

constexpr int beam_segments = 32;

Mesh quad(ID3D11Device* device)
{
    return upload(device,
        {{{0, 0, 0}, {0, 0, 1}, {0, 0}, {0, 0}, {1, 1, 1, 1}},
         {{0, 0, 0}, {0, 0, 1}, {1, 0}, {1, 0}, {1, 1, 1, 1}},
         {{0, 0, 0}, {0, 0, 1}, {0, 1}, {0, 1}, {1, 1, 1, 1}},
         {{0, 0, 0}, {0, 0, 1}, {1, 1}, {1, 1}, {1, 1, 1, 1}}},
        {0, 1, 2, 2, 1, 3});
}

std::vector<std::uint16_t> strip_indices(int segments)
{
    std::vector<std::uint16_t> indices;
    for (int i = 0; i < segments; ++i) {
        const auto a = static_cast<std::uint16_t>(i * 2);
        indices.insert(indices.end(), {a, static_cast<std::uint16_t>(a + 1),
                                        static_cast<std::uint16_t>(a + 2),
                                        static_cast<std::uint16_t>(a + 2),
                                        static_cast<std::uint16_t>(a + 1),
                                        static_cast<std::uint16_t>(a + 3)});
    }
    return indices;
}

Mesh strip(ID3D11Device* device)
{
    std::vector<Vertex> vertices;
    for (int i = 0; i <= beam_segments; ++i) {
        const float t = static_cast<float>(i) / beam_segments;
        vertices.push_back({{0, 0, 0}, {0, 0, 1}, {t, 0}, {t, 0}, {1, 1, 1, 1}});
        vertices.push_back({{0, 0, 0}, {0, 0, 1}, {t, 1}, {t, 1}, {1, 1, 1, 1}});
    }
    return upload(device, vertices, strip_indices(beam_segments));
}

// Muzzle effects ride the animated Muzzle bone so they follow fire recoil, ADS and handedness.
// descriptor.cpp resolves the Muzzle to MuzzlePoint fallback.

glm::vec3 axis_vector(std::string_view axis)
{
    return axis == "x" ? glm::vec3{1, 0, 0} : axis == "y" ? glm::vec3{0, 1, 0}
         : axis == "z" ? glm::vec3{0, 0, 1} : glm::vec3{0};
}

float curve_at(const std::vector<glm::vec2>& points, float t, float min_span = 1e-6f)
{
    if (points.empty()) {
        return 0.f;
    }
    if (t <= points.front().x) {
        return points.front().y;
    }
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (t <= points[i].x) {
            const float span = points[i].x - points[i - 1].x;
            const float mix = span > min_span ? (t - points[i - 1].x) / span : 0.f;
            return glm::mix(points[i - 1].y, points[i].y, mix);
        }
    }
    return points.back().y;
}

float smooth_window(float edge0, float edge1, float x)
{
    if (edge1 <= edge0) {
        return 1.f;
    }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// [t, x, y, z] keys: linear between keys, held past the ends.
glm::vec3 curve3_at(const std::vector<glm::vec4>& points, float t, glm::vec3 fallback,
                   float min_span = 1e-6f)
{
    if (points.empty()) return fallback;
    if (t <= points.front().x) return glm::vec3{points.front().y, points.front().z, points.front().w};
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (t <= points[i].x) {
            const float span = points[i].x - points[i - 1].x;
            const float mix = span > min_span ? (t - points[i - 1].x) / span : 0.f;
            const glm::vec4 value = glm::mix(points[i - 1], points[i], mix);
            return {value.y, value.z, value.w};
        }
    }
    return {points.back().y, points.back().z, points.back().w};
}

// Program track values by seconds since the event (the particle clock plus its delay).
float program_track(const Effect& effect, std::size_t track, float seconds)
{
    const auto& points = effect.program.tracks[track];
    return points.empty() ? 0.f : curve_at(points, seconds + effect.delay);
}

glm::vec3 program_size(const Effect& effect, float age, float seconds)
{
    glm::vec3 size = curve3_at(effect.program.size, age, glm::vec3{1});
    if (effect.program.scale_track >= 0 && effect.program.scale_track < 4) {
        size *= program_track(effect, static_cast<std::size_t>(effect.program.scale_track), seconds);
    }
    return size;
}

bool timed_active(const Effect& effect, float seconds)
{
    if (seconds < 0) {
        return false;
    }
    return seconds >= effect.delay && seconds <= effect.delay + effect.lifetime;
}

// The remaining fraction of a one-shot effect after its delay, shaped by the optional fade
// windows from the cooked FXC timeline.
float timed_life(const Effect& effect, float seconds)
{
    const float local = seconds - effect.delay;
    const float age = local / (std::max)(effect.lifetime, 1e-4f);
    float life = effect.fade_with_life ? 1.f - age : 1.f;
    if (!effect.alpha_curve.empty()) life = curve_at(effect.alpha_curve, age);
    if (effect.fade_in.y > effect.fade_in.x) {
        life *= smooth_window(effect.fade_in.x, effect.fade_in.y, local);
    }
    if (effect.fade_out.y > effect.fade_out.x) {
        life *= 1.f - smooth_window(effect.fade_out.x, effect.fade_out.y, local);
    }
    return std::clamp(life, 0.f, 1.f);
}

struct Playback {
    bool active{true};
    float life{1};
    float age{};
    float seconds{}; // since the effect's delay, the particle motion clock
    double loop_cycle{};
    float event_seconds{-1.f};
};

float particle_age(const Effect& effect, const Playback& state)
{
    return effect.lifetime > 0.f ? std::clamp(state.seconds / effect.lifetime, 0.f, 1.f) : 0.f;
}

Playback playback(const Effect& effect, const Frame& frame, float idle_start)
{
    if ((effect.hip_only && frame.ads >= 0.5f) ||
        (effect.ads_only && frame.ads < 0.5f)) {
        return {false};
    }
    if (effect.on_ads) return {frame.ads > 0, frame.ads, 1 - frame.ads};
    float elapsed;
    if (effect.on_idle) {
        // A looping Cascade emitter respawns its particle every period; the baked particle keeps
        // its birth as the delay inside that period.
        float clock = frame.seconds;
        if (idle_start > 0 && frame.equip_seconds >= 0) {
            clock = frame.equip_seconds - idle_start;
            if (clock < 0) return {false};
        }
        if (effect.program.loop <= 0) return {};
        clock = (std::max)(clock, 0.f);
        elapsed = std::fmod(clock, effect.program.loop);
        return {timed_active(effect, elapsed), timed_life(effect, elapsed),
                std::clamp((elapsed - effect.delay) / (std::max)(effect.lifetime, 1e-4f), 0.f, 1.f),
                (std::max)(elapsed - effect.delay, 0.f),
                std::floor(static_cast<double>(clock) / effect.program.loop)};
    }
    if (effect.on_fire || effect.on_heavy_fire) {
        if ((effect.primary_only && frame.fire_heavy) ||
            (!effect.on_fire && !frame.fire_heavy)) return {false};
        if (effect.light_index && (frame.fire_heavy || *effect.light_index != frame.melee_combo)) {
            return {false};
        }
        elapsed = frame.fire_seconds;
    } else if (effect.on_equip) {
        elapsed = frame.equip_seconds;
    } else if (effect.on_reload) {
        elapsed = frame.reload_seconds;
    } else if (effect.on_inspect) {
        elapsed = frame.inspect_seconds;
    } else {
        return {};
    }
    return {timed_active(effect, elapsed), timed_life(effect, elapsed),
            std::clamp((elapsed - effect.delay) / (std::max)(effect.lifetime, 1e-4f), 0.f, 1.f),
            (std::max)(elapsed - effect.delay, 0.f), 0, elapsed};
}

bool is_muzzle_effect(const Effect& effect)
{
    return !effect.arms && (effect.bone == "Muzzle" || effect.bone == "MuzzlePoint");
}

struct ParentVelocityHistory {
    float time{};
    float event_time{-1.f};
    glm::vec3 origin{0};
    glm::vec3 velocity{0};
    bool initialized{};
    bool active{};
    bool mirrored{};

    glm::vec3 sample(const Effect& effect, const Playback& state, float seconds, const glm::mat4& anchor)
    {
        const glm::mat3 basis{anchor};
        const glm::vec3 position{anchor[3]};
        const float determinant = glm::determinant(basis);
        if (!std::isfinite(seconds) || !std::isfinite(state.event_seconds) ||
            !std::isfinite(glm::dot(position, position)) ||
            !std::isfinite(determinant) || determinant == 0.f) {
            *this = {};
            return velocity;
        }

        const bool mirror = determinant < 0.f;
        const float dt = seconds - time;
        const glm::vec3 delta = position - origin;
        // Match the trail's one-meter cutoff for viewmodel jumps. Gaps over a quarter second
        // are also too coarse to estimate a birth velocity.
        const bool adjacent = initialized && dt >= 0.f && dt <= .25f &&
            mirror == mirrored && glm::dot(delta, delta) <= 1.f;
        if (adjacent && dt == 0.f && active == state.active && event_time == state.event_seconds) {
            return velocity; // placements() and draw() can both visit the same frame.
        }

        constexpr float clock_slop = .001f;
        const float event_dt = state.event_seconds - event_time;
        const bool continuous = dt > 0.f && event_time >= 0.f && event_dt >= 0.f &&
            event_dt <= dt + clock_slop;
        if (!(adjacent && continuous && active && state.active)) {
            velocity = glm::vec3{0};
            const bool new_event = state.event_seconds <= dt + clock_slop;
            const bool crossed_delay = continuous && !active && state.seconds <= dt + clock_slop;
            if (adjacent && dt > 0.f && state.active && (new_event || crossed_delay)) {
                // The anchor basis already includes the conversion from local centimeters.
                const glm::vec3 local = glm::inverse(basis) * (delta / dt);
                const glm::vec3 inherited = glm::vec3{local.x, -local.y, local.z} *
                    effect.inherit_velocity_scale;
                if (std::isfinite(glm::dot(inherited, inherited))) velocity = inherited;
            }
        }
        time = seconds;
        event_time = state.event_seconds;
        origin = position;
        active = state.active;
        mirrored = mirror;
        initialized = true;
        return velocity;
    }
};

glm::mat4 effect_world(const Effect& effect, const Frame& frame, const glm::mat4& mount,
                       const glm::mat4& bone_world, const glm::mat4& socket, const Playback& state,
                       glm::vec3 size_multiplier, glm::vec3 inherited_velocity)
{
    const bool muzzle = is_muzzle_effect(effect);
    const float scale = muzzle ? frame.muzzle_ads_scale : 1.f;
    const float motion_seconds = state.seconds;
    const float age = particle_age(effect, state);
    const auto mesh_turns = curve3_at(effect.mesh_rotation_curve, age, glm::vec3{0}, 0.f);
    glm::mat4 local = local_matrix(effect, motion_seconds, mesh_turns);
    if (scale != 1.f && !effect.matrix) {
        local[3] *= glm::vec4{scale, scale, scale, 1.f};
    }
    if (effect.kind == Kind::mesh && !effect.size_curve.empty()) {
        local = glm::scale(local, size_multiplier);
    }
    if (effect.program.active() && effect.kind == Kind::mesh) {
        // Cascade SizeOverLife and an FXC scale track scale the mesh about its own origin.
        const float program_age = std::clamp(motion_seconds / (std::max)(effect.lifetime, 1e-4f), 0.f, 1.f);
        local = local * glm::scale(glm::mat4{1}, program_size(effect, program_age, motion_seconds));
        const float spin = glm::length(effect.program.spin);
        if (spin > 1e-6f) {
            // MeshRotationRate turns the particle about its own origin, before its start rotation.
            const glm::vec4 origin = local[3];
            local[3] = glm::vec4{0, 0, 0, 1};
            local = glm::rotate(glm::mat4{1}, spin * motion_seconds, effect.program.spin / spin) * local;
            local[3] = origin;
        }
    }
    if (effect.motion.moves()) {
        // Births move in the bone frame they spawned in (Cascade local space emitters).
        const glm::vec3 drift = effect.motion.offset(motion_seconds) * scale;
        local[3] += glm::vec4{drift.x, -drift.y, drift.z, 0};
    }
    const glm::mat4 anchor = mount * bone_world * socket;
    glm::mat4 world = anchor * local;
    if (effect.motion.world_acceleration != glm::vec3{0}) {
        // World axes with a level camera: Unreal X forward, Y right, Z up to view x right, y up,
        // z back, in meters.
        const glm::vec3 fall = effect.motion.world_offset(motion_seconds) * .01f;
        world[3] += glm::vec4{fall.y, fall.z, -fall.x, 0};
    }
    if (muzzle && frame.muzzle_override && effect.beam_target.empty()) {
        const glm::vec3 target = *frame.muzzle_override +
            glm::mat3(mount * bone_world) * (effect.location * scale * .01f);
        if (effect.hip_only || effect.ads_only) {
            world[3] = glm::vec4(target, 1.f);
        } else if (frame.ads > 0.f) {
            const float blend = std::clamp(frame.ads, 0.f, 1.f);
            world[3] = glm::vec4(glm::mix(glm::vec3(world[3]), target, blend), 1.f);
        }
    }
    if (inherited_velocity != glm::vec3{0}) {
        const glm::vec3 drift = inherited_velocity * effect.motion.velocity_time(motion_seconds);
        world[3] += anchor * glm::vec4{drift.x, -drift.y, drift.z, 0.f};
    }
    if (!effect.displacement_curve.empty()) {
        const auto drift = curve3_at(effect.displacement_curve, age, glm::vec3{0}, 0.f);
        world[3] += anchor * glm::vec4{drift.x, -drift.y, drift.z, 0.f};
    }
    if (!effect.world_displacement_curve.empty()) {
        const auto drift = curve3_at(effect.world_displacement_curve, age, glm::vec3{0}, 0.f) * .01f;
        world[3] += glm::vec4{drift.y, drift.z, -drift.x, 0.f};
    }
    const float camera_offset = effect.camera_offset_curve.empty() ? effect.program.camera_offset
        : curve_at(effect.camera_offset_curve, age, 0.f);
    if (camera_offset != 0.f) {
        // Cascade CameraOffset: slide toward the camera at the view origin, in cm.
        const glm::vec3 at{world[3]};
        const float distance = glm::length(at);
        if (distance > 1e-5f) {
            world[3] -= glm::vec4(at / distance * (camera_offset * .01f), 0.f);
        }
    }
    if (effect.mesh_pivot_offset != glm::vec3{0}) {
        world = glm::translate(world, effect.mesh_pivot_offset * glm::vec3{1, -1, 1});
    }
    return world;
}

struct BeamSpan {
    glm::vec3 direction{0};
    float length{};
};

struct BeamClock {
    float start{};
    std::optional<float> last;

    float elapsed(float time, bool active)
    {
        if (!active || !std::isfinite(time)) {
            last.reset();
            return 0.f;
        }
        if (!last || time < *last || time - *last > 60.f) start = time;
        last = time;
        return time - start;
    }
};

BeamSpan beam_span(const Effect& effect, std::span<const std::string> bones,
                   std::span<const glm::mat4> bone_world, const glm::mat4& mount, glm::vec3 origin,
                   float elapsed)
{
    const auto target = resolve_effect_bone(bones, effect.beam_target);
    if (target.index < 0 || static_cast<std::size_t>(target.index) >= bone_world.size()) return {};
    const glm::mat4 world = mount * bone_world[static_cast<std::size_t>(target.index)] * target.socket;
    const auto delta = glm::vec3{world[3]} - origin;
    const float length = glm::length(delta);
    if (!std::isfinite(length) || length <= 1e-6f) return {};
    if (effect.beam_speed == 0.f) return {delta / length, length};
    const float reach = elapsed > 0.f ? effect.beam_speed * .01f * elapsed : 0.f;
    return {delta / length, (std::min)(reach, length)};
}

struct TrailSample {
    glm::vec3 position;
    double time;
};

glm::vec3 trail_position(const TrailSpec& spec, const TrailSample& point, double time)
{
    const double age = time - point.time;
    const auto drift = (glm::dvec3{spec.velocity} + glm::dvec3{spec.acceleration} * (.5 * age)) *
        (.01 * age);
    return point.position + glm::vec3{drift.y, drift.z, -drift.x};
}

struct TrailHistory {
    std::deque<TrailSample> samples;
    std::optional<glm::vec3> expired_position;
    double front_distance{};
    glm::vec3 last_position{0};
    float last_time{};
    float playback_time{};
    double loop_cycle{};
    double birth_phase{};
    bool initialized{};
    bool mirrored{};

    void reset()
    {
        samples.clear();
        expired_position.reset();
        front_distance = 0;
        initialized = false;
        birth_phase = 0;
    }

    void drop_front(const TrailSpec& spec, double previous_time)
    {
        const auto removed = samples.front();
        samples.pop_front();
        if (samples.empty()) {
            expired_position = removed.position;
            return;
        }
        const auto& next = samples.front();
        // Keep the phase already drawn on surviving samples, including the distance from drift.
        const double reference = next.time <= previous_time ? previous_time : last_time;
        front_distance += glm::distance(trail_position(spec, removed, reference),
                                        trail_position(spec, next, reference));
    }

    void append(const TrailSpec& spec, glm::vec3 position, double time, double previous_time)
    {
        if (expired_position) {
            front_distance += glm::distance(position, *expired_position);
            expired_position.reset();
        }
        samples.push_back({position, time});
        if (samples.size() > static_cast<std::size_t>(spec.max_points)) drop_front(spec, previous_time);
    }

    void sample(const TrailSpec& spec, glm::vec3 position, float time, const Playback& playback, bool mirror)
    {
        if (!std::isfinite(time) || !std::isfinite(glm::dot(position, position))) {
            reset();
            return;
        }
        // Viewmodel samples are in meters. A one-meter jump spans more than a viewmodel swing.
        if (initialized && (time < last_time || (spec.rate == 0.f && time - last_time >= spec.lifetime) ||
            playback.seconds < playback_time || playback.loop_cycle != loop_cycle || mirror != mirrored ||
            glm::distance(position, last_position) > 1.f)) {
            reset();
        }
        const auto previous_position = last_position;
        const double previous_time = last_time;
        const double dt = static_cast<double>(time) - previous_time;
        last_time = time;
        last_position = position;
        playback_time = playback.seconds;
        loop_cycle = playback.loop_cycle;
        mirrored = mirror;
        if (!initialized) {
            initialized = true;
            append(spec, position, time, previous_time);
            return;
        }
        if (dt == 0) return;
        while (!samples.empty() && time - samples.front().time >= spec.lifetime) {
            drop_front(spec, previous_time);
        }
        if (spec.rate > 0.f) {
            const double clock = birth_phase + dt * spec.rate;
            const double births = std::floor(clock);
            birth_phase = clock - births;
            // Keep only the newest births that can still fit, even after a long frame.
            const int count = static_cast<int>((std::min)(births, static_cast<double>(spec.max_points)));
            for (int i = count - 1; i >= 0; --i) {
                const double age = (i + birth_phase) / spec.rate;
                if (age >= spec.lifetime) continue;
                const float fraction = static_cast<float>(std::clamp(1.0 - age / dt, 0.0, 1.0));
                append(spec, glm::mix(previous_position, position, fraction), time - age, previous_time);
            }
            return;
        }
        if (samples.empty() || glm::distance(position, samples.back().position) >=
            (std::max)(1e-6f, spec.min_distance * .01f)) {
            append(spec, position, time, previous_time);
        }
    }

    void vertices(const TrailSpec& spec, std::vector<Vertex>& out) const
    {
        out.clear();
        if (samples.empty() || (spec.rate == 0.f && samples.size() < 2)) return;
        const float head_distance = glm::distance(last_position, trail_position(spec, samples.back(), last_time));
        const TrailSample head{last_position, last_time};
        const auto count = samples.size() + (head_distance > 1e-6f ? 1 : 0);
        if (count < 2) return;
        double length = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& point = i < samples.size() ? samples[i] : head;
            const auto position = trail_position(spec, point, last_time);
            if (i > 0) length += glm::distance(position, out.back().position);
            const float age = static_cast<float>((last_time - point.time) / spec.lifetime);
            const float width = spec.width_curve.empty() ? 1.f : curve_at(spec.width_curve, age, 0.f);
            const float alpha = spec.alpha_curve.empty() ? 1.f : curve_at(spec.alpha_curve, age, 0.f);
            out.push_back({position, {}, {}, {width, 0}, {1, 1, 1, alpha}});
            out.push_back({position, {}, {}, {width, 0}, {1, 1, 1, alpha}});
        }
        if (!std::isfinite(length) || length <= 1e-6) {
            out.clear();
            return;
        }
        const double step = spec.tile_distance > 0 ? spec.tile_distance * .01 : length;
        const double phase = spec.tile_distance > 0 ? std::fmod(front_distance, step) / step : 0;
        double distance = 0;
        for (std::size_t first = 0; first < count;) {
            const auto position = out[2 * first].position;
            std::size_t end = first + 1;
            for (; end < count; ++end) {
                const auto delta = out[2 * end].position - position;
                if (glm::dot(delta, delta) > 1e-12f) break;
            }
            const auto incoming = first > 0 ? position - out[2 * (first - 1)].position : glm::vec3{0};
            const auto outgoing = end < count ? out[2 * end].position - position : glm::vec3{0};
            auto tangent = incoming + outgoing;
            if (glm::dot(tangent, tangent) <= 1e-12f) tangent = incoming;
            if (glm::dot(tangent, tangent) <= 1e-12f) tangent = outgoing;
            const auto normal = glm::dot(tangent, tangent) > 1e-12f ? glm::normalize(tangent) : glm::vec3{0, 1, 0};
            for (std::size_t i = first; i < end; ++i) {
                if (i > 0) distance += glm::distance(out[2 * i].position, out[2 * (i - 1)].position);
                const float u = static_cast<float>(distance / step + phase);
                out[2 * i].normal = out[2 * i + 1].normal = normal;
                out[2 * i].uv = {u, 0};
                out[2 * i + 1].uv = {u, 1};
            }
            first = end;
        }
    }
};

}

struct System::Impl {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11SamplerState> clamped;
    ComPtr<ID3D11SamplerState> nearest;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11RasterizerState> cull_back;
    ComPtr<ID3D11RasterizerState> cull_front;
    ComPtr<ID3D11BlendState> translucent;
    ComPtr<ID3D11BlendState> upsample;
    ComPtr<ID3D11BlendState> replace;
    ComPtr<ID3D11DepthStencilState> no_depth;
    ComPtr<ID3D11VertexShader> screen_vs;
    ComPtr<ID3D11PixelShader> threshold_ps;
    ComPtr<ID3D11PixelShader> down_ps;
    ComPtr<ID3D11PixelShader> up_ps;
    ComPtr<ID3D11PixelShader> composite_ps;
    ComPtr<ID3D11Buffer> post_constants;
    ComPtr<ID3D11Device> gpu;
    std::unordered_map<std::string, MaterialEffect> materials;
    // Seeded per session so idle glow pulses never repeat the same pattern.
    std::minstd_rand pulse_random{std::random_device{}()};
    float last_time{};
    float idle_start{};
    float pulse_start{};
    float next_pulse{};
    float rise{}, fall{}, amplitude{}, idle_pulse{}, inspect_triangle{}, equip_glow{};
    Target hdr;
    Target background;
    std::array<Target, bloom_levels> mips;
    ComPtr<ID3D11RenderTargetView> final_view;
    ComPtr<ID3D11DepthStencilView> depth_view;
    D3D11_TEXTURE2D_DESC target_desc{};
    D3D11_VIEWPORT viewport{};
    bool hdr_active{};
    ComPtr<ID3D11DepthStencilState> depth;
    Descriptor descriptor;
    // Views resolved once at construction, owned by the caller's texture cache.
    std::unordered_map<std::string, ID3D11ShaderResourceView*> views;
    std::unordered_map<std::string, Mesh> meshes;
    Mesh sprite;
    Mesh beam;
    Mesh ribbon;
    std::unordered_map<std::size_t, TrailHistory> trails;
    mutable std::unordered_map<std::size_t, BeamClock> beam_clocks;
    mutable std::unordered_map<std::size_t, ParentVelocityHistory> parent_velocities;
    std::vector<Vertex> trail_vertices;

    ParentVelocityHistory* parent_velocity(std::size_t i) const
    {
        if (parent_velocities.empty()) return nullptr;
        const auto it = parent_velocities.find(i);
        return it == parent_velocities.end() ? nullptr : &it->second;
    }

    float beam_elapsed(std::size_t i, const Frame& frame, const Playback& state) const
    {
        const auto& effect = descriptor.effects[i];
        if (effect.beam_target.empty() || effect.beam_speed == 0.f) return 0.f;
        if (effect.on_ads || (effect.on_idle && effect.program.loop <= 0.f)) {
            return beam_clocks[i].elapsed(frame.seconds, state.active);
        }
        if (effect.on_idle || effect.on_fire || effect.on_heavy_fire || effect.on_equip ||
            effect.on_reload || effect.on_inspect) return state.seconds;
        return frame.seconds;
    }
};

System::System(ID3D11Device* device, Descriptor descriptor, const nlohmann::json& table,
               std::span<const std::byte> bytes, TextureLookup textures)
    : impl_(std::make_unique<Impl>())
{
    auto& s = *impl_;
    s.descriptor = std::move(descriptor);
    idle_bones_ = s.descriptor.idle_bones;
    // Older packs can still draw their idle and fire effects before the optic art is imported.
    const auto packed_textures = table.value("textures", std::vector<std::string>{});
    std::erase_if(s.descriptor.effects, [&](const Effect& effect) {
        return effect.on_ads && std::ranges::any_of(effect.layers, [&](const Layer& layer) {
            return std::ranges::find(packed_textures, layer.texture) == packed_textures.end();
        });
    });
    // Dev aid: AIMVAL_VFX_ONLY=name,name keeps only the named effects, to inspect one at a time.
    char* only = nullptr;
    std::size_t only_size = 0;
    if (_dupenv_s(&only, &only_size, "AIMVAL_VFX_ONLY") == 0 && only) {
        std::stringstream names(only);
        std::vector<std::string> keep;
        for (std::string item; std::getline(names, item, ',');) {
            keep.push_back(item);
        }
        std::free(only);
        std::erase_if(s.descriptor.effects, [&](const Effect& effect) {
            return std::ranges::find(keep, effect.name) == keep.end();
        });
    }
    const auto vertex = compile("vs_main", "vs_5_0");
    const auto pixel = compile("ps_main", "ps_5_0");
    require(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr,
                                       &s.vs), "Create VFX vertex shader");
    require(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr,
                                      &s.ps), "Create VFX pixel shader");
    constexpr D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position)},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal)},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv)},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv1)},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color)},
    };
    require(device->CreateInputLayout(elements, 5, vertex->GetBufferPointer(),
                                      vertex->GetBufferSize(), &s.layout), "Create VFX layout");
    s.constants = buffer(device, sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER, nullptr);
    D3D11_SAMPLER_DESC sampling{};
    sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampling.MaxLOD = D3D11_FLOAT32_MAX;
    require(device->CreateSamplerState(&sampling, &s.sampler), "Create VFX sampler");
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    require(device->CreateSamplerState(&sampling, &s.clamped), "Create VFX clamp sampler");
    sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    require(device->CreateSamplerState(&sampling, &s.nearest), "Create VFX nearest sampler");
    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = true;
    rasterizer.MultisampleEnable = true;
    require(device->CreateRasterizerState(&rasterizer, &s.raster), "Create VFX rasterizer");
    // Single sided effect materials cull like Riot does. The glTF meshes wind counter clockwise
    // around their normals, so that is the front face.
    rasterizer.FrontCounterClockwise = TRUE;
    rasterizer.CullMode = D3D11_CULL_BACK;
    require(device->CreateRasterizerState(&rasterizer, &s.cull_back), "Create VFX cull state");
    rasterizer.CullMode = D3D11_CULL_FRONT;
    require(device->CreateRasterizerState(&rasterizer, &s.cull_front), "Create VFX cull state");
    D3D11_BLEND_DESC blending{};
    auto& target = blending.RenderTarget[0];
    target.BlendEnable = true;
    // VALORANT's effect materials are unlit translucent: emissive * opacity + background *
    // (1 - opacity). The shader writes the premultiplied color and the opacity.
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    require(device->CreateBlendState(&blending, &s.translucent), "Create VFX blend state");
    target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.SrcBlendAlpha = D3D11_BLEND_ZERO;
    target.DestBlendAlpha = D3D11_BLEND_ONE;
    require(device->CreateBlendState(&blending, &s.upsample), "Create VFX bloom blend state");
    target.BlendEnable = false;
    require(device->CreateBlendState(&blending, &s.replace), "Create VFX copy blend state");
    D3D11_DEPTH_STENCIL_DESC flat{};
    require(device->CreateDepthStencilState(&flat, &s.no_depth), "Create VFX flat depth state");
    s.gpu = device;
    const auto make_pixel = [&](const char* entry, ComPtr<ID3D11PixelShader>& out) {
        const auto code = compile(entry, "ps_5_0");
        require(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &out), "Create VFX post shader");
    };
    const auto screen = compile("vs_screen", "vs_5_0");
    require(device->CreateVertexShader(screen->GetBufferPointer(), screen->GetBufferSize(), nullptr,
                                       &s.screen_vs), "Create VFX screen shader");
    make_pixel("ps_threshold", s.threshold_ps);
    make_pixel("ps_down", s.down_ps);
    make_pixel("ps_up", s.up_ps);
    make_pixel("ps_composite", s.composite_ps);
    s.post_constants = buffer(device, sizeof(PostConstants), D3D11_BIND_CONSTANT_BUFFER, nullptr);
    D3D11_DEPTH_STENCIL_DESC test{};
    test.DepthEnable = true;
    test.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    test.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    require(device->CreateDepthStencilState(&test, &s.depth), "Create VFX depth state");

    for (const auto& effect : s.descriptor.effects) {
        if (effect.kind == Kind::material) {
            s.materials.emplace(effect.material.group, effect.material);
            continue;
        }
        for (const auto& layer : effect.layers) {
            s.views.try_emplace("m:" + layer.texture, textures(layer.texture, false));
        }
        if (!effect.distort.texture.empty()) {
            s.views.try_emplace("m:" + effect.distort.texture, textures(effect.distort.texture, false));
        }
        for (const auto& texture : effect.program.textures) {
            s.views.try_emplace("m:" + texture, textures(texture, false));
        }
        const auto& ramp = effect.color.lut.empty() ? effect.color.gradient : effect.color.lut;
        s.views.try_emplace("c:" + ramp, textures(ramp, true));
    }
    s.views.try_emplace("m:", textures("", false));
    s.sprite = quad(device);
    s.beam = strip(device);
    int trail_capacity = 0;
    for (std::size_t i = 0; i < s.descriptor.effects.size(); ++i) {
        const auto& effect = s.descriptor.effects[i];
        if (effect.inherit_velocity_scale != glm::vec3{0} && effect.lifetime > 0.f &&
            (effect.kind == Kind::sprite || effect.kind == Kind::mesh) && effect.beam_target.empty() &&
            !effect.on_idle && !effect.on_ads &&
            (effect.on_fire || effect.on_heavy_fire || effect.on_equip || effect.on_reload || effect.on_inspect)) {
            s.parent_velocities.try_emplace(i);
        }
        if (effect.kind != Kind::ribbon) continue;
        s.trails.try_emplace(i);
        trail_capacity = (std::max)(trail_capacity, effect.trail.max_points);
    }
    if (trail_capacity > 0) {
        // The current pose can extend the strip by one point between history samples.
        const auto indices = strip_indices(trail_capacity);
        s.ribbon.indices = buffer(device, static_cast<unsigned>(indices.size() * sizeof(std::uint16_t)),
                                  D3D11_BIND_INDEX_BUFFER, indices.data());
        s.ribbon.vertices = buffer(device, 2 * (trail_capacity + 1) * sizeof(Vertex),
                                   D3D11_BIND_VERTEX_BUFFER, nullptr);
        s.trail_vertices.reserve(2 * (trail_capacity + 1));
    }
    // Mesh table: { meshes: { name: { verts, tris, color } }, offsets: { "name.mesh": [at, size] } }
    // with positions, normals, uvs, an optional RGBA8 vertex color and 16 bit indices in the binary,
    // like the viewmodel meshes.
    for (const auto& effect : s.descriptor.effects) {
        if (effect.kind != Kind::mesh || s.meshes.contains(effect.mesh)) {
            continue;
        }
        const auto mesh = read_mesh(table, bytes, effect.mesh);
        const auto count = mesh.vertices.size();
        std::vector<Vertex> vertices(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& source = mesh.vertices[i];
            vertices[i] = {source.position, source.normal, source.uv, source.uv1, source.color};
        }
        s.meshes.emplace(effect.mesh,
                         upload(device, vertices, mesh.indices, mesh.bounds_min, mesh.bounds_span));
    }
}

System::~System() = default;

void System::update_materials(float seconds, bool idle, float inspect_progress,
                              float post_equip_seconds)
{
    auto& s = *impl_;
    if (s.materials.empty()) return;
    if (!std::isfinite(seconds)) seconds = 0;
    const auto& motion = s.descriptor.material_motion;
    s.inspect_triangle = motion.inspect_triangle(inspect_progress);
    s.equip_glow = motion.equip_envelope(post_equip_seconds);
    s.idle_pulse = 0;
    if (!idle || seconds < s.last_time || seconds - s.last_time > 60.f) {
        s.idle_start = seconds;
        s.next_pulse = -1;
    }
    s.last_time = seconds;
    if (!idle || motion.rise.x <= 0 || motion.rise.y < motion.rise.x ||
        motion.fall.x <= 0 || motion.fall.y < motion.fall.x) return;
    const float time = seconds - s.idle_start;
    const auto sample = [&](glm::vec2 range) {
        return glm::mix(range.x, range.y, std::generate_canonical<float, 24>(s.pulse_random));
    };
    if (s.next_pulse < 0) {
        // The first pulse waits one random gap after idle starts, so it is not tied to equip.
        s.next_pulse = (std::max)(0.f, sample(motion.gap));
        s.amplitude = 0;
    }
    while (time >= s.next_pulse) {
        s.pulse_start = s.next_pulse;
        s.rise = sample(motion.rise);
        s.fall = sample(motion.fall);
        s.amplitude = sample(motion.amplitude);
        s.next_pulse += s.rise + s.fall + (std::max)(0.f, sample(motion.gap));
    }
    const float age = time - s.pulse_start;
    s.idle_pulse = s.amplitude * (age < s.rise ? smooth_window(0, s.rise, age)
        : 1 - smooth_window(s.rise, s.rise + s.fall, age));
}

float System::material_strength(const std::string& group) const
{
    const auto& s = *impl_;
    const auto it = s.materials.find(group);
    return it == s.materials.end() ? 1.f
        : it->second.strength(s.idle_pulse, s.inspect_triangle, s.equip_glow);
}

void System::prepare(ID3D11RenderTargetView* target)
{
    auto& s = *impl_;
    if (!target) return;
    ComPtr<ID3D11Resource> resource;
    target->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    require(resource.As(&texture), "Read the effect target");
    texture->GetDesc(&s.target_desc);
    if (s.hdr.width != s.target_desc.Width || s.hdr.height != s.target_desc.Height ||
        s.hdr.samples != s.target_desc.SampleDesc.Count) {
        s.hdr = make_target(s.gpu.Get(), s.target_desc.Width, s.target_desc.Height,
                            DXGI_FORMAT_R16G16B16A16_FLOAT, true, s.target_desc.SampleDesc.Count);
        for (int i = 0; i < bloom_levels; ++i) {
            s.mips[static_cast<std::size_t>(i)] = make_target(
                s.gpu.Get(), s.target_desc.Width >> (i + 1), s.target_desc.Height >> (i + 1));
        }
    }
    if (s.background.width != s.target_desc.Width || s.background.height != s.target_desc.Height ||
        s.background.format != s.target_desc.Format) {
        s.background = make_target(s.gpu.Get(), s.target_desc.Width, s.target_desc.Height,
                                   s.target_desc.Format, false);
    }
}

ID3D11RenderTargetView* System::begin_hdr(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                                          ID3D11DepthStencilView* depth)
{
    auto& s = *impl_;
    s.final_view = target;
    s.depth_view = depth;
    if (!target) {
        s.hdr_active = false;
        return nullptr;
    }
    UINT viewport_count = 1;
    context->RSGetViewports(&viewport_count, &s.viewport);
    prepare(target);
    ComPtr<ID3D11Resource> texture;
    target->GetResource(&texture);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    if (s.target_desc.SampleDesc.Count > 1) {
        context->ResolveSubresource(s.background.texture.Get(), 0, texture.Get(), 0, s.target_desc.Format);
    } else {
        context->CopyResource(s.background.texture.Get(), texture.Get());
    }
    const float clear[4]{0, 0, 0, 0};
    context->ClearRenderTargetView(s.hdr.rtv.Get(), clear);
    ID3D11RenderTargetView* hdr_view = s.hdr.rtv.Get();
    context->OMSetRenderTargets(1, &hdr_view, depth);
    s.hdr_active = true;
    return hdr_view;
}

std::vector<Placement> System::placements(const Frame& frame) const
{
    const auto& s = *impl_;
    std::vector<Placement> result;
    for (std::size_t i = 0; i < s.descriptor.effects.size(); ++i) {
        const auto& effect = s.descriptor.effects[i];
        if (effect.kind == Kind::material) continue;
        Placement placement;
        placement.effect = effect.name;
        placement.bone = effect.bone;
        const auto state = playback(effect, frame, s.descriptor.idle_start);
        const float beam_elapsed = s.beam_elapsed(i, frame, state);
        auto* parent = s.parent_velocity(i);
        placement.active = state.active;
        placement.life = state.life;
        const auto& bones = effect.arms && !frame.arms_bones.empty() ? frame.arms_bones : frame.bones;
        const auto& bone_world = effect.arms && !frame.arms_bone_world.empty() ? frame.arms_bone_world : frame.bone_world;
        const auto& mount = effect.arms && !frame.arms_bones.empty() ? frame.arms_mount : frame.mount;
        const auto resolved = resolve_effect_bone(bones, effect.bone);
        const int bone = resolved.index;
        const bool use_override = effect.beam_target.empty() && effect.kind != Kind::ribbon &&
            is_muzzle_effect(effect) &&
            (effect.hip_only || effect.ads_only) && frame.muzzle_override.has_value();
        if ((bone < 0 && !use_override) ||
            (bone >= 0 && static_cast<std::size_t>(bone) >= bone_world.size())) {
            if (parent) *parent = {};
            placement.active = false;
            result.push_back(std::move(placement));
            continue;
        }
        placement.bone = bone >= 0 ? bones[static_cast<std::size_t>(bone)] : effect.bone;
        const glm::mat4 bw = bone >= 0 ? bone_world[static_cast<std::size_t>(bone)] : glm::mat4{1.f};
        glm::vec3 inherited_velocity{0};
        if (parent) {
            if (bone < 0) *parent = {};
            else inherited_velocity = parent->sample(effect, state, frame.seconds, mount * bw * resolved.socket);
        }
        const auto size_multiplier = curve3_at(effect.size_curve, particle_age(effect, state), glm::vec3{1}, 0.f);
        const auto world = effect_world(effect, frame, mount, bw, resolved.socket, state, size_multiplier,
                                        inherited_velocity);
        placement.center = glm::vec3{world[3]};
        placement.axis_locked = !effect.axis.empty();
        placement.extent = effect.extent * glm::vec2{size_multiplier} *
            (is_muzzle_effect(effect) ? frame.muzzle_ads_scale : 1.f);
        placement.pivot = effect.pivot;
        placement.sprite = effect.kind == Kind::sprite;
        if (placement.axis_locked) {
            placement.long_axis = glm::normalize(glm::mat3(world) * axis_vector(effect.axis));
        }
        if (!effect.beam_target.empty()) {
            const auto span = beam_span(effect, bones, bone_world, mount, placement.center, beam_elapsed);
            placement.active &= span.length > 0.f;
            placement.long_axis = span.direction;
            placement.extent.y = span.length * 100.f;
            placement.axis_locked = true;
            placement.pivot = 0.f;
        }
        result.push_back(std::move(placement));
    }
    return result;
}

void System::draw(ID3D11DeviceContext* context, const Frame& frame)
{
    auto& s = *impl_;
    drawn_.clear();
    if (!s.hdr_active) {
        ComPtr<ID3D11RenderTargetView> view;
        ComPtr<ID3D11DepthStencilView> depth;
        {
            ID3D11RenderTargetView* raw_view = nullptr;
            ID3D11DepthStencilView* raw_depth = nullptr;
            context->OMGetRenderTargets(1, &raw_view, &raw_depth);
            view.Attach(raw_view);
            depth.Attach(raw_depth);
        }
        if (!begin_hdr(context, view.Get(), depth.Get())) {
            return;
        }
    }
    ID3D11RenderTargetView* hdr_view = s.hdr.rtv.Get();
    context->OMSetRenderTargets(1, &hdr_view, s.depth_view.Get());
    context->RSSetViewports(1, &s.viewport);
    context->OMSetBlendState(s.translucent.Get(), nullptr, UINT_MAX);
    context->OMSetDepthStencilState(s.depth.Get(), 0);
    context->RSSetState(s.raster.Get());
    context->IASetInputLayout(s.layout.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(s.vs.Get(), nullptr, 0);
    context->PSSetShader(s.ps.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, s.constants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, s.constants.GetAddressOf());
    const std::array<ID3D11SamplerState*, 3> samplers{s.sampler.Get(), s.clamped.Get(), s.nearest.Get()};
    context->PSSetSamplers(0, 3, samplers.data());

    for (std::size_t i = 0; i < s.descriptor.effects.size(); ++i) {
        const auto& effect = s.descriptor.effects[i];
        if (effect.kind == Kind::material) continue;
        const bool ribbon = effect.kind == Kind::ribbon;
        const bool socket_beam = !effect.beam_target.empty();
        const auto state = playback(effect, frame, s.descriptor.idle_start);
        const float beam_elapsed = s.beam_elapsed(i, frame, state);
        auto* parent = s.parent_velocity(i);
        if (!state.active && !parent) {
            if (ribbon) s.trails.at(i).reset();
            continue;
        }
        const float life = state.life;
        const auto& bones = effect.arms && !frame.arms_bones.empty() ? frame.arms_bones : frame.bones;
        const auto& bone_world = effect.arms && !frame.arms_bone_world.empty() ? frame.arms_bone_world : frame.bone_world;
        const auto& mount = effect.arms && !frame.arms_bones.empty() ? frame.arms_mount : frame.mount;
        const auto resolved = resolve_effect_bone(bones, effect.bone);
        const int bone = resolved.index;
        const bool use_override = !socket_beam && !ribbon && is_muzzle_effect(effect) &&
            (effect.hip_only || effect.ads_only) && frame.muzzle_override.has_value();
        if ((bone < 0 && !use_override) ||
            (bone >= 0 && static_cast<std::size_t>(bone) >= bone_world.size())) {
            if (parent) *parent = {};
            if (ribbon) s.trails.at(i).reset();
            continue;
        }
        const glm::mat4 bw = bone >= 0 ? bone_world[static_cast<std::size_t>(bone)] : glm::mat4{1.f};
        glm::vec3 inherited_velocity{0};
        if (parent) {
            if (bone < 0) *parent = {};
            else inherited_velocity = parent->sample(effect, state, frame.seconds, mount * bw * resolved.socket);
        }
        if (!state.active) continue;
        const auto& program = effect.program;
        const glm::vec3 program_scale = program.active()
            ? program_size(effect, state.age, state.seconds) : glm::vec3{1};
        const float normalized_age = particle_age(effect, state);
        const auto size_multiplier = curve3_at(effect.size_curve, normalized_age, glm::vec3{1}, 0.f);
        if (effect.kind == Kind::mesh && size_multiplier == glm::vec3{0}) continue;
        const auto world = effect_world(effect, frame, mount, bw, resolved.socket, state, size_multiplier,
                                        inherited_velocity);
        if (ribbon) {
            s.trails.at(i).sample(effect.trail, glm::vec3{world[3]}, frame.seconds, state,
                                  glm::determinant(glm::mat3(mount)) < 0.f);
        }
        if (!ribbon && !socket_beam &&
            glm::any(glm::lessThanEqual(glm::abs(program_scale), glm::vec3{1e-5f}))) continue;
        BeamSpan span;
        if (socket_beam) {
            span = beam_span(effect, bones, bone_world, mount, glm::vec3{world[3]}, beam_elapsed);
            if (span.length <= 0.f) continue;
        }
        const Mesh& mesh = effect.kind == Kind::mesh ? s.meshes.at(effect.mesh)
                         : effect.kind == Kind::sprite ? s.sprite : ribbon ? s.ribbon : s.beam;

        Constants cb{};
        cb.world = world;
        cb.projection = frame.projection;
        const float pulse = effect.pulse.x > 0
            ? effect.pulse.y + effect.pulse.z * std::sin(glm::two_pi<float>() * frame.seconds / effect.pulse.x)
            : 1.f;
        cb.tint = {effect.color.rgb * pulse, effect.alpha * life};
        const bool lut = !effect.color.lut.empty();
        const bool gradient = !effect.color.gradient.empty();
        cb.mode = {frame.seconds, static_cast<float>(effect.kind), static_cast<float>(effect.layers.size()),
                   lut ? 1.f : gradient ? 2.f : 0.f};
        cb.shape = {effect.fresnel.x, effect.fresnel.y, effect.gradient.x, effect.gradient.y};
        // Sprite and beam sizes are given in centimeters and the view space is in meters.
        const float extent_scale = (effect.scale_curve.empty() ? 1.f : curve_at(effect.scale_curve, state.age)) *
            (is_muzzle_effect(effect) ? frame.muzzle_ads_scale : 1.f);
        cb.extent = {effect.extent * (.01f * extent_scale) * glm::vec2{size_multiplier},
                     effect.pivot, effect.jitter * .01f};
        cb.color_multiplier = {curve3_at(effect.color_curve, normalized_age, glm::vec3{1}, 0.f), 0.f};
        if (effect.kind == Kind::mesh && !effect.size_curve.empty()) {
            const auto collapsed = glm::equal(size_multiplier, glm::vec3{0});
            // Approach collapsed axes from positive scale while keeping the surviving reflections.
            const auto reference_world = glm::any(collapsed)
                ? effect_world(effect, frame, mount, bw, resolved.socket, state,
                               glm::mix(size_multiplier, glm::vec3{1}, collapsed), inherited_velocity)
                : world;
            cb.color_multiplier.w = glm::determinant(glm::mat3(reference_world)) < 0.f ? -1.f : 1.f;
        }
        cb.style = {effect.additive ? 1.f : 0.f, effect.ribbon * .01f, effect.mote_loop};
        cb.mote_offset = {effect.mote_offset, 0};
        cb.ramp_control = {static_cast<float>(effect.color.ramp_layer + 1),
                           effect.color.ramp_along_mesh ? 1.f : 0.f,
                           effect.color.ramp_age_scroll * state.age,
                           effect.color.ramp_age_scroll != 0.f ? 1.f : 0.f};
        const auto axis = axis_vector(effect.axis);
        cb.axis = {axis, effect.axis.empty() ? 0.f : 1.f};
        cb.color_info = {effect.color.exponent, effect.color.gradient_scale,
                         effect.color.gradient_offset, effect.color.gradient_v};
        cb.color_extra = {effect.color.saturation, effect.color.saturation_multiplier,
                          effect.color.ramp_floor ? 1.f : 0.f, effect.vertex_color ? 1.f : 0.f};
        cb.ramp_range = {effect.color.ramp_range.x, effect.color.ramp_range.y,
                         effect.color.vertex_v_power - effect.color.inverse_u_power, effect.u_edge_gain};
        // The camera sits at the view origin looking down -Z.
        const auto camera_world = effect.kind == Kind::mesh && glm::any(glm::equal(size_multiplier, glm::vec3{0}))
            ? effect_world(effect, frame, mount, bw, resolved.socket, state, glm::vec3{1}, inherited_velocity)
            : world;
        const auto to_bone = ribbon || socket_beam ? glm::mat3{1} : glm::inverse(glm::mat3(camera_world));
        cb.camera = {glm::normalize(to_bone * glm::vec3{0, 0, -1}), effect.color.glow_intensity};
        // A rising or non-monotonic opacity curve cannot serve as the particle clock.
        const float age = effect.alpha_curve.empty() ? std::clamp(1.f - life, 0.f, 1.f) : state.age;
        cb.dissolve.x = curve_at(effect.dissolve, age);
        for (std::size_t i = 0; i < effect.layers.size() && i < 3; ++i) {
            const auto& layer = effect.layers[i];
            cb.layer_a[i] = {layer.scale, layer.offset + layer.age_scroll * state.age};
            if (!layer.offset_curve.empty()) {
                cb.layer_a[i].z += curve_at(layer.offset_curve, effect.fade_with_life ? age : state.age);
            }
            if (!layer.v_offset_curve.empty()) {
                cb.layer_a[i].w += curve_at(layer.v_offset_curve, effect.fade_with_life ? age : state.age);
            }
            cb.layer_b[i] = {layer.scroll, layer.rotate, layer.power};
            cb.layer_op[static_cast<int>(i)] = layer.multiply ? 1.f : 0.f;
            cb.layer_flags[static_cast<int>(i)] = layer.center ? 1.f : 0.f;
            cb.layer_srgb[static_cast<int>(i)] = layer.srgb ? 1.f : 0.f;
            cb.layer_channel[static_cast<int>(i)] = static_cast<float>(layer.channel);
            cb.layer_polar[static_cast<int>(i)] = layer.polar ? 1.f : 0.f;
            cb.layer_clamp[static_cast<int>(i)] = layer.clip ? 2.f : layer.clamp ? 1.f : 0.f;
            cb.layer_bias[static_cast<int>(i)] = layer.bias;
            cb.post_mask[static_cast<int>(i)] = layer.after_lut ? 1.f : 0.f;
        }
        cb.post_mask.w = effect.vertex_rgb ? 1.f : 0.f;
        cb.layer_polar.w = effect.fresnel_schlick ? 1.f : 0.f;
        if (!effect.layers.empty()) {
            cb.wave_x = {effect.layers[0].wave_x, 0};
            cb.wave_y = {effect.layers[0].wave_y, 0};
        }
        cb.distort = {effect.distort.scale, effect.distort.scroll};
        cb.distort_info = {effect.distort.strength, effect.distort.srgb ? 1.f : 0.f, 0, 0};
        cb.radial = effect.radial;
        cb.radial_shape = {effect.radial_shape, 0, 0};
        cb.blades = effect.blades;
        cb.radial_shape.z = effect.blade_base;
        cb.turbine_a = {effect.turbine.blade_power, effect.turbine.blade_add,
                        effect.turbine.blade_mult, effect.turbine.enabled ? 1.f : 0.f};
        cb.turbine_b = {effect.turbine.additive_power, effect.turbine.additive_mult,
                        effect.turbine.gradient_power, effect.turbine.gradient_mult};
        cb.turbine_c = {effect.turbine.add, effect.turbine.sub_power,
                        effect.turbine.sub_mult, effect.turbine.square ? 1.f : 0.f};
        cb.bounds_min = {mesh.bounds_min, 0};
        cb.bounds_span = {mesh.bounds_span, 0};
        cb.emission = {effect.color.low_rgb * (cb.ramp_range.z != 0.f ? pulse : 1.f), effect.texture_emission ? 1.f : 0.f};
        if (effect.flipbook.x > 0 && effect.flipbook.y > 0 && !effect.layers.empty()) {
            // Flipbook: the first layer shows one cell, picked by how far the effect has aged.
            const int cells = static_cast<int>(effect.flipbook.x * effect.flipbook.y);
            const int cell = (std::min)(cells - 1, static_cast<int>((1 - life) * static_cast<float>(cells)));
            const int column = cell % static_cast<int>(effect.flipbook.x);
            const int row = cell / static_cast<int>(effect.flipbook.x);
            cb.layer_a[0] = {1 / effect.flipbook.x, 1 / effect.flipbook.y,
                             (static_cast<float>(column) + .5f) / effect.flipbook.x - .5f,
                             (static_cast<float>(row) + .5f) / effect.flipbook.y - .5f};
        }
        if (program.active()) {
            const float clock = program.game_time ? frame.seconds : state.seconds;
            cb.program = {static_cast<float>(program.id), clock, state.age, program.lut_nearest ? 1.f : 0.f};
            const glm::vec3 rgb = curve3_at(program.color, state.age, effect.color.rgb);
            cb.particle = {program.alpha.empty() ? effect.alpha : curve_at(program.alpha, state.age), rgb};
            for (std::size_t d = 0; d < 4; ++d) {
                cb.dynamic[static_cast<int>(d)] = curve_at(program.dynamic[d], state.age);
                cb.tracks[static_cast<int>(d)] = program_track(effect, d, state.seconds);
            }
            cb.lut_map = effect.color.lut_map.value_or(program.lut);
            for (int t = 0; t < program_textures; ++t) {
                const auto at = static_cast<std::size_t>(t);
                cb.ptex_srgb[at / 4][static_cast<int>(at % 4)] = program.srgb[at] ? 1.f : 0.f;
                cb.ptex_address[at / 4][static_cast<int>(at % 4)] = static_cast<float>(program.address[at]);
            }
            cb.params = program.params;
            if (effect.kind != Kind::mesh) {
                cb.extent.x *= program_scale.x;
                cb.extent.y *= program_scale.y;
            }
        }
        if (effect.kind == Kind::sprite) {
            const float start = effect.sprite_rotation.value_or(program.active() ? program.sprite_rotation : 0.f);
            const auto pivot = effect.sprite_pivot.value_or(program.active() ? program.sprite_pivot : glm::vec2{0});
            const float curve_turns = curve_at(effect.sprite_rotation_curve, normalized_age, 0.f);
            const float turns = effect.sprite_rotation || effect.sprite_rotation_rate != 0.f ||
                !effect.sprite_rotation_curve.empty()
                ? static_cast<float>(std::fmod(static_cast<double>(start) +
                    static_cast<double>(effect.sprite_rotation_rate) * state.seconds + curve_turns, 1.0))
                : start;
            cb.sprite_geo = {turns * glm::two_pi<float>(), pivot, static_cast<float>(program.lock)};
            if (effect.sprite_pivot) cb.extent.z = 0.f;
        }
        if ((socket_beam || ribbon) && (!std::isfinite(cb.extent.x) || cb.extent.x <= 0.f)) continue;
        if (socket_beam) {
            cb.axis = {span.direction, 2.f};
            cb.extent.y = span.length;
            cb.extent.z = effect.tile_distance > 0 ? span.length / (effect.tile_distance * .01f) : 1.f;
        }
        unsigned index_count = mesh.count;
        if (ribbon) {
            s.trails.at(i).vertices(effect.trail, s.trail_vertices);
            if (s.trail_vertices.empty()) continue;
            const auto bytes = static_cast<UINT>(s.trail_vertices.size() * sizeof(Vertex));
            const D3D11_BOX box{0, 0, 0, bytes, 1, 1};
            context->UpdateSubresource(mesh.vertices.Get(), 0, &box, s.trail_vertices.data(), 0, 0);
            index_count = static_cast<unsigned>((s.trail_vertices.size() / 2 - 1) * 6);
        }
        context->UpdateSubresource(s.constants.Get(), 0, nullptr, &cb, 0, 0);
        context->RSSetState(effect.cull == "back" ? s.cull_back.Get()
                           : effect.cull == "front" ? s.cull_front.Get()
                                                    : s.raster.Get());

        std::array<ID3D11ShaderResourceView*, 5 + program_textures> views{};
        for (std::size_t i = 0; i < 3; ++i) {
            const auto name = i < effect.layers.size() ? effect.layers[i].texture : std::string{};
            views[i] = s.views.at("m:" + name);
        }
        views[3] = s.views.at("c:" + (lut ? effect.color.lut : effect.color.gradient));
        views[4] = s.views.at("m:" + effect.distort.texture);
        for (std::size_t i = 0; i < program_textures; ++i) {
            views[5 + i] = s.views.at("m:" + (i < program.textures.size() ? program.textures[i] : std::string{}));
        }
        context->PSSetShaderResources(0, static_cast<UINT>(views.size()), views.data());

        const UINT stride = sizeof(Vertex);
        const UINT offset = 0;
        context->IASetVertexBuffers(0, 1, mesh.vertices.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(mesh.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
        context->OMSetDepthStencilState(effect.no_depth ? s.no_depth.Get() : s.depth.Get(), 0);
        context->DrawIndexed(index_count, 0, 0);
        drawn_.push_back(effect.name);
    }
    context->RSSetState(s.raster.Get());
    // Resolve effects before the bloom and tonemap passes sample them.
    context->OMSetRenderTargets(0, nullptr, nullptr);
    if (s.hdr.resolved) {
        context->ResolveSubresource(s.hdr.resolved.Get(), 0, s.hdr.texture.Get(), 0, s.hdr.format);
    }
    // Bloom and composite.
    const auto fullscreen = [&](ID3D11PixelShader* shader, ID3D11RenderTargetView* destination,
                                unsigned width, unsigned height) {
        const D3D11_VIEWPORT port{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        context->RSSetViewports(1, &port);
        context->OMSetRenderTargets(1, &destination, nullptr);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(s.screen_vs.Get(), nullptr, 0);
        context->PSSetShader(shader, nullptr, 0);
        context->Draw(3, 0);
        ID3D11ShaderResourceView* none[3]{};
        context->PSSetShaderResources(0, 3, none);
    };
    const float bg_srgb = is_srgb_format(s.target_desc.Format) ? 1.f : 0.f;
    const auto update_post = [&](const Target& source) {
        const PostConstants post{
            {1.f / static_cast<float>(source.width), 1.f / static_cast<float>(source.height),
             s.descriptor.bloom.x, s.descriptor.bloom.y},
            {s.descriptor.bloom.z, s.descriptor.bloom.w, bg_srgb, 0}};
        context->UpdateSubresource(s.post_constants.Get(), 0, nullptr, &post, 0, 0);
    };
    if (!drawn_.empty() || s.hdr_active) {
        context->OMSetDepthStencilState(s.no_depth.Get(), 0);
        context->PSSetConstantBuffers(1, 1, s.post_constants.GetAddressOf());
        const bool bloom = s.descriptor.bloom.y > 0;
        if (bloom) {
            context->OMSetBlendState(s.replace.Get(), nullptr, UINT_MAX);
            update_post(s.hdr);
            context->PSSetShaderResources(0, 1, s.hdr.srv.GetAddressOf());
            fullscreen(s.threshold_ps.Get(), s.mips[0].rtv.Get(), s.mips[0].width, s.mips[0].height);
            for (int i = 1; i < bloom_levels; ++i) {
                const auto& from = s.mips[static_cast<std::size_t>(i - 1)];
                const auto& to = s.mips[static_cast<std::size_t>(i)];
                update_post(from);
                context->PSSetShaderResources(0, 1, from.srv.GetAddressOf());
                fullscreen(s.down_ps.Get(), to.rtv.Get(), to.width, to.height);
            }
            context->OMSetBlendState(s.upsample.Get(), nullptr, UINT_MAX);
            for (int i = bloom_levels - 2; i >= 0; --i) {
                const auto& from = s.mips[static_cast<std::size_t>(i + 1)];
                const auto& to = s.mips[static_cast<std::size_t>(i)];
                update_post(from);
                context->PSSetShaderResources(0, 1, from.srv.GetAddressOf());
                fullscreen(s.up_ps.Get(), to.rtv.Get(), to.width, to.height);
            }
        }
        context->OMSetBlendState(s.replace.Get(), nullptr, UINT_MAX);
        update_post(s.hdr);
        ID3D11ShaderResourceView* inputs[3]{s.hdr.srv.Get(), s.mips[0].srv.Get(), s.background.srv.Get()};
        context->PSSetShaderResources(0, 3, inputs);
        if (!bloom) {
            const float clear[4]{0, 0, 0, 0};
            context->ClearRenderTargetView(s.mips[0].rtv.Get(), clear);
        }
        fullscreen(s.composite_ps.Get(), s.final_view.Get(), s.target_desc.Width, s.target_desc.Height);
    }
    context->RSSetViewports(1, &s.viewport);
    context->OMSetRenderTargets(1, s.final_view.GetAddressOf(), s.depth_view.Get());
    context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    context->OMSetDepthStencilState(nullptr, 0);
    s.final_view.Reset();
    s.depth_view.Reset();
    s.hdr_active = false;
}

}
