#include "../client/drill_audio.hpp"
#include "../client/footstep_path.hpp"
#include "../import/audio_reference.hpp"
#include "av/audio/ability_cues.hpp"
#include "av/sim/hitscan.hpp"
#include "sim_drill_fixture.hpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#ifndef _WIN32
#include <windows.h> // _wgetenv
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <numeric>
#include <set>
#include <tuple>

namespace {

using namespace av::sim;
using av::audio::Mixer;
namespace fs = std::filesystem;

bool have_upstream()
{
    if (fs::is_directory(test::upstream() / "app/site/aim-audio")) {
        return true;
    }
    std::cout << "Skipping audio asset checks: upstream audio clone unavailable\n";
    return false;
}

struct AssetsOverride {
    std::wstring previous;
    bool existed{};

    explicit AssetsOverride(const fs::path& path)
    {
        if (const auto* value = _wgetenv(L"AIMVAL_ASSETS")) {
            previous = value;
            existed = true;
        }
        _wputenv_s(L"AIMVAL_ASSETS", path.c_str());
    }
    ~AssetsOverride()
    {
        _wputenv_s(L"AIMVAL_ASSETS", existed ? previous.c_str() : L"");
    }
};

}

TEST_CASE("Ability audio catalog contains the upstream clips")
{
    const auto references = av::audio::ability_references();
    const std::set<std::string> unique(references.begin(), references.end());
    CHECK(references.size() == 74);
    CHECK(unique.size() == references.size());
    const av::audio::Bank bank(test::root);
    const auto all = bank.references();
    for (const auto& reference : references) {
        CAPTURE(reference);
        CHECK(std::ranges::find(all, reference) != all.end());
        if (have_upstream()) {
            const auto path = bank.resolve(reference);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }
}

TEST_CASE("Authored source stock audio uses distinct Chamber acquisitions and stock fallback")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-stock-source-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto stock = root / "assets-local/stock-s0";
    fs::create_directories(stock / "clips");
    const auto path = [](char id) {
        return "stock-s0/clips/" + std::string(64, id) + ".wav";
    };
    const auto clip = [&](char id, unsigned delay = 0) {
        return nlohmann::json{{"path", path(id)}, {"gain", .75}, {"delay_ms", delay}};
    };
    const auto row = [&](char id) { return nlohmann::json::array({nlohmann::json::array({clip(id)})}); };
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    for (const auto id : {'a', 'b', 'c', 'd', 'e', 'f'})
        REQUIRE(av::audio::write_wave(root / "assets-local" / path(id), tone));
    const nlohmann::json manifest{{"version", 1}, {"weapons", {
        {"tourdeforce", {{"fire", row('a')}, {"equip", row('b')}, {"equip_initial",
            nlohmann::json::array({nlohmann::json::array({clip('c')}),
                nlohmann::json::array({clip('d', 100)})})}}},
        {"headhunter", {{"equip", row('e')}}},
        {"vandal", {{"fire", row('f')}, {"enemy_equip", row('f')}}}
    }}};
    std::ofstream(stock / "manifest.json") << manifest;
    const auto custom = root / "assets-local/media/prime-vandal";
    fs::create_directories(custom);
    fs::create_directories(root / "data/skins");
    std::ofstream(root / "data/skins/registry.json") <<
        R"({"skins":[{"weapon":"vandal","family":"prime-vandal","media":"prime-vandal"}]})";
    std::ofstream(custom / "actions.json") << R"({"actions":{"equip":1}})";
    REQUIRE(av::audio::write_wave(custom / "equip.wav", tone));
    {
        AssetsOverride override(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer(false);
        const auto before = mixer.voices_started();
        REQUIRE(bank.play(mixer, Cue::equip, "tourdeforce", {}, 1, {}, {}, false, true,
                          av::unknown_step_surface, {.equip_initial = true}));
        CHECK(mixer.voices_started() == before + 2);
        CHECK(bank.last_clip().path == path('d'));
        REQUIRE(bank.play(mixer, Cue::equip, "tourdeforce"));
        CHECK(bank.last_clip().path == path('b'));
        REQUIRE(bank.play(mixer, Cue::fire, "tourdeforce"));
        CHECK(bank.last_clip().path == path('a'));
        REQUIRE(bank.play(mixer, Cue::equip, "headhunter"));
        CHECK(bank.last_clip().path == path('e'));
        REQUIRE(bank.play(mixer, Cue::fire, "vandal", "default-vandal"));
        CHECK(bank.last_clip().path == path('f'));
        REQUIRE(bank.play(mixer, Cue::fire, "vandal", "champions-vandal-mvp"));
        CHECK(bank.last_clip().path == path('f'));
        REQUIRE(bank.play(mixer, Cue::equip, "vandal", "default-vandal", 1, glm::vec3{1, 0, 0},
                          {}, false, true));
        CHECK(bank.last_clip().path == path('f'));
        REQUIRE(bank.play(mixer, Cue::equip, "vandal", "prime-vandal", 1, glm::vec3{1, 0, 0},
                          {}, false, true));
        CHECK(bank.last_clip().path == "media/prime-vandal/equip.wav");
        CHECK_FALSE(bank.play(mixer, Cue::equip, "vandal", "default-vandal", 1,
                              glm::vec3{1, 0, 0}, {}, false, false));
        const auto refs = bank.references();
        CHECK(std::ranges::find(refs, path('d')) != refs.end());
        // The importer must admit the complete, content-addressed stock references.
        CHECK(std::ranges::find(refs, "stock-s0/manifest.json") != refs.end());
        for (const auto& ref : refs)
            if (ref.starts_with("stock-s0/")) CHECK(av::import::valid_audio_reference(ref));
    }
    REQUIRE(fs::remove(root / "assets-local" / path('d')));
    {
        AssetsOverride override(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer(false);
        const auto before = mixer.voices_started();
        REQUIRE(bank.play(mixer, Cue::equip, "tourdeforce", {}, 1, {}, {}, false, true,
                          av::unknown_step_surface, {.equip_initial = true}));
        CHECK(mixer.voices_started() == before + 1);
        CHECK(bank.last_clip().path == path('b'));
    }
    fs::remove_all(root);
}

TEST_CASE("Imported standard melee packs resolve safely")
{
    const auto root = fs::temp_directory_path() / ("aimval-melee-pack-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto manifest = root / "assets-local/media/melee-test-123/actions.json";
    fs::create_directories(manifest.parent_path());
    std::ofstream(manifest) << "{}";
    {
        AssetsOverride override(root / "assets-local");
        av::audio::Bank bank(root);
        CHECK(bank.resolved_melee_pack("test-123-standard") == "melee-test-123");
        CHECK(bank.resolved_melee_pack("missing-standard").empty());
        CHECK(bank.resolved_melee_pack("../test-123-standard").empty());
        CHECK(bank.resolved_melee_pack("Test-123-standard").empty());
        CHECK(bank.resolved_melee_pack("-standard").empty());
        CHECK(bank.resolved_melee_pack("test-123-blue") == "melee-test-123");
        CHECK(bank.resolved_melee_pack("orange-butterfly") == "blackmarket-butterfly");
    }
    fs::remove_all(root);
}

TEST_CASE("Bare skin IDs use imported fire when the built-in route has no fire")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-skin-fire-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    fs::create_directories(root / "data/skins");
    std::ofstream(root / "data/skins/registry.json") << R"({"skins":[
        {"family":"recon-phantom","weapon":"phantom","media":"recon-phantom"},
        {"family":"bare-audio-fixture-vandal","weapon":"vandal","media":"bare-audio-fixture-vandal"}
    ]})";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    const std::pair<const char*, const char*> skins[] = {
        {"phantom", "recon-phantom"}, {"vandal", "bare-audio-fixture-vandal"}};
    for (const auto& [weapon, skin] : skins) {
        const auto folder = assets / "media" / skin;
        fs::create_directories(folder);
        std::ofstream(folder / "actions.json") << R"({"actions":{"fire1":1,"fire2":1}})";
        REQUIRE(av::audio::write_wave(folder / "fire1.wav", tone));
        REQUIRE(av::audio::write_wave(folder / "fire2.wav", tone));
    }
    {
        AssetsOverride override(assets);
        av::audio::Bank bank(root);
        Mixer mixer(false);
        for (const auto& [weapon, skin] : skins) {
            CAPTURE(std::string_view(skin));
            const std::string prefix = std::string("media/") + skin + "/";
            REQUIRE(bank.play(mixer, Cue::fire, weapon, skin, 1));
            CHECK(bank.last_clip().path == prefix + "fire1.wav");
            REQUIRE(bank.play(mixer, Cue::alternate, weapon, skin, 1));
            CHECK(bank.last_clip().path == prefix + "fire2.wav");
        }
    }
    fs::remove_all(root);
}

TEST_CASE("Standard skin packs preserve their family's fire and action audio")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-standard-audio-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    fs::create_directories(root / "data/skins");
    auto registry = nlohmann::json::array();
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    constexpr std::array cues{std::pair{Cue::equip, "equip"}, std::pair{Cue::reload, "reload"},
                              std::pair{Cue::inspect, "inspect"}};
    constexpr std::tuple<const char*, const char*, int> families[] = {
        {"phantom", "blastx-phantom", 1}, {"phantom", "mystbloom-phantom", 5},
        {"phantom", "oni-phantom", 0}, {"guardian", "prime-guardian", 1},
        {"vandal", "prime-vandal", 0}, {"vandal", "primordium-vandal", 1},
        {"phantom", "recon-phantom", 0}, {"vandal", "rogue-vandal", 0},
        {"vandal", "singularity-vandal", 0}, {"vandal", "singularity-vandal-standard", 0},
    };
    for (const auto& [weapon, id, built_in_fire] : families) {
        const auto local = std::string(id) + "-fixture";
        const auto folder = assets / "media" / local;
        fs::create_directories(folder);
        registry.push_back({{"weapon", weapon}, {"family", id}, {"media", local}});
        std::ofstream(folder / "actions.json") << nlohmann::json{{"actions",
            {{"fire1", built_in_fire == 0 ? 1 : 0}, {"equip", 1}, {"reload", 1}, {"inspect", 1}}}};
        for (const auto& [cue, name] : cues)
            REQUIRE(av::audio::write_wave(folder / (std::string(name) + ".wav"), tone));
        if (built_in_fire == 0) {
            REQUIRE(av::audio::write_wave(folder / "fire1.wav", tone));
        } else {
            const auto built_in = assets / "media" / id;
            fs::create_directories(built_in);
            for (int i = 1; i <= built_in_fire; ++i) {
                const auto file = built_in_fire == 1 ? "fire.wav" : "fire" + std::to_string(i) + ".wav";
                REQUIRE(av::audio::write_wave(built_in / file, tone));
            }
        }
    }
    {
        const auto timeline = assets / "aim-audio/primordium-vandal";
        fs::create_directories(timeline);
        std::ofstream(timeline / "timelines.json") <<
            R"({"reload":[],"inspect":[{"at":0.1,"files":["built-in.wav"]}]})";
        REQUIRE(av::audio::write_wave(timeline / "built-in.wav", tone));
        auto distinct_standard = registry.back();
        registry.erase(registry.size() - 1);
        const auto registry_path = root / "data/skins/registry.json";
        std::ofstream(registry_path) << nlohmann::json{{"skins", registry}};
        AssetsOverride override(assets);
        av::audio::Bank bank(root);
        Mixer mixer(false);
        for (const auto& [weapon, id, built_in_fire] : families) {
            if (std::string_view(id).ends_with("-standard")) continue;
            const auto family = std::string(id);
            const auto local = "media/" + family + "-fixture/";
            const auto fire = built_in_fire == 0 ? local : "media/" + family + "/";
            for (const auto& selection : {family, family + "-standard"}) {
                CAPTURE(selection);
                REQUIRE(bank.play(mixer, Cue::fire, weapon, selection));
                CHECK(bank.last_clip().path.starts_with(fire + "fire"));
                for (const auto& [cue, name] : cues) {
                    const auto before = mixer.voices_started();
                    REQUIRE(bank.play(mixer, cue, weapon, selection));
                    CHECK(bank.last_clip().path == local + name + ".wav");
                    if (cue == Cue::inspect && family == "primordium-vandal") {
                        CHECK(mixer.voices_started() - before == 1);
                    }
                }
            }
        }
        registry.push_back(std::move(distinct_standard));
        std::ofstream(registry_path) << nlohmann::json{{"skins", registry}};
        av::audio::Bank variant_bank(root);
        constexpr auto variant = "singularity-vandal-standard";
        const auto variant_path = "media/" + std::string(variant) + "-fixture/";
        REQUIRE(variant_bank.play(mixer, Cue::fire, "vandal", variant));
        CHECK(variant_bank.last_clip().path == variant_path + "fire1.wav");
        for (const auto& [cue, name] : cues) {
            REQUIRE(variant_bank.play(mixer, cue, "vandal", variant));
            CHECK(variant_bank.last_clip().path == variant_path + name + ".wav");
        }
        mixer.stop();
        REQUIRE(fs::remove(assets / "media/primordium-vandal-fixture/inspect.wav"));
        av::audio::Bank fallback_bank(root);
        const auto before = mixer.voices_started();
        REQUIRE(fallback_bank.play(mixer, Cue::inspect, "vandal", "primordium-vandal"));
        CHECK(mixer.voices_started() - before == 1);
        CHECK(fallback_bank.last_clip().path == "aim-audio/primordium-vandal/built-in.wav");
    }
    fs::remove_all(root);
}

TEST_CASE("Champions MVP shares the source Champions Vandal fire bank")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-champions-fire-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto relative = fs::path("media/champions-vandal/fire.wav");
    fs::create_directories((root / "assets-local" / relative).parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    REQUIRE(av::audio::write_wave(root / "assets-local" / relative, tone));
    {
        AssetsOverride override(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer(false);
        for (const auto* skin : {"champions-vandal", "champions-vandal-mvp"}) {
            REQUIRE(bank.play(mixer, Cue::fire, "vandal", skin));
            CHECK(bank.last_clip().path == relative.generic_string());
        }
    }
    fs::remove_all(root);
}

TEST_CASE("Melee variants use registry source action folders and never silence stock swings")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-melee-variant-audio-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    fs::create_directories(root / "data/skins");
    std::ofstream(root / "data/skins/registry.json") << R"({"skins":[
        {"family":"fixture-knife","weapon":"melee","media":"source-melee-folder",
         "variants":[{"id":"fixture-knife-custom"}]},
        {"family":"unsafe-knife","weapon":"melee","media":"../bad"}
    ]})";
    for (const auto* folder : {"source-melee-folder", "melee-tactical", "melee-reaver-butterfly-knife"}) {
        const auto dir = assets / "media" / folder;
        fs::create_directories(dir);
        std::ofstream(dir / "actions.json") << R"({"actions":{"attack1":1,"heavy":1,"equip":1}})";
        for (const auto* action : {"attack1.wav", "heavy.wav", "equip.wav"})
            REQUIRE(av::audio::write_wave(dir / action, tone));
    }
    {
        AssetsOverride override(assets);
        av::audio::Bank bank(root);
        Mixer local(false), remote(false);
        std::string clip;
        for (const auto* skin : {"fixture-knife", "fixture-knife-standard", "fixture-knife-custom"}) {
            CAPTURE(skin);
            CHECK(bank.resolved_melee_pack(skin) == "source-melee-folder");
            const auto before = local.voices_started();
            REQUIRE(bank.play_melee(local, skin, false, false, false, 0,
                                    av::melee::NaruForm::katana, false, &clip));
            CHECK(clip == "media/source-melee-folder/attack1.wav");
            CHECK(local.voices_started() == before + 1);
            REQUIRE(bank.play(remote, Cue::alternate, "melee", skin, 1, glm::vec3(2, 0, 0)));
            CHECK(bank.last_clip().path == "media/source-melee-folder/heavy.wav");
            CHECK(bank.last_clip().spatial);
        }
        aimval::DrillAudio actor_audio(root, false);
        actor_audio.local_cue(Cue::equip, "melee", "fixture-knife-custom");
        CHECK(actor_audio.bank().last_clip().path == "media/source-melee-folder/equip.wav");
        CHECK_FALSE(actor_audio.bank().last_clip().spatial);
        actor_audio.remote_melee("fixture-knife-custom", 0, {2, 0, 0}, false);
        CHECK(actor_audio.bank().last_clip().path == "media/source-melee-folder/attack1.wav");
        CHECK(actor_audio.bank().last_clip().spatial);
        CHECK(bank.resolved_melee_pack("unsafe-knife").empty());
        CHECK(bank.resolved_melee_pack("reaver-butterfly-knife") == "melee-reaver-butterfly-knife");
        REQUIRE(bank.play_melee(local, "missing-melee", false, false, true, 0,
                                av::melee::NaruForm::katana, false, &clip));
        CHECK(clip == "media/melee-tactical/heavy.wav");
        const auto before = local.voices_started();
        CHECK_FALSE(bank.play_melee(local, "missing-melee", false, true, false, 0,
                                    av::melee::NaruForm::katana, false, &clip));
        CHECK(local.voices_started() == before);
        for (const auto& [skin, folder] : std::array{
                 std::pair{"prime-axe-standard", "melee-prime-axe"},
                 std::pair{"black-market-butterfly-knife-standard", "blackmarket-butterfly"},
                 std::pair{"soulstrife-scythe-standard", "melee-soulstrife"},
                 std::pair{"kuronami-no-yaiba-standard", "melee-kuronami"},
                 std::pair{"xenohunter-knife-standard", "melee-xenohunter"},
                 std::pair{"champions-2021-karambit-standard", "melee-champions-2021"},
                 std::pair{"vct-2026-sigil-standard", "melee-vct-2026"},
                 std::pair{"vct-2025-karambit-standard", "melee-vct-2025"},
                 std::pair{"ruined-king-blade-standard", "melee-ruined-king-blade"}})
            CHECK(bank.melee_pack(skin) == folder);
    }
    fs::remove_all(root);
}

TEST_CASE("Registered melee source actions survive audio package staging")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-melee-audio-stage-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto source = root / "source";
    const auto staged = root / "staged";
    const auto source_assets = source / "assets-local";
    const auto packed_assets = staged / "content/audio";
    const auto registry_relative = fs::path("data/skins/registry.json");
    const auto registry = source /
        registry_relative;
    fs::create_directories(registry.parent_path());
    std::ofstream(registry) << R"({"skins":[
        {"family":"fixture-knife","weapon":"melee","media":"source-melee-folder",
         "variants":[{"id":"fixture-knife-custom"}]},
        {"family":"fixture-bare","weapon":"melee","variants":[{"id":"fixture-bare-standard"}]}
    ]})";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    for (const auto* pack : {"source-melee-folder", "melee-fixture-bare"}) {
        const auto folder = source_assets / "media" / pack;
        fs::create_directories(folder);
        std::ofstream(folder / "actions.json") << R"({"actions":{"attack1":1,"heavy":1,"equip":1,"../bad":1}})";
        for (const auto* name : {"attack1.wav", "heavy.wav", "equip.wav"})
            REQUIRE(av::audio::write_wave(folder / name, tone));
    }
    {
        AssetsOverride override(source_assets);
        av::audio::Bank bank(source);
        const auto refs = bank.references();
        for (const auto* pack : {"source-melee-folder", "melee-fixture-bare"}) {
            for (const auto* name : {"actions.json", "attack1.wav", "heavy.wav", "equip.wav"}) {
                const auto relative = "media/" + std::string(pack) + "/" + name;
                CHECK(std::ranges::count(refs, relative) == 1);
                const auto from = bank.resolve(relative);
                REQUIRE(from);
                const auto to = packed_assets / relative;
                fs::create_directories(to.parent_path());
                fs::copy_file(*from, to);
            }
            CHECK(std::ranges::find(refs, "media/" + std::string(pack) + "/../bad.wav") == refs.end());
        }
    }
    fs::create_directories((staged / registry_relative).parent_path());
    fs::copy_file(registry, staged / registry_relative);
    {
        AssetsOverride override(packed_assets);
        av::audio::Bank bank(staged);
        Mixer mixer(false);
        for (const auto& [skin, pack] : std::array{
                std::pair{"fixture-knife-custom", "source-melee-folder"},
                std::pair{"fixture-bare-standard", "melee-fixture-bare"}}) {
            std::string clip;
            REQUIRE(bank.play_melee(mixer, skin, false, false, true, 0,
                                    av::melee::NaruForm::katana, false, &clip));
            CHECK(clip == "media/" + std::string(pack) + "/heavy.wav");
        }
    }
    fs::remove_all(root);
}

TEST_CASE("Switching to an ability weapon cancels pending gun foley")
{
    const auto root = fs::temp_directory_path() / ("aimval-ability-foley-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    const auto clip = root / "action.wav";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(clip, tone));
    {
        AssetsOverride override(root);
        aimval::DrillAudio audio(root, false);
        PlayerState player{};
        player.grounded = true;
        MovementPose pose{};
        WeaponDefinition weapon{};
        weapon.id = "vandal";
        WeaponState gun{};
        gun.tick = 1;
        audio.step(player, pose, weapon, gun, 0, 1);
        REQUIRE(audio.mixer.play(clip, 1.f, 1.f, {}, av::audio::VoiceGroup::action, 100));
        weapon.id = "bladestorm";
        gun.tick = 2;
        audio.step(player, pose, weapon, gun, 0, 2, false, true);
        std::vector<float> output(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(audio.mixer.render(output));
        CHECK(std::ranges::all_of(output, [](float sample) { return std::abs(sample) < 1e-5f; }));
    }
    fs::remove_all(root);
}

TEST_CASE("Skin action folders match upstream")
{
    using av::audio::Bank;
    CHECK(Bank::rifle_folder("vandal", "") == "default-vandal");
    CHECK(Bank::rifle_folder("vandal", "champions-vandal-mvp") == "champions-vandal");
    CHECK(Bank::rifle_folder("vandal", "rgx-vandal-blue") == "rgx-vandal-yellow");
    CHECK(Bank::rifle_folder("vandal", "gaia-vandal-blue") == "gaia-vandal-orange");
    CHECK(Bank::rifle_folder("vandal", "primordium-vandal-red") == "primordium-vandal");
    CHECK(Bank::rifle_folder("vandal", "kuronami-vandal-black") == "kuronami-vandal-white");
    CHECK(Bank::rifle_folder("phantom", "recon-phantom-red") == "recon-phantom");
    CHECK(Bank::rifle_folder("phantom", "blastx-phantom") == "blastx-phantom");
    CHECK(Bank::rifle_folder("phantom", "blastx-phantom-standard") == "blastx-phantom");
    CHECK(Bank::rifle_folder("vandal", "singularity-vandal-standard") == "singularity-vandal");
    CHECK(Bank::rifle_folder("operator", "rogue-operator") == "rogue-operator");
    CHECK(Bank::rifle_folder("sheriff", "") == "");
    CHECK(Bank::melee_pack("orange-butterfly") == "blackmarket-butterfly");
    CHECK(Bank::melee_pack("half-life-crowbar") == "prime-axe");
    Bank bank(test::root);
    if (have_upstream()) {
        for (const auto* folder : {"default-vandal", "champions-vandal", "rgx-vandal-yellow",
                                   "gaia-vandal-orange", "primordium-vandal", "kuronami-vandal-white",
                                   "default-phantom", "blastx-phantom", "recon-phantom",
                                   "helix-phantom-purple", "default-operator", "rogue-operator"}) {
            CHECK(bank.resolve(std::string("media/") + folder + "/equip.wav"));
        }
        Mixer mixer(false);
        for (const auto& [weapon, skin] : std::array{
                 std::pair{"vandal", ""}, std::pair{"vandal", "champions-vandal"},
                 std::pair{"vandal", "rgx-vandal-yellow"}, std::pair{"vandal", "gaia-vandal-orange"},
                 std::pair{"vandal", "primordium-vandal"}, std::pair{"vandal", "kuronami-vandal-white"},
                 std::pair{"phantom", ""}, std::pair{"phantom", "blastx-phantom"},
                 std::pair{"phantom", "recon-phantom"}, std::pair{"phantom", "helix-phantom-purple"},
                 std::pair{"operator", ""}, std::pair{"operator", "rogue-operator"}}) {
            CAPTURE(weapon);
            CAPTURE(skin);
            CHECK(bank.play(mixer, av::audio::Cue::equip, weapon, skin, 1, {}, {}, true));
            CHECK(bank.play(mixer, av::audio::Cue::reload, weapon, skin, 1, {}, {}, true));
        }
        for (const auto* weapon : {"sheriff", "guardian", "ghost"}) {
            CHECK_FALSE(bank.play(mixer, av::audio::Cue::equip, weapon, "", 1, {}, {}, true, true));
            CHECK_FALSE(bank.play(mixer, av::audio::Cue::reload, weapon, "", 1, {}, {}, true));
            CHECK(bank.play(mixer, av::audio::Cue::reload, weapon, "", 1, {}, {}, true, true));
        }
        for (const auto& [weapon, skin] : std::array{
                 std::pair{"vandal", "champions-vandal"},
                 std::pair{"vandal", "primordium-vandal"},
                 std::pair{"sheriff", "arcane-sheriff"}}) {
            CAPTURE(weapon);
            CAPTURE(skin);
            CHECK(bank.play(mixer, av::audio::Cue::inspect, weapon, skin, 1, {}, {}, true));
        }
        for (const auto* skin : {"blackmarket-butterfly", "orange-butterfly", "half-life-crowbar"}) {
            CAPTURE(skin);
            CHECK(bank.play(mixer, av::audio::Cue::equip, "melee", skin, 1, {}, {}, true));
            CHECK(bank.play_melee(mixer, skin, false, false, false, 0,
                                  av::melee::NaruForm::katana, true));
        }
    }
}

TEST_CASE("Ability audio follows Jett and Neon simulation events once")
{
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    AbilityView view;
    state.enabled = true;
    state.agent = AgentId::jett;
    std::vector<AbilityEvent> events;
    auto tick = [&](std::uint64_t t, bool shot = false, bool alternate = false, unsigned pellets = 1) {
        audio.ability_step(state, view, events, t, shot, alternate, pellets);
        audio.ability_step(state, view, events, t, shot, alternate, pellets);
        events.clear();
    };
    const auto count = [&](std::string_view path) {
        const auto it = audio.ability_requested.find(std::string("aim-audio/") + std::string(path) + ".wav");
        return it == audio.ability_requested.end() ? 0u : it->second;
    };
    events.push_back({AbilityEventType::accepted, AbilitySlot::e});
    tick(1);
    events.push_back({AbilityEventType::accepted, AbilitySlot::q});
    tick(2);
    state.bladestormActive = true;
    events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "equip"});
    tick(3);
    state.tailwindPhase = 3;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "dash"});
    tick(4);
    state.tailwindPhase = 0;
    tick(5);
    tick(6, true);
    tick(7, true, true, 3);
    events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "equip"});
    tick(8);
    CHECK(count("jett/prime") == 1);
    CHECK(count("jett/updraft") == 1);
    CHECK(count("jett/equip") == 1);
    CHECK(count("jett/equip-weapon") == 1);
    CHECK(count("jett/dash") == 1);
    CHECK(count("jett/equip-dash") == 1);
    CHECK(count("jett/throw") == 2);
    CHECK(count("jett/burst-3") == 1);
    CHECK(count("jett/burst-last") == 1);
    state.agent = AgentId::neon;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "high-gear"});
    tick(9);
    tick(10);
    CHECK(count("neon/equip") == 1);
    CHECK(count("neon/bar-1") == 0);
    view.sprinting = true;
    tick(11);
    tick(12);
    CHECK(count("neon/bar-1") == 1);
    CHECK(count("neon/bar-2") == 1);
    view.sprinting = false;
    view.sliding = true;
    tick(13);
    tick(14);
    CHECK(count("neon/slide-1") == 1);
    CHECK(count("neon/slide-whoosh-1") == 1);
    CHECK(count("neon/slide-concrete-1") == 1);
    CHECK(count("neon/slide-skid-1") == 1);
    view.sliding = false;
    tick(15);
    if (have_upstream()) CHECK(audio.ability_played == audio.ability_requested);
}

TEST_CASE("Cloudburst audio follows cast, flight, zone and equip")
{
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    state.enabled = true;
    state.agent = AgentId::jett;
    state.bladestormActive = true;
    AbilityView view;
    std::vector<AbilityEvent> events{{AbilityEventType::accepted, AbilitySlot::c}};
    state.cloudburst.phase = 1;
    state.cloudburst.blockUntil = 4;
    audio.ability_step(state, view, events, 1, false, false, 0);
    events.clear();
    state.cloudburst.phase = 2;
    state.cloudburst.since = 2;
    audio.ability_step(state, view, events, 2, false, false, 0);
    audio.ability_step(state, view, events, 2, false, false, 0);
    state.cloudburst.phase = 0;
    state.cloudburst.zones[0].bornTick = 3;
    audio.ability_step(state, view, events, 3, false, false, 0);
    audio.ability_step(state, view, events, 4, false, false, 0);
    for (const auto* name : {"smoke-throw", "smoke-flight", "smoke-form", "smoke-loop", "equip-smoke"}) {
        CHECK(audio.ability_requested[std::string("aim-audio/jett/") + name + ".wav"] == 1);
    }
    CHECK(audio.remote_ability_requested.empty());
}

TEST_CASE("Scene smoke plays only the form hit")
{
    aimval::DrillAudio audio(test::root, false);
    audio.scene_smoke({1, 0, -2}, 0.25);
    CHECK(audio.ability_requested["aim-audio/jett/smoke-form.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/smoke-loop.wav"] == 0);
}

TEST_CASE("Cloudburst audio waits for formation and follows clouds across snapshot slot changes")
{
    aimval::DrillAudio audio(test::root, false);
    audio.replicated_kits = true;
    const auto form = "aim-audio/jett/smoke-form.wav";
    const auto hold = "aim-audio/jett/smoke-loop.wav";
    const std::array zones{aimval::DrillAudio::CloudZone{{1, 0, 0}, 3},
                           aimval::DrillAudio::CloudZone{{2, 0, 0}, 4}};
    audio.cloud_zones(zones, 2);
    CHECK(audio.ability_requested[form] == 0);
    CHECK(audio.ability_requested[hold] == 0);
    audio.cloud_zones(zones, 3);
    audio.cloud_zones(zones, 4);
    CHECK(audio.ability_requested[form] == 2);
    CHECK(audio.ability_requested[hold] == 2);
    audio.cloud_zones(std::span(zones).subspan(1), 5);
    CHECK(audio.ability_requested[form] == 2);
    CHECK(audio.ability_requested[hold] == 2);
    audio.reset_equip();
    audio.cloud_zones(std::span(zones).subspan(1), 128);
    CHECK(audio.ability_requested[form] == 2);
    CHECK(audio.ability_requested[hold] == 3);
}

TEST_CASE("Devour and Dismiss start one loop per cast and stop on death")
{
    const auto root = test::root / "build/validation/ability-loops";
    const auto devour = "aim-audio/reyna/devour-loop.wav";
    const auto dismiss = "aim-audio/reyna/dismiss-loop.wav";
    fs::create_directories((root / dismiss).parent_path());
    const std::vector<float> tone(8192, .25f);
    REQUIRE(av::audio::write_wave(root / devour, tone));
    REQUIRE(av::audio::write_wave(root / dismiss, tone));
    AssetsOverride assets(root);
    aimval::DrillAudio audio(test::root, false);
    // Keep the offline graph running when the last ability stops.
    REQUIRE(audio.mixer.play(root / dismiss, 0, 1, {}, av::audio::VoiceGroup::ambience, 0, true));
    AbilityState state{};
    state.enabled = true;
    state.agent = AgentId::reyna;
    AbilityView view{};
    state.reyna.devourAt = 1;
    state.reyna.healUntil = 100;
    const auto step = [&](unsigned tick) { audio.ability_step(state, view, {}, tick, false, false, 1); };
    step(1);
    step(2);
    CHECK(audio.ability_played[devour] == 1);
    state.reyna.devourAt = -1;
    view.reynaDismissing = true;
    step(3);
    step(4);
    CHECK(audio.ability_played[dismiss] == 1);
    std::vector<float> samples(Mixer::sample_rate / 2);
    REQUIRE(audio.mixer.render(samples));
    CHECK(samples.back() > 0);
    state.enabled = false;
    step(5);
    REQUIRE(audio.mixer.render(samples));
    CHECK(samples.back() == 0);
    state.enabled = true;
    step(6);
    CHECK(audio.ability_played[dismiss] == 2);

    audio.reset_equip();
    PlayerState enemy{};
    const auto remote = [&](unsigned tick, double x) {
        enemy.position = {x, 0, 0};
        audio.remote_ability_step(2, state, view, {}, tick, enemy, false, false, 1);
        REQUIRE(audio.mixer.render(samples));
        return samples.back();
    };
    CHECK(remote(7, 100) == 0);
    CHECK(remote(8, 2) > 0);
    CHECK(std::abs(remote(9, 100)) < 1e-6f);
    CHECK(audio.remote_ability_played[dismiss] == 1);
    state.agent = AgentId::neon;
    view.sprinting = true;
    audio.ability_step(state, view, {}, 10, false, false, 1);
    state.agent = AgentId::jett;
    audio.ability_step(state, view, {}, 11, false, false, 1);
    state.agent = AgentId::neon;
    audio.ability_step(state, view, {}, 12, false, false, 1);
    CHECK(audio.ability_requested["aim-audio/neon/bar-1.wav"] == 2);
}

TEST_CASE("Expired ability fades free their slots before an active voice is evicted")
{
    using av::audio::VoiceGroup;
    const auto path = test::root / "build/validation/ability-fade.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(8192, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    Mixer mixer;
    REQUIRE(mixer.play(path, 1, 1, {}, VoiceGroup::general, 0, true));
    std::array<float, 8192> samples{};
    for (int i = 0; i < 64; ++i) {
        REQUIRE(mixer.play(path, 0, 1, {}, VoiceGroup::ability_loop, 0, true));
        mixer.fade(VoiceGroup::ability_loop, 10);
        REQUIRE(mixer.render(samples));
    }
    CHECK(samples.back() > 0);
}

TEST_CASE("Neon foley follows movement transitions and step clock")
{
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    state.enabled = state.highGear = true;
    state.agent = AgentId::neon;
    AbilityView view;
    PlayerState player;
    player.grounded = true;
    player.velocity.x = 5.4;
    const auto count = [&](std::string_view group) {
        unsigned total = 0;
        const auto prefix = std::string("aim-audio/neon/") + std::string(group) + "-";
        for (const auto& [path, n] : audio.ability_requested)
            if (path.starts_with(prefix)) total += n;
        return total;
    };
    for (unsigned tick = 1; tick <= 37; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("run") == 0);
    audio.neon_foley(state, view, player, 38);
    audio.neon_foley(state, view, player, 38);
    CHECK(count("run") == 1);
    // Below 0.6 * 5.4 (3.24 m/s) or crouched decays the step clock without firing.
    player.velocity.x = 3.2;
    for (unsigned tick = 39; tick <= 80; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("run") == 1);
    player.velocity.x = 5.4;
    player.crouchAmount = 1.0;
    for (unsigned tick = 81; tick <= 125; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("run") == 1);
    player.crouchAmount = 0.0;
    view.sprinting = true;
    for (unsigned tick = 126; tick <= 163; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("sprint") == 1);
    player.grounded = false;
    audio.neon_foley(state, view, player, 164);
    CHECK(count("jump") == 1);
    CHECK(count("air") == 1);
    player.grounded = true;
    audio.neon_foley(state, view, player, 165);
    CHECK(count("land") == 1);
    view.sliding = true;
    for (unsigned tick = 166; tick <= 240; ++tick) audio.neon_foley(state, view, player, tick);
    CHECK(count("sprint") == 1);
    state.highGear = false;
    audio.neon_foley(state, view, player, 241);
    CHECK(count("jump") == 1);
    if (have_upstream()) CHECK(audio.ability_played == audio.ability_requested);
}

TEST_CASE("Remote ability audio plays spatialized Jett and Neon cues and foley independently")
{
    aimval::DrillAudio audio(test::root, false);
    MovementPose listener;
    listener.eye = {0, 1.6, 0};
    listener.view = {0, 0};
    audio.listen(listener);

    AbilityState local_state;
    local_state.enabled = local_state.highGear = true;
    local_state.agent = AgentId::neon;
    AbilityView local_view;
    local_view.sprinting = true;
    PlayerState local_player;
    local_player.grounded = true;
    local_player.velocity.x = 5.4;

    AbilityState remote_state;
    remote_state.enabled = true;
    remote_state.agent = AgentId::jett;
    AbilityView remote_view;
    PlayerState remote_player;
    remote_player.position = {4, 0, -6};
    remote_player.grounded = true;
    remote_player.velocity.x = 5.4;

    const auto count_remote = [&](std::string_view prefix) {
        unsigned total = 0;
        for (const auto& [path, n] : audio.remote_ability_requested)
            if (path.starts_with(std::string("aim-audio/") + std::string(prefix))) total += n;
        return total;
    };
    const auto played_remote = [&](std::string_view prefix) {
        unsigned total = 0;
        for (const auto& [path, n] : audio.remote_ability_played)
            if (path.starts_with(std::string("aim-audio/") + std::string(prefix))) total += n;
        return total;
    };

    std::vector<AbilityEvent> events;
    events.push_back({AbilityEventType::accepted, AbilitySlot::e});
    audio.remote_ability_step(2, remote_state, remote_view, events, 1, remote_player, false, false, 1);
    audio.remote_ability_step(2, remote_state, remote_view, events, 1, remote_player, false, false, 1);
    events.clear();
    remote_state.tailwindPhase = 3;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "dash"});
    audio.remote_ability_step(2, remote_state, remote_view, events, 2, remote_player, false, false, 1);
    events.clear();
    remote_state.bladestormActive = true;
    events.push_back({AbilityEventType::swap, AbilitySlot::x, 0, "equip"});
    audio.remote_ability_step(2, remote_state, remote_view, events, 3, remote_player, false, false, 1);
    events.clear();
    audio.remote_ability_step(2, remote_state, remote_view, events, 4, remote_player, true, true, 4);
    CHECK(count_remote("jett/prime") == 1);
    CHECK(count_remote("jett/dash") == 1);
    CHECK(count_remote("jett/equip") == 1);
    CHECK(count_remote("jett/throw") == 1);
    CHECK(count_remote("jett/burst-4") == 1);
    CHECK(count_remote("jett/burst-last") == 1);

    // Switch remote actor to Neon High Gear while local Neon runs its own independent clock.
    remote_state = {};
    remote_state.enabled = remote_state.highGear = true;
    remote_state.agent = AgentId::neon;
    events.push_back({AbilityEventType::start, AbilitySlot::e, 0, "high-gear"});
    audio.remote_ability_step(2, remote_state, remote_view, events, 5, remote_player, false, false, 1);
    events.clear();
    audio.ability_step(local_state, local_view, events, 5, false, false, 1);
    audio.neon_foley(local_state, local_view, local_player, 5);

    remote_view.sprinting = true;
    for (unsigned tick = 6; tick <= 43; ++tick) {
        audio.remote_ability_step(2, remote_state, remote_view, events, tick, remote_player,
                                  false, false, 1);
    }
    remote_player.grounded = false;
    audio.remote_ability_step(2, remote_state, remote_view, events, 44, remote_player, false, false, 1);
    remote_player.grounded = true;
    audio.remote_ability_step(2, remote_state, remote_view, events, 45, remote_player, false, false, 1);
    remote_view.sprinting = false;
    remote_view.sliding = true;
    audio.remote_ability_step(2, remote_state, remote_view, events, 46, remote_player, false, false, 1);
    CHECK(count_remote("neon/equip") == 1);
    CHECK(count_remote("neon/bar-1") == 1);
    CHECK(count_remote("neon/bar-2") == 1);
    CHECK(count_remote("neon/sprint-") == 1);
    CHECK(count_remote("neon/jump-") == 1);
    CHECK(count_remote("neon/air-") == 1);
    CHECK(count_remote("neon/land-") == 1);
    CHECK(count_remote("neon/slide-") >= 4);
    if (have_upstream()) {
        CHECK(played_remote("neon/sprint-") == 1);
        CHECK(played_remote("neon/jump-") == 1);
        CHECK(played_remote("neon/land-") == 1);
    }

    // Beyond the 52.5 m movement range, remote cues are requested but muted before mixer playback.
    const auto played_before = played_remote("neon/jump-");
    remote_view.sliding = false;
    remote_player.position = {0, 0, -60};
    remote_player.grounded = false;
    audio.remote_ability_step(2, remote_state, remote_view, events, 47, remote_player, false, false, 1);
    CHECK(count_remote("neon/jump-") == 2);
    CHECK(played_remote("neon/jump-") == played_before);
}

TEST_CASE("Ability audio follows live drill ticks")
{
    DrillFile file;
    file.doc.rules.duration = 4;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {80, 1, 80};
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.agent = AgentId::neon});
    aimval::DrillAudio audio(test::root, false);
    for (unsigned t = 1; t <= 110; ++t) {
        DrillInput input;
        input.ability3 = t == 1;
        input.movement.forward = t >= 2;
        input.alternate = t == 100;
        round.step(input);
        audio.step(round, input.alternate);
        const auto get = [&](const char* name) {
            const auto it = audio.ability_requested.find(std::string("aim-audio/neon/") + name + ".wav");
            return it == audio.ability_requested.end() ? 0u : it->second;
        };
        CHECK(get("equip") == 1);
        CHECK(get("bar-1") == (t >= 78 ? 1 : 0));
        CHECK(get("bar-2") == (t >= 78 ? 1 : 0));
        CHECK(get("slide-1") == (t >= 100 ? 1 : 0));
        CHECK(get("slide-whoosh-1") == (t >= 100 ? 1 : 0));
        CHECK(get("slide-concrete-1") == (t >= 100 ? 1 : 0));
        CHECK(get("slide-skid-1") == (t >= 100 ? 1 : 0));
    }
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::step)] == 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::land)] == 0);
    unsigned neon_steps = 0;
    for (const auto& [path, n] : audio.ability_requested) {
        if (path.starts_with("aim-audio/neon/run-") || path.starts_with("aim-audio/neon/sprint-"))
            neon_steps += n;
    }
    CHECK(neon_steps > 0);
    if (have_upstream()) CHECK(audio.ability_played == audio.ability_requested);
}

TEST_CASE("Jett audio follows live drill events and shots")
{
    DrillFile file;
    file.doc.rules.duration = 4;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {80, 1, 80};
    floor.collidable = true;
    floor.bulletCollidable = true;
    file.doc.blocks.push_back(floor);
    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.agent = AgentId::jett});
    aimval::DrillAudio audio(test::root, false);
    for (unsigned t = 1; t <= 340; ++t) {
        DrillInput input;
        input.ultimate = t == 1;
        input.ability3 = t == 1 || t == 130;
        input.ability2 = t == 320;
        input.fire = t >= 170 && t < 200;
        input.alternate = t == 250;
        const auto before = audio.ability_requested;
        const auto old_shots = round.result().shots;
        round.step(input);
        audio.step(round, input.alternate);
        const auto changed = [&](const char* name) {
            const auto path = std::string("aim-audio/jett/") + name + ".wav";
            const auto get = [&](const auto& counts) {
                const auto it = counts.find(path);
                return it == counts.end() ? 0u : it->second;
            };
            return get(audio.ability_requested) - get(before);
        };
        const auto event = [&](AbilityEventType type, AbilitySlot slot, std::string_view reason = {}) {
            return std::ranges::any_of(round.ability_events(), [&](const auto& item) {
                return item.type == type && item.slot == slot && item.reason == reason;
            });
        };
        CHECK(changed("prime") == event(AbilityEventType::accepted, AbilitySlot::e));
        CHECK(changed("dash") == event(AbilityEventType::start, AbilitySlot::e, "dash"));
        CHECK(changed("updraft") == event(AbilityEventType::accepted, AbilitySlot::q));
        CHECK(changed("equip") == event(AbilityEventType::swap, AbilitySlot::x, "equip"));
        CHECK(changed("throw") == (round.result().shots > old_shots));
        CHECK(changed("burst-last") == (round.result().shots > old_shots && input.alternate));
    }
    CHECK(audio.ability_requested["aim-audio/jett/prime.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/dash.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/updraft.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/equip.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/equip-dash.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/burst-last.wav"] == 1);
}

TEST_CASE("Audio bank references decode fully without a playback device")
{
    if (!have_upstream()) {
        return;
    }
    const av::audio::Bank bank(test::root);
    unsigned decoded = 0;
    for (const auto& reference : bank.references()) {
        CAPTURE(reference);
        const auto path = bank.resolve(reference);
        REQUIRE(path);
        // A melee pack also ships its action list, which is not a sound.
        if (path->extension() == ".json") continue;
        CHECK(av::audio::decodes(*path));
        ++decoded;
    }
    CHECK(decoded >= 100);
    std::cout << "Decoded " << decoded << " referenced samples offline\n";
}

TEST_CASE("Audio scripted drill renders an offline WAV")
{
    if (!have_upstream()) {
        return;
    }
    const test::DrillResources resources;
    DrillFile file;
    file.doc.rules.duration = 7;
    file.doc.rules.weapon = "sheriff";
    file.doc.rules.fireMode = "single";
    file.doc.rules.scoring = "clicking";
    file.doc.rules.playerMovable = true;
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {40, 1, 40};
    floor.collidable = true;
    file.doc.blocks.push_back(floor);
    SceneActor actor;
    actor.id = "shooter";
    actor.health = 250;
    actor.body.weapon = "vandal";
    ShooterBehavior shooter;
    shooter.difficulty = "easy";
    shooter.reaction = {.1, .1};
    shooter.aimErrorDeg = 45;
    shooter.maxRangeM = 60;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});
    file.doc.actors.push_back(actor);
    SceneSpawner spawn;
    spawn.id = "spawn";
    spawn.actorTemplateId = actor.id;
    spawn.kind = SpawnerKind::fixed;
    spawn.maxAlive = 1;
    spawn.position = {0, 0, -8};
    spawn.faceTarget = true;
    file.doc.spawners.push_back(spawn);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 7});
    aimval::DrillAudio audio(test::root, false, "arcane-sheriff");
    REQUIRE_FALSE(audio.mixer.playback_device_open());
    audio.mixer.volume(.65f);
    std::vector<float> mix;
    constexpr auto samples_per_tick = Mixer::channels * Mixer::sample_rate / 128;
    while (!round.result().complete && round.tick() < 128 * 8) {
        DrillInput input;
        const auto tick = round.tick();
        input.fire = tick == 160 || tick == 545 || tick == 625 || tick == 705;
        input.reload = tick == 256;
        input.movement.strafe = tick > 730 ? 1 : 0;
        // 1.5.0 posed hitboxes put every level shot on the head; aim the second shot at
        // the chest so the round still plays a body hit.
        if (tick >= 540 && tick <= 550) {
            input.movement.view.pitch = -.05;
        }
        round.step(input);
        audio.step(round, false);
        const auto start = mix.size();
        mix.resize(start + samples_per_tick);
        REQUIRE(audio.mixer.render(std::span(mix).subspan(start)));
    }
    REQUIRE(round.result().complete);
    const auto out = test::root / "build/validation/m4-audio";
    fs::create_directories(out);
    REQUIRE(av::audio::write_wave(out / "round.wav", mix));
    REQUIRE(av::audio::decodes(out / "round.wav"));
    nlohmann::json report{{"playback_device_open", audio.mixer.playback_device_open()},
                          {"device_peak", 0}, {"sim_hits", round.result().hits},
                          {"sim_headshots", round.result().headshots}};
    float peak = 0;
    for (float sample : mix) {
        peak = std::max(peak, std::abs(sample));
    }
    report["offline_peak"] = peak;
    constexpr std::array names{"fire", "alternate", "enemy", "equip", "reload", "body",
                               "head", "kill", "step", "land", "grid"};
    for (unsigned i = 0; i < names.size(); ++i) {
        report["events"][names[i]] = audio.played[i];
    }
    std::ofstream log(out / "round.json");
    log << report.dump(2) << '\n';
    REQUIRE(log.good());
    CHECK(audio.played[0] > 0);
    CHECK(audio.played[2] > 0);
    CHECK(audio.played[3] > 0);
    CHECK(audio.played[4] > 0);
    CHECK(audio.played[5] > 0);
    CHECK(audio.played[6] > 0);
    CHECK(audio.played[7] > 0);
    CHECK(audio.played[8] > 0);
    CHECK(peak > 0);
    std::cout << report.dump() << '\n';
}

TEST_CASE("Audio preloaded PCM survives stopped voices and a removed source file")
{
    const auto path = test::root / "build/validation/preload.wav";
    fs::create_directories(path.parent_path());
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    Mixer mixer;
    REQUIRE(mixer.preload(path));
    REQUIRE(mixer.preload(path));
    fs::remove(path);
    for (int i = 0; i < 3; ++i) {
        REQUIRE(mixer.play(path));
        std::array<float, 1024> samples{};
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float value) { return std::abs(value) > .01f; }));
        mixer.stop();
    }
}

TEST_CASE("Audio reuses short on-demand PCM with independent looping voice cursors")
{
    const auto path = test::root / "build/validation/on-demand.wav";
    fs::create_directories(path.parent_path());
    std::vector<float> tone(4800 * Mixer::channels);
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = float(i % 512) / 2048.f;
    REQUIRE(av::audio::write_wave(path, tone));

    Mixer mixer;
    const auto render = [&](auto& samples) {
        REQUIRE(mixer.play(path, .5f, 1.f, {}, av::audio::VoiceGroup::general, 0, true, .035));
        REQUIRE(mixer.render(samples));
        mixer.stop();
    };
    std::array<float, 24000> first{}, again{};
    render(first);
    REQUIRE(fs::remove(path));
    render(again);
    CHECK(std::ranges::any_of(first, [](float value) { return value > .01f; }));
    CHECK(std::equal(first.begin(), first.end(), again.begin()));
}

TEST_CASE("Invalid audio controls preserve the last audible spatial mix")
{
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float inf = std::numeric_limits<float>::infinity();
    Mixer mixer;
    const glm::vec3 right{5, 0, 0};
    mixer.listener({}, {0, 0, -1});
    mixer.listener({nan, 0, 0}, {0, 0, -1});
    mixer.listener(right, {inf, 0, 0});
    CHECK(mixer.listener_position().x == 0.f);
    const auto path = test::root / "build/validation/invalid-controls.wav";
    fs::create_directories(path.parent_path());
    REQUIRE(av::audio::write_wave(path, std::vector<float>(8192, .25f)));
    CHECK_FALSE(mixer.play(path, 1, 1, glm::vec3{inf, 0, 0}));
    CHECK_FALSE(mixer.play(path, nan, 1, right));
    CHECK_FALSE(mixer.play(path, 1, inf, right));
    CHECK(mixer.voices_started() == 0);
    REQUIRE(mixer.play(path, 1, 1, right));
    mixer.move(av::audio::VoiceGroup::general, -right, nan);
    mixer.move(av::audio::VoiceGroup::general, {inf, 0, 0}, 1);
    mixer.volume(nan);
    mixer.channel_gains(nan, 1);
    mixer.modulation(0, {.5f, nan, 0.f});
    std::array<float, 4096> samples{};
    REQUIRE(mixer.render(samples));
    REQUIRE(std::ranges::all_of(samples, [](float x) { return std::isfinite(x); }));
    double balance = 0;
    for (std::size_t i = 0; i < samples.size(); i += 2)
        balance += std::abs(samples[i + 1]) - std::abs(samples[i]);
    CHECK(balance > 0);
}

TEST_CASE("Moving ambience drops old filter history after a Nyquist bypass")
{
    const auto path = test::root / "build/validation/ambience-bypass.wav";
    fs::create_directories(path.parent_path());
    std::vector<float> tone(8192);
    std::fill_n(tone.begin(), 2048, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    Mixer mixer;
    using av::audio::AmbienceDistance;
    CHECK_FALSE(mixer.play_moving_ambience(path, {}, 0, AmbienceDistance{0, 5}));
    CHECK_FALSE(mixer.play_moving_ambience(path, {}, 0, AmbienceDistance{5, 2}));
    const auto id = mixer.play_moving_ambience(path, {}, 0, {}, 1, 1000);
    REQUIRE(id != 0);
    REQUIRE(fs::remove(path));
    std::array<float, 2048> block{};
    mixer.move(id, {}, std::numeric_limits<float>::quiet_NaN());
    REQUIRE(mixer.render(block));
    CHECK(block.back() > .1f);
    mixer.move(id, {}, 1, Mixer::sample_rate / 2);
    REQUIRE(mixer.render(block));
    mixer.move(id, {}, 1, 1000);
    REQUIRE(mixer.render(block));
    CHECK(std::ranges::all_of(block, [](float x) { return std::abs(x) < .0001f; }));
}

TEST_CASE("Deathmatch spawn and protection play the game's clips")
{
    const auto energy = [](aimval::DrillAudio& audio) {
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 2);
        REQUIRE(audio.mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) channels[i % 2] += std::abs(samples[i]);
        return channels;
    };
    const av::sim::Vec3 right{5, 0, 0}, distant{40, 0, 0};

    aimval::DrillAudio audio(test::root, false);
    for (const auto* name : {"respawn", "respawn-loop", "respawn-end"})
        for (const auto* view : {"1p", "3p"}) {
            const auto file = std::string("media/deathmatch/") + name + "-" + view + ".wav";
            if (!audio.bank().resolve(file)) {
                MESSAGE("local asset layer has no ", file);
                return;
            }
        }
    audio.spawn();
    CHECK(energy(audio)[0] > 0);
    audio.mixer.stop();
    audio.spawn(right);
    const auto world = energy(audio);
    CHECK(world[1] > world[0]);
    audio.mixer.stop();

    auto started = audio.mixer.voices_started();
    audio.spawn(distant); // past the event's 32.5 m attenuation
    CHECK(audio.mixer.voices_started() == started);
    audio.spawn_protection(0, {}, false);
    CHECK(audio.mixer.voices_started() == started);
    audio.spawn_protection(0, {}, true);
    audio.spawn_protection(0, {}, true);
    CHECK(audio.mixer.voices_started() == started + 1);
    audio.spawn_protection(0, {}, false);
    CHECK(audio.mixer.voices_started() == started + 2);
    CHECK(energy(audio)[0] > 0);
}

TEST_CASE("Audio mixer pans positions and applies master volume offline")
{
    if (!have_upstream()) {
        return;
    }
    const av::audio::Bank bank(test::root);
    const auto sound = bank.resolve("aim-audio/default-weapons/vandal.ogg");
    REQUIRE(sound);
    const auto energy = [&](float position, float volume) {
        Mixer mixer;
        REQUIRE_FALSE(mixer.playback_device_open());
        mixer.volume(volume);
        mixer.listener({}, {0, 0, -1});
        REQUIRE(mixer.play(*sound, 1, 1, glm::vec3(position, 0, 0)));
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels);
        REQUIRE(mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) {
            channels[i % 2] += std::abs(samples[i]);
        }
        return channels;
    };
    const auto left = energy(-6, 1);
    const auto right = energy(6, 1);
    CHECK(left[0] > left[1]);
    CHECK(right[1] > right[0]);
    const auto muted = energy(6, 0);
    CHECK(muted[0] == 0);
    CHECK(muted[1] == 0);
}

TEST_CASE("Local player bus is six dB below effects and follows volume settings")
{
    const auto path = test::root / "build/validation/local-bus.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    const auto peak = [&](av::audio::VoiceGroup group, float effects, float master) {
        Mixer mixer;
        mixer.volume(master);
        mixer.channel_gains(effects, 1);
        REQUIRE(mixer.play(path, 1, 1, {}, group));
        std::array<float, 2048> samples{};
        REQUIRE(mixer.render(samples));
        float result = 0;
        for (const auto sample : samples) result = std::max(result, std::abs(sample));
        return result;
    };
    const auto world = peak(av::audio::VoiceGroup::general, 1, 1);
    const auto local = peak(av::audio::VoiceGroup::local_player, 1, 1);
    REQUIRE(world > 0);
    std::cout << "Local bus peaks: world=" << world << " local=" << local
              << " ratio=" << local / world << '\n';
    CHECK(local / world == doctest::Approx(.501187f).epsilon(.01));
    CHECK(peak(av::audio::VoiceGroup::action, 1, 1) / world ==
          doctest::Approx(.501187f).epsilon(.01));
    CHECK(peak(av::audio::VoiceGroup::local_player, .5f, .5f) / local ==
          doctest::Approx(.25f).epsilon(.01));
}

TEST_CASE("Audio session applies both sliders before ambience and during playback")
{
    const auto path = test::root / "build/validation/session-volume.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    aimval::DrillAudio audio(test::root, false);
    audio.set_volume(.5f, .5f);
    REQUIRE(audio.mixer.play(path, 1, 1, {}, av::audio::VoiceGroup::ambience));
    const auto peak = [&] {
        std::array<float, 2048> samples{};
        REQUIRE(audio.mixer.render(samples));
        return *std::ranges::max_element(samples);
    };
    CHECK(peak() == doctest::Approx(.0625f));
    audio.set_volume(1, .5f);
    CHECK(peak() == doctest::Approx(.125f));
    audio.set_volume(1, .25f);
    CHECK(peak() == doctest::Approx(.0625f));
    audio.mixer.stop();
    fs::remove(path);
}

TEST_CASE("Positioned footstep mixer pans and fades to silence at the configured range")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    const auto energy = [&](glm::vec3 position) {
        aimval::DrillAudio audio(test::root, false);
        audio.listen({});
        const auto bed = audio.bank().resolve("aim-audio/default-weapons/vandal.ogg");
        REQUIRE(bed);
        REQUIRE(audio.mixer.play(*bed, 0, 1, {}, av::audio::VoiceGroup::ambience, 0, true));
        audio.positioned_step(Cue::step, Vec3(position.x, position.y, position.z),
                              av::unknown_step_surface);
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels);
        REQUIRE(audio.mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) channels[i % 2] += std::abs(samples[i]);
        return channels;
    };
    const auto left = energy({-8, 0, 0});
    const auto right = energy({8, 0, 0});
    const auto farther = energy({16, 0, 0});
    CHECK(left[0] > left[1]);
    CHECK(right[1] > right[0]);
    CHECK(farther[1] > 0);
    CHECK(farther[1] < right[1]);
    CHECK(energy({32.5f, 0, 0}) == std::array<double, 2>{});

    const av::audio::Bank bank(test::root);
    CHECK(bank.spatial_mix(Cue::equip, {}, {0, 0, -1}, false).gain == 0);
    // Upstream jp(d) = .7 / (1 + d / 14) for drills and Duels, with no silenced range cut.
    CHECK(bank.spatial_mix(Cue::enemy, {}, {0, 0, -20}, false, "vandal").gain ==
          doctest::Approx(1.f / (1.f + 20.f / 14.f)));
    CHECK(bank.spatial_mix(Cue::enemy, {}, {0, 0, -60}, false, "phantom").gain ==
          doctest::Approx(1.f / (1.f + 60.f / 14.f)));
    const auto distant = bank.spatial_mix(Cue::enemy, {}, {0, 0, -112}, false, "phantom");
    CHECK(distant.gain == doctest::Approx(1.f / 9.f));
    CHECK(distant.pitch == 1.f);
    CHECK(bank.spatial_mix(Cue::enemy, {}, {}, false, "vandal").gain == doctest::Approx(1));
}

TEST_CASE("Footstep path measures extra travel through current collision with bounded work")
{
    const std::array<ProjectileTriangle, 2> door{{
        {Triangle{{{-1.5f, -1.5f, 0}, {1.5f, -1.5f, 0}, {-1.5f, 1.5f, 0}}}, ShotSurface::metal},
        {Triangle{{{1.5f, 1.5f, 0}, {-1.5f, 1.5f, 0}, {1.5f, -1.5f, 0}}}, ShotSurface::metal},
    }};
    ProjectileWorld world;
    std::size_t traces = 0;
    const auto blocked = [&](Vec3 from, Vec3 to) {
        ++traces;
        const auto delta = to - from;
        return world.opaque_crossing(from, glm::normalize(delta), glm::length(delta));
    };
    const auto measure = [&](Vec3 from, Vec3 to) {
        return aimval::footstep_path_difference(from, to, blocked(from, to), blocked);
    };
    CHECK(measure({0, 0, -2}, {0, 0, 2}) == 0.);
    world.set_dynamic_triangles(door);
    const auto around = measure({0, 0, -2}, {0, 0, 2});
    REQUIRE(around);
    CHECK(*around == doctest::Approx(2. * std::sqrt(8.) - 4.));

    auto floor = door;
    for (auto& triangle : floor)
        for (auto& vertex : triangle.vertices) std::swap(vertex.y, vertex.z);
    world.set_dynamic_triangles(floor);
    CHECK(measure({0, -2, 0}, {0, 2, 0}) == around);
    CHECK(measure({0, 2, 0}, {0, -2, 0}) == around);

    auto wide_wall = door;
    for (auto& triangle : wide_wall)
        for (auto& vertex : triangle.vertices) vertex *= 20.f;
    world.set_dynamic_triangles(wide_wall);
    traces = 0;
    const auto start = std::chrono::steady_clock::now();
    constexpr std::size_t actors = 23; // A full Deathmatch roster, excluding the listener.
    for (unsigned update = 0; update < 10; ++update) {
        for (std::size_t actor = 0; actor < actors; ++actor) {
            const double x = .05 * (update + actor);
            CHECK_FALSE(measure({0, 0, -2}, {x, 0, 2}));
        }
    }
    CHECK(traces <= 10 * actors * 33);
    std::cout << "Footstep path fixture: " << 10 * actors << " moving source samples, " << traces
              << " traces in " << std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - start).count() << " ms\n";
    world.set_dynamic_triangles({});
    CHECK(measure({0, 0, -2}, {0, 0, 2}) == 0.);

    if (have_upstream()) {
        world = ProjectileWorld::load_map(test::map_path("ascent"));
        const Vec3 listener{-56.51, 2.6, 18.8};
        traces = 0;
        unsigned covered = 0;
        const auto map_start = std::chrono::steady_clock::now();
        for (unsigned update = 0; update < 10; ++update) {
            for (std::size_t actor = 0; actor < actors; ++actor) {
                const auto angle = 2. * std::numbers::pi * static_cast<double>(actor) / actors + .02 * update;
                const double radius = 6. + static_cast<double>(actor);
                const auto source = listener + Vec3{radius * std::cos(angle), -1.2, radius * std::sin(angle)};
                const bool obstructed = blocked(listener, source);
                covered += obstructed;
                const auto extra = aimval::footstep_path_difference(listener, source, obstructed, blocked);
                if (extra) CHECK(*extra >= 0.);
            }
        }
        CHECK(covered > 0);
        CHECK(traces <= 10 * actors * 33);
        std::cout << "Footstep Ascent fixture (" << world.triangle_count() << " triangles): "
                  << 10 * actors << " moving source samples, " << covered << " blocked, " << traces
                  << " traces in " << std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - map_start).count() << " ms\n";
    }
}

TEST_CASE("Map ambience matches extracted clips and stays outside gameplay voices")
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("aimval-map-ambience-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto wave = root / "assets-local/media/ambience/test-map/0001_Test_Bed_Loop (SFX).wav";
    const auto fallback_wave = root / "assets-local/media/ambience/test-map/0002_Wind_Loop.ogg";
    fs::create_directories(wave.parent_path());
    fs::create_directories(root / "data");
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .2f);
    REQUIRE(av::audio::write_wave(wave, tone));
    // A missing .wav entry resolves to its .ogg sibling when present; use a real .ogg if available.
    const auto real_ogg = test::upstream() / "app/site/aim-audio/default-weapons/vandal.ogg";
    const bool test_ogg = fs::is_regular_file(real_ogg);
    if (test_ogg) {
        fs::copy_file(real_ogg, fallback_wave);
    }
    {
        std::ofstream manifest(root / "data/map-ambience.json");
        manifest << R"({"maps":{"test-map":{"clips":[{"path":"media/ambience/test-map/0000_Test_Bed_Loop (SFX).wav"},{"path":"media/ambience/test-map/0001_Test_Bed_Loop (SFX).wav"},{"path":"media/ambience/test-map/0002_Wind_Loop.wav"}],"emitters":[{"event":"Play_Test_Bed_Loop","mode":"2d","loop":true,"kind":"unknown"},{"event":"Play_Test_Bed_Loop","mode":"2d","loop":true,"kind":"unknown"},{"event":"Play_Test_Bed_Loop","mode":"3d","loop":true,"kind":"positional_loop","position":{"x":0,"y":0,"z":0}},{"event":"Play_Wind_Loop","mode":"3d","loop":true,"kind":"positional_loop","position":{"x":1,"y":0,"z":0}}]}}})";
    }

    {
        AssetsOverride override(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        CHECK(bank.play_ambience(mixer, "missing-map") == 0);
        CHECK(bank.play_ambience(mixer, "test-map") == (test_ogg ? 3 : 2));
        for (int i = 0; i < 80; ++i) {
            REQUIRE(mixer.play(wave));
        }
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 5);
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
        mixer.stop(av::audio::VoiceGroup::ambience);
        samples.assign(Mixer::sample_rate * Mixer::channels / 5, 0);
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::none_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
    }
    fs::remove_all(root);
}

TEST_CASE("Map ambience prefers the exact bed variant and applies live volume")
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("aimval-map-ambience-volume-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto wave = root / "assets-local/media/ambience/test-map/0002_Test_Bed_C (SFX).wav";
    fs::create_directories(wave.parent_path());
    fs::create_directories(root / "data");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 4, .2f);
    REQUIRE(av::audio::write_wave(wave, tone));
    const std::vector<float> silence(tone.size());
    REQUIRE(av::audio::write_wave(wave.parent_path() / "0001_Test_Bed (SFX).wav", silence));
    std::ofstream(root / "data/map-ambience.json")
        << R"({"maps":{"test-map":{"clips":[
            {"path":"media/ambience/test-map/0001_Test_Bed (SFX).wav"},
            {"path":"media/ambience/test-map/0002_Test_Bed_C (SFX).wav"}],
            "emitters":[{"event":"Play_Test_Bed_C","mode":"2d","loop":true,"kind":"unknown"}]}}})";

    AssetsOverride override_assets(root / "assets-local");
    aimval::DrillAudio audio(root, false);
    REQUIRE(audio.start_ambience("test-map") == 1);
    const auto peak = [&] {
        std::array<float, 4096> samples{};
        REQUIRE(audio.mixer.render(samples));
        return *std::ranges::max_element(samples);
    };
    const auto full = peak();
    REQUIRE(full > .01f);
    audio.set_ambience_volume(.5f);
    CHECK(peak() == doctest::Approx(full * .5f).epsilon(.05));
    audio.set_volume(1.f, .5f);
    CHECK(peak() == doctest::Approx(full * .25f).epsilon(.05));
    audio.set_ambience_volume(0);
    CHECK(peak() == doctest::Approx(0).epsilon(.001));
    fs::remove_all(root);
}

TEST_CASE("Map ambience manifest starts extracted clips for every map")
{
    auto root = test::root;
    auto manifest_path = root / "data/map-ambience.json";
    if (!fs::is_regular_file(manifest_path)) {
        root /= "build/dev/apps/client";
        manifest_path = root / "data/map-ambience.json";
    }
    if (!fs::is_regular_file(manifest_path)) {
        MESSAGE("Skipping map ambience check: manifest unavailable");
        return;
    }

    const auto manifest = av::read_json(manifest_path);
    av::audio::Bank bank(root);
    bool have_assets = false;
    for (const auto& [map, entry] : manifest.at("maps").items()) {
        for (const auto& clip : entry.at("clips")) {
            if (bank.resolve(clip.at("path").get<std::string>())) {
                have_assets = true;
                break;
            }
        }
        if (have_assets) break;
    }
    if (!have_assets) {
        MESSAGE("Skipping map ambience check: local WAVs unavailable");
        return;
    }

    Mixer mixer;
    for (auto item = manifest.at("maps").begin(); item != manifest.at("maps").end(); ++item) {
        CAPTURE(item.key());
        std::set<std::string> global_events;
        std::set<std::string> spatial_emitters;
        for (const auto& emitter : item.value().at("emitters")) {
            const auto event = emitter.at("event").get<std::string>();
            if (emitter.value("mode", std::string{}) == "3d") {
                spatial_emitters.insert(event + emitter.at("position").dump());
            } else {
                global_events.insert(event);
            }
        }
        CHECK(bank.play_ambience(mixer, item.key()) ==
              spatial_emitters.size() + global_events.size());
    }
}

TEST_CASE("Announcer manifest maps Duel events and local clips play with a separate volume")
{
    namespace fs = std::filesystem;
    const auto manifest = av::read_json(test::root / "data/audio/announcer.json");
    const auto& events = manifest.at("events");
    for (const auto* name : {"session_start", "first_scene", "lead_taken", "lead_lost", "tied",
                             "ten_left", "last_scene", "victory", "defeat", "pause", "resume"}) {
        CAPTURE(name);
        REQUIRE(events.contains(name));
    }
    const std::array mapped_events{"first_scene", "ten_left", "five_left", "last_scene",
                                   "streak", "victory"};
    for (const auto* name : mapped_events) {
        CAPTURE(name);
        CHECK_FALSE(events.at(name).at("line").get<std::string>().empty());
    }
    for (const auto* name : {"session_start", "lead_taken",
                             "lead_lost", "tied", "defeat", "pause", "resume"}) {
        CAPTURE(name);
        CHECK(events.at(name).at("line").get<std::string>().empty());
    }

    const auto root = fs::temp_directory_path() / ("aimval-announcer-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    fs::create_directories(root / "assets-local/media/announcer");
    std::ofstream(root / "data/audio/announcer.json") << manifest.dump(2) << '\n';
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 4, .25f);
    for (const auto* name : {"first_scene", "victory"}) {
        CAPTURE(name);
        REQUIRE(av::audio::write_wave(root / "assets-local/media/announcer" /
                                          (std::string(name) + ".wav"), tone));
    }

    // Keep the temp assets layer even when the test runner sets AIMVAL_ASSETS.
    AssetsOverride override_assets(root / "assets-local");
    aimval::DrillAudio audio(root, false);
    CHECK(audio.bank().announcer_lines().size() == 13);
    REQUIRE(audio.bank().announcer_line("first_scene"));
    CHECK(audio.bank().announcer_line("first_scene")->mapped());
    REQUIRE(audio.bank().announcer_line("lead_taken"));
    CHECK_FALSE(audio.bank().announcer_line("lead_taken")->mapped());
    CHECK_FALSE(audio.announcer("lead_taken"));

    const auto peak = [&] {
        std::array<float, 4096> samples{};
        REQUIRE(audio.mixer.render(samples));
        return *std::ranges::max_element(samples);
    };
    audio.set_announcer_volume(1);
    audio.set_volume(1, 0);
    REQUIRE(audio.announcer("first_scene"));
    const auto full = peak();
    CHECK(full > .1f);
    audio.set_announcer_volume(.5f);
    const auto half = peak();
    CHECK(half == doctest::Approx(full * .5f).epsilon(.05));
    audio.set_announcer_volume(0);
    const auto muted = peak();
    CHECK(muted == doctest::Approx(0).epsilon(.001));
    fs::remove_all(root);
}

TEST_CASE("Announcer local clips decode when the player has staged them")
{
    const av::audio::Bank bank(test::root);
    unsigned decoded = 0, missing = 0;
    for (const auto& line : bank.announcer_lines()) {
        if (!line.mapped()) continue;
        const auto path = bank.resolve(line.clip);
        if (!path) {
            ++missing;
            continue;
        }
        CAPTURE(line.event);
        CHECK(av::audio::decodes(*path));
        ++decoded;
    }
    if (!decoded) {
        MESSAGE("Skipping announcer local clip check: run tools/audio/extract-announcer.ps1");
    }
    CHECK(decoded + missing == 6);
}

TEST_CASE("Movement uses Wwise attenuation and optional directional gunfire follows the reference")
{
    namespace fs = std::filesystem;
    const auto reference = av::read_json(test::root / "data/audio/spatial-reference.json");
    CHECK(reference.at("cues").at("reload") == "tac_c_2250");
    CHECK(reference.at("cues").at("equip") == "tac_a_750");

    const auto root = fs::temp_directory_path() / ("aimval-spatial-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    auto cues = av::read_json(test::root / "data/audio/duel-cues.json");
    cues["spatial"]["range_m"]["impact"] = 10;
    cues["spatial"]["occlusion_enabled"] = true;
    cues["spatial"]["directional_gunfire"] = true;
    cues["spatial"]["enemy_fire_linear_falloff"] = true;
    std::ofstream(root / "data/audio/duel-cues.json") << cues.dump(2) << '\n';
    REQUIRE(fs::copy_file(test::root / "data/audio/spatial-reference.json",
                          root / "data/audio/spatial-reference.json"));

    using av::audio::Cue;
    using av::audio::GunfireAspect;
    av::audio::Bank reference_bank(root);
    for (const auto cue : {Cue::step, Cue::jump, Cue::land}) {
        CHECK(reference_bank.spatial_mix(cue, {}, {}, false).gain == doctest::Approx(.7498942f));
        const auto plateau = reference_bank.spatial_mix(cue, {}, {0, 0, -2}, false);
        CHECK(plateau.gain == doctest::Approx(.7498942f));
        CHECK(plateau.low_pass_hz == 0);
        const auto midpoint = reference_bank.spatial_mix(cue, {}, {0, 0, -16}, false);
        CHECK(midpoint.gain == doctest::Approx(.20389273f));
        CHECK(midpoint.low_pass_hz > 0);
        CHECK(reference_bank.spatial_mix(cue, {}, {0, 0, -30}, false).gain == doctest::Approx(.12589252f));
        CHECK(reference_bank.spatial_mix(cue, {}, {0, 0, -32.5f}, false).gain == 0);
        CHECK(reference_bank.spatial_mix(cue, {}, {0, 3, -10}, false).pitch == 1.f);
        CHECK(reference_bank.spatial_mix(cue, {}, {0, -3, -10}, false).pitch == 1.f);
    }
    const auto impact = reference_bank.spatial_mix(Cue::impact, {}, {0, 0, -25}, false);
    CHECK(impact.gain == doctest::Approx(.125f));
    CHECK(impact.low_pass_hz > 0);
    const auto at_ten = reference_bank.spatial_mix(Cue::step, {}, {0, 0, -10}, false).gain;
    CHECK(reference_bank.spatial_mix(Cue::step, {}, {0, 0, -10}, true).gain ==
          doctest::Approx(at_ten * .55f));
    CHECK(reference_bank.spatial_mix(Cue::enemy, {}, {0, 3, -10}, false).pitch == 1.08f);
    CHECK(reference_bank.spatial_mix(Cue::enemy, {}, {0, -3, -10}, false).pitch == .92f);
    CHECK(reference_bank.spatial_mix(Cue::enemy, {}, {0, 0, -10}, false, "vandal").gain ==
          doctest::Approx(1 - 10.f / 90));

    const glm::vec3 source{0, 0, -10};
    CHECK(reference_bank.gunfire_aspect({}, source, {0, 0, 1}) == GunfireAspect::toward);
    CHECK(reference_bank.gunfire_aspect({}, source, {1, 0, 0}) == GunfireAspect::beside);
    CHECK(reference_bank.gunfire_aspect({}, source, {0, 0, -1}) == GunfireAspect::away);
    const auto toward = reference_bank.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                                                  glm::vec3{0, 0, 1}).gain;
    const auto beside = reference_bank.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                                                  glm::vec3{1, 0, 0}).gain;
    const auto away = reference_bank.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                                                glm::vec3{0, 0, -1}).gain;
    CHECK(toward > beside);
    CHECK(beside > away);
    CHECK(toward == doctest::Approx(1 - 10.f / 90));
    CHECK(beside == doctest::Approx(toward * .8f));
    CHECK(away == doctest::Approx(toward * .62f));
    const auto suppressed_toward = reference_bank.spatial_mix(Cue::enemy, {}, source, false,
                                                              "phantom", glm::vec3{0, 0, 1}).gain;
    const auto suppressed_beside = reference_bank.spatial_mix(Cue::enemy, {}, source, false,
                                                              "phantom", glm::vec3{1, 0, 0}).gain;
    CHECK(reference_bank.spatial_mix(Cue::enemy, {}, {0, 0, -60}, false, "phantom").gain == 0);
    CHECK(suppressed_beside == doctest::Approx(suppressed_toward * .8f * .8f));

    av::audio::Bank legacy(test::root);
    CHECK(legacy.spatial_mix(Cue::enemy, {}, source, false, "vandal",
                             glm::vec3{0, 0, 1}).gain == doctest::Approx(1.f / (1.f + 10.f / 14.f)));
    fs::remove_all(root);
}

TEST_CASE("Audio bank plays Warden and Bandit fire variants offline")
{
    if (!have_upstream()) {
        return;
    }
    av::audio::Bank bank(test::root);
    for (const auto* weapon : {"warden", "bandit"}) {
        CAPTURE(weapon);
        Mixer mixer;
        REQUIRE_FALSE(mixer.playback_device_open());
        mixer.volume(1);
        for (int shot = 0; shot < 5; ++shot) {
            REQUIRE(bank.play(mixer, av::audio::Cue::fire, weapon, "", 0));
        }
        std::array<float, 4096> samples{};
        REQUIRE(mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .01f; }));
    }
}

TEST_CASE("Queued Classic alternate fire plays when the shot leaves the weapon")
{
    using av::audio::Cue;
    if (!have_upstream()) return;
    const test::DrillResources resources;
    const auto& definition = resources.weapons.weapon("classic");
    auto gun = equip_weapon(definition);
    gun.equipReadyTick = 2;
    PlayerState player{};
    player.grounded = true;
    ShotRandom random(7);
    WeaponInput alternate{};
    alternate.alternate = true;
    CHECK_FALSE(step_weapon(gun, definition, alternate, player, {}, random));

    aimval::DrillAudio audio(test::root, false);
    audio.step(player, {}, definition, gun, 0);
    const auto shot = step_weapon(gun, definition, {}, player, {}, random);
    REQUIRE(shot);
    REQUIRE(shot->pelletCount == 3);
    audio.step(player, {}, definition, gun, 1);
    CHECK(audio.requested[unsigned(Cue::fire)] == 0);
    REQUIRE(audio.played[unsigned(Cue::alternate)] == 1);
    std::array<float, 8192> samples{};
    REQUIRE(audio.mixer.render(samples));
    CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
}

TEST_CASE("Stock reloads dispatch once and mix the configured provisional cue")
{
    using av::audio::Cue;
    if (!have_upstream()) return;
    for (const auto* weapon : {"bandit", "sheriff", "guardian", "ghost"}) {
        CAPTURE(weapon);
        aimval::DrillAudio audio(test::root, false);
        PlayerState player{};
        player.grounded = true;
        WeaponDefinition definition{};
        definition.id = weapon;
        WeaponState gun{};
        gun.tick = 100;
        gun.reloadEndTick = 350;
        audio.step(player, {}, definition, gun, 0);
        ++gun.tick;
        audio.step(player, {}, definition, gun, 0);
        CHECK(audio.requested[unsigned(Cue::reload)] == 1);
        REQUIRE(audio.played[unsigned(Cue::reload)] == 1);
        CHECK(audio.bank().last_clip().path == "media/prime-guardian/reload.wav");

        std::vector<float> samples(Mixer::sample_rate * Mixer::channels);
        REQUIRE(audio.mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .001f; }));

        audio.mixer.stop();
        audio.positioned(Cue::reload, weapon, {0, 0, -2});
        CHECK(audio.remote_requested[unsigned(Cue::reload)] == 1);
        REQUIRE(audio.played[unsigned(Cue::reload)] == 2);
        REQUIRE(audio.mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
    }
}

TEST_CASE("Kuronami Vandal uses its registered fire clip when installed")
{
    using av::audio::Cue;
    av::audio::Bank bank(test::root);
    constexpr auto clip = "media/kuronami-vandal/fire1.wav";
    if (!bank.resolve(clip)) return;
    Mixer mixer;
    REQUIRE(bank.play(mixer, Cue::fire, "vandal", "kuronami-vandal-standard"));
    CHECK(bank.last_clip().path == clip);
    std::array<float, 8192> samples{};
    REQUIRE(mixer.render(samples));
    CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .001f; }));
}

TEST_CASE("Enemy fire plays crisp weapon clips with spatial direction and distance")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    av::audio::Bank bank(test::root);
    Mixer mixer;
    const glm::vec3 source{0, 0, -10};
    const av::audio::SpatialMix mix{.5f, 1};
    // Remote Vandal plays the crisp base clip, falling back to default-weapons/vandal.ogg only if missing.
    REQUIRE(bank.play(mixer, Cue::enemy, "vandal", {}, 1, source, mix));
    CHECK(bank.last_clip().path == "media/vandal.rgT5EY0P.ogg");
    CHECK(bank.last_clip().spatial);
    CHECK(bank.last_clip().gain == doctest::Approx(.5f * .5f));
    CHECK(bank.last_clip().pitch >= .97f);
    CHECK(bank.last_clip().pitch <= 1.03f);
    // Other bot weapons play their base clip (cb and Ge in Dc2Dm9E6.js).
    REQUIRE(bank.play(mixer, Cue::enemy, "phantom", {}, 1, source, mix));
    CHECK(bank.last_clip().path == "media/phantom.DuBbxa-f.ogg");
    REQUIRE(bank.play(mixer, Cue::enemy, "sheriff", {}, 1, source, mix));
    CHECK(bank.last_clip().path == "media/sheriff.d3cDEaxR.ogg");
    // The local stock Vandal keeps the base clip.
    REQUIRE(bank.play(mixer, Cue::fire, "vandal", "default"));
    CHECK(bank.last_clip().path == "media/vandal.rgT5EY0P.ogg");
}

TEST_CASE("Enemy Vandal shots layer by facing and distance with a voice budget per shooter")
{
    using av::audio::Cue;
    const auto root = test::root / "build/validation/enemy-fire-layers";
    fs::remove_all(root);
    fs::create_directories(root / "data/audio");
    const auto manifest = av::read_json(test::root / "data/audio/enemy-fire.json");
    fs::copy_file(test::root / "data/audio/enemy-fire.json", root / "data/audio/enemy-fire.json");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels * 2, .5f);
    const auto stage = [&](const std::string& clip) {
        const auto path = root / "assets-local" / clip;
        fs::create_directories(path.parent_path());
        REQUIRE(av::audio::write_wave(path, tone));
    };
    for (const auto& layer : manifest.at("guns").at("vandal").at("layers"))
        for (const auto& clip : layer.at("clips")) stage(clip.get<std::string>());
    {
        AssetsOverride override_assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        bank.preload_enemy_fire(mixer, "vandal");
        const auto shot = [&](float distance, glm::vec3 direction) {
            REQUIRE(bank.play_enemy_fire(mixer, "vandal", {}, {0, 0, -distance}, direction, false));
            return bank.last_enemy_clips();
        };
        const auto level = [&](float distance, glm::vec3 direction) {
            float gain = 0;
            for (const auto& clip : shot(distance, direction)) gain += clip.gain;
            return gain;
        };
        constexpr glm::vec3 toward{0, 0, 1}, side{1, 0, 0}, away{0, 0, -1};
        // Up close the crack and the mechanical layer join the facing layer from every side.
        CHECK(shot(1, toward).size() == 3);
        CHECK(shot(1, toward)[0].gain == doctest::Approx(.272f));
        CHECK(shot(1, toward)[1].gain == doctest::Approx(.034f));
        CHECK(shot(1, toward)[2].gain == doctest::Approx(.086f));
        CHECK(shot(1, toward)[2].pitch == doctest::Approx(1.f).epsilon(.006));
        CHECK(shot(1, toward)[0].spatial);
        CHECK(shot(10, side).size() == 3);
        CHECK(shot(10, away).size() == 3);
        // The crack drops 4 dB behind the barrel, half of it at 83.75 degrees.
        const auto crack = [&](float degrees) {
            const float radians = degrees * std::numbers::pi_v<float> / 180;
            const auto clips = shot(10, {std::sin(radians), 0, std::cos(radians)});
            return 20 * std::log10(clips[clips.size() - 2].gain);
        };
        CHECK(crack(40) == doctest::Approx(crack(0)));
        CHECK(crack(83.75f) == doctest::Approx(crack(0) - 2).epsilon(.001));
        CHECK(crack(180) == doctest::Approx(crack(0) - 4).epsilon(.001));
        CHECK(shot(35, side).size() == 2);
        // Turning blends the front and side layers, and 40 to 55 m blends close into distant.
        CHECK(shot(10, glm::normalize(glm::vec3(1, 0, 2))).size() == 4);
        CHECK(shot(52, toward).size() == 2);
        CHECK(shot(70, toward).size() == 1);
        CHECK(level(5, toward) > level(20, toward));
        CHECK(level(20, toward) > level(40, toward));
        CHECK(level(40, toward) > level(100, toward));
        CHECK_FALSE(bank.play_enemy_fire(mixer, "vandal", {}, {0, 0, -230}, toward, false));

        // A long spray never piles up more than five ringing shots of one layer.
        const auto loudness = [&](int shots, bool second) {
            Mixer spray;
            spray.listener({}, {0, 0, -1});
            std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 10);
            for (int i = 0; i < shots; ++i) {
                REQUIRE(bank.play_enemy_fire(spray, "vandal", {}, {0, 0, -20}, toward, false));
                if (second) REQUIRE(bank.play_enemy_fire(spray, "vandal", {}, {8, 0, -20}, toward, false));
                REQUIRE(spray.render(samples));
            }
            return std::abs(samples.back());
        };
        CHECK(loudness(12, false) == doctest::Approx(loudness(5, false)).epsilon(.02));
        CHECK(loudness(5, true) > loudness(5, false) * 1.3f);
    }
    fs::remove_all(root);
}

TEST_CASE("Layered enemy fire reuses decoded clips without checking the file again")
{
    const auto root = test::root / "build/validation/enemy-fire-cached";
    const auto assets = root / "assets-local";
    const auto name = "media/enemy-fire/vandal/cached.wav";
    const auto path = assets / name;
    fs::create_directories(path.parent_path());
    fs::create_directories(root / "data/audio");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .5f);
    REQUIRE(av::audio::write_wave(path, tone));
    auto manifest = av::read_json(test::root / "data/audio/enemy-fire.json");
    auto layer = manifest["guns"]["vandal"]["layers"][0];
    layer["clips"] = {name};
    manifest["guns"] = {{"vandal", {{"layers", {layer}}}}};
    std::ofstream(root / "data/audio/enemy-fire.json") << manifest;

    AssetsOverride override_assets(assets);
    av::audio::Bank bank(root);
    Mixer mixer;
    const auto resolved = bank.resolve(name);
    REQUIRE(resolved.has_value());
    REQUIRE(mixer.preload(*resolved));
    REQUIRE(fs::remove(*resolved));
    CHECK_FALSE(bank.resolve(name).has_value());
    bank.preload_enemy_fire(mixer, "vandal");
    REQUIRE(bank.play_enemy_fire(mixer, "vandal", {}, {0, 0, -1}, {0, 0, 1}, false));
    REQUIRE(bank.last_enemy_clips().size() == 1);
    CHECK(bank.last_enemy_clips().front().path == name);
}

TEST_CASE("Every gun has its own enemy fire layers with no silent direction up close")
{
    const auto root = test::root / "build/validation/enemy-fire-guns";
    fs::remove_all(root);
    fs::create_directories(root / "data/audio");
    const auto manifest = av::read_json(test::root / "data/audio/enemy-fire.json");
    fs::copy_file(test::root / "data/audio/enemy-fire.json", root / "data/audio/enemy-fire.json");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .5f);
    for (const auto& gun : manifest.at("guns")) {
        for (const auto& layer : gun.at("layers")) {
            for (const auto& clip : layer.at("clips")) {
                const auto path = root / "assets-local" / clip.get<std::string>();
                fs::create_directories(path.parent_path());
                REQUIRE(av::audio::write_wave(path, tone));
            }
        }
    }
    {
        AssetsOverride override_assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        const auto rules = av::read_json(test::root / "data/rulesets/upstream-weapons.json");
        for (const auto& weapon : rules.at("weapons")) {
            const auto id = weapon.at("id").get<std::string>();
            if (id == "melee") continue;
            CAPTURE(id);
            REQUIRE(manifest.at("guns").contains(id));
            bank.preload_enemy_fire(mixer, id);
            bank.preload_enemy_fire(mixer, id);
            const auto level = [&](float distance, float degrees) {
                const float turn = glm::radians(degrees);
                if (!bank.play_enemy_fire(mixer, id, {}, {0, 0, -distance},
                                          {std::sin(turn), 0, std::cos(turn)}, false)) return 0.f;
                float gain = 0;
                for (const auto& clip : bank.last_enemy_clips()) {
                    CHECK(clip.path.starts_with("media/enemy-fire/" + id + "/"));
                    CHECK(clip.gain <= 1.f);
                    gain += clip.gain;
                }
                return gain;
            };
            for (float degrees = 0; degrees <= 180; degrees += 5) {
                CAPTURE(degrees);
                CHECK(level(5, degrees) > .05f);
            }
            // The Outlaw front layer sits as low as its side layer in the source.
            CHECK(level(5, 0) >= level(5, 90));
            CHECK(level(5, 0) > level(35, 0));
            // A shot aimed at the listener carries across a map, also from suppressed guns.
            // Thrown daggers fall silent at 50 m in the source.
            CHECK((level(100, 0) > .01f) == (id != "bladestorm"));
        }
        const auto clips = [&](std::string_view key) {
            REQUIRE(bank.play_enemy_fire(mixer, key, {}, {0, 0, -5}, {0, 0, 1}, false));
            return bank.last_enemy_clips();
        };
        for (const auto& [key, gun] : manifest.at("guns").items()) {
            if (key.find('.') == std::string::npos) continue;
            CAPTURE(key);
            const auto played = clips(key);
            const auto first = gun.at("layers")[0].at("clips").get<std::vector<std::string>>();
            CHECK(std::ranges::count(first, played[0].path) == 1);
        }
        CHECK(clips("bladestorm.alt5").size() == 3);
        // Only the mechanical layer plays where a Bucky alternate shot bursts.
        CHECK(clips("bucky.burst").size() == 1);
        // An unknown mode plays the gun's own shot.
        CHECK(clips("vandal.unknown")[0].path.starts_with("media/enemy-fire/vandal/"));

        // The tail of a five dagger throw starts 80 ms after the rest.
        const auto energy = [&](const char* key) {
            Mixer late;
            late.listener({}, {0, 0, -1});
            REQUIRE(bank.play_enemy_fire(late, key, {}, {0, 0, -5}, {0, 0, 1}, false));
            std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 10);
            REQUIRE(late.render(samples));
            // The staged clips last 50 ms.
            return std::pair{std::abs(samples[samples.size() * 65 / 100]), std::abs(samples[samples.size() * 95 / 100])};
        };
        CHECK(energy("bladestorm.alt5").first < .001f);
        CHECK(energy("bladestorm.alt5").second > .01f);
        CHECK(energy("vandal").first > .001f);
    }
    fs::remove_all(root);
}

TEST_CASE("Local melee damage samples do not replay imported swing audio")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-melee-swing-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    {
        AssetsOverride override(assets);
        for (const std::string family : {"reaver-butterfly-knife", "duplicate-fixture"}) {
            CAPTURE(family);
            const auto relative = "media/melee-" + family;
            const auto pack = assets / relative;
            fs::create_directories(pack);
            std::ofstream(pack / "actions.json") << R"({"actions":{"attack1":1,"heavy":1}})";
            REQUIRE(av::audio::write_wave(pack / "attack1.wav", tone));
            REQUIRE(av::audio::write_wave(pack / "heavy.wav", tone));
            const auto skin = family + "-standard";
            const std::string weapon = family == "duplicate-fixture" ? "knife" : "melee";
            aimval::DrillAudio audio(root, false);
            audio.preload(weapon, skin);
            REQUIRE(audio.bank().resolved_melee_pack(skin) == "melee-" + family);
            CHECK(av::audio::Bank::melee_pack(skin).empty());
            WeaponDefinition definition;
            definition.id = weapon;
            PlayerState player;
            player.grounded = true;
            MovementPose pose;
            WeaponState gun;
            const auto step = [&](std::int64_t tick, std::int64_t swing,
                                  std::uint64_t hits, bool heavy = false) {
                gun.tick = tick;
                gun.melee.tick = swing;
                gun.melee.heavy = heavy;
                gun.alternateShot = heavy;
                audio.step(player, pose, definition, gun, hits, 1);
            };
            step(1, -1, 0);
            step(10, 10, 0);
            step(33, 10, 1);
            step(34, 10, 1);
            step(80, 80, 1, true);
            step(103, 80, 2, true);
            CHECK(audio.melee_requested[relative + "/attack1.wav"] == 1);
            CHECK(audio.melee_requested[relative + "/heavy.wav"] == 1);
            CHECK(audio.melee_played == audio.melee_requested);
            CHECK(audio.requested[unsigned(Cue::fire)] == 0);
            CHECK(audio.requested[unsigned(Cue::alternate)] == 0);

            // The local swing watermark must not suppress another caller's spatial route.
            Mixer remote(false);
            av::audio::Bank remote_bank(root);
            REQUIRE(remote_bank.play(remote, Cue::fire, weapon, skin, 1, glm::vec3{2, 0, 0}));
            CHECK(remote_bank.last_clip().path == relative + "/attack1.wav");
            CHECK(remote_bank.last_clip().spatial);
        }
    }
    fs::remove_all(root);
}

TEST_CASE("Remote voices keep the far ear audible and enemy fire retains direction")
{
    const auto path = test::root / "build/validation/enemy-pan.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    const auto render = [](Mixer& mixer) {
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(mixer.render(samples));
        std::array<double, 2> channels{};
        for (std::size_t i = 0; i < samples.size(); ++i) channels[i % 2] += std::abs(samples[i]);
        return channels;
    };
    const auto energy = [&](glm::vec3 position,
                            av::audio::VoiceGroup group = av::audio::VoiceGroup::general) {
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        REQUIRE(mixer.play(path, 1, 1, position, group));
        return render(mixer);
    };
    // A source at 90 degrees plays at full level in the near ear and at the HRTF far-ear
    // level in the other. Ambience shares the same HRTF panner.
    const auto side = energy({6, 0, 0});
    CHECK(side[0] / side[1] == doctest::Approx(.6).epsilon(.02));
    const auto ambient = energy({6, 0, 0}, av::audio::VoiceGroup::ambience);
    CHECK(ambient[0] / ambient[1] == doctest::Approx(.6).epsilon(.02));
    const auto front = energy({0, 0, -6});
    const auto behind = energy({0, 0, 6});
    CHECK(front[0] == doctest::Approx(front[1]).epsilon(.02));
    CHECK(behind[0] == doctest::Approx(front[0]).epsilon(.02));
    CHECK(behind[1] == doctest::Approx(front[1]).epsilon(.02));
    fs::remove(path);

    if (!have_upstream()) return;
    av::audio::Bank bank(test::root);
    Mixer mixer;
    mixer.listener({}, {0, 0, -1});
    REQUIRE(bank.play(mixer, av::audio::Cue::enemy, "vandal", {}, 1, glm::vec3(6, 0, 0)));
    CHECK(bank.last_clip().spatial);
    const auto shot = render(mixer);
    REQUIRE(shot[1] > 0);
    CHECK(shot[1] > shot[0]);
}

TEST_CASE("Melee audio never replays a heard swing after weapon reconciliation")
{
    const auto root = fs::temp_directory_path() / ("aimval-melee-reconciliation-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    const auto pack = assets / "media/melee-reconciliation-fixture";
    fs::create_directories(pack);
    std::ofstream(pack / "actions.json") << R"({"actions":{"attack1":1,"heavy":1}})";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2, .25f);
    REQUIRE(av::audio::write_wave(pack / "attack1.wav", tone));
    REQUIRE(av::audio::write_wave(pack / "heavy.wav", tone));
    constexpr auto skin = "reconciliation-fixture-standard";
    {
        AssetsOverride override(assets);
        aimval::DrillAudio audio(root, false);
        audio.preload("melee", skin);
        REQUIRE(audio.bank().resolved_melee_pack(skin) == "melee-reconciliation-fixture");
        WeaponDefinition melee;
        melee.id = "melee";
        PlayerState player;
        player.grounded = true;
        MovementPose pose;
        WeaponState state;
        const auto step = [&](std::int64_t now, std::int64_t event, unsigned swaps,
                              bool heavy = false) {
            state.tick = now;
            state.melee.tick = event;
            state.melee.heavy = heavy;
            audio.step(player, pose, melee, state, 0, swaps);
        };
        const std::string light = "media/melee-reconciliation-fixture/attack1.wav";
        const std::string heavy = "media/melee-reconciliation-fixture/heavy.wav";
        step(1, -1, 1);
        step(10, 10, 1);
        CHECK(audio.melee_requested[light] == 1);
        // Reconciliation may expose an absent or older action and replay pending input.
        // Neither correction can un-hear this action.
        step(11, -1, 1);
        step(12, 10, 1);
        step(13, 8, 1);
        step(14, 10, 1);
        CHECK(audio.melee_requested[light] == 1);
        // Future action stamps aren't presented ahead of their simulation tick.
        step(79, 80, 1, true);
        CHECK(audio.melee_requested[heavy] == 0);
        step(80, 80, 1, true);
        CHECK(audio.melee_requested[heavy] == 1);
        step(81, -1, 1, true);
        step(82, 80, 1, true);
        CHECK(audio.melee_requested[heavy] == 1);
        // A subsequent authored swing is still audible.
        step(210, 210, 1, true);
        CHECK(audio.melee_requested[heavy] == 2);
        // A new equip/life starts a new weapon-relative tick epoch.
        step(1, -1, 2);
        step(10, 10, 2);
        CHECK(audio.melee_requested[light] == 2);
        audio.sync_observer(0, 42, true);
        audio.sync_observer(0, 42, false);
        step(10, 10, 2);
        CHECK(audio.melee_requested[light] == 3);
        CHECK(audio.melee_played == audio.melee_requested);
    }
    fs::remove_all(root);
}

TEST_CASE("Naru Kami melee audio selects melee-naru-kami pack and kunai variants by event form")
{
    using av::audio::Bank;
    using av::melee::NaruForm;

    for (const char* skin : {"naru-kami", "naru-kami-purple", "naru-kami-white", "naru-kami-black"}) {
        CHECK(Bank::melee_pack(skin) == "melee-naru-kami");
    }
    CHECK(Bank::melee_pack("default") == "melee-tactical");
    CHECK(Bank::melee_pack("kuronami") == "melee-kuronami");
    CHECK(Bank::melee_pack("vct-2026-sigil-green") == "melee-vct-2026");

    // Katana form vs Kunai form vs Transform picks per app/fan-audio.js:56-60.
    CHECK(Bank::melee_action_name("melee-naru-kami", false, true, false, 0, NaruForm::katana, 4) ==
          "inspect");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, true, false, 0, NaruForm::kunai, 4) ==
          "kunaiInspect");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, true, 0, NaruForm::katana, 4) ==
          "heavy");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, true, 0, NaruForm::kunai, 4) ==
          "kunaiHeavy");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 3, NaruForm::katana, 4) ==
          "attack4");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 0, NaruForm::kunai, 4) ==
          "kunaiAttack1");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 2, NaruForm::kunai, 4) ==
          "kunaiAttack3");
    CHECK(Bank::melee_action_name("melee-naru-kami", false, false, false, 3, NaruForm::kunai, 4) ==
          "kunaiAttack1");
    CHECK(Bank::melee_action_name("melee-naru-kami", true, true, false, 0, NaruForm::kunai, 4) ==
          "toKunai");
    CHECK(Bank::melee_action_name("melee-naru-kami", true, true, false, 0, NaruForm::katana, 4) ==
          "toKatana");

    const Bank bank(test::root);
    const auto have_naru_audio = bank.resolve("media/melee-naru-kami/equip.wav").has_value();

    aimval::DrillAudio audio(test::root, false);
    audio.preload("melee", "naru-kami-white");
    audio.mixer.volume(1);

    WeaponDefinition melee_def;
    melee_def.id = "melee";
    melee_def.canFire = false;
    melee_def.runSpeed = 6.75;
    PlayerState player;
    player.grounded = true;
    MovementPose pose;
    pose.eye = {0, 1.6, 0};
    WeaponState state;

    // Equip plays media/melee-naru-kami/equip.wav.
    state.tick = 1;
    audio.step(player, pose, melee_def, state, 0, 1);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    if (have_naru_audio) {
        CHECK(audio.played[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    }

    auto step_melee = [&](std::int64_t tick, bool transform, bool inspect, bool heavy,
                          unsigned combo, NaruForm form, NaruForm from = NaruForm::katana) {
        state.tick = tick;
        state.melee.tick = tick;
        state.melee.transform = transform;
        state.melee.inspect = inspect;
        state.melee.heavy = heavy;
        state.melee.combo = combo;
        state.melee.form = form;
        state.melee.from = from;
        audio.step(player, pose, melee_def, state, 0, 1);
        // Stepping the same tick again must not retrigger.
        audio.step(player, pose, melee_def, state, 0, 1);
    };

    step_melee(10, false, true, false, 0, NaruForm::katana);
    step_melee(20, false, false, false, 0, NaruForm::katana);
    step_melee(30, false, false, false, 3, NaruForm::katana);
    step_melee(40, false, false, true, 0, NaruForm::katana);
    step_melee(50, true, true, false, 0, NaruForm::kunai, NaruForm::katana);
    step_melee(60, false, true, false, 0, NaruForm::kunai);
    step_melee(70, false, false, false, 0, NaruForm::kunai);
    step_melee(80, false, false, false, 2, NaruForm::kunai);
    step_melee(90, false, false, true, 0, NaruForm::kunai);
    step_melee(100, true, true, false, 0, NaruForm::katana, NaruForm::kunai);

    // Stale event (>= 0.15 s old) is suppressed.
    state.tick = 200;
    state.melee.tick = 170;
    state.melee.transform = false;
    state.melee.inspect = true;
    state.melee.form = NaruForm::kunai;
    audio.step(player, pose, melee_def, state, 0, 1);

    const std::array expected_clips{
        "media/melee-naru-kami/inspect.wav",
        "media/melee-naru-kami/attack1.wav",
        "media/melee-naru-kami/attack4.wav",
        "media/melee-naru-kami/heavy.wav",
        "media/melee-naru-kami/toKunai.wav",
        "media/melee-naru-kami/kunaiInspect.wav",
        "media/melee-naru-kami/kunaiAttack1.wav",
        "media/melee-naru-kami/kunaiAttack3.wav",
        "media/melee-naru-kami/kunaiHeavy.wav",
        "media/melee-naru-kami/toKatana.wav",
    };
    for (const char* clip : expected_clips) {
        CAPTURE(clip);
        CHECK(audio.melee_requested[clip] == 1);
    }
    CHECK(audio.melee_requested.size() == expected_clips.size());

    if (have_naru_audio) {
        CHECK(audio.melee_played == audio.melee_requested);
        for (const char* clip : expected_clips) {
            const auto path = bank.resolve(clip);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
        std::vector<float> samples(av::audio::Mixer::sample_rate * av::audio::Mixer::channels / 2);
        REQUIRE(audio.mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .005f; }));
    }
}

TEST_CASE("Remaining melee sound sets resolve every action and wrap the attack combo")
{
    using av::audio::Bank;
    using av::melee::NaruForm;

    struct Set {
        const char* pack;
        const char* skin;
        unsigned attacks;
        bool inspect;
    };
    const Set sets[]{
        {"melee-tactical", "default", 4, false},
        {"melee-prime-axe", "prime-axe", 4, false},
        {"melee-soulstrife", "soulstrife", 4, true},
        {"melee-kuronami", "kuronami", 4, true},
        {"melee-prime-kunai", "prime-kunai-v1", 4, true},
        {"melee-xenohunter", "xenohunter-knife", 4, true},
        {"melee-champions-2024", "champions-2024-blade", 4, true},
        {"melee-champions-2024", "champions-2024-jade-sword", 4, true},
        {"melee-champions-2021", "champions-2021-karambit-mvp", 4, true},
        {"melee-vct-2025", "vct-2025-karambit-blue", 4, true},
        {"melee-vct-2026", "vct-2026-sigil-green", 5, true},
        {"melee-ruined-king-blade", "ruined-king-blade-purple", 3, true},
        {"melee-suit-of-aeris", "suit-of-aeris-standard", 4, true},
        {"melee-onimaru-kunitsuna", "onimaru-kunitsuna-standard", 11, true},
    };

    const Bank bank(test::root);

    for (const auto& set : sets) {
        CAPTURE(set.pack);

        // Pure mapping and combo wrapping never touch the disk.
        CHECK(Bank::melee_pack(set.skin) == set.pack);
        for (unsigned combo = 0; combo <= set.attacks + 1; ++combo) {
            CAPTURE(combo);
            const auto expected = "attack" + std::to_string(combo % set.attacks + 1);
            CHECK(Bank::melee_action_name(set.pack, false, false, false, combo,
                                          NaruForm::katana, set.attacks) == expected);
        }

        // File-backed checks need the melee media layer (.upstream or the imported content).
        if (!bank.resolve("media/" + std::string(set.pack) + "/equip.wav")) {
            continue;
        }

        // Attack count follows the actions.json file, not a hard-coded list.
        CHECK(bank.melee_attack_count(set.pack) == set.attacks);

        const auto clips = bank.melee_clip_names(set.pack);
        REQUIRE_FALSE(clips.empty());
        CHECK(std::ranges::find(clips, std::string("equip")) != clips.end());
        CHECK(std::ranges::find(clips, std::string("heavy")) != clips.end());
        if (set.inspect) {
            CHECK(std::ranges::find(clips, std::string("inspect")) != clips.end());
        }
        for (unsigned i = 1; i <= set.attacks; ++i) {
            CAPTURE(i);
            CHECK(std::ranges::find(clips, "attack" + std::to_string(i)) != clips.end());
        }
        for (const auto& name : clips) {
            CAPTURE(name);
            const auto path = bank.resolve("media/" + std::string(set.pack) + "/" + name + ".wav");
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }
}

// Drives DrillAudio through equip, two light swings, heavy and any authored inspect.
static void check_melee_playback(const char* skin, const char* pack, bool inspect = true)
{
    using av::audio::Bank;
    CAPTURE(skin);
    CHECK(Bank::melee_pack(skin) == pack);
    const std::string media = std::string("media/") + pack + "/";

    const Bank bank(test::root);
    const bool have_audio = bank.resolve(media + "equip.wav").has_value();

    aimval::DrillAudio audio(test::root, false);
    audio.preload("melee", skin);
    audio.mixer.volume(1);

    WeaponDefinition melee_def;
    melee_def.id = "melee";
    melee_def.canFire = false;
    melee_def.runSpeed = 6.75;
    PlayerState player;
    player.grounded = true;
    MovementPose pose;
    pose.eye = {0, 1.6, 0};
    WeaponState state;

    state.tick = 1;
    audio.step(player, pose, melee_def, state, 0, 1);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    if (have_audio) {
        CHECK(audio.played[static_cast<unsigned>(av::audio::Cue::equip)] == 1);
    }

    auto step_melee = [&](std::int64_t tick, bool inspect, bool heavy, unsigned combo) {
        state.tick = tick;
        state.melee.tick = tick;
        state.melee.transform = false;
        state.melee.inspect = inspect;
        state.melee.heavy = heavy;
        state.melee.combo = combo;
        audio.step(player, pose, melee_def, state, 0, 1);
        audio.step(player, pose, melee_def, state, 0, 1);
    };

    step_melee(10, false, false, 0);
    step_melee(20, false, false, 1);
    step_melee(30, false, true, 0);
    if (inspect) step_melee(40, true, false, 0);

    std::vector expected_clips{media + "attack1.wav", media + "attack2.wav", media + "heavy.wav"};
    if (inspect) expected_clips.push_back(media + "inspect.wav");
    for (const auto& clip : expected_clips) {
        CAPTURE(clip);
        CHECK(audio.melee_requested[clip] == 1);
    }
    CHECK(audio.melee_requested.size() == expected_clips.size());

    if (have_audio) {
        CHECK(audio.melee_played == audio.melee_requested);
        for (const auto& clip : expected_clips) {
            const auto path = bank.resolve(clip);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
        std::vector<float> samples(av::audio::Mixer::sample_rate * av::audio::Mixer::channels / 2);
        REQUIRE(audio.mixer.render(samples));
        CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .005f; }));
    }
}

TEST_CASE("Stock knife viewmodel plays equip and both swing sounds")
{
    check_melee_playback("knife", "melee-tactical", false);
}

TEST_CASE("Champions 2024 Jade Sword melee audio plays equip, light swings, heavy and inspect")
{
    check_melee_playback("champions-2024-jade-sword", "melee-champions-2024");
}

TEST_CASE("Ruined King melee audio plays equip, light swings, heavy and inspect")
{
    check_melee_playback("ruined-king-blade-standard", "melee-ruined-king-blade");
}

TEST_CASE("Onimaru Kunitsuna melee audio plays equip, light swings, heavy and inspect")
{
    check_melee_playback("onimaru-kunitsuna-standard", "melee-onimaru-kunitsuna");
}

TEST_CASE("Lobby and buy menu sounds keep their game levels on the effects channel")
{
    namespace fs = std::filesystem;
    auto manifest = av::read_json(test::root / "data/audio/lobby-sfx.json");
    for (const auto* name : {"join", "leave", "chat", "match_found", "duel_start", "shop_open", "shop_close",
                             "shop_hover", "shop_buy", "shop_error", "match_title"}) {
        CAPTURE(name);
        REQUIRE(manifest.at("events").contains(name));
        CHECK_FALSE(manifest.at("events").at(name).at("event").get<std::string>().empty());
    }

    const auto root = fs::temp_directory_path() / ("aimval-lobby-sfx-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    fs::create_directories(root / "assets-local/media/lobby");
    // The bank also searches parent packs, where the real chat clip may be installed.
    manifest["events"]["fixture_missing"] = manifest.at("events").at("chat");
    std::ofstream(root / "data/audio/lobby-sfx.json") << manifest.dump(2) << '\n';
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 4, .25f);
    REQUIRE(av::audio::write_wave(root / "assets-local/media/lobby/join.wav", tone));
    REQUIRE(av::audio::write_wave(root / "assets-local/media/lobby/match_found.wav", tone));
    REQUIRE(av::audio::write_wave(root / "assets-local/media/lobby/shop_open.wav", tone));

    AssetsOverride override_assets(root / "assets-local");
    aimval::DrillAudio audio(root, false);
    CHECK(audio.bank().ui_line("chat"));
    CHECK_FALSE(audio.bank().ui_line("nope"));
    REQUIRE(audio.bank().ui_line("fixture_missing"));
    CHECK_FALSE(audio.ui_sound("fixture_missing"));
    CHECK_FALSE(audio.ui_sound("nope"));
    audio.set_announcer_volume(0);
    audio.set_volume(1, 1);
    REQUIRE(audio.ui_sound("join"));
    std::array<float, 4096> samples{};
    REQUIRE(audio.mixer.render(samples));
    const float join_peak = *std::ranges::max_element(samples);
    REQUIRE(join_peak > .1f);
    audio.mixer.stop();
    REQUIRE(audio.ui_sound("match_found"));
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) == doctest::Approx(join_peak * .5f).epsilon(.001));
    audio.mixer.stop();
    audio.mixer.stop();
    CHECK(audio.bank().ui_line("join")->gain == 1.f);
    CHECK(audio.bank().ui_line("shop_hover")->cents == 1000.f);
    CHECK(audio.bank().ui_line("shop_buy")->cents_random == 25.f);
    REQUIRE(audio.ui_sound("shop_open"));
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) ==
          doctest::Approx(join_peak * std::pow(10.f, -14.f / 20.f)).epsilon(.001));
    audio.mixer.stop();
    audio.set_volume(1, 0);
    REQUIRE(audio.ui_sound("join"));
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) == doctest::Approx(0).epsilon(.001));
    fs::remove_all(root);
}

TEST_CASE("Footsteps and landings choose the clip set of the surface under the pawn")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-step-surfaces-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .2f);
    // Concrete and Water have both sets, Grass only a run set, Mud lists a clip that is missing.
    const std::vector<std::pair<std::string, std::string>> staged{
        {"concrete", "run_1"}, {"concrete", "run_2"}, {"concrete", "land_1"},
        {"water", "run_1"}, {"water", "run_2"}, {"water", "run_3"}, {"water", "land_1"},
        {"grass", "run_1"}};
    nlohmann::json surfaces = nlohmann::json::object();
    for (const auto& [surface, clip] : staged) {
        const auto relative = "media/footsteps/" + surface + "/" + clip + ".wav";
        fs::create_directories((root / "assets-local" / relative).parent_path());
        REQUIRE(av::audio::write_wave(root / "assets-local" / relative, tone));
        auto name = surface;
        name[0] = static_cast<char>(std::toupper(name[0]));
        auto& entry = surfaces[name];
        if (entry.is_null()) entry = {{"run", nlohmann::json::array()}, {"land", nlohmann::json::array()}};
        entry[clip.starts_with("run") ? "run" : "land"].push_back({{"path", relative}});
    }
    surfaces["Mud"] = {{"run", {{{"path", "media/footsteps/mud/run_1.wav"}}}},
                       {"land", nlohmann::json::array()}};
    surfaces["NotASurface"] = {{"run", {{{"path", "media/footsteps/concrete/run_1.wav"}}}},
                               {"land", nlohmann::json::array()}};
    std::ofstream(root / "data/audio/footstep-surfaces.json")
        << nlohmann::json{{"version", 1}, {"surfaces", surfaces}}.dump() << '\n';
    constexpr auto water_jump = "media/footsteps/water/jump_1.wav";
    REQUIRE(av::audio::write_wave(root / "assets-local" / water_jump, tone));
    const auto jump_layer = nlohmann::json::array({{{"path", water_jump}}});
    const auto jump_layers = nlohmann::json::array({jump_layer});
    std::ofstream(root / "data/audio/jump-surfaces.json")
        << nlohmann::json{{"surfaces", {{"Water", jump_layers}}}}.dump() << '\n';

    {
        AssetsOverride override_assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        const auto water = av::step_surface_from_name("Water");
        const auto grass = av::step_surface_from_name("Grass");
        const auto mud = av::step_surface_from_name("Mud");
        const auto concrete = av::step_surface_from_name("Concrete");

        CHECK(bank.step_clips(Cue::step, water).size() == 3);
        CHECK(bank.step_clips(Cue::land, water).size() == 1);
        // Unknown surface, a surface with no land clips and one whose clips are missing all fall
        // back to the default surface, so a step never selects nothing.
        CHECK(bank.step_clips(Cue::step, av::unknown_step_surface).size() == 2);
        CHECK(bank.step_clips(Cue::land, grass).size() == 1);
        CHECK(bank.step_clips(Cue::land, grass)[0] == "media/footsteps/concrete/land_1.wav");
        CHECK(bank.step_clips(Cue::step, mud).size() == 2);
        CHECK(bank.step_clips(Cue::step, 250).size() == 2);
        CHECK(bank.step_clips(Cue::step, concrete)[0] == "media/footsteps/concrete/run_1.wav");

        std::vector<float> out(Mixer::sample_rate * Mixer::channels / 2);
        const auto energy = [&](int start_ms, int end_ms, int channel) {
            double sum = 0;
            for (int i = start_ms * 48; i < end_ms * 48; ++i) {
                const auto sample = out[2 * i + channel];
                sum += sample * sample;
            }
            return sum;
        };

        for (int step = 0; step < 2; ++step) {
            REQUIRE(bank.play(mixer, Cue::step, "vandal", {}, 1, {}, {}, false, false, water));
            REQUIRE(mixer.render(out));
            const auto left = energy(5, 25, 0), right = energy(5, 25, 1);
            REQUIRE(left > 0);
            REQUIRE(right > 0);
            // Both dry channels carry the 0.2 input at 20 dB below its original level.
            CHECK(left == doctest::Approx(960 * .02 * .02).epsilon(.01));
            CHECK(right == doctest::Approx(left).epsilon(.01));
            CHECK(energy(60, 90, 0) < 1e-10);
            CHECK(energy(60, 90, 1) < 1e-10);
        }
        REQUIRE(bank.play(mixer, Cue::step, "vandal", {}, 1, glm::vec3{0, 0, -1}, {}, false, false, water));
        REQUIRE(mixer.render(out));
        const auto tail = energy(60, 90, 0);
        CHECK(tail > 1e-6);
        CHECK(energy(150, 180, 0) < tail * .1);
        CHECK(energy(450, 480, 0) < 1e-10);

        aimval::DrillAudio audio(root, false);
        PlayerState player{};
        WeaponDefinition def{};
        def.id = "vandal";
        def.runSpeed = 5.4;
        const auto tick = [&] {
            audio.step(player, {}, def, {}, 0, 0, false, false, false,
                       [water](Vec3) { return water; });
        };
        tick();
        player.grounded = false;
        player.velocity.y = -1;
        tick();
        CHECK(audio.requested[unsigned(Cue::jump)] == 0);
        player.grounded = true;
        tick();
        player.grounded = false;
        player.velocity.y = 5;
        tick();
        tick();
        CHECK(audio.played[unsigned(Cue::jump)] == 1);
        CHECK(audio.bank().last_clip().path == water_jump);
        CHECK(audio.bank().last_clip().pitch == doctest::Approx(1.f));
        CHECK(audio.bank().last_clip().gain == doctest::Approx(.199526f));

        const auto played_from = [&](Cue cue, av::StepSurface surface, std::string_view folder) {
            for (int i = 0; i < 40; ++i) {
                if (!bank.play(mixer, cue, "vandal", {}, 1, {}, {}, false, false, surface)) return false;
                if (bank.last_clip().path.find(folder) == std::string::npos) return false;
            }
            return true;
        };
        CHECK(played_from(Cue::step, water, "/water/run_"));
        CHECK(played_from(Cue::land, water, "/water/land_"));
        CHECK(bank.last_clip().gain == doctest::Approx(.199526f));
        CHECK(played_from(Cue::step, av::unknown_step_surface, "/concrete/run_"));
        CHECK(played_from(Cue::land, mud, "/concrete/land_"));
        // Remote footsteps use the same selection.
        CHECK(bank.play(mixer, Cue::step, "vandal", {}, 1, glm::vec3{1, 0, 2}, {}, false, false, water));
        CHECK(bank.last_clip().path.find("/water/run_") != std::string::npos);
        CHECK(bank.last_clip().gain == doctest::Approx(.446684f));
        REQUIRE(bank.play(mixer, Cue::land, "vandal", {}, 1, glm::vec3{1, 0, 2}, {}, false, false, water));
        CHECK(bank.last_clip().gain == doctest::Approx(.446684f));
        REQUIRE(bank.play(mixer, Cue::jump, "vandal", {}, 1, glm::vec3{1, 0, 2}, {}, false, false, water));
        CHECK(bank.last_clip().path == water_jump);
        CHECK(bank.last_clip().gain == doctest::Approx(.446684f));
    }
    fs::remove_all(root);
}

TEST_CASE("Footsteps keep the generic upstream set without a surface manifest")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-step-generic-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data");
    {
        av::audio::Bank bank(root);
        CHECK(bank.step_clips(Cue::step, av::step_surface_from_name("Water")).empty());
        CHECK(bank.step_clips(Cue::land, av::unknown_step_surface).empty());
    }
    fs::remove_all(root);
}

TEST_CASE("The shipped footstep surface manifest names only known surfaces and the default has clips")
{
    const auto manifest_path = test::root / "data/audio/footstep-surfaces.json";
    REQUIRE(fs::is_regular_file(manifest_path));
    const auto manifest = av::read_json(manifest_path);
    CHECK(manifest.at("defaultSurface") == std::string(av::default_step_surface_name));
    for (const auto& [name, entry] : manifest.at("surfaces").items()) {
        CHECK_MESSAGE(av::step_surface_from_name(name) != av::unknown_step_surface, name);
        CHECK_FALSE(entry.at("run").empty());
        CHECK_FALSE(entry.at("land").empty());
    }
    CHECK(manifest.at("surfaces").contains(std::string(av::default_step_surface_name)));
    for (const auto id : {"Water", "Grass", "Metal", "Wood", "Gravel", "Dirt"}) {
        CHECK(manifest.at("surfaces").contains(id));
    }
}

TEST_CASE("Bullet impacts play one clip of every layer of the surface and fall back to the default")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-impact-surfaces-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "data/audio");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 20, .2f);
    // Concrete has two layers, Water one, Glass lists clips that are not staged.
    const std::map<std::string, std::vector<std::vector<std::string>>> layout{
        {"Concrete", {{"c1", "c2"}, {"c3"}}}, {"Water", {{"w1", "w2", "w3"}}}};
    nlohmann::json surfaces = nlohmann::json::object();
    for (const auto& [name, layers] : layout) {
        auto folder = name;
        std::ranges::transform(folder, folder.begin(), [](unsigned char c) { return std::tolower(c); });
        nlohmann::json out = nlohmann::json::array();
        for (const auto& layer : layers) {
            nlohmann::json clips = nlohmann::json::array();
            for (const auto& clip : layer) {
                const auto relative = "media/impacts/" + folder + "/" + clip + ".wav";
                fs::create_directories((root / "assets-local" / relative).parent_path());
                REQUIRE(av::audio::write_wave(root / "assets-local" / relative, tone));
                clips.push_back({{"path", relative}});
            }
            out.push_back(std::move(clips));
        }
        surfaces[name] = {{"layers", std::move(out)}};
    }
    surfaces["Glass"] = {{"layers", {{{{"path", "media/impacts/glass/missing.wav"}}}}}};
    surfaces["NotASurface"] = {{"layers", {{{{"path", "media/impacts/concrete/c1.wav"}}}}}};
    const auto impactGain = av::read_json(test::root / "data/audio/impact-surfaces.json").at("gain").get<float>();
    std::ofstream(root / "data/audio/impact-surfaces.json")
        << nlohmann::json{{"version", 1}, {"gain", impactGain}, {"surfaces", surfaces}}.dump() << '\n';

    {
        AssetsOverride override_assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        const auto water = av::step_surface_from_name("Water");
        const auto glass = av::step_surface_from_name("Glass");

        REQUIRE(bank.impact_layers(water).size() == 1);
        CHECK(bank.impact_layers(water)[0].size() == 3);
        // Unknown, out of range and unstaged surfaces all play the default surface.
        CHECK(bank.impact_layers(av::unknown_step_surface).size() == 2);
        CHECK(bank.impact_layers(250).size() == 2);
        CHECK(bank.impact_layers(glass).size() == 2);
        CHECK(bank.impact_layers(glass)[0][0] == "media/impacts/concrete/c1.wav");

        for (int i = 0; i < 40; ++i) {
            REQUIRE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {1, 1}, false, false, water));
            REQUIRE(bank.last_impact_clips().size() == 1);
            CHECK(bank.last_impact_clips()[0].find("/water/w") != std::string::npos);
        }
        for (int i = 0; i < 40; ++i) {
            REQUIRE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {1, 1}, false, false,
                              av::unknown_step_surface));
            const auto& clips = bank.last_impact_clips();
            REQUIRE(clips.size() == 2);
            CHECK((clips[0].ends_with("c1.wav") || clips[0].ends_with("c2.wav")));
            CHECK(clips[1].ends_with("c3.wav"));
        }
        // The manifest gain scales every layer, and a muted mix plays nothing.
        CHECK(bank.last_clip().gain == doctest::Approx(impactGain));
        REQUIRE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {.5f, 1}, false, false, water));
        CHECK(bank.last_clip().gain == doctest::Approx(.5f * impactGain));
        CHECK_FALSE(bank.play(mixer, Cue::impact, {}, {}, 1, glm::vec3{1, 0, 2}, {0, 1}, false, false, water));
    }
    fs::remove_all(root);
}

TEST_CASE("The shipped impact manifest names known surfaces, layers every clip path and reaches the bank")
{
    const auto manifest_path = test::root / "data/audio/impact-surfaces.json";
    REQUIRE(fs::is_regular_file(manifest_path));
    const auto manifest = av::read_json(manifest_path);
    CHECK(manifest.at("defaultSurface") == std::string(av::default_step_surface_name));
    CHECK(manifest.at("gain").get<float>() == doctest::Approx(std::pow(10.f, -6.f / 20.f)));
    for (const auto& [name, entry] : manifest.at("surfaces").items()) {
        CHECK_MESSAGE(av::step_surface_from_name(name) != av::unknown_step_surface, name);
        CHECK_FALSE(entry.at("layers").empty());
        for (const auto& layer : entry.at("layers")) {
            CHECK_FALSE(layer.empty());
            for (const auto& clip : layer) {
                const auto path = clip.at("path").get<std::string>();
                CHECK_MESSAGE(path.starts_with("media/impacts/"), path);
            }
        }
    }
    CHECK(manifest.at("surfaces").at(std::string(av::default_step_surface_name)).at("layers").size() == 2);
    for (const auto id : {"Water", "Glass", "Metal", "Wood", "Gravel", "Dirt", "Tree", "Impenetrable"}) {
        CHECK_MESSAGE(manifest.at("surfaces").contains(id), id);
    }

    // The cue exists and carries a range, so an impact beside the listener is heard and a far one is not.
    CHECK(av::audio::cue_names[unsigned(av::audio::Cue::impact)] == "impact");
    av::audio::Bank bank(test::root);
    const auto near_mix = bank.spatial_mix(av::audio::Cue::impact, {0, 0, 0}, {5, 0, 0}, false);
    const auto edge_mix = bank.spatial_mix(av::audio::Cue::impact, {0, 0, 0}, {49, 0, 0}, false);
    const auto far_mix = bank.spatial_mix(av::audio::Cue::impact, {0, 0, 0}, {50, 0, 0}, false);
    CHECK(near_mix.gain > 0.5f);
    const auto mid_mix = bank.spatial_mix(av::audio::Cue::impact, {}, {25, 0, 0}, false);
    CHECK(mid_mix.gain == doctest::Approx(.125f));
    CHECK(mid_mix.low_pass_hz > 0);
    CHECK(mid_mix.low_pass_hz < near_mix.low_pass_hz);
    CHECK(edge_mix.gain > 0);
    CHECK(edge_mix.gain < near_mix.gain);
    CHECK(far_mix.gain == 0);
}

TEST_CASE("Wwise audio depth follows the measured boot, Cloudburst and door profiles")
{
    const av::audio::Bank bank(test::root);
    const auto at = [&](std::string_view profile, float distance) {
        return bank.distance_mix(profile, distance, {.5f});
    };
    CHECK(at("boot_run_land", 2).gain == doctest::Approx(.7498942f));
    CHECK(at("boot_run_land", 16).gain == doctest::Approx(.20389273f));
    CHECK(at("boot_run_land", 30).gain == doctest::Approx(.12589252f));
    CHECK(at("boot_run_land", 32.5f).gain == 0);
    CHECK(at("boot_run_land", 2).low_pass_hz == 0);
    CHECK(at("boot_run_land", 16).low_pass_hz > 0);
    CHECK(at("aim-audio/jett/smoke-flight.wav", 40).gain == doctest::Approx(.12589252f));
    CHECK(at("aim-audio/jett/smoke-form.wav", 30).gain == doctest::Approx(.12589252f));
    CHECK(at("aim-audio/jett/smoke-loop.wav", 30).gain == 0);
    CHECK(at("media/map-doors/lotus-end.wav", 40).gain == doctest::Approx(.125f));
    CHECK(at("media/map-doors/lotus-rotate.wav", 40).low_pass_hz > 0);
    CHECK(at("bind_door", 40).gain == doctest::Approx(.125f));
    CHECK(at("bind_door", 80).gain == 0);
    CHECK(at("aim-audio/missing.wav", 40).gain == .5f);

    const auto path = fs::temp_directory_path() / ("aimval-audio-depth-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 8);
    for (std::size_t i = 0; i < tone.size(); i += 2) {
        tone[i] = tone[i + 1] = .2f * std::sin(6.2831853f * 6000.f * float(i / 2) / Mixer::sample_rate);
    }
    REQUIRE(av::audio::write_wave(path, tone));
    const auto render = [&](float cutoff) {
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        REQUIRE(mixer.play(path, 1, 1, glm::vec3{50, 0, 0}, av::audio::VoiceGroup::general,
                           0, false, 0, cutoff));
        std::vector<float> out(tone.size());
        REQUIRE(mixer.render(out));
        std::array<float, 2> energy{};
        for (std::size_t i = out.size() / 2; i < out.size(); ++i) {
            energy[i % 2] += out[i] * out[i];
        }
        return energy;
    };
    const auto dry = render(0);
    const auto filtered = render(at("bind_door", 50).low_pass_hz);
    CHECK(filtered[1] < dry[1] * .01f);
    CHECK(filtered[1] > filtered[0]);
    fs::remove(path);
}

TEST_CASE("Primordium Vandal first person fire and inspect play across variants")
{
    using av::audio::Bank;
    using av::audio::Cue;

    const Bank probe(test::root);
    const auto fire_path = probe.resolve("media/primordium-vandal/fire.wav");
    const auto timelines_path = probe.resolve("aim-audio/primordium-vandal/timelines.json");
    if (!fire_path || !timelines_path) {
        MESSAGE("Primordium local audio check requires content/audio or upstream media");
        return;
    }

    const auto references = probe.references();
    CHECK(std::ranges::find(references, "media/primordium-vandal/fire.wav") != references.end());
    REQUIRE(av::audio::decodes(*fire_path));
    const auto timelines = av::read_json(*timelines_path);
    REQUIRE(timelines.contains("inspect"));
    REQUIRE(timelines.at("inspect").is_array());
    REQUIRE_FALSE(timelines.at("inspect").empty());
    for (const auto& row : timelines.at("inspect")) {
        for (const auto& file : row.at("files")) {
            const auto path = "aim-audio/primordium-vandal/" + file.get<std::string>();
            CHECK(std::ranges::find(references, path) != references.end());
            const auto clip = probe.resolve(path);
            REQUIRE(clip);
            CHECK(av::audio::decodes(*clip));
        }
    }

    const auto render_peak = [](Mixer& mixer, std::size_t ms) {
        float result = 0;
        std::vector<float> chunk(Mixer::sample_rate * Mixer::channels / 100);
        for (std::size_t t = 0; t < ms; t += 10) {
            REQUIRE(mixer.render(chunk));
            for (const float sample : chunk) result = (std::max)(result, std::abs(sample));
        }
        return result;
    };

    WeaponDefinition vandal_def;
    vandal_def.id = "vandal";
    const bool imported = probe.resolve("media/primordium-vandal/fire1.wav").has_value();
    const bool imported_inspect = probe.resolve("media/primordium-vandal/inspect.wav").has_value();
    for (const std::string variant : {"primordium-vandal", "primordium-vandal-standard",
                                      "primordium-vandal-cobalt"}) {
        // An import covers the variants of its family. The bare upstream id keeps the built-in fire.
        const bool own = imported && variant != "primordium-vandal";
        const auto fire_ok = [&](const std::string& path) {
            return own ? path.starts_with("media/primordium-vandal/fire") && path != "media/primordium-vandal/fire.wav"
                       : path == "media/primordium-vandal/fire.wav";
        };
        const std::string inspect_clip = imported_inspect
            ? "media/primordium-vandal/inspect.wav" : "aim-audio/primordium-vandal/";
        CAPTURE(variant);
        Bank bank(test::root);
        Mixer mixer(false);
        REQUIRE(bank.play(mixer, Cue::fire, "vandal", variant));
        CHECK(fire_ok(bank.last_clip().path));
        CHECK(render_peak(mixer, 100) > 0.f);
        mixer.stop();

        REQUIRE(bank.play(mixer, Cue::inspect, "vandal", variant));
        CHECK(bank.last_clip().path.starts_with(inspect_clip));
        CHECK(render_peak(mixer, 2000) > 0.f);

        aimval::DrillAudio drill_audio(test::root, false);
        drill_audio.preload("vandal", variant);
        drill_audio.gun_inspect("vandal");
        CHECK(drill_audio.played[static_cast<unsigned>(Cue::inspect)] == 1);
        CHECK(render_peak(drill_audio.mixer, 2000) > 0.f);

        av::sim::PlayerState player{};
        player.grounded = true;
        av::sim::MovementPose pose{};
        av::sim::WeaponState gun{};
        drill_audio.step(player, pose, vandal_def, gun, 1, 0, false, false, true);
        CHECK(drill_audio.played[static_cast<unsigned>(Cue::fire)] == 1);
        CHECK(fire_ok(drill_audio.bank().last_clip().path));
        CHECK(render_peak(drill_audio.mixer, 100) > 0.f);
    }
}

TEST_CASE("Audio bus limiter passes quiet mixes and keeps loud mixes under full scale")
{
    const auto path = test::root / "build/validation/limiter-tone.wav";
    fs::create_directories(path.parent_path());
    std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 2);
    for (std::size_t frame = 0; frame < tone.size() / Mixer::channels; ++frame) {
        const float value = .6f * std::sin(6.2831853f * 440.f * float(frame) / Mixer::sample_rate);
        tone[frame * 2] = tone[frame * 2 + 1] = value;
    }
    REQUIRE(av::audio::write_wave(path, tone));
    const auto peak = [&](int voices, float gain) {
        Mixer mixer;
        for (int i = 0; i < voices; ++i) REQUIRE(mixer.play(path, gain));
        std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(mixer.render(samples));
        float result = 0;
        for (const float sample : samples) result = (std::max)(result, std::abs(sample));
        return result;
    };
    // One voice at .6 sits under the knee and passes unchanged.
    CHECK(peak(1, 1.f) == doctest::Approx(.6f).epsilon(.001));
    // Four voices sum to 2.4. The bus bends toward full scale and never reaches it.
    const float loud = peak(4, 1.f);
    CHECK(loud > .9f);
    CHECK(loud < 1.f);
    fs::remove(path);
}

TEST_CASE("Always-on HRTF spatializes world sounds with ITD, ILD, front/back and elevation while preserving 1P and UI")
{
    const auto path = test::root / "build/validation/hrtf-test.wav";
    fs::create_directories(path.parent_path());
    // Broadband impulse + 6 kHz tone so both ITD and high-frequency pinna cues are measurable.
    std::vector<float> signal(Mixer::sample_rate * Mixer::channels / 2, 0.f);
    for (std::size_t frame = 0; frame < signal.size() / Mixer::channels; ++frame) {
        const float env = frame == 128 ? 0.5f : 0.f;
        const float hf = 0.2f * std::sin(6.2831853f * 6000.f * float(frame) / Mixer::sample_rate);
        const float lf = 0.2f * std::sin(6.2831853f * 400.f * float(frame) / Mixer::sample_rate);
        signal[frame * 2] = signal[frame * 2 + 1] = env + hf + lf;
    }
    REQUIRE(av::audio::write_wave(path, signal));

    const auto render_pos = [&](glm::vec3 pos,
                                std::optional<av::audio::VoiceGroup> group = {}) {
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        if (group) {
            REQUIRE(mixer.play(path, 1, 1, std::nullopt, *group));
        } else {
            REQUIRE(mixer.play(path, 1, 1, pos, av::audio::VoiceGroup::general));
        }
        std::vector<float> out(Mixer::sample_rate * Mixer::channels / 4);
        REQUIRE(mixer.render(out));
        return out;
    };
    const auto stats = [](const std::vector<float>& out) {
        double e_l = 0, e_r = 0, hf = 0;
        std::size_t peak_l = 0, peak_r = 0;
        float max_l = 0, max_r = 0;
        for (std::size_t i = 0; i < out.size() / 2; ++i) {
            const float l = out[i * 2];
            const float r = out[i * 2 + 1];
            e_l += std::abs(l);
            e_r += std::abs(r);
            if (std::abs(l) > max_l) { max_l = std::abs(l); peak_l = i; }
            if (std::abs(r) > max_r) { max_r = std::abs(r); peak_r = i; }
            if (i > 0) {
                hf += std::abs(l - out[(i - 1) * 2]) + std::abs(r - out[(i - 1) * 2 + 1]);
            }
        }
        struct S { double e_l, e_r, hf; std::size_t peak_l, peak_r; };
        return S{e_l, e_r, hf, peak_l, peak_r};
    };

    const auto unpositioned = stats(render_pos({}, av::audio::VoiceGroup::general));

    // Right source has right ear louder and arriving earlier (ITD + ILD).
    const auto right = stats(render_pos({6, 0, 0}));
    CHECK(right.e_r > right.e_l);
    CHECK(right.peak_r < right.peak_l);
    const auto attack = render_pos({6, 0, 0});
    const auto onset = [&](std::size_t ear) {
        while (ear < attack.size() && std::abs(attack[ear]) < .001f) ear += 2;
        return ear / 2;
    };
    REQUIRE(onset(0) < attack.size() / 2);
    CHECK(onset(0) >= onset(1) + 30);

    // Left source has left ear louder and arriving earlier.
    const auto left = stats(render_pos({-6, 0, 0}));
    CHECK(left.e_l > left.e_r);
    CHECK(left.peak_l < left.peak_r);

    // Front is brighter (more HF) than behind; above is brighter than below.
    const auto front = stats(render_pos({0, 0, -6}));
    const auto back = stats(render_pos({0, 0, 6}));
    CHECK(front.hf > back.hf);
    const auto above = stats(render_pos({0, 6, -1}));
    const auto below = stats(render_pos({0, -6, -1}));
    CHECK(above.hf > below.hf);

    // Always-on HRTF keeps front sources at full level and rear sources open (not muffled).
    CHECK(front.e_l + front.e_r >= (unpositioned.e_l + unpositioned.e_r) * .95);
    CHECK(front.hf >= unpositioned.hf * .95);
    CHECK(back.hf > unpositioned.hf * .72);

    // 1P and UI voices bypass the HRTF and stay centered in both ears.
    const auto local = stats(render_pos({}, av::audio::VoiceGroup::local_player));
    CHECK(local.e_l == doctest::Approx(local.e_r));
    const auto ui = stats(render_pos({}, av::audio::VoiceGroup::feedback));
    CHECK(ui.e_l == doctest::Approx(ui.e_r));
    CHECK(local.hf / local.e_l == doctest::Approx(ui.hf / ui.e_l).epsilon(.001));

    // Mirroring a moving source should swap ears, including after reusing the voice.
    Mixer moving;
    const auto sweep = [&](float side) {
        using av::audio::VoiceGroup;
        moving.stop();
        REQUIRE(moving.play(path, 1, 1, glm::vec3{side, 0, -2}));
        std::vector<float> result;
        for (float x : {side, 0.f, -side, -side}) {
            moving.move(VoiceGroup::general, {x, 1, -2}, 1);
            std::array<float, 257 * Mixer::channels> block;
            REQUIRE(moving.render(block));
            result.insert(result.end(), block.begin(), block.end());
        }
        return result;
    };
    const auto forward = sweep(1);
    const auto mirrored = sweep(-1);
    REQUIRE(stats(forward).e_l > 0);
    for (std::size_t i = 0; i < forward.size(); ++i) {
        REQUIRE(forward[i] == mirrored[i ^ 1]);
    }
    fs::remove(path);
}

TEST_CASE("Enemy gunfire at ten meters matches local fire power and keeps its highs")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    const auto render = [&](bool enemy, std::vector<float>& out) {
        out.assign(Mixer::sample_rate * Mixer::channels / 2, 0.f);
        av::audio::Bank bank(test::root);
        Mixer mixer;
        mixer.listener({}, {0, 0, -1});
        if (enemy) {
            const glm::vec3 source{10, 0, 0};
            const auto mix = bank.spatial_mix(Cue::enemy, {}, source, false, "vandal");
            REQUIRE(bank.play(mixer, Cue::enemy, "vandal", {}, 1, source, mix));
        } else {
            REQUIRE(bank.play(mixer, Cue::fire, "vandal", "default"));
        }
        REQUIRE(mixer.render(out));
    };
    const auto energy = [](const std::vector<float>& out, bool high) {
        double sum = 0;
        float previous = 0;
        for (float sample : out) {
            const float value = high ? sample - previous : sample;
            previous = sample;
            sum += double(value) * double(value);
        }
        return sum;
    };
    std::vector<float> local;
    std::vector<float> enemy;
    render(false, local);
    render(true, enemy);
    const auto local_energy = energy(local, false);
    const auto enemy_energy = energy(enemy, false);
    const auto local_high = energy(local, true);
    const auto enemy_high = energy(enemy, true);
    REQUIRE(local_energy > 0);
    REQUIRE(local_high > 0);
    // At 10 m enemy fire carries about the same total power as 1P fire and most of its highs.
    CHECK(enemy_energy > local_energy * .8);
    CHECK(enemy_energy < local_energy * 1.3);
    CHECK(enemy_high > local_high * .65);
}

TEST_CASE("Local weapon ADS uses skin then weapon clips then the click")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-ads-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto media = root / "assets-local/media";
    fs::create_directories(media / "default-vandal");
    fs::create_directories(media / "custom");
    fs::create_directories(root / "data/skins");
    std::ofstream(root / "data/skins/registry.json")
        << R"({"skins":[{"weapon":"vandal","family":"test","media":"custom"},
            {"weapon":"vandal","family":"other","media":"custom","audio":{"actions":{
                "ads_out":{"clips":["lower.wav"],"gain":0.7}}}}]})";
    std::ofstream(media / "custom/actions.json") << R"({"actions":{"ads_in":1,"ads_out":1}})";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .25f);
    for (const auto file : {"default-vandal/ads_in.wav", "default-vandal/ads_out.wav",
                            "custom/ads_in.wav", "custom/lower.wav"})
        REQUIRE(av::audio::write_wave(media / file, tone));
    {
        AssetsOverride assets(root / "assets-local");
        av::audio::Bank bank(root);
        Mixer mixer;
        bank.preload(mixer, "vandal", "test-blue");
        fs::remove(media / "custom/ads_in.wav");
        fs::remove(media / "default-vandal/ads_out.wav");
        const auto check = [&](Cue cue, std::string_view skin, std::string_view path) {
            mixer.stop();
            REQUIRE(bank.play(mixer, cue, "vandal", skin));
            CHECK(bank.last_clip().path == path);
            CHECK(bank.last_clip().pitch == 1.f);
            std::vector<float> samples(Mixer::sample_rate * Mixer::channels / 15);
            REQUIRE(mixer.render(samples));
            CHECK(samples.back() > .001f); // The generated click has already ended.
            mixer.stop(av::audio::VoiceGroup::local_player);
            REQUIRE(mixer.render(samples));
            CHECK(samples.front() == 0.f);
        };
        check(Cue::ads_in, "", "media/default-vandal/ads_in.wav");
        check(Cue::ads_in, "test-blue", "media/custom/ads_in.wav");
        check(Cue::ads_out, "test-blue", "media/default-vandal/ads_out.wav");
        check(Cue::ads_out, "other-blue", "media/custom/lower.wav");
        CHECK(bank.last_clip().gain == .7f);
        CHECK_FALSE(bank.play(mixer, Cue::ads_in, "vandal", "test-blue", 1, glm::vec3{}));
        REQUIRE(bank.play(mixer, Cue::ads_out, "phantom"));
        CHECK(bank.last_clip().path == "ads_out");
        CHECK(bank.last_clip().pitch == .8f);
        CHECK_FALSE(bank.zoom_transition(1, true));
        CHECK_FALSE(bank.zoom_transition(0, true));
        CHECK_FALSE(bank.zoom_transition(0, false));
    }
    fs::remove_all(root);
}

TEST_CASE("Audio import preserves source-addressed stock and scoped ADS paths")
{
    using av::audio::Cue;
    using av::import::valid_audio_reference;
    CHECK(valid_audio_reference("stock-s0/manifest.json"));
    CHECK(valid_audio_reference("stock-s0/clips/" + std::string(64, 'b') + ".wav"));
    CHECK(valid_audio_reference("media/default-outlaw/ads_in.wav"));
    CHECK(valid_audio_reference("aim-audio/example/equip.wav"));
    CHECK_FALSE(valid_audio_reference("stock-s0/alternate.json"));
    CHECK_FALSE(valid_audio_reference("stock-s0/clips/sub/" + std::string(64, 'b') + ".wav"));
    CHECK_FALSE(valid_audio_reference("stock-s0/clips/" + std::string(63, 'b') + ".wav"));
    CHECK_FALSE(valid_audio_reference("stock-s0/clips/" + std::string(64, 'B') + ".wav"));
    CHECK_FALSE(valid_audio_reference("stock-s0/../elsewhere.wav"));
    CHECK_FALSE(valid_audio_reference("/stock-s0/manifest.json"));
    CHECK_FALSE(valid_audio_reference("media/../stock-s0/manifest.json"));

    const auto root = fs::temp_directory_path() / ("aimval-ads-package-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto source = root / "source", installed = root / "installed";
    const auto assets = source / "assets-local";
    const auto staged = installed / "audio";
    const std::array clips{"media/scope-fixture/ads_in.wav", "media/scope-fixture/out.wav",
        "media/default-outlaw/ads_in.wav", "media/default-marshal/ads_out.wav",
        "media/rogue-operator/ads_in.wav"};
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    for (const auto* file : clips) {
        fs::create_directories((assets / file).parent_path());
        REQUIRE(av::audio::write_wave(assets / file, tone));
    }
    std::ofstream(assets / "media/scope-fixture/actions.json") << R"({"actions":{"ads_in":1}})";
    fs::create_directories(source / "data/skins");
    std::ofstream(source / "data/skins/registry.json") << R"({"skins":[
        {"weapon":"operator","family":"scope-fixture","media":"scope-fixture","audio":{
            "actions":{"ads_out":{"clips":["out.wav"],"gain":0.7}}}}]})";
    fs::create_directories(installed / "data/skins");
    REQUIRE(fs::copy_file(source / "data/skins/registry.json",
                          installed / "data/skins/registry.json"));

    {
        AssetsOverride override(assets);
        av::audio::Bank bank(source);
        const auto refs = bank.references();
        for (const auto* file : clips) CHECK(std::ranges::find(refs, file) != refs.end());
        CHECK(std::ranges::find(refs, "media/scope-fixture/actions.json") != refs.end());
        for (const auto& relative : refs) {
            if (const auto path = bank.resolve(relative)) {
                REQUIRE(valid_audio_reference(relative));
                fs::create_directories((staged / relative).parent_path());
                REQUIRE(fs::copy_file(*path, staged / relative));
            }
        }
    }
    {
        AssetsOverride override(staged);
        av::audio::Bank bank(installed);
        Mixer mixer(false);
        REQUIRE(bank.play(mixer, Cue::ads_in, "operator", "scope-fixture-blue"));
        CHECK(bank.last_clip().path == clips[0]);
        std::array<float, 512> pcm{};
        REQUIRE(mixer.render(pcm));
        CHECK(std::ranges::any_of(pcm, [](float sample) { return std::abs(sample) > .001f; }));
        REQUIRE(bank.play(mixer, Cue::ads_out, "operator", "scope-fixture-blue"));
        CHECK(bank.last_clip().path == clips[1]);
        CHECK(bank.last_clip().gain == .7f);
        REQUIRE(bank.play(mixer, Cue::ads_in, "outlaw"));
        CHECK(bank.last_clip().path == clips[2]);
        REQUIRE(bank.play(mixer, Cue::ads_out, "marshal"));
        CHECK(bank.last_clip().path == clips[3]);
        REQUIRE(bank.play(mixer, Cue::ads_in, "operator", "rogue-operator"));
        CHECK(bank.last_clip().path == clips[4]);
    }
    fs::remove_all(root);
}

TEST_CASE("Reflex ADS routes stock and skin attachments through the cosmetic threshold")
{
    using av::audio::Cue;
    const auto root = fs::temp_directory_path() / ("aimval-reflex-ads-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto media = root / "assets-local/media/ads";
    fs::create_directories(media);
    fs::create_directories(root / "data/audio");
    fs::create_directories(root / "data/skins");
    const auto path = root / "data/audio/ads.json";
    REQUIRE(fs::copy_file(test::root / "data/audio/ads.json", path));
    auto manifest = av::read_json(path);
    std::ofstream(root / "data/skins/registry.json") << R"({"skins":[
        {"weapon":"vandal","family":"custom","variants":[
            {"id":"custom-blue","adsAttachment":"Attachment_Base_Reflex_RedDot"}]}]})";
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels / 10, .1f);
    std::vector<std::string> clips;
    for (const auto& profile : manifest.at("profiles")) {
        for (const auto field : {"in", "out"}) {
            const auto filename = profile.value(field, std::string{});
            if (filename.empty()) continue;
            REQUIRE(av::audio::write_wave(media / filename, tone));
            clips.push_back("media/ads/" + filename);
        }
    }
    {
        AssetsOverride assets(root / "assets-local");
        struct Selection {
            const char* weapon;
            const char* skin;
            const char* profile;
        };
        for (const auto [weapon, skin, profile] : {
                 Selection{"vandal", "default-vandal", "red-dot"},
                 Selection{"vandal", "unmapped-vandal-blue", "red-dot"},
                 Selection{"vandal", "glitchpop-vandal-blue", "cyberpunk"},
                 Selection{"vandal", "kuronami-vandal-white", "red-dot"},
                 Selection{"vandal", "prime-vandal-orange", "red-dot"},
                 Selection{"vandal", "vct-2025-vandal", "red-dot"},
                 Selection{"phantom", "mystbloom-phantom-blue", "red-dot-early"},
                 Selection{"phantom", "rgx-11z-pro-phantom-standard", "red-dot-early"},
                 Selection{"vandal", "custom-blue", "red-dot"},
                 Selection{"phantom", "helix-phantom-purple", ""}}) {
            CAPTURE(skin);
            aimval::DrillAudio audio(root, false, skin);
            WeaponDefinition def;
            def.id = weapon;
            WeaponState gun;
            const auto tick = [&] { audio.step({}, {}, def, gun, 0); };
            tick();
            gun.zoomLevel = 1;
            gun.zoomAmount = .20;
            tick();
            CHECK(audio.requested[unsigned(Cue::ads_in)] == 0);
            gun.zoomLevel = 0;
            tick();
            CHECK(audio.requested[unsigned(Cue::ads_out)] == 0);
            gun.zoomLevel = 1;
            gun.zoomAmount = .25;
            tick();
            tick();
            const bool audible = *profile != '\0';
            CHECK(audio.played[unsigned(Cue::ads_in)] == unsigned(audible));
            if (audible)
                CHECK(audio.bank().last_clip().path == std::string("media/ads/") + profile + "-in.wav");
            gun.zoomLevel = 0;
            tick();
            CHECK(audio.played[unsigned(Cue::ads_out)] == unsigned(audible));
            if (audible)
                CHECK(audio.bank().last_clip().path == std::string("media/ads/") + profile + "-out.wav");
        }
        av::audio::Bank bank(root);
        const auto references = bank.references();
        for (const auto& clip : clips) {
            CAPTURE(clip);
            CHECK(std::ranges::find(references, clip) != references.end());
        }
        Mixer mixer;
        CHECK(bank.zoom_transition(1, false, "operator", "rogue-operator", .1) == Cue::ads_in);
        REQUIRE(bank.play(mixer, Cue::ads_in, "operator", "rogue-operator"));
        CHECK(bank.last_clip().path == "ads_in");

        REQUIRE(av::audio::write_wave(media / "fallback-out.wav", tone));
        manifest["fallback"] = {{"in", ""}, {"out", "fallback-out.wav"}};
        std::ofstream(path) << manifest.dump();
        av::audio::Bank configured(root);
        const auto configured_references = configured.references();
        CHECK(std::ranges::find(configured_references, "media/ads/fallback-out.wav") != configured_references.end());
        CHECK_FALSE(configured.play(mixer, Cue::ads_in, "operator", "rogue-operator"));
        REQUIRE(configured.play(mixer, Cue::ads_out, "operator", "rogue-operator"));
        CHECK(configured.last_clip().path == "media/ads/fallback-out.wav");
    }
    fs::remove_all(root);
}

TEST_CASE("Local ADS run requests footsteps while aimed walk and crouch stay silent")
{
    using av::audio::Cue;
    aimval::DrillAudio audio(test::root, false);
    WeaponDefinition def;
    def.id = "vandal";
    def.runSpeed = 5.4;
    def.zoomMoveRatio = .76;
    WeaponState gun;
    gun.zoomLevel = 1;
    PlayerState player;
    for (double gait : {1.0, .6, .35}) {
        const auto before = audio.requested[unsigned(Cue::step)];
        player.velocity.x = def.runSpeed * def.zoomMoveRatio * gait;
        player.crouchAmount = gait == .35 ? 1 : 0;
        for (int i = 0; i < 80; ++i) audio.step(player, {}, def, gun, 0);
        CHECK((audio.requested[unsigned(Cue::step)] > before) == (gait == 1));
    }
}

TEST_CASE("Local weapon clicks follow zoom edges and the remaining magazine")
{
    using av::audio::Cue;
    aimval::DrillAudio audio(test::root, false);
    WeaponDefinition def{};
    def.id = "vandal";
    def.runSpeed = 5.4;
    def.magazineSize = 24;
    WeaponState gun{};
    gun.magazine = 7;
    const auto tick = [&](unsigned shots) { audio.step({}, {}, def, gun, shots); };
    tick(0);
    audio.mixer.stop();
    gun.zoomLevel = 1;
    tick(0);
    tick(0);
    CHECK(audio.played[unsigned(Cue::ads_in)] == 1);
    std::vector<float> out(Mixer::sample_rate * Mixer::channels / 2);
    REQUIRE(audio.mixer.render(out));
    CHECK(*std::max_element(out.begin(), out.end()) > .001f);
    gun.zoomLevel = 0;
    tick(0);
    tick(1);
    CHECK(audio.played[unsigned(Cue::ads_out)] == 1);
    CHECK(audio.requested[unsigned(Cue::low_ammo)] == 0);
    gun.magazine = 6;
    tick(2);
    tick(2);
    CHECK(audio.played[unsigned(Cue::low_ammo)] == 1);
    gun.magazine = 0;
    tick(3);
    CHECK(audio.played[unsigned(Cue::low_ammo)] == 2);
}

TEST_CASE("Reload debounces reconciliation jitter")
{
    aimval::DrillAudio audio(test::root, false);
    av::sim::PlayerState player{};
    player.grounded = true;
    av::sim::MovementPose pose{};
    av::sim::WeaponDefinition def{};
    def.id = "vandal";
    def.runSpeed = 5.4;
    def.reloadSeconds = 2.5;
    av::sim::WeaponState gun{};
    gun.tick = 100;
    gun.reloadEndTick = 419;
    audio.step(player, pose, def, gun, 0);
    const auto initial = audio.requested[static_cast<unsigned>(av::audio::Cue::reload)];
    CHECK(initial == 1);
    // Reconciliation shifts reloadEndTick by 1 tick: must not re-trigger reload.
    gun.tick = 101;
    gun.reloadEndTick = 420;
    audio.step(player, pose, def, gun, 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::reload)] == 1);
    // An action voice must survive a single missed tick, then stop on a real cancel.
    const auto path = test::root / "build/validation/reload-probe.wav";
    fs::create_directories(path.parent_path());
    const std::vector<float> tone(8192, .25f);
    REQUIRE(av::audio::write_wave(path, tone));
    audio.mixer.stop();
    // Keep the offline graph rendering silence after the action voice stops.
    REQUIRE(audio.mixer.play(path, 0, 1, {}, av::audio::VoiceGroup::ambience, 0, true));
    REQUIRE(audio.mixer.play(path, 1, 1, {}, av::audio::VoiceGroup::action));
    gun.tick = 102;
    gun.reloadEndTick = 0;
    audio.step(player, pose, def, gun, 0);
    gun.tick = 103;
    gun.reloadEndTick = 420;
    audio.step(player, pose, def, gun, 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::reload)] == 1);
    std::array<float, 1024> samples{};
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) > .1f);
    gun.reloadEndTick = 0;
    for (gun.tick = 104; gun.tick <= 105; ++gun.tick) audio.step(player, pose, def, gun, 0);
    REQUIRE(audio.mixer.render(samples));
    CHECK(*std::ranges::max_element(samples) == 0.f);
    gun.reloadEndTick = 425;
    audio.step(player, pose, def, gun, 0);
    CHECK(audio.requested[static_cast<unsigned>(av::audio::Cue::reload)] == 2);
}

TEST_CASE("Skin fire clips play at their VALORANT loudness")
{
    if (!have_upstream()) return;
    using av::audio::Cue;
    av::audio::Bank bank(test::root);
    // Every skin that ships fire clips needs a measured level; tour-de-force and bucky-alt are
    // ability and alt-fire sounds with no skin event, so they play at the reference level.
    CHECK(bank.unmeasured_fire_folders() ==
          std::vector<std::string>{"media/tour-de-force", "media/bucky-alt"});
    std::ifstream file(test::root / "data/audio/fire-levels.json");
    const auto levels = nlohmann::json::parse(file);
    const auto valorant = [&](std::string_view folder) {
        return levels.at("skins").at(std::string(folder)).at("valorantDb").get<float>();
    };
    const float reference = valorant(levels.at("reference").get<std::string>());
    Mixer mixer;
    for (const auto& [weapon, skin, folder] :
         {std::tuple{"sheriff", "singularity-sheriff", "media/singularity-sheriff"},
          std::tuple{"guardian", "prime-guardian", "media/prime-guardian"},
          std::tuple{"vandal", "champions-vandal", "media/champions-vandal"},
          std::tuple{"operator", "rogue-operator", "media/rogue-operator"},
          std::tuple{"phantom", "blastx-phantom", "media/blastx-phantom"},
          std::tuple{"vandal", "rgx-vandal-yellow", "media/rgx-vandal-yellow"},
          std::tuple{"vandal", "blackthorn-vandal-base", "media/blackthorn-vandal"}}) {
        const std::string name = skin;
        CAPTURE(name);
        if (!bank.play(mixer, Cue::fire, weapon, skin, 1)) continue;
        REQUIRE(bank.last_clip().path.starts_with(std::string(folder) + "/"));
        const auto path = bank.resolve(bank.last_clip().path);
        REQUIRE(path);
        const auto loudness = av::audio::measure_loudness(*path);
        REQUIRE(loudness);
        const float gain = bank.last_clip().gain / .8f;
        CHECK(loudness->peak * gain <= .891f + 1e-4f);
        // At the gun's level unless the -1 dBFS peak ceiling holds it lower.
        const float level = 20 * std::log10(loudness->window_rms * gain);
        const float target = -9.6f + valorant(folder) - reference;
        CHECK(level <= target + .1f);
        if (loudness->peak * gain < .89f) CHECK(level >= target - .1f);
    }
}

TEST_CASE("DrillAudio resets shot counter when a new DrillRound starts")
{
    DrillFile file;
    file.doc.rules.duration = 4;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "hold";
    file.doc.rules.scoring = "clicking";
    const test::DrillResources resources;
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    aimval::DrillAudio audio(test::root, false);
    const auto fire_index = static_cast<unsigned>(av::audio::Cue::fire);
    {
        DrillRound first(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                         world.collision, world.projectiles);
        DrillInput input;
        input.fire = true;
        for (unsigned t = 0; t < 50; ++t) {
            first.step(input);
            audio.step(first, false);
        }
        REQUIRE(audio.requested[fire_index] >= 2);
    }
    const auto prior_fires = audio.requested[fire_index];
    DrillRound second(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                      world.collision, world.projectiles);
    DrillInput input;
    input.fire = true;
    for (unsigned t = 0; t < 50; ++t) {
        second.step(input);
        audio.step(second, false);
    }
    CHECK(audio.requested[fire_index] > prior_fires);
}

TEST_CASE("Configured map door movement audio follows each door's stop policy")
{
    if (!fs::is_directory(test::upstream())) {
        std::cout << "Skipping configured door audio checks: upstream collision data unavailable\n";
        return;
    }
    const auto definitions = test::root / "data/map-doors.json";
    const auto maps = av::read_json(definitions).at("maps");
    REQUIRE_FALSE(maps.empty());
    const auto root = fs::temp_directory_path() / ("aimval-door-audio-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    fs::create_directories(assets / "media/map-doors");
    const std::vector<float> tone(Mixer::sample_rate * Mixer::channels, .25f);
    const std::string clip = "media/map-doors/fixture-movement.wav";
    REQUIRE(av::audio::write_wave(assets / clip, tone));
    {
        AssetsOverride override_assets(assets);
        aimval::DrillAudio audio(root, false);
        for (const auto& [map, definition] : maps.items()) {
            CAPTURE(map);
            REQUIRE_FALSE(definition.at("doors").empty());
            const auto loaded = MapDoors::load(definitions, map, test::map_path(map));
            CHECK(loaded.doors().size() == definition.at("doors").size());
            for (const auto& entry : definition.at("doors")) {
                const auto id = entry.at("id").get<std::string>();
                if (entry.contains("health") && !entry.contains("switches")) continue; // breakable walls never slide
                const auto label = map + "/" + id;
                SUBCASE(label.c_str()) {
                    const auto* configured = loaded.find(id);
                    REQUIRE_MESSAGE(configured, label);
                    auto door = *configured;
                    const bool open = door.initialOpen;
                    door.resetOnRound = true;
                    const auto fade = door.movementStopFadeMs;
                    const double duration = door.duration;
                    REQUIRE(duration > 0);
                    const auto phase = open ? DoorPhase::closing : DoorPhase::opening;
                    const auto index = static_cast<std::size_t>(phase);
                    REQUIRE_FALSE(door.sounds[index].empty());
                    door.center = {};
                    door.sounds = {};
                    door.sounds[index] = clip;
                    MapDoors doors;
                    doors.add(std::move(door));
                    audio.preload_map_doors(doors);
                    audio.map_doors(doors);
                    REQUIRE(doors.set_open(id, !open));
                    REQUIRE(doors.update(duration / 2));
                    audio.map_doors(doors);
                    std::array<float, 4096> samples{};
                    REQUIRE(audio.mixer.render(samples));
                    REQUIRE(std::ranges::any_of(samples, [](float value) { return std::abs(value) > .01f; }));

                    bool completed = false;
                    bool reset = false;
                    SUBCASE("motion completes") {
                        REQUIRE(doors.update(duration / 2));
                        completed = true;
                    }
                    SUBCASE("motion reverses") { REQUIRE(doors.set_open(id, open)); }
                    SUBCASE("round resets") {
                        REQUIRE(doors.reset_round());
                        reset = true;
                    }
                    SUBCASE("map unloads") { doors = {}; }

                    audio.map_doors(doors, reset);
                    REQUIRE(audio.mixer.render(samples));
                    const bool rings_out = completed && !fade;
                    if (rings_out || fade.value_or(0) > 0) {
                        const auto early = std::span(samples).first(512);
                        CHECK(std::ranges::any_of(early, [](float value) { return std::abs(value) > .01f; }));
                    }
                    if (!rings_out) {
                        const auto fade_frames = Mixer::sample_rate * fade.value_or(0) / 1000;
                        for (std::size_t rendered = samples.size() / Mixer::channels;
                             rendered < fade_frames; rendered += samples.size() / Mixer::channels) {
                            REQUIRE(audio.mixer.render(samples));
                        }
                        REQUIRE(audio.mixer.render(samples));
                        CHECK(std::ranges::all_of(samples, [](float value) { return std::abs(value) < .0001f; }));
                    }
                }
            }
        }
    }
    fs::remove_all(root);
}

TEST_CASE("Hush sounds follow view changes, own and enemy")
{
    aimval::DrillAudio audio(test::root, false);
    MovementPose listener;
    listener.eye = {0, 1.6, 0};
    audio.listen(listener);
    AbilityState state;
    state.enabled = true;
    state.agent = AgentId::hush;
    AbilityView view;
    PlayerState player;
    player.position = {4, 0, -6};
    player.grounded = true;
    std::uint64_t tick = 0;
    const auto step = [&] {
        ++tick;
        audio.neon_foley(state, view, player, tick);
        audio.remote_ability_step(2, state, view, {}, tick, player, false, false, 1);
    };
    const auto heard = [&](const std::string& cue, unsigned own, unsigned enemy) {
        CAPTURE(cue);
        CHECK(audio.ability_requested["media/hush/" + cue + "-1p"] == own);
        CHECK(audio.remote_ability_requested["media/hush/" + cue + "-3p"] == enemy);
    };

    step();
    view.hushFlowRing = 0;
    step();
    view.hushFlowRing = -1;
    view.hushFlowActive = true;
    player.grounded = false;
    step();
    view.hushEquipping = 1;
    using Die = AbilityState::HushDiePhase;
    auto& world = view.hushWorld;
    world.dice[0].phase = Die::held;
    world.dice[1].phase = Die::thrown;
    step();
    world.dice[0].phase = Die::directed;
    world.dice[1].phase = Die::windup;
    world.dice[1].bounces = 1;
    step();
    step();
    world.dice = {};
    world.bursts[0].tick = 100;
    world.orb.emplace();
    step();
    world.orb.reset();
    world.bursts[2].tick = 110;
    world.liftHitAt = 110;
    view.hushBlinded = view.hushConcussed = true;
    step();

    heard("abilc_dash_cast", 1, 1);
    heard("abilc_dash_anchor_explo", 1, 1);
    heard("abilc_dash_cast_launch", 1, 1);
    heard("abilc_dash_inair_loop_start", 1, 0);
    heard("abilq_flash_equip", 1, 0);
    heard("abilq_flash_cast_uh", 1, 0);
    heard("abilq_flash_redirect_hover", 1, 1);
    heard("abile_pull_cast", 1, 1);
    heard("abile_pull_bounce", 1, 1);
    heard("abile_pull_windup", 1, 1);
    heard("abilq_flash_explo", 1, 1);
    heard("abilx_levitate_cast", 1, 1);
    heard("abilx_levitate_explo", 1, 1);
    heard("abilx_levitate_explo_zone", 1, 1);
    heard("abilx_levitate_explo_b_hitconfirm", 1, 0);
    heard("abile_pull_slam", 1, 1);
    heard("blind_base", 1, 0);
}

TEST_CASE("Replicated kits play ability cues from view changes")
{
    aimval::DrillAudio audio(test::root, false);
    audio.replicated_kits = true;
    av::sim::AbilityState state;
    state.enabled = true;
    state.agent = av::sim::AgentId::jett;
    av::sim::AbilityView view;
    view.agent = state.agent;
    view.enabled = true;
    view.updraftCharges = 2;
    view.cloudburstCharges = 2;
    audio.ability_step(state, view, {}, 1, false, false, 0);
    CHECK(audio.ability_requested.empty());
    view.updraftCharges = 1;
    view.cloudburstCharges = 1;
    view.tailwindPrimed = true;
    audio.ability_step(state, view, {}, 2, false, false, 0);
    CHECK(audio.ability_requested["aim-audio/jett/updraft.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/smoke-throw.wav"] == 1);
    CHECK(audio.ability_requested["aim-audio/jett/prime.wav"] == 1);
    const std::array zones{aimval::DrillAudio::CloudZone{{1, 0, 0}, 3}};
    audio.cloud_zones(zones, 3);
    audio.cloud_zones(zones, 4);
    CHECK(audio.ability_requested["aim-audio/jett/smoke-loop.wav"] == 1);
}

TEST_CASE("Raze and Iso sounds follow view changes, own and enemy")
{
    using namespace av::sim;
    aimval::DrillAudio audio(test::root, false);
    AbilityState state;
    state.enabled = true;
    state.agent = AgentId::raze;
    AbilityView view;
    PlayerState player;
    std::uint64_t tick = 0;
    const auto step = [&] {
        ++tick;
        audio.neon_foley(state, view, player, tick);
        audio.remote_ability_step(2, state, view, {}, tick, player, false, false, 1);
    };
    const auto heard = [&](const std::string& cue, unsigned own, unsigned enemy) {
        CAPTURE(cue);
        CHECK(audio.ability_requested["media/" + cue + "-1p"] == own);
        CHECK(audio.remote_ability_requested["media/" + cue + "-3p"] == enemy);
    };

    step();
    view.razeSatchelActive = true;
    step();
    view.razeSatchelStuck = view.razeSatchelArmed = true;
    view.razeLauncher = true;
    step();
    view.razeSatchelActive = view.razeSatchelStuck = view.razeSatchelArmed = false;
    view.razeSatchelBoomTick = 3;
    view.razeSatchelBoomArmed = true;
    view.razeRocketActive = true;
    step();
    view.razeRocketActive = false;
    view.razeRocketBoomTick = 4;
    step();

    heard("raze/satchel_throw", 1, 1);
    heard("raze/satchel_attach", 1, 1);
    heard("raze/satchel_readybeep", 1, 1);
    heard("raze/satchel_charge_explo_lv2", 1, 1);
    heard("raze/satchel_explosionsmall_1st", 0, 0);
    heard("raze/rocket_firstequip_tp", 0, 1);
    heard("raze/rocketlauncher_fire", 1, 1);
    heard("raze/rocket_launcher_projectile_loop", 1, 1);
    heard("raze/rocket_launcher_explo", 1, 1);

    view = {};
    state.agent = AgentId::iso;
    step();
    view.isoFocused = view.isoShield = view.isoHandsBusy = true;
    view.isoFocusSeconds = 5;
    step();
    view.isoHandsBusy = false;
    view.isoFocusSeconds = 4;
    step();
    view.isoFocusSeconds = 6;
    step();
    view.isoShield = false;
    step();
    view.isoFocused = false;
    step();

    heard("iso/equip_revised", 1, 0);
    heard("iso/charge_os", 1, 1);
    heard("iso/orb_shield_form", 1, 1);
    heard("iso/ready", 1, 0);
    heard("iso/orb_aura", 1, 0);
    heard("iso/orb_shot_seq", 1, 0);
    heard("iso/orb_shield_refresh", 1, 1);
    heard("iso/shield_break", 1, 1);
    heard("iso/shield_timeout", 0, 0);
    heard("iso/end", 1, 0);
}

TEST_CASE("Hit confirmation and victim hit audio match Wwise levels and pitch ranges")
{
    using av::audio::Cue;
    if (!have_upstream()) {
        return;
    }
    av::audio::Bank bank(test::root);
    Mixer mixer;
    REQUIRE(bank.play(mixer, Cue::head, "vandal", {}, 1));
    CHECK(bank.last_clip().gain == doctest::Approx(0.0973f).epsilon(1e-4f));
    CHECK(bank.last_clip().pitch == doctest::Approx(1.f));

    for (int i = 0; i < 6; ++i) {
        REQUIRE(bank.play(mixer, Cue::body, "vandal", {}, 1));
        CHECK(bank.last_clip().gain == doctest::Approx(0.4876f).epsilon(1e-4f));
        CHECK(bank.last_clip().pitch >= std::pow(2.f, -100.f / 1200.f) - 1e-4f);
        CHECK(bank.last_clip().pitch <= std::pow(2.f, 100.f / 1200.f) + 1e-4f);
    }

    if (bank.resolve("media/hit-feedback/victim-head1.wav")) {
        REQUIRE(bank.play(mixer, Cue::victim_head, {}, {}, 1));
        CHECK(bank.last_clip().gain == doctest::Approx(0.0973f).epsilon(1e-4f));
        CHECK(bank.last_clip().pitch >= std::pow(2.f, -50.f / 1200.f) - 1e-4f);
        CHECK(bank.last_clip().pitch <= 1.0001f);

        REQUIRE(bank.play(mixer, Cue::victim_body, {}, {}, 1));
        CHECK(bank.last_clip().path.starts_with("media/hit-feedback/victim-body-b"));
        CHECK(bank.last_clip().gain == doctest::Approx(0.0867f).epsilon(1e-4f));
        CHECK(bank.last_clip().pitch == doctest::Approx(1.f));
    }
}

TEST_CASE("DrillAudio emits headshot confirm on lethal kill and victim hit audio when shot")
{
    using av::audio::Cue;
    const test::DrillResources resources;
    DrillFile file;
    file.doc.rules.duration = 6;
    file.doc.rules.weapon = "vandal";
    file.doc.rules.fireMode = "single";
    file.doc.rules.scoring = "clicking";
    SceneBlock floor;
    floor.id = "floor";
    floor.position = {0, -.5, 0};
    floor.size = {40, 1, 40};
    floor.collidable = true;
    file.doc.blocks.push_back(floor);
    SceneActor actor;
    actor.id = "bot";
    actor.health = 100;
    actor.body.weapon = "vandal";
    ShooterBehavior shooter;
    shooter.difficulty = "hard";
    shooter.reaction = {0, 0};
    shooter.aimErrorDeg = 0;
    shooter.maxRangeM = 60;
    actor.behaviors.push_back({BehaviorKind::shooter, shooter});
    file.doc.actors.push_back(actor);
    SceneSpawner spawn;
    spawn.id = "spawn";
    spawn.actorTemplateId = actor.id;
    spawn.kind = SpawnerKind::fixed;
    spawn.maxAlive = 1;
    spawn.position = {0, 0, -6};
    spawn.faceTarget = true;
    file.doc.spawners.push_back(spawn);
    const auto world = test::drill_world(file.doc, resources.movement.capsule().walkableNormal);
    DrillRound round(file, test::rules, resources.bodies, resources.movement, resources.weapons,
                     world.collision, world.projectiles, {.seed = 3});
    aimval::DrillAudio audio(test::root, false);

    // Wait for the bot to shoot us once, then one-tap it in the head.
    bool enemy_hit = false;
    bool fired = false;
    for (unsigned t = 0; t < 300 && !round.result().complete; ++t) {
        DrillInput input;
        if (enemy_hit && !fired) {
            input.fire = true;
            fired = true;
        }
        round.step(input);
        audio.step(round, false);
        for (const auto& shot : round.enemy_shots()) {
            if (shot.hit && shot.damage > 0) enemy_hit = true;
        }
    }
    REQUIRE(enemy_hit);
    REQUIRE(fired);
    CHECK(audio.requested[static_cast<unsigned>(Cue::victim_body)] +
          audio.requested[static_cast<unsigned>(Cue::victim_head)] >= 1);
    CHECK(audio.requested[static_cast<unsigned>(Cue::head)] == 1);
    CHECK(audio.requested[static_cast<unsigned>(Cue::kill)] == 1);
}

TEST_CASE("Bank::play_footstep is deterministic per actor, centered on 1P, and mutes uniformly")
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("aimval-footstep-contract-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "assets-local/media/fs");
    fs::create_directories(root / "assets-local/aim-audio/neon");
    fs::create_directories(root / "data/audio");
    AssetsOverride override_assets(root / "assets-local");

    const auto write_tone = [&](const fs::path& rel, float amplitude = .4f) {
        std::vector<float> pcm(Mixer::sample_rate / 10 * Mixer::channels);
        for (std::size_t i = 0; i < pcm.size(); i += 2) {
            const float v = amplitude * std::sin(2.f * 3.1415926f * 440.f * float(i / 2) / Mixer::sample_rate);
            pcm[i] = v;
            pcm[i + 1] = v;
        }
        REQUIRE(av::audio::write_wave(root / "assets-local" / rel, pcm));
    };

    for (int i = 1; i <= 4; ++i) {
        write_tone("media/fs/concrete-" + std::to_string(i) + ".wav");
    }
    write_tone("media/fs/land-1.wav");
    write_tone("media/fs/gear-1.wav", .25f);
    write_tone("aim-audio/neon/run-1.wav", .35f);
    std::ofstream(root / "assets-local/media/fs/bad.wav") << "truncated";

    REQUIRE(fs::copy_file(test::root / "data/audio/duel-cues.json", root / "data/audio/duel-cues.json"));
    REQUIRE(fs::copy_file(test::root / "data/audio/spatial-reference.json",
                          root / "data/audio/spatial-reference.json"));

    const nlohmann::json surf{
        {"surfaces", {
            {"Concrete", {
                {"run", {
                    {{"path", "media/fs/concrete-1.wav"}},
                    {{"path", "media/fs/concrete-2.wav"}},
                    {{"path", "media/fs/concrete-3.wav"}},
                    {{"path", "media/fs/concrete-4.wav"}}
                }},
                {"land", {{{"path", "media/fs/land-1.wav"}}}}
            }}
        }}
    };
    std::ofstream(root / "data/audio/footstep-surfaces.json") << surf.dump(2) << '\n';
    std::ofstream(root / "data/audio/jump-surfaces.json") <<
        R"({"surfaces":{"Concrete":[[{"path":"media/fs/concrete-1.wav"}]]}})";

    av::audio::Bank bank_a(root), bank_b(root);
    Mixer mixer;

    const auto agents = av::read_json(test::root / "data/audio/footstep-agents.json");
    const auto check_route = [&](std::string_view agent, av::StepSurface surface,
                                 av::AudioViewpoint view, av::StepGait gait) {
        mixer.stop();
        av::FootstepSelection selection;
        const bool playable = gait != av::StepGait::walk && gait != av::StepGait::crouch_walk;
        const glm::vec3 source{0, 3, -6};
        const av::FootstepRequest request{
            .agent_id = agent, .surface = surface, .gait = gait, .viewpoint = view,
            .position = source, .mix = {.listener = glm::vec3{}},
        };
        REQUIRE(bank_a.play_footstep(mixer, request, &selection) == playable);
        if (playable) {
            const auto relative = bank_a.spatial_mix(av::audio::Cue::step, {}, source, false);
            const float trim = view == av::AudioViewpoint::third_person_ally ? .316228f : .446684f;
            CHECK(selection.gain == doctest::Approx(trim * relative.gain));
            CHECK(selection.pitch == 1.f);
        }
    };
    const auto concrete = av::step_surface_from_name("Concrete");
    for (const auto view : {av::AudioViewpoint::third_person_enemy, av::AudioViewpoint::third_person_ally,
                            av::AudioViewpoint::third_person_bot}) {
        for (const auto gait : {av::StepGait::run, av::StepGait::jump, av::StepGait::land,
                                av::StepGait::walk, av::StepGait::crouch_walk}) {
            for (std::size_t surface = 0; surface < av::step_surface_names.size(); ++surface)
                check_route("bot", static_cast<av::StepSurface>(surface), view, gait);
            for (const auto& agent : agents.at("agents").items())
                check_route(agent.key(), concrete, view, gait);
        }
    }
    mixer.stop();

    std::vector<float> render_buf(Mixer::sample_rate / 10 * Mixer::channels);
    for (const auto view : {av::AudioViewpoint::local_1p, av::AudioViewpoint::spectator_1p}) {
        for (const auto gait : {av::StepGait::run, av::StepGait::jump, av::StepGait::land}) {
            CAPTURE(static_cast<unsigned>(view));
            CAPTURE(static_cast<unsigned>(gait));
            Mixer centered;
            av::FootstepSelection selection;
            REQUIRE(bank_a.play_footstep(centered, {
                .agent_id = "jett",
                .surface = av::step_surface_from_name("Concrete"),
                .gait = gait,
                .viewpoint = view,
                .actor_id = 101,
                .event_seq = 0,
            }, &selection));
            CHECK(selection.pitch == doctest::Approx(1.f));
            CHECK_FALSE(selection.spatial);
            if (gait == av::StepGait::jump) CHECK(selection.clip_path == "media/fs/concrete-1.wav");

            REQUIRE(centered.render(render_buf));
            double signal = 0, difference = 0;
            for (std::size_t i = 0; i < render_buf.size(); i += 2) {
                signal += std::abs(render_buf[i]);
                difference += std::abs(render_buf[i] - render_buf[i + 1]);
            }
            CHECK(signal > 0);
            CHECK(difference < signal * .01);
        }
    }

    // 2. Deterministic per-actor non-repeating selection + zero cross-actor interference.
    std::uint32_t prev_var = UINT32_MAX;
    for (std::uint64_t seq = 0; seq < 16; ++seq) {
        av::FootstepSelection s1, s2, other;
        REQUIRE(bank_a.play_footstep(mixer, {
            .agent_id = "jett", .surface = av::step_surface_from_name("Concrete"),
            .gait = av::StepGait::run, .viewpoint = av::AudioViewpoint::local_1p,
            .actor_id = 101, .event_seq = seq,
        }, &s1));
        CHECK(s1.variant_index != prev_var);
        CHECK(s1.pitch == doctest::Approx(1.f));
        prev_var = s1.variant_index;

        // Interleave actor 202 on bank_b before querying actor 101 again at the same seq.
        REQUIRE(bank_b.play_footstep(mixer, {
            .agent_id = "jett", .surface = av::step_surface_from_name("Concrete"),
            .gait = av::StepGait::run, .viewpoint = av::AudioViewpoint::local_1p,
            .actor_id = 202, .event_seq = seq + 5,
        }, &other));
        REQUIRE(bank_b.play_footstep(mixer, {
            .agent_id = "jett", .surface = av::step_surface_from_name("Concrete"),
            .gait = av::StepGait::run, .viewpoint = av::AudioViewpoint::local_1p,
            .actor_id = 101, .event_seq = seq,
        }, &s2));
        CHECK(s1.variant_index == s2.variant_index);
        CHECK(s1.clip_path == s2.clip_path);
    }

    Mixer muted;
    muted.modulation(1u, {});
    REQUIRE(bank_a.play_footstep(muted, {.surface = av::step_surface_from_name("Concrete")}));
    const auto neon_run = bank_a.resolve("aim-audio/neon/run-1.wav");
    REQUIRE(neon_run);
    REQUIRE(av::audio::play_cue(muted, av::audio::Cue::step, *neon_run, .5f, 1.f, {},
                               av::audio::VoiceGroup::general, 0, 0.f, false));
    std::fill(render_buf.begin(), render_buf.end(), 0.f);
    REQUIRE(muted.render(render_buf));
    const double muted_energy = std::accumulate(render_buf.begin(), render_buf.end(), 0.0,
        [](double sum, float s) { return sum + std::abs(s); });
    CHECK(muted_energy == 0.0);
    REQUIRE(muted.play(*neon_run, .5f));
    REQUIRE(muted.render(render_buf));
    CHECK(std::ranges::any_of(render_buf, [](float sample) { return std::abs(sample) > .001f; }));

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST_CASE("Authored footstep trees select all layers before playing an exact route")
{
    using av::AudioViewpoint;
    using av::StepGait;
    using av::FootstepState;
    const auto root = fs::temp_directory_path() / ("aimval-footstep-tree-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto assets = root / "assets-local";
    const auto media = assets / "media/footsteps/authored";
    fs::create_directories(media);
    fs::create_directories(root / "data/audio");
    fs::create_directories(assets / "data/audio");
    AssetsOverride override_assets(assets);
    const auto tone = [](float frequency) {
        std::vector<float> pcm(Mixer::sample_rate / 10 * Mixer::channels);
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            pcm[i] = .2f * std::sin(2.f * std::numbers::pi_v<float> * frequency * float(i / 2) / Mixer::sample_rate);
        }
        return pcm;
    };
    for (unsigned i = 1; i <= 4; ++i) {
        REQUIRE(av::audio::write_wave(media / (std::to_string(i) + ".wav"), tone(180.f * i)));
    }
    REQUIRE(av::audio::write_wave(assets / "media/fixture-step.wav", tone(440.f)));
    std::ofstream(media / "5.wav") << "corrupt WAV";
    REQUIRE(fs::copy_file(test::root / "data/audio/duel-cues.json", root / "data/audio/duel-cues.json"));
    REQUIRE(fs::copy_file(test::root / "data/audio/spatial-reference.json", root / "data/audio/spatial-reference.json"));
    std::ofstream(root / "data/audio/footstep-surfaces.json") <<
        R"({"surfaces":{"Concrete":{"run":[{"path":"media/fixture-step.wav"}],"land":[]}}})";

    const auto route = nlohmann::json::parse(R"({
        "agent":"jett", "viewpoint":"local_1p", "gait":"run", "surface":"Concrete", "state":"normal",
        "event_id":"123", "boot_profile":"fixture", "spatial":{"mode":"2d"},
        "tree":{"id":1,"kind":"layer","gain_db":-6,"pitch_cents":[25,25],"children":[
            {"id":2,"kind":"random","children":[
                {"weight":9,"node":{"id":3,"kind":"random","children":[
                    {"weight":6,"node":{"id":4,"kind":"media","media_id":"1","pitch_cents":[20,95]}},
                    {"weight":4,"node":{"id":5,"kind":"media","media_id":"2","pitch_cents":[20,95]}}
                ]}},
                {"weight":1,"node":{"id":6,"kind":"media","media_id":"3","pitch_cents":[20,95]}}
            ]},
            {"id":7,"kind":"media","media_id":"4","delay_ms":75,"gain_db":[-9,-4],
             "pitch_cents":[-60,-10],"low_pass_hz":1200}
        ]}
    })");
    auto world = route;
    world["viewpoint"] = "third_person_enemy";
    world["spatial"] = nlohmann::json::parse(R"({"mode":"3d","attenuation":{
        "id":10,"range_m":10,"volume":[[0,0,4],[10,-20,4]], "low_pass_hz":[[0,10000,4],[10,4000,4]]
    },"occlusion":{"gain_db":-5,"low_pass_hz":1800}})");
    auto scaled = world;
    scaled["agent"] = "fade";
    auto& scaled_attenuation = scaled["spatial"]["attenuation"];
    scaled_attenuation["volume"] = {{0, -.25, 0}, {10, -.75, 4}};
    scaled_attenuation["volume_scale"] = "linear_offset";
    auto corrupt = route;
    corrupt["agent"] = "neon";
    corrupt["tree"]["children"][1]["media_id"] = "5";
    auto missing = corrupt;
    missing["agent"] = "iso";
    missing["tree"]["children"][1]["media_id"] = "6";
    auto duplicate = route;
    duplicate["agent"] = "breach";
    auto unresolved = route;
    unresolved["agent"] = "brimstone";
    unresolved["state"] = "high_gear";
    auto repeat = route;
    repeat["agent"] = "yoru";
    repeat["tree"]["children"][0]["avoid_repeat"] = 2;
    auto walk = route;
    walk["gait"] = "walk";
    const auto history_route = [&](const char* agent, const char* mode, unsigned repeat_count, unsigned playlist) {
        auto row = route;
        row["agent"] = agent;
        row["tree"]["children"][0] = nlohmann::json{
            {"id", 2}, {"kind", "random"}, {"scope", "global"}, {"playlist_id", playlist},
            {"random_mode", mode}, {"avoid_repeat", repeat_count}, {"children", nlohmann::json::array()}};
        auto& choices = row["tree"]["children"][0]["children"];
        for (unsigned i = 1; i <= 3; ++i) {
            choices.push_back({{"weight", 5u - i}, {"source_id", 200u + i},
                {"node", {{"id", i + 2}, {"kind", "media"}, {"media_id", std::to_string(i)}}}});
        }
        return row;
    };
    const auto shuffle = history_route("sova", "shuffle", 1, 23);
    auto shuffle_world = shuffle;
    shuffle_world["viewpoint"] = "third_person_enemy";
    shuffle_world["spatial"] = world["spatial"];
    auto shuffle_corrupt = shuffle;
    shuffle_corrupt["agent"] = "harbor";
    shuffle_corrupt["tree"]["children"][1]["media_id"] = "5";
    const auto standard = history_route("sage", "standard", 2, 24);
    const nlohmann::json manifest{{"schema", 1u}, {"source_version", "VALORANT 13.09"},
        {"routes", {route, world, scaled, corrupt, missing, duplicate, duplicate, unresolved, repeat, walk,
                    shuffle, shuffle_world, shuffle_corrupt, standard}}};
    std::ofstream(assets / "data/audio/footstep-routes.json") << manifest.dump();

    av::audio::Bank bank(root);
    Mixer mixer;
    bank.preload_footsteps(mixer);
    av::FootstepRequest request{.agent_id = "Jett", .surface = av::step_surface_from_name("Concrete"),
        .actor_id = 17, .event_seq = 1, .position = glm::vec3{4, 0, 0}, .state = FootstepState::normal};
    av::FootstepSelection selection, replay;
    REQUIRE(bank.play_footstep(mixer, request, &selection));
    REQUIRE(selection.layers.size() == 2);
    CHECK_FALSE(selection.spatial);
    CHECK(selection.event_id == "123");
    CHECK(selection.layers[0].gain * .501187f == doctest::Approx(std::pow(10.f, -6.f / 20.f)));
    CHECK(selection.layers[1].delay_ms == 75);
    CHECK(selection.layers[1].low_pass_hz == 1200.f);
    CHECK(selection.layers[1].path.ends_with("/4.wav"));
    CHECK(mixer.voices_started() == 2);
    std::vector<float> samples(Mixer::sample_rate / 10 * Mixer::channels);
    REQUIRE(mixer.render(samples));
    CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .01f; }));
    for (std::size_t i = 0; i < samples.size(); i += 2) CHECK(samples[i] == samples[i + 1]);

    const auto first_media = media / "1.wav";
    const auto delayed_media = media / "4.wav";
    const std::array batch{
        av::audio::FootstepVoice{.path = &first_media},
        av::audio::FootstepVoice{.path = &delayed_media, .gain = .5f, .delay_ms = 75}};
    mixer.stop();
    REQUIRE(mixer.play_footstep_layers(av::audio::Cue::step, batch, {}));
    const auto delay_samples = 75 * Mixer::sample_rate / 1000 * Mixer::channels;
    const auto before_delay = std::span(samples).first(delay_samples);
    const auto after_delay = std::span(samples).subspan(delay_samples);
    REQUIRE(mixer.render(before_delay));
    REQUIRE(mixer.render(after_delay));
    CHECK(std::ranges::none_of(before_delay, [](float sample) { return sample != 0.f; }));
    CHECK(std::ranges::any_of(after_delay, [](float sample) { return std::abs(sample) > .01f; }));
    mixer.stop();
    // With one slot left the batch must preserve the old audible looping voice.
    for (int i = 0; i < 63; ++i) {
        REQUIRE(mixer.play(first_media, i == 0 ? .5f : 0.f, 1.f, {}, av::audio::VoiceGroup::general, 0, true));
    }
    const auto before_batch = mixer.voices_started();
    CHECK_FALSE(mixer.play_footstep_layers(av::audio::Cue::step, batch, {}));
    CHECK(mixer.voices_started() == before_batch);
    REQUIRE(mixer.render(samples));
    CHECK(std::ranges::any_of(samples, [](float sample) { return std::abs(sample) > .01f; }));
    mixer.stop();

    std::array<unsigned, 3> picked{};
    for (unsigned i = 0; i < 256; ++i) {
        request.event_seq = 100 + i;
        REQUIRE(bank.play_footstep(mixer, request, &selection));
        REQUIRE(selection.clip_path.size() >= 5);
        const auto pick = unsigned(selection.clip_path[selection.clip_path.size() - 5] - '1');
        REQUIRE(pick < picked.size());
        ++picked[pick];
        const auto first_cents = 1200.f * std::log2(selection.layers[0].pitch);
        const auto second_cents = 1200.f * std::log2(selection.layers[1].pitch);
        CHECK(first_cents >= 44.99f);
        CHECK(first_cents <= 120.01f);
        CHECK(second_cents >= -35.01f);
        CHECK(second_cents <= 15.01f);
        auto other = request;
        other.actor_id = 54;
        REQUIRE(bank.play_footstep(mixer, other));
        REQUIRE(bank.play_footstep(mixer, request, &replay));
        CHECK(replay.clip_path == selection.clip_path);
        REQUIRE(replay.layers.size() == 2);
        CHECK(replay.layers[1].pitch == selection.layers[1].pitch);
        CHECK(replay.layers[1].gain == selection.layers[1].gain);
        mixer.stop();
    }
    CHECK(picked[0] > picked[1]);
    CHECK(picked[1] > picked[2]);
    CHECK(picked[2] >= 10);
    CHECK(picked[2] <= 45);

    const auto expect_fallback = [&] {
        const auto before = mixer.voices_started();
        REQUIRE(bank.play_footstep(mixer, request, &selection));
        CHECK(mixer.voices_started() == before + 1);
        CHECK(selection.boot_profile == "generic_fallback");
        CHECK(selection.event_id.empty());
        CHECK(selection.layers.empty());
    };
    for (const auto agent : {"neon", "iso", "breach", "brimstone", "yoru", "unknown"}) {
        CAPTURE(agent);
        request.agent_id = agent;
        expect_fallback();
    }
    request.agent_id = "jett";
    request.state = FootstepState::unknown;
    expect_fallback();
    request.state = FootstepState::normal;
    request.surface = av::unknown_step_surface;
    expect_fallback();
    request.surface = av::step_surface_from_name("Concrete");
    request.viewpoint = AudioViewpoint::spectator_1p;
    expect_fallback();
    CHECK_FALSE(selection.spatial);
    request.gait = StepGait::walk;
    CHECK_FALSE(bank.play_footstep(mixer, request));
    request.viewpoint = AudioViewpoint::local_1p;
    REQUIRE(bank.play_footstep(mixer, request, &selection));
    CHECK(selection.event_id == "123");
    request.gait = StepGait::crouch_walk;
    CHECK_FALSE(bank.play_footstep(mixer, request));

    request.gait = StepGait::run;
    request.position = glm::vec3{5, 0, 0};
    request.mix.listener = glm::vec3{};
    request.mix.occluded = true;
    request.occlusion_known = true;
    request.viewpoint = AudioViewpoint::third_person_ally;
    expect_fallback();
    request.viewpoint = AudioViewpoint::third_person_bot;
    expect_fallback();
    request.viewpoint = AudioViewpoint::third_person_enemy;
    mixer.stop();
    REQUIRE(bank.play_footstep(mixer, request, &selection));
    REQUIRE(selection.layers.size() == 2);
    CHECK(selection.spatial);
    CHECK(selection.gain == doctest::Approx(std::pow(10.f, -21.f / 20.f)));
    CHECK(selection.layers[0].low_pass_hz == 1800.f);
    CHECK(selection.layers[1].low_pass_hz == 1200.f);
    REQUIRE(mixer.render(samples));
    std::array<float, 2> energy{};
    for (std::size_t i = 0; i < samples.size(); ++i) energy[i % 2] += std::abs(samples[i]);
    CHECK(energy[1] > energy[0]);
    auto scaled_request = request;
    scaled_request.agent_id = "fade";
    scaled_request.mix.occluded = false;
    mixer.stop();
    REQUIRE(bank.play_footstep(mixer, scaled_request, &selection));
    CHECK(selection.gain == doctest::Approx(.3125f * std::pow(10.f, -6.f / 20.f)));
    const auto filter_energy = [&](const fs::path& path, av::audio::FootstepFilters filters,
                                   std::optional<glm::vec3> position) {
        mixer.stop();
        const av::audio::FootstepVoice layer{&path, .4f, 1.f, 0.f, 0, filters};
        REQUIRE(mixer.play_footstep_layers(av::audio::Cue::step, std::span{&layer, 1}, position));
        std::array<float, 4096> rendered{};
        REQUIRE(mixer.render(rendered));
        return std::accumulate(rendered.begin() + 2048, rendered.end(), 0.f,
                               [](float sum, float sample) { return sum + sample * sample; });
    };
    for (const auto position : {std::optional<glm::vec3>{}, std::optional{glm::vec3{3, 0, 0}}}) {
        const auto low = media / "1.wav";
        const auto high = media / "4.wav";
        const auto low_energy = filter_energy(low, {}, position);
        const auto high_energy = filter_energy(high, {}, position);
        CHECK(low_energy > .001f);
        CHECK(high_energy > .001f);
        CHECK(filter_energy(low, {.high_pass_hz = 1200.f}, position) < low_energy * .03f);
        CHECK(filter_energy(high, {.output_low_pass_hz = 120.f}, position) < high_energy * .03f);
        CHECK(filter_energy(low, {.output_high_pass_hz = 1200.f}, position) < low_energy * .03f);
    }
    request.position = glm::vec3{11, 0, 0};
    CHECK_FALSE(bank.play_footstep(mixer, request));
    request.occlusion_known = false;
    expect_fallback();

    // Read the same global Shuffle across actors and views, with failed batches interleaved.
    const auto history_sequence = [&](bool inject_failure) {
        av::audio::Bank history_bank(root);
        Mixer history_mixer;
        history_bank.preload_footsteps(history_mixer);
        auto step = request;
        step.position = glm::vec3{5, 0, 0};
        step.mix.occluded = false;
        step.occlusion_known = true;
        std::vector<std::string> sequence;
        for (unsigned i = 0; i < 18; ++i) {
            if (inject_failure) {
                step.agent_id = "harbor";
                step.viewpoint = AudioViewpoint::local_1p;
                step.event_seq = 500 + i;
                REQUIRE(history_bank.play_footstep(history_mixer, step, &selection));
                REQUIRE(selection.event_id.empty());
            }
            step.agent_id = "sova";
            step.actor_id = i % 2 + 1;
            step.viewpoint = i % 2 ? AudioViewpoint::local_1p : AudioViewpoint::third_person_enemy;
            step.event_seq = i;
            REQUIRE(history_bank.play_footstep(history_mixer, step, &selection));
            REQUIRE(selection.layers.size() == 2);
            sequence.push_back(selection.clip_path);
        }
        return sequence;
    };
    const auto shuffle_picks = history_sequence(false);
    CHECK(history_sequence(true) == shuffle_picks);
    for (std::size_t i = 0; i < shuffle_picks.size(); ++i) {
        if (i % 3 == 0) {
            CHECK(shuffle_picks[i] != shuffle_picks[i + 1]);
            CHECK(shuffle_picks[i] != shuffle_picks[i + 2]);
            CHECK(shuffle_picks[i + 1] != shuffle_picks[i + 2]);
        }
        if (i) CHECK(shuffle_picks[i] != shuffle_picks[i - 1]);
    }
    request.agent_id = "sage";
    request.viewpoint = AudioViewpoint::local_1p;
    std::array<std::string, 2> recent;
    for (unsigned i = 0; i < 18; ++i) {
        request.event_seq = i;
        REQUIRE(bank.play_footstep(mixer, request, &selection));
        REQUIRE(selection.layers.size() == 2);
        CHECK(selection.clip_path != recent[0]);
        CHECK(selection.clip_path != recent[1]);
        recent[i % 2] = selection.clip_path;
    }

    mixer.stop();
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST_CASE("Authored footstep overlay renders representative routes offline")
{
    const auto* configured = _wgetenv(L"AIMVAL_AUTHORED_FOOTSTEP_TEST_ROOT");
    if (!configured || !*configured) return;
    const fs::path root(configured);
    const auto assets = root / "assets";
    const auto manifest = av::read_json(assets / "data/audio/footstep-routes.json");
    AssetsOverride override_assets(assets);
    av::audio::Bank bank(test::root);
    Mixer mixer;
    REQUIRE_FALSE(mixer.playback_device_open());
    bank.preload_footsteps(mixer);
    const auto out = root / "offline-playback";
    fs::create_directories(out);

    constexpr std::array views{"local_1p", "spectator_1p", "third_person_ally", "third_person_enemy", "third_person_bot"};
    constexpr std::array gaits{"walk", "run", "crouch_walk", "jump", "land"};
    std::set<std::pair<std::string, std::string>> rendered;
    nlohmann::json report = nlohmann::json::array();
    for (const auto& route : manifest.at("routes")) {
        if (route.value("silent", false)) continue;
        const auto agent = route.at("agent").get<std::string>();
        const auto boot = route.at("boot_profile").get<std::string>();
        if (agent != "jett" && agent != "iso" && agent != "neon" && agent != "breach" &&
            agent != "brimstone" && boot.find("Heavy") == std::string::npos) continue;
        const auto view = route.at("viewpoint").get<std::string>();
        if (!rendered.emplace(agent, view).second) continue;
        const auto gait = route.at("gait").get<std::string>();
        CAPTURE(agent);
        CAPTURE(view);
        CAPTURE(gait);
        const auto v = std::ranges::find(views, view);
        const auto g = std::ranges::find(gaits, gait);
        REQUIRE(v != views.end());
        REQUIRE(g != gaits.end());
        av::FootstepRequest request{.agent_id = agent,
            .surface = av::step_surface_from_name(route.at("surface").get<std::string>()),
            .gait = static_cast<av::StepGait>(g - gaits.begin()),
            .viewpoint = static_cast<av::AudioViewpoint>(v - views.begin()),
            .actor_id = 1, .event_seq = 1, .state = av::FootstepState::normal};
        CHECK(request.surface != av::unknown_step_surface);
        if (v - views.begin() >= 2) {
            const float range = route.at("spatial").at("attenuation").at("range_m").get<float>();
            request.position = glm::vec3{range * .25f, 0.f, 0.f};
            request.mix.listener = glm::vec3{};
            request.occlusion_known = true;
        }
        mixer.stop();
        av::FootstepSelection selection;
        REQUIRE(bank.play_footstep(mixer, request, &selection));
        REQUIRE(selection.event_id == route.at("event_id").get<std::string>());
        REQUIRE_FALSE(selection.layers.empty());
        auto layers = nlohmann::json::array();
        unsigned latest_delay = 0;
        for (const auto& layer : selection.layers) {
            latest_delay = std::max(latest_delay, layer.delay_ms);
            layers.push_back({{"clip", layer.path}, {"gain", layer.gain}, {"pitch", layer.pitch},
                              {"delay_ms", layer.delay_ms}, {"low_pass_hz", layer.low_pass_hz},
                              {"high_pass_hz", layer.high_pass_hz}, {"output_low_pass_hz", layer.output_low_pass_hz},
                              {"output_high_pass_hz", layer.output_high_pass_hz}});
        }
        std::vector<float> samples((latest_delay + 2000) * (Mixer::sample_rate / 1000) * Mixer::channels);
        REQUIRE(mixer.render(samples));
        float peak = 0.f;
        for (const float sample : samples) {
            REQUIRE(std::isfinite(sample));
            peak = std::max(peak, std::abs(sample));
        }
        CHECK(peak > 0.f);
        CHECK(peak < 1.f);
        const auto wave = std::to_string(report.size()) + ".wav";
        REQUIRE(av::audio::write_wave(out / wave, samples));
        report.push_back({{"agent", agent}, {"viewpoint", view}, {"gait", gait}, {"surface", route.at("surface")},
                          {"event_id", selection.event_id}, {"spatial", selection.spatial}, {"float_peak", peak},
                          {"layers", std::move(layers)}, {"wav", wave}});
    }
    std::ofstream log(out / "report.json");
    log << report.dump(2) << '\n';
    REQUIRE(log.good());
    REQUIRE_MESSAGE(!report.empty(), "No playable representative authored route in the overlay");
}

TEST_CASE("Footstep depth comparison renders one fallback enemy step offline")
{
    const auto* configured = _wgetenv(L"AIMVAL_FOOTSTEP_DEPTH_CAPTURE");
    if (!configured || !*configured) return;
    const fs::path out(configured);
    fs::create_directories(out);
    std::ofstream report(out / "levels.csv");
    report << "distance_m,scene,direct_blocked,before_dbfs,after_dbfs,low_pass_hz\n";

    using av::audio::Cue;
    av::audio::Bank bank(test::root);
    REQUIRE_FALSE(bank.occlusion_enabled());
    constexpr std::array scenes{"open", "wall", "corner", "floor-up"};
    std::string clip;
    for (const float distance : {5.f, 15.f, 30.f}) {
        for (const std::string_view scene : scenes) {
            const float height = scene == "floor-up" ? 3.f : 0.f;
            const glm::vec3 position{0.f, height, -std::sqrt(distance * distance - height * height)};
            std::vector<ProjectileTriangle> geometry;
            const auto panel = [&](glm::vec3 center, glm::vec3 half_width, glm::vec3 half_height) {
                const auto a = center - half_width - half_height;
                const auto b = center + half_width - half_height;
                const auto c = center - half_width + half_height;
                const auto d = center + half_width + half_height;
                geometry.push_back({{a, b, c}, ShotSurface::concrete});
                geometry.push_back({{d, c, b}, ShotSurface::concrete});
            };
            if (scene == "floor-up") panel(position * .5f, {3, 0, 0}, {0, 0, 3});
            if (scene == "wall" || scene == "corner") panel(position * .5f, {3, 0, 0}, {0, 2, 0});
            if (scene == "corner") panel(position * .5f + glm::vec3{3, 0, -3}, {0, 0, 3}, {0, 2, 0});
            const ProjectileWorld world(geometry);
            const bool blocked = world.opaque_crossing({}, Vec3(position) / double(distance), distance);
            CHECK(blocked == (scene != "open"));
            av::FootstepRequest request{
                .surface = av::step_surface_from_name("Concrete"),
                .viewpoint = av::AudioViewpoint::third_person_enemy,
                .actor_id = 1, .event_seq = 1, .position = position,
                .mix = {.occluded = blocked, .listener = glm::vec3{}},
            };
            const auto render = [&](bool before) {
                Mixer mixer;
                mixer.listener({}, {0.f, 0.f, -1.f});
                // The former footstep route used .5 gain and never took spatial_mix's elevation pitch.
                request.mix.gain = before ? .5f / .446684f : 1.f;
                av::FootstepSelection selection;
                REQUIRE(bank.play_footstep(mixer, request, &selection));
                if (clip.empty()) clip = selection.clip_path;
                CHECK(selection.clip_path == clip);
                std::vector<float> samples(Mixer::sample_rate * Mixer::channels);
                REQUIRE(mixer.render(samples));
                const auto square_sum = std::inner_product(samples.begin(), samples.end(), samples.begin(), 0.0);
                REQUIRE(square_sum > 0.);
                const auto wave = std::to_string(int(distance)) + "m-" + std::string(scene) +
                                  (before ? "-before.wav" : "-after.wav");
                REQUIRE(av::audio::write_wave(out / wave, samples));
                return 10. * std::log10(square_sum / samples.size());
            };
            const auto before = render(true);
            const auto after = render(false);
            CHECK(after - before == doctest::Approx(-.9794).epsilon(.001));
            report << distance << ',' << scene << ',' << blocked << ',' << before << ',' << after << ','
                   << bank.spatial_mix(Cue::step, {}, position, false).low_pass_hz << '\n';
        }
    }
    REQUIRE(report.good());
}

TEST_CASE("Bank::distance_mix preserves occlusion and 3P skinned reload uses weapon clips")
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("aimval-wwise-audit-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "assets-local/media/prime-vandal");
    fs::create_directories(root / "assets-local/media/prime-guardian");
    fs::create_directories(root / "assets-local/media/melee-kuronami-no-yaiba");
    fs::create_directories(root / "data/audio");
    AssetsOverride override_assets(root / "assets-local");

    const std::vector<float> pcm(Mixer::sample_rate / 20 * Mixer::channels, .2f);
    REQUIRE(av::audio::write_wave(root / "assets-local/media/prime-vandal/reload.wav", pcm));
    REQUIRE(av::audio::write_wave(root / "assets-local/media/prime-guardian/reload.wav", pcm));
    std::ofstream(root / "assets-local/media/melee-kuronami-no-yaiba/actions.json")
        << R"({"equip":["equip.wav"]})";

    auto cues = av::read_json(test::root / "data/audio/duel-cues.json");
    cues["spatial"]["occlusion_enabled"] = true;
    cues["spatial"]["occluded_low_pass_hz"] = 2200.f;
    std::ofstream(root / "data/audio/duel-cues.json") << cues.dump(2) << '\n';
    REQUIRE(fs::copy_file(test::root / "data/audio/spatial-reference.json",
                          root / "data/audio/spatial-reference.json"));

    av::audio::Bank bank(root);
    const auto clear = bank.distance_mix("boot_run_land", 10.f, {1.f, 1.f, 0.f, false});
    const auto occ = bank.distance_mix("boot_run_land", 10.f, {1.f, 1.f, 1500.f, true});
    CHECK(occ.occluded);
    CHECK(occ.gain == doctest::Approx(clear.gain * .55f));
    CHECK(occ.low_pass_hz == doctest::Approx(1500.f));

    CHECK(bank.resolved_melee_pack("kuronami-no-yaiba") == "melee-kuronami-no-yaiba");

    Mixer mixer;
    REQUIRE(bank.play(mixer, av::audio::Cue::reload, "vandal", "prime-vandal", 1,
                      glm::vec3{0, 0, -5}, {.5f, 1.f}));
    CHECK(bank.last_clip().path == "media/prime-vandal/reload.wav");

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST_CASE("A knife swing is silent past its own range and every surface has a knife impact rule")
{
    aimval::DrillAudio audio(test::root, false);
    const auto& bank = audio.bank();
    for (const float distance : {32.f, 45.f, 89.f, 200.f})
        CHECK(bank.distance_mix("knife_swing", distance, {1, 1}).gain == 0.f);
    CHECK(bank.distance_mix("knife_swing", 10.f, {1, 1}).gain > 0.f);
    CHECK(bank.distance_mix("bullet_impact", 50.f, {1, 1}).gain == 0.f);

    for (std::size_t id = 1; id < av::step_surface_names.size(); ++id) {
        const auto surface = static_cast<av::StepSurface>(id);
        const auto name = std::string(av::step_surface_names[id]);
        // The game's switch has no knife media on these.
        const bool silent = name == "CFabric" || name == "CrunchyLeaves" || name == "GlassFloor" ||
            name == "PlasticHollow" || name == "Water" || name == "WoodPuddle";
        INFO(name);
        if (!bank.resolve("media/impacts/knife/635130886.wav")) continue;
        CHECK(bank.knife_impacts(surface).empty() == silent);
        for (const bool own : {true, false}) {
            audio.mixer.stop();
            const auto started = audio.mixer.voices_started();
            audio.melee_impact({5, 0, 0}, surface, own);
            if (!silent) CHECK(audio.mixer.voices_started() > started);
        }
    }
}
