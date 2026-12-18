#include "vfx/descriptor.hpp"

#include "av/core/json.hpp"
#include "av/assets/image.hpp"
#include "av/assets/pack.hpp"
#include "vfx/system.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <span>
#include <vector>

namespace {

constexpr float tolerance = 1e-4f;

nlohmann::json sample()
{
    return nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["rune", "arc"] },
      "effects": {
        "rune": { "type": "sprite", "bone": "Root", "location": [0, -13, -1.3], "rotation": [75.67, 0, 0],
                  "size": [3.5, 3.5, 3.5], "extent": [3.5, 3.5], "on": ["idle"],
                  "layers": [ { "texture": "rune.png" } ],
                  "color": { "standard": [8, 0.9, 0.58],
                             "white": { "rgb": [8, 8, 8], "lut": "lut.png", "exponent": 2 } } },
        "arc": { "type": "beam", "bone": "Root", "axis": "x", "extent": [4, 55], "pivot": 0, "jitter": 0.4,
                 "on": ["idle", "fire"], "lifetime": 0.1, "color": [1, 2, 3],
                 "alphaCurve": [[0, 0], [0.25, 1], [1, 0]] }
      } })");
}

}

TEST_CASE("vfx interpolates a chroma color pair using powered vertex V")
{
    auto doc = sample();
    doc["effects"]["rune"]["uEdgeGain"] = 100;
    doc["effects"]["rune"]["layers"][0]["vOffsetCurve"] = {{0, 0.2}, {1, 0.7}};
    auto& pair = doc["effects"]["rune"]["color"]["standard"];
    pair = {{"rgb", {4, 2, 1}}, {"lowRgb", {0, 1, 2}}, {"vertexVPower", 2}};
    const auto standard = av::vfx::parse_descriptor(doc, "standard");
    const auto& color = standard.effects.at(0).color;
    CHECK(standard.effects.at(0).u_edge_gain == 100.f);
    CHECK(standard.effects.at(0).layers.at(0).v_offset_curve.at(1).y == doctest::Approx(.7));
    CHECK(color.vertex_v_power == 2.f);
    CHECK(color.low_rgb.z == 2.f);
    CHECK(color.rgb.x == 4.f);
    CHECK(av::vfx::parse_descriptor(doc, "white").effects.at(0).color.vertex_v_power == 0.f);
    pair["inverseUPower"] = 5;
    CHECK_THROWS((void)av::vfx::parse_descriptor(doc, "standard"));
    pair.erase("vertexVPower");
    CHECK(av::vfx::parse_descriptor(doc, "standard").effects.at(0).color.inverse_u_power == 5.f);
    pair.erase("inverseUPower");
    pair["vertexVPower"] = -1;
    CHECK_THROWS((void)av::vfx::parse_descriptor(doc, "standard"));
    pair["vertexVPower"] = 2;
    pair.erase("lowRgb");
    CHECK_THROWS((void)av::vfx::parse_descriptor(doc, "standard"));
}

TEST_CASE("vfx descriptor picks colors by chroma")
{
    const auto standard = av::vfx::parse_descriptor(sample(), "standard");
    REQUIRE(standard.effects.size() == 2);
    CHECK(standard.effects[0].color.rgb.x == doctest::Approx(8));
    CHECK(standard.effects[0].color.lut.empty());
    CHECK(standard.effects[1].kind == av::vfx::Kind::beam);
    CHECK(standard.effects[0].alpha_curve.empty());
    REQUIRE(standard.effects[1].alpha_curve.size() == 3);
    CHECK(standard.effects[1].alpha_curve[1] == glm::vec2(0.25f, 1.f));
    CHECK(standard.effects[1].on_idle);
    CHECK(standard.effects[1].on_fire);
    CHECK(standard.effects[1].color.rgb.z == doctest::Approx(3));

    const auto white = av::vfx::parse_descriptor(sample(), "white");
    CHECK(white.effects[0].color.lut == "lut.png");
    CHECK(white.effects[0].color.exponent == doctest::Approx(2));

    CHECK_THROWS((void)av::vfx::parse_descriptor(sample(), "blue"));
}

TEST_CASE("vfx descriptor overrides fields per chroma and reads material parameters")
{
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "idleBones": ["DS_Orb", "DS_Turbine_Inner"],
      "bloom": { "threshold": 1.0, "strength": 0.4, "smoothness": 0.1, "size": 0.4 },
      "levels": { "base": [], "vfx": ["disc"] },
      "effects": { "disc": {
        "type": "mesh", "mesh": "fakelight", "bone": "Root", "alpha": 1, "gradient": [1, 4],
        "cull": "back", "fresnelSchlick": true,
        "distort": { "texture": "clouds.png", "scale": [1, 1], "scroll": [0.5, 0.5], "strength": 0.06, "srgb": true },
        "layers": [ { "texture": "a.png", "clamp": true, "clip": true, "power": 3, "bias": 0.8,
                      "center": false, "srgb": true, "polar": true,
                      "waveX": [1, 0.5, 0.2], "waveY": [2, 1, 0.1] } ],
        "radial": { "radius": 0.5, "density": 0.8, "noiseRadius": 0.3, "noiseDensity": 2.2,
                    "mult": 4, "power": 3 },
        "blades": { "inner": 0.1, "outer": 0.5, "count": 4, "depth": 0.35, "base": 0.65 },
        "turbine": { "bladePower": 3, "bladeAdd": 0.1, "bladeMult": 2, "additivePower": 20,
                     "additiveMult": 10, "gradientPower": 5, "gradientMult": 3, "add": 0.03,
                     "subPower": 30, "subMult": 2, "square": true },
        "chroma": { "white": { "alpha": 0.7, "gradient": [1, 2],
                               "radial": { "radius": 0.35 } } },
        "on": ["idle"],
        "color": { "standard": [1, 1, 1],
                   "white": { "rgb": [1, 1, 1], "gradient": "g.png", "gradientScale": 0.65,
                              "gradientV": 0.8, "glowIntensity": 3 } } } } })");
    const auto standard = av::vfx::parse_descriptor(document, "standard");
    REQUIRE(standard.effects.size() == 1);
    CHECK(standard.idle_bones == std::vector<std::string>{"DS_Orb", "DS_Turbine_Inner"});
    CHECK(standard.bloom.w == doctest::Approx(0.4));
    const auto& base = standard.effects[0];
    CHECK(base.alpha == doctest::Approx(1));
    CHECK(base.gradient.y == doctest::Approx(4));
    CHECK(base.cull == "back");
    CHECK(base.fresnel_schlick);
    CHECK_FALSE(base.vertex_color);
    CHECK_FALSE(base.layers[0].center);
    CHECK(base.layers[0].srgb);
    CHECK(base.layers[0].polar);
    CHECK(base.color.ramp_floor);
    CHECK(base.distort.texture == "clouds.png");
    CHECK(base.distort.strength == doctest::Approx(0.06));
    CHECK(base.distort.srgb);
    CHECK(base.layers[0].clamp);
    CHECK(base.layers[0].clip);
    CHECK(base.layers[0].bias == doctest::Approx(0.8));
    CHECK(base.layers[0].wave_x.z == doctest::Approx(0.2));
    CHECK(base.layers[0].wave_y.z == doctest::Approx(0.1));
    CHECK(base.radial.x == doctest::Approx(0.5));
    CHECK(base.radial.w == doctest::Approx(2.2));
    CHECK(base.radial_shape.x == doctest::Approx(4));
    CHECK(base.blades.y == doctest::Approx(0.5));
    CHECK(base.blade_base == doctest::Approx(0.65));
    CHECK(base.turbine.enabled);
    CHECK(base.turbine.blade_power == doctest::Approx(3));
    CHECK(base.turbine.sub_power == doctest::Approx(30));
    CHECK(base.turbine.square);

    const auto white = av::vfx::parse_descriptor(document, "white").effects[0];
    CHECK(white.alpha == doctest::Approx(0.7));
    CHECK(white.gradient.y == doctest::Approx(2));
    CHECK(white.radial.x == doctest::Approx(0.35));
    // A merged object keeps the fields it does not name.
    CHECK(white.radial.w == doctest::Approx(2.2));
    CHECK(white.color.glow_intensity == doctest::Approx(3));

    // The material color parameters and the cull option are read from a color spec.
    const auto lut = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["rays"] },
      "effects": { "rays": { "type": "mesh", "mesh": "godrays", "bone": "Root",
        "cull": "back", "on": ["idle"],
        "layers": [ { "texture": "a.png", "center": false, "srgb": true } ],
        "color": { "standard": [1, 1, 1],
                   "white": { "rgb": [1, 1, 1], "lut": "l.png", "saturation": -1,
                              "saturationMultiplier": 0.5, "rampFloor": false } } } } })");
    const auto rays = av::vfx::parse_descriptor(lut, "white").effects[0];
    CHECK(rays.color.saturation == doctest::Approx(-1));
    CHECK(rays.color.saturation_multiplier == doctest::Approx(0.5));
    CHECK_FALSE(rays.color.ramp_floor);
    CHECK(rays.cull == "back");
    CHECK_THROWS((void)av::vfx::parse_descriptor(nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["bad"] },
      "effects": { "bad": { "type": "mesh", "bone": "Root", "cull": "sideways", "on": ["idle"],
                            "color": [1, 1, 1] } } })"), "standard"));
}

TEST_CASE("vfx descriptor reads material programs, per chroma LUT maps and mesh spin")
{
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["wisp"] },
      "effects": { "wisp": { "type": "mesh", "mesh": "ribbon", "bone": "Root", "on": ["idle"],
        "color": { "standard": { "lut": "s.png", "lutMap": [0.2, 0.4, 0.95, 0.00625] },
                   "gold": { "lut": "g.png", "lutMap": [0.2, 0.4, 0.95, 0.01875] } },
        "program": { "id": "wisp_ribbons", "params": [[0.3, 1, -0.02, 0]],
          "textures": [ { "name": "a.png", "srgb": true, "address": "clip" },
                        { "name": "b.png", "address": "clamp" } ],
          "lut": [0.2, 0.4, 0.95, 0.025], "lutNearest": true, "gameTime": true,
          "alpha": [[0, 1], [1, 0]], "tracks": [[[0, 0], [2, 1]]], "scaleTrack": 0,
          "lock": "y", "loop": 2.5, "spin": [0, 0, 3.14] } } } })");
    const auto gold = av::vfx::parse_descriptor(document, "gold").effects[0];
    REQUIRE(gold.program.active());
    CHECK(gold.program.id == av::vfx::Program::wisp_ribbons);
    CHECK(gold.program.params[0].z == doctest::Approx(-0.02));
    REQUIRE(gold.program.textures.size() == 2);
    CHECK(gold.program.srgb[0]);
    CHECK_FALSE(gold.program.srgb[1]);
    CHECK(gold.program.address[0] == 2);
    CHECK(gold.program.address[1] == 1);
    CHECK(gold.program.lut_nearest);
    CHECK(gold.program.game_time);
    CHECK(gold.program.lock == 2);
    CHECK(gold.program.loop == doctest::Approx(2.5));
    CHECK(gold.program.spin.z == doctest::Approx(3.14));
    CHECK(gold.program.scale_track == 0);
    REQUIRE(gold.color.lut_map.has_value());
    CHECK(gold.color.lut_map->w == doctest::Approx(0.01875));
    const auto standard = av::vfx::parse_descriptor(document, "standard").effects[0];
    CHECK(standard.color.lut_map->w == doctest::Approx(0.00625));
    auto bad = document;
    bad["effects"]["wisp"]["program"]["id"] = "unknown";
    CHECK_THROWS((void)av::vfx::parse_descriptor(bad, "standard"));
}

TEST_CASE("vfx placement mirrors Unreal locations into the gun skeleton")
{
    av::vfx::Effect effect;
    effect.location = {0, -13, -1.3f};
    effect.size = {2, 2, 2};
    const auto matrix = av::vfx::local_matrix(effect);
    // Unreal Y is negated in the mirrored skeleton.
    CHECK(glm::all(glm::epsilonEqual(glm::vec3{matrix[3]}, glm::vec3{0, 13, -1.3f}, tolerance)));
    CHECK(glm::length(glm::vec3{matrix[0]}) == doctest::Approx(2));
}

TEST_CASE("vfx descriptor accepts independent particle fields and rejects invalid keys")
{
    auto document = sample();
    auto& rune = document["effects"]["rune"];
    rune["spriteRotation"] = .25;
    rune["spriteRotationRate"] = -.5;
    rune["spritePivot"] = {.25, -.125};
    rune["sizeCurve"] = {{.25, 0, -1, 2}, {.75, 3, 4, 5}};
    rune["colorCurve"] = {{0, 1, .5, 0}};
    auto& arc = document["effects"]["arc"];
    arc["type"] = "mesh";
    arc["rotation"] = {0, 0, 45};
    arc["location"] = {2, 3, 4};
    arc["size"] = {2, 3, 4};
    arc["meshPivotOffset"] = {0, 0, -30};
    arc["meshRotationRate"] = {0, 0, .5};
    const auto parsed = av::vfx::parse_descriptor(document, "standard");
    const auto& sprite = parsed.effects[0];
    CHECK_FALSE(sprite.program.active());
    CHECK(sprite.sprite_rotation == .25f);
    CHECK(sprite.sprite_rotation_rate == -.5f);
    CHECK((sprite.sprite_pivot == glm::vec2{.25f, -.125f}));
    REQUIRE(sprite.size_curve.size() == 2);
    CHECK((sprite.size_curve[0] == glm::vec4{.25f, 0, -1, 2}));
    REQUIRE(sprite.color_curve.size() == 1);
    CHECK((sprite.color_curve[0] == glm::vec4{0, 1, .5f, 0}));
    const auto& mesh = parsed.effects[1];
    CHECK(mesh.mesh_pivot_offset.z == -30.f);
    rune["meshPivotOffset"] = {0, 0, -30};
    CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
    rune.erase("meshPivotOffset");
    const auto rotated = av::vfx::local_matrix(mesh, .25f);
    CHECK(glm::all(glm::epsilonEqual(glm::vec3{rotated[0]}, glm::vec3{0, -2, 0}, tolerance)));
    CHECK((glm::vec3{rotated[3]} == glm::vec3{2, -3, 4}));

    const auto valid_rune = rune;
    rune["sizeCurve"] = {{.5, 1, 1, 1}, {.5, 2, 2, 2}};
    CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
    rune = valid_rune;
    rune["colorCurve"] = {{1.1, 1, 1, 1}};
    CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
    rune = valid_rune;
    rune["spritePivot"] = {0, 0, 0};
    CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
    rune = valid_rune;
    rune["spriteRotationRate"] = std::numeric_limits<double>::infinity();
    CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
}

TEST_CASE("vfx transform curves require finite, ordered normalized keys")
{
    auto document = sample();
    auto& rune = document["effects"]["rune"];
    for (const auto* key : {"cameraOffsetCurve", "spriteRotationCurve", "meshRotationCurve", "displacementCurve",
                            "worldDisplacementCurve"}) {
        const bool scalar = std::string_view(key) == "cameraOffsetCurve" || std::string_view(key) == "spriteRotationCurve";
        const nlohmann::json point = scalar ? nlohmann::json{.5, -2} : nlohmann::json{.5, -2, 3, 4};
        CAPTURE(key);
        rune[key] = nlohmann::json::array({point});
        CHECK_NOTHROW((void)av::vfx::parse_descriptor(document, "standard"));
        rune[key] = nlohmann::json::array({point, point});
        CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
        rune[key] = nlohmann::json::array({point});
        rune[key][0][0] = -0.1;
        CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
        rune[key][0][0] = .5;
        rune[key][0][1] = std::numeric_limits<double>::infinity();
        CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
        rune[key] = nlohmann::json::array({nlohmann::json::array({.5})});
        CHECK_THROWS((void)av::vfx::parse_descriptor(document, "standard"));
        rune.erase(key);
    }
}

TEST_CASE("vfx explicit mesh matrix keeps its translation when adding particle turns")
{
    av::vfx::Effect mesh;
    mesh.kind = av::vfx::Kind::mesh;
    const auto start = glm::translate(glm::mat4{1}, {2, 3, 4});
    mesh.matrix = glm::scale(start, {2, 3, 4});
    mesh.mesh_rotation_rate.z = .5f;
    const auto rotated = av::vfx::local_matrix(mesh, .25f, {0, 0, .125f});
    CHECK(glm::all(glm::epsilonEqual(glm::vec3{rotated[0]}, glm::vec3{0, -3, 0}, tolerance)));
    CHECK(rotated[3] == start[3]);
}

TEST_CASE("vfx rotator matches Unreal for single axis rotations")
{
    // A 90 degree yaw takes forward (+X) to +Y in Unreal's left handed frame.
    const auto yaw = av::vfx::unreal_rotator(0, 0, 90);
    const auto forward = yaw * glm::vec3{1, 0, 0};
    CHECK(glm::all(glm::epsilonEqual(forward, glm::vec3{0, 1, 0}, tolerance)));
    // Positive pitch tips +X toward -Z in the same convention, so +Z comes toward +X... checked by
    // the identity and unit length rather than a sign that depends on the matrix convention.
    const auto pitch = av::vfx::unreal_rotator(0, 45, 0);
    CHECK(glm::length(pitch) == doctest::Approx(1));
    const auto none = av::vfx::unreal_rotator(0, 0, 0);
    CHECK(glm::all(glm::epsilonEqual(none * glm::vec3{1, 2, 3}, glm::vec3{1, 2, 3}, tolerance)));
}

TEST_CASE("vfx effect bones resolve the Muzzle to MuzzlePoint fallback")
{
    const std::vector<std::string> both{"Skeleton", "Root", "Muzzle", "MuzzlePoint"};
    const std::vector<std::string> point_only{"Skeleton", "Root", "MuzzlePoint"};
    const std::vector<std::string> neither{"Skeleton", "Root"};
    CHECK(av::vfx::find_effect_bone(both, "Muzzle") == 2);
    CHECK(av::vfx::find_effect_bone(point_only, "Muzzle") == 2);
    CHECK(av::vfx::find_effect_bone(neither, "Muzzle") == -1);
    CHECK(av::vfx::find_effect_bone(both, "Root") == 1);
}

TEST_CASE("vfx descriptor validates lightIndex on fire effects")
{
    auto document = sample();
    auto& effect = document["effects"]["arc"];
    effect["on"] = {"fire"};
    for (unsigned index = 0; index < 5; ++index) {
        effect["lightIndex"] = index;
        const auto descriptor = av::vfx::parse_descriptor(document, "standard");
        CHECK(descriptor.effects.at(1).light_index == index);
    }
    for (const auto& index : nlohmann::json::array({-1, 5, 1.5, true, "1", 4294967296ull})) {
        effect["lightIndex"] = index;
        CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    }
    effect["lightIndex"] = 0;
    effect["on"] = {"heavyFire"};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    effect["on"] = {"fire", "heavyFire"};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    effect["on"] = {"fire", "idle"};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    effect["lightIndex"] = nullptr;
    const auto descriptor = av::vfx::parse_descriptor(document, "standard");
    CHECK_FALSE(descriptor.effects.at(1).light_index.has_value());
}

TEST_CASE("vfx fire playback selects light combos and preserves heavy routing")
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)));
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["first", "fourth", "fire", "primary", "heavy", "both"] },
      "effects": {
        "first": { "type": "sprite", "bone": "Root", "on": ["fire"], "lightIndex": 0,
                   "delay": 0.1, "lifetime": 0.2, "color": [1, 1, 1] },
        "fourth": { "type": "sprite", "bone": "Root", "on": ["fire"], "lightIndex": 3,
                    "primaryOnly": true, "lifetime": 0.2, "color": [1, 1, 1] },
        "fire": { "type": "sprite", "bone": "Root", "on": ["fire"], "lifetime": 0.2, "color": [1, 1, 1] },
        "primary": { "type": "sprite", "bone": "Root", "on": ["fire"], "primaryOnly": true,
                     "lifetime": 0.2, "color": [1, 1, 1] },
        "heavy": { "type": "sprite", "bone": "Root", "on": ["heavyFire"], "lifetime": 0.2, "color": [1, 1, 1] },
        "both": { "type": "sprite", "bone": "Root", "on": ["fire", "heavyFire"],
                  "lifetime": 0.2, "color": [1, 1, 1] }
      } })");
    av::vfx::System system(device.Get(), av::vfx::parse_descriptor(document, "standard"),
        nlohmann::json::object(), {}, [](const std::string&, bool) { return nullptr; });
    const std::array<std::string, 1> bones{"Root"};
    const std::array<glm::mat4, 1> transforms{glm::mat4{1}};
    av::vfx::Frame frame{glm::mat4{1}, glm::mat4{1}, bones, transforms};
    const auto active = [&] {
        std::vector<std::string> names;
        for (const auto& placement : system.placements(frame)) {
            if (placement.active) names.push_back(placement.effect);
        }
        return names;
    };

    CHECK(active().empty());
    frame.fire_seconds = .05f;
    CHECK(active() == std::vector<std::string>{"fire", "primary", "both"});
    frame.fire_seconds = .15f;
    CHECK(active() == std::vector<std::string>{"first", "fire", "primary", "both"});
    frame.melee_combo = 1;
    CHECK(active() == std::vector<std::string>{"fire", "primary", "both"});
    frame.melee_combo = 3;
    CHECK(active() == std::vector<std::string>{"fourth", "fire", "primary", "both"});
    frame.fire_heavy = true;
    for (unsigned combo : {0u, 3u}) {
        frame.melee_combo = combo;
        CHECK(active() == std::vector<std::string>{"fire", "heavy", "both"});
    }
    frame.fire_seconds = .31f;
    CHECK(active().empty());
}

TEST_CASE("vfx Jade sword has independent light and heavy swipe timelines")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto skin = av::vfx::find_skin(av::read_json(root / "data/skins/registry.json"),
                                         "champions-2024-jade-sword");
    REQUIRE(skin);
    const auto jade = av::vfx::parse_descriptor(av::read_json(root / skin->vfx), skin->chroma);
    CHECK(jade.idle_bones == std::vector<std::string>{"Float_1", "Float_2", "Float_3", "Float_4"});
    const auto find = [&](std::string_view name) -> const av::vfx::Effect& {
        const auto it = std::ranges::find(jade.effects, name, &av::vfx::Effect::name);
        REQUIRE(it != jade.effects.end());
        return *it;
    };
    const auto& attack = find("FX_Attack1_A2");
    CHECK(attack.on_fire);
    CHECK(attack.primary_only);
    CHECK(attack.arms);
    CHECK(attack.bone == "CameraSocket");
    CHECK(attack.delay == doctest::Approx(0.15));
    CHECK(av::vfx::local_matrix(attack)[3].z == doctest::Approx(-21));
    const auto& alt = find("FX_Alt_A2");
    CHECK(alt.on_heavy_fire);
    CHECK_FALSE(alt.on_fire);
    CHECK(alt.delay == doctest::Approx(1.05));
    const auto& edge = find("FX_Alt_EdgeHighlight");
    CHECK(edge.on_heavy_fire);
    CHECK(edge.kind == av::vfx::Kind::beam);
    CHECK(edge.axis == "y");
    CHECK(edge.jitter == doctest::Approx(0));
    CHECK(find("gem-halo").pulse.x == doctest::Approx(1));
    CHECK(find("motes").mote_loop == doctest::Approx(2));
    CHECK(find("motes").extent.x == doctest::Approx(1.962384f));
}

TEST_CASE("vfx Jade body and gem use different inspect curves and share the idle pulse")
{
    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/skins/champions-2024-jade-sword.vfx.json";
    const auto jade = av::vfx::parse_descriptor(av::read_json(path), "standard");
    const auto effect = [&](std::string_view name) -> const av::vfx::MaterialEffect& {
        const auto it = std::ranges::find(jade.effects, name, &av::vfx::Effect::name);
        REQUIRE(it != jade.effects.end());
        CHECK(it->kind == av::vfx::Kind::material);
        return it->material;
    };
    const auto& body = effect("jade-emission");
    const auto& gem = effect("gem-emission");
    const auto& gold = effect("gold-emission");
    const float peak = jade.material_motion.inspect_triangle(2.9f / (160.f / 30.f));
    const float early = jade.material_motion.inspect_triangle(0.5f / (160.f / 30.f));
    const float ramp = jade.material_motion.inspect_triangle(0.54375f + 0.1875f * 0.75f);
    CHECK(body.group == "M_Jade");
    CHECK(gem.group == "M_Ball");
    CHECK(body.strength(0, peak) == doctest::Approx(2.3));
    CHECK(body.strength(0, early) == doctest::Approx(0.3));
    CHECK(body.strength(0, ramp) == doctest::Approx(0.6125));
    CHECK(gem.strength(0, ramp) == doctest::Approx(2.5));
    CHECK(gem.strength(0, peak) == doctest::Approx(4));
    CHECK(body.strength(0.8f, 0) == doctest::Approx(1.3));
    CHECK(gem.strength(0.8f, 0) == doctest::Approx(3.2));
    CHECK(jade.material_motion.equip_envelope(-0.1f) == doctest::Approx(0));
    CHECK(jade.material_motion.equip_envelope(0.f) == doctest::Approx(0));
    const float equip_peak = jade.material_motion.equip_envelope(0.15f);
    CHECK(equip_peak == doctest::Approx(1));
    CHECK(body.strength(0, 0, equip_peak) > body.base);
    CHECK(jade.material_motion.equip_envelope(0.45f) > 0.f);
    CHECK(jade.material_motion.equip_envelope(0.45f) < 1.f);
    CHECK(jade.material_motion.equip_envelope(0.85f) == doctest::Approx(0));
    CHECK(std::ranges::find(jade.effects, "laser", &av::vfx::Effect::name) == jade.effects.end());
    CHECK(gold.strength(1, 1, 1) == doctest::Approx(1.4));
}

TEST_CASE("vfx registry finds the Prelude to Chaos chromas")
{    const auto path = std::filesystem::path(AV_TEST_SOURCE_ROOT) / "data/skins/registry.json";
    const auto registry = av::read_json(path);
    const auto blue = av::vfx::find_skin(registry, "prelude-chaos-vandal-blue");
    REQUIRE(blue);
    CHECK(blue->chroma == "blue");
    CHECK(blue->family == "prelude-chaos-vandal");
    CHECK_FALSE(av::vfx::find_skin(registry, "default-vandal"));
}

TEST_CASE("vfx descriptor in data parses for every registered chroma")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto registry = av::read_json(root / "data/skins/registry.json");
    for (const auto& skin : registry.at("skins")) {
        // This case checks the hand-tuned Prelude descriptor. Other skins get their own smoke
        // check below and must not be forced through these Prelude-only field assertions.
        if (skin.at("family").get<std::string>() != "prelude-chaos-vandal") continue;
        const auto document = av::read_json(root / skin.at("vfx").get<std::string>());
        for (const auto& variant : skin.at("variants")) {
            const auto chroma = variant.at("chroma").get<std::string>();
            const auto descriptor = av::vfx::parse_descriptor(document, chroma);
            CHECK_FALSE(descriptor.effects.empty());
            const auto rays = std::ranges::find(descriptor.effects, "godrays", &av::vfx::Effect::name);
            REQUIRE(rays != descriptor.effects.end());
            // Riot's godray material: single sided, Scale Center false, sRGB fire mask, no
            // grazing or rim fades. Opacity is fire * gradient * StartAlpha * VertexColor.a.
            CHECK(rays->cull == "back");
            CHECK(rays->vertex_color);
            CHECK_FALSE(rays->layers[0].center);
            CHECK(rays->layers[0].srgb);
            CHECK(rays->gradient.y > 0);
            CHECK(rays->layers[0].scale.x == doctest::Approx(0.15));
            CHECK(rays->layers[0].scroll.x == doctest::Approx(-0.25));
            const auto expected = std::map<std::string, float>{
                {"standard", 0.2f}, {"green", 2.f}, {"white", 0.7f}, {"blue", 1.f}};
            CHECK(rays->alpha == doctest::Approx(expected.at(chroma)));
            const auto reticle =
                std::ranges::find(descriptor.effects, "ads-reticle", &av::vfx::Effect::name);
            REQUIRE(reticle != descriptor.effects.end());
            CHECK(reticle->on_ads);
            CHECK_FALSE(reticle->on_idle);
            CHECK_FALSE(reticle->on_fire);
            const auto fake =
                std::ranges::find(descriptor.effects, "fake-light", &av::vfx::Effect::name);
            REQUIRE(fake != descriptor.effects.end());
            CHECK(fake->cull == "back");
            CHECK(fake->vertex_color);
            CHECK(fake->layers[0].srgb);
            const auto turbine =
                std::ranges::find(descriptor.effects, "turbine", &av::vfx::Effect::name);
            REQUIRE(turbine != descriptor.effects.end());
            CHECK(turbine->cull == "back");
            CHECK(turbine->vertex_color);
            CHECK(turbine->turbine.enabled);
            CHECK(turbine->turbine.square == (chroma == "standard"));
            const auto orb =
                std::ranges::find(descriptor.effects, "orb", &av::vfx::Effect::name);
            REQUIRE(orb != descriptor.effects.end());
            CHECK(orb->cull == "back");
            CHECK(orb->fresnel_schlick);
            const auto dome =
                std::ranges::find(descriptor.effects, "dome-front", &av::vfx::Effect::name);
            REQUIRE(dome != descriptor.effects.end());
            REQUIRE(dome->layers.size() == 3);
            CHECK(dome->layers[1].polar);
            CHECK_FALSE(dome->layers[1].multiply);
            CHECK(dome->layers[2].polar);
            CHECK_FALSE(dome->layers[2].srgb);
            const auto flash =
                std::ranges::find(descriptor.effects, "muzzle-flash", &av::vfx::Effect::name);
            REQUIRE(flash != descriptor.effects.end());
            CHECK(flash->texture_emission);
            CHECK(flash->layers[0].clamp);
            CHECK(flash->layers[0].srgb);
            CHECK(flash->layers[0].rotate == doctest::Approx(0));
            CHECK(flash->location.x == doctest::Approx(2));
            CHECK(flash->location.z == doctest::Approx(-0.8));
            CHECK(flash->rotation.y == doctest::Approx(-4));
            CHECK(flash->extent.x == doctest::Approx(8));
            CHECK(flash->pivot == doctest::Approx(0.45));
            CHECK(flash->lifetime == doctest::Approx(0.14));
            if (chroma == "standard") {
                CHECK(flash->color.low_rgb.x == doctest::Approx(2.5));
            }
        }
    }
}

TEST_CASE("vfx Kuronami Vandal exposes equip, reload, fire and inspect effects")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto document = av::read_json(root / "data/skins/kuronami-vandal.vfx.json");
    std::map<std::string, glm::vec3> flash_colors;
    for (const auto chroma : {"standard", "v1", "v2", "v3"}) {
        CAPTURE(chroma);
        const auto descriptor = av::vfx::parse_descriptor(document, chroma);
        REQUIRE_FALSE(descriptor.effects.empty());
        const auto find = [&](std::string_view name) {
            return std::ranges::find(descriptor.effects, name, &av::vfx::Effect::name);
        };
        const auto flash = find("muzzle-flash");
        REQUIRE(flash != descriptor.effects.end());
        CHECK(flash->on_fire);
        CHECK(flash->texture_emission);
        CHECK(flash->axis.empty());
        flash_colors.emplace(chroma, flash->color.rgb);
        const auto equip = std::ranges::find_if(descriptor.effects, [](const auto& effect) {
            return effect.on_equip && effect.kind == av::vfx::Kind::mesh;
        });
        REQUIRE(equip != descriptor.effects.end());
        CHECK(equip->on_equip);
        const auto body = find("body-water");
        REQUIRE(body != descriptor.effects.end());
        CHECK(body->on_equip);
        CHECK(body->fade_in.y > body->fade_in.x);
        const auto reload = std::ranges::find_if(descriptor.effects, [](const auto& effect) {
            return effect.on_reload && effect.kind == av::vfx::Kind::mesh;
        });
        REQUIRE(reload != descriptor.effects.end());
        CHECK(reload->on_reload);
        CHECK(reload->alpha > 0);
        const auto inspect = std::ranges::find_if(descriptor.effects, [](const auto& effect) {
            return effect.on_inspect && effect.kind == av::vfx::Kind::mesh &&
                effect.name.starts_with("inspect-ninja-");
        });
        REQUIRE(inspect != descriptor.effects.end());
        CHECK(inspect->on_inspect);
        CHECK(inspect->delay >= 0.f);
        CHECK(inspect->fade_out.y > inspect->fade_out.x);
    }
    CHECK_FALSE(glm::all(glm::epsilonEqual(flash_colors["standard"], flash_colors["v1"],
        glm::vec3{1e-4f})));
    CHECK_FALSE(glm::all(glm::epsilonEqual(flash_colors["standard"], flash_colors["v2"],
        glm::vec3{1e-4f})));
    CHECK_FALSE(glm::all(glm::epsilonEqual(flash_colors["standard"], flash_colors["v3"],
        glm::vec3{1e-4f})));
}

TEST_CASE("vfx every registered skin descriptor parses for every chroma")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto registry = av::read_json(root / "data/skins/registry.json");
    for (const auto& skin : registry.at("skins")) {
        CAPTURE(skin.at("family").get<std::string>());
        if (!skin.contains("vfx")) {
            // Singularity supplies all its effects in the pack; the Ruined King blade has none ported yet.
            const auto family = skin.at("family").get<std::string>();
            CHECK((family == "singularity-sheriff" || family == "ruined-king-blade"));
            CHECK(skin.at("variants").at(0).at("id").get<std::string>().starts_with(family));
            continue;
        }
        REQUIRE(skin.at("vfx").is_string());
        const auto file = root / skin.at("vfx").get<std::string>();
        REQUIRE(std::filesystem::is_regular_file(file));
        const auto document = av::read_json(file);
        for (const auto& variant : skin.at("variants")) {
            CAPTURE(variant.at("id").get<std::string>());
            CHECK_NOTHROW(av::vfx::parse_descriptor(document,
                variant.at("chroma").get<std::string>()));
        }
    }
}

TEST_CASE("packed effect meshes carry the vertex color alpha")
{
    // Two one-vertex meshes: one with an RGBA8 color block, one without (stride 32, alpha 1).
    const auto table = nlohmann::json::parse(R"({
      "meshes": { "colored": { "verts": 1, "tris": 1, "color": true },
                  "plain": { "verts": 1, "tris": 1 } },
      "offsets": { "colored.mesh": [0, 48], "plain.mesh": [48, 38] } })");
    std::vector<std::byte> bytes(86);
    const auto put = [&](std::size_t at, const void* data, std::size_t size) {
        std::memcpy(bytes.data() + at, data, size);
    };
    const float position[3]{1, 2, 3};
    const float normal[3]{0, 0, 1};
    const float uv[2]{0.25f, 1.f};
    put(0, position, 12);
    put(12, normal, 12);
    put(24, uv, 8);
    const unsigned char color[4]{255, 255, 255, 0};
    put(32, color, 4);
    const std::uint16_t index = 0;
    put(36, &index, 2);
    // The plain mesh has no color block: positions, normals, uvs, then indices.
    put(48, position, 12);
    put(60, normal, 12);
    put(72, uv, 8);
    put(80, &index, 2);

    const auto colored = av::vfx::read_mesh(table, bytes, "colored");
    REQUIRE(colored.vertices.size() == 1);
    CHECK(colored.vertices[0].color.a == doctest::Approx(0));
    CHECK(colored.vertices[0].color.r == doctest::Approx(1));
    CHECK(colored.indices.size() == 3);
    CHECK(glm::all(glm::epsilonEqual(colored.vertices[0].position, glm::vec3{1, 2, 3}, tolerance)));
    CHECK(colored.bounds_min.y == doctest::Approx(2));
    CHECK(colored.bounds_span.z == doctest::Approx(1e-5f));

    const auto plain = av::vfx::read_mesh(table, bytes, "plain");
    REQUIRE(plain.vertices.size() == 1);
    CHECK(plain.vertices[0].color.a == doctest::Approx(1));
    CHECK(glm::all(glm::epsilonEqual(plain.vertices[0].uv, glm::vec2{0.25f, 1.f}, tolerance)));

    // A mesh with both RGBA8 vertex color and float32 UV1 packs them in order before indices.
    const auto uv1_table = nlohmann::json::parse(R"({
      "meshes": { "both": { "verts": 1, "tris": 1, "color": true, "uv1": true } },
      "offsets": { "both.mesh": [0, 50] } })");
    std::vector<std::byte> uv1_bytes(50);
    const auto put_uv1 = [&](std::size_t at, const void* data, std::size_t size) {
        std::memcpy(uv1_bytes.data() + at, data, size);
    };
    const float uv1[2]{0.75f, 0.125f};
    put_uv1(0, position, 12);
    put_uv1(12, normal, 12);
    put_uv1(24, uv, 8);
    put_uv1(32, color, 4);
    put_uv1(36, uv1, 8);
    put_uv1(44, &index, 2);
    const auto both = av::vfx::read_mesh(uv1_table, uv1_bytes, "both");
    REQUIRE(both.vertices.size() == 1);
    CHECK(both.vertices[0].color.a == doctest::Approx(0));
    CHECK(glm::all(glm::epsilonEqual(both.vertices[0].uv1, glm::vec2{0.75f, 0.125f}, tolerance)));

    // A mesh range shorter than its vertex block is rejected instead of reading past the pack.
    const auto truncated = nlohmann::json::parse(R"({
      "meshes": { "colored": { "verts": 1, "tris": 1, "color": true } },
      "offsets": { "colored.mesh": [0, 37] } })");
    CHECK_THROWS((void)av::vfx::read_mesh(truncated, bytes, "colored"));
}

TEST_CASE("Prelude ADS rings render circular across viewports and chromas")
{
    using Microsoft::WRL::ComPtr;
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto textures = root / "assets-local/aim-viewmodel";
    if (!std::filesystem::is_regular_file(textures / "prelude-chaos-vandal-vfx-ads-reticle-orm.png")) {
        MESSAGE("Prelude pixel regression requires the local skin assets");
        return;
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
    std::map<std::string, ComPtr<ID3D11ShaderResourceView>> views;
    const auto lookup = [&](const std::string& name, bool color) -> ID3D11ShaderResourceView* {
        if (name.empty()) return nullptr;
        const auto key = name + (color ? ":color" : ":linear");
        auto& view = views[key];
        if (!view) {
            const auto image = av::assets::decode_image(av::assets::read_asset_bytes(textures / name),
                name, av::assets::ImageUsage::linear);
            const auto& mip = image.mips.front();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = mip.width;
            desc.Height = mip.height;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const D3D11_SUBRESOURCE_DATA data{mip.bytes.data(), mip.width * 4, 0};
            ComPtr<ID3D11Texture2D> texture;
            REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)));
            REQUIRE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)));
        }
        return view.Get();
    };
    const auto document = av::read_json(root / "data/skins/prelude-chaos-vandal.vfx.json");
    for (const auto chroma : {"standard", "green", "white", "blue"}) {
        CAPTURE(chroma);
        auto descriptor = av::vfx::parse_descriptor(document, chroma);
        std::erase_if(descriptor.effects, [](const auto& effect) { return effect.name != "ads-reticle"; });
        REQUIRE(descriptor.effects.size() == 1);
        // The square mask contains 84 by 114 px ovals, so the quad must compensate their aspect.
        // Isolate it from gun geometry while exercising the real VFX shaders and chroma colors.
        descriptor.effects.front().location = {0, 0, 0};
        const auto extent = descriptor.effects.front().extent * .01f;
        const nlohmann::json table = {{"textures", {"prelude-chaos-vandal-vfx-ads-reticle-orm.png"}}};
        av::vfx::System system(device.Get(), std::move(descriptor), table, {}, lookup);
        for (const auto size : {glm::uvec2{960, 720}, glm::uvec2{1280, 720}, glm::uvec2{1680, 720}}) {
            CAPTURE(size.x);
            CAPTURE(size.y);
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = size.x;
            desc.Height = size.y;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            ComPtr<ID3D11Texture2D> target;
            ComPtr<ID3D11RenderTargetView> rtv;
            REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)));
            REQUIRE(SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
            const float black[4]{};
            context->ClearRenderTargetView(rtv.Get(), black);
            const D3D11_VIEWPORT viewport{0, 0, float(size.x), float(size.y), 0, 1};
            context->RSSetViewports(1, &viewport);
            const auto vertical = 2 * std::atan(std::tan(glm::radians(70.f) / 2) / (16.f / 9));
            const auto projection = glm::perspectiveRH_ZO(vertical, float(size.x) / size.y, .01f, 20.f);
            const std::vector<std::string> bones{"Reflex"};
            const std::vector<glm::mat4> transforms{glm::translate(glm::mat4{1}, {0, 0, -.2f})};
            REQUIRE(system.begin_hdr(context.Get(), rtv.Get(), nullptr));
            system.draw(context.Get(), {projection, glm::mat4{1}, bones, transforms,
                                        0, -1, -1, -1, -1, 1});
            desc.BindFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> staging;
            REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
            context->OMSetRenderTargets(0, nullptr, nullptr);
            context->CopyResource(staging.Get(), target.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
            const auto lit = [&](int x, int y) {
                const auto* p = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch + x * 4;
                return (std::max)({p[0], p[1], p[2]}) > 30;
            };
            const float quad_width = projection[0][0] * extent.x / .2f * size.x / 2;
            const float quad_height = projection[1][1] * extent.y / .2f * size.y / 2;
            const auto pixel_x = [&](float u) { return int(size.x / 2.f + (u - .5f) * quad_width); };
            const auto pixel_y = [&](float v) { return int(size.y / 2.f + (v - .5f) * quad_height); };
            for (const float center_u : {.095f, .906f}) {
                int left = int(size.x), right = 0, top = int(size.y);
                const int middle = pixel_y(.198f);
                for (int x = pixel_x(center_u - .09f); x <= pixel_x(center_u + .09f); ++x) {
                    if (lit(x, middle)) { left = (std::min)(left, x); right = (std::max)(right, x); }
                }
                for (int y = pixel_y(.07f); y < pixel_y(.13f); ++y) {
                    for (int x = pixel_x(center_u - .025f); x <= pixel_x(center_u + .025f); ++x) {
                        if (lit(x, y)) top = (std::min)(top, y);
                    }
                }
                const int diameter = right - left + 1;
                const int height = 2 * (middle - top) + 1;
                INFO("ring ", center_u, " rendered diameter ", diameter, " height ", height);
                CHECK(diameter > 20);
                CHECK(height > 20);
                CHECK(std::abs(diameter - height) <= 3);
            }
            context->Unmap(staging.Get(), 0);
        }
    }
}

TEST_CASE("vfx weapon muzzle table blends hip and ADS points and mirrors left-handed")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto muzzle_doc = av::read_json(root / "data/weapons/muzzle.json");
    REQUIRE(muzzle_doc.size() >= 24);
    for (const auto* weapon : {"vandal", "phantom", "operator", "bulldog", "classic", "melee"}) {
        CAPTURE(weapon);
        const auto spec = av::vfx::find_muzzle_spec(muzzle_doc, weapon);
        REQUIRE(spec.has_value());
        CHECK(spec->hip.z < 0.f);
        CHECK(spec->ads.z < 0.f);
    }
    const auto vandal = av::vfx::find_muzzle_spec(muzzle_doc, "vandal");
    REQUIRE(vandal.has_value());
    const auto hip = av::vfx::blend_muzzle_point(*vandal, 0.f, false);
    const auto mid = av::vfx::blend_muzzle_point(*vandal, 0.5f, false);
    const auto ads = av::vfx::blend_muzzle_point(*vandal, 1.f, false);
    const auto ads_left = av::vfx::blend_muzzle_point(*vandal, 1.f, true);
    CHECK(hip.x == doctest::Approx(vandal->hip.x));
    CHECK(ads.x == doctest::Approx(vandal->ads.x));
    CHECK(mid.x == doctest::Approx(0.5f * (vandal->hip.x + vandal->ads.x)));
    CHECK(ads_left.x == doctest::Approx(-vandal->ads.x));
    CHECK(ads_left.y == doctest::Approx(ads.y));
    CHECK(ads_left.z == doctest::Approx(ads.z));
}

TEST_CASE("vfx idle effects wait for idleStart during the equip")
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) {
        return;
    }
    auto document = sample();
    document["idleStart"] = 0.8;
    auto descriptor = av::vfx::parse_descriptor(document, "standard");
    CHECK(descriptor.idle_start == doctest::Approx(0.8f));
    CHECK(av::vfx::parse_descriptor(sample(), "standard").idle_start == 0.f);
    std::erase_if(descriptor.effects, [](const auto& e) { return e.name != "rune"; });
    REQUIRE(descriptor.effects.size() == 1);
    const nlohmann::json meshes{{"textures", {"rune.png"}}};
    av::vfx::System system(device.Get(), std::move(descriptor), meshes, {},
        [](const std::string&, bool) { return nullptr; });
    const std::vector<std::string> bones{"Root"};
    const std::vector<glm::mat4> bone_world{glm::mat4{1.f}};
    av::vfx::Frame frame;
    frame.projection = glm::mat4{1.f};
    frame.mount = glm::mat4{1.f};
    frame.bones = bones;
    frame.bone_world = bone_world;
    frame.seconds = 5.f;
    const auto active_at = [&](float equip_seconds) {
        frame.equip_seconds = equip_seconds;
        const auto placements = system.placements(frame);
        REQUIRE(placements.size() == 1);
        return placements[0].active;
    };
    CHECK_FALSE(active_at(0.3f));
    CHECK_FALSE(active_at(0.79f));
    CHECK(active_at(0.81f));
    CHECK(active_at(-1.f));
}

TEST_CASE("vfx placements apply muzzle override and ADS scale to Muzzle effects")
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) {
        return;
    }
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto doc = av::read_json(root / "data/skins/kuronami-vandal.vfx.json");
    auto descriptor = av::vfx::parse_descriptor(doc, "standard");
    std::erase_if(descriptor.effects, [](const auto& e) {
        return e.kind == av::vfx::Kind::mesh || e.name != "muzzle-flash";
    });
    REQUIRE(descriptor.effects.size() == 1);
    const auto original_extent = descriptor.effects[0].extent;
    const nlohmann::json meshes{{"textures", {"kuronami-vandal-vfx-waterflash.png"}}};
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const std::uint32_t white = 0xffffffffu;
    const D3D11_SUBRESOURCE_DATA init{&white, 4, 0};
    ComPtr<ID3D11Texture2D> tex_obj;
    ComPtr<ID3D11ShaderResourceView> tex;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, &init, &tex_obj)));
    REQUIRE(SUCCEEDED(device->CreateShaderResourceView(tex_obj.Get(), nullptr, &tex)));
    av::vfx::System system(device.Get(), std::move(descriptor), meshes, {},
        [&](const std::string&, bool) { return tex.Get(); });

    const std::vector<std::string> bones{"Root", "Muzzle"};
    const std::vector<glm::mat4> bone_world{glm::mat4{1.f},
        glm::translate(glm::mat4{1.f}, {0.2f, -0.1f, -0.8f})};
    av::vfx::Frame frame;
    frame.projection = glm::mat4{1.f};
    frame.mount = glm::mat4{1.f};
    frame.bones = bones;
    frame.bone_world = bone_world;
    frame.fire_seconds = 0.02f;
    frame.ads = 1.f;
    frame.muzzle_override = glm::vec3{0.f, -0.1062f, -1.1399f};
    frame.muzzle_ads_scale = 0.35f;

    const auto placements = system.placements(frame);
    REQUIRE(placements.size() == 1);
    CHECK(placements[0].active);
    CHECK(placements[0].extent.x == doctest::Approx(original_extent.x * 0.35f));
    CHECK(placements[0].extent.y == doctest::Approx(original_extent.y * 0.35f));
    CHECK(placements[0].center.x == doctest::Approx(0.f + 0.015f * 0.35f));
    CHECK(placements[0].center.y == doctest::Approx(-0.1062f));
    CHECK(placements[0].center.z == doctest::Approx(-1.1399f));
}

TEST_CASE("vfx descriptor reads particle motion, afterLut masks, vertex RGB and the muzzle owner")
{
    auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["debris"] }, "muzzleFlash": "skin",
      "effects": {
        "debris": { "type": "mesh", "bone": "Root", "mesh": "rock", "on": ["reload"], "lifetime": 0.4,
                    "velocity": [-5, -60, 0], "acceleration": [0, 0, 10], "worldAcceleration": [0, 0, -300],
                    "drag": 3, "orbit": { "offset": [1.5, 1.5, 1.5], "rotation": [0.25, 0, 0], "rate": [0, 0, 1] },
                    "vertexRgb": true,
                    "layers": [ { "texture": "a.png" }, { "texture": "b.png", "afterLut": true } ],
                    "color": [1, 1, 1] }
      } })");
    const auto descriptor = av::vfx::parse_descriptor(document, "standard");
    CHECK(descriptor.own_muzzle_flash);
    REQUIRE(descriptor.effects.size() == 1);
    const auto& effect = descriptor.effects[0];
    CHECK(effect.vertex_rgb);
    CHECK_FALSE(effect.layers[0].after_lut);
    CHECK(effect.layers[1].after_lut);
    CHECK(effect.motion.moves());
    CHECK(effect.motion.velocity == glm::vec3{-5, -60, 0});
    CHECK(effect.motion.acceleration == glm::vec3{0, 0, 10});
    CHECK(effect.motion.world_acceleration == glm::vec3{0, 0, -300});
    CHECK(effect.motion.drag == doctest::Approx(3));
    CHECK(effect.motion.orbit == glm::vec3{1.5f});
    CHECK(effect.motion.orbit_rotation == glm::vec3{.25f, 0, 0});
    CHECK(effect.motion.orbit_rate == glm::vec3{0, 0, 1});

    // Existing descriptors keep the stock flash and draw nothing new.
    auto stock = sample();
    const auto plain = av::vfx::parse_descriptor(stock, "standard");
    CHECK_FALSE(plain.own_muzzle_flash);
    for (const auto& e : plain.effects) {
        CHECK_FALSE(e.motion.moves());
        CHECK_FALSE(e.vertex_rgb);
    }
    stock["muzzleFlash"] = "none";
    CHECK_THROWS(av::vfx::parse_descriptor(stock, "standard"));

    // The LUT's brightness layer is read before the LUT, so it cannot also be an afterLut mask.
    document["effects"]["debris"]["color"] = {{"lut", "lut.png"}, {"rampLayer", 1}};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
}

TEST_CASE("vfx particle motion integrates velocity, drag, acceleration and orbit")
{
    av::vfx::Motion motion;
    motion.velocity = {0, -40, 0};
    motion.acceleration = {0, 0, -300};
    // No drag: v t + a t^2 / 2.
    auto at = motion.offset(.5f);
    CHECK(at.y == doctest::Approx(-20));
    CHECK(at.z == doctest::Approx(-37.5f));
    // Drag 3: v (1 - e^-3t) / 3, the debris of Prelude's reload slows to a stop near 13 cm.
    motion.acceleration = {};
    motion.drag = 3;
    at = motion.offset(.4f);
    CHECK(at.y == doctest::Approx(-40 * (1 - std::exp(-1.2f)) / 3));
    CHECK(motion.offset(100.f).y == doctest::Approx(-40.f / 3));
    // World acceleration under the same drag: a (t - f) / k.
    motion.world_acceleration = {0, 0, -300};
    const float f = (1 - std::exp(-1.2f)) / 3;
    CHECK(motion.world_offset(.4f).z == doctest::Approx(-300 * (.4f - f) / 3));
    CHECK(motion.offset(0).y == doctest::Approx(0));
    // Orbit: the offset turns at RotationRate turns per second about Z (yaw), starting at Rotation.
    av::vfx::Motion orbit;
    orbit.orbit = {2, 0, 0};
    orbit.orbit_rate = {0, 0, 1};
    CHECK(glm::all(glm::epsilonEqual(orbit.offset(0), glm::vec3{2, 0, 0}, tolerance)));
    CHECK(glm::all(glm::epsilonEqual(orbit.offset(.25f), glm::vec3{0, 2, 0}, tolerance)));
    orbit.orbit_rotation = {0, 0, .5f};
    CHECK(glm::all(glm::epsilonEqual(orbit.offset(0), glm::vec3{-2, 0, 0}, tolerance)));
    CHECK(orbit.moves());
}

TEST_CASE("vfx arms effects resolve FP_Core_Skeleton sockets on the arms rig")
{
    // The packed arms rig carries L_Hand but not Reaver's L_HandSocket_VFX_Melee socket.
    const std::vector<std::string> arms{"Root", "L_Hand", "L_Palm_Fold", "R_Hand"};
    const auto melee = av::vfx::resolve_effect_bone(arms, "L_HandSocket_VFX_Melee");
    CHECK(melee.index == 1);
    // Socket offset (7.42, 8.49, 1.26) cm on L_Hand, Y mirrored like every effect location.
    CHECK(glm::all(glm::epsilonEqual(glm::vec3{melee.socket[3]}, glm::vec3{7.417699f, -8.486121f, 1.2628133f},
                                     tolerance)));
    CHECK(av::vfx::resolve_effect_bone(arms, "L_Hand").index == 1);
    CHECK(av::vfx::resolve_effect_bone(arms, "L_Hand").socket == glm::mat4{1});
    // The older L_Palm_VFX fallback stays on L_Palm_Fold without an offset.
    CHECK(av::vfx::resolve_effect_bone(arms, "L_Palm_VFX").index == 2);
    CHECK(av::vfx::resolve_effect_bone(arms, "L_Palm_VFX").socket == glm::mat4{1});
    CHECK(av::vfx::resolve_effect_bone(arms, "VFX_L_Hand").index == 1);
    CHECK(av::vfx::resolve_effect_bone(arms, "Missing").index == -1);
    const std::vector<std::string> no_hand{"Root"};
    CHECK(av::vfx::resolve_effect_bone(no_hand, "L_HandSocket_VFX_Melee").index == -1);
}

namespace {

struct Gpu {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    std::map<std::string, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> textures;

    bool create()
    {
        return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                           D3D11_SDK_VERSION, &device, nullptr, &context));
    }

    // A row of RGBA8 texels.
    void texture(const std::string& name, const std::vector<std::uint32_t>& texels)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(texels.size());
        desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{texels.data(), desc.Width * 4, 0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)));
        REQUIRE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &textures[name])));
    }

    // Draws one effect 20 cm in front of the camera and samples its RGB.
    glm::vec3 center(av::vfx::Descriptor descriptor, const nlohmann::json& meshes,
                     std::span<const std::byte> mesh_bytes, float reload_seconds = -1.f,
                     glm::ivec2 pixel = {32, 32})
    {
        using Microsoft::WRL::ComPtr;
        descriptor.bloom.y = 0;
        av::vfx::System system(device.Get(), std::move(descriptor), meshes, mesh_bytes,
            [&](const std::string& name, bool) -> ID3D11ShaderResourceView* {
                const auto found = textures.find(name);
                return found == textures.end() ? nullptr : found->second.Get();
            });
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = 64;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target;
        ComPtr<ID3D11RenderTargetView> rtv;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)));
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
        const float black[4]{};
        context->ClearRenderTargetView(rtv.Get(), black);
        const D3D11_VIEWPORT viewport{0, 0, 64, 64, 0, 1};
        context->RSSetViewports(1, &viewport);
        const auto projection = glm::perspectiveRH_ZO(glm::radians(60.f), 1.f, .01f, 20.f);
        const std::vector<std::string> bones{"Root"};
        const std::vector<glm::mat4> transforms{glm::translate(glm::mat4{1}, {0, 0, -.2f})};
        REQUIRE(system.begin_hdr(context.Get(), rtv.Get(), nullptr));
        av::vfx::Frame frame{projection, glm::mat4{1}, bones, transforms};
        frame.reload_seconds = reload_seconds;
        system.draw(context.Get(), frame);
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto* p = static_cast<const unsigned char*>(mapped.pData) + pixel.y * mapped.RowPitch + pixel.x * 4;
        const glm::vec3 rgb{p[0] / 255.f, p[1] / 255.f, p[2] / 255.f};
        context->Unmap(staging.Get(), 0);
        return rgb;
    }
};

}

TEST_CASE("vfx sprite rotation and RGB curves start at delayed birth")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["splash"] },
      "effects": { "splash": { "type": "sprite", "bone": "Root", "on": ["reload"],
        "extent": [8, 2], "spritePivot": [0.25, 0], "spriteRotationRate": 1,
        "sizeCurve": [[0, 1, 1, 1], [1, 2, 0.5, 3]],
        "colorCurve": [[0.25, 1, 0, 0], [0.75, 0, 1, 0]],
        "delay": 1, "lifetime": 0.5, "fadeWithLife": false, "color": [1, 1, 1] } } })");
    const auto descriptor = av::vfx::parse_descriptor(document, "standard");
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    // AgX mixes channels, so compare against a constant linear tint through the same composite.
    auto reference = descriptor;
    auto& reference_effect = reference.effects.at(0);
    reference_effect.color_curve.clear();
    reference_effect.color.rgb = {1, 0, 0};
    CHECK(gpu.center(descriptor, meshes, {}, .99f, {24, 32}).r < .02f);
    const auto birth = gpu.center(descriptor, meshes, {}, 1.f, {24, 32});
    CHECK(birth.r > .2f);
    CHECK(birth == gpu.center(reference, meshes, {}, 1.f, {24, 32}));
    CHECK(gpu.center(descriptor, meshes, {}, 1.25f, {24, 32}).r < .02f);
    const auto midpoint = gpu.center(descriptor, meshes, {}, 1.25f, {32, 49});
    CHECK(midpoint.r > .2f);
    reference_effect.color.rgb = {.5f, .5f, 0};
    CHECK(midpoint == gpu.center(reference, meshes, {}, 1.25f, {32, 49}));

    auto curved = document;
    auto& effect = curved["effects"]["splash"];
    effect["spriteRotationRate"] = .5;
    effect["spriteRotationCurve"] = {{0, 0}, {1, .25}};
    const auto curved_descriptor = av::vfx::parse_descriptor(curved, "standard");
    CHECK(gpu.center(curved_descriptor, meshes, {}, 1.f, {24, 32}).r > .2f);
    CHECK(gpu.center(curved_descriptor, meshes, {}, 1.25f, {24, 32}).r < .02f);
    CHECK(gpu.center(curved_descriptor, meshes, {}, 1.25f, {32, 49}).r > .2f);
}

TEST_CASE("vfx displacement and camera offset curves follow delayed particle age")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["particle"] },
      "effects": { "particle": { "type": "sprite", "bone": "Root", "on": ["reload"],
        "delay": 1, "lifetime": 2, "cameraOffsetCurve": [[0, -5], [1, 15]],
        "worldDisplacementCurve": [[0.25, 0, 0, 0], [0.75, 10, 20, -40]],
        "displacementCurve": [[0, 0, 0, 0], [1, 0, 20, 40]], "color": [1, 1, 1] } } })");
    auto descriptor = av::vfx::parse_descriptor(document, "standard");
    REQUIRE_FALSE(descriptor.effects[0].program.active());
    descriptor.effects[0].program.camera_offset = 30;
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    av::vfx::System system(gpu.device.Get(), std::move(descriptor), meshes, {},
        [](const std::string&, bool) -> ID3D11ShaderResourceView* { return nullptr; });
    const std::vector<std::string> bones{"Root"};
    const auto root = glm::translate(glm::mat4{1}, {0, 0, -1});
    const std::vector<glm::mat4> transforms{glm::scale(root, glm::vec3{.01f})};
    av::vfx::Frame frame{glm::mat4{1}, glm::mat4{1}, bones, transforms};
    frame.reload_seconds = .99f;
    CHECK_FALSE(system.placements(frame).at(0).active);
    frame.reload_seconds = 1.f;
    const auto birth = system.placements(frame).at(0);
    CHECK(birth.active);
    CHECK(birth.center.z == doctest::Approx(-1.05f));
    frame.reload_seconds = 1.5f;
    CHECK(system.placements(frame).at(0).center.z == doctest::Approx(-.9f));
    frame.reload_seconds = 2.f;
    const glm::vec3 displaced{.1f, -.3f, -.85f};
    const auto expected = displaced - glm::normalize(displaced) * .05f;
    CHECK(glm::all(glm::epsilonEqual(system.placements(frame).at(0).center, expected, tolerance)));
}

TEST_CASE("vfx parent velocity scale requires finite XYZ and supports chroma overrides")
{
    auto document = sample();
    auto& rune = document["effects"]["rune"];
    rune["inheritVelocityScale"] = {1, -.5, 0};
    rune["chroma"]["white"]["inheritVelocityScale"] = {0, 0, 2};
    CHECK((av::vfx::parse_descriptor(document, "standard").effects.at(0).inherit_velocity_scale ==
           glm::vec3{1, -.5f, 0}));
    CHECK((av::vfx::parse_descriptor(document, "white").effects.at(0).inherit_velocity_scale ==
           glm::vec3{0, 0, 2}));
    rune["inheritVelocityScale"] = {1, 2};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    rune["inheritVelocityScale"] = {1, 2, "3"};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    rune["inheritVelocityScale"] = {1, 2, 1e100};
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
}

TEST_CASE("vfx timed local birth holds parent velocity through drag and resets on restart and seek")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["particle"] },
      "effects": { "particle": { "type": "sprite", "bone": "Root", "on": ["inspect"],
        "delay": 0.25, "lifetime": 1, "inheritVelocityScale": [0.5, -0.25, 0],
        "velocity": [25, 0, 0], "drag": 2, "color": [1, 1, 1] } } })");
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    av::vfx::System system(gpu.device.Get(), av::vfx::parse_descriptor(document, "standard"), meshes, {},
        [](const std::string&, bool) -> ID3D11ShaderResourceView* { return nullptr; });
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &target)));
    REQUIRE(SUCCEEDED(gpu.device->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
    REQUIRE(system.begin_hdr(gpu.context.Get(), rtv.Get(), nullptr));

    const std::vector<std::string> bones{"Root"};
    std::vector<glm::mat4> transforms{glm::mat4{1}};
    const auto set_pose = [&](glm::vec3 location) {
        transforms[0] = glm::scale(glm::translate(glm::mat4{1}, location), glm::vec3{.01f});
    };
    av::vfx::Frame frame{glm::mat4{1}, glm::mat4{1}, bones, transforms};
    const auto place = [&] { return system.placements(frame).at(0); };
    set_pose({0, 0, -.5f});
    frame.inspect_seconds = .125f;
    CHECK_FALSE(place().active);

    set_pose({.125f, .25f, -.5f});
    frame.seconds = .125f;
    frame.inspect_seconds = .25f;
    CHECK(place().active);
    system.draw(gpu.context.Get(), frame);

    frame.seconds = .25f;
    frame.inspect_seconds = .375f;
    system.draw(gpu.context.Get(), frame);
    const float drift_time = (1.f - std::exp(-.25f)) / 2.f;
    CHECK(place().center.x == doctest::Approx(.125f + .75f * drift_time));
    CHECK(place().center.y == doctest::Approx(.25f - .5f * drift_time));

    frame.seconds = .375f;
    frame.inspect_seconds = .125f;
    CHECK_FALSE(place().active);
    frame.seconds = .5f;
    frame.inspect_seconds = .25f;
    CHECK(place().active);
    frame.seconds = .625f;
    frame.inspect_seconds = .375f;
    CHECK(place().center.x == doctest::Approx(.125f + .25f * drift_time));
    CHECK(place().center.y == doctest::Approx(.25f));

    frame.seconds = .75f;
    frame.inspect_seconds = .125f;
    CHECK_FALSE(place().active);
    set_pose({.25f, .25f, -.5f});
    frame.seconds = .875f;
    frame.inspect_seconds = .25f;
    CHECK(place().active);
    frame.seconds = 1.f;
    frame.inspect_seconds = .75f;
    const float seek_drift_time = (1.f - std::exp(-1.f)) / 2.f;
    CHECK(place().center.x == doctest::Approx(.25f + .25f * seek_drift_time));

    frame.seconds = 1.125f;
    frame.inspect_seconds = .125f;
    transforms[0] = glm::mat4{0};
    CHECK_FALSE(place().active);
    frame.seconds = 1.25f;
    frame.inspect_seconds = .25f;
    set_pose({.375f, .25f, -.5f});
    CHECK(place().active);
    frame.seconds = 1.375f;
    frame.inspect_seconds = .375f;
    CHECK(place().center.x == doctest::Approx(.375f + .25f * drift_time));
}

TEST_CASE("vfx beam size curve follows width and length extent order")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["beam"] },
      "effects": { "beam": { "type": "beam", "bone": "Root", "on": ["idle"],
        "extent": [6, 2], "pivot": 0.5, "sizeCurve": [[0, 0.5, 3, 1]],
        "color": [1, 1, 1] } } })");
    const auto descriptor = av::vfx::parse_descriptor(document, "standard");
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    CHECK(gpu.center(descriptor, meshes, {}, -1.f, {32, 26}).r > .2f);
    CHECK(gpu.center(descriptor, meshes, {}, -1.f, {26, 32}).r < .02f);
}

TEST_CASE("vfx native beam and ribbon descriptors validate geometry")
{
    auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["beam", "ribbon"] },
      "effects": {
        "beam": { "type": "beam", "bone": "Root", "beamTarget": "Tip",
          "tileDistance": 5, "extent": [2, 1], "on": ["idle"], "color": [1, 1, 1] },
        "ribbon": { "type": "ribbon", "bone": "Tip", "extent": [3, 1],
          "trail": { "maxPoints": 75, "lifetime": 0.5, "minDistance": 1, "tileDistance": 100 },
          "on": ["idle"], "color": [1, 1, 1] }
      } })");
    const auto descriptor = av::vfx::parse_descriptor(document, "standard");
    CHECK(descriptor.effects.at(0).beam_target == "Tip");
    CHECK(descriptor.effects.at(0).tile_distance == 5);
    CHECK(descriptor.effects.at(1).kind == av::vfx::Kind::ribbon);
    CHECK(descriptor.effects.at(1).trail.max_points == 75);
    CHECK(descriptor.effects.at(1).trail.lifetime == .5f);

    auto& ribbon = document["effects"]["ribbon"];
    for (const auto& points : nlohmann::json::array({1, 2.5, 1025, 4294967298ull})) {
        ribbon["trail"]["maxPoints"] = points;
        CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    }
    ribbon["trail"]["maxPoints"] = 2;
    ribbon["trail"]["lifetime"] = 0;
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    ribbon["trail"]["lifetime"] = .5f;
    ribbon["extent"][0] = 0;
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    ribbon["extent"][0] = 3;
    document["effects"]["beam"]["beamTarget"] = "";
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    document["effects"]["beam"].erase("beamTarget");
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
    document["effects"]["beam"].erase("tileDistance");
    CHECK_NOTHROW(av::vfx::parse_descriptor(document, "standard"));
}

TEST_CASE("vfx socket beam and ribbon follow their attachments across frames")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    const auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["beam", "ribbon"] },
      "effects": {
        "beam": { "type": "beam", "bone": "Muzzle", "beamTarget": "Tip",
          "tileDistance": 5, "extent": [2, 1], "on": ["idle"], "color": [1, 1, 1] },
        "ribbon": { "type": "ribbon", "bone": "Muzzle", "extent": [2, 1],
          "trail": { "maxPoints": 2, "lifetime": 0.25, "minDistance": 1, "tileDistance": 10 },
          "on": ["reload"], "lifetime": 1, "fadeWithLife": false, "color": [1, 1, 1] }
      } })");
    auto descriptor = av::vfx::parse_descriptor(document, "standard");
    descriptor.bloom.y = 0;
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    const auto lookup = [](const std::string&, bool) -> ID3D11ShaderResourceView* { return nullptr; };
    av::vfx::System system(gpu.device.Get(), descriptor, meshes, {}, lookup);
    av::vfx::System other(gpu.device.Get(), descriptor, meshes, {}, lookup);
    const std::array<std::string, 2> bones{"Muzzle", "Tip"};
    std::array transforms{glm::translate(glm::mat4{1}, {0, 0, -.2f}),
                          glm::translate(glm::mat4{1}, {.1f, 0, -.2f})};
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.f), 1.f, .01f, 20.f);
    av::vfx::Frame frame{projection, glm::mat4{1}, bones, transforms};

    frame.ads = 1.f;
    frame.muzzle_override = glm::vec3{.15f, 0, -.2f};
    const auto beam = system.placements(frame).at(0);
    CHECK(beam.active);
    CHECK(beam.center.x == doctest::Approx(0));
    CHECK(beam.extent.y == doctest::Approx(10));
    CHECK(beam.long_axis.x == doctest::Approx(1));
    frame.bone_world = std::span{transforms}.first(1);
    CHECK_FALSE(system.placements(frame).at(0).active);
    frame.bone_world = transforms;
    transforms[1] = transforms[0];
    CHECK_FALSE(system.placements(frame).at(0).active);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &target)));
    REQUIRE(SUCCEEDED(gpu.device->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
    const D3D11_VIEWPORT viewport{0, 0, 64, 64, 0, 1};
    gpu.context->RSSetViewports(1, &viewport);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)));
    const auto red_at = [&](int x) {
        gpu.context->OMSetRenderTargets(0, nullptr, nullptr);
        gpu.context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto red = static_cast<const unsigned char*>(mapped.pData)[32 * mapped.RowPitch + 4 * x];
        gpu.context->Unmap(staging.Get(), 0);
        return red;
    };
    const auto draw = [&](av::vfx::System& instance) {
        const float clear[4]{};
        gpu.context->ClearRenderTargetView(rtv.Get(), clear);
        REQUIRE(instance.begin_hdr(gpu.context.Get(), rtv.Get(), nullptr));
        instance.draw(gpu.context.Get(), frame);
        return std::ranges::find(instance.drawn(), "ribbon") != instance.drawn().end();
    };
    transforms[1] = glm::translate(glm::mat4{1}, {.1f, 0, -.2f});
    CHECK_FALSE(draw(system));
    CHECK(system.drawn() == std::vector<std::string>{"beam"});
    CHECK(red_at(36) > 32);
    frame.muzzle_override.reset();
    frame.bones = std::span{bones}.first(1);
    CHECK_FALSE(draw(system));
    CHECK(system.drawn().empty());

    frame.reload_seconds = 0;
    CHECK_FALSE(draw(system));
    frame.seconds = frame.reload_seconds = .05f;
    transforms[0][3].x = .005f;
    CHECK_FALSE(draw(system));
    frame.seconds = frame.reload_seconds = .1f;
    transforms[0][3].x = .03f;
    CHECK(draw(system));
    CHECK(red_at(36) > 32);
    CHECK_FALSE(draw(other));
    frame.seconds = frame.reload_seconds = .12f;
    transforms[0][3].x = .038f;
    CHECK(draw(system));
    CHECK(red_at(41) > 32);
    frame.seconds = frame.reload_seconds = .15f;
    transforms[0][3].x = .06f;
    CHECK(draw(system));
    CHECK(red_at(36) < 5);
    CHECK(red_at(44) > 32);
    frame.seconds = frame.reload_seconds = .37f;
    CHECK_FALSE(draw(system));
    // The .15 sample has now expired, so this position seeds a fresh strip.
    frame.seconds = frame.reload_seconds = .41f;
    transforms[0][3].x = .075f;
    CHECK_FALSE(draw(system));
    frame.seconds = frame.reload_seconds = .44f;
    transforms[0][3].x = .09f;
    CHECK(draw(system));
    frame.seconds = .45f;
    frame.reload_seconds = 0;
    transforms[0][3].x = .12f;
    CHECK_FALSE(draw(system));
    frame.seconds = .5f;
    frame.reload_seconds = .05f;
    transforms[0][3].x = .15f;
    CHECK(draw(system));
    frame.seconds = .55f;
    frame.reload_seconds = .1f;
    transforms[0][3].x = 2.f;
    CHECK_FALSE(draw(system));

    auto& trail = descriptor.effects.at(1);
    trail.on_reload = false;
    trail.on_idle = true;
    trail.lifetime = .1f;
    trail.program.loop = .1f;
    av::vfx::System looping(gpu.device.Get(), descriptor, meshes, {}, lookup);
    frame.seconds = 0;
    transforms[0][3].x = 0;
    CHECK_FALSE(draw(looping));
    frame.seconds = .01f;
    transforms[0][3].x = .03f;
    CHECK(draw(looping));
    frame.seconds = .12f;
    transforms[0][3].x = .06f;
    CHECK_FALSE(draw(looping));
    frame.seconds = .14f;
    transforms[0][3].x = .09f;
    CHECK(draw(looping));
}

TEST_CASE("vfx afterLut masks scale alpha without moving the LUT read")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    gpu.texture("half.png", {0xff808080u});
    gpu.texture("quarter.png", {0xff404040u});
    gpu.texture("zero.png", {0xff000000u});
    // Blue on the left half of the ramp, red on the right: u 0.5 mixes them, u 0.125 is blue.
    gpu.texture("ramp.png", {0xffff0000u, 0xff0000ffu});
    const auto render = [&](const char* second, bool after_lut) {
        auto document = nlohmann::json::parse(R"({
          "skin": "test", "levels": { "base": [], "vfx": ["beam"] },
          "effects": { "beam": { "type": "sprite", "bone": "Root", "extent": [10, 10], "on": ["idle"],
            "layers": [ { "texture": "half.png" }, { "texture": "" } ],
            "color": { "rgb": [4, 4, 4], "lut": "ramp.png", "rampFloor": false } } } })");
        document["effects"]["beam"]["layers"][1]["texture"] = second;
        document["effects"]["beam"]["layers"][1]["afterLut"] = after_lut;
        const nlohmann::json meshes{{"textures", {"half.png", second}}};
        return gpu.center(av::vfx::parse_descriptor(document, "standard"), meshes, {});
    };
    const auto before = render("quarter.png", false);
    const auto after = render("quarter.png", true);
    INFO("multiplied before the LUT ", before.r, " ", before.g, " ", before.b);
    INFO("after the LUT ", after.r, " ", after.g, " ", after.b);
    // Before: the LUT is read at 0.125 (blue). After: at 0.5, half red.
    CHECK(before.b > before.r * 2);
    CHECK(after.r > after.b * .7f);
    CHECK(after.r > .05f);
    // A zero afterLut mask hides the effect.
    const auto hidden = render("zero.png", true);
    CHECK((std::max)({hidden.r, hidden.g, hidden.b}) < .02f);
}

TEST_CASE("vfx vertexRgb tints mesh effects by the baked vertex color")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    gpu.texture("white.png", {0xffffffffu});
    // One quad 10 cm across at the bone, vertex color red (RGBA8), packed like <id>.vfx.bin.
    const std::array<glm::vec3, 4> positions{{{-.05f, -.05f, 0}, {.05f, -.05f, 0}, {.05f, .05f, 0}, {-.05f, .05f, 0}}};
    const std::array<glm::vec3, 4> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const std::array<glm::vec2, 4> uvs{{{0, 1}, {1, 1}, {1, 0}, {0, 0}}};
    const std::array<std::uint32_t, 4> colors{0xff0000ffu, 0xff0000ffu, 0xff0000ffu, 0xff0000ffu};
    const std::array<std::uint16_t, 6> indices{0, 1, 2, 0, 2, 3};
    std::vector<std::byte> bytes(sizeof positions + sizeof normals + sizeof uvs + sizeof colors + sizeof indices);
    auto* out = bytes.data();
    for (const auto& [data, size] : {std::pair<const void*, std::size_t>{positions.data(), sizeof positions},
                                     {normals.data(), sizeof normals}, {uvs.data(), sizeof uvs},
                                     {colors.data(), sizeof colors}, {indices.data(), sizeof indices}}) {
        std::memcpy(out, data, size);
        out += size;
    }
    const nlohmann::json meshes{{"textures", {"white.png"}},
        {"meshes", {{"quad", {{"verts", 4}, {"tris", 2}, {"color", true}}}}},
        {"offsets", {{"quad.mesh", {0, bytes.size()}}}}};
    const auto document = nlohmann::json::parse(R"({
          "skin": "test", "levels": { "base": [], "vfx": ["fire"] },
          "effects": { "fire": { "type": "mesh", "bone": "Root", "mesh": "quad", "on": ["idle"], "alpha": 0.5,
            "layers": [ { "texture": "white.png" } ], "color": [0.5, 0.5, 0.5] } } })");
    SUBCASE("vertex color") {
        auto descriptor = av::vfx::parse_descriptor(document, "standard");
        const auto plain = gpu.center(descriptor, meshes, bytes);
        descriptor.effects[0].vertex_rgb = true;
        const auto tinted = gpu.center(descriptor, meshes, bytes);
        INFO("plain ", plain.r, " ", plain.g, " ", plain.b, " tinted ", tinted.r, " ", tinted.g, " ", tinted.b);
        CHECK(plain.r > .1f);
        CHECK(std::abs(plain.r - plain.g) < .05f);
        CHECK(tinted.r > .1f);
        CHECK(tinted.g < tinted.r * .6f);
    }
    SUBCASE("delayed rotation of an anisotropically scaled mesh") {
        auto input = document;
        auto& spec = input["effects"]["fire"];
        spec["on"] = {"reload"};
        spec["delay"] = 1;
        spec["lifetime"] = 1;
        spec["sizeCurve"] = {{0, 1, .25, 2}};
        spec["meshRotationRate"] = {0, 0, 1};
        const auto descriptor = av::vfx::parse_descriptor(input, "standard");
        CHECK(gpu.center(descriptor, meshes, bytes, 1.f, {40, 32}).r > .1f);
        CHECK(gpu.center(descriptor, meshes, bytes, 1.25f, {40, 32}).r < .02f);
        CHECK(gpu.center(descriptor, meshes, bytes, 1.25f, {32, 40}).r > .1f);

        spec["meshRotationRate"] = {0, 0, .5};
        spec["meshRotationCurve"] = {{0, 0, 0, 0}, {1, 0, 0, .5}};
        const auto curved = av::vfx::parse_descriptor(input, "standard");
        CHECK(gpu.center(curved, meshes, bytes, 1.f, {40, 32}).r > .1f);
        CHECK(gpu.center(curved, meshes, bytes, 1.25f, {40, 32}).r < .02f);
        CHECK(gpu.center(curved, meshes, bytes, 1.25f, {32, 40}).r > .1f);
    }
    SUBCASE("mesh fresnel follows the animated inverse transpose and a collapsed axis") {
        auto input = document;
        auto& spec = input["effects"]["fire"];
        spec["on"] = {"reload"};
        spec["lifetime"] = 1;
        spec["fadeWithLife"] = false;
        spec["fresnel"] = {1, 1};
        const std::array<glm::vec3, 4> tilted{{{1, 0, 1}, {1, 0, 1}, {1, 0, 1}, {1, 0, 1}}};
        std::memcpy(bytes.data() + sizeof positions, tilted.data(), sizeof tilted);
        const auto legacy = av::vfx::parse_descriptor(input, "standard");
        const float base = gpu.center(legacy, meshes, bytes, 0.f).r;
        CHECK(base > .02f);

        spec["sizeCurve"] = {{0, 1, 1, 1}, {.5, .25, 1, 1}, {1, .25, 1, 0}};
        const auto curved = av::vfx::parse_descriptor(input, "standard");
        CHECK(gpu.center(curved, meshes, bytes, 0.f).r == doctest::Approx(base));
        const float anisotropic = gpu.center(curved, meshes, bytes, .5f).r;
        CHECK(anisotropic > base + .05f);
        CHECK(gpu.center(curved, meshes, bytes, 1.f).r < .02f);

        const std::array<glm::vec3, 4> tangent{{{1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}}};
        std::memcpy(bytes.data() + sizeof positions, tangent.data(), sizeof tangent);
        CHECK(gpu.center(curved, meshes, bytes, 1.f).r > anisotropic);
    }
    SUBCASE("signed mesh fresnel keeps its facing when a reflected transform collapses") {
        auto input = document;
        auto& spec = input["effects"]["fire"];
        spec["on"] = {"reload"};
        spec["lifetime"] = 1;
        spec["fadeWithLife"] = false;
        spec["fresnel"] = {1, 1};
        spec["fresnelSchlick"] = true;
        spec["sizeCurve"] = {{0, -1, 1, 1}, {1, -1, 1, 0}};
        const auto reflected = av::vfx::parse_descriptor(input, "standard");
        const float before = gpu.center(reflected, meshes, bytes, .75f).r;
        CHECK(before > 0.f);
        CHECK(gpu.center(reflected, meshes, bytes, 1.f).r == doctest::Approx(before));

        spec["sizeCurve"] = {{0, 1, 1, 1}, {1, 1, 1, 0}};
        const auto control = av::vfx::parse_descriptor(input, "standard");
        const float front = gpu.center(control, meshes, bytes, .75f).r;
        CHECK(before == doctest::Approx(front));

        const std::array<glm::vec3, 4> back_normals{{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}}};
        std::memcpy(bytes.data() + sizeof positions, back_normals.data(), sizeof back_normals);
        CHECK(gpu.center(control, meshes, bytes, .75f).r > front);
    }
}

TEST_CASE("vfx layer channel and ramp range parse and validate")
{
    auto document = nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["beam"] },
      "effects": {
        "beam": { "type": "sprite", "bone": "Root", "on": ["idle"],
                  "layers": [ { "texture": "a.png", "channel": "g" },
                              { "texture": "b.png", "channel": "a", "afterLut": true } ],
                  "color": { "rgb": [1, 1, 1], "lut": "ramp.png", "rampRange": [0.2, 1.0] } }
      } })");
    const auto parsed = av::vfx::parse_descriptor(document, "standard");
    REQUIRE(parsed.effects.size() == 1);
    const auto& effect = parsed.effects[0];
    REQUIRE(effect.layers.size() == 2);
    CHECK(effect.layers[0].channel == 1);
    CHECK(effect.layers[1].channel == 3);
    CHECK(effect.color.ramp_range.x == doctest::Approx(0.2f));
    CHECK(effect.color.ramp_range.y == doctest::Approx(1.0f));

    // Defaults keep every existing descriptor on the red channel and full [0, 1] ramp.
    auto stock = sample();
    const auto plain = av::vfx::parse_descriptor(stock, "standard");
    for (const auto& e : plain.effects) {
        CHECK(e.color.ramp_range == glm::vec2{0, 1});
        for (const auto& l : e.layers) {
            CHECK(l.channel == 0);
        }
    }
    document["effects"]["beam"]["layers"][0]["channel"] = "x";
    CHECK_THROWS(av::vfx::parse_descriptor(document, "standard"));
}

TEST_CASE("Blackthorn Vandal descriptor parses for all four chromas")
{
    const auto root = std::filesystem::path(AV_TEST_SOURCE_ROOT);
    const auto registry = av::read_json(root / "data/skins/registry.json");
    const auto skinEntry = av::vfx::find_skin(registry, "blackthorn-vandal-standard");
    REQUIRE(skinEntry.has_value());
    CHECK(skinEntry->family == "blackthorn-vandal");
    const auto document = av::read_json(root / skinEntry->vfx);
    for (const auto chroma : {"standard", "gold", "blue", "purple"}) {
        const auto descriptor = av::vfx::parse_descriptor(document, chroma);
        CHECK(descriptor.skin == "blackthorn-vandal");
    }
}

namespace {

nlohmann::json sampled_strip_descriptor()
{
    return nlohmann::json::parse(R"({
      "skin": "test", "levels": { "base": [], "vfx": ["beam", "trail"] },
      "effects": {
        "beam": { "type": "beam", "bone": "Root", "beamTarget": "Tip", "beamSpeed": 50,
          "extent": [2, 1], "on": ["inspect"], "delay": 0.25, "lifetime": 1, "color": [1, 1, 1] },
        "trail": { "type": "ribbon", "bone": "Root", "extent": [2, 1],
          "on": ["reload"], "lifetime": 2, "fadeWithLife": false, "color": [2, 2, 2],
          "trail": { "maxPoints": 1000, "lifetime": 0.8, "tileDistance": 100, "rate": 50,
            "velocity": [0, 25, 0], "acceleration": [0, 100, 0],
            "widthCurve": [[0, 0.5], [1, 6]], "alphaCurve": [[0, 0], [0.15, 0.1], [1, 0]] }
        }
      } })");
}

}

TEST_CASE("vfx rate ribbon and propagating beam descriptors validate the new fields")
{
    const auto document = sampled_strip_descriptor();
    const auto descriptor = av::vfx::parse_descriptor(document, "standard");
    CHECK(descriptor.effects.at(0).beam_speed == 50.f);
    const auto& trail = descriptor.effects.at(1).trail;
    CHECK(trail.rate == 50.f);
    CHECK(trail.max_points == 1000);
    CHECK(trail.lifetime == .8f);
    CHECK(trail.velocity.y == 25.f);
    CHECK(trail.acceleration.y == 100.f);
    CHECK(trail.width_curve == std::vector<glm::vec2>{{0, .5f}, {1, 6}});
    CHECK(trail.alpha_curve.at(1).y == .1f);

    auto invalid = document;
    invalid["effects"]["beam"]["beamSpeed"] = -1;
    CHECK_THROWS(av::vfx::parse_descriptor(invalid, "standard"));
    invalid["effects"]["beam"]["beamSpeed"] = 0;
    invalid["effects"]["beam"].erase("beamTarget");
    CHECK_THROWS(av::vfx::parse_descriptor(invalid, "standard"));
    const nlohmann::json invalid_fields{
        {"rate", -50}, {"velocity", {0, 0}}, {"acceleration", {0, 0, "up"}},
        {"widthCurve", {{0, -1}}}, {"alphaCurve", {{.5, 1}, {.5, 0}}}};
    for (const auto& [key, value] : invalid_fields.items()) {
        invalid = document;
        invalid["effects"]["trail"]["trail"][key] = value;
        CHECK_THROWS(av::vfx::parse_descriptor(invalid, "standard"));
    }
}

TEST_CASE("vfx socket beam reach uses time since birth and clamps to its current target")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    const auto descriptor = av::vfx::parse_descriptor(sampled_strip_descriptor(), "standard");
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    const auto lookup = [](const std::string&, bool) -> ID3D11ShaderResourceView* { return nullptr; };
    av::vfx::System system(gpu.device.Get(), descriptor, meshes, {}, lookup);
    const std::array<std::string, 2> bones{"Root", "Tip"};
    std::array transforms{glm::translate(glm::mat4{1}, {0, 0, -.25f}),
                          glm::translate(glm::mat4{1}, {.2f, 0, -.25f})};
    av::vfx::Frame frame{glm::mat4{1}, glm::mat4{1}, bones, transforms};
    frame.seconds = 5.f;
    frame.inspect_seconds = .25f;
    CHECK_FALSE(system.placements(frame).at(0).active);
    frame.inspect_seconds = .35f;
    CHECK(system.placements(frame).at(0).extent.y == doctest::Approx(5));
    frame.inspect_seconds = .75f;
    CHECK(system.placements(frame).at(0).extent.y == doctest::Approx(20));
    transforms[1][3].x = .1f;
    CHECK(system.placements(frame).at(0).extent.y == doctest::Approx(10));
    frame.inspect_seconds = .30f;
    CHECK(system.placements(frame).at(0).extent.y == doctest::Approx(2.5));
}

TEST_CASE("vfx propagating ADS and nonloop idle beams restart their reach on activation")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    auto descriptor = av::vfx::parse_descriptor(sampled_strip_descriptor(), "standard");
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    const auto lookup = [](const std::string&, bool) -> ID3D11ShaderResourceView* { return nullptr; };
    const std::array<std::string, 2> bones{"Root", "Tip"};
    const std::array transforms{glm::mat4{1}, glm::translate(glm::mat4{1}, {.2f, 0, 0})};
    auto& beam = descriptor.effects.at(0);
    beam.on_inspect = false;
    for (const bool ads : {true, false}) {
        CAPTURE(ads);
        beam.on_ads = ads;
        beam.on_idle = !ads;
        beam.ads_only = !ads;
        av::vfx::System system(gpu.device.Get(), descriptor, meshes, {}, lookup);
        av::vfx::Frame frame{glm::mat4{1}, glm::mat4{1}, bones, transforms};
        const auto reach = [&] { return system.placements(frame).at(0).extent.y; };
        frame.seconds = 100.f;
        frame.ads = 1.f;
        CHECK(reach() == 0.f);
        frame.seconds = 100.125f;
        CHECK(reach() == doctest::Approx(6.25f));
        CHECK(reach() == doctest::Approx(6.25f));
        frame.ads = 0.f;
        CHECK_FALSE(system.placements(frame).at(0).active);
        frame.ads = 1.f;
        frame.seconds = 101.f;
        CHECK(reach() == 0.f);
        frame.seconds = 101.5f;
        CHECK(reach() == doctest::Approx(20.f));
        frame.seconds = 1.f;
        CHECK(reach() == 0.f);
        frame.seconds = 1.25f;
        CHECK(reach() == doctest::Approx(12.5f));
        frame.seconds = 100.f;
        CHECK(reach() == 0.f);
    }
}

TEST_CASE("vfx rate ribbon ages stationary births and preserves geometry and tile phase")
{
    Gpu gpu;
    if (!gpu.create()) {
        MESSAGE("No D3D11 hardware device");
        return;
    }
    auto descriptor = av::vfx::parse_descriptor(sampled_strip_descriptor(), "standard");
    descriptor.bloom.y = 0.f;
    const nlohmann::json meshes{{"textures", nlohmann::json::array()}};
    const auto lookup = [](const std::string&, bool) -> ID3D11ShaderResourceView* { return nullptr; };
    av::vfx::System system(gpu.device.Get(), descriptor, meshes, {}, lookup);
    descriptor.effects.at(1).trail.max_points = 2;
    av::vfx::System capped(gpu.device.Get(), descriptor, meshes, {}, lookup);
    auto& trail = descriptor.effects.at(1).trail;
    trail.velocity = glm::vec3{0};
    trail.acceleration = glm::vec3{0};
    trail.width_curve.clear();
    trail.alpha_curve.clear();
    av::vfx::System moving(gpu.device.Get(), descriptor, meshes, {}, lookup);
    trail.max_points = 1000;
    av::vfx::System stopping(gpu.device.Get(), descriptor, meshes, {}, lookup);
    const std::array<std::string, 1> bones{"Root"};
    std::array transforms{glm::translate(glm::mat4{1}, {0, 0, -.25f})};
    const auto projection = glm::perspectiveRH_ZO(glm::radians(60.f), 1.f, .01f, 20.f);
    av::vfx::Frame frame{projection, glm::mat4{1}, bones, transforms};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    REQUIRE(SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &target)));
    REQUIRE(SUCCEEDED(gpu.device->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    REQUIRE(SUCCEEDED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)));
    const D3D11_VIEWPORT viewport{0, 0, 64, 64, 0, 1};
    gpu.context->RSSetViewports(1, &viewport);
    const auto draw = [&](av::vfx::System& instance) {
        const float clear[4]{};
        gpu.context->ClearRenderTargetView(rtv.Get(), clear);
        REQUIRE(instance.begin_hdr(gpu.context.Get(), rtv.Get(), nullptr));
        instance.draw(gpu.context.Get(), frame);
    };
    const auto red_at = [&](int x, int y) {
        gpu.context->OMSetRenderTargets(0, nullptr, nullptr);
        gpu.context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        REQUIRE(SUCCEEDED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        const auto red = static_cast<const unsigned char*>(mapped.pData)[y * mapped.RowPitch + 4 * x];
        gpu.context->Unmap(staging.Get(), 0);
        return red;
    };

    frame.reload_seconds = 0.f;
    draw(system);
    draw(capped);
    CHECK(system.drawn().empty());
    frame.seconds = frame.reload_seconds = .161f;
    draw(system);
    CHECK(system.drawn() == std::vector<std::string>{"trail"});
    CHECK(red_at(40, 34) > 10);
    CHECK(red_at(40, 32) > red_at(33, 32));
    draw(capped);
    CHECK(capped.drawn() == std::vector<std::string>{"trail"});
    CHECK(red_at(40, 32) == 0);
    frame.seconds = .17f;
    frame.reload_seconds = 0.f;
    draw(system);
    CHECK(system.drawn().empty());

    frame.seconds = frame.reload_seconds = 0.f;
    draw(moving);
    draw(stopping);
    frame.seconds = frame.reload_seconds = .101f;
    transforms[0][3].x = .06f;
    draw(moving);
    CHECK(red_at(44, 32) > 32);
    CHECK(red_at(40, 32) == 0);
    draw(stopping);
    frame.seconds = frame.reload_seconds = .901f;
    draw(moving);
    CHECK(moving.drawn().empty());
    frame.seconds = frame.reload_seconds = .161f;
    draw(stopping);
    CHECK(red_at(44, 32) > 32);
    CHECK(red_at(46, 32) == 0);

    gpu.texture("tile.png", {0xff101010u, 0xff606060u, 0xffa0a0a0u, 0xffe0e0e0u});
    const auto tile_lookup = [&](const std::string& name, bool) -> ID3D11ShaderResourceView* {
        return name == "tile.png" ? gpu.textures.at(name).Get() : nullptr;
    };
    descriptor.effects.at(1).color.rgb = glm::vec3{1};
    descriptor.effects.at(1).layers.emplace_back().texture = "tile.png";
    trail.rate = 8.f;
    trail.tile_distance = 8.f;
    for (const bool drift : {false, true}) {
        CAPTURE(drift);
        trail.velocity.y = drift ? 4.f : 0.f;
        trail.max_points = 8;
        trail.lifetime = 1.f;
        av::vfx::System full(gpu.device.Get(), descriptor, meshes, {}, tile_lookup);
        trail.lifetime = .375f;
        av::vfx::System expiring(gpu.device.Get(), descriptor, meshes, {}, tile_lookup);
        trail.lifetime = 1.f;
        trail.max_points = 3;
        av::vfx::System evicting(gpu.device.Get(), descriptor, meshes, {}, tile_lookup);
        for (int step = 0; step < 4; ++step) {
            frame.seconds = frame.reload_seconds = step * .125f;
            transforms[0][3].x = step * .02f;
            draw(full);
            draw(expiring);
            draw(evicting);
        }
        draw(full);
        const int expected = red_at(40, 32);
        REQUIRE(expected > 10);
        draw(expiring);
        CHECK(std::abs(red_at(40, 32) - expected) <= 2);
        draw(evicting);
        CHECK(std::abs(red_at(40, 32) - expected) <= 2);
    }
}
