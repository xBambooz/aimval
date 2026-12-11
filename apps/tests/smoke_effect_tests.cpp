#include "av/render/smoke_effect.hpp"

#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace {

using Json = nlohmann::json;

struct Fixture {
    std::filesystem::path root;
    std::filesystem::path json;

    Fixture()
    {
        root = std::filesystem::temp_directory_path() / "aimval-smoke-effect-test";
        std::filesystem::create_directories(root);
        json = root / "omen-enemy.json";

        Json pack;
        pack["agent"] = "omen";
        pack["team"] = "enemy";
        pack["bin"] = "omen.bin";
        pack["telegraphLead"] = 1.5;
        pack["lift"] = 65;
        pack["phases"] = Json::array({
            {{"role", "loop"}, {"system", "Loop"}, {"scale", .5}},
            {{"role", "telegraph"}, {"system", "Warn"}, {"scale", 1}},
            {{"role", "outro"}, {"system", "Outro"}, {"scale", 1}},
        });
        pack["systems"] = Json::object();
        pack["systems"]["Loop"] = {{"emitters", Json::array({{
            {"i", 0}, {"local", true}, {"delay", 0}, {"duration", 1}, {"loops", 1},
            {"burst", Json::array({{1, -1, 0}})},
            {"rate", {{"op", 1}, {"n", 1}, {"st", 1}, {"v", {0}}}},
            {"burstScale", {{"op", 1}, {"n", 1}, {"st", 1}, {"v", {1}}}},
            {"matId", "sprite"}, {"align", "Square"}, {"sub", Json::array({3, 3})},
            {"mods", Json::array({
                {{"t", "life"}, {"d", {{"v", {2}}}}},
                {{"t", "size"}, {"d", {{"st", 3}, {"v", {100, 100, 100}}}}},
                {{"t", "col_life"}, {"c", {{"st", 3}, {"v", {.2, .2, .3}}}},
                 {"a", {{"v", {1, 0}}}}},
            })},
        }})}};
        pack["systems"]["Warn"] = {{"emitters", Json::array({{
            {"i", 0}, {"local", true}, {"delay", 0}, {"duration", 1}, {"loops", 1},
            {"burst", Json::array({{1, -1, 0}})},
            {"matId", "mesh"}, {"mesh", "Dome"}, {"mods", Json::array({
                {{"t", "life"}, {"d", {{"v", {1}}}}},
                {{"t", "size"}, {"d", {{"st", 3}, {"v", {10, 10, 10}}}}},
            })},
        }})}};
        pack["systems"]["Outro"] = {{"emitters", Json::array({{
            {"i", 0}, {"local", true}, {"delay", 0}, {"duration", 1}, {"loops", 1},
            {"burst", Json::array({{1, -1, 0}})},
            {"matId", "mesh"}, {"mesh", "Dome"}, {"mods", Json::array({
                {{"t", "life"}, {"d", {{"v", {1}}}}},
                {{"t", "size"}, {"d", {{"st", 3}, {"v", {10, 10, 10}}}}},
            })},
        }})}};
        pack["materials"] = {
            {"sprite", {{"blend", "Additive"}, {"twoSided", true},
                        {"textures", {{"fs_t0", {{"kind", "asset"}, {"image", 0}}}}}}},
            {"mesh", {{"blend", "Translucent"}, {"twoSided", true},
                      {"textures", {{"fs_t0", {{"kind", "asset"}, {"image", 1}}}}}}},
        };
        pack["meshes"] = {
            {"Dome", {{"vertices", 3}, {"indices", 3}, {"uvChannels", 1}, {"hasColors", false},
                      {"offset", 0}, {"byteLength", 120}}},
        };

        std::ofstream(json) << pack.dump();

        // Mesh: positions, attribute2, normals, uv0, indices. One 2 m triangle.
        std::vector<std::uint8_t> bin;
        auto put = [&](float value) {
            std::uint8_t bytes[4];
            std::memcpy(bytes, &value, 4);
            bin.insert(bin.end(), bytes, bytes + 4);
        };
        auto put_u32 = [&](std::uint32_t value) {
            std::uint8_t bytes[4];
            std::memcpy(bytes, &value, 4);
            bin.insert(bin.end(), bytes, bytes + 4);
        };
        const float positions[9]{-100, 0, 0, 100, 0, 0, 0, 200, 0};
        for (float v : positions) put(v);
        for (int i = 0; i < 12; ++i) put(0);
        for (int i = 0; i < 9; ++i) put(0);
        for (int i = 0; i < 6; ++i) put(0);
        put_u32(0);
        put_u32(1);
        put_u32(2);
        std::ofstream(root / "omen.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(bin.data()),
                   static_cast<std::streamsize>(bin.size()));
    }

    ~Fixture()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

} // namespace

TEST_CASE("Smoke packs load phases, emitters, materials and meshes")
{
    const Fixture fixture;
    const auto pack = av::render::load_smoke_pack(fixture.json);
    REQUIRE(pack.has_value());
    CHECK(pack->agent == "omen");
    CHECK(pack->team == "enemy");
    CHECK(pack->phases.size() == 3);
    CHECK(pack->phases[0].role == av::render::SmokeRole::loop);
    CHECK(pack->systems.size() == 3);
    CHECK(pack->materials.size() == 2);
    REQUIRE(pack->meshes.size() == 1);
    const auto* loop_system = pack->system("Loop");
    REQUIRE(loop_system != nullptr);
    REQUIRE(loop_system->emitters.size() == 1);
    REQUIRE(loop_system->emitters[0].mods.size() == 3);
    CHECK(loop_system->emitters[0].mods[1].kind == av::render::SmokeMod::Kind::size);
    CHECK(loop_system->emitters[0].mods[1].value.components == 3);
    CHECK(loop_system->emitters[0].mods[1].value.values.size() == 3);
    CHECK(loop_system->emitters[0].mods[1].value.vector(0, nullptr)[0] == doctest::Approx(100.f));
    CHECK(pack->meshes[0].name == "Dome");
    CHECK(pack->meshes[0].vertices.size() == 3);
    CHECK(pack->meshes[0].indices.size() == 3);
    // Pack (x, y, z) cm maps to AimVal (y, z, -x) metres.
    CHECK(pack->meshes[0].vertices[1].position[0] == doctest::Approx(0.f));
    CHECK(pack->meshes[0].vertices[1].position[1] == doctest::Approx(0.f));
    CHECK(pack->meshes[0].vertices[1].position[2] == doctest::Approx(-1.f));
    const auto* sprite = pack->material("sprite");
    REQUIRE(sprite != nullptr);
    CHECK(sprite->blend == av::render::SmokeBlend::additive);
    CHECK(sprite->texture == "0.png");
}

TEST_CASE("Smoke simulation follows the openVaim phase schedule")
{
    const Fixture fixture;
    const auto pack = av::render::load_smoke_pack(fixture.json);
    REQUIRE(pack.has_value());

    av::render::SmokeEffect effect(&*pack, 14.7f, 1.f, 4.1f);
    REQUIRE(effect.draws().size() == 3);
    // Loop starts at zero, telegraph and outro wait for the end of the hold.
    CHECK(effect.draws()[0].startTime == doctest::Approx(0.f));
    CHECK(effect.draws()[1].startTime == doctest::Approx(13.2f));
    CHECK(effect.draws()[2].startTime == doctest::Approx(14.7f));

    effect.simulate_to(.2f);
    CHECK(effect.draws()[0].role == av::render::SmokeRole::loop);
    CHECK(effect.draws()[0].particles.size() == 1);
    CHECK(effect.draws()[0].particles[0].position[1] == doctest::Approx(.65f));
    CHECK(effect.draws()[0].particles[0].size[0] == doctest::Approx(.5f));
    CHECK(effect.draws()[1].particles.empty());

    effect.simulate_to(13.5f);
    CHECK(effect.draws()[1].particles.size() == 1);
    CHECK(effect.draws()[2].particles.empty());

    effect.simulate_to(15.f);
    CHECK(effect.draws()[0].particles.empty());
    CHECK(effect.draws()[2].particles.size() == 1);
    // The loop system stopped spawning at the hold end.
    CHECK(effect.draws()[0].spawnDone);
}

TEST_CASE("Smoke simulation restarts deterministically when the age goes backwards")
{
    const Fixture fixture;
    const auto pack = av::render::load_smoke_pack(fixture.json);
    REQUIRE(pack.has_value());
    av::render::SmokeEffect effect(&*pack, 14.7f, 1.f, 4.1f);
    effect.simulate_to(1.f);
    const auto first = effect.draws()[0].particles[0].position;
    effect.simulate_to(.5f);
    CHECK(effect.draws()[0].particles[0].position == first);
}

TEST_CASE("A missing smoke pack loads as absent")
{
    const auto pack = av::render::load_smoke_pack(
        std::filesystem::temp_directory_path() / "aimval-no-such-smoke.json");
    CHECK_FALSE(pack.has_value());
}
