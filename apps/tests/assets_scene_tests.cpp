#include "av/assets/scene.hpp"
#include "av/core/glb.hpp"
#include "av/assets/map_visual.hpp"
#include "../import/map_ao.hpp"
#include "../import/sources.hpp"
#include "../import/map_pack_audit.hpp"

#include <doctest/doctest.h>
#include <meshoptimizer.h>
#include <nlohmann/json.hpp>

#include <cstring>
#include <fstream>
#include <functional>

namespace {

namespace assets = av::assets;
using nlohmann::json;

std::filesystem::path make_glb(const std::function<void(json&)>& edit = {},
                               const char* filename = "quantized.glb")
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
    if (edit) edit(gltf);
    if (gltf.contains("buffers")) {
        gltf["buffers"][0]["byteLength"] = bin.size();
        gltf["bufferViews"][0]["extensions"]["EXT_meshopt_compression"]["byteLength"] = size;
    } else {
        bin.clear();
    }
    auto source = gltf.dump();
    source.resize((source.size() + 3) & ~std::size_t{3}, ' ');
    const std::uint32_t header[]{
        0x46546c67, 2, static_cast<std::uint32_t>(20 + source.size() + (bin.empty() ? 0 : 8 + bin.size())),
        static_cast<std::uint32_t>(source.size()), 0x4e4f534a
    };
    const std::uint32_t bin_header[]{static_cast<std::uint32_t>(bin.size()), 0x004e4942};
    const auto path = std::filesystem::path(AV_TEST_SCRATCH) / "assets" / filename;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(header), sizeof(header));
    stream.write(source.data(), source.size());
    if (!bin.empty()) {
        stream.write(reinterpret_cast<const char*>(bin_header), sizeof(bin_header));
        stream.write(reinterpret_cast<const char*>(bin.data()), bin.size());
    }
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

TEST_CASE("GLB null bound repair preserves valid chunks and rejects damaged containers")
{
    auto bytes = av::read_bytes(make_glb([](json& gltf) {
        gltf["accessors"][0]["min"] = {nullptr, nullptr, nullptr};
    }));
    const auto repaired = av::glb_without_null_bounds(bytes);
    REQUIRE(repaired.has_value());
    CHECK_FALSE(av::glb_without_null_bounds(*repaired).has_value());

    SUBCASE("unsupported version") { bytes[4] = std::byte{1}; }
    SUBCASE("truncated file") { bytes.resize(bytes.size() - 4); }
    SUBCASE("truncated binary chunk despite matching file length") {
        bytes.resize(bytes.size() - 4);
        const auto length = static_cast<std::uint32_t>(bytes.size());
        std::memcpy(bytes.data() + 8, &length, sizeof(length));
    }
    CHECK_FALSE(av::glb_without_null_bounds(bytes).has_value());
}

TEST_CASE("GLB scene roots cannot inherit another node's transform")
{
    const auto path = make_glb([](json& gltf) { gltf["scenes"][0]["nodes"] = {1}; });
    CHECK_THROWS_WITH_AS(static_cast<void>(assets::load_glb(path)),
                         doctest::Contains("GLB scene root has a parent"), std::runtime_error);
}

TEST_CASE("GLB triangle lists require complete triples")
{
    const auto path = make_glb([](json& gltf) { gltf["accessors"][0]["count"] = 2; });
    CHECK_THROWS_WITH_AS(static_cast<void>(assets::load_glb(path)),
                         doctest::Contains("incomplete GLB triangle"), std::runtime_error);
    const auto line = make_glb([](json& gltf) {
        gltf["accessors"][0]["count"] = 2;
        gltf["meshes"][0]["primitives"][0]["mode"] = 1;
    });
    CHECK(assets::load_glb(line).meshes.at(0).primitives.at(0).indices.size() == 2);
}

TEST_CASE("GLB preserves exported custom vertex colors")
{
    const auto path = make_glb([](json& gltf) {
        gltf["accessors"].push_back({{"bufferView", 0}, {"componentType", 5123},
                                     {"count", 3}, {"type", "VEC4"}});
        gltf["meshes"][0]["primitives"][0]["attributes"]["_UE_COLOR_0"] = 1;
    });
    const auto scene = assets::load_glb(path);
    CHECK(scene.meshes[0].primitives[0].vertices[1].color[0] == doctest::Approx(4.f));
}

TEST_CASE("Exact map texture compaction verifies every mip byte and retains color space")
{
    const assets::Texture original{assets::TextureFormat::rgba8, true,
        {{4, 4, std::vector<std::uint8_t>(64, 42)}, {2, 2, std::vector<std::uint8_t>(16, 19)}}};
    auto unsampled = original;
    unsampled.mips[0].bytes[1] = 43; // Key samples bytes 0,2,...; force a candidate collision.
    REQUIRE(av::import::texture_candidate_key(original) == av::import::texture_candidate_key(unsampled));
    auto linear = original; linear.srgb = false;
    auto otherMip = original; otherMip.mips[1].bytes.back() = 1;
    auto otherFormat = original; otherFormat.format = assets::TextureFormat::bc7;
    std::vector textures{original, unsampled, original, linear, otherMip, otherFormat, unsampled};
    const auto plan = av::import::plan_map_texture_dedup(textures);
    CHECK(plan.remap == std::vector<std::uint32_t>{0, 1, 0, 2, 3, 4, 1});
    CHECK(plan.stats().payload_before == 560);
    CHECK(plan.stats().payload_after == 400);
    av::import::apply_map_texture_dedup(textures, plan);
    REQUIRE(textures.size() == 5);
    CHECK(av::import::exact_texture_equal(textures[0], original));
    CHECK(av::import::exact_texture_equal(textures[1], unsampled));
    CHECK(av::import::exact_texture_equal(textures[2], linear));
    CHECK(av::import::exact_texture_equal(textures[3], otherMip));
    CHECK(av::import::exact_texture_equal(textures[4], otherFormat));
    std::vector<assets::Texture> crowded;
    for (unsigned i = 0; i < 17; ++i) {
        auto different = original;
        different.mips[0].bytes[1] = static_cast<std::uint8_t>(i);
        crowded.push_back(std::move(different));
    }
    crowded.push_back(crowded.back());
    const auto bounded = av::import::plan_map_texture_dedup(crowded);
    CHECK(bounded.stats().after == 18); // A safe missed duplicate after the bounded bucket fills.
    CHECK(bounded.unindexed == 2);
}

TEST_CASE("Map importer aliases exact image bytes but retains sampler and geometry identity")
{
    const auto path = make_glb([](json& gltf) {
        const std::string png = "data:image/png;base64,"
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGPgVrSuBwABiQDnBFKbXQAAAABJRU5ErkJggg==";
        gltf["images"] = json::array({{{"uri", png}}, {{"uri", png}}});
        gltf["samplers"] = json::array({{{"wrapS", 33071}}, {{"wrapS", 33648}}});
        gltf["textures"] = json::array({{{"source", 0}, {"sampler", 0}},
                                         {{"source", 1}, {"sampler", 1}}});
        gltf["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {{"index", 0}};
        gltf["materials"].push_back({{"name", "second"}, {"alphaMode", "BLEND"},
            {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 1}, {"texCoord", 1}}}}}});
        auto second = gltf["meshes"][0]["primitives"][0];
        second["material"] = 1;
        gltf["meshes"][0]["primitives"].push_back(second);
    }, "exact-map-textures.glb");
    av::import::Inputs inputs;
    inputs.glb = assets::SourceFile{"models/exact-fixture.glb", path};
    const auto old = inputs.build(0).scene;
    REQUIRE(old.textures.size() == 2);
    inputs.glb = assets::SourceFile{"aim-maps/exact-fixture.glb", path};
    av::import::MapTextureDedupStats stats;
    const auto pack = inputs.build(0, false, &stats);
    const auto& scene = pack.scene;
    REQUIRE(scene.textures.size() == 1);
    CHECK(stats.before == 2);
    CHECK(stats.after == 1);
    CHECK(stats.payload_before == 2 * stats.payload_after);
    CHECK(scene.counts() == old.counts());
    CHECK(av::import::exact_texture_equal(scene.textures.front(), old.textures.front()));
    CHECK(scene.materials[0].base_color_texture.texture == 0);
    CHECK(scene.materials[1].base_color_texture.texture == 0);
    CHECK(scene.materials[0].base_color_texture.wrap_s == 33071);
    CHECK(scene.materials[1].base_color_texture.wrap_s == 33648);
    CHECK(scene.materials[1].base_color_texture.uv_set == 1);
    CHECK(scene.materials[1].alpha_mode == assets::AlphaMode::blend);
    CHECK(scene.meshes[0].primitives[0].indices == old.meshes[0].primitives[0].indices);
    CHECK(scene.meshes[0].primitives[1].indices == old.meshes[0].primitives[1].indices);
    CHECK(scene.meshes[0].primitives[1].material == old.meshes[0].primitives[1].material);
}

TEST_CASE("Map geometry audit reports source locality without rewriting indices")
{
    assets::Scene scene;
    auto& mesh = scene.meshes.emplace_back();
    auto& first = mesh.primitives.emplace_back();
    first.vertices.resize(6);
    first.indices = {0, 1, 2, 2, 1, 3};
    auto bad = first;
    bad.indices.back() = 10;
    mesh.primitives.push_back(bad);
    bad.mode = 1;
    mesh.primitives.push_back(bad);
    const auto report = av::import::audit_map_geometry(scene);
    CHECK(report.triangle_primitives == 1);
    CHECK(report.triangles == 2);
    CHECK(report.vertex_slots == 6);
    CHECK(report.referenced_vertices == 4);
    CHECK(report.unused_vertices == 2);
    CHECK(report.cache16_misses == 4);
    CHECK(report.cache32_misses == 4);
    CHECK(report.malformed_primitives == 1);
    CHECK(report.small_primitives == 1);
    CHECK(report.unbound_primitives == 1);
    CHECK(report.used_materials == 0);
    CHECK(report.skipped_modes == 1);
    CHECK(scene.meshes[0].primitives[0].indices == std::vector<std::uint32_t>{0, 1, 2, 2, 1, 3});
}

TEST_CASE("Supplemental GLB removes named geometry and preserves source node indices")
{
    av::import::Inputs inputs;
    inputs.glb = assets::SourceFile{"base.glb", make_glb()};
    const auto write_extra = [](const char* name) {
        return assets::SourceFile{"supplement.glb", make_glb([name](json& gltf) {
            if (name) {
                gltf["scenes"][0]["extras"]["removedNodes"] = json::array({name});
            }
        }, "supplement.glb")};
    };

    inputs.extra_glb = write_extra("instance1");
    const auto scene = inputs.build(0).scene;
    REQUIRE(scene.nodes.size() == 6);
    CHECK(scene.nodes[1].name == "instance1");
    CHECK(scene.nodes[1].mesh == assets::no_index);
    CHECK(scene.nodes[1].parent == 0);
    CHECK(scene.nodes[2].name == "instance2");
    CHECK(scene.nodes[2].mesh == 0);
    CHECK(scene.nodes[4].mesh == 1);
    CHECK(scene.nodes[4].parent == 3);
    CHECK(scene.roots == std::vector<std::uint32_t>{0, 3});

    inputs.extra_glb = write_extra(nullptr);
    CHECK(inputs.build(0).scene.nodes[1].mesh == 0);

    inputs.extra_glb = write_extra("unknown");
    CHECK_THROWS_WITH(static_cast<void>(inputs.build(0)),
                      "supplement.glb: removedNodes names an unknown base node: unknown");

    const auto removal_only = make_glb([](json& gltf) {
        gltf = json::parse(R"({"asset":{"version":"2.0"},
            "scenes":[{"extras":{"removedNodes":["instance2"]}}],"scene":0})");
    }, "removal-only.glb");
    inputs.extra_glb = assets::SourceFile{"removal-only.glb", removal_only};
    const auto base = inputs.build(0).scene;
    REQUIRE(base.nodes.size() == 3);
    CHECK(base.nodes[2].mesh == assets::no_index);
}

