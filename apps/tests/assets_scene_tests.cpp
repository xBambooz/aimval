#include "av/assets/scene.hpp"
#include "av/assets/map_visual.hpp"
#include "../import/map_ao.hpp"
#include "../import/sources.hpp"

#include <doctest/doctest.h>
#include <meshoptimizer.h>
#include <nlohmann/json.hpp>

#include <fstream>

namespace {

namespace assets = av::assets;
using nlohmann::json;

std::filesystem::path make_glb()
{
    const std::uint16_t positions[3][4]{{0, 0, 0, 0}, {4, 0, 0, 0}, {0, 4, 0, 0}};
    std::vector<unsigned char> bin(meshopt_encodeVertexBufferBound(3, 8));
    bin.resize(meshopt_encodeVertexBuffer(bin.data(), bin.size(), positions, 3, 8));
    const auto size = bin.size();
    bin.resize((size + 3) & ~std::size_t{3});
    const auto doc = R"({
        "asset":{"version":"2.0"},
        "extensionsUsed":["EXT_meshopt_compression","KHR_mesh_quantization"],
        "extensionsRequired":["EXT_meshopt_compression","KHR_mesh_quantization"],
        "buffers":[{"byteLength":0},{"byteLength":24,
            "extensions":{"EXT_meshopt_compression":{"fallback":true}}}],
        "bufferViews":[{"buffer":1,"byteLength":24,"byteStride":8,
            "extensions":{"EXT_meshopt_compression":{
                "buffer":0,"byteLength":0,"byteStride":8,"count":3,"mode":"ATTRIBUTES"
            }}}],
        "accessors":[{"bufferView":0,"componentType":5123,"count":3,"type":"VEC3",
            "min":[0,0,0],"max":[4,4,0]}],
        "materials":[{"name":"mat","extras":{"custom":true}}],
        "meshes":[{"name":"mesh","primitives":[{"attributes":{"POSITION":0},"material":0}]}],
        "nodes":[{"name":"parent","translation":[10,0,0],"children":[1,2]},
            {"name":"instance1","mesh":0,"scale":[0.25,0.25,0.25]},
            {"name":"instance2","mesh":0,"translation":[0,2,0],"extras":{"batch":"a"}}],
        "scenes":[{"nodes":[0]}],"scene":0
    })";
    auto gltf = json::parse(doc);
    gltf["buffers"][0]["byteLength"] = bin.size();
    gltf["bufferViews"][0]["extensions"]["EXT_meshopt_compression"]["byteLength"] = size;
    auto source = gltf.dump();
    source.resize((source.size() + 3) & ~std::size_t{3}, ' ');
    const std::uint32_t header[]{
        0x46546c67, 2, static_cast<std::uint32_t>(28 + source.size() + bin.size()),
        static_cast<std::uint32_t>(source.size()), 0x4e4f534a
    };
    const std::uint32_t bin_header[]{static_cast<std::uint32_t>(bin.size()), 0x004e4942};
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "assets" / "quantized.glb";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(header), sizeof(header));
    stream.write(source.data(), source.size());
    stream.write(reinterpret_cast<const char*>(bin_header), sizeof(bin_header));
    stream.write(reinterpret_cast<const char*>(bin.data()), bin.size());
    return path;
}

}

TEST_CASE("GLB keeps source indices, quantized meshopt geometry and instance transforms")
{
    const auto path = make_glb();
    const auto scene = assets::load_glb(path);
    REQUIRE(scene.counts() == assets::SceneCounts{1, 3, 1, 1});
    CHECK(scene.counts() == assets::read_glb_counts(path));
    CHECK(scene.roots == std::vector<std::uint32_t>{0});
    CHECK(scene.meshes[0].name == "mesh");
    const auto& primitive = scene.meshes[0].primitives[0];
    CHECK(primitive.indices == std::vector<std::uint32_t>{0, 1, 2});
    CHECK(primitive.vertices[1].position[0] == 4.0f);
    CHECK(primitive.material == 0);
    CHECK(scene.nodes[1].mesh == 0);
    CHECK(scene.nodes[1].parent == 0);
    CHECK(scene.nodes[1].world[0] == 0.25f);
    CHECK(scene.nodes[1].world[12] == 10.0f);
    CHECK(scene.nodes[2].mesh == 0);
    CHECK(scene.nodes[2].world[13] == 2.0f);
    CHECK(scene.nodes[2].extras == R"({"batch":"a"})");
    CHECK(scene.materials[0].extras == R"({"custom":true})");
}

TEST_CASE("baked map occlusion preserves a flat surface and darkens a nearby join")
{
    assets::Pack pack;
    pack.scene.materials.emplace_back().name = "Surface";
    const auto quad = [&](std::string name, const std::array<std::array<float, 3>, 4>& positions,
                          const std::array<float, 3>& normal) {
        constexpr std::array<std::array<float, 2>, 4> uv{{{0, 0}, {0, 1}, {1, 1}, {1, 0}}};
        auto& node = pack.scene.nodes.emplace_back();
        node.name = std::move(name);
        node.mesh = static_cast<unsigned>(pack.scene.meshes.size());
        node.local = node.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        pack.scene.roots.push_back(static_cast<unsigned>(pack.scene.nodes.size() - 1));
        auto& primitive = pack.scene.meshes.emplace_back().primitives.emplace_back();
        primitive.material = 0;
        primitive.indices = {0, 1, 2, 0, 2, 3};
        for (std::size_t i = 0; i < positions.size(); ++i) {
            auto& vertex = primitive.vertices.emplace_back();
            vertex.position = positions[i];
            vertex.normal = normal;
            vertex.uv1 = uv[i];
        }
    };
    quad("Floor#1", {{{0, 0, 0}, {0, 0, 2}, {2, 0, 2}, {2, 0, 0}}}, {0, 1, 0});
    quad("Wall", {{{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0}}}, {0, 0, 1});
    quad("FloorOverlay", {{{0, .03f, 0}, {0, .03f, 2}, {2, .03f, 2}, {2, .03f, 0}}},
         {0, 1, 0});
    const std::string_view metadata = R"({
        "inst":{"1":{"a":0,"cs":[1,1],"cb":[0,0]}},
        "atlases":{"0":{"irr":"test.irr.png","w":32,"h":32}}
    })";
    const auto* begin = reinterpret_cast<const std::byte*>(metadata.data());
    pack.blobs.push_back({"aim-maps/fixture.lightmaps.json", {begin, begin + metadata.size()}});

    av::import::bake_map_ao(pack);
    REQUIRE(pack.images.size() == 1);
    CHECK(pack.images.front().name == "aim-maps/test.irr.ao.png");
    const auto& image = pack.images.front().texture.mips.front();
    const auto sample = [&](unsigned x, unsigned y) { return image.bytes[(y * image.width + x) * 4]; };
    CHECK(sample(16, 0) < 225);
    CHECK(sample(16, 3) > sample(16, 0));
    CHECK(sample(16, 16) == 255);

    const auto original = image.bytes;
    pack.images.clear();
    quad("Foliage", {{{0, 1, 0}, {0, 1, 2}, {2, 1, 2}, {2, 1, 0}}}, {0, 1, 0});
    auto& foliage = pack.scene.meshes.back().primitives.front();
    foliage.material = 1;
    for (auto& vertex : foliage.vertices) vertex.uv0 = vertex.uv1;
    auto& material = pack.scene.materials.emplace_back();
    material.alpha_mode = assets::AlphaMode::mask;
    material.double_sided = true;
    material.base_color_texture.texture = 0;
    material.base_color_texture.wrap_s = 33071;
    auto& alpha = pack.scene.textures.emplace_back();
    alpha.mips.push_back({2, 1, {255, 255, 255, 0, 255, 255, 255, 255}});

    const std::string_view lights = R"({"lights":[{"kind":"directional",
        "visible":true,"affectsWorld":true,"intensity":7,"loc":[0,0,0],
        "rot":[-90,0,0],"color":[255,255,255],
        "mobility":"EComponentMobility::Movable"}],"fogs":[]})";
    const auto* light_begin = reinterpret_cast<const std::byte*>(lights.data());
    pack.blobs.push_back({"aim-maps/fixture.lights.json", {light_begin, light_begin + lights.size()}});
    av::import::bake_map_ao(pack);
    REQUIRE(pack.images.size() == 1);
    const auto& baked = pack.images.front().texture.mips.front().bytes;
    const auto left = (16 * 32 + 8) * 4;
    const auto right = (16 * 32 + 24) * 4;
    CHECK(baked[left] == original[left]);
    CHECK(baked[right] == original[right]);
    CHECK(baked[left + 3] == 255);
    CHECK(baked[right + 3] == 0);

    pack.images.clear();
    quad("Floor__c2#2", {{{0, 0, 0}, {0, 0, 2}, {2, 0, 2}, {2, 0, 0}}}, {0, 1, 0});
    const auto charts = json::parse(R"({
        "inst":{
            "1":{"a":0,"cs":[0.25,0.25],"cb":[0,0]},
            "2":{"a":0,"cs":[0.5,0.5],"cb":[0.5,0.5]}
        },
        "atlases":{"0":{"irr":"test.irr.png","w":32,"h":32}}
    })").dump();
    const auto* chart_bytes = reinterpret_cast<const std::byte*>(charts.data());
    pack.blobs.front().bytes.assign(chart_bytes, chart_bytes + charts.size());
    av::import::bake_map_ao(pack);
    REQUIRE(pack.images.size() == 1);
    const auto& transferred = pack.images.front().texture.mips.front().bytes;
    const auto old_chart = (4 * 32) * 4;
    const auto fine_lit = (16 * 32 + 20) * 4;
    const auto fine_shadow = (16 * 32 + 28) * 4;
    CHECK(transferred[old_chart] == 255);
    CHECK(transferred[old_chart + 3] == 255);
    CHECK(transferred[fine_lit] < 225);
    CHECK(transferred[fine_lit + 3] == 255);
    CHECK(transferred[fine_shadow + 3] == 0);
}

TEST_CASE("Map visual sidecar material panner survives a pack round trip")
{
    namespace fs = std::filesystem;
    const auto glb = make_glb();
    const auto source = glb.parent_path() / "material.visual.json";
    const auto path = glb.parent_path() / "material.pack";
    av::import::Inputs inputs;
    inputs.glb = assets::SourceFile{"quantized.glb", glb};
    inputs.map_visual = assets::SourceFile{"material.visual.json", source};
    std::ofstream(source) << R"({"materials":[{"name":"mat","emissiveGain":2.5,
        "roughness":0.35,"panner":[{"map":"emissive","u":0.25,"v":-0.5}]}]})";
    const auto key = inputs.key();
    assets::write_pack(path, inputs.build(key));
    const auto pack = assets::read_pack(path);
    REQUIRE(pack.scene.counts() == assets::read_glb_counts(glb));
    const auto& original = pack.scene.materials.at(0);
    CHECK(original.roughness == 1);
    const auto extras = json::parse(original.extras);
    CHECK(extras.at("custom") == true);
    const auto variant = assets::visual_material(original, extras.at("aimvalVisual"));
    CHECK(variant.roughness == doctest::Approx(0.35f));
    const auto settings = json::parse(variant.extras);
    CHECK(settings.at("emissiveGain") == 2.5f);
    CHECK(settings.at("panner").at(0) ==
          json{{"map", "emissive"}, {"u", 0.25f}, {"v", -0.5f}});
    std::ofstream(source) << R"({"materials":[{"name":"mat","panner":[{"map":"missing"}]}]})";
    CHECK(inputs.key() != key);
    CHECK_THROWS_WITH((void)inputs.build(inputs.key()), doctest::Contains("panner channel"));
    std::ofstream(source) << R"({"materials":[{"name":"missing"}]})";
    CHECK_THROWS_WITH((void)inputs.build(inputs.key()), doctest::Contains("Unknown map visual"));
}

TEST_CASE("Map import borrows light UVs for an unnamed mesh copy without TEXCOORD_1")
{
    assets::Scene scene;
    assets::Primitive named;
    named.indices = {0, 1, 2};
    for (int i = 0; i < 3; ++i) {
        assets::Vertex v;
        v.uv1 = {0.1f * static_cast<float>(i + 1), 0.9f - 0.2f * static_cast<float>(i)};
        named.vertices.push_back(v);
    }
    auto bare = named;
    for (auto& v : bare.vertices) v.uv1 = {};
    auto other = bare;
    other.indices = {0, 2, 1};
    scene.meshes = {{"BFloor_4_DefSpawnDestruction", {named}}, {"", {bare}}, {"", {other}}};
    scene.nodes = {{"BFloor_4_DefSpawnDestruction__c4556#4556", 0, assets::no_index, {}, {}, {}},
                   {"BFloor_4_DefSpawnDestruction#1004590", 1, assets::no_index, {}, {}, {}},
                   {"BFloor_4_DefSpawnDestruction#1004591", 2, assets::no_index, {}, {}, {}}};
    CHECK(av::import::borrow_light_uvs(scene) == 1);
    for (int i = 0; i < 3; ++i) CHECK(scene.meshes[1].primitives[0].vertices[i].uv1 == named.vertices[i].uv1);
    // A copy whose triangles differ keeps its UVs untouched.
    CHECK(scene.meshes[2].primitives[0].vertices[1].uv1 == std::array<float, 2>{});
}
