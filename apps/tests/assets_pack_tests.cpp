#include "av/assets/pack.hpp"
#include "../import/skin_plan.hpp"
#include "../import/sources.hpp"
#include "collection_catalog.hpp"

#include <doctest/doctest.h>
#ifndef _WIN32
#include <windows.h> // _putenv_s
#endif

#include <cstdlib>
#include <fstream>

TEST_CASE("map importer changes invalidate output packs independently of lighting")
{
    av::import::Inputs inputs;
    constexpr std::uint64_t source_key = 123;
    inputs.glb = av::assets::SourceFile{"aim-viewmodel/example.glb", {}};
    CHECK(inputs.pack_key(source_key) == source_key);
    inputs.glb->name = "aim-maps/example.glb";
    CHECK(inputs.pack_key(source_key) != source_key);
    CHECK(inputs.pack_key(source_key) != inputs.pack_key(source_key + 1));
}

TEST_CASE("asset pack round-trips data and detects stale, corrupt and truncated content")
{
    namespace assets = av::assets;
    namespace fs = std::filesystem;
    unsigned shipped_version = 0;
    REQUIRE(static_cast<bool>(std::ifstream(fs::path(AV_TEST_SOURCE_ROOT) /
                                           "data/pack-version.txt") >> shipped_version));
    CHECK(shipped_version == assets::pack_version);
    const auto root = fs::path(AV_TEST_SCRATCH) / "assets";
    fs::create_directories(root);
    const auto source = root / "source.json";
    const auto path = root / "asset.pack";
    std::ofstream(source, std::ios::binary) << "first";
    const std::array inputs{assets::SourceFile{"test/source.json", source}};

    assets::Pack pack;
    pack.source_key = assets::hash_sources(inputs);
    auto& mesh = pack.scene.meshes.emplace_back();
    mesh.name = "mesh";
    auto& primitive = mesh.primitives.emplace_back();
    primitive.vertices.emplace_back().position = {1, 2, 3};
    primitive.indices = {0};
    pack.scene.nodes.emplace_back().mesh = 0;
    pack.scene.roots = {0};
    pack.scene.materials.emplace_back().normal_texture.texture = 1;
    pack.blobs.push_back({"test/source.json", assets::read_asset_bytes(source)});
    pack.images.push_back({"test/atlas.png",
                           {assets::TextureFormat::rgba8, false, {{1, 1, {8, 9, 1, 0}}}}});
    const std::vector<std::uint8_t> atlas(256 * 256 * 4, 0x8f);
    pack.images.push_back({"test/lightmap.irr",
                           {assets::TextureFormat::rgba8, false, {{256, 256, atlas}}}});
    assets::write_pack(path, pack);
    CHECK(assets::pack_is_current(path, pack.source_key));
    CHECK(fs::file_size(path) < 8192);

    const auto result = assets::read_pack(path);
    REQUIRE(result.scene.counts() == pack.scene.counts());
    CHECK(result.scene.meshes[0].name == "mesh");
    CHECK(result.scene.meshes[0].primitives[0].vertices[0].position ==
          std::array<float, 3>{1, 2, 3});
    CHECK(result.scene.nodes[0].mesh == 0);
    CHECK(result.scene.roots == std::vector<std::uint32_t>{0});
    CHECK(result.scene.materials[0].normal_texture.texture == 1);
    REQUIRE(result.blobs.size() == 1);
    CHECK(result.blobs[0].name == "test/source.json");
    CHECK(result.blobs[0].bytes == pack.blobs[0].bytes);
    REQUIRE(result.images.size() == 2);
    CHECK(result.images[0].texture.mips[0].bytes == std::vector<std::uint8_t>{8, 9, 1, 0});
    CHECK(result.images[1].texture.mips[0].bytes == atlas);

    pack.images.push_back({"aim-maps/test.minimap.png",
                           {assets::TextureFormat::rgba8, false, {{1, 1, {4, 5, 6, 7}}}}});
    pack.blobs.push_back({"aim-maps/test.minimap.json", {std::byte{'{'}, std::byte{'}'}}});
    const auto minimap = assets::map_minimap(pack, "test");
    CHECK(minimap.map == "test");
    CHECK(minimap.picture.bytes == std::vector<std::uint8_t>{4, 5, 6, 7});
    CHECK(minimap.layout == "{}");
    CHECK(assets::map_minimap(result, "test").picture.bytes.empty());

    std::ofstream(source, std::ios::binary) << "other";
    CHECK_FALSE(assets::pack_is_current(path, assets::hash_sources(inputs)));

    {
        std::fstream stream(path, std::ios::binary | std::ios::in | std::ios::out);
        stream.seekp(-1, std::ios::end);
        stream.put('x');
    }
    CHECK_THROWS_WITH((void)assets::read_pack(path), doctest::Contains("pack checksum mismatch"));
    CHECK_FALSE(assets::pack_is_current(path, pack.source_key));

    assets::write_pack(path, pack);
    CHECK(assets::pack_is_current(path, pack.source_key));
    fs::resize_file(path, fs::file_size(path) - 1);
    CHECK_THROWS_WITH((void)assets::read_pack(path), doctest::Contains("pack payload length mismatch"));
}

namespace {

struct ScopedEnv {
    const char* name;
    std::string previous;
    bool had_value = false;

    ScopedEnv(const char* key, const std::string& value) : name(key)
    {
        if (const char* current = std::getenv(key)) {
            had_value = true;
            previous = current;
        }
        _putenv_s(key, value.c_str());
    }

    ~ScopedEnv()
    {
        _putenv_s(name, had_value ? previous.c_str() : "");
    }
};

} // namespace

TEST_CASE("viewmodel import includes the default Soulstrife noise once")
{
    const auto root = std::filesystem::path(AV_TEST_SCRATCH) / "soulstrife-inputs";
    const auto dir = root / "assets-local" / "aim-viewmodel";
    std::filesystem::create_directories(dir);
    const ScopedEnv assets("AIMVAL_ASSETS", dir.parent_path().string());
    std::ofstream(dir / "sample.json") << R"({"skinFx":{"module":"soulstrife-fx.mjs"}})";
    std::ofstream(dir / "sample.bin") << "mesh";
    std::ofstream(dir / "solarstride-fx-t-noise-1-003.png") << "noise";
    const auto inputs = av::import::Sources(root).viewmodel("sample");
    CHECK(std::ranges::count_if(inputs.files, [](const auto& file) {
        return file.name == "aim-viewmodel/solarstride-fx-t-noise-1-003.png";
    }) == 1);
}

