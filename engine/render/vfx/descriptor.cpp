#include "descriptor.hpp"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace av::vfx {
namespace {

using nlohmann::json;

template <typename T>
T read(const json& spec, const char* key, T fallback)
{
    // Upstream tables write null for an absent value (Bucky's side smoke has no LUT).
    return spec.contains(key) && !spec.at(key).is_null() ? spec.at(key).get<T>() : fallback;
}

glm::vec3 vec3(const json& spec, const char* key, glm::vec3 fallback)
{
    if (!spec.contains(key)) {
        return fallback;
    }
    const auto v = spec.at(key).get<std::array<float, 3>>();
    return {v[0], v[1], v[2]};
}

glm::vec2 vec2(const json& spec, const char* key, glm::vec2 fallback)
{
    if (!spec.contains(key)) {
        return fallback;
    }
    const auto v = spec.at(key).get<std::array<float, 2>>();
    return {v[0], v[1]};
}

ColorSpec color(const json& spec, std::string_view chroma)
{
    // One value for every chroma, or an object keyed by chroma with an optional "default".
    json value = spec;
    if (spec.is_object() && !spec.contains("rgb") && !spec.contains("lut") &&
        !spec.contains("gradient")) {
        const auto found = spec.find(std::string(chroma));
        if (found != spec.end()) {
            value = *found;
        } else if (spec.contains("default")) {
            value = spec.at("default");
        } else {
            throw std::runtime_error("VFX color has no entry for chroma " + std::string(chroma));
        }
    }
    ColorSpec result;
    if (value.is_array()) {
        const auto v = value.get<std::array<float, 3>>();
        result.rgb = {v[0], v[1], v[2]};
        return result;
    }
    result.rgb = vec3(value, "rgb", glm::vec3{1});
    result.low_rgb = vec3(value, "lowRgb", glm::vec3{0});
    if (value.contains("vertexVPower") || value.contains("inverseUPower")) {
        const bool vertex = value.contains("vertexVPower");
        auto& power = vertex ? result.vertex_v_power : result.inverse_u_power;
        power = value.at(vertex ? "vertexVPower" : "inverseUPower").get<float>();
        if (!(power > 0.f) || !std::isfinite(power) || (vertex && value.contains("inverseUPower")) ||
            !value.contains("lowRgb") || !value.contains("rgb") || value.contains("lut") ||
            value.contains("gradient")) {
            throw std::runtime_error("VFX color blend requires two colors and one positive power");
        }
    }
    result.lut = read<std::string>(value, "lut", "");
    result.exponent = read(value, "exponent", 1.f);
    result.gradient = read<std::string>(value, "gradient", "");
    result.gradient_scale = read(value, "gradientScale", 1.f);
    result.gradient_offset = read(value, "gradientOffset", 0.f);
    result.gradient_v = read(value, "gradientV", .5f);
    result.glow_intensity = read(value, "glowIntensity", 0.f);
    result.saturation = read(value, "saturation", 0.f);
    result.saturation_multiplier = read(value, "saturationMultiplier", 1.f);
    result.ramp_floor = read(value, "rampFloor", true);
    if (value.contains("rampRange")) {
        const auto range = value.at("rampRange").get<std::array<float, 2>>();
        result.ramp_range = {range[0], range[1]};
    }
    result.ramp_layer = read(value, "rampLayer", -1);
    if (value.contains("lutMap")) {
        const auto map = value.at("lutMap").get<std::array<float, 4>>();
        result.lut_map = glm::vec4{map[0], map[1], map[2], map[3]};
    }
    result.ramp_along_mesh = read(value, "rampAlongMesh", false);
    result.ramp_age_scroll = read(value, "rampAgeScroll", 0.f);
    return result;
}

std::vector<glm::vec2> curve(const json& spec, const char* key)
{
    std::vector<glm::vec2> result;
    if (!spec.contains(key)) {
        return result;
    }
    for (const auto& point : spec.at(key)) {
        result.emplace_back(point.at(0).get<float>(), point.at(1).get<float>());
    }
    return result;
}

std::vector<glm::vec4> curve4(const json& spec, const char* key)
{
    std::vector<glm::vec4> result;
    if (!spec.contains(key)) {
        return result;
    }
    for (const auto& point : spec.at(key)) {
        const auto v = point.get<std::array<float, 4>>();
        result.emplace_back(v[0], v[1], v[2], v[3]);
    }
    return result;
}

float finite_number(const json& value, const char* key)
{
    if (value.is_number()) {
        const float number = value.get<float>();
        if (std::isfinite(number)) return number;
    }
    throw std::runtime_error(std::string("VFX ") + key + " expects finite numbers");
}

template<std::size_t N>
std::array<float, N> finite_tuple(const json& value, const char* key)
{
    if (!value.is_array() || value.size() != N) {
        throw std::runtime_error(std::string("VFX ") + key + " has an invalid tuple size");
    }
    std::array<float, N> values{};
    for (std::size_t i = 0; i < N; ++i) values[i] = finite_number(value[i], key);
    return values;
}

template<typename Point, std::size_t N>
std::vector<Point> normalized_curve(const json& spec, const char* key)
{
    if (!spec.contains(key)) return {};
    const auto& points = spec.at(key);
    if (!points.is_array()) {
        throw std::runtime_error(std::string("VFX ") + key + " expects an array of keys");
    }
    std::vector<Point> result;
    result.reserve(points.size());
    for (const auto& point : points) {
        const auto values = finite_tuple<N>(point, key);
        const float age = values[0];
        if (age < 0.f || age > 1.f || (!result.empty() && age <= result.back().x)) {
            throw std::runtime_error(std::string("VFX ") + key + " expects increasing ages in [0, 1]");
        }
        if constexpr (N == 2) {
            result.emplace_back(age, values[1]);
        } else {
            result.emplace_back(age, values[1], values[2], values[3]);
        }
    }
    return result;
}

ProgramSpec program_spec(const json& spec)
{
    static constexpr std::pair<std::string_view, Program> names[] = {
        {"reveal", Program::reveal}, {"ribbon", Program::ribbon},
        {"wisp_ribbons", Program::wisp_ribbons}, {"gun_mask", Program::gun_mask},
        {"core_muzzle", Program::core_muzzle}, {"hline_flash", Program::hline_flash},
        {"hline_cover", Program::hline_cover}, {"muzzle_tr", Program::muzzle_tr},
        {"petals", Program::petals}, {"wisp_circle", Program::wisp_circle},
        {"mflash_wisp", Program::mflash_wisp}, {"glow", Program::glow}, {"foam", Program::foam}};
    ProgramSpec result;
    const auto id = spec.at("id").get<std::string>();
    const auto found = std::ranges::find(names, id, &std::pair<std::string_view, Program>::first);
    if (found == std::end(names)) {
        throw std::runtime_error("Unknown VFX program " + id);
    }
    result.id = found->second;
    const auto params = read(spec, "params", std::vector<std::array<float, 4>>{});
    if (params.size() > result.params.size()) {
        throw std::runtime_error("VFX program " + id + " has more than 12 params");
    }
    for (std::size_t i = 0; i < params.size(); ++i) {
        result.params[i] = {params[i][0], params[i][1], params[i][2], params[i][3]};
    }
    const auto textures = spec.value("textures", json::array());
    if (textures.size() > 6) {
        throw std::runtime_error("VFX program " + id + " has more than six textures");
    }
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto& texture = textures[i];
        result.textures.push_back(texture.at("name").get<std::string>());
        result.srgb[i] = read(texture, "srgb", false);
        const auto address = read<std::string>(texture, "address", "wrap");
        if (address != "wrap" && address != "clamp" && address != "clip") {
            throw std::runtime_error("VFX program texture address must be wrap, clamp or clip");
        }
        result.address[i] = address == "wrap" ? 0 : address == "clamp" ? 1 : 2;
    }
    if (spec.contains("lut")) {
        const auto lut = spec.at("lut").get<std::array<float, 4>>();
        result.lut = {lut[0], lut[1], lut[2], lut[3]};
    }
    result.lut_nearest = read(spec, "lutNearest", false);
    result.game_time = read(spec, "gameTime", false);
    const auto dynamic = spec.value("dynamic", json::array());
    for (std::size_t i = 0; i < dynamic.size() && i < 4; ++i) {
        for (const auto& point : dynamic[i]) {
            result.dynamic[i].emplace_back(point.at(0).get<float>(), point.at(1).get<float>());
        }
    }
    result.alpha = curve(spec, "alpha");
    result.color = curve4(spec, "color");
    result.size = curve4(spec, "size");
    const auto tracks = spec.value("tracks", json::array());
    for (std::size_t i = 0; i < tracks.size() && i < 4; ++i) {
        for (const auto& point : tracks[i]) {
            result.tracks[i].emplace_back(point.at(0).get<float>(), point.at(1).get<float>());
        }
    }
    result.scale_track = read(spec, "scaleTrack", -1);
    result.sprite_rotation = read(spec, "spriteRotation", 0.f);
    result.sprite_pivot = vec2(spec, "pivot", {0, 0});
    const auto lock = read<std::string>(spec, "lock", "");
    if (!lock.empty() && lock != "x" && lock != "y") {
        throw std::runtime_error("VFX program lock must be x or y");
    }
    result.lock = lock == "x" ? 1 : lock == "y" ? 2 : 0;
    result.camera_offset = read(spec, "cameraOffset", 0.f);
    result.loop = read(spec, "loop", 0.f);
    result.spin = vec3(spec, "spin", glm::vec3{0});
    return result;
}

Layer layer(const json& spec)
{
    Layer result;
    result.texture = spec.at("texture").get<std::string>();
    result.scale = vec2(spec, "scale", {1, 1});
    result.offset = vec2(spec, "offset", {0, 0});
    result.scroll = vec2(spec, "scroll", {0, 0});
    result.age_scroll = vec2(spec, "ageScroll", {0, 0});
    result.offset_curve = curve(spec, "offsetCurve");
    result.v_offset_curve = normalized_curve<glm::vec2, 2>(spec, "vOffsetCurve");
    result.rotate = read(spec, "rotate", 0.f);
    result.power = read(spec, "power", 1.f);
    result.bias = read(spec, "bias", 0.f);
    result.multiply = read(spec, "op", std::string("multiply")) != "add";
    result.clamp = read(spec, "clamp", false);
    result.clip = read(spec, "clip", false);
    result.center = read(spec, "center", true);
    result.srgb = read(spec, "srgb", false);
    const auto channel = read(spec, "channel", std::string("r"));
    if (channel == "r") {
        result.channel = 0;
    } else if (channel == "g") {
        result.channel = 1;
    } else if (channel == "b") {
        result.channel = 2;
    } else if (channel == "a") {
        result.channel = 3;
    } else {
        throw std::runtime_error("VFX layer channel must be r, g, b or a");
    }
    result.polar = read(spec, "polar", false);
    result.wave_x = vec3(spec, "waveX", {0, 0, 0});
    result.wave_y = vec3(spec, "waveY", {0, 0, 0});
    result.after_lut = read(spec, "afterLut", false);
    return result;
}

Motion motion(const json& spec)
{
    Motion result;
    result.velocity = vec3(spec, "velocity", {0, 0, 0});
    result.acceleration = vec3(spec, "acceleration", {0, 0, 0});
    result.world_acceleration = vec3(spec, "worldAcceleration", {0, 0, 0});
    result.drag = read(spec, "drag", 0.f);
    if (result.drag < 0.f) {
        throw std::runtime_error("VFX drag must not be negative");
    }
    if (spec.contains("orbit")) {
        const auto& orbit = spec.at("orbit");
        result.orbit = vec3(orbit, "offset", {0, 0, 0});
        result.orbit_rotation = vec3(orbit, "rotation", {0, 0, 0});
        result.orbit_rate = vec3(orbit, "rate", {0, 0, 0});
    }
    return result;
}

// Mirrored bone frame transform of an Unreal location and FRotator (roll, pitch, yaw).
glm::mat4 unreal_transform(glm::vec3 location, glm::vec3 rotation)
{
    const glm::mat3 mirror{1, 0, 0, 0, -1, 0, 0, 0, 1};
    const auto turn = glm::mat3_cast(unreal_rotator(rotation.x, rotation.y, rotation.z));
    glm::mat4 result{mirror * turn * mirror};
    result[3] = glm::vec4{mirror * location, 1};
    return result;
}

// FP_Core_Skeleton SkeletalMeshSocket rows (bone, location, roll pitch yaw) for the 1P arms
// sockets the packed rig lacks. L_Palm_VFX and CameraSocket keep their older bone fallbacks.
struct CoreSocket {
    std::string_view name;
    std::string_view bone;
    glm::vec3 location;
    glm::vec3 rotation;
};
const std::array<CoreSocket, 7> core_sockets{{
    {"L_HandSocket_VFX_Melee", "L_Hand", {7.417699f, 8.486121f, 1.2628133f}, {0, 0, 0}},
    {"R_HandSocket_VFX_Melee", "R_Hand", {-7.4280405f, -6.6176195f, -2.2492692f}, {0, 0, 0}},
    {"VFX_L_Hand", "L_Hand", {0, 0, 0}, {-89.99962f, 0, 50.001106f}},
    {"VFX_R_Arm", "R_Hand", {0, 0, 0}, {179.9995f, .00032101886f, -170.00015f}},
    {"R_Palm_VFX", "R_Palm_Fold", {-6.9999976f, -5.f, 0}, {89.99988f, 0, 179.9999f}},
    {"R_Hand_VFX_Socket", "R_WeaponPoint", {5.853165f, -3.1230032f, 1.1344703f}, {0, 0, 0}},
    {"VFX_CameraSocket", "VFX_Camera", {0, 0, 0}, {0, 0, 0}},
}};

Kind kind(const std::string& name)
{
    if (name == "mesh") {
        return Kind::mesh;
    }
    if (name == "sprite") {
        return Kind::sprite;
    }
    if (name == "beam") {
        return Kind::beam;
    }
    if (name == "material") {
        return Kind::material;
    }
    if (name == "ribbon") {
        return Kind::ribbon;
    }
    throw std::runtime_error("Unknown VFX effect type: " + name);
}

}

float MaterialEffect::strength(float idle_pulse, float inspect_triangle, float equip_glow) const
{
    const auto inspect = smooth_inspect ? glm::smoothstep(0.f, 1.f, inspect_triangle)
                                        : inspect_triangle;
    return base + idle_gain * idle_pulse + inspect_gain * inspect + equip_gain * equip_glow;
}

float MaterialMotion::inspect_triangle(float progress) const
{
    return progress >= 0 && inspect_window.y > 0
        ? std::max(0.f, 1.f - std::abs(progress - inspect_window.x) / inspect_window.y)
        : 0.f;
}

float MaterialMotion::equip_envelope(float post_equip_seconds) const
{
    if (post_equip_seconds < 0.f || equip_glow.x + equip_glow.y <= 0.f) {
        return 0.f;
    }
    if (post_equip_seconds < equip_glow.x) {
        return equip_glow.x > 0.f
            ? glm::smoothstep(0.f, equip_glow.x, post_equip_seconds)
            : 1.f;
    }
    const float fall_elapsed = post_equip_seconds - equip_glow.x;
    if (equip_glow.y <= 0.f || fall_elapsed >= equip_glow.y) {
        return 0.f;
    }
    return 1.f - glm::smoothstep(0.f, equip_glow.y, fall_elapsed);
}

std::optional<SkinEntry> find_skin(const json& registry, std::string_view id)
{
    for (const auto& skin : registry.at("skins")) {
        for (const auto& variant : skin.at("variants")) {
            if (variant.at("id").get<std::string>() == id) {
                return SkinEntry{skin.at("family"), variant.at("chroma"), skin.value("vfx", "")};
            }
        }
    }
    return std::nullopt;
}

int find_effect_bone(std::span<const std::string> names, std::string_view bone)
{
    const auto find = [&](std::string_view name) -> int {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i] == name) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };
    if (const int index = find(bone); index >= 0) {
        return index;
    }
    // Muzzle effects ride the animated Muzzle bone; some rigs only carry MuzzlePoint.
    if (bone == "Muzzle") {
        return find("MuzzlePoint");
    }
    if (bone == "CameraSocket") {
        return find("Camera");
    }
    if (bone == "L_Palm_VFX") {
        const int fold = find("L_Palm_Fold");
        return fold >= 0 ? fold : find("L_Hand");
    }
    return -1;
}

EffectBone resolve_effect_bone(std::span<const std::string> names, std::string_view bone)
{
    if (const int index = find_effect_bone(names, bone); index >= 0) {
        return {index};
    }
    for (const auto& socket : core_sockets) {
        if (socket.name != bone) continue;
        const int index = find_effect_bone(names, socket.bone);
        if (index < 0) break;
        return {index, unreal_transform(socket.location, socket.rotation)};
    }
    return {};
}

bool Motion::moves() const
{
    return velocity != glm::vec3{0} || acceleration != glm::vec3{0} ||
        world_acceleration != glm::vec3{0} || orbit != glm::vec3{0};
}

namespace {

// Linear drag k: v' = a - k v. Position = v0 * f(t) + a * g(t).
glm::vec2 drag_terms(float drag, float seconds)
{
    const float t = (std::max)(seconds, 0.f);
    if (drag <= 1e-5f) {
        return {t, .5f * t * t};
    }
    const float f = (1.f - std::exp(-drag * t)) / drag;
    return {f, (t - f) / drag};
}

}

glm::vec3 Motion::offset(float seconds) const
{
    const auto terms = drag_terms(drag, seconds);
    glm::vec3 result = velocity * terms.x + acceleration * terms.y;
    if (orbit != glm::vec3{0}) {
        // ParticleModuleOrbit: FRotator::MakeFromEuler(Rotation * 360) turns OffsetAmount.
        const glm::vec3 turns = (orbit_rotation + orbit_rate * (std::max)(seconds, 0.f)) * 360.f;
        result += glm::mat3_cast(unreal_rotator(turns.x, turns.y, turns.z)) * orbit;
    }
    return result;
}

glm::vec3 Motion::world_offset(float seconds) const
{
    return world_acceleration * drag_terms(drag, seconds).y;
}

float Motion::velocity_time(float seconds) const
{
    return drag_terms(drag, seconds).x;
}

Descriptor parse_descriptor(const json& document, std::string_view chroma)
{
    Descriptor result;
    result.skin = document.at("skin").get<std::string>();
    result.idle_bones = read(document, "idleBones", std::vector<std::string>{});
    result.idle_start = read(document, "idleStart", 0.f);
    const auto flash = read<std::string>(document, "muzzleFlash", "stock");
    if (flash != "stock" && flash != "skin") {
        throw std::runtime_error("VFX muzzleFlash must be stock or skin");
    }
    result.own_muzzle_flash = flash == "skin";
    if (document.contains("materialMotion")) {
        const auto& motion = document.at("materialMotion");
        result.material_motion = {vec2(motion, "rise", {0, 0}), vec2(motion, "fall", {0, 0}),
            vec2(motion, "amplitude", {0, 0}), vec2(motion, "gap", {0, 0}),
            vec2(motion, "inspectWindow", {0, 0}), vec2(motion, "equipGlow", {0, 0})};
    }
    if (document.contains("bloom")) {
        const auto& bloom = document.at("bloom");
        result.bloom = {read(bloom, "threshold", 1.f), read(bloom, "strength", .4f),
                        read(bloom, "smoothness", .1f), read(bloom, "size", .4f)};
    }
    // The levels block names which effects each level enables. Level "vfx" is the full set.
    const auto& levels = document.at("levels");
    const auto enabled = levels.at("vfx").get<std::vector<std::string>>();
    for (const auto& name : enabled) {
        json spec = document.at("effects").at(name);
        // "chroma": { "<key>": { fields } } overrides any field of the effect for that chroma.
        if (spec.contains("chroma")) {
            const auto overrides = spec.at("chroma");
            spec.erase("chroma");
            const auto found = overrides.find(std::string(chroma));
            if (found != overrides.end()) {
                spec.merge_patch(*found);
            }
        }
        Effect effect;
        effect.name = name;
        effect.kind = kind(spec.at("type").get<std::string>());
        if (const auto index = spec.find("lightIndex"); index != spec.end() && !index->is_null()) {
            if (!index->is_number_integer() || *index < 0 || *index > 4) {
                throw std::runtime_error("VFX lightIndex must be an integer from 0 to 4");
            }
            const auto events = spec.find("on");
            if (effect.kind == Kind::material || events == spec.end() || !events->is_array() ||
                events->size() != 1 || events->front() != "fire") {
                throw std::runtime_error("VFX lightIndex requires on: [\"fire\"]");
            }
            effect.light_index = index->get<unsigned>();
        }
        if (effect.kind == Kind::material) {
            effect.material = {spec.at("group").get<std::string>(), read(spec, "base", 0.f),
                read(spec, "idleGain", 0.f), read(spec, "inspectGain", 0.f),
                read(spec, "equipGain", 0.f), read(spec, "smoothInspect", false)};
            result.effects.push_back(std::move(effect));
            continue;
        }
        effect.bone = spec.at("bone").get<std::string>();
        effect.mesh = read<std::string>(spec, "mesh", "");
        effect.location = vec3(spec, "location", {0, 0, 0});
        effect.rotation = vec3(spec, "rotation", {0, 0, 0});
        effect.size = vec3(spec, "size", {1, 1, 1});
        if (spec.contains("spriteRotation")) {
            effect.sprite_rotation = finite_number(spec.at("spriteRotation"), "spriteRotation");
        }
        if (spec.contains("spriteRotationRate")) {
            effect.sprite_rotation_rate = finite_number(spec.at("spriteRotationRate"), "spriteRotationRate");
        }
        if (spec.contains("spritePivot")) {
            const auto [x, y] = finite_tuple<2>(spec.at("spritePivot"), "spritePivot");
            effect.sprite_pivot = glm::vec2{x, y};
        }
        if (spec.contains("meshPivotOffset")) {
            if (effect.kind != Kind::mesh) throw std::runtime_error("VFX mesh pivot requires a mesh");
            const auto [x, y, z] = finite_tuple<3>(spec.at("meshPivotOffset"), "meshPivotOffset");
            effect.mesh_pivot_offset = {x, y, z};
        }
        if (spec.contains("meshRotationRate")) {
            const auto [roll, pitch, yaw] = finite_tuple<3>(spec.at("meshRotationRate"), "meshRotationRate");
            effect.mesh_rotation_rate = {roll, pitch, yaw};
        }
        effect.size_curve = normalized_curve<glm::vec4, 4>(spec, "sizeCurve");
        effect.color_curve = normalized_curve<glm::vec4, 4>(spec, "colorCurve");
        effect.camera_offset_curve = normalized_curve<glm::vec2, 2>(spec, "cameraOffsetCurve");
        effect.sprite_rotation_curve = normalized_curve<glm::vec2, 2>(spec, "spriteRotationCurve");
        effect.mesh_rotation_curve = normalized_curve<glm::vec4, 4>(spec, "meshRotationCurve");
        effect.displacement_curve = normalized_curve<glm::vec4, 4>(spec, "displacementCurve");
        effect.world_displacement_curve = normalized_curve<glm::vec4, 4>(spec, "worldDisplacementCurve");
        if (spec.contains("matrix")) {
            const auto rows = spec.at("matrix").get<std::array<std::array<float, 4>, 4>>();
            glm::mat4 matrix{1};
            for (int row = 0; row < 4; ++row) {
                for (int col = 0; col < 4; ++col) matrix[col][row] = rows[row][col];
            }
            effect.matrix = matrix;
        }
        effect.alpha = read(spec, "alpha", 1.f);
        effect.additive = read(spec, "additive", false);
        effect.fade_with_life = read(spec, "fadeWithLife", true);
        effect.pulse = vec3(spec, "pulse", {0, 0, 0});
        effect.ribbon = vec2(spec, "ribbon", {0, 0});
        effect.mote_loop = read(spec, "moteLoop", 0.f);
        effect.mote_offset = vec3(spec, "moteOffset", {0, 0, 0});
        effect.scale_curve = curve(spec, "scaleCurve");
        effect.alpha_curve = curve(spec, "alphaCurve");
        effect.texture_emission = read(spec, "textureEmission", false);
        for (const auto& item : spec.value("layers", json::array())) {
            effect.layers.push_back(layer(item));
        }
        if (spec.contains("distort")) {
            const auto& distort = spec.at("distort");
            effect.distort.texture = read<std::string>(distort, "texture", "");
            effect.distort.scale = vec2(distort, "scale", {1, 1});
            effect.distort.scroll = vec2(distort, "scroll", {0, 0});
            effect.distort.strength = read(distort, "strength", 0.f);
            effect.distort.srgb = read(distort, "srgb", false);
        }
        effect.fresnel = vec2(spec, "fresnel", {0, 1});
        effect.fresnel_schlick = read(spec, "fresnelSchlick", false);
        effect.u_edge_gain = read(spec, "uEdgeGain", 0.f);
        if (!std::isfinite(effect.u_edge_gain) || effect.u_edge_gain < 0.f) {
            throw std::runtime_error("Invalid VFX U edge gain");
        }
        effect.gradient = vec2(spec, "gradient", {0, 1});
        effect.cull = read<std::string>(spec, "cull", "");
        effect.vertex_color = read(spec, "vertexColor", false);
        effect.vertex_rgb = read(spec, "vertexRgb", false);
        effect.motion = motion(spec);
        if (spec.contains("inheritVelocityScale")) {
            const auto [x, y, z] = finite_tuple<3>(spec.at("inheritVelocityScale"), "inheritVelocityScale");
            effect.inherit_velocity_scale = {x, y, z};
        }
        if (!effect.cull.empty() && effect.cull != "back" && effect.cull != "front") {
            throw std::runtime_error("VFX cull must be back or front");
        }
        if (spec.contains("radial")) {
            const auto& radial = spec.at("radial");
            effect.radial = {read(radial, "radius", 0.f), read(radial, "density", 1.f),
                             read(radial, "noiseRadius", 0.f), read(radial, "noiseDensity", 1.f)};
            effect.radial_shape = {read(radial, "mult", 1.f), read(radial, "power", 1.f)};
        }
        if (spec.contains("blades")) {
            const auto& blades = spec.at("blades");
            effect.blades = {read(blades, "inner", 0.f), read(blades, "outer", 0.f),
                             read(blades, "count", 4.f), read(blades, "depth", 0.f)};
            effect.blade_base = read(blades, "base", 1.f);
        }
        if (spec.contains("turbine")) {
            const auto& turbine = spec.at("turbine");
            effect.turbine.enabled = true;
            effect.turbine.blade_power = read(turbine, "bladePower", 1.f);
            effect.turbine.blade_add = read(turbine, "bladeAdd", 0.f);
            effect.turbine.blade_mult = read(turbine, "bladeMult", 1.f);
            effect.turbine.additive_power = read(turbine, "additivePower", 10.f);
            effect.turbine.additive_mult = read(turbine, "additiveMult", 5.f);
            effect.turbine.gradient_power = read(turbine, "gradientPower", 1.f);
            effect.turbine.gradient_mult = read(turbine, "gradientMult", 2.f);
            effect.turbine.add = read(turbine, "add", 0.f);
            effect.turbine.sub_power = read(turbine, "subPower", 50.f);
            effect.turbine.sub_mult = read(turbine, "subMult", 1.f);
            effect.turbine.square = read(turbine, "square", false);
        }
        effect.color = color(spec.at("color"), chroma);
        if (effect.color.ramp_layer < -1 || effect.color.ramp_layer >= 3 ||
            effect.color.ramp_layer >= static_cast<int>(effect.layers.size())) {
            throw std::runtime_error("VFX ramp layer must refer to one of the first three layers");
        }
        if (effect.color.ramp_layer >= 0 &&
            effect.layers[static_cast<std::size_t>(effect.color.ramp_layer)].after_lut) {
            throw std::runtime_error("VFX ramp layer cannot be an afterLut mask");
        }
        for (const auto& event : spec.at("on")) {
            const auto text = event.get<std::string>();
            effect.on_idle |= text == "idle";
            effect.on_fire |= text == "fire";
            effect.on_heavy_fire |= text == "heavyFire";
            effect.on_ads |= text == "ads";
            effect.on_equip |= text == "equip";
            effect.on_reload |= text == "reload";
            effect.on_inspect |= text == "inspect";
        }
        effect.primary_only = read(spec, "primaryOnly", false);
        effect.no_depth = read(spec, "noDepth", false);
        effect.arms = read(spec, "arms", false);
        effect.lifetime = read(spec, "lifetime", 0.f);
        effect.delay = read(spec, "delay", 0.f);
        effect.dissolve = curve(spec, "dissolve");
        if (spec.contains("fade")) {
            const auto& fade = spec.at("fade");
            effect.fade_in = vec2(fade, "in", {0, 0});
            effect.fade_out = vec2(fade, "out", {0, 0});
        }
        effect.extent = vec2(spec, "extent", {1, 1});
        if (spec.contains("beamTarget")) {
            effect.beam_target = spec.at("beamTarget").get<std::string>();
            if (effect.kind != Kind::beam || effect.bone.empty() || effect.beam_target.empty()) {
                throw std::runtime_error("VFX beamTarget requires a beam with two named attachments");
            }
        }
        if (spec.contains("tileDistance")) {
            effect.tile_distance = finite_number(spec.at("tileDistance"), "tileDistance");
            if (effect.beam_target.empty() || effect.tile_distance < .001f) {
                throw std::runtime_error("VFX beam tileDistance requires beamTarget and at least .001 cm");
            }
        }
        if (spec.contains("beamSpeed")) {
            effect.beam_speed = finite_number(spec.at("beamSpeed"), "beamSpeed");
            if (effect.beam_target.empty() || effect.beam_speed < 0.f) {
                throw std::runtime_error("VFX beamSpeed requires beamTarget and a nonnegative speed");
            }
        }
        if (effect.kind == Kind::ribbon) {
            const auto& trail = spec.at("trail");
            const auto& max_points = trail.at("maxPoints");
            if (!max_points.is_number_integer() || max_points < 2 || max_points > max_trail_points) {
                throw std::runtime_error("VFX trail maxPoints must be an integer from 2 to 1024");
            }
            auto& sampling = effect.trail;
            sampling.max_points = max_points.get<int>();
            sampling.lifetime = finite_number(trail.at("lifetime"), "trail lifetime");
            sampling.rate = trail.contains("rate") ? finite_number(trail.at("rate"), "trail rate") : 0.f;
            if (sampling.rate == 0.f || trail.contains("minDistance")) {
                sampling.min_distance = finite_number(trail.at("minDistance"), "trail minDistance");
            }
            sampling.tile_distance = finite_number(trail.at("tileDistance"), "trail tileDistance");
            if (trail.contains("velocity")) {
                const auto [x, y, z] = finite_tuple<3>(trail.at("velocity"), "trail velocity");
                sampling.velocity = {x, y, z};
            }
            if (trail.contains("acceleration")) {
                const auto [x, y, z] = finite_tuple<3>(trail.at("acceleration"), "trail acceleration");
                sampling.acceleration = {x, y, z};
            }
            sampling.width_curve = normalized_curve<glm::vec2, 2>(trail, "widthCurve");
            sampling.alpha_curve = normalized_curve<glm::vec2, 2>(trail, "alphaCurve");
            const auto negative = [](glm::vec2 point) { return point.y < 0.f; };
            if (effect.bone.empty() || sampling.lifetime <= 0.f || sampling.min_distance < 0.f ||
                sampling.rate < 0.f || std::ranges::any_of(sampling.width_curve, negative) ||
                std::ranges::any_of(sampling.alpha_curve, negative) ||
                (sampling.tile_distance != 0.f && sampling.tile_distance < .001f) ||
                effect.ribbon != glm::vec2{0} || effect.mote_loop != 0.f) {
                throw std::runtime_error("VFX trail requires a named attachment and valid sampling parameters");
            }
        } else if (spec.contains("trail")) {
            throw std::runtime_error("VFX trail requires a ribbon effect");
        }
        if ((effect.kind == Kind::ribbon || !effect.beam_target.empty()) &&
            (!spec.contains("extent") || !std::isfinite(effect.extent.x) || effect.extent.x <= 0.f)) {
            throw std::runtime_error("VFX ribbon and socket beam require a positive extent width");
        }
        effect.pivot = read(spec, "pivot", 0.f);
        effect.axis = read<std::string>(spec, "axis", "");
        effect.jitter = read(spec, "jitter", 0.f);
        effect.flipbook = vec2(spec, "flipbook", {0, 0});
        if (spec.contains("program")) {
            effect.program = program_spec(spec.at("program"));
        }
        result.effects.push_back(std::move(effect));
    }
    return result;
}

glm::quat unreal_rotator(float roll, float pitch, float yaw)
{
    // Port of Unreal's FRotator::Quaternion(), the same math as PreludeChaos-Work's uefx.ue_rotator.
    const auto half = [](float degrees) { return glm::radians(degrees) * .5f; };
    const float sr = std::sin(half(roll)), cr = std::cos(half(roll));
    const float sp = std::sin(half(pitch)), cp = std::cos(half(pitch));
    const float sy = std::sin(half(yaw)), cy = std::cos(half(yaw));
    return {cr * cp * cy + sr * sp * sy,           // w
            cr * sp * sy - sr * cp * cy,           // x
            -cr * sp * cy - sr * cp * sy,          // y
            cr * cp * sy - sr * sp * cy};          // z
}

glm::mat4 local_matrix(const Effect& effect, float particle_seconds, glm::vec3 mesh_turns)
{
    const glm::mat3 mirror{1, 0, 0, 0, -1, 0, 0, 0, 1};
    glm::vec3 delta{0};
    if (effect.kind == Kind::mesh &&
        (mesh_turns != glm::vec3{0} || (particle_seconds > 0.f && effect.mesh_rotation_rate != glm::vec3{0}))) {
        const auto degrees = [particle_seconds](float turns, float rate) {
            const double seconds = (std::max)(particle_seconds, 0.f);
            return static_cast<float>(std::fmod(turns + static_cast<double>(rate) * seconds, 1.0) * 360.0);
        };
        delta = {degrees(mesh_turns.x, effect.mesh_rotation_rate.x),
                 degrees(mesh_turns.y, effect.mesh_rotation_rate.y),
                 degrees(mesh_turns.z, effect.mesh_rotation_rate.z)};
    }
    const auto mirrored_rotation = [&](glm::vec3 angles) {
        return glm::mat4{mirror * glm::mat3_cast(unreal_rotator(angles.x, angles.y, angles.z)) * mirror};
    };
    if (effect.matrix) {
        return delta == glm::vec3{0} ? *effect.matrix : *effect.matrix * mirrored_rotation(delta);
    }
    glm::mat4 result = mirrored_rotation(effect.rotation + delta);
    result = result * glm::scale(glm::mat4{1}, effect.size);
    result[3] = glm::vec4{mirror * effect.location, 1};
    return result;
}

PackedMesh read_mesh(const nlohmann::json& table, std::span<const std::byte> bytes,
                     std::string_view name)
{
    const auto& spec = table.at("meshes").at(std::string(name));
    const auto count = spec.at("verts").get<std::size_t>();
    const auto triangles = spec.at("tris").get<std::size_t>();
    const bool color = spec.value("color", false);
    const bool has_uv1 = spec.value("uv1", false);
    const auto range = table.at("offsets").at(std::string(name) + ".mesh")
                           .get<std::array<std::size_t, 2>>();
    // Positions, normals and uvs are float32; optional RGBA8 vertex color and float32 UV1 follow,
    // then 16 bit indices.
    const std::size_t color_bytes = color ? 4 : 0;
    const std::size_t stride = 32 + color_bytes + (has_uv1 ? 8 : 0);
    if (count > 65535 || range[0] > bytes.size() || range[1] > bytes.size() - range[0] ||
        range[1] < count * stride + triangles * 6) {
        throw std::runtime_error("Invalid VFX mesh data: " + std::string(name));
    }
    const auto* base = bytes.data() + range[0];
    std::vector<glm::vec3> positions(count);
    std::vector<glm::vec3> normals(count);
    std::vector<glm::vec2> uvs(count);
    std::vector<glm::vec2> uv1s(has_uv1 ? count : 0);
    std::memcpy(positions.data(), base, count * 12);
    std::memcpy(normals.data(), base + count * 12, count * 12);
    std::memcpy(uvs.data(), base + count * 24, count * 8);
    if (has_uv1) {
        std::memcpy(uv1s.data(), base + count * (32 + color_bytes), count * 8);
    }
    PackedMesh result;
    result.vertices.resize(count);
    result.indices.resize(triangles * 3);
    std::memcpy(result.indices.data(), base + count * stride, triangles * 6);
    glm::vec3 min_p = positions.empty() ? glm::vec3{0} : positions[0];
    glm::vec3 max_p = min_p;
    for (std::size_t i = 0; i < count; ++i) {
        auto& vertex = result.vertices[i];
        vertex.position = positions[i];
        vertex.normal = normals[i];
        vertex.uv = uvs[i];
        vertex.uv1 = has_uv1 ? uv1s[i] : uvs[i];
        if (color) {
            const auto* rgba = reinterpret_cast<const unsigned char*>(base + count * 32 + i * 4);
            vertex.color = {rgba[0] / 255.f, rgba[1] / 255.f, rgba[2] / 255.f, rgba[3] / 255.f};
        }
        min_p = (glm::min)(min_p, positions[i]);
        max_p = (glm::max)(max_p, positions[i]);
    }
    result.bounds_min = min_p;
    result.bounds_span = (glm::max)(max_p - min_p, glm::vec3{1e-5f});
    return result;
}

std::optional<MuzzleSpec> find_muzzle_spec(const nlohmann::json& doc, std::string_view weapon)
{
    if (!doc.is_object() || weapon.empty()) {
        return std::nullopt;
    }
    const auto it = doc.find(std::string(weapon));
    if (it == doc.end() || !it->is_object()) {
        return std::nullopt;
    }
    const auto read_pt = [](const nlohmann::json& obj, const char* key) -> std::optional<glm::vec3> {
        const auto pt = obj.find(key);
        if (pt == obj.end() || !pt->is_object()) {
            return std::nullopt;
        }
        return glm::vec3{read(*pt, "x", 0.f), read(*pt, "y", 0.f), read(*pt, "z", 0.f)};
    };
    const auto hip = read_pt(*it, "muzzle");
    const auto ads = read_pt(*it, "adsMuzzle");
    if (!hip || !ads) {
        return std::nullopt;
    }
    return MuzzleSpec{*hip, *ads};
}

glm::vec3 blend_muzzle_point(const MuzzleSpec& spec, float ads, bool left_handed)
{
    auto p = glm::mix(spec.hip, spec.ads, std::clamp(ads, 0.f, 1.f));
    if (left_handed) {
        p.x = -p.x;
    }
    return p;
}

}
